// army_search_memo's second part: the rough travel-time estimate of the path search (0x96C400), the A* estimate
// between two provinces, with one double sqrt instead of the game's Newton loop of idivs (rough_travel_core.hpp).
// Its callers are the path search 0x96C520, once per node it opens, and the AI's invasion-army search 0x14E3D0.
//
// The hook replaces the whole function. It reads the two pixels and the map width as the game does and writes
// the same value. The game's integers leave MXCSR as it was, so the hook puts the precision flag back when the
// sqrt set it; with the precision exception unmasked (never in the game), or no map, the game's function runs.
//
// It shares army_search_memo's switch. "verify" runs the game's function on every call and compares its value
// with the hook's (the game's value stays); "on" does that for every 1024th call of a thread and goes back to the
// game's function for good after a difference. A background thread writes the counters every 5 s to
// rough_travel.tsv in the data directory.
#include "modules.hpp"
#include "../file_write.hpp"
#include "rough_travel_core.hpp"

#include <immintrin.h>

#include <sstream>
#include <string>

extern "C" {
// requests = calls (counted in steps of 4096 per thread), hits = calls answered by the hook, skips = calls left
// to the game, verifications = calls compared, mismatches = differences, cacheDisabled = 1 after a difference in
// "on", mode = 1 on / 2 verify.
__declspec(dllexport) sb::Stats EU4SB_RoughTravelStats = SB_STATS_INIT;
}

namespace {

namespace rough = sb::rough;

using EstimateFn = std::int32_t* (*)(std::int32_t* out, void* from, void* to);

constexpr LONG64 kFlushEvery = 4096;
constexpr DWORD kWriteEveryMs = 5000;
constexpr unsigned kMxcsrPrecisionFlag = 0x20, kMxcsrPrecisionMask = 0x1000;

anvil::HookOf<sym::rough_travel> g_hook;
EstimateFn g_next = nullptr;
const unsigned char* const* g_map = nullptr;
bool g_verifyOnly = false;
volatile LONG64 g_gameTicks = 0, g_ownTicks = 0;
std::wstring* g_dir = nullptr;

struct ThreadState {
    LONG64 calls = 0, hits = 0, skips = 0;
};
thread_local ThreadState t_state;

void Flush(ThreadState& s) {
    InterlockedExchangeAdd64(&EU4SB_RoughTravelStats.requests, s.calls);
    InterlockedExchangeAdd64(&EU4SB_RoughTravelStats.hits, s.hits);
    InterlockedExchangeAdd64(&EU4SB_RoughTravelStats.skips, s.skips);
    s.calls = s.hits = s.skips = 0;
}

std::uint32_t PixelOf(const void* province) noexcept {
    return rough::At<std::uint32_t>(rough::At<const void*>(province, rough::kProvinceRecord), rough::kRecordPixel);
}

std::int32_t* Detour(std::int32_t* out, void* from, void* to) {
    ThreadState& s = t_state;
    if (++s.calls >= kFlushEvery) Flush(s);
    const unsigned char* map = *g_map;
    const unsigned mxcsr = _mm_getcsr();
    if (EU4SB_RoughTravelStats.cacheDisabled != 0 || map == nullptr || (mxcsr & kMxcsrPrecisionMask) == 0) {
        ++s.skips;
        return g_next(out, from, to);
    }
    const bool check = g_verifyOnly || (s.calls & 1023) == 0;
    const LONG64 start = check ? sb::Ticks() : 0;
    const std::int32_t value =
        rough::Estimate(PixelOf(from), PixelOf(to), rough::At<std::int32_t>(map, rough::kMapWidth));
    if ((mxcsr & kMxcsrPrecisionFlag) == 0) _mm_setcsr(mxcsr);
    if (!check) {
        ++s.hits;
        *out = value;
        return out;
    }
    const LONG64 middle = sb::Ticks();
    std::int32_t* result = g_next(out, from, to);
    InterlockedExchangeAdd64(&g_gameTicks, sb::Ticks() - middle);
    InterlockedExchangeAdd64(&g_ownTicks, middle - start);
    InterlockedIncrement64(&EU4SB_RoughTravelStats.verifications);
    if (*out != value) {
        InterlockedIncrement64(&EU4SB_RoughTravelStats.mismatches);
        if (!g_verifyOnly && InterlockedExchange(&EU4SB_RoughTravelStats.cacheDisabled, 1) == 0)
            sb::Log(ANVIL_LOG_WARNING, "army_search_memo: a rough travel-time estimate differed from the game's; back to the game's function");
    }
    return result;
}

void WriteFile() {
    const sb::Stats& s = EU4SB_RoughTravelStats;
    try {
        std::ostringstream out;
        const double ms = sb::TicksToMs(1);
        out << "mode\tcalls\tcomputed\tleft\tverifications\tmismatches\tdisabled\tgame_ms\town_ms\n"
            << (g_verifyOnly ? "verify" : "on") << "\t" << s.requests << "\t" << s.hits << "\t" << s.skips << "\t"
            << s.verifications << "\t" << s.mismatches << "\t" << s.cacheDisabled << "\t" << g_gameTicks * ms << "\t"
            << g_ownTicks * ms << "\n";
        sb::ReplaceFileWith(*g_dir + L"\\rough_travel.tsv", out.str());
    } catch (...) {
    }
}

DWORD WINAPI WriterThread(void*) {
    LONG64 written = -1;
    for (;;) {
        Sleep(kWriteEveryMs);
        const LONG64 now = EU4SB_RoughTravelStats.requests + EU4SB_RoughTravelStats.verifications;
        if (now != written) {
            written = now;
            WriteFile();
        }
    }
}

}  // namespace

namespace sb {

bool InstallRoughTravel(anvil::Host& host, Mode mode) {
    if (mode == Mode::Off) return false;
    g_verifyOnly = mode == Mode::Verify;
    try {
        g_dir = new std::wstring(host.data_dir().wstring());
    } catch (...) {
        return false;
    }
    g_map = host.data(sym::rough_travel_map);
    host.hook(g_hook, sym::rough_travel, &Detour);
    g_next = g_hook.next_pointer();
    InterlockedExchange(&EU4SB_RoughTravelStats.mode, g_verifyOnly ? 2 : 1);
    InterlockedExchange(&EU4SB_RoughTravelStats.initialized, 1);
    HANDLE thread = CreateThread(nullptr, 0, WriterThread, nullptr, 0, nullptr);
    if (thread != nullptr) {
        SetThreadDescription(thread, L"bellows rough_travel writer");
        CloseHandle(thread);
    }
    Log(ANVIL_LOG_INFO, "army_search_memo: %s the path search's travel-time estimate with one sqrt",
        g_verifyOnly ? "verifying" : "computing");
    return true;
}

void ReportRoughTravel() {
    Flush(t_state);
    WriteFile();
    LogStats("army_search_memo rough", EU4SB_RoughTravelStats);
}

}  // namespace sb
