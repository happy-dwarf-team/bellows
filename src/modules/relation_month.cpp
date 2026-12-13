// relation_month (prototype, off by default): the module's own copies of the two relation loops of the monthly
// country update (0x2F36C0), which make every call of the game's loops in the game's order and leave out only
// the calls that write nothing.
//
// Every month each country walks every country (loop 1, 0x2F3F20 to 0x2F40A5) and calls, per target, the casus
// belli expirations 0xA6BCF0(row) or the expirations 0xA6BEE0(row, alive); then it walks its own relation rows,
// one 72-byte row per tag (loop 2, 0x2F40B4 to 0x2F4217), and calls per row the truce update 0xA675B0, the spy
// decay 0xA67550 and the expiry of its timed opinions. On Anbennar that is about 1,900 x 1,900 of each a month,
// each with up to ten calls of small helpers around it. The module replaces the first instructions of each loop
// (Anvil block replacements, once per country and loop) with its copy (relation_month_core.hpp): the helpers
// inlined, the rows read in place, and the game's address after the loop as the place to resume. The copy
// leaves out:
// - the truce update when its own first tests return (TruceIdle), and the spy decay when its do (SpyIdle);
// - the casus belli expirations when the game's lookup 0x28CAE0 would find no casus belli on the target (their
//   first test), answered from marks: one walk of the casus belli map per country in place of a hashed lookup
//   per target;
// - the expirations with alive = 0 when the first reparations entry for the target has no object (they then
//   return), answered from marks of the reparations list.
// The marks are forgotten after every call of the game that the copy makes in loop 1 and at every entry: no
// claim about what those calls write is needed. Everything else, and every call that can write, is the game's:
// the timed-opinion loop and its removals run as in the game. plugin/symbols.toml pins both loops whole, every
// helper the copy inlines, the first tests of each callee and the returns they reach.
//
// A third loop, before those two: 0x28AB40 asks, for each row, the list of relations between the two countries to
// advance, and nearly every list is empty. The module's hook reads the lists in order and a row only for a list that
// is not empty (Progress), which rests on one fact, checked by "verify" at every call: row i is its diplomacy's and
// names country i.
//
// "verify" makes every call the game makes (a call the copy would leave out too, in the same place), and checks
// it: the game must write nothing the module can see (the row's 72 bytes, both countries' "diplomacy changed"
// bytes, the reparations list and the casus belli map of the row's diplomacy), and the marks must give the game's
// own answers. It also calls every helper the copy inlines and goes on with the helper's answer, counting each
// difference ("flow"). "on" checks every 256th call left out of each kind the same way and, after a difference,
// makes every call from then on and leaves both loops to the game from the next country. A background thread
// writes the counters every 5 s to relation_month.tsv in the data directory. The monthly country update runs on
// one thread (the game's serial loop), so the counters and the marks are plain.
#include "modules.hpp"
#include "relation_month_core.hpp"
#include "../file_write.hpp"

#include <cstring>
#include <sstream>
#include <string>

extern "C" {
// requests = calls the copies came to, hits = calls left out, verifications = left-out calls checked,
// mismatches = checked ones where the game wrote something, or a mark or helper that differed from the game;
// cacheDisabled = 1 after a difference in "on"; mode = 1 on / 2 verify.
__declspec(dllexport) sb::Stats EU4SB_RelationMonthStats = SB_STATS_INIT;
}

namespace {

namespace rm = sb::relation_month;

enum Site { kTruce, kSpy, kCb, kExpire, kSites };
constexpr const char* kSiteNames[kSites] = {"truce", "spy", "cb", "expire"};

struct Counters {
    LONG64 calls = 0, skipped = 0, checked = 0, mismatches = 0;
    LONG64 checkTicks = 0;  // the game's calls in the check (in "verify", the time the left-out calls take)
};
Counters g_sites[kSites];
LONG64 g_made[3] = {};       // calls made that are never left out: expirations with alive, timed removals, rows
LONG64 g_entries[3] = {};    // block entries: loop 1, loop 2, calls of 0x28AB40
LONG64 g_loopTicks[3] = {};  // time in the copies, calls of the game included ("verify": the game's 0x28AB40)
LONG64 g_flow = 0;           // "verify": helper or mark answers that differed from the game's
LONG64 g_fallbacks = 0;      // marks that could not be built (the call was made)
LONG64 g_progressChecks = 0, g_progressWrong = 0;  // 0x28AB40: calls whose rows were checked, and not in place
volatile LONG64 g_filled = 0;  // so that the pass is not optimised away
LONG64 g_progressScan = 0;   // "verify": the time of the module's pass over the lists alone

anvil::Change g_block1, g_block2;
anvil::HookOf<sym::relation_progress> g_progress;
decltype(g_progress.next_pointer()) g_progressNext = nullptr;
std::size_t g_advanceSlot = 0x70;  // in a relation's vtable
void* g_exit1 = nullptr;
void* g_exit2 = nullptr;
void* g_empty2 = nullptr;

sym::Types::relation_truce::Pointer g_truce = nullptr;
sym::Types::relation_spy_network::Pointer g_spy = nullptr;
sym::Types::relation_timed_opinions::Pointer g_timed = nullptr;
sym::Types::relation_has_cb::Pointer g_hasCb = nullptr;
sym::Types::relation_cb_expirations::Pointer g_cbExpire = nullptr;
sym::Types::relation_expirations::Pointer g_expire = nullptr;
sym::Types::relation_timed_remove::Pointer g_remove = nullptr;
// The helpers, for the comparison in "verify".
sym::Types::relation_h_row::Pointer g_hRow = nullptr;
sym::Types::relation_h_at_end::Pointer g_hAtEnd = nullptr;
sym::Types::relation_h_exists::Pointer g_hExists = nullptr;
sym::Types::relation_h_same::Pointer g_hSame = nullptr;
sym::Types::relation_h_index::Pointer g_hIndex = nullptr;
sym::Types::relation_h_byte7::Pointer g_hByte7 = nullptr;
sym::Types::relation_h_is7::Pointer g_hIs7 = nullptr;
sym::Types::relation_h_bit::Pointer g_hBit = nullptr;
sym::Types::relation_h_no_provinces::Pointer g_hNoProvinces = nullptr;
sym::Types::relation_h_begin::Pointer g_hBegin = nullptr;
sym::Types::relation_h_end::Pointer g_hEnd = nullptr;
sym::Types::relation_h_count::Pointer g_hCount = nullptr;
sym::Types::relation_h_entry_date::Pointer g_hEntryDate = nullptr;
sym::Types::relation_h_before::Pointer g_hBefore = nullptr;
sym::Types::relation_h_byte26::Pointer g_hByte26 = nullptr;
sym::Types::relation_h_per_mille::Pointer g_hPerMille = nullptr;
sym::Types::relation_h_byte24::Pointer g_hByte24 = nullptr;

const unsigned char* const* g_state = nullptr;      // the current game state
const unsigned char* const* g_countryDb = nullptr;  // the object whose +0x118 is the country array
const int* g_unsetDate = nullptr;
std::size_t g_currentDate = 0, g_startDate = 0, g_countryList = 0, g_dirty = 0;
rm::Layout g_layout;
rm::Specials g_specials;
rm::Marks* g_marks = nullptr;
bool g_verifyOnly = false;
volatile LONG g_disabled = 0;
rm::Sampler* g_samplers[kSites] = {};
std::wstring* g_dir = nullptr;
constexpr DWORD kWriteEveryMs = 5000;
constexpr std::uint32_t kCheckEvery = 256;
constexpr LONG64 kLogged = 8;

template <class T> void Put(std::uintptr_t address, T value) noexcept {
    std::memcpy(reinterpret_cast<void*>(address), &value, sizeof(value));
}

rm::Dates ReadDates() noexcept {
    rm::Dates d;
    const unsigned char* state = *g_state;
    d.current = rm::At<std::int32_t>(state, g_currentDate);
    d.start = rm::At<std::int32_t>(state, g_startDate);
    d.unset = *g_unsetDate;
    return d;
}

unsigned char* Country(std::uint64_t tag) noexcept {
    const unsigned char* db = *g_countryDb;
    const int index = rm::TagIndex(tag);
    if (db == nullptr || index < 0) return nullptr;
    auto* const* list = rm::At<unsigned char* const*>(db, g_countryList);
    return list != nullptr ? list[index] : nullptr;
}

// What a left-out call could write that the module can see: the row, both countries' "diplomacy changed"
// bytes, and the lists of the row's diplomacy.
struct State {
    unsigned char row[rm::kRowSize];
    unsigned char dirty[2];
    std::uint64_t lists;
};

State Snapshot(const unsigned char* row) noexcept {
    State s{};
    std::memcpy(s.row, row, rm::kRowSize);
    const std::uint64_t tags[2] = {rm::At<std::uint64_t>(row, rm::kRowOwnerTag),
                                   rm::At<std::uint64_t>(row, rm::kRowTargetTag)};
    for (int i = 0; i < 2; ++i) {
        const unsigned char* c = Country(tags[i]);
        s.dirty[i] = c != nullptr ? c[g_dirty] : 0;
    }
    const auto* dip = rm::At<const unsigned char*>(row, 0);
    s.lists = dip != nullptr ? rm::ListsFingerprint(dip, g_layout) : 0;
    return s;
}

bool Same(const State& a, const State& b) noexcept {
    return std::memcmp(a.row, b.row, rm::kRowSize) == 0 && a.dirty[0] == b.dirty[0] && a.dirty[1] == b.dirty[1] &&
           a.lists == b.lists;
}

void Disable() noexcept {
    if (!g_verifyOnly && InterlockedExchange(&g_disabled, 1) == 0) {
        InterlockedExchange(&EU4SB_RelationMonthStats.cacheDisabled, 1);
    }
}

void Mismatch(Site site, const unsigned char* row) {
    Counters& c = g_sites[site];
    ++c.mismatches;
    InterlockedIncrement64(&EU4SB_RelationMonthStats.mismatches);
    if (c.mismatches <= kLogged) {
        sb::Log(ANVIL_LOG_WARNING, "relation_month: the game wrote at a left-out %s call (country %d, target %d)%s",
                kSiteNames[site], rm::TagIndex(rm::At<std::uint64_t>(row, rm::kRowOwnerTag)),
                rm::TagIndex(rm::At<std::uint64_t>(row, rm::kRowTargetTag)),
                g_verifyOnly ? "" : "; every call is the game's from now on");
    }
    Disable();
}

void Flow(const char* what) {
    ++g_flow;
    InterlockedIncrement64(&EU4SB_RelationMonthStats.mismatches);
    if (g_flow <= kLogged) sb::Log(ANVIL_LOG_WARNING, "relation_month: %s differs from the game's", what);
    Disable();
}

// A call the copy leaves out: true when it is checked (every one in "verify", every 256th in "on").
bool Checked(Site site) noexcept {
    ++g_sites[site].skipped;
    if (!g_verifyOnly && !g_samplers[site]->Next()) return false;
    ++g_sites[site].checked;
    return true;
}

// The check of a left-out call: the game's call, which must write nothing.
template <class Call> void Check(Site site, const unsigned char* row, Call call) {
    const State before = Snapshot(row);
    {
        sb::ScopedTicks t(&g_sites[site].checkTicks);
        call();
    }
    if (!Same(before, Snapshot(row))) Mismatch(site, row);
}

// The module's view of the game for the copies. kVerify: every call is made, and every helper the copy inlines
// is called as well and its answer used.
template <bool kVerify> struct Game {
    bool Leave() const noexcept { return g_disabled == 0 || kVerify; }

    void Truce(unsigned char* row) {
        ++g_sites[kTruce].calls;
        if (Leave() && rm::TruceIdle(row, g_layout, ReadDates())) {
            if (Checked(kTruce)) Check(kTruce, row, [&] { g_truce(row); });
            return;
        }
        g_truce(row);
    }

    void Spy(unsigned char* row) {
        ++g_sites[kSpy].calls;
        if (Leave() && rm::SpyIdle(row, g_layout)) {
            if (Checked(kSpy)) Check(kSpy, row, [&] { g_spy(row); });
            return;
        }
        g_spy(row);
    }

    void RemoveTimed(unsigned char* row, unsigned char* entry) {
        ++g_made[1];
        g_remove(row, entry, -1);
    }

    void Cb(unsigned char* row) {
        ++g_sites[kCb].calls;
        auto* dip = rm::At<unsigned char*>(row, 0);
        const std::uint64_t tag = rm::At<std::uint64_t>(row, rm::kRowTargetTag);
        const int has = Leave() ? g_marks->HasCb(dip, rm::TagIndex(tag), g_layout) : -1;
        if (has < 0 && Leave()) ++g_fallbacks;
        if constexpr (kVerify) {
            if (has >= 0 && (g_hasCb(dip, tag) != 0) != (has != 0)) Flow("a casus belli mark");
        }
        if (has == 0) {
            if (Checked(kCb)) {
                // The game's call returns at once when its lookup finds no casus belli on the target.
                if (g_hasCb(dip, tag) != 0) Mismatch(kCb, row);
                Check(kCb, row, [&] { g_cbExpire(row); });
                g_marks->Dirty();
            }
            return;
        }
        g_cbExpire(row);
        g_marks->Dirty();
    }

    void Expire(unsigned char* row, bool alive) {
        if (alive) {
            ++g_made[0];
            g_expire(row, 1);
            g_marks->Dirty();
            return;
        }
        ++g_sites[kExpire].calls;
        auto* dip = rm::At<unsigned char*>(row, 0);
        const int target = rm::TagIndex(rm::At<std::uint64_t>(row, rm::kRowTargetTag));
        const int acts = Leave() ? g_marks->RepActs(dip, target, g_layout) : -1;
        if (acts < 0 && Leave()) ++g_fallbacks;
        if constexpr (kVerify) {
            if (acts >= 0 && rm::ReparationsAct(dip, target, g_layout) != (acts != 0)) Flow("a reparations mark");
        }
        if (acts == 0) {
            if (Checked(kExpire)) {
                if (rm::ReparationsAct(dip, target, g_layout)) Mismatch(kExpire, row);
                Check(kExpire, row, [&] { g_expire(row, 0); });
                g_marks->Dirty();
            }
            return;
        }
        g_expire(row, 0);
        g_marks->Dirty();
    }

    // The helpers. Without kVerify each answers the copy's own value.
    template <class T> static T Use(T game, T copy, const char* what) {
        if (game != copy) Flow(what);
        return game;
    }
    std::uint64_t FlowBegin(const unsigned char* vec, std::uint64_t v) {
        if constexpr (!kVerify) {
            return v;
        } else {
            std::uint64_t out = 0;
            g_hBegin(vec, &out);
            return Use(out, v, "the country vector's begin");
        }
    }
    std::uint64_t FlowEnd(const unsigned char* vec, std::uint64_t v) {
        if constexpr (!kVerify) {
            return v;
        } else {
            std::uint64_t out = 0;
            g_hEnd(vec, &out);
            return Use(out, v, "the country vector's end");
        }
    }
    bool FlowAtEnd(std::uint64_t it, std::uint64_t end, bool v) {
        if constexpr (!kVerify) {
            return v;
        } else {
            return Use(g_hAtEnd(&it, &end) != 0, v, "the end test");
        }
    }
    bool FlowExists(const unsigned char* tag, bool v) {
        if constexpr (!kVerify) {
            return v;
        } else {
            return Use(g_hExists(tag) != 0, v, "the tag test");
        }
    }
    bool FlowSame(std::uint64_t a, std::uint64_t b, bool v) {
        if constexpr (!kVerify) {
            return v;
        } else {
            return Use(g_hSame(a, b) != 0, v, "the same-country test");
        }
    }
    int FlowIndex(const unsigned char* tag, int v) {
        if constexpr (!kVerify) {
            return v;
        } else {
            return Use(static_cast<int>(g_hIndex(tag)), v, "a tag's index");
        }
    }
    unsigned char* FlowRow(const unsigned char* vec, std::uint32_t i, unsigned char* v) {
        if constexpr (!kVerify) {
            return v;
        } else {
            return Use(static_cast<unsigned char*>(g_hRow(vec, i)), v, "a row");
        }
    }
    bool FlowByte7(const unsigned char* tag, bool v) {
        if constexpr (!kVerify) {
            return v;
        } else {
            return Use(g_hByte7(tag) != 0, v, "a tag's byte 7");
        }
    }
    bool FlowIs7(const unsigned char* tag, bool v) {
        if constexpr (!kVerify) {
            return v;
        } else {
            return Use(g_hIs7(tag) != 0, v, "a tag's byte 6");
        }
    }
    bool FlowBit(const unsigned char* set, std::uint32_t i, bool v) {
        if constexpr (!kVerify) {
            return v;
        } else {
            return Use(g_hBit(set, i) != 0, v, "the discovery bit");
        }
    }
    bool FlowAlive(const unsigned char* c, bool v) {
        if constexpr (!kVerify) {
            return v;
        } else {
            return Use(g_hNoProvinces(c + 0x1330) == 0 || g_hIs7(c + 0x20) != 0, v, "alive");
        }
    }
    std::uint64_t FlowCount(const unsigned char* vec, std::uint64_t v) {
        if constexpr (!kVerify) {
            return v;
        } else {
            return Use(static_cast<std::uint64_t>(g_hCount(vec)), v, "the row count");
        }
    }
    const unsigned char* FlowTimed(const unsigned char* row, const unsigned char* v) {
        if constexpr (!kVerify) {
            return v;
        } else {
            return Use(static_cast<const unsigned char*>(g_timed(const_cast<unsigned char*>(row))), v, "a timed list");
        }
    }
    bool FlowBefore(unsigned char* e, const std::int32_t* expiry, bool v) {
        if constexpr (!kVerify) {
            return v;
        } else {
            auto* date = static_cast<unsigned char*>(g_hEntryDate(e));
            if (date != e + 0x18) Flow("a timed opinion's date");
            return Use(g_hBefore(date, expiry) != 0, v, "the date test");
        }
    }
    bool FlowByte26(const unsigned char* e, bool v) {
        if constexpr (!kVerify) {
            return v;
        } else {
            return Use(g_hByte26(e) != 0, v, "a timed opinion's byte +0x26");
        }
    }
    int FlowPerMille(const unsigned char* e, int v) {
        if constexpr (!kVerify) {
            return v;
        } else {
            return Use(static_cast<int>(g_hPerMille(e + 0x20)), v, "a timed opinion's value");
        }
    }
    bool FlowByte24(const unsigned char* e, bool v) {
        if constexpr (!kVerify) {
            return v;
        } else {
            return Use(g_hByte24(e) != 0, v, "a timed opinion's byte +0x24");
        }
    }
};

// 0x2F3F20: mov rcx,r13; call 0x1295C0; mov rdi,rax; mov [rbp+0x50],rax.
void Loop1(anvil::Cpu& cpu) {
    const std::uintptr_t countries = cpu.r13 + 0x1CE8;
    if (g_disabled != 0 && !g_verifyOnly) {
        cpu.rcx = cpu.r13;
        cpu.rax = countries;
        cpu.rdi = countries;
        Put<std::uint64_t>(cpu.rbp + 0x50, countries);
        return;
    }
    ++g_entries[0];
    sb::ScopedTicks t(&g_loopTicks[0]);
    g_marks->Dirty();
    const rm::TargetsIn in{reinterpret_cast<unsigned char*>(cpu.r12), reinterpret_cast<const unsigned char*>(cpu.r15),
                           reinterpret_cast<unsigned char*>(countries)};
    rm::TargetsOut out;
    if (g_verifyOnly) {
        Game<true> g;
        out = rm::Targets(g, in, g_specials);
    } else {
        Game<false> g;
        out = rm::Targets(g, in, g_specials);
    }
    // What the game's loop leaves at 0x2F40A5.
    Put<std::uint64_t>(cpu.rbp + 0x50, countries);
    Put<std::uint64_t>(cpu.rbp + 0x18, out.end);
    Put<std::uint64_t>(cpu.rbp + 0x20, countries);
    Put<std::uint64_t>(cpu.rbp + 0x78, out.end);
    Put<std::uint64_t>(cpu.rbp + 0x80, countries);
    Put<std::uint64_t>(cpu.rbp + 0x278, out.slot278);
    if (out.tagged) Put<std::uint64_t>(cpu.rbp - 0x10, out.lastTag);
    if (out.owned) Put<std::uint64_t>(cpu.rsp + 0x70, out.ownTag);
    cpu.rbx = out.end;
    cpu.rdi = countries;
    if (out.ran) cpu.rsi = reinterpret_cast<std::uintptr_t>(out.lastCountry);
    if (out.rowed) cpu.r13 = reinterpret_cast<std::uintptr_t>(out.lastRow);
    cpu.rip = reinterpret_cast<std::uintptr_t>(g_exit1);
}

// 0x2F40B4: mov esi,r14d; mov [rbp+0x278],r14d; lea rcx,[r12+0x1510].
void Loop2(anvil::Cpu& cpu) {
    const auto r14d = static_cast<std::uint32_t>(cpu.r14);
    if (g_disabled != 0 && !g_verifyOnly) {
        cpu.rsi = r14d;
        Put<std::uint32_t>(cpu.rbp + 0x278, r14d);
        cpu.rcx = cpu.r12 + 0x1510;
        return;
    }
    ++g_entries[1];
    sb::ScopedTicks t(&g_loopTicks[1]);
    const rm::RowsIn in{reinterpret_cast<const unsigned char*>(cpu.rdi + 0x18),
                        reinterpret_cast<const unsigned char*>(cpu.r12 + 0x1510), r14d,
                        reinterpret_cast<const std::int32_t*>(cpu.rbp + 0x98)};
    rm::RowsOut out;
    if (g_verifyOnly) {
        Game<true> g;
        out = rm::Rows(g, in);
    } else {
        Game<false> g;
        out = rm::Rows(g, in);
    }
    // What the game's loop leaves at 0x2F4217 (r13 and r15, which the loop also uses, are set again there),
    // or at 0x2F4220 with no rows.
    cpu.rsi = out.esi;
    Put<std::uint32_t>(cpu.rbp + 0x278, out.esi);
    if (out.ebxSet) cpu.rbx = out.ebx;
    if (out.inner) {
        cpu.rdi = cpu.r12 + 0x14F8;
        cpu.r14 = 0;
    }
    cpu.rip = reinterpret_cast<std::uintptr_t>(out.any ? g_exit2 : g_empty2);
}

struct Advancer {
    void Advance(unsigned char* relation) {
        const auto* vtable = rm::At<const unsigned char*>(relation, 0);
        rm::At<void (*)(void*)>(vtable, g_advanceSlot)(relation);
    }
};

// 0x28AB40, the relations' monthly progress of one country.
void SB_RelationProgress(void* diplomacy) {
    auto* dip = static_cast<unsigned char*>(diplomacy);
    const LONG64 call = ++g_entries[2];
    if (g_verifyOnly || (g_disabled == 0 && call % kCheckEvery == 0)) {
        ++g_progressChecks;
        if (!rm::RowsInPlace(dip)) {
            ++g_progressWrong;
            Flow("a relation row's place");
        }
        if (g_verifyOnly) {
            sb::ScopedTicks t(&g_progressScan);
            g_filled = g_filled + rm::FilledLists(dip);
        }
        sb::ScopedTicks t(&g_loopTicks[2]);
        g_progressNext(diplomacy);
        return;
    }
    Advancer a;
    if (g_disabled != 0) {
        g_progressNext(diplomacy);
        return;
    }
    sb::ScopedTicks t(&g_loopTicks[2]);
    if (!rm::Progress(a, dip)) g_progressNext(diplomacy);
}

void WriteFile() {
    try {
        const double ms = sb::TicksToMs(1);
        std::ostringstream out;
        out << "mode\tsite\tcalls\tskipped\tchecked\tmismatches\tdisabled\tcheck_ms\n";
        const char* mode = g_verifyOnly ? "verify" : "on";
        for (int s = 0; s < kSites; ++s) {
            const Counters& c = g_sites[s];
            out << mode << "\t" << kSiteNames[s] << "\t" << c.calls << "\t" << c.skipped << "\t" << c.checked << "\t"
                << c.mismatches << "\t" << g_disabled << "\t" << c.checkTicks * ms << "\n";
        }
        out << mode << "\texpire_alive\t" << g_made[0] << "\t0\t0\t0\t" << g_disabled << "\t0\n";
        out << mode << "\ttimed_remove\t" << g_made[1] << "\t0\t0\t0\t" << g_disabled << "\t0\n";
        out << mode << "\tflow\t0\t0\t0\t" << g_flow << "\t" << g_disabled << "\t0\n";
        out << mode << "\tmark_fallback\t" << g_fallbacks << "\t0\t0\t0\t" << g_disabled << "\t0\n";
        out << mode << "\tmark_builds\t" << (g_marks != nullptr ? g_marks->builds : 0) << "\t0\t0\t0\t" << g_disabled
            << "\t0\n";
        out << mode << "\tloop1\t" << g_entries[0] << "\t0\t0\t0\t" << g_disabled << "\t" << g_loopTicks[0] * ms << "\n";
        out << mode << "\tloop2\t" << g_entries[1] << "\t0\t0\t0\t" << g_disabled << "\t" << g_loopTicks[1] * ms << "\n";
        out << mode << "\tprogress\t" << g_entries[2] << "\t0\t" << g_progressChecks << "\t" << g_progressWrong << "\t"
            << g_disabled << "\t" << g_loopTicks[2] * ms << "\n";
        out << mode << "\tprogress_scan\t0\t0\t0\t0\t" << g_disabled << "\t" << g_progressScan * ms << "\n";
        sb::ReplaceFileWith(*g_dir + L"\\relation_month.tsv", out.str());
    } catch (...) {
    }
}

LONG64 TotalCalls() noexcept {
    LONG64 n = g_entries[0] + g_entries[1] + g_entries[2];
    for (const Counters& c : g_sites) n += c.calls;
    return n;
}

void Request(anvil::Host& host) {
    g_block1 = host.replace_block(sym::relation_loop1_block, [](anvil::Cpu& cpu) { Loop1(cpu); });
    g_block2 = host.replace_block(sym::relation_loop2_block, [](anvil::Cpu& cpu) { Loop2(cpu); });
    host.hook(g_progress, sym::relation_progress, &SB_RelationProgress);
    g_progressNext = g_progress.next_pointer();
}

DWORD WINAPI WriterThread(void*) {
    LONG64 written = -1;
    for (;;) {
        Sleep(kWriteEveryMs);
        const LONG64 calls = TotalCalls();
        if (calls == written) continue;
        written = calls;
        LONG64 sites = 0, skipped = 0, checked = 0;
        for (const Counters& c : g_sites) {
            sites += c.calls;
            skipped += c.skipped;
            checked += c.checked;
        }
        InterlockedExchange64(&EU4SB_RelationMonthStats.requests, sites);
        InterlockedExchange64(&EU4SB_RelationMonthStats.hits, skipped);
        InterlockedExchange64(&EU4SB_RelationMonthStats.misses, sites - skipped);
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
        g_marks = new rm::Marks();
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
    g_specials.rebel = host.data(sym::relation_rebel_index);
    g_specials.pirate = host.data(sym::relation_pirate_index);
    g_specials.natives = host.data(sym::relation_natives_index);
    g_truce = host.function(sym::relation_truce);
    g_spy = host.function(sym::relation_spy_network);
    g_timed = host.function(sym::relation_timed_opinions);
    g_hasCb = host.function(sym::relation_has_cb);
    g_cbExpire = host.function(sym::relation_cb_expirations);
    g_expire = host.function(sym::relation_expirations);
    g_remove = host.function(sym::relation_timed_remove);
    g_hRow = host.function(sym::relation_h_row);
    g_hAtEnd = host.function(sym::relation_h_at_end);
    g_hExists = host.function(sym::relation_h_exists);
    g_hSame = host.function(sym::relation_h_same);
    g_hIndex = host.function(sym::relation_h_index);
    g_hByte7 = host.function(sym::relation_h_byte7);
    g_hIs7 = host.function(sym::relation_h_is7);
    g_hBit = host.function(sym::relation_h_bit);
    g_hNoProvinces = host.function(sym::relation_h_no_provinces);
    g_hBegin = host.function(sym::relation_h_begin);
    g_hEnd = host.function(sym::relation_h_end);
    g_hCount = host.function(sym::relation_h_count);
    g_hEntryDate = host.function(sym::relation_h_entry_date);
    g_hBefore = host.function(sym::relation_h_before);
    g_hByte26 = host.function(sym::relation_h_byte26);
    g_hPerMille = host.function(sym::relation_h_per_mille);
    g_hByte24 = host.function(sym::relation_h_byte24);
    // The pinned code the copies stand for, and where they resume.
    for (void* a : {host.address(sym::relation_loop1), host.address(sym::relation_loop2),
                    host.address(sym::relation_h_deref), host.address(sym::relation_h_next),
                    host.address(sym::relation_h_countries), host.address(sym::relation_expirations_exit),
                    host.address(sym::relation_cb_exit)}) {
        if (a == nullptr) return false;
    }
    g_exit1 = host.address(sym::relation_loop1_exit);
    g_exit2 = host.address(sym::relation_loop2_exit);
    g_empty2 = host.address(sym::relation_loop2_empty);
    if (g_exit1 == nullptr || g_exit2 == nullptr || g_empty2 == nullptr) return false;
    if (host.address(sym::relation_rows_made) == nullptr) return false;
    g_advanceSlot = value(sym::relation_progress, "advance_slot");
    Undo undo;
    undo.add(g_block1);
    undo.add(g_block2);
    undo.add(g_progress);
    Request(host);
    undo.keep();
    InterlockedExchange(&EU4SB_RelationMonthStats.mode, g_verifyOnly ? 2 : 1);
    InterlockedExchange(&EU4SB_RelationMonthStats.initialized, 1);
    HANDLE thread = CreateThread(nullptr, 0, WriterThread, nullptr, 0, nullptr);
    if (thread != nullptr) {
        SetThreadDescription(thread, L"bellows relation_month writer");
        CloseHandle(thread);
    }
    Log(ANVIL_LOG_INFO, "relation_month: %s the monthly relation loops' calls that write nothing",
        g_verifyOnly ? "checking" : "leaving out");
    return true;
}

// The lab's in-process switch (lab_ab.cpp), "on" only. The marks are forgotten at every entry of loop 1 and nothing
// else outlives a loop, so there is nothing to forget.
bool SwitchRelationMonth(anvil::Host& host, bool on) {
    if (!on) {
        g_block1.reset();
        g_block2.reset();
        g_progress.remove();
        return true;
    }
    Request(host);
    return true;
}

// The same for the third loop alone: with it off, 0x28AB40 is the game's and the other two loops stay.
bool SwitchRelationProgress(anvil::Host& host, bool on) {
    if (!on) {
        g_progress.remove();
        return true;
    }
    host.hook(g_progress, sym::relation_progress, &SB_RelationProgress);
    g_progressNext = g_progress.next_pointer();
    return true;
}

}  // namespace sb
