// land_maintenance (prototype, off by default): a country's army maintenance (0x34AF20) without a modifier list per
// regiment.
//
// 0x34AF20 sums the maintenance of every army of a country, in five sums. The monthly budget asks it about three
// times per country (through 0x34A7F0), and the interface and the AI ask it too. For every regiment the game
// computes the base cost of its type (0x3C6970, a build cost and two modifier lists) and builds a modifier list
// on the stack to read one value from it; a drilling regiment's list also asks every regiment of its army
// whether it uses drill. Most regiments of a country share their type and category, so most of that is the same
// computation again.
//
// The module's hook does the same walk with the same arithmetic (land_maintenance_core.hpp), and asks the game for
// the base cost once per regiment type, for a category's modifiers once, and for a company's and a leader's once
// per army. It keeps nothing between calls: the answers live on the stack of one call, in which the game's
// functions only read. So there is no key that could miss an input, and any thread may call it.
//
// It leaves the call to the game when the value (id 0x3A) has a value object, which could read other ids of the list,
// and when one of the two drill modifiers has a value for id 0x3A.
//
// "verify" also runs the game's function at every call, compares the five sums and times both; the game's answer
// stays. "on" does that for every 256th call and goes back to the game's function for good after a difference.
// In verify land_maintenance.tsv gets the counters
// every 5 s.
#include "modules.hpp"
#include "../file_write.hpp"
#include "land_maintenance_core.hpp"

#include <sstream>
#include <string>

extern "C" {
// requests = calls, hits = answered by the module, skips = left to the game, verifications = answers checked against
// the game's, mismatches = those with a sum that differed; cacheDisabled = 1 after a difference in "on";
// mode = 1 on / 2 verify.
__declspec(dllexport) sb::Stats EU4SB_LandMaintenanceStats = SB_STATS_INIT;
}

namespace {

namespace lm = sb::land_maintenance;
using Byte = unsigned char;

constexpr DWORD kWriteEveryMs = 5000;
constexpr LONG64 kCheckEvery = 256;

anvil::HookOf<sym::land_maintenance> g_hook;
decltype(g_hook.next_pointer()) g_next = nullptr;
sym::Types::land_maintenance_base::Pointer g_base = nullptr;
sym::Types::regiment_drill_modifier::Pointer g_drillModifier = nullptr;
sym::Types::regiment_category_modifiers::Pointer g_categoryModifiers = nullptr;
sym::Types::leader_personality::Pointer g_personality = nullptr;
sym::Types::regiment_uses_drill::Pointer g_usesDrill = nullptr;
sym::Types::modifier_destroy::Pointer g_destroy = nullptr;
const Byte* const* g_staticModifiers = nullptr;  // the game's static modifiers; null until it first asks for them
const Byte* const* g_definitions = nullptr;      // the modifier definitions table, 0x60 bytes per id

lm::Layout g_layout;
std::size_t g_army = 0x80, g_rented = 0x90, g_self = 0x60, g_orderKind = 0x50;  // vtable offsets
std::size_t g_valueObject = 0x1600;                 // of id 0x3A, in the definitions table
std::size_t g_regimentDrill = 0xF20, g_unitDrill = 0xF30;  // the two drill modifiers, in the static modifiers
std::size_t g_companyModifier = 0x88;               // the modifier list in a company's definition

bool g_verifyOnly = false;
volatile LONG64 g_calls = 0;
volatile LONG64 g_ourTicks = 0, g_gameTicks = 0;  // of the checked calls
std::wstring* g_dir = nullptr;
std::int64_t g_ticksPerSecond = 1;

template <class R> R Virtual(const Byte* object, std::size_t offset) {
    const auto* vtable = lm::At<const Byte*>(object, 0);
    return lm::At<R (*)(const void*)>(vtable, offset)(object);
}

struct Game {
    const Byte* country;

    bool IsArmy(const Byte* unit) { return Virtual<std::uint8_t>(unit, g_army) != 0; }
    bool Rented(const Byte* unit) { return Virtual<std::uint8_t>(unit, g_rented) != 0; }
    std::int32_t Order(const Byte* order) { return Virtual<std::int32_t>(order, g_orderKind); }
    const Byte* Self(const Byte* unit) { return Virtual<const Byte*>(unit, g_self); }
    std::int32_t Base(std::int32_t type, std::int32_t category, bool mercenary) {
        std::int32_t out = 0;
        g_base(const_cast<Byte*>(country), &out, type, category, mercenary ? 1 : 0, nullptr);
        return out;
    }
    // The category's value as the game's list would hold it: the game builds the list (with the drill modifiers,
    // which have no value for the id, as Applies checked) and frees it.
    std::int32_t Category(const Byte* regiment, std::int32_t category, std::uint64_t tag) {
        alignas(16) Byte list[lm::kListSize];
        g_drillModifier(const_cast<Byte*>(regiment), list);
        g_categoryModifiers(category, tag, list);
        const std::int32_t value = lm::Added(list, lm::kModifier);
        g_destroy(list);
        return value;
    }
    std::int32_t Company(const Byte* company) {
        const auto* definition = lm::At<const Byte*>(company, g_layout.companyDefinition);
        return definition == nullptr ? 0 : lm::Added(definition + g_companyModifier, lm::kModifier);
    }
    std::int32_t Leader(const Byte* leader) {
        const auto* personality = static_cast<const Byte*>(g_personality(const_cast<Byte*>(leader)));
        return personality == nullptr ? 0 : lm::Added(personality, lm::kModifier);
    }
    bool CountsDrill(const Byte* regiment) { return g_usesDrill(const_cast<Byte*>(regiment)) != 0; }
};

// The game's definitions table and static modifiers, which it fills while it loads, leave the drill modifiers out
// of the value.
bool Applies() noexcept {
    const Byte* definitions = *g_definitions;
    const Byte* modifiers = *g_staticModifiers;
    if (definitions == nullptr || modifiers == nullptr) return false;
    if (lm::At<const void*>(definitions, g_valueObject) != nullptr) return false;
    for (std::size_t offset : {g_regimentDrill, g_unitDrill}) {
        const auto* drill = lm::At<const Byte*>(modifiers, offset);
        if (drill == nullptr || lm::Added(drill, lm::kModifier) != 0) return false;
    }
    return true;
}

// Both ways, the first one by turns, so neither always finds the data in the cache; the game's answer stays.
std::int32_t* Check(void* country, std::int32_t* out, bool oursFirst) {
    sb::Stats& s = EU4SB_LandMaintenanceStats;
    Game game{static_cast<const Byte*>(country)};
    std::int32_t ours[lm::kSums], theirs[lm::kSums];
    LONG64 t[3];
    t[0] = sb::Ticks();
    if (oursFirst) lm::Compute(g_layout, game.country, ours, game);
    else g_next(country, theirs);
    t[1] = sb::Ticks();
    if (oursFirst) g_next(country, theirs);
    else lm::Compute(g_layout, game.country, ours, game);
    t[2] = sb::Ticks();
    InterlockedExchangeAdd64(&g_ourTicks, oursFirst ? t[1] - t[0] : t[2] - t[1]);
    InterlockedExchangeAdd64(&g_gameTicks, oursFirst ? t[2] - t[1] : t[1] - t[0]);
    InterlockedIncrement64(&s.verifications);
    if (std::memcmp(ours, theirs, sizeof ours) != 0) {
        InterlockedIncrement64(&s.mismatches);
        if (!g_verifyOnly && InterlockedExchange(&s.cacheDisabled, 1) == 0) {
            sb::Log(ANVIL_LOG_WARNING,
                    "land_maintenance: a country's army maintenance differs from the game's (%d %d %d %d %d, the game "
                    "%d %d %d %d %d); back to the game's code",
                    ours[0], ours[1], ours[2], ours[3], ours[4], theirs[0], theirs[1], theirs[2], theirs[3], theirs[4]);
        }
    }
    std::memcpy(out, theirs, sizeof theirs);
    return out;
}

std::int32_t* SB_LandMaintenance(void* country, std::int32_t* out) {
    sb::Stats& s = EU4SB_LandMaintenanceStats;
    InterlockedIncrement64(&s.requests);
    if (s.cacheDisabled != 0 || !Applies()) {
        InterlockedIncrement64(&s.skips);
        return g_next(country, out);
    }
    const LONG64 call = InterlockedIncrement64(&g_calls);
    if (g_verifyOnly || call % kCheckEvery == 0) return Check(country, out, ((g_verifyOnly ? call : call / kCheckEvery) & 1) != 0);
    Game game{static_cast<const Byte*>(country)};
    std::int32_t sums[lm::kSums];
    lm::Compute(g_layout, game.country, sums, game);
    std::memcpy(out, sums, sizeof sums);
    InterlockedIncrement64(&s.hits);
    return out;
}

void WriteFile() {
    const sb::Stats& s = EU4SB_LandMaintenanceStats;
    const double us = 1e6 / static_cast<double>(g_ticksPerSecond);
    try {
        std::ostringstream out;
        out << "mode\tcalls\tanswered\tleft_to_game\tverifications\tmismatches\tdisabled\tmodule_us\tgame_us\n"
            << (g_verifyOnly ? "verify" : "on") << "\t" << s.requests << "\t" << s.hits << "\t" << s.skips << "\t"
            << s.verifications << "\t" << s.mismatches << "\t" << s.cacheDisabled << "\t"
            << static_cast<double>(g_ourTicks) * us << "\t" << static_cast<double>(g_gameTicks) * us << "\n";
        sb::ReplaceFileWith(*g_dir + L"\\land_maintenance.tsv", out.str());
    } catch (...) {
    }
}

DWORD WINAPI WriterThread(void*) {
    LONG64 written = -1;
    for (;;) {
        Sleep(kWriteEveryMs);
        const LONG64 now = EU4SB_LandMaintenanceStats.requests;
        if (now != written) {
            written = now;
            WriteFile();
        }
    }
}

}  // namespace

namespace sb {

bool InstallLandMaintenance(anvil::Host& host, Mode mode) {
    if (mode == Mode::Off) return false;
    g_verifyOnly = mode == Mode::Verify;
    try {
        g_dir = new std::wstring(host.data_dir().wstring());
    } catch (...) {
        return false;
    }
    LARGE_INTEGER frequency;
    QueryPerformanceFrequency(&frequency);
    g_ticksPerSecond = frequency.QuadPart;
    const auto value = [&](auto symbol, const char* name) { return static_cast<std::size_t>(host.value(symbol, name)); };
    lm::Layout& L = g_layout;
    L.units = value(sym::land_maintenance, "units_offset");
    L.nodeNext = value(sym::land_maintenance, "next_offset");
    L.regiments = value(sym::land_maintenance, "regiments_offset");
    L.regimentsEnd = L.regiments + value(sym::land_maintenance_units, "vector_end");
    L.company = value(sym::land_maintenance, "company_offset");
    L.order = value(sym::land_maintenance, "order_offset");
    L.leader = value(sym::land_maintenance_units, "leader_offset");
    L.type = value(sym::land_maintenance_units, "type_offset");
    L.typeId = value(sym::land_maintenance_units, "type_id_offset");
    L.strength = value(sym::land_maintenance_units, "strength_offset");
    L.unit = value(sym::land_maintenance_units, "unit_offset");
    L.tag = value(sym::land_maintenance_units, "tag_offset");
    L.category = value(sym::land_maintenance_units, "category_offset");
    L.companyDefinition = value(sym::land_maintenance_units, "definition_offset");
    L.companyFactor = value(sym::land_maintenance_units, "factor_offset");
    g_army = value(sym::land_maintenance, "army_slot");
    g_rented = value(sym::land_maintenance, "rented_slot");
    g_self = value(sym::land_maintenance, "self_slot");
    g_orderKind = value(sym::land_maintenance, "order_kind_slot");
    g_valueObject = value(sym::land_maintenance_units, "value_object_offset");
    g_regimentDrill = value(sym::regiment_drill_modifier, "modifier_offset");
    g_unitDrill = value(sym::unit_drill_modifier, "modifier_offset");
    g_companyModifier = value(sym::mercenary_modifier, "modifier_offset");
    g_definitions = host.data(sym::modifier_definitions);
    g_staticModifiers = host.data(sym::static_modifiers);
    g_base = host.function(sym::land_maintenance_base);
    g_drillModifier = host.function(sym::regiment_drill_modifier);
    g_categoryModifiers = host.function(sym::regiment_category_modifiers);
    g_personality = host.function(sym::leader_personality);
    g_usesDrill = host.function(sym::regiment_uses_drill);
    g_destroy = host.function(sym::modifier_destroy);
    Undo undo;
    host.hook(g_hook, sym::land_maintenance, &SB_LandMaintenance);
    undo.add(g_hook);
    g_next = g_hook.next_pointer();
    undo.keep();
    InterlockedExchange(&EU4SB_LandMaintenanceStats.mode, g_verifyOnly ? 2 : 1);
    InterlockedExchange(&EU4SB_LandMaintenanceStats.initialized, 1);
    if (g_verifyOnly) {
        HANDLE thread = CreateThread(nullptr, 0, WriterThread, nullptr, 0, nullptr);
        if (thread != nullptr) {
            SetThreadDescription(thread, L"bellows land_maintenance writer");
            CloseHandle(thread);
        }
    }
    Log(ANVIL_LOG_INFO, "land_maintenance: %s the countries' army maintenance", g_verifyOnly ? "checking" : "computing");
    return true;
}

// The lab's in-process switch (lab_ab.cpp), "on" only. The module keeps nothing between calls, so there is nothing to
// forget.
bool SwitchLandMaintenance(anvil::Host& host, bool on) {
    if (!on) {
        g_hook.remove();
        return true;
    }
    host.hook(g_hook, sym::land_maintenance, &SB_LandMaintenance);
    g_next = g_hook.next_pointer();
    return true;
}

}  // namespace sb
