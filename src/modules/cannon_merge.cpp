// cannon_merge (off by default): a ship's cannon count adds only the eight country modifier ids it reads, not all of
// the country's modifiers (the reasoning in cannon_merge_core.hpp).
//
// The call of the merge at 0xD54700, in the fleet cannon count 0xD54600, is redirected. When the module may answer
// (no value object on the eight ids, a ship list it covers, at most kMaxMatches matching entries), it hands the next
// merge in the chain (Bellows' modifier_merge or the game's 0x8EA420) a list of only the country's matching entries,
// with the values the game would add, in place of the country's list. The merge records that list as a source of
// the ship's list, as it records the country's; the ship's list is freed in 0xD54600 before the next ship, and the
// cannon count asks the sources nothing (it is called without a description, r8 = 0, pinned by the symbol's bytes).
//
// "on" checks every 1024th call and "verify" every call: the game's merge of the whole list runs on the ship's list,
// the module's on a copy, and the values the cannon count reads for the eight ids are compared; the game's list
// stays. In "on" a difference turns the module off for the rest of the session. cannon_merge.tsv gets the counters
// every 5 s in verify and at exit.
#include "cannon_merge_core.hpp"
#include "modules.hpp"
#include "../file_write.hpp"

#include <sstream>
#include <string>

extern "C" {
// requests = calls, hits = calls given only the matching entries, skips = calls left to the whole merge,
// verifications and mismatches = checks and differences. mode = 1 on / 2 verify; cacheDisabled = 1 after a
// difference in "on".
__declspec(dllexport) sb::Stats EU4SB_CannonMergeStats = SB_STATS_INIT;
}

namespace {

namespace cm = sb::cannon_merge;
using MergeFn = void* (*)(void* dest, const void* src);

anvil::FunctionHook<void*(void*, const void*)> g_site;
MergeFn g_next = nullptr;
const unsigned char* const* g_definitions = nullptr;
bool g_verifyOnly = false;
volatile LONG g_off = 0;
volatile LONG64 g_calls = 0;
std::wstring* g_dir = nullptr;
constexpr LONG64 kCheckEvery = 1024;
constexpr DWORD kWriteEveryMs = 5000;
constexpr std::size_t kFakeSize = 0x68;

// The list the merge gets in place of the country's: a modifier list that is not dense, its entries the matches.
struct alignas(16) FakeSource {
    unsigned char head[kFakeSize] = {};
    cm::Matches matches;
};
thread_local FakeSource t_fake;

bool ListDense(const void* list) { return sb::Read<std::uint8_t>(list, sb::kModDense) != 0; }
std::int32_t* ListEntries(const void* list) { return sb::Read<std::int32_t*>(list, sb::kModEntries); }
std::int32_t ListCount(const void* list) { return sb::Read<std::int32_t>(list, sb::kModCount); }
std::int32_t ListCapacity(const void* list) { return sb::Read<std::int32_t>(list, sb::kModCapacity); }

// The country's matching entries in t_fake, or false when the whole merge has to run.
bool Prepare(const void* dest, const void* src) {
    const unsigned char* table = *g_definitions;
    if (table == nullptr || cm::AnyValueObject(table)) return false;
    if (!cm::DestApplies(ListDense(dest), ListCount(dest))) return false;
    const sb::ModSource s{ListDense(src), ListEntries(src), ListCount(src)};
    if (s.entries == nullptr || s.count <= 0) return false;
    return cm::Collect(s, t_fake.matches);
}

void* MergeMatches(void* dest) {
    unsigned char* h = t_fake.head;
    h[sb::kModDense] = 0;
    std::int32_t* entries = t_fake.matches.entries;
    std::memcpy(h + sb::kModEntries, &entries, sizeof(entries));
    const std::int32_t cap = cm::kMaxMatches;
    std::memcpy(h + sb::kModCapacity, &cap, sizeof(cap));
    std::memcpy(h + sb::kModCount, &t_fake.matches.count, sizeof(std::int32_t));
    return g_next(dest, h);
}

// The game's whole merge on the ship's list, the module's on a copy, and the eight values compared.
void* Check(void* dest, const void* src) {
    sb::Stats& s = EU4SB_CannonMergeStats;
    cm::ListCopy copy;
    copy.isDense = ListDense(dest);
    copy.n = ListCount(dest);
    copy.cap = copy.n > ListCapacity(dest) ? copy.n : ListCapacity(dest);
    copy.e.assign(ListEntries(dest), ListEntries(dest) + 2 * static_cast<std::size_t>(copy.n));
    copy.e.resize(2 * static_cast<std::size_t>(copy.cap));
    cm::MergeMatches(copy, t_fake.matches);
    void* answer = g_next(dest, src);
    bool same = true;
    for (std::int32_t id : cm::kIds) {
        const std::int32_t game = cm::Visible(ListDense(dest), ListEntries(dest), ListCount(dest), id);
        const std::int32_t ours = cm::Visible(copy.isDense, copy.entries(), copy.n, id);
        if (game != ours) same = false;
    }
    InterlockedIncrement64(&s.verifications);
    if (!same) {
        InterlockedIncrement64(&s.mismatches);
        if (!g_verifyOnly && InterlockedExchange(&g_off, 1) == 0) {
            InterlockedExchange(&s.cacheDisabled, 1);
            sb::Log(ANVIL_LOG_WARNING, "cannon_merge: a difference from the game's merge; the module is off now");
        }
    }
    return answer;
}

void* SB_CannonMerge(void* dest, const void* src) {
    sb::Stats& s = EU4SB_CannonMergeStats;
    InterlockedIncrement64(&s.requests);
    if (g_off != 0 || !Prepare(dest, src)) {
        InterlockedIncrement64(&s.skips);
        return g_next(dest, src);
    }
    InterlockedIncrement64(&s.hits);
    if (g_verifyOnly || InterlockedIncrement64(&g_calls) % kCheckEvery == 0) return Check(dest, src);
    return MergeMatches(dest);
}

void WriteFile() {
    const sb::Stats& s = EU4SB_CannonMergeStats;
    try {
        std::ostringstream out;
        out << "calls\tmatches_only\twhole_merge\tchecks\tdifferences\toff\n"
            << s.requests << "\t" << s.hits << "\t" << s.skips << "\t" << s.verifications << "\t" << s.mismatches << "\t"
            << s.cacheDisabled << "\n";
        sb::ReplaceFileWith(*g_dir + L"\\cannon_merge.tsv", out.str());
    } catch (...) {
    }
}

DWORD WINAPI WriterThread(void*) {
    LONG64 written = -1;
    for (;;) {
        Sleep(kWriteEveryMs);
        const LONG64 now = EU4SB_CannonMergeStats.requests;
        if (now != written) {
            written = now;
            WriteFile();
        }
    }
}

}  // namespace

namespace sb {

bool InstallCannonMerge(anvil::Host& host, Mode mode) {
    if (mode == Mode::Off) return false;
    g_verifyOnly = mode == Mode::Verify;
    try {
        g_dir = new std::wstring(host.data_dir().wstring());
    } catch (...) {
        return false;
    }
    // Pinned, not changed: the cannon count up to its read of the list, and the read itself (the eight ids).
    (void)host.address(sym::cannon_count);
    (void)host.address(sym::cannon_ship_read);
    g_definitions = host.data(sym::modifier_definitions);
    Undo undo;
    host.redirect(g_site, sym::cannon_country_merge_call, &SB_CannonMerge);
    undo.add(g_site);
    g_next = g_site.next_pointer();
    undo.keep();
    InterlockedExchange(&EU4SB_CannonMergeStats.mode, g_verifyOnly ? 2 : 1);
    InterlockedExchange(&EU4SB_CannonMergeStats.initialized, 1);
    if (g_verifyOnly) {
        HANDLE thread = CreateThread(nullptr, 0, WriterThread, nullptr, 0, nullptr);
        if (thread != nullptr) {
            SetThreadDescription(thread, L"bellows cannon_merge writer");
            CloseHandle(thread);
        }
    }
    Log(ANVIL_LOG_INFO, "cannon_merge: %s the country modifiers of a ship's cannon count (8 ids)",
        g_verifyOnly ? "checking" : "merging only");
    return true;
}

void ReportCannonMerge() {
    if (g_dir != nullptr) WriteFile();
    LogStats("cannon_merge", EU4SB_CannonMergeStats);
}

}  // namespace sb
