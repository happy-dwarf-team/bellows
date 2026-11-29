// relation_month (prototype, off by default): exact early exits in the monthly update of a country (0x2F36C0)
// for the relation work that writes nothing.
//
// The monthly update of a country walks its relation rows, one 72-byte row per tag (about 1,900 on Anbennar,
// for each of about 1,900 countries a month), and for every row calls the truce update (0xA675B0), the decay of
// the spy network (0xA67550) and the expiry of its timed opinions (the list 0xA70000 returns, walked while its
// count is above 0). Before that, a living country walks every country and calls, per target, either the
// expirations of the row (0xA6BEE0) or, for a target that has not discovered it, the casus belli expirations
// (0xA6BCF0). For most rows all of this writes nothing. The module keeps the game's loops and their order and
// answers only at four call sites (plugin/symbols.toml pins the loop body and each function's tests):
//
// - row: the loop's first row accessor (0xC9CC0 at 0x2F40E9) answers null, which the game's own null test
//   turns into "on to the next row", when the truce update, the spy decay and the timed-opinion loop would all
//   write nothing (relation_month_core.hpp: TruceIdle, SpyIdle, TimedIdle);
// - truce: for the other rows, the call of the truce update is skipped when TruceIdle holds;
// - expire: the expirations of a target without provinces (alive = 0) return after the search of the
//   diplomacy's 16-byte list for the target; with no entry, or an entry without an object, they do nothing;
// - cb: the casus belli expirations do nothing when the diplomacy's casus belli map is empty.
//
// "verify" checks every skipped call: it runs the game's call as well (for a row, the truce update and the spy
// decay, in the game's order) and counts the calls where the game wrote anything the module can see: the row's
// 72 bytes, the "diplomacy changed" bytes of both countries (the truce update sets them), the reparations list
// and its count, or a casus belli entry (the game's lookup 0x28CAE0). "on" checks every 256th skipped call of
// each site and, after a difference, leaves every call to the game. A background thread writes the counters
// every 5 s to relation_month.tsv in the data directory. The monthly country update runs on one thread (the
// game's serial loop), so the counters are plain.
#include "modules.hpp"
#include "relation_month_core.hpp"
#include "../file_write.hpp"

#include <cstring>
#include <sstream>
#include <string>

extern "C" {
// requests = calls of the four sites, hits = calls skipped, verifications = skipped calls checked, mismatches =
// checked ones where the game wrote something, cacheDisabled = 1 after a difference in "on", mode = 1 on /
// 2 verify.
__declspec(dllexport) sb::Stats EU4SB_RelationMonthStats = SB_STATS_INIT;
}

namespace {

namespace rm = sb::relation_month;

enum Site { kRow, kTruce, kExpire, kCb, kSites };
constexpr const char* kSiteNames[kSites] = {"row", "truce", "expire", "cb"};

struct Counters {
    LONG64 calls = 0, skipped = 0, checked = 0, mismatches = 0;
    LONG64 checkTicks = 0;  // the game's calls in the check (the time a skip saves, in "verify")
};
Counters g_sites[kSites];
LONG64 g_rowBusy[3] = {};  // rows passed on: truce, spy, timed opinions

anvil::FunctionHook<void*(void*, std::uint64_t)> g_rowSite;
anvil::FunctionHook<void(void*)> g_truceSite;
anvil::FunctionHook<void(void*, std::uint8_t)> g_expireSite;
anvil::FunctionHook<void(void*)> g_cbSite;
void* (*g_nextRow)(void*, std::uint64_t) = nullptr;
void (*g_nextTruce)(void*) = nullptr;
void (*g_nextExpire)(void*, std::uint8_t) = nullptr;
void (*g_nextCb)(void*) = nullptr;

sym::Types::relation_truce::Pointer g_truce = nullptr;
sym::Types::relation_spy_network::Pointer g_spy = nullptr;
sym::Types::relation_timed_opinions::Pointer g_timed = nullptr;
sym::Types::relation_has_cb::Pointer g_hasCb = nullptr;

const unsigned char* const* g_state = nullptr;      // the current game state
const unsigned char* const* g_countryDb = nullptr;  // the object whose +0x118 is the country array
const int* g_unsetDate = nullptr;
std::size_t g_currentDate = 0, g_startDate = 0, g_countryList = 0, g_dirty = 0;
rm::Layout g_layout;
bool g_verifyOnly = false;
volatile LONG g_disabled = 0;
rm::Sampler* g_samplers[kSites] = {};
std::wstring* g_dir = nullptr;
constexpr DWORD kWriteEveryMs = 5000;
constexpr std::uint32_t kCheckEvery = 256;
constexpr LONG64 kLoggedMismatches = 8;

bool Dates(rm::Dates& d) noexcept {
    const unsigned char* state = *g_state;
    if (state == nullptr) return false;
    d.current = sb::Read<std::int32_t>(state, g_currentDate);
    d.start = sb::Read<std::int32_t>(state, g_startDate);
    d.unset = *g_unsetDate;
    return true;
}

unsigned char* Country(std::uint64_t tag) noexcept {
    const unsigned char* db = *g_countryDb;
    const int index = rm::TagIndex(tag);
    if (db == nullptr || index < 0) return nullptr;
    auto* const* list = sb::Read<unsigned char* const*>(db, g_countryList);
    return list != nullptr ? list[index] : nullptr;
}

// What a truce update can write besides game messages: the row and both countries' "diplomacy changed" bytes.
struct RowState {
    unsigned char row[rm::kRowSize];
    unsigned char dirty[2];
};

RowState Snapshot(const unsigned char* row) noexcept {
    RowState s{};
    std::memcpy(s.row, row, rm::kRowSize);
    const std::uint64_t tags[2] = {rm::At<std::uint64_t>(row, rm::kRowOwnerTag),
                                   rm::At<std::uint64_t>(row, g_layout.targetTag)};
    for (int i = 0; i < 2; ++i) {
        const unsigned char* c = Country(tags[i]);
        s.dirty[i] = c != nullptr ? c[g_dirty] : 0;
    }
    return s;
}

bool Same(const RowState& a, const RowState& b) noexcept {
    return std::memcmp(a.row, b.row, rm::kRowSize) == 0 && a.dirty[0] == b.dirty[0] && a.dirty[1] == b.dirty[1];
}

void Mismatch(Site site, const unsigned char* row) {
    Counters& c = g_sites[site];
    ++c.mismatches;
    InterlockedIncrement64(&EU4SB_RelationMonthStats.mismatches);
    if (c.mismatches <= kLoggedMismatches) {
        sb::Log(ANVIL_LOG_WARNING, "relation_month: the game wrote at a skipped %s call (country %d, target %d)%s",
                kSiteNames[site], rm::TagIndex(rm::At<std::uint64_t>(row, rm::kRowOwnerTag)),
                rm::TagIndex(rm::At<std::uint64_t>(row, g_layout.targetTag)),
                g_verifyOnly ? "" : "; every call is the game's from now on");
    }
    if (!g_verifyOnly && InterlockedExchange(&g_disabled, 1) == 0) {
        InterlockedExchange(&EU4SB_RelationMonthStats.cacheDisabled, 1);
    }
}

// A skipped call: true when it is checked (every one in "verify", every 256th in "on").
bool Checked(Site site) noexcept {
    ++g_sites[site].skipped;
    if (!g_verifyOnly && !g_samplers[site]->Next()) return false;
    ++g_sites[site].checked;
    return true;
}

void* RowDetour(void* rows, std::uint64_t index) {
    void* result = g_nextRow(rows, index);
    if (result == nullptr || g_disabled != 0) return result;
    auto* row = static_cast<unsigned char*>(result);
    ++g_sites[kRow].calls;
    rm::Dates dates;
    if (!Dates(dates) || !rm::TruceIdle(row, g_layout, dates)) {
        ++g_rowBusy[0];
        return result;
    }
    if (!rm::SpyIdle(row, g_layout)) {
        ++g_rowBusy[1];
        return result;
    }
    if (!rm::TimedIdle(static_cast<const unsigned char*>(g_timed(row)), g_layout)) {
        ++g_rowBusy[2];
        return result;
    }
    if (!Checked(kRow)) return nullptr;
    // The game's two calls in its order; the timed-opinion loop would not run (its list has not changed).
    const RowState before = Snapshot(row);
    {
        sb::ScopedTicks t(&g_sites[kRow].checkTicks);
        g_truce(row);
        g_spy(row);
    }
    if (!Same(before, Snapshot(row)) || !rm::TimedIdle(static_cast<const unsigned char*>(g_timed(row)), g_layout)) {
        Mismatch(kRow, row);
    }
    return nullptr;  // both already ran
}

void TruceDetour(void* rowArg) {
    auto* row = static_cast<unsigned char*>(rowArg);
    rm::Dates dates;
    if (g_disabled != 0 || !Dates(dates)) {
        g_nextTruce(rowArg);
        return;
    }
    ++g_sites[kTruce].calls;
    if (!rm::TruceIdle(row, g_layout, dates)) {
        g_nextTruce(rowArg);
        return;
    }
    if (!Checked(kTruce)) return;
    const RowState before = Snapshot(row);
    {
        sb::ScopedTicks t(&g_sites[kTruce].checkTicks);
        g_nextTruce(rowArg);
    }
    if (!Same(before, Snapshot(row))) Mismatch(kTruce, row);
}

void ExpireDetour(void* rowArg, std::uint8_t alive) {
    auto* row = static_cast<unsigned char*>(rowArg);
    if (g_disabled != 0) {
        g_nextExpire(rowArg, alive);
        return;
    }
    ++g_sites[kExpire].calls;
    const auto* diplomacy = rm::At<const unsigned char*>(row, 0);
    const int target = rm::TagIndex(rm::At<std::uint64_t>(row, g_layout.targetTag));
    if (alive != 0 || !rm::ReparationsIdle(diplomacy, target, g_layout)) {
        g_nextExpire(rowArg, alive);
        return;
    }
    if (!Checked(kExpire)) return;
    const auto list = [&] {
        const auto* entries = rm::At<const unsigned char*>(diplomacy, g_layout.reparations);
        const std::int32_t count = rm::At<std::int32_t>(diplomacy, g_layout.reparationsCount);
        const std::uint64_t h = count > 0 && entries != nullptr
                                    ? rm::Fingerprint(entries, static_cast<std::size_t>(count) * 16)
                                    : 0;
        return h ^ static_cast<std::uint32_t>(count);
    };
    const RowState before = Snapshot(row);
    const std::uint64_t listBefore = list();
    {
        sb::ScopedTicks t(&g_sites[kExpire].checkTicks);
        g_nextExpire(rowArg, alive);
    }
    if (!Same(before, Snapshot(row)) || list() != listBefore) Mismatch(kExpire, row);
}

void CbDetour(void* rowArg) {
    auto* row = static_cast<unsigned char*>(rowArg);
    if (g_disabled != 0) {
        g_nextCb(rowArg);
        return;
    }
    ++g_sites[kCb].calls;
    auto* diplomacy = rm::At<unsigned char*>(row, 0);
    if (!rm::CbMapEmpty(diplomacy, g_layout)) {
        g_nextCb(rowArg);
        return;
    }
    if (!Checked(kCb)) return;
    // The game's call returns at once when its lookup finds no casus belli on the target.
    const bool found = g_hasCb(diplomacy, rm::At<std::uint64_t>(row, g_layout.targetTag)) != 0;
    const RowState before = Snapshot(row);
    {
        sb::ScopedTicks t(&g_sites[kCb].checkTicks);
        g_nextCb(rowArg);
    }
    if (found || !Same(before, Snapshot(row)) || !rm::CbMapEmpty(diplomacy, g_layout)) Mismatch(kCb, row);
}

void WriteFile() {
    try {
        const double ms = sb::TicksToMs(1);
        std::ostringstream out;
        out << "mode\tsite\tcalls\tskipped\tchecked\tmismatches\tdisabled\tcheck_ms\tbusy_truce\tbusy_spy\tbusy_timed\n";
        for (int s = 0; s < kSites; ++s) {
            const Counters& c = g_sites[s];
            out << (g_verifyOnly ? "verify" : "on") << "\t" << kSiteNames[s] << "\t" << c.calls << "\t" << c.skipped
                << "\t" << c.checked << "\t" << c.mismatches << "\t" << g_disabled << "\t" << c.checkTicks * ms;
            if (s == kRow) {
                out << "\t" << g_rowBusy[0] << "\t" << g_rowBusy[1] << "\t" << g_rowBusy[2];
            } else {
                out << "\t\t\t";
            }
            out << "\n";
        }
        sb::ReplaceFileWith(*g_dir + L"\\relation_month.tsv", out.str());
    } catch (...) {
    }
}

LONG64 TotalCalls() noexcept {
    LONG64 n = 0;
    for (const Counters& c : g_sites) n += c.calls;
    return n;
}

DWORD WINAPI WriterThread(void*) {
    LONG64 written = -1;
    for (;;) {
        Sleep(kWriteEveryMs);
        const LONG64 calls = TotalCalls();
        if (calls == written) continue;
        written = calls;
        LONG64 skipped = 0, checked = 0;
        for (const Counters& c : g_sites) {
            skipped += c.skipped;
            checked += c.checked;
        }
        InterlockedExchange64(&EU4SB_RelationMonthStats.requests, calls);
        InterlockedExchange64(&EU4SB_RelationMonthStats.hits, skipped);
        InterlockedExchange64(&EU4SB_RelationMonthStats.misses, calls - skipped);
        InterlockedExchange64(&EU4SB_RelationMonthStats.verifications, checked);
        WriteFile();
    }
}

}  // namespace

namespace sb {

bool InstallRelationMonth(anvil::Host& host, Mode mode) {
    if (mode == Mode::Off) return false;
    g_verifyOnly = mode == Mode::Verify;
    try {
        g_dir = new std::wstring(host.data_dir().wstring());
        for (auto& s : g_samplers) s = new rm::Sampler(kCheckEvery);
    } catch (...) {
        return false;
    }
    const auto value = [&](const auto& symbol, const char* name) {
        return static_cast<std::size_t>(host.value(symbol, name));
    };
    g_layout.truceFlags = value(sym::relation_truce, "truce_flags_offset");
    g_layout.truceMask = static_cast<unsigned char>(value(sym::relation_truce, "truce_mask"));
    g_layout.targetTag = value(sym::relation_truce, "target_tag_offset");
    g_layout.lastWar = value(sym::relation_truce, "last_war_offset");
    g_layout.spyFlags = value(sym::relation_spy_network, "spy_flags_offset");
    g_layout.spyBuildMask = static_cast<unsigned char>(value(sym::relation_spy_network, "spy_build_mask"));
    g_layout.spy = value(sym::relation_spy_network, "spy_offset");
    g_layout.timedCount = value(sym::relation_row_call, "timed_count_offset");
    g_layout.reparations = value(sym::relation_expirations, "reparations_offset");
    g_layout.reparationsCount = value(sym::relation_expirations, "reparations_count_offset");
    g_layout.cbMapHead = value(sym::relation_has_cb, "cb_map_head_offset");
    g_currentDate = value(sym::relation_truce, "current_date_offset");
    g_startDate = value(sym::relation_truce, "start_date_offset");
    g_countryList = value(sym::relation_truce, "country_list_offset");
    g_dirty = value(sym::relation_truce, "dirty_offset");
    g_state = host.data(sym::relation_game_state);
    g_countryDb = host.data(sym::relation_country_db);
    g_unsetDate = host.data(sym::relation_unset_date);
    g_truce = host.function(sym::relation_truce);
    g_spy = host.function(sym::relation_spy_network);
    g_timed = host.function(sym::relation_timed_opinions);
    g_hasCb = host.function(sym::relation_has_cb);
    Undo undo;
    host.redirect(g_rowSite, sym::relation_row_call, &RowDetour);
    undo.add(g_rowSite);
    g_nextRow = g_rowSite.next_pointer();
    host.redirect(g_truceSite, sym::relation_truce_call, &TruceDetour);
    undo.add(g_truceSite);
    g_nextTruce = g_truceSite.next_pointer();
    host.redirect(g_expireSite, sym::relation_expire_call, &ExpireDetour);
    undo.add(g_expireSite);
    g_nextExpire = g_expireSite.next_pointer();
    host.redirect(g_cbSite, sym::relation_cb_call, &CbDetour);
    undo.add(g_cbSite);
    g_nextCb = g_cbSite.next_pointer();
    undo.keep();
    InterlockedExchange(&EU4SB_RelationMonthStats.mode, g_verifyOnly ? 2 : 1);
    InterlockedExchange(&EU4SB_RelationMonthStats.initialized, 1);
    HANDLE thread = CreateThread(nullptr, 0, WriterThread, nullptr, 0, nullptr);
    if (thread != nullptr) {
        SetThreadDescription(thread, L"bellows relation_month writer");
        CloseHandle(thread);
    }
    Log(ANVIL_LOG_INFO, "relation_month: %s the monthly relation calls that write nothing",
        g_verifyOnly ? "checking" : "skipping");
    return true;
}

}  // namespace sb
