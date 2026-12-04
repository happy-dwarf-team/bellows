// govname_select (off by default): 0x316430 picks a country's government name by walking every government name entry
// in order and evaluating each one's trigger until one holds (on M&T 3.0, 1,370 entries per country and month). The
// module walks the same entries in the same order but leaves out the entries one of whose cheap top-level tests is
// false, evaluating each distinct test once per call with the game's own evaluation; the reasoning is in
// govname_select_core.hpp.
//
// Two mid hooks: at 0x3165D0 (the walk starts: the scope is at rsp + 0x30, the country in r13, and the "null" name
// is already stored at +0x2720) the module picks the entry, stores it at +0x2720 as the game does and resumes at
// 0x316638, after the walk. At 0x316638 the check compares what the game's walk stored with the module's pick.
//
// "verify" picks the entry, lets the game's walk run and counts a call where the two differ. "on" makes the same
// check on every 256th call of the thread and runs the game's walk for good after a difference. The index is built
// on the first call and again when the entry vector moves. A background thread writes the counters every 5 s to
// govname_select.tsv in the data directory.
#include "govname_select_core.hpp"
#include "../file_write.hpp"
#include "modules.hpp"

#include <atomic>
#include <memory>
#include <sstream>
#include <string>

extern "C" {
// requests = calls, hits = calls answered by the module, verifications = calls checked against the game's walk,
// mismatches = checked calls where the game stored another entry, skips = entries left out by a false test, misses =
// entries the module walked with the game's calls, duplicateKeys = test evaluations reused within a call,
// cacheDisabled = 1 after a mismatch in "on", mode = 1 on / 2 verify.
__declspec(dllexport) sb::Stats EU4SB_GovnameSelectStats = SB_STATS_INIT;
}

namespace {

namespace gs = sb::govname_select;

using AccessFn = void* (*)();

anvil::Change g_walkSite, g_doneSite;
std::uintptr_t g_done = 0;
AccessFn g_access = nullptr;
bool g_verifyOnly = false;
std::wstring* g_dir = nullptr;
std::vector<gs::LeafKind>* g_kinds = nullptr;
const void* g_andVtable = nullptr;
const void* g_orVtable = nullptr;
SRWLOCK g_buildLock = SRWLOCK_INIT;
std::atomic<const gs::Index*> g_index{nullptr};  // published indexes are never freed: another thread may read one
std::atomic<LONG64> g_testsRun{0};
std::atomic<LONG> g_indexEntries{0}, g_indexGuarded{0}, g_indexTests{0}, g_indexTestObjects{0};

constexpr DWORD kWriteEveryMs = 5000;
constexpr std::uint32_t kCheckEvery = 256;
constexpr std::uintptr_t kScope = 0x30;    // the scope the walk evaluates with: rsp + 0x30 at 0x3165D0
constexpr std::uintptr_t kName = 0x2720;   // the country's government name entry
constexpr std::uintptr_t kVector = 0x10;   // the entry vector in the entry database: begin, end at +0x18

thread_local gs::Answers t_answers;
thread_local std::uint32_t t_sequence = 0;
thread_local bool t_pending = false;        // a check waits for the game's walk to end
thread_local const void* t_expected = nullptr;

const gs::Index* IndexFor(const void* const* begin, const void* const* end) {
    const gs::Index* index = g_index.load(std::memory_order_acquire);
    if (index != nullptr && index->begin == begin && index->end == end) return index;
    AcquireSRWLockExclusive(&g_buildLock);
    index = g_index.load(std::memory_order_acquire);
    if (index == nullptr || index->begin != begin || index->end != end) {
        try {
            gs::Builder builder(*g_kinds, g_andVtable, g_orVtable);
            index = new gs::Index(builder.Build(begin, end));
            g_index.store(index, std::memory_order_release);
            g_indexEntries = static_cast<LONG>(index->entries.size());
            g_indexGuarded = static_cast<LONG>(index->guardedEntries);
            g_indexTests = static_cast<LONG>(index->tests.size());
            g_indexTestObjects = static_cast<LONG>(index->testObjects);
        } catch (...) {
            index = nullptr;
        }
    }
    ReleaseSRWLockExclusive(&g_buildLock);
    return index;
}

void Count(const gs::Counts& counts) {
    sb::Stats& s = EU4SB_GovnameSelectStats;
    InterlockedAdd64(&s.skips, static_cast<LONG64>(counts.skipped));
    InterlockedAdd64(&s.misses, static_cast<LONG64>(counts.walked));
    InterlockedAdd64(&s.duplicateKeys, static_cast<LONG64>(counts.testsReused));
    g_testsRun.fetch_add(static_cast<LONG64>(counts.testsRun), std::memory_order_relaxed);
}

// 0x3165D0: the walk starts.
void AtWalk(anvil::Cpu& cpu) noexcept {
    sb::Stats& s = EU4SB_GovnameSelectStats;
    t_pending = false;
    InterlockedIncrement64(&s.requests);
    if (s.cacheDisabled != 0) return;
    try {
        auto* db = static_cast<unsigned char*>(g_access());
        const auto* begin = *reinterpret_cast<const void* const* const*>(db + kVector);
        const auto* end = *reinterpret_cast<const void* const* const*>(db + kVector + 8);
        const gs::Index* index = IndexFor(begin, end);
        if (index == nullptr) return;
        auto* scope = reinterpret_cast<void*>(cpu.rsp + kScope);
        auto* country = reinterpret_cast<unsigned char*>(cpu.r13);
        gs::Counts counts;
        const void* pick = gs::Select(*index, t_answers, scope, counts);
        Count(counts);
        if (g_verifyOnly || (++t_sequence % kCheckEvery) == 0) {
            // The game's walk runs next; 0x316638 compares. Without a match the game keeps the name it stored.
            t_expected = pick != nullptr ? pick : *reinterpret_cast<const void* const*>(country + kName);
            t_pending = true;
            InterlockedIncrement64(&s.verifications);
            return;
        }
        if (pick != nullptr) *reinterpret_cast<const void**>(country + kName) = pick;
        InterlockedIncrement64(&s.hits);
        cpu.rip = g_done;
    } catch (...) {
        t_pending = false;  // the game's walk
    }
}

// 0x316638: the walk ended (the game's, or the module's resume).
void AtDone(anvil::Cpu& cpu) noexcept {
    if (!t_pending) return;
    t_pending = false;
    const auto* country = reinterpret_cast<const unsigned char*>(cpu.r13);
    if (*reinterpret_cast<const void* const*>(country + kName) == t_expected) return;
    sb::Stats& s = EU4SB_GovnameSelectStats;
    InterlockedIncrement64(&s.mismatches);
    if (!g_verifyOnly && InterlockedExchange(&s.cacheDisabled, 1) == 0)
        sb::Log(ANVIL_LOG_WARNING, "govname_select: picked another government name than the game; back to the game's walk");
}

void WriteFile() {
    const sb::Stats& s = EU4SB_GovnameSelectStats;
    try {
        std::ostringstream out;
        out << "mode\tcalls\tanswered\tverifications\tmismatches\tentries_skipped\tentries_walked\ttests_run\t"
               "tests_reused\tdisabled\tindex_entries\tindex_guarded\tindex_tests\tindex_test_objects\n"
            << (g_verifyOnly ? "verify" : "on") << "\t" << s.requests << "\t" << s.hits << "\t" << s.verifications
            << "\t" << s.mismatches << "\t" << s.skips << "\t" << s.misses << "\t" << g_testsRun.load() << "\t"
            << s.duplicateKeys << "\t" << s.cacheDisabled << "\t" << g_indexEntries.load() << "\t"
            << g_indexGuarded.load() << "\t" << g_indexTests.load() << "\t" << g_indexTestObjects.load() << "\n";
        sb::ReplaceFileWith(*g_dir + L"\\govname_select.tsv", out.str());
    } catch (...) {
    }
}

DWORD WINAPI WriterThread(void*) {
    LONG64 written = -1;
    for (;;) {
        Sleep(kWriteEveryMs);
        if (EU4SB_GovnameSelectStats.requests != written) {
            written = EU4SB_GovnameSelectStats.requests;
            WriteFile();
        }
    }
}

}  // namespace

namespace sb {

bool InstallGovnameSelect(anvil::Host& host, Mode mode) {
    if (mode == Mode::Off) return false;
    g_verifyOnly = mode == Mode::Verify;
    try {
        g_dir = new std::wstring(host.data_dir().wstring());
        // The tests whose answers the module reuses within a call, with their object sizes (what each factory
        // allocates) and the order the guards are checked in.
        g_kinds = new std::vector<gs::LeafKind>{
            {host.data(sym::govname_tag_vtable), 0x88, 0},
            {host.data(sym::govname_government_vtable), 0x98, 1},
            {host.data(sym::govname_primary_culture_vtable), 0xD0, 2},
            {host.data(sym::govname_culture_vtable), 0xD0, 2},
            {host.data(sym::govname_culture_group_vtable), 0xD0, 2},
            {host.data(sym::govname_religion_vtable), 0xE0, 2},
            {host.data(sym::govname_religion_group_vtable), 0xD0, 2},
            {host.data(sym::govname_reform_vtable), 0x90, 3},
            {host.data(sym::govname_country_flag_vtable), 0x90, 4},
            {host.data(sym::govname_country_modifier_vtable), 0x90, 4},
        };
    } catch (...) {
        return false;
    }
    g_andVtable = host.data(sym::govname_and_vtable);
    g_orVtable = host.data(sym::govname_or_vtable);
    g_access = host.function(sym::govname_entries);
    g_done = reinterpret_cast<std::uintptr_t>(host.address(sym::govname_walk_done));
    Undo undo;
    g_doneSite = host.mid_hook(sym::govname_walk_done, &AtDone);
    undo.add(g_doneSite);
    // Last: until it is in place every walk is the game's.
    g_walkSite = host.mid_hook(sym::govname_walk, &AtWalk);
    undo.add(g_walkSite);
    undo.keep();
    InterlockedExchange(&EU4SB_GovnameSelectStats.mode, g_verifyOnly ? 2 : 1);
    InterlockedExchange(&EU4SB_GovnameSelectStats.initialized, 1);
    HANDLE thread = CreateThread(nullptr, 0, WriterThread, nullptr, 0, nullptr);
    if (thread != nullptr) {
        SetThreadDescription(thread, L"bellows govname_select writer");
        CloseHandle(thread);
    }
    Log(ANVIL_LOG_INFO, "govname_select: %s the government name walk", g_verifyOnly ? "verifying" : "indexing");
    return true;
}

}  // namespace sb
