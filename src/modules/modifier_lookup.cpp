// modifier_merge's second hook: the value lookup of a modifier list, 0x8E6BD0, with the scan of
// modifier_lookup_core.hpp (SSE2, eight entries per step) instead of the game's one entry per step. The id's
// value object, when the definitions table has one, is called exactly as the game calls it.
//
// It shares modifier_merge's switch and check. "verify" runs the game's function on every call it covers
// and returns its answer, counts calls whose fast value differed, and records how long the scanned lists
// were. "on" answers itself and compares every 1024th covered call of a thread with the game's function,
// going back to the game's function for good after a difference. Calls with a value object are answered
// but never compared (the object would run twice), and a negative id or a null list goes to the game's
// function. The counters are per thread and added up every 4096 calls, because the function runs millions
// of times a day on every simulation thread. A background thread writes them every 5 s to
// modifier_lookup.tsv in the data directory.
#include "modules.hpp"
#include "../file_write.hpp"
#include "modifier_lookup_core.hpp"

#include <sstream>
#include <string>

extern "C" {
// requests = covered calls (counted in steps of 4096 per thread in "on"), hits = calls answered by the module,
// skips = calls with a value object (answered, not compared), misses = calls left to the game's function
// (null list, negative id, after a difference), verifications = calls compared, mismatches = differences,
// cacheDisabled = 1 after a difference in "on", mode = 1 on / 2 verify.
__declspec(dllexport) sb::Stats EU4SB_ModifierLookupStats = SB_STATS_INIT;
}

namespace {

using LookupFn = std::int32_t* (*)(const void* list, std::int32_t* out, std::int32_t id);
using ValueObjectFn = void (*)(void* object, std::int32_t* out, const void* list, std::int32_t* value);

constexpr std::size_t kDefinitionStride = 0x60, kDefinitionValueObject = 0x40;
constexpr LONG64 kFlushEvery = 4096;
constexpr DWORD kWriteEveryMs = 5000;

anvil::HookOf<sym::modifier_value> g_hook;
LookupFn g_next = nullptr;
const unsigned char* const* g_definitions = nullptr;
bool g_verifyOnly = false;
volatile LONG g_disabled = 0;
// Scanned lists by length (verify): <= 8, <= 32, <= 128, <= 512, more; and the entries they hold.
volatile LONG64 g_lengths[5] = {}, g_scannedEntries = 0, g_denseCalls = 0;
volatile LONG64 g_gameTicks = 0, g_fastTicks = 0;
std::wstring* g_dir = nullptr;

struct ThreadCounters {
    LONG64 calls = 0, hits = 0, skips = 0;
};
thread_local ThreadCounters t_counters;

void Flush(ThreadCounters& c) {
    InterlockedExchangeAdd64(&EU4SB_ModifierLookupStats.requests, c.calls);
    InterlockedExchangeAdd64(&EU4SB_ModifierLookupStats.hits, c.hits);
    InterlockedExchangeAdd64(&EU4SB_ModifierLookupStats.skips, c.skips);
    c = {};
}

void* ValueObject(std::int32_t id) {
    const unsigned char* table = *g_definitions;
    const std::uint64_t at = static_cast<std::uint64_t>(static_cast<std::uint32_t>(id)) * kDefinitionStride + kDefinitionValueObject;
    return sb::Read<void*>(table, at);
}

std::int32_t* Answer(const unsigned char* list, std::int32_t* out, std::int32_t value, void* object) {
    if (object != nullptr) {
        (*static_cast<ValueObjectFn* const*>(object))[1](object, out, list, &value);
        return out;
    }
    *out = value;
    return out;
}

void Record(bool dense, std::int32_t count, std::int32_t id) {
    if (dense && id <= sb::kModStaticEnd) {
        InterlockedIncrement64(&g_denseCalls);
        return;
    }
    const std::int64_t n = count > 0 ? count : 0;
    InterlockedIncrement64(&g_lengths[n <= 8 ? 0 : n <= 32 ? 1 : n <= 128 ? 2 : n <= 512 ? 3 : 4]);
    InterlockedExchangeAdd64(&g_scannedEntries, n);
}

std::int32_t* Detour(const void* listPtr, std::int32_t* out, std::int32_t id) {
    if (listPtr == nullptr || id < 0 || g_disabled != 0) {
        InterlockedIncrement64(&EU4SB_ModifierLookupStats.misses);
        return g_next(listPtr, out, id);
    }
    const auto* list = static_cast<const unsigned char*>(listPtr);
    const bool dense = sb::Read<std::uint8_t>(list, sb::kModDense) != 0;
    const auto* entries = sb::Read<const std::int32_t*>(list, sb::kModEntries);
    const std::int32_t count = sb::Read<std::int32_t>(list, sb::kModCount);
    ThreadCounters& c = t_counters;
    if (++c.calls >= kFlushEvery) Flush(c);
    void* object = ValueObject(id);
    const bool check = object == nullptr && (g_verifyOnly || (c.calls & 1023) == 0);
    if (check) {
        LONG64 start = sb::Ticks();
        const std::int32_t fast = sb::RawValue(dense, entries, count, id);
        InterlockedExchangeAdd64(&g_fastTicks, sb::Ticks() - start);
        start = sb::Ticks();
        std::int32_t* result = g_next(listPtr, out, id);
        InterlockedExchangeAdd64(&g_gameTicks, sb::Ticks() - start);
        InterlockedIncrement64(&EU4SB_ModifierLookupStats.verifications);
        if (g_verifyOnly) Record(dense, count, id);
        if (*out != fast) {
            InterlockedIncrement64(&EU4SB_ModifierLookupStats.mismatches);
            if (!g_verifyOnly && InterlockedExchange(&g_disabled, 1) == 0) {
                InterlockedExchange(&EU4SB_ModifierLookupStats.cacheDisabled, 1);
                sb::Log(ANVIL_LOG_WARNING, "modifier_merge: a modifier value differed from the game's; back to the game's lookup");
            }
        }
        return result;
    }
    if (g_verifyOnly) {  // a value object: the game answers, uncompared
        ++c.skips;
        return g_next(listPtr, out, id);
    }
    if (object != nullptr) ++c.skips;
    ++c.hits;
    return Answer(list, out, sb::RawValue(dense, entries, count, id), object);
}

void WriteFile() {
    const sb::Stats& s = EU4SB_ModifierLookupStats;
    try {
        std::ostringstream out;
        const double ms = sb::TicksToMs(1);
        out << "mode\trequests\thits\tvalue_objects\tleft_to_game\tverifications\tmismatches\tdisabled\tgame_ms\tfast_ms"
               "\tdense\tscan_le8\tscan_le32\tscan_le128\tscan_le512\tscan_gt512\tscanned_entries\n"
            << (g_verifyOnly ? "verify" : "on") << "\t" << s.requests << "\t" << s.hits << "\t" << s.skips << "\t"
            << s.misses << "\t" << s.verifications << "\t" << s.mismatches << "\t" << s.cacheDisabled << "\t"
            << g_gameTicks * ms << "\t" << g_fastTicks * ms << "\t" << g_denseCalls;
        for (LONG64 n : g_lengths) out << "\t" << n;
        out << "\t" << g_scannedEntries << "\n";
        sb::ReplaceFileWith(*g_dir + L"\\modifier_lookup.tsv", out.str());
    } catch (...) {
    }
}

DWORD WINAPI WriterThread(void*) {
    LONG64 written = -1;
    for (;;) {
        Sleep(kWriteEveryMs);
        const LONG64 now = EU4SB_ModifierLookupStats.requests + EU4SB_ModifierLookupStats.verifications;
        if (now != written) {
            written = now;
            WriteFile();
        }
    }
}

}  // namespace

namespace sb {

// modifier_value_scan (off by default): set before the modules install.
bool g_wanted = false;

void SetModifierLookup(bool on) { g_wanted = on; }

bool InstallModifierLookup(anvil::Host& host, Mode mode) {
    if (mode == Mode::Off || !g_wanted) return false;
    g_verifyOnly = mode == Mode::Verify;
    try {
        g_dir = new std::wstring(host.data_dir().wstring());
    } catch (...) {
        return false;
    }
    g_definitions = host.data(sym::modifier_definitions);
    host.hook(g_hook, sym::modifier_value, &Detour);
    g_next = g_hook.next_pointer();
    InterlockedExchange(&EU4SB_ModifierLookupStats.mode, g_verifyOnly ? 2 : 1);
    InterlockedExchange(&EU4SB_ModifierLookupStats.initialized, 1);
    HANDLE thread = CreateThread(nullptr, 0, WriterThread, nullptr, 0, nullptr);
    if (thread != nullptr) {
        SetThreadDescription(thread, L"bellows modifier_lookup writer");
        CloseHandle(thread);
    }
    Log(ANVIL_LOG_INFO, "modifier_merge: %s modifier value lookups with a vector scan", g_verifyOnly ? "verifying" : "speeding up");
    return true;
}

void ReportModifierLookup() {
    if (g_dir == nullptr) return;  // not installed (modifier_value_scan off, or the merge off)
    Flush(t_counters);  // the reporting thread's own; the others flush as they run
    WriteFile();
    LogStats("modifier_merge lookup", EU4SB_ModifierLookupStats);
}

}  // namespace sb
