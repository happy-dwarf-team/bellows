// conquer_scan (prototype, off by default): the AI's conquest list from the provinces whose value can be above 0.
//
// The AI's conquest list (0x187AD0) is rebuilt in a country's strategy recalculation, inside the serial daily
// country update. It values every province of the map in a parallel loop (0x191F30): each item calls
// 0x187C00(strategy, province) and appends (index, value) to a buffer when the value is above 0; the function
// then sorts the buffer by index and adds the entries in that order. On a big map most items return 0 at the
// first checks, and the time goes to the cache misses of those checks and to the pool.
//
// The module redirects the call of 0x191F30 (0x187B84). 0x187C00 returns 0 before it writes anything for a
// province whose template is not land, without a controller area, owned by the strategy's own country, or not
// discovered by it where the discovery test applies; and for every province of a free city's strategy that is
// not militarist (the tests in plugin/symbols.toml, conquer_value). The module keeps the land provinces once
// per province array, leaves out the others of these per call, and leaves the whole list empty in the free-city
// case. It runs the game's item for the provinces left one of two ways, with the same function, the same buffer
// and the same count:
// - serial: a loop on the calling thread, in index order, which prefetches the fields of the first checks a few
//   provinces ahead. It wins where the items are cheap and the pool's hand-out costs more than they do
//   (Anbennar's many small countries).
// - pool: the game's own parallel loop on an array of the provinces left; the item writes the position in that
//   array, which the module maps back to the province index (the mapping keeps the order). It wins where the
//   items are dear (the base game).
// It takes the way whose recent time per call is lower and tries the other every 16th call (WayChooser). The
// game's sort and the adding run as before.
//
// "verify" runs the game's parallel loop for every call as well, into the game's buffer (the game's answer is
// the one kept), and both ways into buffers of their own; it compares the three lists and checks that every
// left-out province is still not land. "on" does that for every 256th call and goes back to the game's loop for
// good after a difference. A background thread writes the counters every 5 s to conquer_scan.tsv in the data
// directory, with the time of each loop in a checked call by whether it ran first.
#include "modules.hpp"
#include "serial_loop.hpp"
#include "serial_loop_core.hpp"
#include "../file_write.hpp"

#include <intrin.h>

#include <sstream>
#include <string>
#include <vector>

extern "C" {
// requests = calls, hits = calls the module's loop answered, skips = calls left to the game (empty, or after a
// difference), verifications = checked calls, mismatches = checked calls whose lists differed (or a left-out
// province that became land), cacheDisabled = 1 after a difference in "on", mode = 1 on / 2 verify.
__declspec(dllexport) sb::Stats EU4SB_ConquerScanStats = SB_STATS_INIT;
}

namespace {

namespace sl = sb::serial_loop;
using Tv = sym::Types::conquer_value;

// The game's lambda, which the call passes by address (0x187AD0 builds it on its stack).
struct Capture {
    void* strategy;
    std::int32_t** count;
    sl::Pair** pairs;
};

anvil::FunctionHook<void(const void*, const void*)> g_fillSite;
void (*g_gameFill)(const void*, const void*) = nullptr;
Tv::Pointer g_value = nullptr;
sym::Types::free_city_test::Pointer g_freeCity = nullptr;
sym::Types::militarist_test::Pointer g_militarist = nullptr;
const unsigned char* const* g_state = nullptr;      // the game state's instance pointer
const unsigned char* const* g_countries = nullptr;  // the object whose + countries_offset is the country array
bool g_verifyOnly = false;
std::wstring* g_dir = nullptr;
constexpr DWORD kWriteEveryMs = 5000;
constexpr std::size_t kPrefetchDistance = 8;

volatile LONG64 g_provinces = 0, g_evaluated = 0, g_written = 0, g_loopTicks = 0, g_checked = 0, g_landChecks = 0;
volatile LONG64 g_prefiltered = 0, g_countryExits = 0;  // unchecked calls: provinces left out per call, empty lists
volatile LONG64 g_checkedPrefiltered = 0, g_checkedExits = 0;  // the same for the checked calls
volatile LONG64 g_wayCalls[2] = {}, g_wayTicks[2] = {};  // unchecked calls by way (WayChooser)
sl::OrderedTimes g_times;  // checked calls; updated on the calling thread under g_timesLock
sl::WayChooser g_way;      // under g_timesLock
SRWLOCK g_timesLock = SRWLOCK_INIT;

// The land provinces of the map, by the province array they were taken from.
SRWLOCK g_listLock = SRWLOCK_INIT;
void* const* g_listBegin = nullptr;
std::size_t g_listSize = 0;
std::vector<std::int32_t>* g_land = nullptr;

bool IsLand(const void* province) noexcept {
    const auto* tmpl = sb::Read<const unsigned char*>(province, Tv::template_offset);
    return ((sb::Read<std::uint8_t>(tmpl, Tv::land_flags_offset) >> Tv::land_bit) & 1) != 0;
}

// What the value function reads of the strategy, once per call. A negative tag index (never seen) turns the
// per-province tests and the free-city test off.
struct Call {
    void* strategy;
    sl::StrategyTag tag;
    bool filter;
};

Call ReadCall(void* strategy) noexcept {
    const sl::StrategyTag tag =
        sl::DecodeTag(sb::Read<std::uint64_t>(strategy, Tv::strategy_tag_offset), static_cast<std::uint8_t>(Tv::unscoped_tag_type));
    return {strategy, tag, tag.index >= 0};
}

// The value function's first tests after the land test (the list's): 0 without a controller area, for a
// province of the strategy's own country, and for one hidden from it whose discovery bitset lacks its tag.
bool ValueIsZero(const void* province, const Call& call) noexcept {
    if (!call.filter) return false;
    if (sb::Read<const void*>(province, Tv::controller_area_offset) == nullptr) return true;
    if (sl::TagIndex(sb::Read<std::uint64_t>(province, Tv::owner_offset)) == call.tag.index) return true;
    if (call.tag.discoveryApplies && (sb::Read<std::uint8_t>(province, Tv::hidden_flags_offset) & Tv::hidden_mask) != 0) {
        const auto* words = sb::Read<const std::uint32_t*>(province, Tv::discovered_offset);
        if (!sl::BitSet(words, static_cast<std::uint32_t>(call.tag.index))) return true;
    }
    return false;
}

// Whether every province's value is 0 for this strategy (the free-city case); calls the game's free-city and
// militarist tests, which only read, as its items would.
bool AllZero(const Call& call) {
    if (!call.filter) return false;
    const unsigned char* state = *g_state;
    const auto* begin = sb::Read<const std::int32_t*>(state, Tv::controllers_begin_offset);
    const auto* end = sb::Read<const std::int32_t*>(state, Tv::controllers_end_offset);
    const auto count = static_cast<std::int32_t>(end - begin);
    const std::int32_t ofTag = call.tag.index < count ? begin[call.tag.index] : 1;  // past the end: no exit
    return sl::AllZero(
        count, ofTag,
        [&] {
            const auto* countries = sb::Read<void* const*>(*g_countries, Tv::countries_offset);
            return g_freeCity(countries[call.tag.index]);
        },
        [&] { return g_militarist(call.strategy); });
}

// The list for this array, built at its first call (the map does not change while the game runs; a new
// province array, after a load, builds it again). Returns with g_listLock held shared.
const std::vector<std::int32_t>& LandList(const sl::PointerArray& provinces) {
    AcquireSRWLockShared(&g_listLock);
    if (g_listBegin == provinces.begin && g_listSize == provinces.size()) return *g_land;
    ReleaseSRWLockShared(&g_listLock);
    AcquireSRWLockExclusive(&g_listLock);
    if (g_listBegin != provinces.begin || g_listSize != provinces.size()) {
        *g_land = sl::CandidateList(static_cast<std::int32_t>(provinces.size()),
                                    [&](std::int32_t i) { return IsLand(provinces.begin[i]); });
        g_listBegin = provinces.begin;
        g_listSize = provinces.size();
        sb::Log(ANVIL_LOG_INFO, "conquer_scan: %zu of %zu provinces are land", g_land->size(), g_listSize);
    }
    ReleaseSRWLockExclusive(&g_listLock);
    AcquireSRWLockShared(&g_listLock);
    return *g_land;
}

// The module's loop: the game's item for every land province that passes the first tests, in index order, with
// the prefetch. `left` gets the number the tests left out.
std::size_t Fill(const sl::PointerArray& provinces, const std::vector<std::int32_t>& land, const Call& call,
                 sl::Pair* out, std::size_t& left) {
    const sl::GameLoopScope scope;
    const auto prefetch = [&](std::int32_t i) {
        const char* p = static_cast<const char*>(provinces.begin[i]);
        _mm_prefetch(p + Tv::template_offset, _MM_HINT_T0);
        _mm_prefetch(p + Tv::controller_area_offset, _MM_HINT_T0);
        _mm_prefetch(p + Tv::owner_offset, _MM_HINT_T0);
        _mm_prefetch(p + Tv::hidden_flags_offset, _MM_HINT_T0);
    };
    const auto prefetchNear = [&](std::int32_t i) {
        const auto* tmpl = sb::Read<const char*>(provinces.begin[i], Tv::template_offset);
        _mm_prefetch(tmpl + Tv::land_flags_offset, _MM_HINT_T0);
    };
    left = 0;
    const auto value = [&](std::int32_t i) {
        void* province = provinces.begin[i];
        if (ValueIsZero(province, call)) {
            ++left;
            return 0;
        }
        return g_value(call.strategy, province);
    };
    return sl::FillPairs(land, value, prefetch, prefetchNear, kPrefetchDistance, out);
}

// The pool's way: the game's parallel loop on an array of the land provinces that pass the first tests, then
// the entries it added mapped back to province indices. `lambda` is the game's capture or one of the same
// layout; its count goes up by the entries written. `left` gets the number the tests left out.
void PoolFill(const sl::PointerArray& provinces, const std::vector<std::int32_t>& land, const Call& call,
              const Capture& lambda, std::size_t& left) {
    thread_local std::vector<std::int32_t> kept;
    thread_local std::vector<void*> compact;
    sl::FilterList(land, [&](std::int32_t i) { return !ValueIsZero(provinces.begin[i], call); }, kept);
    left = land.size() - kept.size();
    if (kept.empty()) {
        const sl::GameLoopScope scope;  // what the parallel loop does around no items
        return;
    }
    compact.resize(kept.size());
    for (std::size_t k = 0; k < kept.size(); ++k) compact[k] = provinces.begin[kept[k]];
    const sl::PointerArray only{compact.data(), compact.data() + compact.size()};
    const std::int32_t from = **lambda.count;
    g_gameFill(&only, &lambda);
    sl::MapToProvinces(*lambda.pairs, from, **lambda.count, kept);
}

// Every province the list leaves out is still not land; the number that are.
std::size_t LandChanged(const sl::PointerArray& provinces, const std::vector<std::int32_t>& land) {
    std::size_t changed = 0, k = 0;
    for (std::size_t i = 0; i < provinces.size(); ++i) {
        if (k < land.size() && static_cast<std::size_t>(land[k]) == i) {
            ++k;
            continue;
        }
        if (IsLand(provinces.begin[i])) ++changed;
    }
    return changed;
}

void CheckedCall(const sl::PointerArray& provinces, const Capture& game, const std::vector<std::int32_t>& land) {
    thread_local std::vector<sl::Pair> serial, pool, theirs;
    serial.resize(land.size());
    pool.resize(land.size());
    const int first = sl::FirstOf3(static_cast<std::uint64_t>(InterlockedIncrement64(&g_checked)));
    const Call call = ReadCall(game.strategy);
    const bool allZero = AllZero(call);
    std::size_t written = 0, left = 0;
    std::int32_t poolCount = 0;
    std::int32_t* poolCountAt = &poolCount;
    sl::Pair* poolPairs = pool.data();
    const Capture poolLambda{game.strategy, &poolCountAt, &poolPairs};
    LONG64 ticks[3] = {};
    for (int run = 0; run < 3; ++run) {
        const int who = (first + run) % 3;  // 0 the game, 1 serial, 2 pool
        const LONG64 start = sb::Ticks();
        if (who == 0) {
            g_gameFill(&provinces, &game);
        } else if (allZero) {
            const sl::GameLoopScope scope;
        } else if (who == 1) {
            written = Fill(provinces, land, call, serial.data(), left);
        } else {
            PoolFill(provinces, land, call, poolLambda, left);
        }
        ticks[who] = sb::Ticks() - start;
    }
    serial.resize(written);
    pool.resize(static_cast<std::size_t>(poolCount));
    const std::int32_t count = **game.count;
    theirs.assign(*game.pairs, *game.pairs + (count > 0 ? count : 0));
    if (allZero) InterlockedIncrement64(&g_checkedExits);
    InterlockedExchangeAdd64(&g_checkedPrefiltered, static_cast<LONG64>(left));
    const std::size_t changed = LandChanged(provinces, land);
    InterlockedExchangeAdd64(&g_landChecks, static_cast<LONG64>(provinces.size() - land.size()));
    InterlockedIncrement64(&EU4SB_ConquerScanStats.verifications);
    AcquireSRWLockExclusive(&g_timesLock);
    for (int who = 0; who < 3; ++who) g_times.Add(who, who == first, ticks[who]);
    ReleaseSRWLockExclusive(&g_timesLock);
    const bool serialDiffers = sl::Differences(serial, theirs) != 0;
    const bool poolDiffers = sl::Differences(pool, theirs) != 0;
    if (serialDiffers || poolDiffers || changed != 0) {
        InterlockedIncrement64(&EU4SB_ConquerScanStats.mismatches);
        if (!g_verifyOnly && InterlockedExchange(&EU4SB_ConquerScanStats.cacheDisabled, 1) == 0)
            sb::Log(ANVIL_LOG_WARNING, "conquer_scan: a conquest list differed from the game's (%s); back to the game's loop",
                    allZero ? "empty list"
                            : serialDiffers ? (poolDiffers ? "both ways" : "serial") : (poolDiffers ? "pool" : "land"));
    }
}

void FillDetour(const void* array, const void* lambda) {
    const auto& provinces = *static_cast<const sl::PointerArray*>(array);
    const auto& game = *static_cast<const Capture*>(lambda);
    const LONG64 call = InterlockedIncrement64(&EU4SB_ConquerScanStats.requests);
    if (provinces.size() == 0 || EU4SB_ConquerScanStats.cacheDisabled != 0) {
        InterlockedIncrement64(&EU4SB_ConquerScanStats.skips);
        g_gameFill(array, lambda);
        return;
    }
    const std::vector<std::int32_t>& land = LandList(provinces);
    InterlockedExchangeAdd64(&g_provinces, static_cast<LONG64>(provinces.size()));
    InterlockedExchangeAdd64(&g_evaluated, static_cast<LONG64>(land.size()));
    if (sl::Checked(g_verifyOnly, static_cast<std::uint64_t>(call))) {
        CheckedCall(provinces, game, land);
    } else {
        // The game set the count to 0 before the call; the module's entries go after it, as the items' do.
        const Call strategy = ReadCall(game.strategy);
        if (AllZero(strategy)) {
            const sl::GameLoopScope scope;  // what the parallel loop does around items that write nothing
            InterlockedIncrement64(&g_countryExits);
            InterlockedIncrement64(&EU4SB_ConquerScanStats.hits);
            ReleaseSRWLockShared(&g_listLock);
            return;
        }
        AcquireSRWLockShared(&g_timesLock);
        const int way = g_way.Pick(static_cast<std::uint64_t>(call));
        ReleaseSRWLockShared(&g_timesLock);
        std::int32_t* count = *game.count;
        const std::int32_t before = *count;
        std::size_t left = 0;
        const LONG64 start = sb::Ticks();
        if (way == sl::WayChooser::kSerial) {
            *count += static_cast<std::int32_t>(Fill(provinces, land, strategy, *game.pairs + before, left));
        } else {
            PoolFill(provinces, land, strategy, game, left);
        }
        const LONG64 ticks = sb::Ticks() - start;
        AcquireSRWLockExclusive(&g_timesLock);
        g_way.Add(way, ticks);
        ReleaseSRWLockExclusive(&g_timesLock);
        InterlockedExchangeAdd64(&g_loopTicks, ticks);
        InterlockedIncrement64(&g_wayCalls[way]);
        InterlockedExchangeAdd64(&g_wayTicks[way], ticks);
        InterlockedExchangeAdd64(&g_written, static_cast<LONG64>(*count - before));
        InterlockedExchangeAdd64(&g_prefiltered, static_cast<LONG64>(left));
        InterlockedIncrement64(&EU4SB_ConquerScanStats.hits);
    }
    ReleaseSRWLockShared(&g_listLock);
}

void WriteFile() {
    const sb::Stats& s = EU4SB_ConquerScanStats;
    try {
        sl::OrderedTimes t;
        AcquireSRWLockShared(&g_timesLock);
        t = g_times;
        ReleaseSRWLockShared(&g_timesLock);
        const double ms = sb::TicksToMs(1);
        std::ostringstream out;
        out << "mode\tcalls\tloop_calls\tgame_calls\tchecked\tmismatches\tdisabled\tprovinces\tevaluated\twritten\tloop_ms"
               "\tland_checks\tserial_calls\tserial_ms\tpool_calls\tpool_ms\tgame_first_calls\tgame_first_ms"
               "\tgame_later_calls\tgame_later_ms\tserial_first_calls\tserial_first_ms\tserial_later_calls"
               "\tserial_later_ms\tpool_first_calls\tpool_first_ms\tpool_later_calls\tpool_later_ms"
               "\tprefiltered\tempty_lists\tchecked_prefiltered\tchecked_empty_lists\n"
            << (g_verifyOnly ? "verify" : "on") << "\t" << s.requests << "\t" << s.hits << "\t" << s.skips << "\t"
            << s.verifications << "\t" << s.mismatches << "\t" << s.cacheDisabled << "\t" << g_provinces << "\t"
            << g_evaluated << "\t" << g_written << "\t" << g_loopTicks * ms << "\t" << g_landChecks;
        for (int way = 0; way < 2; ++way) out << "\t" << g_wayCalls[way] << "\t" << g_wayTicks[way] * ms;
        for (int who = 0; who < 3; ++who) {
            for (int order = 0; order < 2; ++order) out << "\t" << t.calls[who][order] << "\t" << t.ticks[who][order] * ms;
        }
        out << "\t" << g_prefiltered << "\t" << g_countryExits << "\t" << g_checkedPrefiltered << "\t" << g_checkedExits
            << "\n";
        sb::ReplaceFileWith(*g_dir + L"\\conquer_scan.tsv", out.str());
    } catch (...) {
    }
}

DWORD WINAPI WriterThread(void*) {
    LONG64 written = -1;
    for (;;) {
        Sleep(kWriteEveryMs);
        if (EU4SB_ConquerScanStats.requests != written) {
            written = EU4SB_ConquerScanStats.requests;
            WriteFile();
        }
    }
}

}  // namespace

namespace sb {

bool InstallConquerScan(anvil::Host& host, Mode mode) {
    if (mode == Mode::Off) return false;
    g_verifyOnly = mode == Mode::Verify;
    try {
        g_dir = new std::wstring(host.data_dir().wstring());
        g_land = new std::vector<std::int32_t>();
    } catch (...) {
        return false;
    }
    serial_loop::Resolve(host);
    g_value = host.function(sym::conquer_value);
    g_freeCity = host.function(sym::free_city_test);
    g_militarist = host.function(sym::militarist_test);
    g_state = host.data(sym::conquer_game_state);
    g_countries = host.data(sym::conquer_countries);
    Undo undo;
    host.redirect(g_fillSite, sym::conquer_fill_call, &FillDetour);
    undo.add(g_fillSite);
    g_gameFill = g_fillSite.next_pointer();
    undo.keep();
    InterlockedExchange(&EU4SB_ConquerScanStats.mode, g_verifyOnly ? 2 : 1);
    InterlockedExchange(&EU4SB_ConquerScanStats.initialized, 1);
    HANDLE thread = CreateThread(nullptr, 0, WriterThread, nullptr, 0, nullptr);
    if (thread != nullptr) {
        SetThreadDescription(thread, L"bellows conquer_scan writer");
        CloseHandle(thread);
    }
    Log(ANVIL_LOG_INFO, "conquer_scan: %s the AI's conquest list from the provinces whose value can be above 0",
        g_verifyOnly ? "verifying" : "building");
    return true;
}

}  // namespace sb
