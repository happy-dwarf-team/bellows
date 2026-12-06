// war_value_memo (prototype, off by default): keeps a province's war-score cost (0xA19330 with no tooltip) for the
// rest of the day while nothing it is computed from changed (war_value_memo_core.hpp has the argument).
//
// The AI asks for the war-score cost of the same provinces many times a day, on the main thread and on the threads
// of its parallel loop: the peace cost sums (0xA18540), the knowledge refresh (0x93FE30) and the war planning. One
// call is a scan of the province's modifier block, a transformer call and a chain of divisions.
//
// Hooks:
//   0xA19330 (innermost, Anvil 1.28.0, so other plugins' hooks still see every call): with a tooltip, or an owner
//   whose set byte is clear, or an owner without a country, the game's function runs. Otherwise the module reads the
//   key live (core header) and answers from the province's memo when the key is the same; else the game's function
//   runs, and its answer is kept when the key read after it is the one read before it.
//   0x9F9500 (a province's modifier recalculation): the province's counter goes up before and after the call.
//   0xA2B850 (a province's cache reset: load and reset): the generation goes up before and after it. A session
//   change does the same.
//
// "verify" never answers: a call the module would answer runs the game's function too, and an answer that differs
// counts as a mismatch; war_value_memo.tsv gets the counters every 5 s and at exit. "on" counts nothing shared (a
// counter written by every thread would cost what the module saves): every 64th answer of a thread is checked that
// way, and after a mismatch every call goes to the game for good.
#include "modules.hpp"
#include "../file_write.hpp"
#include "war_value_memo_core.hpp"

#include <sstream>
#include <string>

extern "C" {
// requests = calls, hits = would-be answers ("verify") / 0 ("on"), misses = calls the game ran with no usable memo,
// skips = calls left to the game (a tooltip, no owner, an id out of range, answering stopped), verifications = would-be answers the game ran too, mismatches = those where the game
// answered otherwise, cacheDisabled = 1 after a mismatch, mode = 1 on / 2 verify.
__declspec(dllexport) sb::Stats EU4SB_WarValueMemoStats = SB_STATS_INIT;
}

namespace {

using WarValueFn = std::int32_t* (*)(void* province, std::int32_t* out, std::uint8_t full, void* tooltip,
                                     std::int32_t indent);
using SubjectFn = const unsigned char* (*)(const void* country);

WarValueFn g_next = nullptr;
SubjectFn g_subject = nullptr;
anvil::Change g_change;
anvil::HookOf<sym::province_calculate_modifier> g_recalcHook;
anvil::HookOf<sym::province_clear_cached> g_clearHook;
decltype(g_recalcHook.next_pointer()) g_recalc = nullptr;
decltype(g_clearHook.next_pointer()) g_clear = nullptr;

const unsigned char* const* g_countryDb = nullptr;
const unsigned char* const* g_state = nullptr;
const std::int32_t* g_defines[5] = {};

struct Layout {
    std::size_t owner = 0x468, countries = 0x118, provinceId = 0x20, capital = 0x14B8, buildingsBegin = 0x3B0,
                buildingsEnd = 0x3B8, buildingCost = 0x14, buildingFlag = 0x6B, projectsBegin = 0x3C8,
                projectsEnd = 0x3D0, autonomy = 0x428, autonomyLow = 0x2DF0, autonomyHigh = 0x2DF4, colony = 0x3F8,
                colonyFlags = 0x958, subjectFlag = 0x145, fortLevel = 0x2DE0, forts = 0x1FD4, fortDivisor = 0xE1C,
                bonusObject = 0x9A78, date = 0x1DD0;
    std::size_t raw[3] = {0x3E4, 0x3E8, 0x3E0};    // tax, production, manpower
    std::size_t bonus[3] = {0x1C, 0x20, 0x24};
    std::uint8_t colonyBit = 0x10;
};
Layout g_l;

constexpr std::int32_t kProvinces = 1 << 14;  // province ids below this get a memo (two: `full` 0 and 1)
sb::wvm::Slot* g_slots = nullptr;
volatile LONG* g_counters = nullptr;  // per province: odd while its modifiers are recalculated
volatile LONG g_generation = 0;       // odd while a cache reset runs

bool g_verifyOnly = false;
constexpr std::uint32_t kSampleEvery = 64;
thread_local std::uint32_t t_sample = 0;
std::wstring* g_dir = nullptr;
constexpr DWORD kWriteEveryMs = 5000;

template <class T>
inline T At(const void* base, std::size_t offset) noexcept {
    return *reinterpret_cast<const T*>(static_cast<const unsigned char*>(base) + offset);
}

inline std::int32_t Add(std::int32_t a, std::int32_t b) noexcept {
    return static_cast<std::int32_t>(static_cast<std::uint32_t>(a) + static_cast<std::uint32_t>(b));
}

// The key as 0xA19330 reads it; false when the game's function should answer (no owner, no country, no game state).
bool LiveKey(const void* province, std::int32_t id, std::uint8_t full, sb::wvm::Key& k) noexcept {
    const std::uint64_t owner = At<std::uint64_t>(province, g_l.owner);
    if ((owner >> 56) == 0) return false;  // the set byte: the game answers 5000 at once
    const std::int16_t index = static_cast<std::int16_t>(owner >> 32);
    const unsigned char* db = *g_countryDb;
    const unsigned char* state = *g_state;
    if (db == nullptr || state == nullptr || index < 0) return false;
    const void* country = At<const void* const*>(db, g_l.countries)[index];
    if (country == nullptr) return false;
    k.owner = owner;
    k.country = country;
    k.date = At<std::int32_t>(state, g_l.date);
    k.province = static_cast<std::uint32_t>(g_counters[id]);
    k.generation = static_cast<std::uint32_t>(g_generation);
    k.capital = At<std::int32_t>(country, g_l.capital);
    // 0xA0D6B0, 0xA0DFF0, 0xA0DB50 with their third argument 1: the raw value, plus the owner's bonus object's value
    // rounded down to a multiple of 1000 when the province is the capital.
    const void* bonus = At<const void*>(country, g_l.bonusObject);
    const bool isCapital = bonus != nullptr && k.capital == id;
    std::int32_t base[3];
    for (int i = 0; i < 3; ++i) {
        const std::int32_t extra = isCapital ? At<std::int32_t>(bonus, g_l.bonus[i]) / 1000 * 1000 : 0;
        base[i] = Add(At<std::int32_t>(province, g_l.raw[i]), extra);
    }
    k.tax = base[0];
    k.production = base[1];
    k.manpower = base[2];
    std::int32_t buildings = 0;
    auto* it = At<const unsigned char* const*>(province, g_l.buildingsBegin);
    auto* end = At<const unsigned char* const*>(province, g_l.buildingsEnd);
    for (; it != end; it += 2) {
        const unsigned char* building = *it;
        if (At<std::int32_t>(building, g_l.buildingCost) != 0 && At<std::uint8_t>(building, g_l.buildingFlag) != 0)
            ++buildings;
    }
    k.buildings = buildings;
    k.greatProjects = static_cast<std::int32_t>(
        (At<std::intptr_t>(province, g_l.projectsEnd) - At<std::intptr_t>(province, g_l.projectsBegin)) >> 3);
    k.autonomy = At<std::int32_t>(province, g_l.autonomy);
    k.autonomyLow = At<std::int32_t>(province, g_l.autonomyLow);
    k.autonomyHigh = At<std::int32_t>(province, g_l.autonomyHigh);
    k.colony = At<std::int32_t>(province, g_l.colony);
    k.colonyFlag = static_cast<std::uint8_t>(At<std::uint8_t>(province, g_l.colonyFlags) & g_l.colonyBit);
    const unsigned char* subject = g_subject(country);
    k.subject = subject != nullptr ? subject[g_l.subjectFlag] : 0;
    k.fortLevel = At<std::int32_t>(province, g_l.fortLevel);
    k.full = full;
    if (full != 0) {
        k.forts = At<std::int32_t>(country, g_l.forts);
        k.fortDivisor = At<std::int32_t>(country, g_l.fortDivisor);
    }
    for (int i = 0; i < 5; ++i) k.defines[i] = *g_defines[i];
    return true;
}

std::int32_t* SB_WarValue(void* province, std::int32_t* out, std::uint8_t full, void* tooltip, std::int32_t indent) {
    sb::Stats& s = EU4SB_WarValueMemoStats;
    if (tooltip != nullptr || s.cacheDisabled != 0) return g_next(province, out, full, tooltip, indent);
    const std::int32_t id = At<std::int32_t>(province, g_l.provinceId);
    sb::wvm::Key key;
    if (id < 0 || id >= kProvinces || !LiveKey(province, id, full, key))
        return g_next(province, out, full, tooltip, indent);
    sb::wvm::Slot& slot = g_slots[id * 2 + (full != 0 ? 1 : 0)];
    sb::wvm::Record memo;
    if (sb::wvm::Load(slot, memo) && sb::wvm::CanUse(memo, key)) {
        if (++t_sample % kSampleEvery != 0) {
            *out = memo.answer;
            return out;
        }
        g_next(province, out, full, tooltip, indent);
        if (*out != memo.answer && InterlockedExchange(&s.cacheDisabled, 1) == 0)
            sb::Log(ANVIL_LOG_WARNING, "war_value_memo: the game computed another war-score cost than the memo's "
                                       "(province %d); back to the game's code", id);
        return out;
    }
    g_next(province, out, full, tooltip, indent);
    sb::wvm::Key after;
    if (LiveKey(province, id, full, after)) sb::wvm::Remember(slot, key, after, *out);
    return out;
}

std::int32_t* SB_WarValueVerify(void* province, std::int32_t* out, std::uint8_t full, void* tooltip,
                                std::int32_t indent) {
    sb::Stats& s = EU4SB_WarValueMemoStats;
    InterlockedIncrement64(&s.requests);
    const std::int32_t id = At<std::int32_t>(province, g_l.provinceId);
    sb::wvm::Key key;
    if (tooltip != nullptr || id < 0 || id >= kProvinces || !LiveKey(province, id, full, key)) {
        InterlockedIncrement64(&s.skips);
        return g_next(province, out, full, tooltip, indent);
    }
    sb::wvm::Slot& slot = g_slots[id * 2 + (full != 0 ? 1 : 0)];
    sb::wvm::Record memo;
    const bool usable = sb::wvm::Load(slot, memo) && sb::wvm::CanUse(memo, key);
    g_next(province, out, full, tooltip, indent);
    if (usable) {
        InterlockedIncrement64(&s.hits);
        InterlockedIncrement64(&s.verifications);
        if (*out != memo.answer) {
            if (InterlockedIncrement64(&s.mismatches) <= 8)
                sb::Log(ANVIL_LOG_WARNING, "war_value_memo: mismatch on province %d (full %d): game %d, memo %d", id,
                        full, *out, memo.answer);
        }
        return out;
    }
    InterlockedIncrement64(&s.misses);
    sb::wvm::Key after;
    if (LiveKey(province, id, full, after)) sb::wvm::Remember(slot, key, after, *out);
    return out;
}

void RecalcDetour(void* province) {
    const std::int32_t id = At<std::int32_t>(province, g_l.provinceId);
    const bool tracked = id >= 0 && id < kProvinces;
    if (tracked) InterlockedIncrement(&g_counters[id]);
    g_recalc(province);
    if (tracked) InterlockedIncrement(&g_counters[id]);
}

void ClearDetour(void* province) {
    InterlockedIncrement(&g_generation);
    g_clear(province);
    InterlockedIncrement(&g_generation);
}

void WriteFile() {
    const sb::Stats& s = EU4SB_WarValueMemoStats;
    try {
        std::ostringstream out;
        out << "calls\twould_answer\tgame_runs\tleft_to_game\tverifications\tmismatches\tdisabled\n"
            << s.requests << "\t" << s.hits << "\t" << s.misses << "\t" << s.skips << "\t" << s.verifications << "\t"
            << s.mismatches << "\t" << s.cacheDisabled << "\n";
        sb::ReplaceFileWith(*g_dir + L"\\war_value_memo.tsv", out.str());
    } catch (...) {
    }
}

DWORD WINAPI WriterThread(void*) {
    LONG64 written = -1;
    for (;;) {
        Sleep(kWriteEveryMs);
        const LONG64 now = EU4SB_WarValueMemoStats.requests;
        if (now != written) {
            written = now;
            WriteFile();
        }
    }
}

}  // namespace

namespace sb {

bool InstallWarValueMemo(anvil::Host& host, Mode mode) {
    // The innermost hook needs Anvil 1.28.0 (the same host call as text_lexer's).
    if (mode == Mode::Off || !TextLexerAvailable(host)) return false;
    g_verifyOnly = mode == Mode::Verify;
    try {
        g_dir = new std::wstring(host.data_dir().wstring());
        g_slots = new sb::wvm::Slot[kProvinces * 2];
        g_counters = new LONG[kProvinces]();
    } catch (...) {
        return false;
    }
    const auto value = [&](const char* name) { return static_cast<std::size_t>(host.value(sym::war_value, name)); };
    // symbols.toml pins every offset below with `is`, and the whole of each function with its hash.
    g_l.owner = value("owner_offset");
    g_l.countries = value("countries_offset");
    g_l.provinceId = value("province_id_offset");
    g_l.capital = value("capital_offset");
    g_l.buildingsBegin = value("buildings_begin_offset");
    g_l.buildingsEnd = value("buildings_end_offset");
    g_l.buildingCost = value("building_cost_offset");
    g_l.buildingFlag = value("building_flag_offset");
    g_l.projectsBegin = value("projects_begin_offset");
    g_l.projectsEnd = value("projects_end_offset");
    g_l.autonomy = value("autonomy_offset");
    g_l.autonomyLow = value("autonomy_low_offset");
    g_l.autonomyHigh = value("autonomy_high_offset");
    g_l.colony = value("colony_offset");
    g_l.colonyFlags = value("colony_flags_offset");
    g_l.colonyBit = static_cast<std::uint8_t>(value("colony_bit"));
    g_l.subjectFlag = value("subject_flag_offset");
    g_l.fortLevel = value("fort_level_offset");
    g_l.forts = value("forts_offset");
    g_l.fortDivisor = value("fort_divisor_offset");
    g_l.date = static_cast<std::size_t>(host.value(sym::relation_truce, "current_date_offset"));
    const auto base = [&](const auto& symbol, int i) {
        if (static_cast<std::size_t>(host.value(symbol, "bonus_object_offset")) != g_l.bonusObject ||
            static_cast<std::size_t>(host.value(symbol, "bonus_capital_offset")) != g_l.capital)
            throw anvil::Error(ANVIL_ERROR_INVALID_ARGUMENT, "war_value_memo: a base development read differs");
        g_l.raw[i] = static_cast<std::size_t>(host.value(symbol, "raw_offset"));
        g_l.bonus[i] = static_cast<std::size_t>(host.value(symbol, "bonus_offset"));
    };
    g_l.bonusObject = static_cast<std::size_t>(host.value(sym::war_value_base_tax, "bonus_object_offset"));
    base(sym::war_value_base_tax, 0);
    base(sym::war_value_base_production, 1);
    base(sym::war_value_base_manpower, 2);
    g_countryDb = host.data(sym::war_value_country_db);
    g_state = host.data(sym::war_value_game_state);
    g_defines[0] = host.data(sym::war_value_province_cap);
    g_defines[1] = host.data(sym::war_value_capital_mult);
    g_defines[2] = host.data(sym::war_value_project_mult);
    g_defines[3] = host.data(sym::war_value_autonomy_mult);
    g_defines[4] = host.data(sym::war_value_fort_ratio);
    g_subject = host.function(sym::war_value_subject);
    Undo undo;
    // The writers first: a memo is never used while a recalculation or a load could go unnoticed.
    host.hook(g_recalcHook, sym::province_calculate_modifier, &RecalcDetour);
    undo.add(g_recalcHook);
    g_recalc = g_recalcHook.next_pointer();
    host.hook(g_clearHook, sym::province_clear_cached, &ClearDetour);
    undo.add(g_clearHook);
    g_clear = g_clearHook.next_pointer();
    AnvilChange* handle = nullptr;
    const AnvilResult r = host.c_api().hook_function_innermost(
        host.self(), sym::war_value.id, reinterpret_cast<void*>(g_verifyOnly ? &SB_WarValueVerify : &SB_WarValue),
        reinterpret_cast<void**>(&g_next), &handle);
    if (r != ANVIL_OK) throw anvil::Error(r, "hook_function_innermost war_value refused");
    g_change = anvil::Change(handle);
    undo.keep();
    InterlockedExchange(&EU4SB_WarValueMemoStats.mode, g_verifyOnly ? 2 : 1);
    InterlockedExchange(&EU4SB_WarValueMemoStats.initialized, 1);
    if (g_verifyOnly) {
        HANDLE thread = CreateThread(nullptr, 0, WriterThread, nullptr, 0, nullptr);
        if (thread != nullptr) {
            SetThreadDescription(thread, L"bellows war_value_memo writer");
            CloseHandle(thread);
        }
    }
    Log(ANVIL_LOG_INFO, "war_value_memo: %s the war-score cost of provinces (innermost hook)",
        g_verifyOnly ? "checking" : "keeping");
    return true;
}

void ReportWarValueMemo() {
    if (g_dir != nullptr && EU4SB_WarValueMemoStats.initialized != 0) WriteFile();
}

// A save loaded or left: no memo of the old game is used again.
void NoteWarValueMemoSession() noexcept {
    InterlockedIncrement(&g_generation);
    InterlockedIncrement(&g_generation);
}

}  // namespace sb
