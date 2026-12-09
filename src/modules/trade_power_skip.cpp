// trade_power_skip (prototype, off by default): keeps a province's daily trade power (0xA21650) while nothing it is
// computed from changed (trade_power_skip_core.hpp has the argument).
//
// 0xA21650 runs once a day for every province, from the province's daily update on the main thread, and stores
// 0xA20CA0(province) into province + 0x890. 0xA20CA0 reads the trade node, the controller's technology byte, a trade
// company entry, and four modifier keys through the modifier transformers; the modifier blocks change only when the
// province's or the controller's modifiers are recalculated.
//
// Hooks:
//   0xA21650 (innermost, Anvil 1.28.0): reads the node, its virtual +0x40, the controller's country and technology
//   byte, and the trade company byte live, as 0xA20CA0 does. When one of the first three makes 0xA20CA0 return 0,
//   the game's function runs. Otherwise, with a memo of the same key, the module stores the memo's power; else the
//   game's function runs and the module keeps what it stored.
//   0x9F9500 (a province's modifier recalculation) and 0x327DC0 (a country's): the province's or the country's
//   counter goes up before and after the call, so a memo never outlives a recalculation.
//   0xA2B850 and 0x329230 (a province's and a country's cache reset: load and reset): the generation goes up
//   before and after them. A session change does the same.
//
// "verify" never keeps: a call the module would answer runs the game's function, and a stored value that differs
// from the memo's counts as a mismatch. "on" checks every 64th answer that way and leaves every call to the game for
// good after a mismatch. A background thread writes the counters every 5 s to trade_power_skip.tsv.
#include "modules.hpp"
#include "../file_write.hpp"
#include "trade_power_skip_core.hpp"

#include <sstream>
#include <string>

extern "C" {
// requests = calls, hits = calls answered from a memo, misses = calls the game ran (and the memo was taken after),
// skips = calls left to the game without a memo (an id out of range, a power of 0 by the node or technology test,
// answering stopped), verifications = would-be answers the game ran too, mismatches = those where the game stored
// another value, cacheDisabled = 1 after a mismatch in "on", mode = 1 on / 2 verify.
__declspec(dllexport) sb::Stats EU4SB_TradePowerSkipStats = SB_STATS_INIT;
}

namespace {

using RecalcFn = void (*)(void* province);
using NodeCheckFn = bool (*)(const void* node);
using CompanyLookupFn = const unsigned char* (*)(const void* region, std::uint64_t owner);

RecalcFn g_next = nullptr;
anvil::Change g_recalcChange;
anvil::HookOf<sym::province_calculate_modifier> g_provinceHook;
anvil::HookOf<sym::country_day_327dc0> g_countryHook;
anvil::HookOf<sym::province_clear_cached> g_provinceClearHook;
anvil::HookOf<sym::country_clear_cached> g_countryClearHook;
decltype(g_provinceHook.next_pointer()) g_province = nullptr;
decltype(g_countryHook.next_pointer()) g_country = nullptr;
decltype(g_provinceClearHook.next_pointer()) g_provinceClear = nullptr;
decltype(g_countryClearHook.next_pointer()) g_countryClear = nullptr;

const unsigned char* const* g_countryDb = nullptr;
CompanyLookupFn g_companyLookup = nullptr;
std::size_t g_provinceId = 0x20, g_power = 0x890, g_node = 0xE8, g_nodeCheck = 0x40, g_controller = 0x470,
            g_countries = 0x118, g_technology = 0x2440, g_technologyFlag = 0x79, g_companyFlags = 0x958, g_owner = 0x468,
            g_region = 0x8A8, g_companyFlag = 0x40, g_countryTag = 0x20;
std::uint8_t g_companyBit = 4;

constexpr std::int32_t kProvinces = 1 << 15;  // province ids below this get a memo
constexpr std::int32_t kCountries = 1 << 13;  // country ids below this have a counter
struct Slot {
    volatile LONG counter = 0;  // odd while the province's modifiers are recalculated
    sb::tps::Memo memo;
};
Slot* g_slots = nullptr;
volatile LONG* g_countryCounters = nullptr;  // odd while the country's modifiers are recalculated
volatile LONG g_generation = 0;              // odd while a cache reset runs

bool g_verifyOnly = false;
std::uint32_t g_sample = 0;
constexpr std::uint32_t kSampleEvery = 64;
std::wstring* g_dir = nullptr;
constexpr DWORD kWriteEveryMs = 5000;

template <class T>
inline T At(const void* base, std::size_t offset) noexcept {
    return *reinterpret_cast<const T*>(static_cast<const unsigned char*>(base) + offset);
}

// A tag's id: the 16-bit value in the upper half of the 8-byte tag, as 0xA20CA0 reads it (shr 32, movsx).
inline std::int32_t TagId(std::uint64_t tag) noexcept { return static_cast<std::int16_t>(tag >> 32); }

// The live part of the key, as 0xA20CA0 reads it; false when 0xA20CA0 returns 0 before it reads any modifier.
bool LiveKey(const void* province, std::int32_t& controllerId, sb::tps::Key& key) {
    const void* node = At<const void*>(province, g_node);
    if (node == nullptr) return false;
    const auto check = At<NodeCheckFn>(At<const void*>(node, 0), g_nodeCheck);
    if (!check(node)) return false;
    controllerId = TagId(At<std::uint64_t>(province, g_controller));
    if (controllerId < 0 || controllerId >= kCountries) return false;
    const unsigned char* db = *g_countryDb;
    if (db == nullptr) return false;
    const void* country = At<const void* const*>(db, g_countries)[controllerId];
    if (country == nullptr || At<std::uint8_t>(At<const void*>(country, g_technology), g_technologyFlag) == 0) return false;
    std::int32_t company = 0;
    if ((At<std::uint8_t>(province, g_companyFlags) & g_companyBit) != 0) {
        const unsigned char* entry = g_companyLookup(At<const void*>(province, g_region), At<std::uint64_t>(province, g_owner));
        if (entry != nullptr) company = entry[g_companyFlag];
    }
    key.node = node;
    key.country = country;
    key.company = company;
    return true;
}

inline void Counters(const Slot& slot, std::int32_t controllerId, sb::tps::Key& key) noexcept {
    key.province = static_cast<std::uint32_t>(slot.counter);
    key.controller = static_cast<std::uint32_t>(g_countryCounters[controllerId]);
    key.generation = static_cast<std::uint32_t>(g_generation);
}

void SB_Recalc(void* province) {
    sb::Stats& s = EU4SB_TradePowerSkipStats;
    s.requests = s.requests + 1;
    const std::int32_t id = At<std::int32_t>(province, g_provinceId);
    std::int32_t controllerId = -1;
    sb::tps::Key key;
    if (id < 0 || id >= kProvinces || s.cacheDisabled != 0 || !LiveKey(province, controllerId, key)) {
        s.skips = s.skips + 1;
        g_next(province);
        return;
    }
    Slot& slot = g_slots[id];
    Counters(slot, controllerId, key);
    auto* stored = reinterpret_cast<std::int32_t*>(static_cast<unsigned char*>(province) + g_power);
    if (sb::tps::CanUse(slot.memo, key)) {
        if (!g_verifyOnly && ++g_sample % kSampleEvery != 0) {
            s.hits = s.hits + 1;
            *stored = slot.memo.power;
            return;
        }
        // A checked answer: the game's function must store the memo's power.
        g_next(province);
        s.verifications = s.verifications + 1;
        if (*stored != slot.memo.power) {
            s.mismatches = s.mismatches + 1;
            slot.memo.valid = false;
            if (!g_verifyOnly && InterlockedExchange(&s.cacheDisabled, 1) == 0)
                sb::Log(ANVIL_LOG_WARNING, "trade_power_skip: the game computed another trade power than the memo's "
                                           "(province %d); back to the game's code", id);
        }
        return;
    }
    s.misses = s.misses + 1;
    g_next(province);
    sb::tps::Key after = key;
    Counters(slot, controllerId, after);
    sb::tps::Remember(slot.memo, key, after, *stored);
}

void ProvinceDetour(void* province) {
    const std::int32_t id = At<std::int32_t>(province, g_provinceId);
    const bool tracked = id >= 0 && id < kProvinces;
    if (tracked) InterlockedIncrement(&g_slots[id].counter);
    g_province(province);
    if (tracked) InterlockedIncrement(&g_slots[id].counter);
}

void CountryDetour(void* country, char* a2, std::uint8_t a3) {
    const std::int32_t id = TagId(At<std::uint64_t>(country, g_countryTag));
    const bool tracked = id >= 0 && id < kCountries;
    if (tracked) InterlockedIncrement(&g_countryCounters[id]);
    g_country(country, a2, a3);
    if (tracked) InterlockedIncrement(&g_countryCounters[id]);
}

void ProvinceClearDetour(void* province) {
    InterlockedIncrement(&g_generation);
    g_provinceClear(province);
    InterlockedIncrement(&g_generation);
}

void CountryClearDetour(void* country) {
    InterlockedIncrement(&g_generation);
    g_countryClear(country);
    InterlockedIncrement(&g_generation);
}

void WriteFile() {
    const sb::Stats& s = EU4SB_TradePowerSkipStats;
    try {
        std::ostringstream out;
        out << "calls\tanswered\tgame_runs\tverifications\tmismatches\tleft_to_game\n"
            << s.requests << "\t" << s.hits << "\t" << s.misses << "\t" << s.verifications << "\t" << s.mismatches << "\t"
            << s.skips << "\n";
        sb::ReplaceFileWith(*g_dir + L"\\trade_power_skip.tsv", out.str());
    } catch (...) {
    }
}

DWORD WINAPI WriterThread(void*) {
    LONG64 written = -1;
    for (;;) {
        Sleep(kWriteEveryMs);
        const LONG64 now = EU4SB_TradePowerSkipStats.requests;
        if (now != written) {
            written = now;
            WriteFile();
        }
    }
}

}  // namespace

namespace sb {

bool InstallTradePowerSkip(anvil::Host& host, Mode mode) {
    // The recalculation's hook is innermost: Anvil 1.28.0 (the same host call as text_lexer's).
    if (mode == Mode::Off || !TextLexerAvailable(host)) return false;
    g_verifyOnly = mode == Mode::Verify;
    try {
        g_dir = new std::wstring(host.data_dir().wstring());
        g_slots = new Slot[kProvinces];
        g_countryCounters = new LONG[kCountries]();
    } catch (...) {
        return false;
    }
    const auto calc = [&](const char* name) { return static_cast<std::size_t>(host.value(sym::trade_power_calc, name)); };
    // symbols.toml pins every offset below with `is`; the whole of 0xA20CA0 with its hash.
    g_node = calc("node_offset");
    g_nodeCheck = calc("node_check_slot");
    g_controller = calc("controller_offset");
    g_countries = calc("countries_offset");
    g_technology = calc("technology_offset");
    g_technologyFlag = calc("technology_flag_offset");
    g_companyFlags = calc("company_flags_offset");
    g_companyBit = static_cast<std::uint8_t>(calc("company_bit"));
    g_owner = calc("owner_offset");
    g_region = calc("region_offset");
    g_companyFlag = calc("company_flag_offset");
    g_power = static_cast<std::size_t>(host.value(sym::trade_power_recalc, "power_offset"));
    g_provinceId = static_cast<std::size_t>(host.value(sym::province_calculate_modifier, "province_id_offset"));
    g_countryTag = static_cast<std::size_t>(host.value(sym::country_modifier_tag_read, "tag_offset"));
    g_countryDb = host.data(sym::trade_power_country_db);
    g_companyLookup = reinterpret_cast<CompanyLookupFn>(host.data(sym::trade_power_company_lookup));
    Undo undo;
    // The writers first: a memo is never used while a recalculation or a load could go unnoticed.
    host.hook(g_provinceHook, sym::province_calculate_modifier, &ProvinceDetour);
    undo.add(g_provinceHook);
    g_province = g_provinceHook.next_pointer();
    host.hook(g_countryHook, sym::country_day_327dc0, &CountryDetour);
    undo.add(g_countryHook);
    g_country = g_countryHook.next_pointer();
    host.hook(g_provinceClearHook, sym::province_clear_cached, &ProvinceClearDetour);
    undo.add(g_provinceClearHook);
    g_provinceClear = g_provinceClearHook.next_pointer();
    host.hook(g_countryClearHook, sym::country_clear_cached, &CountryClearDetour);
    undo.add(g_countryClearHook);
    g_countryClear = g_countryClearHook.next_pointer();
    AnvilChange* handle = nullptr;
    const AnvilResult r = host.c_api().hook_function_innermost(host.self(), sym::trade_power_recalc.id,
                                                               reinterpret_cast<void*>(&SB_Recalc),
                                                               reinterpret_cast<void**>(&g_next), &handle);
    if (r != ANVIL_OK) throw anvil::Error(r, "hook_function_innermost trade_power_recalc refused");
    g_recalcChange = anvil::Change(handle);
    undo.keep();
    InterlockedExchange(&EU4SB_TradePowerSkipStats.mode, g_verifyOnly ? 2 : 1);
    InterlockedExchange(&EU4SB_TradePowerSkipStats.initialized, 1);
    HANDLE thread = CreateThread(nullptr, 0, WriterThread, nullptr, 0, nullptr);
    if (thread != nullptr) {
        SetThreadDescription(thread, L"bellows trade_power_skip writer");
        CloseHandle(thread);
    }
    Log(ANVIL_LOG_INFO, "trade_power_skip: %s the daily trade power of provinces", g_verifyOnly ? "checking" : "keeping");
    return true;
}

void ReportTradePowerSkip() {
    if (g_dir != nullptr && EU4SB_TradePowerSkipStats.initialized != 0) WriteFile();
}

// A save loaded or left: no memo of the old game is used again.
void NoteTradePowerSkipSession() noexcept {
    InterlockedIncrement(&g_generation);
    InterlockedIncrement(&g_generation);
}

}  // namespace sb
