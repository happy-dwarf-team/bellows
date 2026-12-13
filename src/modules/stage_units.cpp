// stage_units (prototype, off by default): during the AI stage 0x77D8A0, one strength per unit for every worker
// thread (0x177DF0), and no walk of the neighbours' unit lists for a province without other land units (0xEDD00,
// 0xED7F0, 0x10D600, 0x971B60). stage_units_core.hpp has the two rules, docs/design.md why they hold.
//
// A hook on the stage opens it. The first hooked call inside it reads every province's unit list (Build); until
// that is done the other threads' calls, and every call outside the stage, run the game's function.
//
// "verify" also runs the game's function for every answer and compares; "on" does that for every 1024th answer of a
// thread and goes back to the game's functions for good after a difference. stage_units.tsv in the data directory
// gets the counters every 5 s while they change.
#include "stage_units_core.hpp"
#include "../file_write.hpp"
#include "modules.hpp"

#include <xmmintrin.h>

#include <algorithm>
#include <climits>
#include <iterator>
#include <sstream>
#include <string>

extern "C" {
// requests = calls inside a stage, hits = calls answered here, misses = strengths worked out, skips = calls left to
// the game inside a stage, verifications and mismatches = comparisons with the game's function (both live),
// cacheDisabled = 1 after a difference in "on", mode = 1 on / 2 verify. The first four every 5 s.
__declspec(dllexport) sb::Stats EU4SB_StageUnitsStats = SB_STATS_INIT;
}

namespace {

namespace su = sb::stage_units;

using A = std::uint64_t;
using UnitsFn = sym::Types::units_in_province::Pointer;

anvil::HookOf<sym::ai_job> g_jobHook;
anvil::HookOf<sym::strength_factor> g_strengthHook;
anvil::HookOf<sym::enemy_at> g_enemyHook;
anvil::HookOf<sym::enemy_arrival> g_arrivalHook;
anvil::HookOf<sym::units_in_province> g_unitsHook;
anvil::HookOf<sym::units_in_province_fixed> g_fixedHook;
sym::Types::ai_job::Pointer g_job = nullptr;
sym::Types::strength_factor::Pointer g_strength = nullptr;
sym::Types::enemy_at::Pointer g_enemy = nullptr;
sym::Types::enemy_arrival::Pointer g_arrival = nullptr;
UnitsFn g_unitsNext[2] = {};  // 0x10D600, 0x971B60

const unsigned char* const* g_world = nullptr;  // the game state's instance pointer
const unsigned char* const* g_map = nullptr;    // the map's
bool g_verifyOnly = false;
std::wstring* g_dir = nullptr;
constexpr std::uint32_t kCheckEvery = 1024;
constexpr DWORD kWriteEveryMs = 5000;

// Offsets the hooked functions' bytes pin (symbols.toml: enemy_at, enemy_arrival, units_in_province and
// units_in_province_fixed cover the whole functions; knowledge_map_province the map's province array).
constexpr std::size_t kProvinces = 0x1CA8, kMapProvinces = 0x6F0, kMapProvincesEnd = 0x6F8, kProvinceSize = 0x2E10;
constexpr std::size_t kUnits = 0x350, kNodeUnit = 0x00, kNodeNext = 0x10;
constexpr std::size_t kFleetSlot = 0x88, kPath = 0x100, kPathCount = 0x110;
constexpr std::size_t kArrayCount = 0x14;  // the count of the unit arrays 0x10D600 fills

struct World {
    const unsigned char* base = nullptr;
    std::size_t count = 0;

    std::size_t Provinces() const noexcept { return count; }
    void Ahead(std::size_t i) const noexcept {
        constexpr std::size_t kAhead = 8;
        if (i + kAhead < count)
            _mm_prefetch(reinterpret_cast<const char*>(base + (i + kAhead) * kProvinceSize + kUnits), _MM_HINT_T0);
    }
    const unsigned char* First(std::size_t i) const noexcept {
        return sb::Read<const unsigned char*>(base, i * kProvinceSize + kUnits);
    }
    const unsigned char* Next(const unsigned char* node) const noexcept {
        return sb::Read<const unsigned char*>(node, kNodeNext);
    }
    const void* Unit(const unsigned char* node) const noexcept { return sb::Read<const void*>(node, kNodeUnit); }
    bool Fleet(const void* unit) const noexcept {
        using Fn = bool (*)(const void*);
        return sb::Read<Fn>(sb::Read<const unsigned char*>(unit, 0), kFleetSlot)(unit);
    }
    std::int64_t PathStart(const void* unit) const noexcept {
        if (sb::Read<std::int32_t>(unit, kPathCount) < 1) return su::kNoPath;
        const std::int32_t id = sb::Read<std::int32_t>(sb::Read<const void*>(unit, kPath), 0);
        return id < 0 ? su::kBadPath : id;
    }
};

enum : int { kClosed, kOpen, kBuilding, kReady };
std::atomic<int> g_state{kClosed};
su::Stage g_stage;
const unsigned char* g_base = nullptr;  // the stage's province array
volatile LONG64 g_stages = 0, g_built = 0, g_buildTicks = 0, g_unitCount = 0;

// Counters of one thread, so that the workers do not share a cache line on every call.
enum Kind { kStrength, kEnemy, kArrival, kStanding, kStandingFixed, kKinds };
struct alignas(64) Counters {
    std::atomic<std::int64_t> calls[kKinds] = {};
    std::atomic<std::int64_t> answered[kKinds] = {};
    std::atomic<std::int64_t> checked[kKinds] = {};
    std::atomic<std::int64_t> worked{0};  // strengths worked out
    std::uint32_t sinceCheck = 0;
};
SRWLOCK g_countersLock = SRWLOCK_INIT;
std::vector<Counters*>* g_counters = nullptr;
Counters g_spare;  // for a thread whose own could not be allocated
thread_local Counters* t_counters = nullptr;

Counters& Mine() noexcept {
    if (t_counters != nullptr) return *t_counters;
    t_counters = &g_spare;
    AcquireSRWLockExclusive(&g_countersLock);
    try {
        auto own = std::make_unique<Counters>();
        g_counters->push_back(own.get());
        t_counters = own.release();  // lives as long as the process
    } catch (...) {
    }
    ReleaseSRWLockExclusive(&g_countersLock);
    return *t_counters;
}
void Bump(std::atomic<std::int64_t>& n) noexcept {
    n.store(n.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
}
bool CheckDue(Counters& c) noexcept { return g_verifyOnly || ++c.sinceCheck % kCheckEvery == 0; }

SRWLOCK g_diffLock = SRWLOCK_INIT;
std::vector<std::string>* g_diffs = nullptr;
constexpr std::size_t kMaxDiffs = 200;
constexpr const char* kKindNames[] = {"strength", "enemy", "arrival", "standing", "standing_fixed"};

void Checked(Kind kind, bool same, const void* unit, std::int64_t province, std::int64_t ours, std::int64_t game) {
    InterlockedIncrement64(&EU4SB_StageUnitsStats.verifications);
    Bump(Mine().checked[kind]);
    if (same) return;
    InterlockedIncrement64(&EU4SB_StageUnitsStats.mismatches);
    AcquireSRWLockExclusive(&g_diffLock);
    try {
        if (g_diffs->size() < kMaxDiffs) {
            std::ostringstream o;
            o << g_stages << "\t" << kKindNames[kind] << "\t" << unit << "\t" << province << "\t" << ours << "\t" << game;
            g_diffs->push_back(o.str());
        }
    } catch (...) {
    }
    ReleaseSRWLockExclusive(&g_diffLock);
    if (!g_verifyOnly && InterlockedExchange(&EU4SB_StageUnitsStats.cacheDisabled, 1) == 0)
        sb::Log(ANVIL_LOG_WARNING, "stage_units: a %s answer differed from the game's; back to the game's functions",
                kKindNames[kind]);
}

bool BuildStage() noexcept {
    const LONG64 start = sb::Ticks();
    World w;
    const unsigned char* world = *g_world;
    const unsigned char* map = *g_map;
    if (world == nullptr || map == nullptr) return false;
    w.base = sb::Read<const unsigned char*>(map, kMapProvinces);
    const auto end = sb::Read<const unsigned char*>(map, kMapProvincesEnd);
    if (w.base == nullptr || end <= w.base || sb::Read<const unsigned char*>(world, kProvinces) != w.base) return false;
    w.count = static_cast<std::size_t>(end - w.base) / kProvinceSize;
    try {
        if (!su::Build(w, g_stage)) return false;
    } catch (...) {  // out of memory: the stage is the game's
        return false;
    }
    g_base = w.base;
    InterlockedIncrement64(&g_built);
    InterlockedExchange64(&g_unitCount, static_cast<LONG64>(g_stage.found.size()));
    InterlockedExchangeAdd64(&g_buildTicks, sb::Ticks() - start);
    return true;
}

// Whether this stage's look is there; the first call of a stage takes it.
bool Ready() noexcept {
    int s = g_state.load(std::memory_order_acquire);
    if (s == kReady) return EU4SB_StageUnitsStats.cacheDisabled == 0;
    if (s != kOpen || !g_state.compare_exchange_strong(s, kBuilding, std::memory_order_acq_rel)) return false;
    const bool ok = BuildStage();
    g_state.store(ok ? kReady : kClosed, std::memory_order_release);
    return ok;
}

// The stage runs on the pool and returns when every item is done, so no call of it is left when it closes.
void JobDetour(void* list, void* arg) {
    if (EU4SB_StageUnitsStats.cacheDisabled == 0) {
        InterlockedIncrement64(&g_stages);
        g_state.store(kOpen, std::memory_order_release);
    }
    g_job(list, arg);
    g_state.store(kClosed, std::memory_order_release);
}

std::int64_t* StrengthDetour(void* self, std::int64_t* out, void* unit, int* most) {
    if (!Ready()) return g_strength(self, out, unit, most);
    Counters& c = Mine();
    Bump(c.calls[kStrength]);
    su::Strength* s = g_stage.units.Find(unit);
    if (s == nullptr) return g_strength(self, out, unit, most);  // not a unit of the map's lists
    if (s->Ready()) {
        if (CheckDue(c)) {
            const int want = std::max(*most, static_cast<int>(s->most));
            g_strength(self, out, unit, most);
            Checked(kStrength, *out == s->value && *most == want, unit, -1, s->value, *out);
            return out;
        }
        Bump(c.answered[kStrength]);
        *most = std::max(*most, static_cast<int>(s->most));
        *out = s->value;
        return out;
    }
    if (!s->Claim()) return g_strength(self, out, unit, most);
    Bump(c.worked);
    int pips = INT_MIN;  // the getter raises it to the unit's own
    g_strength(self, out, unit, &pips);
    s->Publish(*out, pips);
    *most = std::max(*most, pips);
    return out;
}

const su::Presence* PresenceAt(const void* province, std::int64_t& index) noexcept {
    const auto at = static_cast<const unsigned char*>(province);
    if (at < g_base) return nullptr;
    const std::size_t offset = static_cast<std::size_t>(at - g_base);
    index = static_cast<std::int64_t>(offset / kProvinceSize);
    return offset % kProvinceSize != 0 ? nullptr : g_stage.At(static_cast<std::size_t>(index));
}

void EnemyDetour(std::uint64_t* tag, void* army, std::uint64_t country, const void* province) {
    if (Ready()) {
        Counters& c = Mine();
        Bump(c.calls[kEnemy]);
        std::int64_t index = -1;
        const su::Presence* p = PresenceAt(province, index);
        if (p != nullptr && su::NoEnemyAt(*p, army)) {
            if (CheckDue(c)) {
                const std::uint64_t before = *tag;
                g_enemy(tag, army, country, province);
                Checked(kEnemy, *tag == before, army, index, static_cast<std::int64_t>(before), static_cast<std::int64_t>(*tag));
                return;
            }
            Bump(c.answered[kEnemy]);
            return;
        }
    }
    g_enemy(tag, army, country, province);
}

int ArrivalDetour(void* army, const void* province, int regiments) {
    if (Ready()) {
        Counters& c = Mine();
        Bump(c.calls[kArrival]);
        std::int64_t index = -1;
        const su::Presence* p = PresenceAt(province, index);
        if (p != nullptr && su::NoArrival(*p, army)) {
            if (CheckDue(c)) {
                const int game = g_arrival(army, province, regiments);
                Checked(kArrival, game == su::kNoArrival, army, index, su::kNoArrival, game);
                return game;
            }
            Bump(c.answered[kArrival]);
            return su::kNoArrival;
        }
    }
    return g_arrival(army, province, regiments);
}

// What 0x10D600 and 0x971B60 can write: two unit arrays, five flags, eight counts and three sums (floats in the
// first, 8-byte fixed point in the second).
struct Outs {
    std::int32_t arrays[2];
    std::int32_t counts[8];
    std::uint64_t sums[3];
    std::uint8_t flags[8];
};
template <bool Fixed>
Outs ReadOuts(A a4, A a5, const A (&flags)[5], const A (&counts)[8], const A (&sums)[3]) noexcept {
    Outs o;
    std::memset(&o, 0, sizeof(o));
    o.arrays[0] = sb::Read<std::int32_t>(reinterpret_cast<const void*>(a4), kArrayCount);
    o.arrays[1] = sb::Read<std::int32_t>(reinterpret_cast<const void*>(a5), kArrayCount);
    for (int i = 0; i < 5; ++i) o.flags[i] = *reinterpret_cast<const std::uint8_t*>(flags[i]);
    for (int i = 0; i < 8; ++i) o.counts[i] = *reinterpret_cast<const std::int32_t*>(counts[i]);
    for (int i = 0; i < 3; ++i) std::memcpy(&o.sums[i], reinterpret_cast<const void*>(sums[i]), Fixed ? 8 : 4);
    return o;
}

template <bool Fixed>
void UnitsDetour(A province, A army, A a3, A a4, A a5, A a6, A a7, A a8, A a9, A a10, A a11, A a12, A a13, A a14, A a15,
                 A a16, A a17, A a18, A a19, A a20, A a21, A a22, A a23) {
    const UnitsFn next = g_unitsNext[Fixed ? 1 : 0];
    if (Ready()) {
        Counters& c = Mine();
        constexpr Kind kind = Fixed ? kStandingFixed : kStanding;
        Bump(c.calls[kind]);
        std::int64_t index = -1;
        const su::Presence* p = PresenceAt(reinterpret_cast<const void*>(province), index);
        if (p != nullptr && su::NoneStanding(*p, reinterpret_cast<const void*>(army))) {
            if (CheckDue(c)) {
                const A flags[5] = {a6, a7, a8, a9, a10};
                const A counts[8] = {a11, a12, a13, a14, a16, a17, a18, a19};
                const A sums[3] = {a15, a20, a21};
                const Outs before = ReadOuts<Fixed>(a4, a5, flags, counts, sums);
                next(province, army, a3, a4, a5, a6, a7, a8, a9, a10, a11, a12, a13, a14, a15, a16, a17, a18, a19, a20,
                     a21, a22, a23);
                const Outs after = ReadOuts<Fixed>(a4, a5, flags, counts, sums);
                Checked(kind, std::memcmp(&before, &after, sizeof(before)) == 0, reinterpret_cast<const void*>(army), index, 0, 0);
                return;
            }
            Bump(c.answered[kind]);
            return;
        }
    }
    next(province, army, a3, a4, a5, a6, a7, a8, a9, a10, a11, a12, a13, a14, a15, a16, a17, a18, a19, a20, a21, a22, a23);
}

void WriteFile() {
    sb::Stats& s = EU4SB_StageUnitsStats;
    try {
        std::int64_t calls[kKinds] = {}, answered[kKinds] = {}, checked[kKinds] = {}, worked = 0;
        const auto add = [&](const Counters& c) {
            for (int k = 0; k < kKinds; ++k) {
                calls[k] += c.calls[k].load(std::memory_order_relaxed);
                answered[k] += c.answered[k].load(std::memory_order_relaxed);
                checked[k] += c.checked[k].load(std::memory_order_relaxed);
            }
            worked += c.worked.load(std::memory_order_relaxed);
        };
        AcquireSRWLockShared(&g_countersLock);
        for (const Counters* c : *g_counters) add(*c);
        ReleaseSRWLockShared(&g_countersLock);
        add(g_spare);
        LONG64 requests = 0, hits = 0;
        for (int k = 0; k < kKinds; ++k) {
            requests += calls[k];
            hits += answered[k];
        }
        s.requests = requests;
        s.hits = hits;
        s.misses = worked;
        s.skips = requests - hits - worked;
        std::ostringstream out;
        out << "mode\tstages\tbuilt\tbuild_ms\tunits";
        for (const char* name : kKindNames) out << "\t" << name << "_calls\t" << name << "_answered\t" << name << "_checked";
        out << "\tstrengths_worked_out\tchecks\tdifferences\toff\n"
            << (g_verifyOnly ? "verify" : "on") << "\t" << g_stages << "\t" << g_built << "\t" << sb::TicksToMs(g_buildTicks)
            << "\t" << g_unitCount;
        for (int k = 0; k < kKinds; ++k) out << "\t" << calls[k] << "\t" << answered[k] << "\t" << checked[k];
        out << "\t" << worked << "\t" << s.verifications << "\t" << s.mismatches << "\t" << s.cacheDisabled << "\n";
        sb::ReplaceFileWith(*g_dir + L"\\stage_units.tsv", out.str());
        if (s.mismatches == 0) return;
        std::ostringstream d;
        d << "stage\tquery\tunit\tprovince\tours\tgame\n";
        AcquireSRWLockShared(&g_diffLock);
        for (const auto& line : *g_diffs) d << line << "\n";
        ReleaseSRWLockShared(&g_diffLock);
        sb::ReplaceFileWith(*g_dir + L"\\stage_units_diffs.tsv", d.str());
    } catch (...) {
    }
}

DWORD WINAPI WriterThread(void*) {
    LONG64 written = -1;
    for (;;) {
        Sleep(kWriteEveryMs);
        const LONG64 now = g_stages;
        if (now != written) {
            written = now;
            WriteFile();
        }
    }
}

}  // namespace

namespace sb {

bool InstallStageUnits(anvil::Host& host, Mode mode) {
    if (mode == Mode::Off) return false;
    g_verifyOnly = mode == Mode::Verify;
    try {
        g_dir = new std::wstring(host.data_dir().wstring());
        g_counters = new std::vector<Counters*>();
        g_diffs = new std::vector<std::string>();
    } catch (...) {
        return false;
    }
    g_world = host.data(sym::stage_world);
    g_map = host.data(sym::stage_map);
    Undo undo;
    host.hook(g_jobHook, sym::ai_job, &JobDetour);
    undo.add(g_jobHook);
    g_job = g_jobHook.next_pointer();
    host.hook(g_strengthHook, sym::strength_factor, &StrengthDetour);
    undo.add(g_strengthHook);
    g_strength = g_strengthHook.next_pointer();
    host.hook(g_enemyHook, sym::enemy_at, &EnemyDetour);
    undo.add(g_enemyHook);
    g_enemy = g_enemyHook.next_pointer();
    host.hook(g_arrivalHook, sym::enemy_arrival, &ArrivalDetour);
    undo.add(g_arrivalHook);
    g_arrival = g_arrivalHook.next_pointer();
    host.hook(g_unitsHook, sym::units_in_province, &UnitsDetour<false>);
    undo.add(g_unitsHook);
    g_unitsNext[0] = g_unitsHook.next_pointer();
    host.hook(g_fixedHook, sym::units_in_province_fixed, &UnitsDetour<true>);
    undo.add(g_fixedHook);
    g_unitsNext[1] = g_fixedHook.next_pointer();
    undo.keep();
    InterlockedExchange(&EU4SB_StageUnitsStats.mode, g_verifyOnly ? 2 : 1);
    InterlockedExchange(&EU4SB_StageUnitsStats.initialized, 1);
    HANDLE thread = CreateThread(nullptr, 0, WriterThread, nullptr, 0, nullptr);
    if (thread != nullptr) {
        SetThreadDescription(thread, L"bellows stage_units writer");
        CloseHandle(thread);
    }
    Log(ANVIL_LOG_INFO, "stage_units: %s unit strengths and provinces without armies once per AI stage",
        g_verifyOnly ? "checking" : "keeping");
    return true;
}

}  // namespace sb
