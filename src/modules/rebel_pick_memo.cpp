// rebel_pick_memo (prototype, off by default): inside a proven script loop over provinces, the rebel type 0xA93950
// picks for a province is the one it picked last time for that province when nothing it reads has changed
// (rebel_pick_memo_core.hpp has the argument: the rebel trees, the loop bodies and the witness).
//
// Changes:
//   a redirect of the call of 0xA93950 at 0xA257F0, in a province's rebel faction step 0xA255D0: the memo's
//   answer, or the game's call and a new entry.
//   hooks of the entries of the loop effects over provinces (every_province 0x6367A0, every_owned_province
//   0x63C2B0, the province group 0x632B60, the continent 0x635040, every_trade_node_member_province 0x6783E0, the
//   region 0x631450): the loop's body is proven once per effect, and a new span starts at the entry and the exit.
//   Other modules hook some of them too; these hooks only mark the span and call on.
//
// Only on the game's main thread, and only while the thread's random log is off (0xA93950 writes a line to it
// otherwise). "verify" never answers: on every ask the memo would answer, in proven and unproven loops alike, the
// game's call runs and the types are compared (the counters keep the two apart). "on" answers in proven loops, asks
// the game on every 256th answer and goes back to the game's walk for good after a difference. A background thread
// writes the counters every 5 s to rebel_pick_memo.tsv, and the analysis (the witness, the trigger kinds, each
// loop's verdict) to rebel_pick_memo_trees.tsv.
#include "modules.hpp"
#include "../file_write.hpp"
#include "rebel_pick_memo_core.hpp"
#include "variable_read_core.hpp"

#include <anvil/anvil_game.h>

#include <map>
#include <sstream>
#include <string>

extern "C" {
// requests = picks asked inside a hooked loop on the main thread, hits = answers the memo gave (in "verify": would
// have given, in a proven loop), misses = picks the game made and the memo kept, skips = picks left to the game
// (outside a loop, another thread, the random log on, an unproven loop in "on", the module off after a difference),
// verifications = answers compared with the game's pick, mismatches = those that differed in a proven loop.
// cacheDisabled = 1 after a difference in "on", mode = 1 on / 2 verify.
__declspec(dllexport) sb::Stats EU4SB_RebelPickMemoStats = SB_STATS_INIT;
}

namespace {

namespace core = sb::rebel_pick;

using PickFn = void* (*)(void* types, void* province, std::uint8_t log);
using LoopFn = void (*)(void* effect, void* scope, std::int32_t flags);
using TestFn = std::uint8_t (*)(void* trigger, void* scope);
using FindFn = void** (*)(void* map, void** out, const void* name, std::uint64_t hash);
using LogFn = void* (*)();

anvil::FunctionHook<void*(void*, void*, std::uint8_t)> g_pickSite;
PickFn g_pick = nullptr;
anvil::HookOf<sym::every_province_effect> g_everyHook;
anvil::HookOf<sym::owned_province_effect> g_ownedHook;
anvil::HookOf<sym::province_group_effect> g_groupHook;
anvil::HookOf<sym::continent_effect> g_continentHook;
anvil::HookOf<sym::trade_node_member_effect> g_tradeHook;
anvil::HookOf<sym::region_effect> g_regionHook;
LoopFn g_every = nullptr, g_owned = nullptr, g_group = nullptr, g_continent = nullptr, g_trade = nullptr,
       g_region = nullptr;
TestFn g_modifierTest = nullptr;
FindFn g_find = nullptr;
LogFn g_randomLog = nullptr;

core::Layout g_layout;
core::Functions g_functions;
std::size_t g_provinceVars = 0x238, g_provinceId = 0x20, g_scopeProvince = 0x28;
constexpr std::size_t kVarMap = 0x10;      // the map inside the variables object (variable_read_core.hpp)
constexpr std::size_t kVarMapHead = 0x08;  // the list's head (end) inside the map
constexpr std::size_t kScopeSize = 0xD0;
constexpr std::size_t kLogFlags = sym::Types::parallel_for_head::random_log_flags;
std::uintptr_t g_imageBase = 0;

bool g_verifyOnly = false;
volatile DWORD g_mainThread = 0;
volatile LONG64 g_checkSequence = 0;
// Spans entered (proven / not), would-be answers and differences in unproven loops ("verify"), witness changes.
volatile LONG64 g_spansProven = 0, g_spansOther = 0, g_otherHits = 0, g_otherMismatches = 0, g_witnessChanged = 0,
                g_logged = 0;
constexpr LONG64 kLogFirst = 16;
std::wstring* g_dir = nullptr;
constexpr DWORD kWriteEveryMs = 5000;

// The trees and the verdicts, shared; the main thread fills them.
SRWLOCK g_lock = SRWLOCK_INIT;
core::Trees* g_trees = nullptr;
const void* g_treesOf = nullptr;
const void* g_treesBegin = nullptr;
const void* g_treesEnd = nullptr;
std::map<const void*, core::Verdict>* g_verdicts = nullptr;
volatile LONG g_treesDirty = 0;  // the report needs writing

thread_local core::Spans t_spans;
thread_local core::Memo* t_memo = nullptr;

bool OnMainThread() noexcept { return g_mainThread != 0 && GetCurrentThreadId() == g_mainThread; }

bool RandomLogOn() noexcept {
    const auto* log = static_cast<const unsigned char*>(g_randomLog());
    return log != nullptr && (log[kLogFlags] & 1) != 0;
}

// The province's script variable, as the game's map holds it.
bool ReadVar(void* province, const void* nameField, std::int32_t* value) noexcept {
    void* map = static_cast<unsigned char*>(province) + g_provinceVars + kVarMap;
    void* out[2] = {nullptr, nullptr};
    g_find(map, out, nameField, sb::vr::GameHash(sb::vr::ReadName(nameField).data));
    void* head = sb::Read<void*>(map, kVarMapHead);
    if (out[1] == nullptr || out[1] == head) return false;
    *value = sb::vr::NodeValue(out[1]);
    return true;
}

// The game's own has_province_modifier on a scope that holds only the province id (the test reads nothing else of
// a scope with a province, symbols.toml).
bool TestMod(const void* trigger, void* province) noexcept {
    alignas(16) unsigned char scope[kScopeSize] = {};
    const auto id = sb::Read<std::int32_t>(province, g_provinceId);
    std::memcpy(scope + g_scopeProvince, &id, sizeof id);
    return g_modifierTest(const_cast<void*>(trigger), scope) != 0;
}

// The trees of the current type list (walked again when the list moves).
const core::Trees* TreesFor(void* types) {
    const void* begin = sb::Read<const void*>(types, g_layout.typesBegin);
    const void* end = sb::Read<const void*>(types, g_layout.typesEnd);
    if (g_trees != nullptr && g_treesOf == types && g_treesBegin == begin && g_treesEnd == end) return g_trees;
    AcquireSRWLockExclusive(&g_lock);
    try {
        if (g_trees == nullptr) g_trees = new core::Trees();
        core::TreeWalk(g_layout, g_functions, *g_trees).Run(types);
        g_treesOf = types;
        g_treesBegin = begin;
        g_treesEnd = end;
        if (g_verdicts == nullptr) g_verdicts = new std::map<const void*, core::Verdict>();
        g_verdicts->clear();
        InterlockedExchange(&g_treesDirty, 1);
    } catch (...) {
        if (g_trees != nullptr) g_trees->ok = false;
    }
    ReleaseSRWLockExclusive(&g_lock);
    return g_trees;
}

// "on" answers only on audited trees (fail closed); "verify" answers nothing, so it proves bodies on any trees.
bool TreesUsable(const core::Trees* trees) noexcept {
    return trees != nullptr && trees->ok && (g_verifyOnly || trees->audited);
}

bool Proven(const void* loop) {
    if (!TreesUsable(g_trees)) return false;
    bool found = false, proven = false;
    AcquireSRWLockShared(&g_lock);  // the common case: a loop proven before
    try {
        const auto it = g_verdicts->find(loop);
        if (it != g_verdicts->end()) {
            found = true;
            proven = it->second.proven;
        }
    } catch (...) {
    }
    ReleaseSRWLockShared(&g_lock);
    if (found) return proven;
    AcquireSRWLockExclusive(&g_lock);
    try {
        auto it = g_verdicts->find(loop);
        if (it == g_verdicts->end()) {
            it = g_verdicts->emplace(loop, core::BodyProof(g_layout, g_functions, *g_trees, !g_verifyOnly).Run(loop)).first;
            InterlockedExchange(&g_treesDirty, 1);
        }
        proven = it->second.proven;
    } catch (...) {
    }
    ReleaseSRWLockExclusive(&g_lock);
    return proven;
}

// A save loaded or left (the session event): every thread's spans start again at its next pick or loop.
volatile LONG g_session = 0;
thread_local LONG t_session = 0;

void SyncSession() noexcept {
    const LONG now = g_session;
    if (t_session != now) {
        t_session = now;
        t_spans.Reset();
    }
}

void Disable() {
    if (InterlockedExchange(&EU4SB_RebelPickMemoStats.cacheDisabled, 1) == 0)
        sb::Log(ANVIL_LOG_WARNING, "rebel_pick_memo: a checked answer differed from the game's pick; back to the game's walk");
}

void LogMismatch(void* province, void* memo, void* game, bool proven) {
    if (InterlockedIncrement64(&g_logged) > kLogFirst) return;
    sb::Log(ANVIL_LOG_WARNING, "rebel_pick_memo: province %d: kept type %p, the game picked %p (%s loop)",
            static_cast<int>(sb::Read<std::int32_t>(province, g_provinceId)), memo, game, proven ? "proven" : "unproven");
}

void* PickDetour(void* types, void* province, std::uint8_t log) {
    sb::Stats& s = EU4SB_RebelPickMemoStats;
    if (!OnMainThread()) return g_pick(types, province, log);
    // The first pick on the main thread walks the trees, so that the loops entered later can be proven.
    if (g_trees == nullptr) TreesFor(types);
    SyncSession();
    if (!t_spans.Inside()) return g_pick(types, province, log);
    InterlockedIncrement64(&s.requests);
    const bool proven = t_spans.Proven();
    if (s.cacheDisabled != 0 || (!proven && !g_verifyOnly) || RandomLogOn()) {
        InterlockedIncrement64(&s.skips);
        return g_pick(types, province, log);
    }
    const core::Trees* trees = TreesFor(types);
    if (!TreesUsable(trees)) {
        InterlockedIncrement64(&s.skips);
        return g_pick(types, province, log);
    }
    if (t_memo == nullptr) {
        try {
            t_memo = new core::Memo();
        } catch (...) {
            InterlockedIncrement64(&s.skips);
            return g_pick(types, province, log);
        }
    }
    core::Witness now;
    core::TakeWitness(*trees, province, &ReadVar, &TestMod, now);
    const std::uint64_t span = t_spans.Span();
    if (core::Memo::Entry* e = t_memo->Find(province, span)) {
        if (e->witness == now) {
            void* kept = e->type;
            const bool check = g_verifyOnly || (InterlockedIncrement64(&g_checkSequence) & 255) == 0;
            if (!check) {
                InterlockedIncrement64(&s.hits);
                return kept;
            }
            void* game = g_pick(types, province, log);
            InterlockedIncrement64(proven ? &s.hits : &g_otherHits);
            InterlockedIncrement64(&s.verifications);
            if (game != kept) {
                InterlockedIncrement64(proven ? &s.mismatches : &g_otherMismatches);
                LogMismatch(province, kept, game, proven);
                if (!g_verifyOnly) Disable();
                e->type = game;
            }
            return game;
        }
        InterlockedIncrement64(&g_witnessChanged);
    }
    void* game = g_pick(types, province, log);
    InterlockedIncrement64(&s.misses);
    t_memo->Store(province, span, game, now);
    return game;
}

template <LoopFn* Next>
void LoopDetour(void* effect, void* scope, std::int32_t flags) {
    if (!OnMainThread()) return (*Next)(effect, scope, flags);
    bool proven = false;
    if (g_trees != nullptr) proven = Proven(effect);
    InterlockedIncrement64(proven ? &g_spansProven : &g_spansOther);
    SyncSession();
    const core::SpanGuard span(t_spans, proven);
    (*Next)(effect, scope, flags);
}

const char* RefusalName(core::Refusal r) {
    switch (r) {
    case core::Refusal::None: return "proven";
    case core::Refusal::UnknownEffect: return "unknown_effect";
    case core::Refusal::WritesElsewhere: return "writes_elsewhere";
    case core::Refusal::ModifierElsewhere: return "modifier_elsewhere";
    case core::Refusal::TooDeep: return "too_deep";
    case core::Refusal::TooBig: return "too_big";
    case core::Refusal::NoTrees: return "no_trees";
    case core::Refusal::Unaudited: return "unaudited";
    }
    return "?";
}

void WriteTrees() {
    if (InterlockedExchange(&g_treesDirty, 0) == 0) return;
    std::ostringstream out;
    AcquireSRWLockShared(&g_lock);
    try {
        const core::Trees& t = *g_trees;
        out << "kind\tkey\tvalue\n";
        out << "trees\tok\t" << (t.ok ? 1 : 0) << "\ntrees\taudited\t" << (t.audited ? 1 : 0) << "\ntrees\ttypes\t" << t.types << "\ntrees\ttriggers\t" << t.triggers
            << "\n";
        for (const auto& n : t.witnessVarNames) out << "witness_variable\t" << n << "\t\n";
        out << "witness_modifiers\tcount\t" << t.witnessMods.size() << "\n";
        out << "elsewhere\tvariables\t" << t.varsElsewhere.size() << "\nelsewhere\tmodifiers\t" << t.modsElsewhere.size()
            << "\n";
        for (const auto& [eval, count] : t.otherTests)
            out << "other_test\t0x" << std::hex << (eval - g_imageBase) << std::dec << "\t" << count << "\n";
        for (const auto& [eval, count] : t.unaudited)
            out << "unaudited_test\t0x" << std::hex << (eval - g_imageBase) << std::dec << "\t" << count << "\n";
        if (g_verdicts != nullptr) {
            for (const auto& [loop, v] : *g_verdicts) {
                out << "loop\t" << RefusalName(v.refusal) << "\teffects=" << v.effects << " adds=" << v.adds;
                if (v.refusedExecute != 0) out << " execute=0x" << std::hex << (v.refusedExecute - g_imageBase) << std::dec;
                out << "\n";
            }
        }
    } catch (...) {
    }
    ReleaseSRWLockShared(&g_lock);
    try {
        sb::ReplaceFileWith(*g_dir + L"\\rebel_pick_memo_trees.tsv", out.str());
    } catch (...) {
    }
}

void WriteFile() {
    const sb::Stats& s = EU4SB_RebelPickMemoStats;
    try {
        std::ostringstream out;
        out << "mode\tasked\tanswered\tkept\tleft\tcompared\tmismatches\tspans_proven\tspans_other\tother_answers"
               "\tother_mismatches\twitness_changed\tdisabled\n"
            << (g_verifyOnly ? "verify" : "on") << "\t" << s.requests << "\t" << s.hits << "\t" << s.misses << "\t"
            << s.skips << "\t" << s.verifications << "\t" << s.mismatches << "\t" << g_spansProven << "\t"
            << g_spansOther << "\t" << g_otherHits << "\t" << g_otherMismatches << "\t" << g_witnessChanged << "\t"
            << s.cacheDisabled << "\n";
        sb::ReplaceFileWith(*g_dir + L"\\rebel_pick_memo.tsv", out.str());
    } catch (...) {
    }
    if (g_trees != nullptr) WriteTrees();
}

DWORD WINAPI WriterThread(void*) {
    LONG64 written = -1;
    for (;;) {
        Sleep(kWriteEveryMs);
        const LONG64 now = EU4SB_RebelPickMemoStats.requests + g_spansProven + g_spansOther;
        if (now != written || g_treesDirty != 0) {
            written = now;
            WriteFile();
        }
    }
}

}  // namespace

namespace sb {

bool InstallRebelPickMemo(anvil::Host& host, Mode mode) {
    if (mode == Mode::Off) return false;
    g_verifyOnly = mode == Mode::Verify;
    try {
        g_dir = new std::wstring(host.data_dir().wstring());
    } catch (...) {
        return false;
    }
    g_imageBase = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
    namespace T = sym::Types;
    g_layout.typesBegin = T::rebel_pick::types_begin_offset;
    g_layout.typesEnd = T::rebel_pick::types_end_offset;
    g_layout.modsBegin = T::rebel_pick::chance_mods_begin_offset;
    g_layout.modsEnd = T::rebel_pick::chance_mods_end_offset;
    g_layout.modStride = T::rebel_pick::mod_stride;
    g_layout.modTriggers = T::rebel_pick::mod_triggers_offset;
    g_layout.modTriggerCount = T::rebel_pick::mod_trigger_count_offset;
    g_layout.evaluateSlot = T::rebel_pick::evaluate_slot;
    g_layout.tag = T::trigger_construct::tag_offset;
    g_layout.savedTarget = T::trigger_construct::saved_target_offset;
    g_layout.scopeBits = T::trigger_construct::scope_bits_offset;
    g_layout.varKey = T::variable_test_value::key_offset;
    g_layout.varKey2 = T::variable_test_value::key2_offset;
    g_layout.varKey2Size = T::variable_test_value::key2_size_offset;
    static_assert(T::variable_equal_test::key_offset == T::variable_test_value::key_offset &&
                  T::variable_equal_test::key2_offset == T::variable_test_value::key2_offset &&
                  T::variable_equal_test::key2_size_offset == T::variable_test_value::key2_size_offset);
    g_layout.executeSlot = T::effect_execute::execute_slot;
    static_assert(T::if_effect_execute::execute_slot == T::effect_execute::execute_slot);
    g_layout.effChildren = T::effect_execute::children_begin_offset;
    g_layout.effChildrenEnd = T::effect_execute::children_end_offset;
    g_layout.ifElse = T::if_effect_execute::else_offset;
    g_layout.ifElseIf = T::if_effect_execute::else_if_offset;
    g_layout.writeKey = T::set_variable_execute::key_offset;
    static_assert(T::change_variable_execute::key_offset == T::set_variable_execute::key_offset &&
                  T::subtract_variable_execute::key_offset == T::set_variable_execute::key_offset &&
                  T::multiply_variable_execute::key_offset == T::set_variable_execute::key_offset &&
                  T::divide_variable_execute::key_offset == T::set_variable_execute::key_offset);
    g_layout.exportKey = T::export_variable_execute::variable_offset;
    g_layout.addModifier = T::add_province_modifier_execute::modifier_offset;
    g_layout.removeModifier = T::remove_province_modifier_execute::modifier_offset;
    g_scopeProvince = T::province_modifier_test::scope_province_offset;
    g_provinceVars = static_cast<std::size_t>(host.value(sym::variable_read_owner, "province_variables_offset"));
    g_provinceId = static_cast<std::size_t>(host.value(sym::province_calculate_modifier, "province_id_offset"));

    const auto at = [&](auto symbol) { return reinterpret_cast<std::uintptr_t>(host.address(symbol)); };
    g_functions.andTest = at(sym::and_trigger_eval);
    g_functions.orTest = at(sym::or_test);
    g_functions.notTest = at(sym::not_test);
    g_functions.variableTest = at(sym::variable_test);
    g_functions.variableEqualTest = at(sym::variable_equal_test);
    g_functions.modifierTest = at(sym::province_modifier_test);
    g_functions.blockExecute = at(sym::effect_execute);
    g_functions.ifExecute = at(sym::if_effect_execute);
    g_functions.addModifier = at(sym::add_province_modifier_execute);
    g_functions.removeModifier = at(sym::remove_province_modifier_execute);
    g_functions.exportVariable = at(sym::export_variable_execute);
    g_functions.variableWrite[0] = at(sym::set_variable_execute);
    g_functions.variableWrite[1] = at(sym::change_variable_execute);
    g_functions.variableWrite[2] = at(sym::subtract_variable_execute);
    g_functions.variableWrite[3] = at(sym::multiply_variable_execute);
    g_functions.variableWrite[4] = at(sym::divide_variable_execute);
    g_functions.loops[0] = at(sym::every_province_effect);
    g_functions.loops[1] = at(sym::owned_province_effect);
    g_functions.loops[2] = at(sym::province_group_effect);
    g_functions.loops[3] = at(sym::continent_effect);
    g_functions.loops[4] = at(sym::trade_node_member_effect);
    g_functions.loops[5] = at(sym::region_effect);
    (void)host.address(sym::rebel_pick);  // pinned: the walk the memo stands for
    (void)host.address(sym::variable_test_value);
    (void)host.address(sym::trigger_construct);
    g_modifierTest = host.function(sym::province_modifier_test);
    g_find = host.function(sym::variable_map_find);
    g_randomLog = host.function(sym::random_log_impl);

    Undo undo;
    host.hook(g_everyHook, sym::every_province_effect, &LoopDetour<&g_every>);
    undo.add(g_everyHook);
    g_every = g_everyHook.next_pointer();
    host.hook(g_ownedHook, sym::owned_province_effect, &LoopDetour<&g_owned>);
    undo.add(g_ownedHook);
    g_owned = g_ownedHook.next_pointer();
    host.hook(g_groupHook, sym::province_group_effect, &LoopDetour<&g_group>);
    undo.add(g_groupHook);
    g_group = g_groupHook.next_pointer();
    host.hook(g_continentHook, sym::continent_effect, &LoopDetour<&g_continent>);
    undo.add(g_continentHook);
    g_continent = g_continentHook.next_pointer();
    host.hook(g_tradeHook, sym::trade_node_member_effect, &LoopDetour<&g_trade>);
    undo.add(g_tradeHook);
    g_trade = g_tradeHook.next_pointer();
    host.hook(g_regionHook, sym::region_effect, &LoopDetour<&g_region>);
    undo.add(g_regionHook);
    g_region = g_regionHook.next_pointer();
    // Last: until it is in place every pick is the game's.
    host.redirect(g_pickSite, sym::rebel_pick_call, &PickDetour);
    undo.add(g_pickSite);
    g_pick = g_pickSite.next_pointer();
    // The main thread is the one that runs the frames (and the game's days).
    host.subscribe(ANVIL_GAME_EVENT_FRAME, [] {
        if (g_mainThread == 0) InterlockedExchange(reinterpret_cast<volatile LONG*>(&g_mainThread), static_cast<LONG>(GetCurrentThreadId()));
    });
    undo.keep();
    InterlockedExchange(&EU4SB_RebelPickMemoStats.mode, g_verifyOnly ? 2 : 1);
    InterlockedExchange(&EU4SB_RebelPickMemoStats.initialized, 1);
    HANDLE thread = CreateThread(nullptr, 0, WriterThread, nullptr, 0, nullptr);
    if (thread != nullptr) {
        SetThreadDescription(thread, L"bellows rebel_pick_memo writer");
        CloseHandle(thread);
    }
    Log(ANVIL_LOG_INFO, "rebel_pick_memo: %s the rebel type pick inside proven province loops",
        g_verifyOnly ? "checking" : "keeping");
    return true;
}

void ReportRebelPickMemo() {
    if (g_dir != nullptr) WriteFile();
}

// A save loaded or left: no span stays open and no kept answer of the old game is used again.
void NoteRebelPickMemoSession() noexcept {
    InterlockedIncrement(&g_session);
}

}  // namespace sb
