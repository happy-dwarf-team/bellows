// Diagnostic (off by default): where the monthly tick spends its time, and whether its parts could
// run on several threads (lab docs: docs/simulation-profile.md, "Tick miesięczny").
//
// The monthly tick 0x75D690 runs, among other stages, the monthly update of every country (0x2F36C0,
// one call per country in a serial loop), of every province (0x9F35C0) and the ranking of the countries
// (0x763470: it scores every country and sorts them, and the diplomatic score counts every fleet's cannons
// through 0xD54600). The ranking keeps its old name units_month here (the symbol, the units_ms column): it
// is not the units' monthly update, which is a part of the country update.
// Inside the country update, 0x350B80 rebuilds the country's table of the nearest own port for every
// province of the map. Across the whole game, 0x8EA420 adds one modifier list to another (shapes in
// monthly_probe_core.hpp). The game's Mersenne Twister 0x14C71B0 is hooked too: random draws inside a
// country or province update or in the ranking tie the result to the order of the updates, so they decide
// whether such a loop could run in parallel and still give the same game.
//
// monthly_probe_ticks.tsv holds one row per monthly tick, because the totals hide months that cost
// twice as much as the rest. The country updates are split by whether the country owns a province when its
// update starts (country_month_alive / country_month_dead, and dead_ms per tick).
//
// monthly_probe_recalc.tsv counts the modifier calculation 0x327DC0 per call site and bool argument, and the
// estate recalculation 0x720620 per call site, per day class in both conventions of day_kind.hpp, with the calls
// that repeat a recalculation of the same country within one game day.
//
// The day after the monthly tick is about 40 ms slower, almost all in the daily country loop: the daily
// country update 0x2EE280 and its largest parts are timed apart on days dated the 1st of a month.
//
// All hooks only observe (inline, through Anvil): they call the original and count. Nothing the game
// computes is changed. The game is usually closed without a clean exit, so a background thread
// writes the counters every 5 s to monthly_probe*.tsv in the data directory (monthly_probe_days.tsv:
// the daily country parts per day class).
#include "modules.hpp"
#include "../file_write.hpp"
#include "monthly_probe_core.hpp"
#include "day_kind.hpp"

#include <intrin.h>

#include <sstream>
#include <string>

extern "C" {
// requests = monthly ticks, hits = modifier merges, mode = 1 on.
__declspec(dllexport) sb::Stats EU4SB_MonthlyProbeStats = SB_STATS_INIT;
}

namespace {

using MonthlyFn = void (*)(void* state, std::uint8_t a2);
using CountryMonthFn = void (*)(void* country, std::uint8_t a2, std::uint8_t a3);
using ProvinceMonthFn = void (*)(void* province);
using UnitsMonthFn = void (*)(void* state, std::uint8_t a2);
using PortTableFn = void (*)(void* country);
using MergeFn = void* (*)(void* dest, void* src);
using RandomFn = std::uint32_t (*)(void* twister);

constexpr DWORD kWriteEveryMs = 5000;
constexpr std::size_t kCountryId = 0x20;  // tag index in bits 32-47
constexpr std::size_t kCountryProvinces = 0x1344;
constexpr int kCountries = 4096;

anvil::HookOf<sym::monthly_tick> g_monthlyHook;
anvil::HookOf<sym::country_month> g_countryHook;
anvil::HookOf<sym::province_month> g_provinceHook;
anvil::HookOf<sym::units_month> g_unitsHook;
anvil::HookOf<sym::port_table> g_portHook;
anvil::HookOf<sym::modifier_merge> g_mergeHook;
anvil::HookOf<sym::game_random> g_randomHook;
MonthlyFn g_monthly = nullptr;  // the rest of each hook's chain
CountryMonthFn g_country = nullptr;
ProvinceMonthFn g_province = nullptr;
UnitsMonthFn g_units = nullptr;
PortTableFn g_port = nullptr;
MergeFn g_merge = nullptr;
RandomFn g_random = nullptr;
std::uintptr_t g_imageBase = 0;
std::uintptr_t g_imageEnd = 0;

// The RVA of a file name string the game passes, 0 when it is not inside the image (the writer thread reads
// the name later, so only the image's own strings are kept).
LONG FileRva(const char* file) noexcept {
    const auto f = reinterpret_cast<std::uintptr_t>(file);
    return f > g_imageBase && f + 160 < g_imageEnd ? static_cast<LONG>(f - g_imageBase) : 0;
}
volatile LONG g_dirty = 0;
std::wstring* g_dir = nullptr;

// Where a thread is: random draws and merges are counted per context.
enum Context : int { kElsewhere, kMonthly, kCountry, kProvince, kUnits, kContexts };
const char* const kContextNames[kContexts] = {"elsewhere", "monthly_other", "country_month", "province_month",
                                              "units_month"};
thread_local int t_context = kElsewhere;
thread_local LONG64 t_draws = 0;  // random draws on this thread, for the update in progress

struct Span {
    volatile LONG64 calls = 0, ticks = 0, max = 0;

    void Add(LONG64 t) noexcept {
        InterlockedIncrement64(&calls);
        InterlockedExchangeAdd64(&ticks, t);
        LONG64 seen = max;
        while (t > seen) {
            const LONG64 prev = InterlockedCompareExchange64(&max, t, seen);
            if (prev == seen) break;
            seen = prev;
        }
    }
};

Span g_monthSpan, g_countrySpan, g_provinceSpan, g_unitsSpan, g_portSpan;
Span g_countryAliveSpan, g_countryDeadSpan;  // the country updates of countries with and without a province
volatile LONG64 g_provincesWithDraws = 0, g_countriesWithDraws = 0;

// Per country (tag index): monthly update, port table, random draws inside the update.
volatile LONG64 g_cCalls[kCountries], g_cTicks[kCountries], g_cDraws[kCountries], g_cPortTicks[kCountries],
    g_cProvinces[kCountries];

// Random draws per context and per twister object (RVA of the object, 8 slots).
constexpr int kTwisters = 8;
volatile LONG64 g_draws[kContexts];
volatile LONG g_twisterRva[kTwisters];
volatile LONG64 g_twisterDraws[kTwisters][kContexts];

// The day after the monthly tick (rows dated the 1st of a month in tick_profile) costs about 40 ms more,
// almost all in the daily country loop. Its parts are timed per day class (g_dayClass below).
const unsigned char* const* g_rootGlobal = nullptr;
std::size_t g_rootDate = 0;  // int32 hours since year -5000 in the game root object

// The class of the game day in progress, set on entering 0x758430 from the date then (before the date
// moves on, as tick_profile's day rows): 0 other, 1 dated the 1st of a month, 2 dated a month's last day
// (the day whose call runs the monthly tick, with the date already on the 1st).
volatile LONG g_dayClass = 0;
anvil::HookOf<sym::daily_tick> g_dayHook;
void (*g_dayNext)(void*) = nullptr;

int DayClassOf(std::int32_t raw) noexcept {
    static constexpr int kMonths[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    const std::int64_t day = (static_cast<std::int64_t>(raw) - 43'800'000) / 24;
    int rest = static_cast<int>(((day % 365) + 365) % 365), month = 0;
    while (month < 11 && rest >= kMonths[month]) rest -= kMonths[month++];
    if (rest == 0) return 1;
    return rest == kMonths[month] - 1 ? 2 : 0;
}

volatile LONG g_mainTid = 0;  // the thread of the daily tick, for the function parts below

void DayDetour(void* state) {
    InterlockedExchange(&g_mainTid, static_cast<LONG>(GetCurrentThreadId()));
    const unsigned char* root = *g_rootGlobal;
    InterlockedExchange(&g_dayClass, root != nullptr ? DayClassOf(sb::Read<std::int32_t>(root, g_rootDate)) : 0);
    g_dayNext(state);
}

struct DayPart {
    const char* name;
    volatile LONG64 calls[3] = {0, 0, 0}, ticks[3] = {0, 0, 0};  // per day class (g_dayClass)

    void Add(LONG64 t) noexcept {
        const int k = g_dayClass;
        InterlockedIncrement64(&calls[k]);
        InterlockedExchangeAdd64(&ticks[k], t);
    }
};

// One hook per part: its own detour and chain, timed around the call.
#define SB_DAY_PART(id, symbol, label, params, args)                                      \
    DayPart g_part_##id{label};                                                           \
    anvil::HookOf<sym::symbol> g_partHook_##id;                                           \
    void (*g_partNext_##id) params = nullptr;                                             \
    void PartDetour_##id params {                                                         \
        const LONG64 start = sb::Ticks();                                                 \
        g_partNext_##id args;                                                             \
        g_part_##id.Add(sb::Ticks() - start);                                             \
    }
SB_DAY_PART(country, country_day, "country_day 0x2EE280", (void* a), (a))
SB_DAY_PART(armies, country_day_armies, "army 0x1A2D30", (void* a), (a))
SB_DAY_PART(p93fe30, country_day_93fe30, "0x93FE30", (void* a, char* b), (a, b))
SB_DAY_PART(fleets, country_day_fleets, "fleet 0x90E410", (void* a), (a))
SB_DAY_PART(p18e7f0, country_day_18e7f0, "0x18E7F0", (void* a), (a))
SB_DAY_PART(p37c730, country_day_37c730, "0x37C730", (void* a, std::uint8_t b, std::uint64_t c), (a, b, c))
SB_DAY_PART(p358ee0, country_day_358ee0, "0x358EE0", (void* a), (a))
SB_DAY_PART(p3288b0, country_day_3288b0, "0x3288B0", (void* a, void* b), (a, b))
SB_DAY_PART(modifiers, country_modifiers, "country modifiers 0x93D130", (void* a), (a))
#undef SB_DAY_PART

// Function parts: functions the ticks call many times (some also from the pool's threads), timed per call and
// split by thread: the main thread (the one that runs the daily tick) and the others. Each call pays two
// QueryPerformanceCounter reads; qpc_pair_ns in monthly_probe_days.tsv is what such a pair costs on this machine.
#define SB_FN_PART(id, symbol, label, ret, params, args)                                  \
    DayPart g_part_##id##_main{label " main"};                                           \
    DayPart g_part_##id##_work{label " workers"};                                        \
    anvil::HookOf<sym::symbol> g_partHook_##id;                                           \
    ret (*g_partNext_##id) params = nullptr;                                              \
    ret PartDetour_##id params {                                                          \
        const LONG64 start = sb::Ticks();                                                 \
        const ret answer = g_partNext_##id args;                                          \
        const LONG64 t = sb::Ticks() - start;                                             \
        (static_cast<LONG>(GetCurrentThreadId()) == g_mainTid ? g_part_##id##_main         \
                                                              : g_part_##id##_work).Add(t); \
        return answer;                                                                    \
    }
SB_FN_PART(f7a6020, reform_attribute_test, "0x7A6020", bool,
           (void* a, std::uint64_t b, std::uint64_t c, std::uint64_t d), (a, b, c, d))
SB_FN_PART(f373dc0, same_federation_test, "0x373DC0", bool,
           (void* a, std::uint64_t b, std::uint64_t c, std::uint64_t d), (a, b, c, d))
SB_FN_PART(fa5ab80, region_season_test, "0xA5AB80", bool,
           (void* a, const void* b, std::uint64_t c, std::uint64_t d), (a, b, c, d))
#undef SB_FN_PART

// The same split for functions that return nothing: a province's modifier recalculation 0x9F9500, the fill of its
// modifier object 0x960330 (the rest of 0x9F9500 is the object's reset) and the fill's buildings slot 0x95DCC0.
#define SB_VOID_PART(id, symbol, label)                                                  \
    DayPart g_part_##id##_main{label " main"};                                           \
    DayPart g_part_##id##_work{label " workers"};                                        \
    anvil::HookOf<sym::symbol> g_partHook_##id;                                           \
    void (*g_partNext_##id)(void*) = nullptr;                                             \
    void PartDetour_##id(void* a) {                                                       \
        const LONG64 start = sb::Ticks();                                                 \
        g_partNext_##id(a);                                                               \
        const LONG64 t = sb::Ticks() - start;                                             \
        (static_cast<LONG>(GetCurrentThreadId()) == g_mainTid ? g_part_##id##_main         \
                                                              : g_part_##id##_work).Add(t); \
    }
SB_VOID_PART(f9f9500, province_calculate_modifier, "0x9F9500")
SB_VOID_PART(f960330, province_modifiers_fill, "0x960330")
SB_VOID_PART(f95dcc0, province_building_slot, "0x95DCC0")
#undef SB_VOID_PART

// The cost of one pair of QPC reads (ns), measured once at install.
double g_qpcPairNs = 0;

// 0x327DC0 is the modifier calculation (country.cpp, named in the game's own log line): its second argument is
// the caller's source file. Per call site (return address) and day class: calls, time, and that file.
DayPart g_part_p327dc0{"CalculateModifier 0x327DC0"};
anvil::HookOf<sym::country_day_327dc0> g_partHook_p327dc0;
void (*g_partNext_p327dc0)(void*, char*, std::uint8_t) = nullptr;
constexpr int kModSites = 256;
volatile LONG g_modSiteRva[kModSites];
volatile LONG g_modSiteFile[kModSites];  // RVA of the file string
DayPart g_modSite[kModSites];
volatile LONG64 g_modSiteOverflow = 0;

DayPart* ModSite(std::uint32_t rva, const char* file) noexcept {
    std::uint32_t slot = (rva * 2654435761u) % kModSites;
    for (int probe = 0; probe < kModSites; ++probe, slot = (slot + 1) % kModSites) {
        const LONG key = g_modSiteRva[slot];
        if (key == static_cast<LONG>(rva)) return &g_modSite[slot];
        if (key == 0 && InterlockedCompareExchange(&g_modSiteRva[slot], static_cast<LONG>(rva), 0) == 0) {
            InterlockedExchange(&g_modSiteFile[slot], FileRva(file));
            return &g_modSite[slot];
        }
        if (g_modSiteRva[slot] == static_cast<LONG>(rva)) return &g_modSite[slot];
    }
    return nullptr;
}

// Recalculation callers per day kind (day_kind.hpp, both conventions in monthly_probe_recalc.tsv): the modifier
// calculation 0x327DC0 per call site and bool argument (true also adds to a value per call), and the estate
// recalculation 0x720620 (it calls 0x327DC0 from 0x720641, then recomputes the estates and the owned provinces)
// per call site. `repeats` counts the calls for a country that already had one in the same game day.
int CountryIndex(const void* country) noexcept;  // -1 for a tag index outside the tables
enum RecalcFn : int { kModifierCalc, kEstateRecalc };
struct RecalcCell {
    volatile LONG64 key = 0;  // fn << 40 | arg << 32 | site RVA; 0 = free
    volatile LONG fileRva = 0;
    volatile LONG64 calls[sb::kDayKinds] = {}, ticks[sb::kDayKinds] = {}, repeats[sb::kDayKinds] = {};

    void Add(int kind, LONG64 t, bool repeat) noexcept {
        InterlockedIncrement64(&calls[kind]);
        InterlockedExchangeAdd64(&ticks[kind], t);
        if (repeat) InterlockedIncrement64(&repeats[kind]);
    }
};
constexpr int kRecalcCells = 1024;
RecalcCell g_recalc[kRecalcCells];
RecalcCell g_recalcTotal[2];
volatile LONG64 g_recalcOverflow = 0;
volatile LONG64 g_lastModDay[kCountries], g_lastEstateDay[kCountries];  // DaySerial() + 1 of the last call

RecalcCell* RecalcSite(int fn, std::uint32_t rva, int arg, const char* file) noexcept {
    const LONG64 key = static_cast<LONG64>(fn) << 40 | static_cast<LONG64>(arg & 0xFF) << 32 | rva;
    std::uint32_t slot = static_cast<std::uint32_t>((static_cast<std::uint64_t>(key) * 0x9E3779B97F4A7C15ull) >> 54);
    for (int probe = 0; probe < kRecalcCells; ++probe, slot = (slot + 1) % kRecalcCells) {
        RecalcCell& cell = g_recalc[slot];
        const LONG64 seen = cell.key;
        if (seen == key) return &cell;
        if (seen == 0) {
            const LONG64 prev = InterlockedCompareExchange64(&cell.key, key, 0);
            if (prev == 0) {
                InterlockedExchange(&cell.fileRva, FileRva(file));
                return &cell;
            }
            if (prev == key) return &cell;
        }
    }
    return nullptr;
}

void NoteRecalc(int fn, std::uint32_t site, int arg, const char* file, void* country, LONG64 ticks) noexcept {
    const int kind = sb::CurrentDayKind();
    bool repeat = false;
    if (kind != sb::kOutside && country != nullptr) {
        const LONG64 stamp = sb::DaySerial() + 1;
        volatile LONG64* last = fn == kModifierCalc ? g_lastModDay : g_lastEstateDay;
        const int c = CountryIndex(country);
        repeat = c >= 0 && InterlockedExchange64(&last[c], stamp) == stamp;
    }
    g_recalcTotal[fn].Add(kind, ticks, repeat);
    if (RecalcCell* cell = RecalcSite(fn, site, arg, file)) {
        cell->Add(kind, ticks, repeat);
    } else {
        InterlockedIncrement64(&g_recalcOverflow);
    }
}

void PartDetour_p327dc0(void* a, char* b, std::uint8_t c) {
    const auto site = static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(_ReturnAddress()) - g_imageBase);
    const LONG64 start = sb::Ticks();
    g_partNext_p327dc0(a, b, c);
    const LONG64 ticks = sb::Ticks() - start;
    g_part_p327dc0.Add(ticks);
    if (DayPart* d = ModSite(site, b)) {
        d->Add(ticks);
    } else {
        InterlockedIncrement64(&g_modSiteOverflow);
    }
    NoteRecalc(kModifierCalc, site, c != 0, b, a, ticks);
}

anvil::HookOf<sym::estate_recalc> g_estateHook;
void (*g_estateNext)(void*) = nullptr;

void EstateDetour(void* country) {
    const auto site = static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(_ReturnAddress()) - g_imageBase);
    const LONG64 start = sb::Ticks();
    g_estateNext(country);
    NoteRecalc(kEstateRecalc, site, 0, nullptr, country, sb::Ticks() - start);
}

// The basename of a source file string in the game's image, for the counters file.
std::string FileName(LONG rva) {
    if (rva <= 0) return "";
    const char* s = reinterpret_cast<const char*>(g_imageBase + static_cast<std::uint32_t>(rva));
    std::string name;
    for (int i = 0; i < 160 && s[i] != '\0'; ++i) {
        const char ch = s[i];
        if (ch == '\\' || ch == '/') name.clear(); else if (ch >= 32 && ch < 127) name += ch;
    }
    return name;
}
DayPart* const kDayParts[] = {&g_part_country, &g_part_armies, &g_part_p93fe30, &g_part_p327dc0, &g_part_fleets,
                              &g_part_p18e7f0, &g_part_p37c730, &g_part_p358ee0, &g_part_p3288b0, &g_part_modifiers,
                              &g_part_f9f9500_main, &g_part_f9f9500_work, &g_part_f960330_main,
                              &g_part_f960330_work, &g_part_f95dcc0_main, &g_part_f95dcc0_work, &g_part_f7a6020_main,
                              &g_part_f7a6020_work, &g_part_f373dc0_main, &g_part_f373dc0_work,
                              &g_part_fa5ab80_main, &g_part_fa5ab80_work};

// Modifier merges: per context and destination/source density, and per call site (return address).
struct MergeCell {
    volatile LONG64 calls = 0, ticks = 0, src = 0, dest = 0, scanned = 0, steps = 0;

    void Add(const sb::MergeShape& s, LONG64 t) noexcept {
        InterlockedIncrement64(&calls);
        InterlockedExchangeAdd64(&ticks, t);
        InterlockedExchangeAdd64(&src, s.src_count);
        InterlockedExchangeAdd64(&dest, s.dest_count);
        InterlockedExchangeAdd64(&scanned, s.scanned);
        InterlockedExchangeAdd64(&steps, sb::ScanSteps(s));
    }
};
MergeCell g_mergeByKind[kContexts][4];
MergeCell g_mergeBySteps[16];  // log2 bucket of the scan steps
constexpr int kSites = 512;
volatile LONG g_siteRva[kSites];
MergeCell g_mergeBySite[kSites];
volatile LONG64 g_siteOverflow = 0;

// One row per monthly tick. The tick runs on the main thread and only that thread writes `g_row`.
constexpr LONG kTickRows = 4096;
sb::MonthRow g_rows[kTickRows];
volatile LONG g_rowCount = 0;
sb::MonthRow g_row;

int CountryIndex(const void* country) noexcept {
    const auto raw = sb::Read<std::uint64_t>(country, kCountryId);
    const auto index = static_cast<std::int16_t>(raw >> 32);
    return index >= 0 && index < kCountries ? index : -1;
}

void Mark() noexcept { InterlockedExchange(&g_dirty, 1); }

template <class F> void InContext(int context, F&& call) {
    const int saved = t_context;
    t_context = context;
    call();
    t_context = saved;
}

void MonthlyDetour(void* state, std::uint8_t a2) {
    g_row = sb::MonthRow{};
    const unsigned char* root = *g_rootGlobal;
    if (root != nullptr) g_row.date = sb::Read<std::int32_t>(root, g_rootDate);
    const LONG64 start = sb::Ticks();
    InContext(kMonthly, [&] { g_monthly(state, a2); });
    const LONG64 ticks = sb::Ticks() - start;
    g_monthSpan.Add(ticks);
    g_row.total = ticks;
    if (const LONG row = g_rowCount; row < kTickRows) {
        g_rows[row] = g_row;
        InterlockedIncrement(&g_rowCount);
    }
    InterlockedIncrement64(&EU4SB_MonthlyProbeStats.requests);
    Mark();
}

void CountryDetour(void* country, std::uint8_t a2, std::uint8_t a3) {
    // Alive: the country owns a province when its update starts (the owned-province count at +0x1344).
    const bool alive = sb::Read<std::int32_t>(country, kCountryProvinces) > 0;
    const LONG64 drawsBefore = t_draws;
    const LONG64 start = sb::Ticks();
    InContext(kCountry, [&] { g_country(country, a2, a3); });
    const LONG64 ticks = sb::Ticks() - start;
    const LONG64 draws = t_draws - drawsBefore;
    g_countrySpan.Add(ticks);
    (alive ? g_countryAliveSpan : g_countryDeadSpan).Add(ticks);
    if (!alive) {
        g_row.dead += ticks;
        ++g_row.deadCountries;
    }
    const int c = CountryIndex(country);
    g_row.country += ticks;
    ++g_row.countries;
    if (ticks > g_row.topCountryTicks) {
        g_row.topCountryTicks = ticks;
        g_row.topCountry = c;
    }
    if (c >= 0) {
        InterlockedIncrement64(&g_cCalls[c]);
        InterlockedExchangeAdd64(&g_cTicks[c], ticks);
        InterlockedExchangeAdd64(&g_cDraws[c], draws);
    }
    if (draws != 0) InterlockedIncrement64(&g_countriesWithDraws);
}

void ProvinceDetour(void* province) {
    const LONG64 drawsBefore = t_draws;
    const LONG64 start = sb::Ticks();
    InContext(kProvince, [&] { g_province(province); });
    const LONG64 ticks = sb::Ticks() - start;
    g_provinceSpan.Add(ticks);
    g_row.province += ticks;
    if (t_draws != drawsBefore) InterlockedIncrement64(&g_provincesWithDraws);
}

void UnitsDetour(void* state, std::uint8_t a2) {
    const LONG64 start = sb::Ticks();
    InContext(kUnits, [&] { g_units(state, a2); });
    const LONG64 ticks = sb::Ticks() - start;
    g_unitsSpan.Add(ticks);
    g_row.units += ticks;
}

void PortDetour(void* country) {
    const LONG64 start = sb::Ticks();
    g_port(country);
    const LONG64 ticks = sb::Ticks() - start;
    g_portSpan.Add(ticks);
    if (t_context != kElsewhere) g_row.port += ticks;
    const int c = CountryIndex(country);
    if (c < 0) return;
    InterlockedExchangeAdd64(&g_cPortTicks[c], ticks);
    InterlockedExchange64(&g_cProvinces[c], sb::Read<std::int32_t>(country, kCountryProvinces));
}

MergeCell* SiteCell(std::uint32_t rva) noexcept {
    std::uint32_t slot = (rva * 2654435761u) % kSites;
    for (int probe = 0; probe < kSites; ++probe, slot = (slot + 1) % kSites) {
        const LONG key = g_siteRva[slot];
        if (key == static_cast<LONG>(rva)) return &g_mergeBySite[slot];
        if (key == 0) {
            const LONG prev = InterlockedCompareExchange(&g_siteRva[slot], static_cast<LONG>(rva), 0);
            if (prev == 0 || prev == static_cast<LONG>(rva)) return &g_mergeBySite[slot];
        }
    }
    return nullptr;
}

void* MergeDetour(void* dest, void* src) {
    // A null list (anvil#426, as in modifier_merge): the game's function faults on it, so the fault and the
    // crash report stay the game's, not this probe's reads.
    if (dest == nullptr || src == nullptr) return g_merge(dest, src);
    const auto site = static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(_ReturnAddress()) - g_imageBase);
    const auto* entries = sb::Read<const std::int32_t*>(src, sb::kModEntries);
    const auto count = sb::Read<std::int32_t>(src, sb::kModCount);
    const sb::MergeShape shape = sb::ShapeOfMerge(sb::Read<std::uint8_t>(dest, sb::kModDense) != 0,
                                                  sb::Read<std::int32_t>(dest, sb::kModCount),
                                                  sb::Read<std::uint8_t>(src, sb::kModDense) != 0,
                                                  entries, entries != nullptr ? count : 0);
    const LONG64 start = sb::Ticks();
    void* result = g_merge(dest, src);
    const LONG64 ticks = sb::Ticks() - start;
    g_mergeByKind[t_context][(shape.dest_dense ? 2 : 0) + (shape.src_dense ? 1 : 0)].Add(shape, ticks);
    g_mergeBySteps[sb::Bucket(sb::ScanSteps(shape))].Add(shape, ticks);
    if (t_context != kElsewhere) {  // only the main thread is ever in a context
        g_row.merge += ticks;
        g_row.mergeSteps += sb::ScanSteps(shape);
    }
    if (MergeCell* cell = SiteCell(site)) {
        cell->Add(shape, ticks);
    } else {
        InterlockedIncrement64(&g_siteOverflow);
    }
    InterlockedIncrement64(&EU4SB_MonthlyProbeStats.hits);
    return result;
}

std::uint32_t RandomDetour(void* twister) {
    ++t_draws;
    InterlockedIncrement64(&g_draws[t_context]);
    const auto rva = static_cast<LONG>(reinterpret_cast<std::uintptr_t>(twister) - g_imageBase);
    for (int i = 0; i < kTwisters; ++i) {
        LONG key = g_twisterRva[i];
        if (key == 0) {
            const LONG prev = InterlockedCompareExchange(&g_twisterRva[i], rva, 0);
            key = prev == 0 ? rva : prev;
        }
        if (key == rva) {
            InterlockedIncrement64(&g_twisterDraws[i][t_context]);
            break;
        }
    }
    return g_random(twister);
}

void WriteSpan(std::ostream& out, const char* name, const Span& s, double msPerTick) {
    out << name << "\t" << s.calls << "\t" << s.ticks * msPerTick << "\t" << s.max * msPerTick << "\n";
}

void WriteMerge(std::ostream& out, const std::string& key, const MergeCell& m, double msPerTick) {
    out << key << "\t" << m.calls << "\t" << m.ticks * msPerTick << "\t" << m.src << "\t" << m.dest << "\t"
        << m.scanned << "\t" << m.steps << "\n";
}

void Replace(const std::wstring& name, void (*write)(std::ostream&, double)) {
    const std::wstring path = *g_dir + L"\\" + name;
    {
        std::ostringstream out;
        write(out, sb::TicksToMs(1));
        sb::ReplaceFileWith(path, out.str());
    }
}

void WriteFiles() {
    try {
        Replace(L"monthly_probe.tsv", [](std::ostream& out, double ms) {
            out << "part\tcalls\ttotal_ms\tmax_ms\n";
            WriteSpan(out, "monthly_tick", g_monthSpan, ms);
            WriteSpan(out, "country_month", g_countrySpan, ms);
            WriteSpan(out, "country_month_alive", g_countryAliveSpan, ms);
            WriteSpan(out, "country_month_dead", g_countryDeadSpan, ms);
            WriteSpan(out, "province_month", g_provinceSpan, ms);
            WriteSpan(out, "units_month", g_unitsSpan, ms);
            WriteSpan(out, "port_table", g_portSpan, ms);
            out << "countries_with_draws\t" << g_countriesWithDraws << "\t\t\n";
            out << "provinces_with_draws\t" << g_provincesWithDraws << "\t\t\n";
            for (int c = 0; c < kContexts; ++c) out << "draws_" << kContextNames[c] << "\t" << g_draws[c] << "\t\t\n";
            for (int i = 0; i < kTwisters; ++i) {
                if (g_twisterRva[i] == 0) continue;
                for (int c = 0; c < kContexts; ++c) {
                    char key[64];
                    std::snprintf(key, sizeof key, "twister_0x%X_%s", static_cast<unsigned>(g_twisterRva[i]),
                                  kContextNames[c]);
                    out << key << "\t" << g_twisterDraws[i][c] << "\t\t\n";
                }
            }
        });
        Replace(L"monthly_probe_ticks.tsv", [](std::ostream& out, double ms) {
            out << "date\ttotal_ms\tcountry_ms\tprovince_ms\tunits_ms\tport_ms\tmerge_ms\tmerge_steps\tcountries\t"
                   "top_country\ttop_country_ms\tdead_ms\tdead_countries\n";
            const LONG rows = g_rowCount;
            for (LONG i = 0; i < rows; ++i) {
                const sb::MonthRow& r = g_rows[i];
                char date[32];
                sb::DateText(r.date, date, sizeof date);
                out << date << "\t" << r.total * ms << "\t" << r.country * ms << "\t" << r.province * ms << "\t"
                    << r.units * ms << "\t" << r.port * ms << "\t" << r.merge * ms << "\t" << r.mergeSteps << "\t"
                    << r.countries << "\t" << r.topCountry << "\t" << r.topCountryTicks * ms << "\t" << r.dead * ms
                    << "\t" << r.deadCountries << "\n";
            }
        });
        Replace(L"monthly_probe_countries.tsv", [](std::ostream& out, double ms) {
            out << "country\tcalls\ttotal_ms\tdraws\tport_ms\tprovinces\n";
            for (int c = 0; c < kCountries; ++c) {
                if (g_cCalls[c] == 0 && g_cPortTicks[c] == 0) continue;
                out << c << "\t" << g_cCalls[c] << "\t" << g_cTicks[c] * ms << "\t" << g_cDraws[c] << "\t"
                    << g_cPortTicks[c] * ms << "\t" << g_cProvinces[c] << "\n";
            }
        });
        Replace(L"monthly_probe_days.tsv", [](std::ostream& out, double ms) {
            out << "part\tcalls_other\tms_other\tcalls_first\tms_first\tcalls_last\tms_last\n";
            for (const DayPart* d : kDayParts) {
                out << d->name << "\t" << d->calls[0] << "\t" << d->ticks[0] * ms << "\t" << d->calls[1] << "\t"
                    << d->ticks[1] * ms << "\t" << d->calls[2] << "\t" << d->ticks[2] * ms << "\n";
            }
            for (int s = 0; s < kModSites; ++s) {
                if (g_modSiteRva[s] == 0) continue;
                const DayPart& d = g_modSite[s];
                char key[48];
                std::snprintf(key, sizeof key, "site 0x%X ", static_cast<unsigned>(g_modSiteRva[s]));
                out << key << FileName(g_modSiteFile[s]) << "\t" << d.calls[0] << "\t" << d.ticks[0] * ms << "\t"
                    << d.calls[1] << "\t" << d.ticks[1] * ms << "\t" << d.calls[2] << "\t" << d.ticks[2] * ms << "\n";
            }
            out << "site_overflow\t" << g_modSiteOverflow << "\t\t\t\t\t\n";
            out << "qpc_pair_ns\t" << g_qpcPairNs << "\t\t\t\t\t\n";
        });
        Replace(L"monthly_probe_recalc.tsv", [](std::ostream& out, double ms) {
            out << "fn\tsite\tfile\targ\tconvention\tclass\tcalls\tms\trepeats\n";
            const char* const kFns[2] = {"modifier_calc 0x327DC0", "estate_recalc 0x720620"};
            auto rows = [&](const char* fn, const std::string& site, const std::string& file, const char* arg,
                            const RecalcCell& cell) {
                LONG64 calls[sb::kDayKinds], ticks[sb::kDayKinds], repeats[sb::kDayKinds];
                for (int k = 0; k < sb::kDayKinds; ++k) {
                    calls[k] = cell.calls[k];
                    ticks[k] = cell.ticks[k];
                    repeats[k] = cell.repeats[k];
                }
                LONG64 ce[sb::kDayClasses], ca[sb::kDayClasses], te[sb::kDayClasses], ta[sb::kDayClasses],
                    re[sb::kDayClasses], ra[sb::kDayClasses];
                sb::SumByClass(calls, ce, ca);
                sb::SumByClass(ticks, te, ta);
                sb::SumByClass(repeats, re, ra);
                const std::string head = std::string(fn) + "\t" + site + "\t" + file + "\t" + arg + "\t";
                for (int c = 0; c < sb::kDayClasses; ++c) {
                    if (ce[c] != 0)
                        out << head << "entry\t" << sb::DayClassName(c) << "\t" << ce[c] << "\t" << te[c] * ms << "\t"
                            << re[c] << "\n";
                }
                for (int c = 0; c < sb::kDayClasses; ++c) {
                    if (ca[c] != 0)
                        out << head << "after\t" << sb::DayClassName(c) << "\t" << ca[c] << "\t" << ta[c] * ms << "\t"
                            << ra[c] << "\n";
                }
                if (calls[sb::kOutside] != 0)
                    out << head << "outside\t-\t" << calls[sb::kOutside] << "\t" << ticks[sb::kOutside] * ms << "\t0\n";
            };
            for (int fn = 0; fn < 2; ++fn) rows(kFns[fn], "all", "", "-", g_recalcTotal[fn]);
            for (const RecalcCell& cell : g_recalc) {
                const LONG64 key = cell.key;
                if (key == 0) continue;
                char site[16];
                std::snprintf(site, sizeof site, "0x%X", static_cast<unsigned>(key & 0xFFFFFFFF));
                const int fn = static_cast<int>(key >> 40);
                const int arg = static_cast<int>((key >> 32) & 0xFF);
                rows(kFns[fn & 1], site, FileName(cell.fileRva), fn == kModifierCalc ? (arg ? "true" : "false") : "-",
                     cell);
            }
            out << "site_overflow\t\t\t\t\t\t" << g_recalcOverflow << "\t\t\n";
        });
        Replace(L"monthly_probe_merges.tsv", [](std::ostream& out, double ms) {
            out << "key\tcalls\ttotal_ms\tsrc_entries\tdest_entries\tscanned\tscan_steps\n";
            const char* const kinds[4] = {"sparse<sparse", "sparse<dense", "dense<sparse", "dense<dense"};
            for (int c = 0; c < kContexts; ++c) {
                for (int k = 0; k < 4; ++k) {
                    if (g_mergeByKind[c][k].calls != 0)
                        WriteMerge(out, std::string("kind ") + kContextNames[c] + " " + kinds[k], g_mergeByKind[c][k], ms);
                }
            }
            for (int b = 0; b < 16; ++b) {
                if (g_mergeBySteps[b].calls != 0) WriteMerge(out, "steps_log2 " + std::to_string(b), g_mergeBySteps[b], ms);
            }
            for (int s = 0; s < kSites; ++s) {
                if (g_siteRva[s] == 0) continue;
                char key[32];
                std::snprintf(key, sizeof key, "site 0x%X", static_cast<unsigned>(g_siteRva[s]));
                WriteMerge(out, key, g_mergeBySite[s], ms);
            }
            out << "site_overflow\t" << g_siteOverflow << "\t\t\t\t\t\n";
        });
    } catch (...) {
    }
}

DWORD WINAPI WriterThread(void*) {
    for (;;) {
        Sleep(kWriteEveryMs);
        if (InterlockedExchange(&g_dirty, 0) != 0) WriteFiles();
    }
}

}  // namespace

namespace sb {

bool InstallMonthlyProbe(anvil::Host& host, Mode mode) {
    if (mode == Mode::Off) return false;
    try {
        g_dir = new std::wstring(host.data_dir().wstring());
    } catch (...) {
        return false;
    }
    g_imageBase = host.game().image_base;
    {
        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(g_imageBase);
        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(g_imageBase + dos->e_lfanew);
        g_imageEnd = g_imageBase + nt->OptionalHeader.SizeOfImage;
    }
    g_rootGlobal = host.data(sym::game_root);
    g_rootDate = static_cast<std::size_t>(host.value(sym::root_and_date, "date_offset"));
    Undo undo;
    host.hook(g_monthlyHook, sym::monthly_tick, &MonthlyDetour);
    undo.add(g_monthlyHook);
    host.hook(g_countryHook, sym::country_month, &CountryDetour);
    undo.add(g_countryHook);
    host.hook(g_provinceHook, sym::province_month, &ProvinceDetour);
    undo.add(g_provinceHook);
    host.hook(g_unitsHook, sym::units_month, &UnitsDetour);
    undo.add(g_unitsHook);
    host.hook(g_portHook, sym::port_table, &PortDetour);
    undo.add(g_portHook);
    host.hook(g_mergeHook, sym::modifier_merge, &MergeDetour);
    undo.add(g_mergeHook);
    host.hook(g_randomHook, sym::game_random, &RandomDetour);
    undo.add(g_randomHook);  // a later refusal must not leave it live with g_random still null
    host.hook(g_dayHook, sym::daily_tick, &DayDetour);
    undo.add(g_dayHook);
    g_dayNext = g_dayHook.next_pointer();
    host.hook(g_estateHook, sym::estate_recalc, &EstateDetour);
    undo.add(g_estateHook);
    g_estateNext = g_estateHook.next_pointer();
#define SB_HOOK_PART(id, symbol)                                \
    host.hook(g_partHook_##id, sym::symbol, &PartDetour_##id); \
    undo.add(g_partHook_##id);                                 \
    g_partNext_##id = g_partHook_##id.next_pointer();
    SB_HOOK_PART(country, country_day)
    SB_HOOK_PART(armies, country_day_armies)
    SB_HOOK_PART(p93fe30, country_day_93fe30)
    SB_HOOK_PART(p327dc0, country_day_327dc0)
    SB_HOOK_PART(fleets, country_day_fleets)
    SB_HOOK_PART(p18e7f0, country_day_18e7f0)
    SB_HOOK_PART(p37c730, country_day_37c730)
    SB_HOOK_PART(p358ee0, country_day_358ee0)
    SB_HOOK_PART(p3288b0, country_day_3288b0)
    SB_HOOK_PART(modifiers, country_modifiers)
    SB_HOOK_PART(f9f9500, province_calculate_modifier)
    SB_HOOK_PART(f960330, province_modifiers_fill)
    SB_HOOK_PART(f95dcc0, province_building_slot)
    SB_HOOK_PART(f7a6020, reform_attribute_test)
    SB_HOOK_PART(f373dc0, same_federation_test)
    SB_HOOK_PART(fa5ab80, region_season_test)
#undef SB_HOOK_PART
    {
        constexpr int kPairs = 100000;
        volatile LONG64 sink = 0;
        const LONG64 begin = sb::Ticks();
        for (int i = 0; i < kPairs; ++i) {
            const LONG64 a = sb::Ticks();
            sink = sink + (sb::Ticks() - a);
        }
        g_qpcPairNs = sb::TicksToMs(sb::Ticks() - begin) * 1e6 / kPairs;
    }
    g_monthly = g_monthlyHook.next_pointer();
    g_country = g_countryHook.next_pointer();
    g_province = g_provinceHook.next_pointer();
    g_units = g_unitsHook.next_pointer();
    g_port = g_portHook.next_pointer();
    g_merge = g_mergeHook.next_pointer();
    g_random = g_randomHook.next_pointer();
    InstallDayClock(host, nullptr);  // the day kinds of monthly_probe_recalc.tsv
    undo.keep();
    HANDLE thread = CreateThread(nullptr, 0, WriterThread, nullptr, 0, nullptr);
    if (thread != nullptr) {
        SetThreadDescription(thread, L"bellows monthly_probe writer");
        CloseHandle(thread);
    }
    InterlockedExchange(&EU4SB_MonthlyProbeStats.mode, 1);
    InterlockedExchange(&EU4SB_MonthlyProbeStats.initialized, 1);
    Log(ANVIL_LOG_INFO, "monthly_probe: observing the monthly tick, modifier merges, recalculations and random draws; counters "
        "in monthly_probe*.tsv every %u s", kWriteEveryMs / 1000);
    return true;
}

}  // namespace sb
