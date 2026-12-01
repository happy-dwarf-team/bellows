// Parallel first-open warm-up with a learned access profile per mod set
// (ported from the lab's startup_open_warmup.inc; lab docs: docs/startup-cold-start.md).
//
// After a reboot (and after a Defender signature update) the first open of
// every existing game file costs ~4.5 ms while a repeated open costs ~0.04 ms;
// the game's opens are serialized by PhysFS, so ~11.5 k first opens put ~50 s
// on the critical path of a cold start. Worker threads open and immediately
// close each listed file with the game's parameters, earliest-needed first,
// outside the PhysFS lock; nothing is read or changed. Workers stop when the
// game is ready.
//
// List choice (key = game build + hash of dlc_load.json):
//   1. <data>/profiles/<key>.txt — learned on previous starts with this mod set;
//   2. otherwise <plugin>/profiles/<build>.txt (shipped base layer, game files)
//      plus the "all" list of the enabled mods' folders, or the full "all"
//      list when no base layer is shipped.
// Learning: the game's CreateFileW import (through Anvil) records successful
// GENERIC_READ/OPEN_EXISTING opens until the game is ready; then the list is
// merged with the previous one (this run's first-use order first) and saved.
// The table of recorded opens (kLearnCapacity rows of 524 bytes, 32.75 MiB) is
// only reserved: each row's pages are committed when it is written, and the
// whole table is decommitted once learning has ended, so the session does not
// keep it.
#include "modules.hpp"

#include "access_profile.hpp"
#include "open_warmup_core.hpp"

#include <memory>
#include <string>
#include <vector>

namespace {

namespace profile = sb::profile;
namespace warmup = sb::warmup;

constexpr std::size_t kLearnCapacity = 65536;

using CreateFileWFn = HANDLE(WINAPI*)(LPCWSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
using warmup::LearnRecord;

std::vector<std::wstring>* g_paths = nullptr;
volatile LONG g_next = 0;
volatile LONG g_running = 0;
std::int64_t g_startQpc = 0;
std::int64_t g_frequency = 1;
unsigned g_threads = sb::profile::kWorkers;  // set when the workers start

CreateFileWFn g_realCreateFileW = nullptr;  // the rest of the import's chain
anvil::FunctionHook<HANDLE(LPCWSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE)> g_createFileHook;
LearnRecord* g_learn = nullptr;
volatile LONG g_learnNext = 0;
volatile LONG g_learnStopped = 0;
// Hook calls between their check of g_learnStopped and the end of their row: FinishOpenWarmup waits for
// none before it reads the rows and decommits the table.
volatile LONG g_learnWriters = 0;
// The table is committed in 64 KiB chunks as rows reach them; a flag per chunk saves the system call
// for the rows that follow.
constexpr std::size_t kLearnBytes = sizeof(warmup::LearnRecord) * kLearnCapacity;
constexpr std::size_t kCommitChunk = 64 * 1024;
volatile LONG g_chunkCommitted[(kLearnBytes + kCommitChunk - 1) / kCommitChunk] = {};
std::wstring* g_gameDir = nullptr;
std::wstring* g_profileTarget = nullptr;  // set by the starter thread
std::wstring* g_dataDir = nullptr;
std::wstring* g_pluginDir = nullptr;
const char* g_buildId = nullptr;
volatile LONG g_listSource = 0;  // 1 learned, 2 base + mods, 3 all

// Commits the chunks that hold row `index`; false when the system refuses the commit.
bool CommitRow(LONG index) noexcept {
    auto* base = reinterpret_cast<unsigned char*>(g_learn);
    const std::size_t from = static_cast<std::size_t>(index) * sizeof(LearnRecord);
    for (std::size_t chunk = from / kCommitChunk; chunk <= (from + sizeof(LearnRecord) - 1) / kCommitChunk; ++chunk) {
        if (InterlockedCompareExchange(&g_chunkCommitted[chunk], 0, 0) != 0) continue;
        const std::size_t start = chunk * kCommitChunk;
        const std::size_t bytes = kLearnBytes - start < kCommitChunk ? kLearnBytes - start : kCommitChunk;
        if (VirtualAlloc(base + start, bytes, MEM_COMMIT, PAGE_READWRITE) == nullptr) return false;
        InterlockedExchange(&g_chunkCommitted[chunk], 1);
    }
    return true;
}

}  // namespace

extern "C" {
// Warm-up: requests = list entries, hits = opened, misses = failed opens, skips
// = not tried (ready reached), verifications = warm-up wall time in ms,
// duplicateKeys = worker threads, mode = list source (1 learned, 2 base+mods,
// 3 all), initialized = 1 when all workers finished.
__declspec(dllexport) sb::Stats EU4SB_OpenWarmupStats = SB_STATS_INIT;
// Learning: requests = game read opens recorded, hits = entries written,
// skips = opens not recorded (table full), initialized = 1 when written,
// cacheDisabled = 1 when writing failed.
__declspec(dllexport) sb::Stats EU4SB_OpenWarmupLearn = SB_STATS_INIT;
}

extern "C" HANDLE WINAPI SB_LearnCreateFileW(LPCWSTR path, DWORD access, DWORD share, LPSECURITY_ATTRIBUTES security,
                                             DWORD disposition, DWORD flags, HANDLE templateFile) {
    const HANDLE result = g_realCreateFileW(path, access, share, security, disposition, flags, templateFile);
    const DWORD error = GetLastError();
    if (warmup::Recorded(result, path, access, disposition)) {
        InterlockedIncrement(&g_learnWriters);
        if (InterlockedCompareExchange(&g_learnStopped, 0, 0) == 0) {
            const LONG index = InterlockedIncrement(&g_learnNext) - 1;
            if (index >= 0 && static_cast<std::size_t>(index) < kLearnCapacity && CommitRow(index)) {
                warmup::Record(g_learn[index], path);
                sb::Increment(&EU4SB_OpenWarmupLearn.requests);
            } else {
                sb::Increment(&EU4SB_OpenWarmupLearn.skips);
            }
        }
        InterlockedDecrement(&g_learnWriters);
    }
    SetLastError(error);
    return result;
}

namespace {

DWORD WINAPI Worker(LPVOID) {
    const LONG count = static_cast<LONG>(g_paths->size());
    for (;;) {
        const LONG index = InterlockedIncrement(&g_next) - 1;
        if (index >= count) break;
        if (sb::ReadyReached()) {
            sb::Increment(&EU4SB_OpenWarmupStats.skips);
            continue;
        }
        if (warmup::OpenAhead((*g_paths)[static_cast<std::size_t>(index)])) {
            sb::Increment(&EU4SB_OpenWarmupStats.hits);
        } else {
            sb::Increment(&EU4SB_OpenWarmupStats.misses);
        }
    }
    if (InterlockedDecrement(&g_running) == 0) {
        LARGE_INTEGER now{};
        QueryPerformanceCounter(&now);
        InterlockedExchange64(&EU4SB_OpenWarmupStats.verifications, (now.QuadPart - g_startQpc) * 1000 / g_frequency);
        InterlockedExchange(&EU4SB_OpenWarmupStats.initialized, 1);
    }
    return 0;
}

void StartWorkers() {
    InterlockedExchange64(&EU4SB_OpenWarmupStats.requests, static_cast<LONG64>(g_paths->size()));
    LARGE_INTEGER frequency{}, now{};
    QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&now);
    g_frequency = frequency.QuadPart ? frequency.QuadPart : 1;
    g_startQpc = now.QuadPart;
    g_threads = profile::WorkersFor(*g_gameDir);
    g_running = static_cast<LONG>(g_threads);
    unsigned started = 0;
    for (unsigned index = 0; index < g_threads; ++index) {
        if (HANDLE worker = CreateThread(nullptr, 0, &Worker, nullptr, 0, nullptr)) {
            CloseHandle(worker);
            ++started;
        }
    }
    for (unsigned index = started; index < g_threads; ++index) InterlockedDecrement(&g_running);
    InterlockedExchange64(&EU4SB_OpenWarmupStats.duplicateKeys, static_cast<LONG64>(started));
}

// Builds the list (file system scan may take a while) off the game's main thread.
DWORD WINAPI Starter(LPVOID) {
    try {
        const std::wstring user = profile::UserDirectory();
        std::string json;
        if (user.empty() || !profile::ReadWhole(user + L"\\dlc_load.json", json, 1 << 20)) {
            // A new -userdir folder has no playset yet: expected, and access_profile already says so.
            sb::Log(profile::UserDirMissing(GetCommandLineW()) ? ANVIL_LOG_INFO : ANVIL_LOG_WARNING,
                    "open_warmup: dlc_load.json not found; warm-up skipped");
            return 0;
        }
        const std::wstring dir = *g_dataDir + L"\\profiles";
        CreateDirectoryW(dir.c_str(), nullptr);
        auto* target = new std::wstring(dir + L"\\" + profile::ProfileKey(g_buildId, json) + L".txt");
        std::vector<std::wstring> lines;
        const std::wstring basePath = *g_pluginDir + L"\\profiles\\" + profile::Widen(g_buildId) + L".txt";
        const LONG source = warmup::ChooseList(*target, basePath, [&](bool skipGame) {
            return profile::BuildAllList(*g_gameDir, user, profile::ParseEnabledMods(json), skipGame);
        }, lines);
        for (const auto& line : lines) g_paths->push_back(profile::FromStored(line, *g_gameDir));
        InterlockedExchangePointer(reinterpret_cast<void* volatile*>(&g_profileTarget), target);
        InterlockedExchange(&g_listSource, source);
        InterlockedExchange(&EU4SB_OpenWarmupStats.mode, source);
        if (!g_paths->empty()) StartWorkers();
    } catch (...) {
        sb::Log(ANVIL_LOG_WARNING, "open_warmup: list could not be built; warm-up skipped");
    }
    return 0;
}

}  // namespace

namespace sb {

bool InstallOpenWarmup(anvil::Host& host, Mode mode) {
    if (mode == Mode::Off) return false;
    wchar_t exe[MAX_PATH * 2] = {};
    const DWORD length = GetModuleFileNameW(nullptr, exe, static_cast<DWORD>(std::size(exe)));
    if (length == 0 || length >= std::size(exe)) return false;
    try {
        g_gameDir = new std::wstring(exe, length);
        g_gameDir->resize(g_gameDir->find_last_of(L'\\'));
        g_dataDir = new std::wstring(host.data_dir().wstring());
        g_pluginDir = new std::wstring(host.plugin_dir().wstring());
        g_paths = new std::vector<std::wstring>();
        g_paths->reserve(16384);
    } catch (...) {
        return false;
    }
    g_buildId = host.game().build_id;  // set: symbols.toml names the build
    g_learn = static_cast<LearnRecord*>(VirtualAlloc(nullptr, sizeof(LearnRecord) * kLearnCapacity, MEM_RESERVE, PAGE_READWRITE));
    if (g_learn != nullptr) {
        try {
            host.replace_import(g_createFileHook, "KERNEL32.dll", "CreateFileW", &SB_LearnCreateFileW);
            g_realCreateFileW = g_createFileHook.next_pointer();
            InterlockedExchange(&EU4SB_OpenWarmupLearn.mode, 1);
        } catch (const anvil::Error& e) {
            Log(ANVIL_LOG_WARNING, "open_warmup: learning off (%s)", e.what());
        }
    }
    HANDLE starter = CreateThread(nullptr, 0, &Starter, nullptr, 0, nullptr);
    if (starter == nullptr) {
        g_createFileHook.remove();
        return false;
    }
    CloseHandle(starter);
    return true;
}

namespace {

// Merges the rows recorded so far with the saved profile and writes it, when the starter set a profile.
void SaveLearnedProfile() {
    const auto* target = static_cast<const std::wstring*>(
        InterlockedCompareExchangePointer(reinterpret_cast<void* volatile*>(&g_profileTarget), nullptr, nullptr));
    if (target == nullptr) return;
    const LONG claimed = InterlockedCompareExchange(&g_learnNext, 0, 0);
    const std::size_t rows = static_cast<std::size_t>(claimed) < kLearnCapacity ? static_cast<std::size_t>(claimed) : kLearnCapacity;
    // A claimed row whose commit failed was never written: committed here it reads as not done (zero).
    if (rows != 0 && VirtualAlloc(g_learn, sizeof(LearnRecord) * rows, MEM_COMMIT, PAGE_READWRITE) == nullptr) {
        InterlockedExchange(&EU4SB_OpenWarmupLearn.cacheDisabled, 1);
        return;
    }
    try {
        const auto paths = warmup::RecordedPaths(g_learn, claimed, kLearnCapacity);
        std::string previousText;
        std::vector<std::wstring> previous;
        if (profile::ReadWhole(*target, previousText)) previous = profile::ParseList(previousText);
        const auto merged = profile::UniqueStored(paths, *g_gameDir, previous);
        if (!merged.empty() && profile::WriteList(*target, merged)) {
            InterlockedExchange64(&EU4SB_OpenWarmupLearn.hits, static_cast<LONG64>(merged.size()));
            InterlockedExchange(&EU4SB_OpenWarmupLearn.initialized, 1);
        } else {
            InterlockedExchange(&EU4SB_OpenWarmupLearn.cacheDisabled, 1);
        }
    } catch (...) {
        InterlockedExchange(&EU4SB_OpenWarmupLearn.cacheDisabled, 1);
    }
}

}  // namespace

// Called after the game-ready event: stop learning, save the merged profile and return the table's pages.
void FinishOpenWarmup() {
    if (g_learn == nullptr || EU4SB_OpenWarmupLearn.mode == 0) return;
    // Learning ends at ready also when there is no profile to save it to (no dlc_load.json, or the starter
    // is still building its list): otherwise every later open of the session would claim a row.
    InterlockedExchange(&g_learnStopped, 1);
    // Calls that passed the check before it finish their row; later ones see the stop and write nothing.
    while (InterlockedCompareExchange(&g_learnWriters, 0, 0) != 0) Sleep(1);
    SaveLearnedProfile();
    // Nothing writes the table any more: its pages go back (the address range stays reserved).
    VirtualFree(g_learn, kLearnBytes, MEM_DECOMMIT);
    for (auto& chunk : g_chunkCommitted) InterlockedExchange(&chunk, 0);
}

void ReportOpenWarmup() {
    const Stats& s = EU4SB_OpenWarmupStats;
    if (s.mode == 0) return;
    static const char* const kSources[] = {"none", "learned profile", "base layer + mods", "all list"};
    Log(ANVIL_LOG_INFO, "open_warmup: %s, %lld entries, %lld opened, %lld failed, %lld not tried, %lld threads, %s %lld ms",
        kSources[s.mode >= 0 && s.mode <= 3 ? s.mode : 0], s.requests, s.hits, s.misses, s.skips, s.duplicateKeys,
        s.initialized ? "finished in" : "still running after", s.verifications);
    const Stats& l = EU4SB_OpenWarmupLearn;
    Log(ANVIL_LOG_INFO, "open_warmup learning: %lld opens recorded, profile %s (%lld entries)", l.requests,
        l.initialized ? "saved" : (l.cacheDisabled ? "NOT saved" : "not written"), l.hits);

    static const char* const kProfiles[] = {"learned", "base_and_mods", "all_list"};
    if (s.mode >= 1 && s.mode <= 3) bench::Get().set_enum("open_warmup.profile", kProfiles[s.mode - 1]);
    bench::Get().set("open_warmup.entries", s.requests);
    bench::Get().set("open_warmup.opened", s.hits);
    bench::Get().set("open_warmup.failed", s.misses);
    bench::Get().set("open_warmup.not_tried", s.skips);
    bench::Get().set("open_warmup.threads", s.duplicateKeys);
    if (s.initialized) bench::Get().set("open_warmup.finish_time", s.verifications);
    if (l.mode != 0) {
        bench::Get().set("open_warmup.learn_recorded", l.requests);
        bench::Get().set("open_warmup.learn_dropped", l.skips);
        bench::Get().set("open_warmup.profile_saved", l.initialized != 0);
        bench::Get().set("open_warmup.profile_entries", l.hits);
    }
    // The warm-up opened the game's files ahead of it: their wall time per file is the start's open cost.
    if (s.initialized && s.hits > 0) {
        bench::Get().open_cost(static_cast<std::uint64_t>(s.hits), static_cast<double>(s.verifications));
    }
    // No learned profile for this mod set yet: this start builds it.
    if (s.mode == 2 || s.mode == 3) bench::NewModSet();
}

}  // namespace sb
