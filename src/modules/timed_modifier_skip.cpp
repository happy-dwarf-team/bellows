// timed_modifier_skip (prototype, off by default): skips a province's daily prune of its timed modifiers (0x9F6FD0)
// while none of them can have expired (timed_modifier_skip_core.hpp has the argument).
//
// 0x9F6FD0 runs once a day for every province, from the province's daily update on the main thread. It reads each
// entry of the province's vector of timed modifiers (+0x2F0..+0x2F8) to compare its end date (+0x44) with today,
// and removes the ones that ended. In mods that give provinces many timed modifiers the walk costs a few percent of
// a day, and on most days nothing ends.
//
// Hooks:
//   0x9F6FD0 (innermost, Anvil 1.28.0): with a fresh memo and today <= its minimum, the call returns at once;
//   otherwise the game's function runs and the module takes the minimum of the vector it left.
//   0x9F9DE0 (adds a timed modifier to a province): the only function that inserts into the vector in a running
//   game (its sorted insert 0xA31DA0 has no other caller, and no other function writes the vector's end or grows
//   it). The province's add counter goes up before and after it, so a memo never outlives an insert.
//   0x9D8FC0 (reads a province member from a save or history file; one of its members fills the vector): the
//   generation goes up before and after it, so no memo survives a load. A session change does the same.
// Removals (0x9F9CC0, 0xA00270, the prune itself) need no hook: they can only raise the minimum, and the memo keys
// on the vector's begin and end, so the next call after one runs the game's function.
//
// "verify" never skips: a call the module would skip runs the game's function, and a vector it changed counts as
// a mismatch. "on" does that check on every 64th skip and stops skipping for good after a mismatch. A background
// thread writes the counters every 5 s to timed_modifier_skip.tsv.
#include "modules.hpp"
#include "../file_write.hpp"
#include "timed_modifier_skip_core.hpp"

#include <sstream>
#include <string>

extern "C" {
// requests = prune calls, hits = calls skipped, misses = calls the game ran (and the memo was taken after),
// skips = calls left to the game without a memo (a province id out of range, no game state, skipping stopped),
// verifications = would-be skips the game ran too, mismatches = those where the game changed the vector,
// cacheDisabled = 1 after a mismatch in "on", mode = 1 on / 2 verify.
__declspec(dllexport) sb::Stats EU4SB_TimedModifierSkipStats = SB_STATS_INIT;
}

namespace {

using PruneFn = void (*)(void* province);

PruneFn g_next = nullptr;
anvil::Change g_pruneChange;
anvil::HookOf<sym::timed_modifier_add> g_addHook;
anvil::HookOf<sym::province_read_member> g_readHook;
decltype(g_addHook.next_pointer()) g_add = nullptr;
decltype(g_readHook.next_pointer()) g_read = nullptr;

const unsigned char* const* g_gameState = nullptr;
std::size_t g_date = 0x1DD0, g_vec = 0x2F0, g_vecEnd = 0x2F8, g_endDate = 0x44, g_provinceId = 0x20;

constexpr std::int32_t kSlots = 1 << 15;  // province ids below this get a memo
struct Slot {
    volatile LONG adds = 0;  // odd while an add runs
    sb::tms::Memo memo;
};
Slot* g_slots = nullptr;
volatile LONG g_generation = 0;  // odd while a province member is read

bool g_verifyOnly = false;
std::uint32_t g_sample = 0;
constexpr std::uint32_t kSampleEvery = 64;
std::wstring* g_dir = nullptr;
constexpr DWORD kWriteEveryMs = 5000;

template <class T>
inline T At(const void* base, std::size_t offset) noexcept {
    return *reinterpret_cast<const T*>(static_cast<const unsigned char*>(base) + offset);
}

// The game's function, then the memo of the vector it left; no memo when an add or a load ran meanwhile.
void RunAndRemember(void* province, Slot& slot, std::uint32_t adds, std::uint32_t generation) {
    g_next(province);
    const auto* begin = At<const void* const*>(province, g_vec);
    const auto* end = At<const void* const*>(province, g_vecEnd);
    sb::tms::Memo& m = slot.memo;
    m.valid = false;
    if ((adds & 1u) != 0 || (generation & 1u) != 0 || static_cast<std::uint32_t>(slot.adds) != adds ||
        static_cast<std::uint32_t>(g_generation) != generation)
        return;
    m.begin = begin;
    m.end = end;
    m.adds = adds;
    m.generation = generation;
    m.least = sb::tms::MinExpiring(begin, end, g_endDate);
    m.valid = true;
}

void SB_Prune(void* province) {
    sb::Stats& s = EU4SB_TimedModifierSkipStats;
    s.requests = s.requests + 1;
    const std::int32_t id = At<std::int32_t>(province, g_provinceId);
    const unsigned char* gs = *g_gameState;
    if (id < 0 || id >= kSlots || gs == nullptr || s.cacheDisabled != 0) {
        s.skips = s.skips + 1;
        g_next(province);
        return;
    }
    Slot& slot = g_slots[id];
    const std::uint32_t adds = static_cast<std::uint32_t>(slot.adds);
    const std::uint32_t generation = static_cast<std::uint32_t>(g_generation);
    const void* begin = At<const void*>(province, g_vec);
    const void* end = At<const void*>(province, g_vecEnd);
    const std::int32_t today = At<std::int32_t>(gs, g_date);
    if (sb::tms::CanSkip(slot.memo, begin, end, adds, generation, today)) {
        if (!g_verifyOnly && ++g_sample % kSampleEvery != 0) {
            s.hits = s.hits + 1;
            return;
        }
        // A checked skip: the game's function must leave the vector as it is.
        RunAndRemember(province, slot, adds, generation);
        s.verifications = s.verifications + 1;
        if (At<const void*>(province, g_vec) != begin || At<const void*>(province, g_vecEnd) != end) {
            s.mismatches = s.mismatches + 1;
            if (!g_verifyOnly && InterlockedExchange(&s.cacheDisabled, 1) == 0)
                sb::Log(ANVIL_LOG_WARNING, "timed_modifier_skip: the game removed a modifier from a province the module "
                                           "would have skipped (id %d); back to the game's prune", id);
        }
        return;
    }
    s.misses = s.misses + 1;
    RunAndRemember(province, slot, adds, generation);
}

void AddDetour(void* province, const void* modifier, std::int32_t days, std::uint8_t a4, std::uint8_t a5) {
    const std::int32_t id = At<std::int32_t>(province, g_provinceId);
    const bool tracked = id >= 0 && id < kSlots;
    if (tracked) InterlockedIncrement(&g_slots[id].adds);
    g_add(province, modifier, days, a4, a5);
    if (tracked) InterlockedIncrement(&g_slots[id].adds);
}

void ReadDetour(void* province, void* reader, std::int32_t a3) {
    InterlockedIncrement(&g_generation);
    g_read(province, reader, a3);
    InterlockedIncrement(&g_generation);
}

void WriteFile() {
    const sb::Stats& s = EU4SB_TimedModifierSkipStats;
    try {
        std::ostringstream out;
        out << "calls\tskipped\tgame_runs\tverifications\tmismatches\tleft_to_game\n"
            << s.requests << "\t" << s.hits << "\t" << s.misses << "\t" << s.verifications << "\t" << s.mismatches << "\t"
            << s.skips << "\n";
        sb::ReplaceFileWith(*g_dir + L"\\timed_modifier_skip.tsv", out.str());
    } catch (...) {
    }
}

DWORD WINAPI WriterThread(void*) {
    LONG64 written = -1;
    for (;;) {
        Sleep(kWriteEveryMs);
        const LONG64 now = EU4SB_TimedModifierSkipStats.requests;
        if (now != written) {
            written = now;
            WriteFile();
        }
    }
}

}  // namespace

namespace sb {

bool InstallTimedModifierSkip(anvil::Host& host, Mode mode) {
    // The prune's hook is innermost: Anvil 1.28.0 (the same host call as text_lexer's).
    if (mode == Mode::Off || !TextLexerAvailable(host)) return false;
    g_verifyOnly = mode == Mode::Verify;
    try {
        g_dir = new std::wstring(host.data_dir().wstring());
        g_slots = new Slot[kSlots];
    } catch (...) {
        return false;
    }
    const auto prune = [&](const char* name) { return static_cast<std::size_t>(host.value(sym::timed_modifier_prune, name)); };
    g_date = prune("date_offset");
    g_vec = prune("modifiers_offset");
    g_vecEnd = prune("modifiers_end_offset");
    g_endDate = prune("end_date_offset");
    g_provinceId = static_cast<std::size_t>(host.value(sym::timed_modifier_add, "province_id_offset"));
    // symbols.toml pins the year arithmetic (year_base, year_check) and the add's vector (+0x2F0) with `is`.
    g_gameState = host.data(sym::prune_game_state);
    Undo undo;
    // The writers first: a memo is never used while an insert or a load could go unnoticed.
    host.hook(g_addHook, sym::timed_modifier_add, &AddDetour);
    undo.add(g_addHook);
    g_add = g_addHook.next_pointer();
    host.hook(g_readHook, sym::province_read_member, &ReadDetour);
    undo.add(g_readHook);
    g_read = g_readHook.next_pointer();
    AnvilChange* handle = nullptr;
    const AnvilResult r = host.c_api().hook_function_innermost(host.self(), sym::timed_modifier_prune.id,
                                                               reinterpret_cast<void*>(&SB_Prune),
                                                               reinterpret_cast<void**>(&g_next), &handle);
    if (r != ANVIL_OK) throw anvil::Error(r, "hook_function_innermost timed_modifier_prune refused");
    g_pruneChange = anvil::Change(handle);
    undo.keep();
    InterlockedExchange(&EU4SB_TimedModifierSkipStats.mode, g_verifyOnly ? 2 : 1);
    InterlockedExchange(&EU4SB_TimedModifierSkipStats.initialized, 1);
    HANDLE thread = CreateThread(nullptr, 0, WriterThread, nullptr, 0, nullptr);
    if (thread != nullptr) {
        SetThreadDescription(thread, L"bellows timed_modifier_skip writer");
        CloseHandle(thread);
    }
    Log(ANVIL_LOG_INFO, "timed_modifier_skip: %s the daily prune of timed modifiers", g_verifyOnly ? "checking" : "skipping");
    return true;
}

void ReportTimedModifierSkip() {
    if (g_dir != nullptr && EU4SB_TimedModifierSkipStats.initialized != 0) WriteFile();
}

// A save loaded or left: no memo of the old game is used again.
void NoteTimedModifierSkipSession() noexcept {
    InterlockedIncrement(&g_generation);
    InterlockedIncrement(&g_generation);
}

}  // namespace sb
