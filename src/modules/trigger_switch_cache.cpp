// trigger_switch_cache (prototype, off by default): a `trigger_switch` effect (0x69EF60) chooses its case from
// trigger objects the game parsed once per effect and session, instead of parsing every case into one shared object
// on every execution (trigger_switch_cache_core.hpp has the reasoning).
//
// Hooks:
//   0x69EDF0 (the effect's reader): when the key is `on_trigger` (0x3325) the reader's current key (+0x440) is the
//   trigger key the game passes to its trigger factory 0xB8BA90; the module notes it per effect, then the game's
//   reader runs. Effects read before the module was in place have no key noted and stay the game's.
//   0x69EF60 (the execution): on the game's main thread, for an effect with a noted key, the module makes one
//   trigger object per case with the factory and the game's assignment and validation slots (case k's object gets
//   cases 0..k in order), evaluates them in order with the game's scope and runs the first matching case's effect.
//   Any other call (another thread, no key, a factory that gave nothing, the module turned off) runs the game's
//   function.
//
// "verify" runs the game's walk on the effect's shared object (the same four slots in the same order) and the
// module's choice, counts differences, and runs the game's choice. "on" does that on every 256th execution and runs
// the game's function for good after a difference. The kept objects are freed by the main thread at its next
// execution after a session change. A background thread writes the counters every 5 s to trigger_switch_cache.tsv.
#include "modules.hpp"
#include "../file_write.hpp"
#include "trigger_switch_cache_core.hpp"
#include <anvil/anvil_game.h>

#include <sstream>
#include <string>
#include <unordered_map>

extern "C" {
// requests = executions, hits = executions answered from the kept objects, misses = effects whose objects were made
// (again), skips = executions left to the game's function, verifications = executions checked, mismatches = checked
// executions whose choices differed, duplicateKeys = effects whose objects could not be made, cacheDisabled = 1 after
// a difference in "on", mode = 1 on / 2 verify.
__declspec(dllexport) sb::Stats EU4SB_TriggerSwitchCacheStats = SB_STATS_INIT;
}

namespace {

namespace tsc = sb::trigger_switch_cache;

using ExecuteFn = void (*)(void* effect, void* scope, std::int32_t flags);
using ReadFn = void (*)(void* effect, void* reader, std::int32_t key);
using CreateFn = void* (*)(void* out, std::int32_t key);

anvil::HookOf<sym::trigger_switch_execute> g_executeHook;
anvil::HookOf<sym::trigger_switch_read> g_readHook;
ExecuteFn g_execute = nullptr;
ReadFn g_read = nullptr;
CreateFn g_create = nullptr;
tsc::Layout g_layout;
std::int32_t g_triggerKey = 0;   // the reader's key of `on_trigger`
std::size_t g_readerKey = 0;     // the reader's current key
bool g_verifyOnly = false;
std::wstring* g_dir = nullptr;
constexpr DWORD kWriteEveryMs = 5000;
constexpr LONG64 kCheckEvery = 256;

volatile DWORD g_mainThread = 0;
volatile LONG g_session = 0;  // bumped by the session event; the main thread frees the objects when it sees it
LONG g_seenSession = 0;       // main thread only
volatile LONG64 g_checkSequence = 0;
volatile LONG64 g_otherThread = 0, g_noKey = 0, g_noCase = 0, g_freed = 0, g_keysNoted = 0;

// The trigger key of each effect read, noted from the readers (several loader threads).
SRWLOCK g_keysLock = SRWLOCK_INIT;
std::unordered_map<const void*, std::int32_t>* g_keys = nullptr;

// The kept objects per effect (main thread only).
std::unordered_map<const void*, tsc::Entry>* g_entries = nullptr;

bool OnMainThread() noexcept { return g_mainThread != 0 && GetCurrentThreadId() == g_mainThread; }

bool KeyOf(const void* effect, std::int32_t* key) noexcept {
    AcquireSRWLockShared(&g_keysLock);
    const auto it = g_keys->find(effect);
    const bool found = it != g_keys->end();
    if (found) *key = it->second;
    ReleaseSRWLockShared(&g_keysLock);
    return found;
}

void ReadDetour(void* effect, void* reader, std::int32_t key) {
    if (key == g_triggerKey) {
        const std::int32_t triggerKey = sb::Read<std::int32_t>(reader, g_readerKey);
        AcquireSRWLockExclusive(&g_keysLock);
        try {
            (*g_keys)[effect] = triggerKey;
            InterlockedIncrement64(&g_keysNoted);
        } catch (...) {
        }
        ReleaseSRWLockExclusive(&g_keysLock);
    }
    g_read(effect, reader, key);
}

void FreeAll() {
    for (auto& [effect, entry] : *g_entries) tsc::Release(entry);
    InterlockedExchangeAdd64(&g_freed, static_cast<LONG64>(g_entries->size()));
    g_entries->clear();
}

// The kept objects of this effect, made (again) when missing or stale; nullptr when they cannot be.
const tsc::Entry* EntryFor(void* effect, std::int32_t key) {
    tsc::Entry& entry = (*g_entries)[effect];
    if (entry.built && tsc::Current(entry, effect, g_layout)) return entry.failed ? nullptr : &entry;
    InterlockedIncrement64(&EU4SB_TriggerSwitchCacheStats.misses);
    const bool made = tsc::Build(entry, effect, g_layout, [key]() -> void* {
        void* object = nullptr;
        g_create(&object, key);
        return object;
    });
    if (!made) {
        InterlockedIncrement64(&EU4SB_TriggerSwitchCacheStats.duplicateKeys);
        return nullptr;
    }
    return &entry;
}

void Disable() {
    if (InterlockedExchange(&EU4SB_TriggerSwitchCacheStats.cacheDisabled, 1) == 0)
        sb::Log(ANVIL_LOG_WARNING,
                "trigger_switch_cache: a checked trigger_switch chose another case than the game's walk; back to the "
                "game's code");
}

void ExecuteDetour(void* effect, void* scope, std::int32_t flags) {
    sb::Stats& s = EU4SB_TriggerSwitchCacheStats;
    InterlockedIncrement64(&s.requests);
    if (s.cacheDisabled != 0) {
        InterlockedIncrement64(&s.skips);
        g_execute(effect, scope, flags);
        return;
    }
    if (!OnMainThread()) {
        InterlockedIncrement64(&g_otherThread);
        InterlockedIncrement64(&s.skips);
        g_execute(effect, scope, flags);
        return;
    }
    std::int32_t key = 0;
    if (!KeyOf(effect, &key)) {
        InterlockedIncrement64(&g_noKey);
        InterlockedIncrement64(&s.skips);
        g_execute(effect, scope, flags);
        return;
    }
    const tsc::Entry* entry = nullptr;
    try {
        const LONG session = g_session;
        if (session != g_seenSession) {
            FreeAll();
            g_seenSession = session;
        }
        entry = EntryFor(effect, key);
    } catch (...) {
        entry = nullptr;
    }
    if (entry == nullptr) {
        InterlockedIncrement64(&s.skips);
        g_execute(effect, scope, flags);
        return;
    }
    std::int32_t choice;
    if (g_verifyOnly || (InterlockedIncrement64(&g_checkSequence) % kCheckEvery) == 0) {
        InterlockedIncrement64(&s.verifications);
        // The game's walk first (its four slots on the shared object, in its order), then the kept objects.
        const std::int32_t game = tsc::GameChoice(effect, scope, g_layout);
        const std::int32_t mine = tsc::CachedChoice(*entry, scope, g_layout);
        if (game != mine) {
            InterlockedIncrement64(&s.mismatches);
            if (!g_verifyOnly) Disable();
        }
        choice = game;
    } else {
        InterlockedIncrement64(&s.hits);
        choice = tsc::CachedChoice(*entry, scope, g_layout);
    }
    if (choice < 0) {
        InterlockedIncrement64(&g_noCase);
        return;
    }
    tsc::RunCase(effect, choice, scope, flags, g_layout);
}

void WriteFile() {
    const sb::Stats& s = EU4SB_TriggerSwitchCacheStats;
    try {
        std::ostringstream out;
        out << "mode\texecutions\tcached\tbuilds\tgame_path\tchecks\tmismatches\tbuild_failed\tother_thread\tno_key\t"
               "no_case\tkeys_noted\tfreed\tdisabled\n"
            << (g_verifyOnly ? "verify" : "on") << "\t" << s.requests << "\t" << s.hits << "\t" << s.misses << "\t"
            << s.skips << "\t" << s.verifications << "\t" << s.mismatches << "\t" << s.duplicateKeys << "\t"
            << g_otherThread << "\t" << g_noKey << "\t" << g_noCase << "\t" << g_keysNoted << "\t" << g_freed << "\t"
            << s.cacheDisabled << "\n";
        sb::ReplaceFileWith(*g_dir + L"\\trigger_switch_cache.tsv", out.str());
    } catch (...) {
    }
}

DWORD WINAPI WriterThread(void*) {
    LONG64 written = -1;
    for (;;) {
        Sleep(kWriteEveryMs);
        const LONG64 now = EU4SB_TriggerSwitchCacheStats.requests + g_keysNoted;
        if (now != written) {
            written = now;
            WriteFile();
        }
    }
}

}  // namespace

namespace sb {

bool InstallTriggerSwitchCache(anvil::Host& host, Mode mode) {
    if (mode == Mode::Off) return false;
    g_verifyOnly = mode == Mode::Verify;
    try {
        g_dir = new std::wstring(host.data_dir().wstring());
        g_keys = new std::unordered_map<const void*, std::int32_t>();
        g_entries = new std::unordered_map<const void*, tsc::Entry>();
    } catch (...) {
        return false;
    }
    const auto ex = [&](const char* name) { return static_cast<std::size_t>(host.value(sym::trigger_switch_execute, name)); };
    const auto rd = [&](const char* name) { return host.value(sym::trigger_switch_read, name); };
    g_layout.trigger = ex("trigger_offset");
    g_layout.casesBegin = ex("cases_begin_offset");
    g_layout.casesEnd = ex("cases_end_offset");
    g_layout.effects = ex("effects_offset");
    g_layout.stride = ex("case_stride");
    g_layout.assignSlot = ex("assign_slot");
    g_layout.validateSlot = ex("validate_slot");
    g_layout.evaluateSlot = ex("evaluate_slot");
    g_layout.executeSlot = ex("execute_slot");
    g_triggerKey = static_cast<std::int32_t>(rd("trigger_key"));
    g_readerKey = static_cast<std::size_t>(rd("reader_key_offset"));
    // The reader stores the factory's object at the same offset the execution reads.
    if (static_cast<std::size_t>(rd("trigger_offset")) != g_layout.trigger) return false;
    g_create = host.function(sym::trigger_create);
    Undo undo;
    // The reader first: an effect is answered by the module only once its key was noted.
    host.hook(g_readHook, sym::trigger_switch_read, &ReadDetour);
    undo.add(g_readHook);
    g_read = g_readHook.next_pointer();
    host.hook(g_executeHook, sym::trigger_switch_execute, &ExecuteDetour);
    undo.add(g_executeHook);
    g_execute = g_executeHook.next_pointer();
    host.subscribe(ANVIL_GAME_EVENT_FRAME, [] {
        if (g_mainThread == 0) InterlockedExchange(reinterpret_cast<volatile LONG*>(&g_mainThread), static_cast<LONG>(GetCurrentThreadId()));
    });
    undo.keep();
    InterlockedExchange(&EU4SB_TriggerSwitchCacheStats.mode, g_verifyOnly ? 2 : 1);
    InterlockedExchange(&EU4SB_TriggerSwitchCacheStats.initialized, 1);
    HANDLE thread = CreateThread(nullptr, 0, WriterThread, nullptr, 0, nullptr);
    if (thread != nullptr) {
        SetThreadDescription(thread, L"bellows trigger_switch_cache writer");
        CloseHandle(thread);
    }
    Log(ANVIL_LOG_INFO, "trigger_switch_cache: %s trigger_switch cases parsed once per effect",
        g_verifyOnly ? "checking" : "choosing from");
    return true;
}

// A save loaded or left: the main thread frees the kept objects before its next execution (an assignment may have
// resolved names against the old session).
void NoteTriggerSwitchCacheSession() noexcept {
    InterlockedIncrement(&g_session);
}

}  // namespace sb
