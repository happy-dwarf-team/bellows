// army_power_memo (prototype, off by default): the serial daily country phase's army strength sums, computed in
// parallel before its loop and answered from the inputs they were computed from.
//
// The serial daily country phase (0x75B0D0) runs every country's daily update (0x2EE280) in order on the main thread.
// While the AI is on, each update asks its country's army strength sum (0x93C790 on country + 0x28C0): for every
// army, 0xD46800 sums its regiments' strength (0xAE0F00) from the regiments, the country's technology, modifiers and
// special units, and the army's leader and company. The sum only reads, and the game already calls it on its worker
// threads during the AI stage.
//
// Hooks:
//   0x75B1F3 (mid-hook, main thread, after the unit manager's update and before the country loop): the module walks
//   the countries that have units on its own pool. For each country a thread keeps every word the sum reads
//   (army_power_memo_core.hpp, Walk) and then runs the game's 0x93C790 on it. A country the walk refuses gets no sum.
//   The threads run with the main thread's MXCSR and DLC override byte, inside the game's parallel-loop state
//   (serial_loop.hpp: random draws forbidden, as in the game's parallel loops).
//   0x93C790 (on any thread): a call on the main thread, while the day's sums are kept, for a country with a sum, is
//   answered with that sum when the day's other inputs (date, rebel tag index, MXCSR, DLC override byte) and every
//   kept word still equal the live ones. Any difference, and every other call, runs the game's function.
//   0x75B0D0's return: the day's sums are dropped.
//
// "verify" also runs the game's function at every answer and compares its sum; "on" does that for every 1024th
// answer and goes back to the game's function for good after a difference. A background thread writes the counters
// every 5 s to army_power_memo.tsv.
#include "modules.hpp"
#include "../file_write.hpp"
#include "army_power_memo_core.hpp"
#include "parfor_pool_core.hpp"
#include "serial_loop.hpp"

#include <intrin.h>
#include <xmmintrin.h>

#include <algorithm>
#include <atomic>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

extern "C" {
// requests = main-thread calls of 0x93C790 while the day's sums are kept, hits = answered from a sum, misses = an
// input differed (the game's function ran), skips = the country had no sum, duplicateKeys = sums computed,
// verifications = answers checked against the game's function, mismatches = those that differed, cacheDisabled =
// 1 after a difference in "on", mode = 1 on / 2 verify.
__declspec(dllexport) sb::Stats EU4SB_ArmyPowerMemoStats = SB_STATS_INIT;
}

namespace {

namespace ap = sb::army_power;
namespace pp = sb::parfor_pool;

constexpr DWORD kWriteEveryMs = 5000;
constexpr LONG64 kCheckEvery = 1024;
constexpr std::int32_t kMinCountries = 16;  // fewer countries with units: the game's calls, no pool
constexpr std::int32_t kChunk = 2;
constexpr int kMostWorkers = 7;

anvil::HookOf<sym::army_power> g_hook;
decltype(g_hook.next_pointer()) g_power = nullptr;
anvil::HookOf<sym::country_serial_day> g_dayHook;
decltype(g_dayHook.next_pointer()) g_day = nullptr;
anvil::Change g_entry;
sym::Types::tls_dynamic_init::Pointer g_tlsInit = nullptr;

ap::Layout g_layout;
std::size_t g_cached = 0x28C0, g_armySlot = 0x80, g_date = 0x1DD0, g_tlsGuard = 0xC, g_tlsOverride = 0x10;
std::size_t g_countryList = 0x1D08, g_countryCount = 0x1D14, g_countriesByTag = 0x118;
const unsigned char* const* g_gameState = nullptr;  // the game state; the date at + g_date
const int* g_rebelTag = nullptr;
const unsigned char* const* g_countryDb = nullptr;  // the country database; its countries by tag at + 0x118

struct Entry {
    const unsigned char* country = nullptr;
    std::vector<std::uint64_t> words;
    std::int64_t value = 0;
    bool ok = false;
};

// Built on the main thread at the loop's entry; each entry filled by the one thread that claimed it, read on the
// main thread afterwards.
std::vector<Entry> g_entries;
std::unordered_map<const void*, std::int32_t> g_index;
ap::Globals g_globals;
std::atomic<bool> g_active{false};
DWORD g_mainThread = 0;
pp::Pool* g_pool = nullptr;

struct Job {
    std::uint32_t mxcsr;
    std::uint8_t dlcOverride;
    std::int32_t rebelTag;
    const unsigned char* const* countries;
};
Job g_job{};

bool g_verifyOnly = false;
volatile LONG64 g_checkSequence = 0;
volatile LONG64 g_days = 0, g_countries = 0, g_refused = 0, g_buildTicks = 0;
std::wstring* g_dir = nullptr;
std::int64_t g_ticksPerSecond = 1;

template <class T>
inline T At(const void* base, std::size_t offset) noexcept {
    return ap::At<T>(base, offset);
}

// The game's thread-local block (the image's TLS index is 0): the DLC override byte, after the game's own
// initialisation when the guard is still 0.
unsigned char* TlsBlock() noexcept {
    unsigned char* block = *reinterpret_cast<unsigned char**>(__readgsqword(0x58));
    if (block[g_tlsGuard] == 0) g_tlsInit();
    return block;
}

bool IsArmy(const unsigned char* unit) {
    using Fn = std::uint8_t (*)(const void*);
    const auto* vtable = At<const Fn*>(unit, 0);
    return vtable[g_armySlot / sizeof(Fn)](unit) != 0;
}

ap::Globals DayInputs(std::uint8_t dlcOverride) noexcept {
    ap::Globals g;
    g.date = At<std::int32_t>(*g_gameState, g_date);
    g.rebelTag = *g_rebelTag;
    g.mxcsr = _mm_getcsr();
    g.dlcOverride = dlcOverride;
    return g;
}

// One country on a thread of the pool (or the main thread): its words, then the game's sum.
void BuildItem(void* context, std::int32_t index, volatile long*) {
    const Job& job = *static_cast<const Job*>(context);
    if (_mm_getcsr() != job.mxcsr) _mm_setcsr(job.mxcsr);
    TlsBlock()[g_tlsOverride] = job.dlcOverride;
    Entry& e = g_entries[static_cast<std::size_t>(index)];
    e.ok = false;
    try {
        e.words.clear();
        ap::Recorder recorder{&e.words};
        if (ap::Walk(g_layout, e.country, job.countries, job.rebelTag, IsArmy, recorder) != ap::Result::Same) {
            InterlockedIncrement64(&g_refused);
            return;
        }
    } catch (...) {  // out of memory: no sum for this country
        return;
    }
    std::int64_t value = 0;
    g_power(const_cast<unsigned char*>(e.country) + g_cached, &value, 0);
    e.value = value;
    e.ok = true;
}

void AtLoop(anvil::Cpu& cpu) noexcept {
    g_active.store(false, std::memory_order_release);
    sb::Stats& s = EU4SB_ArmyPowerMemoStats;
    if (s.cacheDisabled != 0) return;
    const auto* state = reinterpret_cast<const unsigned char*>(cpu.rdi);
    const std::int32_t count = At<std::int32_t>(state, g_countryCount);
    const auto* list = At<const unsigned char* const*>(state, g_countryList);
    if (count < kMinCountries || list == nullptr) return;
    std::int32_t n = 0;
    try {
        if (g_pool == nullptr) {
            SYSTEM_INFO info;
            GetSystemInfo(&info);
            const int workers = std::clamp(static_cast<int>(info.dwNumberOfProcessors) - 1, 0, kMostWorkers);
            g_pool = new pp::Pool(workers, 0, L"bellows army_power_memo worker");
        }
        if (g_entries.size() < static_cast<std::size_t>(count)) g_entries.resize(static_cast<std::size_t>(count));
        for (std::int32_t i = 0; i < count; ++i) {
            const unsigned char* c = list[i];
            if (c != nullptr && At<const void*>(c, g_layout.units) != nullptr) g_entries[n++].country = c;
        }
        if (n < kMinCountries) return;
        g_index.clear();
        g_index.reserve(static_cast<std::size_t>(n));
    } catch (...) {
        return;
    }
    const std::uint8_t dlcOverride = TlsBlock()[g_tlsOverride];
    g_job = {_mm_getcsr(), dlcOverride, *g_rebelTag, At<const unsigned char* const*>(*g_countryDb, g_countriesByTag)};
    const std::int64_t begin = pp::Now();
    {
        sb::serial_loop::GameLoopScope scope;
        g_pool->Run(n, kChunk, &BuildItem, &g_job);
    }
    InterlockedExchangeAdd64(&g_buildTicks, pp::Now() - begin);
    try {
        for (std::int32_t i = 0; i < n; ++i)
            if (g_entries[static_cast<std::size_t>(i)].ok) {
                g_index.emplace(g_entries[static_cast<std::size_t>(i)].country, i);
                InterlockedIncrement64(&s.duplicateKeys);
            }
    } catch (...) {
        g_index.clear();
        return;
    }
    InterlockedIncrement64(&g_days);
    InterlockedExchangeAdd64(&g_countries, n);
    g_globals = DayInputs(dlcOverride);
    g_mainThread = GetCurrentThreadId();
    g_active.store(true, std::memory_order_release);
}

std::int64_t* PowerDetour(void* cached, std::int64_t* out, std::uint8_t unused) {
    if (!g_active.load(std::memory_order_acquire) || cached == nullptr || out == nullptr ||
        GetCurrentThreadId() != g_mainThread) {
        return g_power(cached, out, unused);
    }
    sb::Stats& s = EU4SB_ArmyPowerMemoStats;
    InterlockedIncrement64(&s.requests);
    const auto* country = *static_cast<const unsigned char* const*>(cached);
    const auto it = g_index.find(country);
    if (it == g_index.end() || static_cast<const unsigned char*>(cached) != country + g_cached) {
        InterlockedIncrement64(&s.skips);
        return g_power(cached, out, unused);
    }
    const Entry& e = g_entries[static_cast<std::size_t>(it->second)];
    bool same = DayInputs(TlsBlock()[g_tlsOverride]) == g_globals;
    if (same) {
        ap::Comparer compare{e.words.data(), e.words.data() + e.words.size()};
        same = ap::Walk(g_layout, country, At<const unsigned char* const*>(*g_countryDb, g_countriesByTag),
                      g_globals.rebelTag, IsArmy, compare) == ap::Result::Same &&
               compare.Done();
    }
    if (!same) {
        InterlockedIncrement64(&s.misses);
        return g_power(cached, out, unused);
    }
    if (g_verifyOnly || InterlockedIncrement64(&g_checkSequence) % kCheckEvery == 0) {
        std::int64_t game = 0;
        g_power(cached, &game, unused);
        InterlockedIncrement64(&s.verifications);
        if (game != e.value) {
            InterlockedIncrement64(&s.mismatches);
            if (!g_verifyOnly && InterlockedExchange(&s.cacheDisabled, 1) == 0) {
                g_active.store(false, std::memory_order_release);
                sb::Log(ANVIL_LOG_WARNING,
                        "army_power_memo: a country's army strength sum differs from the game's (%lld, the game %lld); "
                        "back to the game's code",
                        static_cast<long long>(e.value), static_cast<long long>(game));
            }
        }
        *out = game;
        return out;
    }
    InterlockedIncrement64(&s.hits);
    *out = e.value;
    return out;
}

void DayDetour(void* state) {
    g_day(state);
    g_active.store(false, std::memory_order_release);
}

void WriteFile() {
    const sb::Stats& s = EU4SB_ArmyPowerMemoStats;
    try {
        std::ostringstream out;
        out << "mode\tdays\tcountries\tsums\trefused\trequests\thits\tmisses\tno_sum\tverifications\tmismatches\tdisabled"
               "\tbuild_ms\n"
            << (g_verifyOnly ? "verify" : "on") << "\t" << g_days << "\t" << g_countries << "\t" << s.duplicateKeys << "\t"
            << g_refused << "\t" << s.requests << "\t" << s.hits << "\t" << s.misses << "\t" << s.skips << "\t"
            << s.verifications << "\t" << s.mismatches << "\t" << s.cacheDisabled << "\t"
            << static_cast<double>(g_buildTicks) * 1000.0 / static_cast<double>(g_ticksPerSecond) << "\n";
        sb::ReplaceFileWith(*g_dir + L"\\army_power_memo.tsv", out.str());
    } catch (...) {
    }
}

DWORD WINAPI WriterThread(void*) {
    LONG64 written = -1;
    for (;;) {
        Sleep(kWriteEveryMs);
        const LONG64 now = g_days + EU4SB_ArmyPowerMemoStats.requests;
        if (now != written) {
            written = now;
            WriteFile();
        }
    }
}

}  // namespace

namespace sb {

bool InstallArmyPowerMemo(anvil::Host& host, Mode mode) {
    if (mode == Mode::Off) return false;
    g_verifyOnly = mode == Mode::Verify;
    try {
        g_dir = new std::wstring(host.data_dir().wstring());
        g_entries.reserve(1024);
    } catch (...) {
        return false;
    }
    g_ticksPerSecond = pp::TicksPerSecond();
    if (!serial_loop::Resolve(host)) return false;
    const auto value = [&](auto symbol, const char* name) { return static_cast<std::size_t>(host.value(symbol, name)); };
    ap::Layout& L = g_layout;
    L.units = value(sym::army_power, "units_offset");
    L.hired = value(sym::army_power, "hired_offset");
    L.hiredCount = value(sym::army_power, "hired_count_offset");
    L.hireDate = value(sym::army_power, "hire_date_offset");
    L.rentedTag = value(sym::army_power, "rented_tag_offset");
    L.owner = value(sym::army_strength, "owner_offset");
    L.rebel = value(sym::army_strength, "rebel_offset");
    L.leader = value(sym::army_strength, "leader_offset");
    L.regiments = value(sym::army_strength, "regiments_offset");
    L.regimentsEnd = value(sym::army_strength, "regiments_end_offset");
    L.regimentStrength = value(sym::army_strength, "regiment_strength_offset");
    L.regimentType = value(sym::army_strength, "regiment_type_offset");
    L.maxMorale = value(sym::regiment_strength, "max_morale_offset");
    L.regimentDrill = value(sym::regiment_strength, "drill_offset");
    L.regimentUsedCategory = value(sym::regiment_strength, "used_category_offset");
    L.regimentCategory = value(sym::regiment_uses_drill, "category_offset");
    L.regimentUnit = value(sym::regiment_uses_drill, "regiment_unit_offset");
    L.mercenary = value(sym::regiment_uses_drill, "mercenary_offset");
    L.specials = value(sym::special_unit_modifiers, "specials_offset");
    L.specialCount = value(sym::special_unit_modifiers, "special_count_offset");
    L.specialModifier = value(sym::special_unit_modifiers, "special_modifier_offset");
    L.technology = value(sym::army_tech_read, "technology_offset");
    L.countryTag = value(sym::army_category_power, "country_tag_offset");
    g_cached = value(sym::country_army_power_call, "cached_offset");
    L.modifierState = g_cached + value(sym::country_modifiers_read, "modifiers_offset");
    L.modifiers = L.modifierState + 8;  // the list follows the state word
    if (static_cast<std::int32_t>(value(sym::country_modifiers_read, "calculating_state")) != ap::kCalculating ||
        value(sym::army_tech_read, "tactics_offset") != L.techFirst + 4 * (L.techWords - 1) ||
        value(sym::army_power, "self_slot") != 0x60 || value(sym::army_power, "rented_slot") != 0x90) {
        return false;
    }
    g_armySlot = value(sym::army_power, "army_slot");
    g_date = value(sym::army_power, "date_offset");
    g_tlsGuard = value(sym::army_power, "tls_guard_offset");
    g_tlsOverride = value(sym::army_power, "tls_override_offset");
    g_countryList = value(sym::country_loop_entry, "list_offset");
    g_countryCount = value(sym::country_loop_entry, "count_offset");
    g_countriesByTag = value(sym::army_strength, "countries_offset");
    g_gameState = host.data(sym::army_power_game_state);
    g_rebelTag = host.data(sym::army_power_rebel_tag);
    g_countryDb = host.data(sym::army_power_countries);
    g_tlsInit = host.function(sym::tls_dynamic_init);
    Undo undo;
    host.hook(g_hook, sym::army_power, &PowerDetour);
    undo.add(g_hook);
    g_power = g_hook.next_pointer();
    host.hook(g_dayHook, sym::country_serial_day, &DayDetour);
    undo.add(g_dayHook);
    g_day = g_dayHook.next_pointer();
    g_entry = host.mid_hook(sym::country_loop_entry, &AtLoop);
    undo.add(g_entry);
    undo.keep();
    InterlockedExchange(&EU4SB_ArmyPowerMemoStats.mode, g_verifyOnly ? 2 : 1);
    InterlockedExchange(&EU4SB_ArmyPowerMemoStats.initialized, 1);
    HANDLE thread = CreateThread(nullptr, 0, WriterThread, nullptr, 0, nullptr);
    if (thread != nullptr) {
        SetThreadDescription(thread, L"bellows army_power_memo writer");
        CloseHandle(thread);
    }
    Log(ANVIL_LOG_INFO, "army_power_memo: %s the country loop's army strength sums before the loop",
        g_verifyOnly ? "checking" : "computing");
    return true;
}

void ReportArmyPowerMemo() {
    if (g_dir != nullptr && EU4SB_ArmyPowerMemoStats.initialized != 0) WriteFile();
}

}  // namespace sb
