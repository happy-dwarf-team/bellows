// province_flag_index (prototype, off by default): every_province / any_province walks whose first limit child is a
// static province flag test visit only the provinces an index says may hold the flag
// (province_flag_index_core.hpp has the argument why that gives the game's answers).
//
// Hooks:
//   0x6367A0 (the every_province effect) and 0xC1F860 (the any_province trigger): on the game's main thread, when
//   the first child's vtable is the province flag test's and its flag name is static (no scope suffix), the module
//   runs the walk itself with the game's own scope constructor and destructor (0x6F7140, 0x947F0), the children's
//   and effects' own virtual calls, in the game's order, over the set positions of the flag's bitset. Any other
//   walk, and every walk on another thread, is the game's.
//   0x63FBC0 (random_province's list): the same, with the game's append of the province id to the effect's list
//   (operator new and 0xCF9F0 when it is full, as the game grows it) where every_province runs its effects.
//   0x7371F0 (adds a flag id to a flag object, or updates its date) and 0x737390 (reads a flag object from a save):
//   the only two functions of the game that grow a flag object's id vector (both call the vector's growth path and
//   the date vector's; no other function calls both). After the game's function, a province's flag object marks
//   its ids in the bitsets. Removing a flag needs no hook: the bit stays until a walk finds the flag absent.
//   0x76E450 and 0x74E660 (the two functions that refill the province list in place, keeping its buffer when it is
//   big enough: the random map, the map_random console command, setup): after the game's function, the layout is
//   dropped, since the list's address and count may be the same with other provinces at its positions.
//   0xC4DB60 (the province flag test, has_province_flag), only with the setting province_flag_test: on the main
//   thread, for the game's flag test with a static name in a province scope, a clear bit in the flag's bitset means
//   the province holds no such flag, so the answer is false without the scan of its two vectors; a set bit leaves the
//   answer to the game, and a false answer clears the bit. Any limit, `if` or trigger that tests a province flag gets
//   it, not only the walks the module runs.
//
// "verify" never skips: every province is visited as the game does, and each one the index would have skipped while
// it holds the flag counts as a mismatch. "on" does that check on every 64th walk and goes back to the game's walks
// for good after a mismatch. The flag test likewise: "verify" asks the game for every clear bit and counts a true
// answer as a mismatch; "on" asks for every 64th and goes back to the game after a true one. A background thread writes the counters every 5 s to province_flag_index.tsv.
#include "modules.hpp"
#include "../file_write.hpp"
#include "province_flag_index_core.hpp"

#include <anvil/anvil_game.h>

#include <cstring>
#include <sstream>
#include <string>

extern "C" {
// requests = walks run by the module, hits = walks run through the index, skips = walks left to the game,
// verifications = checked walks, mismatches = provinces a checked walk found with the flag and without a bit,
// cacheDisabled = 1 after a mismatch in "on", mode = 1 on / 2 verify.
__declspec(dllexport) sb::Stats EU4SB_ProvinceFlagIndexStats = SB_STATS_INIT;
}

namespace {

using EveryFn = void (*)(void* effect, void* scope, std::int32_t flags);
using AnyFn = bool (*)(void* trigger, void* scope);
using SetFlagFn = void (*)(void* flags, std::int16_t flag, std::uint32_t date);
using ReadFlagsFn = void (*)(void* flags, void* reader, std::int32_t a3);
using RebuildFn = void (*)(void* gameState);
using AssignFn = void (*)(void* gameState, void* provinces, const void* a3, const void* a4);
using ScopeCtorFn = void* (*)(void* scope, std::int32_t type, void* parent);
using ScopeDtorFn = void (*)(void* scope);
using EvaluateFn = bool (*)(void* trigger, void* scope);
using ExecuteFn = void (*)(void* effect, void* scope, std::int32_t flags);
using ListFn = void (*)(void* effect, void* scope, void* list);
using NewFn = void* (*)(std::size_t size);
using SetDataFn = void (*)(void* array, void* data, std::int32_t capacity);

anvil::HookOf<sym::province_walk_effect> g_everyHook;
anvil::HookOf<sym::province_walk_trigger> g_anyHook;
anvil::HookOf<sym::random_province_list> g_listHook;
ListFn g_listBuild = nullptr;
NewFn g_new = nullptr;
SetDataFn g_setData = nullptr;
std::size_t g_listChildren = 0, g_listChildCount = 0, g_arrayData = 0, g_arrayCapacity = 0, g_arrayCount = 0;
anvil::HookOf<sym::province_flag_add> g_setHook;
anvil::HookOf<sym::province_flag_read> g_readHook;
anvil::HookOf<sym::province_list_rebuild> g_rebuildHook;
anvil::HookOf<sym::province_list_assign> g_assignHook;
EveryFn g_every = nullptr;
AnyFn g_any = nullptr;
SetFlagFn g_set = nullptr;
ReadFlagsFn g_read = nullptr;
RebuildFn g_rebuild = nullptr;
AssignFn g_assign = nullptr;
ScopeCtorFn g_scopeCtor = nullptr;
ScopeDtorFn g_scopeDtor = nullptr;

const unsigned char* const* g_gameState = nullptr;
const void* g_flagTestVtable = nullptr;
// Offsets, each checked against the game's code in symbols.toml.
std::size_t g_list = 0, g_listCount = 0, g_provinces = 0, g_provinceSize = 0, g_flagsVec = 0, g_permVec = 0,
            g_flagsObject = 0, g_permObject = 0, g_elemId = 0, g_elemTemplate = 0, g_templateVisible = 0,
            g_templateHidden = 0, g_everyChildren = 0, g_everyChildCount = 0, g_everyEffects = 0, g_anyChildren = 0,
            g_anyChildCount = 0, g_evaluateSlot = 0, g_executeSlot = 0, g_scopeProvince = 0, g_scopeTag = 0,
            g_flagId = 0, g_flagDynamicSize = 0;
constexpr std::size_t kScopeSize = 0xD0;
constexpr std::int32_t kMaxProvinceId = 1 << 15;

bool g_verifyOnly = false;
volatile DWORD g_mainThread = 0;
sb::pfi::Index* g_index = nullptr;
volatile LONG64 g_checkSequence = 0;

// Counters (main thread, except notes).
volatile LONG64 g_everyWalks = 0, g_anyWalks = 0, g_listWalks = 0, g_otherWalks = 0, g_otherThread = 0, g_positions = 0, g_visited = 0,
                g_healed = 0, g_notes = 0, g_readsNoted = 0, g_layoutRefused = 0, g_listRefills = 0;
std::wstring* g_dir = nullptr;
constexpr DWORD kWriteEveryMs = 5000;

template <class T>
T At(const void* base, std::size_t offset) noexcept {
    return sb::Read<T>(base, offset);
}

void Disable(std::uint64_t missed) {
    if (InterlockedExchange(&EU4SB_ProvinceFlagIndexStats.cacheDisabled, 1) == 0)
        sb::Log(ANVIL_LOG_WARNING,
                "province_flag_index: a checked walk found %llu province(s) with the flag the index would have skipped; "
                "back to the game's walks",
                static_cast<unsigned long long>(missed));
}

bool OnMainThread() noexcept { return g_mainThread != 0 && GetCurrentThreadId() == g_mainThread; }

// The flag of a walk the module may run: the first child is the game's province flag test with a static name.
bool IndexableFlag(void* const* children, std::int32_t count, std::int16_t* flag) noexcept {
    if (children == nullptr || count < 1) return false;
    const void* first = children[0];
    if (first == nullptr || At<const void*>(first, 0) != g_flagTestVtable) return false;
    if (At<std::size_t>(first, g_flagDynamicSize) != 0) return false;  // a name with a scope suffix: per province
    *flag = At<std::int16_t>(first, g_flagId);
    return true;
}

bool HasFlag(const unsigned char* province, std::int16_t flag) noexcept {
    for (std::size_t vec : {g_flagsVec, g_permVec}) {
        const auto* begin = At<const std::int16_t*>(province, vec);
        const auto* end = At<const std::int16_t*>(province, vec + 8);
        for (const std::int16_t* p = begin; p != end; ++p)
            if (*p == flag) return true;
    }
    return false;
}

// The layout for the list the game holds now, rebuilt when the list, its count or the province array differ, after
// a load and after the game refilled the list in place; null when it cannot be built (left to the game).
sb::pfi::Layout* CurrentLayout(const unsigned char* gs) {
    const void* list = At<const void*>(gs, g_list);
    const std::int32_t count = At<std::int32_t>(gs, g_listCount);
    const void* provinces = At<const void*>(gs, g_provinces);
    if (sb::pfi::Layout* layout = g_index->Matching(list, count, provinces)) return layout;
    if (list == nullptr || count <= 0 || provinces == nullptr) return nullptr;
    std::vector<std::int32_t> pids(static_cast<std::size_t>(count));
    std::int32_t maxPid = 0;
    const auto* elems = static_cast<const unsigned char* const*>(list);
    for (std::int32_t i = 0; i < count; ++i) {
        const std::int32_t pid = At<std::int32_t>(elems[i], g_elemId);
        if (pid > kMaxProvinceId) return nullptr;
        pids[static_cast<std::size_t>(i)] = pid;
        if (pid > maxPid) maxPid = pid;
    }
    return g_index->Rebuild(list, count, provinces, std::move(pids), maxPid);
}

// The game's walk code over real memory (see VisitEvery / VisitAny).
struct GameWalk {
    const unsigned char* const* elems;
    void* const* children;
    std::int32_t childCount;
    const unsigned char* effect;  // every_province only
    std::int32_t flags;
    unsigned char* scope;
    unsigned char* list = nullptr;  // random_province only: the int array the province ids go to

    const unsigned char* Element(std::size_t pos) const noexcept { return elems[pos]; }
    bool Visible(const unsigned char* elem, bool any) const noexcept {
        const auto* tmpl = At<const unsigned char*>(elem, g_elemTemplate);
        if ((tmpl[g_templateVisible] & 8) == 0) return false;
        return !any || (tmpl[g_templateHidden] & 8) == 0;
    }
    void Enter(const unsigned char* elem) const noexcept {
        const std::int32_t pid = At<std::int32_t>(elem, g_elemId);
        std::memcpy(scope + g_scopeProvince, &pid, 4);
        // The scope's tag: "---" and zero up to +0x34, the stores of 0x6367A0+0x73..+0x82.
        const unsigned char tag[8] = {'-', '-', '-', 0, 0, 0, 0, 0};
        std::memcpy(scope + g_scopeTag, tag, 8);
    }
    std::int32_t Children() const noexcept { return childCount; }
    bool Evaluate(std::int32_t i) const {
        void* child = children[i];
        auto fn = At<EvaluateFn>(At<const void*>(child, 0), g_evaluateSlot);
        return fn(child, scope);
    }
    std::int32_t Effects() const noexcept {
        const auto begin = At<std::uintptr_t>(effect, g_everyEffects);
        const auto end = At<std::uintptr_t>(effect, g_everyEffects + 8);
        return static_cast<std::int32_t>(static_cast<std::int64_t>(end - begin) >> 3);
    }
    void Execute(std::int32_t i) const {
        void* const* effects = At<void* const*>(effect, g_everyEffects);
        void* e = effects[i];
        auto fn = At<ExecuteFn>(At<const void*>(e, 0), g_executeSlot);
        fn(e, scope, flags);
    }
    // 0x63FBC0+0xC4..+0x119: the id at the end of the array; when full, new data of max(2 x capacity, count + 1)
    // entries from operator new, moved in by 0xCF9F0.
    void Append(const unsigned char* elem) const {
        const std::int32_t pid = At<std::int32_t>(elem, g_elemId);
        std::int32_t count = At<std::int32_t>(list, g_arrayCount);
        const std::int32_t capacity = At<std::int32_t>(list, g_arrayCapacity);
        if (count + 1 > capacity) {
            std::int32_t next = capacity + capacity;
            if (count + 1 > next) next = count + 1;
            void* data = g_new(static_cast<std::size_t>(static_cast<std::uint32_t>(next)) * 4);
            g_setData(list, data, next);
            count = At<std::int32_t>(list, g_arrayCount);
        }
        auto* data = At<std::int32_t*>(list, g_arrayData);
        data[count] = pid;
        const std::int32_t after = count + 1;
        std::memcpy(list + g_arrayCount, &after, 4);
    }
};

// The game's scope of a walk: constructed from the caller's as the game does, destroyed on the way out.
struct Scope {
    alignas(16) unsigned char data[kScopeSize];
    explicit Scope(void* parent) { g_scopeCtor(data, 0, parent); }
    ~Scope() { g_scopeDtor(data); }
    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;
};

// Prepares a walk the module runs: the layout and the flag's bitset (allocations here, before any game code).
bool Prepare(void* const* children, std::int32_t count, sb::pfi::Layout** layout, sb::pfi::Bits** bits) noexcept {
    if (EU4SB_ProvinceFlagIndexStats.cacheDisabled != 0) return false;
    if (!OnMainThread()) {
        InterlockedIncrement64(&g_otherThread);
        return false;
    }
    std::int16_t flag = 0;
    if (!IndexableFlag(children, count, &flag)) {
        InterlockedIncrement64(&g_otherWalks);
        return false;
    }
    try {
        const unsigned char* gs = *g_gameState;
        if (gs == nullptr) return false;
        *layout = CurrentLayout(gs);
        if (*layout == nullptr) {
            InterlockedIncrement64(&g_layoutRefused);
            return false;
        }
        const auto* provinces = static_cast<const unsigned char*>((*layout)->provinces);
        const sb::pfi::Layout& l = **layout;
        *bits = g_index->Ensure(**layout, flag, [&](std::size_t pos) {
            return HasFlag(provinces + static_cast<std::size_t>(l.pidAt[pos]) * g_provinceSize, flag);
        });
    } catch (...) {
        return false;
    }
    return true;
}

template <class Visit>
void RunWalk(sb::pfi::Layout& layout, sb::pfi::Bits& bits, std::int16_t flag, Visit&& visit) {
    const auto* provinces = static_cast<const unsigned char*>(layout.provinces);
    auto has = [&](std::size_t pos) {
        return HasFlag(provinces + static_cast<std::size_t>(layout.pidAt[pos]) * g_provinceSize, flag);
    };
    sb::pfi::WalkCount count;
    InterlockedIncrement64(&EU4SB_ProvinceFlagIndexStats.requests);
    const bool check = g_verifyOnly || (InterlockedIncrement64(&g_checkSequence) & 63) == 0;
    if (check) {
        InterlockedIncrement64(&EU4SB_ProvinceFlagIndexStats.verifications);
        // The layout's province ids against the list's entries now (a list changed in place would show here).
        const auto* elems = static_cast<const unsigned char* const*>(layout.list);
        for (std::size_t pos = 0; pos < layout.pidAt.size(); ++pos)
            if (At<std::int32_t>(elems[pos], g_elemId) != layout.pidAt[pos]) ++count.missed;
        sb::pfi::WalkChecked(layout, bits, has, visit, count);
        if (count.missed != 0) {
            InterlockedExchangeAdd64(&EU4SB_ProvinceFlagIndexStats.mismatches, static_cast<LONG64>(count.missed));
            if (!g_verifyOnly) Disable(count.missed);
        }
    } else {
        InterlockedIncrement64(&EU4SB_ProvinceFlagIndexStats.hits);
        sb::pfi::WalkIndexed(layout, bits, has, visit, count);
    }
    InterlockedExchangeAdd64(&g_positions, static_cast<LONG64>(count.positions));
    InterlockedExchangeAdd64(&g_visited, static_cast<LONG64>(count.visited));
    InterlockedExchangeAdd64(&g_healed, static_cast<LONG64>(count.healed));
}

void EveryDetour(void* effect, void* scope, std::int32_t flags) {
    auto* const* children = At<void* const*>(effect, g_everyChildren);
    const std::int32_t childCount = At<std::int32_t>(effect, g_everyChildCount);
    sb::pfi::Layout* layout = nullptr;
    sb::pfi::Bits* bits = nullptr;
    if (!Prepare(children, childCount, &layout, &bits)) {
        InterlockedIncrement64(&EU4SB_ProvinceFlagIndexStats.skips);
        g_every(effect, scope, flags);
        return;
    }
    InterlockedIncrement64(&g_everyWalks);
    Scope local(scope);
    GameWalk g{static_cast<const unsigned char* const*>(layout->list), children, childCount,
               static_cast<const unsigned char*>(effect), flags, local.data};
    RunWalk(*layout, *bits, At<std::int16_t>(children[0], g_flagId), [&](std::size_t pos) { return sb::pfi::VisitEvery(g, pos); });
}

bool AnyDetour(void* trigger, void* scope) {
    auto* const* children = At<void* const*>(trigger, g_anyChildren);
    const std::int32_t childCount = At<std::int32_t>(trigger, g_anyChildCount);
    sb::pfi::Layout* layout = nullptr;
    sb::pfi::Bits* bits = nullptr;
    if (!Prepare(children, childCount, &layout, &bits)) {
        InterlockedIncrement64(&EU4SB_ProvinceFlagIndexStats.skips);
        return g_any(trigger, scope);
    }
    InterlockedIncrement64(&g_anyWalks);
    Scope local(scope);
    GameWalk g{static_cast<const unsigned char* const*>(layout->list), children, childCount, nullptr, 0, local.data};
    bool found = false;
    RunWalk(*layout, *bits, At<std::int16_t>(children[0], g_flagId), [&](std::size_t pos) {
        if (sb::pfi::VisitAny(g, pos)) return true;
        found = true;
        return false;
    });
    return found;
}

void ListDetour(void* effect, void* scope, void* list) {
    auto* const* children = At<void* const*>(effect, g_listChildren);
    const std::int32_t childCount = At<std::int32_t>(effect, g_listChildCount);
    sb::pfi::Layout* layout = nullptr;
    sb::pfi::Bits* bits = nullptr;
    if (!Prepare(children, childCount, &layout, &bits)) {
        InterlockedIncrement64(&EU4SB_ProvinceFlagIndexStats.skips);
        g_listBuild(effect, scope, list);
        return;
    }
    InterlockedIncrement64(&g_listWalks);
    Scope local(scope);
    GameWalk g{static_cast<const unsigned char* const*>(layout->list), children, childCount, nullptr, 0, local.data,
               static_cast<unsigned char*>(list)};
    RunWalk(*layout, *bits, At<std::int16_t>(children[0], g_flagId), [&](std::size_t pos) { return sb::pfi::VisitList(g, pos); });
}

// The province of a flag object (its id), or 0 when the object is not one of a province's two.
std::int32_t ProvinceOf(const void* flags) noexcept {
    const sb::pfi::Layout* layout = g_index->Current();
    if (layout == nullptr) return 0;
    const auto at = reinterpret_cast<std::uintptr_t>(flags);
    const auto base = reinterpret_cast<std::uintptr_t>(layout->provinces);
    if (at < base) return 0;
    const std::uintptr_t off = at - base;
    const std::uintptr_t pid = off / g_provinceSize, rest = off % g_provinceSize;
    if (pid == 0 || pid >= layout->posOf.size() || (rest != g_flagsObject && rest != g_permObject)) return 0;
    return static_cast<std::int32_t>(pid);
}

void SetFlagDetour(void* flags, std::int16_t flag, std::uint32_t date) {
    g_set(flags, flag, date);
    if (const std::int32_t pid = ProvinceOf(flags)) {
        g_index->Note(pid, flag);
        InterlockedIncrement64(&g_notes);
    }
}

void ReadFlagsDetour(void* flags, void* reader, std::int32_t a3) {
    g_read(flags, reader, a3);
    if (const std::int32_t pid = ProvinceOf(flags)) {
        // The object's id vector: +0x10 inside the flag object (the province's +0x1C8 = +0x1B8 + 0x10).
        const std::size_t vec = g_flagsVec - g_flagsObject;
        const auto* begin = At<const std::int16_t*>(flags, vec);
        const auto* end = At<const std::int16_t*>(flags, vec + 8);
        for (const std::int16_t* p = begin; p != end; ++p) g_index->Note(pid, *p);
        InterlockedIncrement64(&g_readsNoted);
    }
}

// province_flag_test: the flag test itself (0xC4DB60) answers false from a clear bit. Main thread only; the
// counters are plain stores of that thread (the writer thread reads them as they are).
using FlagTestFn = bool (*)(void* trigger, void* scope);
anvil::HookOf<sym::province_flag_test> g_testHook;
FlagTestFn g_test = nullptr;
bool g_testWanted = false;
std::size_t g_testScopeProvince = 0;
std::uint64_t g_testSequence = 0;
volatile std::uint64_t g_tests = 0, g_testAbsent = 0, g_testAsked = 0, g_testSettled = 0, g_testChecked = 0,
                       g_testMismatches = 0, g_testOther = 0;

bool FlagTestDetour(void* trigger, void* scope) {
    if (EU4SB_ProvinceFlagIndexStats.cacheDisabled != 0 || !OnMainThread()) return g_test(trigger, scope);
    g_tests = g_tests + 1;
    const std::int32_t pid = At<std::int32_t>(scope, g_testScopeProvince);
    // Only the game's own flag test with a static flag name; a scope without a province takes the game's error path.
    if (pid <= 0 || At<const void*>(trigger, 0) != g_flagTestVtable || At<std::size_t>(trigger, g_flagDynamicSize) != 0) {
        g_testOther = g_testOther + 1;
        return g_test(trigger, scope);
    }
    const std::int16_t flag = At<std::int16_t>(trigger, g_flagId);
    sb::pfi::Bits* bits = nullptr;
    std::size_t pos = 0;
    const unsigned char* provinces = nullptr;
    try {
        const unsigned char* gs = *g_gameState;
        sb::pfi::Layout* layout = gs != nullptr ? CurrentLayout(gs) : nullptr;
        if (layout != nullptr && static_cast<std::size_t>(pid) < layout->posOf.size() &&
            layout->posOf[static_cast<std::size_t>(pid)] >= 0) {
            pos = static_cast<std::size_t>(layout->posOf[static_cast<std::size_t>(pid)]);
            provinces = static_cast<const unsigned char*>(layout->provinces);
            const sb::pfi::Layout& l = *layout;
            bits = g_index->Ensure(*layout, flag, [&](std::size_t p) {
                return HasFlag(provinces + static_cast<std::size_t>(l.pidAt[p]) * g_provinceSize, flag);
            });
        }
    } catch (...) {
        bits = nullptr;
    }
    if (bits == nullptr) {
        g_testOther = g_testOther + 1;
        return g_test(trigger, scope);
    }
    const unsigned char* province = provinces + static_cast<std::size_t>(pid) * g_provinceSize;
    if (sb::pfi::Answer(*bits, pos) == sb::pfi::TestAnswer::kAsk) {
        g_testAsked = g_testAsked + 1;
        const bool held = g_test(trigger, scope);
        if (!held) {
            sb::pfi::Settle(*bits, pos, [&](std::size_t) { return HasFlag(province, flag); });
            g_testSettled = g_testSettled + 1;
        }
        return held;
    }
    // A clear bit: the province holds no such flag. "verify" asks the game every time, "on" every 64th time.
    if (!g_verifyOnly && (++g_testSequence & 63) != 0) {
        g_testAbsent = g_testAbsent + 1;
        return false;
    }
    g_testChecked = g_testChecked + 1;
    const bool held = g_test(trigger, scope);
    if (held) {
        g_testMismatches = g_testMismatches + 1;
        InterlockedIncrement64(&EU4SB_ProvinceFlagIndexStats.mismatches);
        if (!g_verifyOnly) Disable(1);
    } else {
        g_testAbsent = g_testAbsent + 1;
    }
    return held;
}

// The province list refilled in place (its buffer and count may stay the same): the next walk starts over.
void RebuildDetour(void* gameState) {
    g_rebuild(gameState);
    g_index->Invalidate();
    InterlockedIncrement64(&g_listRefills);
}

void AssignDetour(void* gameState, void* provinces, const void* a3, const void* a4) {
    g_assign(gameState, provinces, a3, a4);
    g_index->Invalidate();
    InterlockedIncrement64(&g_listRefills);
}

void WriteFile() {
    const sb::Stats& s = EU4SB_ProvinceFlagIndexStats;
    try {
        std::ostringstream out;
        out << "mode\twalks\tindexed\tchecked\tmismatches\tleft_to_game\tdisabled\tevery\tany\tother_first_child"
               "\tother_thread\tpositions\tvisited\thealed\tadds_noted\treads_noted\tlayouts\tbitsets\tdrops\tlayout_refused"
               "\tlist_refills\trandom\n"
            << (g_verifyOnly ? "verify" : "on") << "\t" << s.requests << "\t" << s.hits << "\t" << s.verifications
            << "\t" << s.mismatches << "\t" << s.skips << "\t" << s.cacheDisabled << "\t" << g_everyWalks << "\t"
            << g_anyWalks << "\t" << g_otherWalks << "\t" << g_otherThread << "\t" << g_positions << "\t" << g_visited
            << "\t" << g_healed << "\t" << g_notes << "\t" << g_readsNoted << "\t" << g_index->rebuilds_ << "\t"
            << g_index->builds_ << "\t" << g_index->drops_ << "\t" << g_layoutRefused << "\t" << g_listRefills << "\t" << g_listWalks << "\n";
        sb::ReplaceFileWith(*g_dir + L"\\province_flag_index.tsv", out.str());
        if (g_testWanted) {
            // tests = calls on the main thread; absent = answered false (checked ones included), asked = left to the
            // game for a set bit, settled = set bits cleared after the game's false, checked = clear bits the game
            // also answered, mismatches = of those, true (the index goes back to the game), other = calls the
            // bitsets cannot answer (no province, a dynamic flag name, another trigger class, no layout).
            std::ostringstream t;
            t << "mode\ttests\tabsent\tasked\tsettled\tchecked\tmismatches\tother\tdisabled\n"
              << (g_verifyOnly ? "verify" : "on") << "\t" << g_tests << "\t" << g_testAbsent << "\t" << g_testAsked << "\t"
              << g_testSettled << "\t" << g_testChecked << "\t" << g_testMismatches << "\t" << g_testOther << "\t"
              << s.cacheDisabled << "\n";
            sb::ReplaceFileWith(*g_dir + L"\\province_flag_test.tsv", t.str());
        }
    } catch (...) {
    }
}

DWORD WINAPI WriterThread(void*) {
    LONG64 written = -1;
    for (;;) {
        Sleep(kWriteEveryMs);
        const LONG64 now = EU4SB_ProvinceFlagIndexStats.requests + EU4SB_ProvinceFlagIndexStats.skips + g_notes +
                           static_cast<LONG64>(g_tests);
        if (now != written) {
            written = now;
            WriteFile();
        }
    }
}

}  // namespace

namespace sb {

bool InstallProvinceFlagIndex(anvil::Host& host, Mode mode) {
    if (mode == Mode::Off) return false;
    g_verifyOnly = mode == Mode::Verify;
    try {
        g_dir = new std::wstring(host.data_dir().wstring());
        g_index = new pfi::Index();
    } catch (...) {
        return false;
    }
    g_scopeCtor = host.function(sym::event_scope_construct);
    g_scopeDtor = host.function(sym::event_scope_destroy);
    g_gameState = host.data(sym::walk_game_state);
    g_flagTestVtable = host.data(sym::flag_test_vtable);
    const auto every = [&](const char* name) { return static_cast<std::size_t>(host.value(sym::province_walk_effect, name)); };
    const auto any = [&](const char* name) { return static_cast<std::size_t>(host.value(sym::province_walk_trigger, name)); };
    const auto test = [&](const char* name) { return static_cast<std::size_t>(host.value(sym::province_flag_test, name)); };
    const auto getter = [&](const char* name) { return static_cast<std::size_t>(host.value(sym::flag_test_flag, name)); };
    g_list = every("list_offset");
    g_listCount = every("list_count_offset");
    g_elemTemplate = every("template_offset");
    g_templateVisible = every("template_visible_offset");
    g_elemId = every("province_id_offset");
    // The game's scope is a local at rsp + scope_stack_offset; its province and tag stores name rsp offsets too.
    g_scopeTag = every("scope_tag_stack_offset") - every("scope_stack_offset");
    g_scopeProvince = every("scope_province_stack_offset") - every("scope_stack_offset");
    g_everyChildren = every("children_offset");
    g_everyChildCount = every("child_count_offset");
    g_evaluateSlot = every("evaluate_slot");
    g_everyEffects = every("effects_offset");
    g_executeSlot = every("execute_slot");
    g_templateHidden = any("template_hidden_offset");
    g_anyChildren = any("children_offset");
    g_anyChildCount = any("child_count_offset");
    g_provinceSize = test("province_size");
    g_provinces = test("provinces_offset");
    g_flagsVec = test("flags_offset");
    g_permVec = test("permanent_flags_offset");
    g_flagsObject = g_flagsVec - 0x10;  // the vector sits at +0x10 of its flag object (0x7371F0 reads this + 0x10)
    g_permObject = g_permVec - 0x10;
    g_flagId = getter("flag_offset");
    g_flagDynamicSize = getter("dynamic_name_size_offset");
    // random_province's list builder walks the same list with the same scope and per-province code; its own
    // offsets are pinned in symbols.toml, and the walk is the module's only when they are the walks'.
    const auto lv = [&](const char* name) { return static_cast<std::size_t>(host.value(sym::random_province_list, name)); };
    g_listChildren = lv("children_offset");
    g_listChildCount = lv("child_count_offset");
    g_arrayData = lv("array_data_offset");
    g_arrayCapacity = lv("array_capacity_offset");
    g_arrayCount = lv("array_count_offset");
    const bool listWalk = lv("list_offset") == g_list && lv("list_count_offset") == g_listCount &&
                          lv("template_offset") == g_elemTemplate && lv("template_visible_offset") == g_templateVisible &&
                          lv("province_id_offset") == g_elemId && lv("evaluate_slot") == g_evaluateSlot &&
                          lv("scope_tag_stack_offset") - lv("scope_stack_offset") == g_scopeTag &&
                          lv("scope_province_stack_offset") - lv("scope_stack_offset") == g_scopeProvince;
    g_new = host.function(sym::game_operator_new);
    g_setData = host.function(sym::int_array_set_data);
    // The refills write the list the walks read: symbols.toml pins their list object (+0x1CD0, data +8, count
    // +0x14) and count (+0x1CE4) offsets with `is`, so a build where they differ refuses to load.
    Undo undo;
    // The writers first: a bitset is never used while an add could go unnoticed.
    host.hook(g_setHook, sym::province_flag_add, &SetFlagDetour);
    undo.add(g_setHook);
    g_set = g_setHook.next_pointer();
    host.hook(g_readHook, sym::province_flag_read, &ReadFlagsDetour);
    undo.add(g_readHook);
    g_read = g_readHook.next_pointer();
    // And the list's refills: a layout is never used after the list changed under it.
    host.hook(g_rebuildHook, sym::province_list_rebuild, &RebuildDetour);
    undo.add(g_rebuildHook);
    g_rebuild = g_rebuildHook.next_pointer();
    host.hook(g_assignHook, sym::province_list_assign, &AssignDetour);
    undo.add(g_assignHook);
    g_assign = g_assignHook.next_pointer();
    host.hook(g_everyHook, sym::province_walk_effect, &EveryDetour);
    undo.add(g_everyHook);
    g_every = g_everyHook.next_pointer();
    host.hook(g_anyHook, sym::province_walk_trigger, &AnyDetour);
    undo.add(g_anyHook);
    g_any = g_anyHook.next_pointer();
    if (listWalk) {
        host.hook(g_listHook, sym::random_province_list, &ListDetour);
        undo.add(g_listHook);
        g_listBuild = g_listHook.next_pointer();
    } else {
        Log(ANVIL_LOG_WARNING, "province_flag_index: random_province's list differs from the walks; left to the game");
    }
    if (g_testWanted) {
        // The test reads the scope's province where the game does (+0x28) and the flag id as the getter does.
        g_testScopeProvince = test("scope_province_offset");
        host.hook(g_testHook, sym::province_flag_test, &FlagTestDetour);
        undo.add(g_testHook);
        g_test = g_testHook.next_pointer();
    }
    host.subscribe(ANVIL_GAME_EVENT_FRAME, [] {
        if (g_mainThread == 0) InterlockedExchange(reinterpret_cast<volatile LONG*>(&g_mainThread), static_cast<LONG>(GetCurrentThreadId()));
    });
    undo.keep();
    InterlockedExchange(&EU4SB_ProvinceFlagIndexStats.mode, g_verifyOnly ? 2 : 1);
    InterlockedExchange(&EU4SB_ProvinceFlagIndexStats.initialized, 1);
    HANDLE thread = CreateThread(nullptr, 0, WriterThread, nullptr, 0, nullptr);
    if (thread != nullptr) {
        SetThreadDescription(thread, L"bellows province_flag_index writer");
        CloseHandle(thread);
    }
    Log(ANVIL_LOG_INFO, "province_flag_index: %s province walks with a flag test first%s", g_verifyOnly ? "checking" : "indexing",
        g_testWanted ? ", and the flag test (province_flag_test)" : "");
    return true;
}

void SetProvinceFlagTest(bool on) { g_testWanted = on; }

// A save loaded or left: the main thread drops the layout and every bitset before its next walk.
void NoteProvinceFlagIndexSession() noexcept {
    if (g_index != nullptr) g_index->Invalidate();
}

}  // namespace sb
