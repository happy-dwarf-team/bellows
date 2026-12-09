// save_wake: ends the game's helper-thread wait at the end of every save, load and cached-data rebuild as soon as
// the main thread joins the helper, instead of up to 50 ms later (the reasoning in save_wake_core.hpp).
//
// A hook on the helper's update function (0x5C4460) runs the same update call the game makes and then waits on the
// gate in place of the game's Sleep(50). The tbb thread join that eu4.exe imports is replaced by one that opens the
// gate first and then calls the real join. Nothing in the game state is read or written: the update is the game's
// own call with the game's arguments, and the module changes only how long the helper sleeps after it.
#include "save_wake_core.hpp"
#include "modules.hpp"

extern "C" {
// requests = updates, hits = waits ended by a join, misses = full waits, skips = waits skipped while a join ran,
// mode = 1 on.
__declspec(dllexport) sb::Stats EU4SB_SaveWakeStats = SB_STATS_INIT;
}

namespace {

anvil::HookOf<sym::save_update_func> g_updateHook;
anvil::FunctionHook<void(void*)> g_joinHook;
sb::save_wake::Gate g_gate;
std::size_t g_targetOffset = 0;
std::size_t g_updateSlot = 0;
DWORD g_waitMs = sb::save_wake::kWaitMs;

using UpdateCall = void (*)(void* target, int arg);

bool UpdateDetour(void* functor) {
    InterlockedIncrement64(&EU4SB_SaveWakeStats.requests);
    const LONG seen = g_gate.Generation();
    // The game's own call: [[functor] + 0x58] is the object updated, slot 0x40 of its vtable the update, 0 its
    // argument.
    void* owner = *static_cast<void**>(functor);
    void* target = sb::Read<void*>(owner, g_targetOffset);
    void* const* vtable = *static_cast<void* const* const*>(target);
    reinterpret_cast<UpdateCall>(vtable[g_updateSlot / sizeof(void*)])(target, 0);
    switch (g_gate.Wait(seen, g_waitMs)) {
    case sb::save_wake::WaitEnd::Woken:
        InterlockedIncrement64(&EU4SB_SaveWakeStats.hits);
        break;
    case sb::save_wake::WaitEnd::TimedOut:
        InterlockedIncrement64(&EU4SB_SaveWakeStats.misses);
        break;
    case sb::save_wake::WaitEnd::Skipped:
        InterlockedIncrement64(&EU4SB_SaveWakeStats.skips);
        break;
    }
    return true;
}

void JoinDetour(void* thread) {
    g_gate.BeginJoin();
    g_joinHook.next(thread);
    g_gate.EndJoin();
}

}  // namespace

namespace sb {

bool InstallSaveWake(anvil::Host& host, Mode mode) {
    if (mode == Mode::Off) return false;
    g_targetOffset = static_cast<std::size_t>(host.value(sym::save_update_func, "target_offset"));
    g_updateSlot = static_cast<std::size_t>(host.value(sym::save_update_func, "update_slot"));
    g_waitMs = static_cast<DWORD>(host.value(sym::save_update_func, "sleep_ms"));
    Undo undo;
    host.replace_import(g_joinHook, "tbb.dll", "?join@tbb_thread_v3@internal@tbb@@QEAAXXZ", &JoinDetour);
    undo.add(g_joinHook);
    host.hook(g_updateHook, sym::save_update_func, &UpdateDetour);
    undo.add(g_updateHook);
    undo.keep();
    InterlockedExchange(&EU4SB_SaveWakeStats.mode, 1);
    InterlockedExchange(&EU4SB_SaveWakeStats.initialized, 1);
    Log(ANVIL_LOG_INFO, "save_wake: the helper thread of saves and loads wakes when the main thread joins it");
    return true;
}

void ReportSaveWake() { LogStats("save_wake", EU4SB_SaveWakeStats); }

}  // namespace sb
