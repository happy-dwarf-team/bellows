// ets_lookup (prototype, off by default): two cheaper ways into tbb's per-thread slot lookup (0xDF320).
//
// 0xDF320 finds the calling thread's element of a tbb enumerable_thread_specific (the game's per-thread
// counters and pointers): it asks tbb.dll for the thread id (GetCurrentThreadId), hashes it and probes the
// object's arrays, the newest (the root) first (ets_lookup_core.hpp). It has 131 call sites. On MEIOU and Taxes the
// main thread spends a few percent of its time in it, through the country-modifier read 0x93D750 and the
// script-variable reads 0xD7C9A0 / 0xD7CE90 (the per-thread trigger depth).
//
// 1. 0x93D750 returns the country's cached modifiers (this + 8). It looks up the thread's "country being
//    calculated" first, and only when that is not this object does it read the modifiers' state: state 1
//    (calculating on another thread) gives a static fallback, any other state gives this + 8. The hook reads the
//    state first: not 1, it returns this + 8 without the lookup, the game's answer whatever the lookup finds.
//    State 1 (rare): the hook does the game's lookup itself, through 0xDF320's entry (so through 2. below), and
//    returns this + 8 when the thread's element is this object; otherwise the game's function runs. Skipping the
//    lookup skips one side effect, creating the thread's element on its first call, which does not show: nothing
//    reads that object's elements but its two lookups (0x93D750 and the calculation 0x93D130).
// 2. 0xDF320 itself: a hit in the root array is answered as the game answers it, with the thread id read from
//    the TEB (gs:[0x48], what GetCurrentThreadId returns) instead of the call into tbb.dll. Same hash, same probe,
//    and a hit only while the root is still the array probed. An empty object, a miss, an id found only in an
//    older array (the game copies it into the root) go to the game's function. The module keeps nothing of the
//    object, so a clear, a destroyed object or a reused address cannot leave it stale.
//
// Both are innermost hooks (Anvil 1.28.0): other plugins' hooks of these functions still see every call. "verify"
// never answers: the game's functions run and their results are compared with what the module would have
// answered, and ets_lookup.tsv gets the counters every 5 s. "on" counts nothing: the paths take a few
// nanoseconds, and a shared counter would cost more than they save.
#include "modules.hpp"
#include "../file_write.hpp"
#include "ets_lookup_core.hpp"

#include <intrin.h>

#include <sstream>
#include <string>

extern "C" {
// Lookup (0xDF320, verify only): requests = calls, hits = calls the module would answer, mismatches = of those,
// answers or flags that differed from the game's. mode = 1 on / 2 verify.
__declspec(dllexport) sb::Stats EU4SB_EtsLookupStats = SB_STATS_INIT;
// Modifiers (0x93D750, verify only): the same counters; skips = calls left to the game (state 1, another object).
__declspec(dllexport) sb::Stats EU4SB_EtsModifiersStats = SB_STATS_INIT;
}

namespace {

using LookupFn = void* (*)(void* ets, bool* exists);
using ModifiersFn = void* (*)(void* cached);

LookupFn g_lookupNext = nullptr;
ModifiersFn g_modifiersNext = nullptr;
LookupFn g_lookupEntry = nullptr;    // 0xDF320's entry: other plugins' hooks, then SB_EtsLookup
void* g_calculatingObject = nullptr; // the combinable 0x93D750 looks up (symbol value)
anvil::Change g_lookupChange;
anvil::Change g_modifiersChange;
std::size_t g_modifiersOffset = 8;   // the modifiers inside 0x93D750's object (symbol value)
std::int32_t g_calculating = 1;      // their state while another thread calculates them (symbol value)
bool g_verifyOnly = false;
std::wstring* g_dir = nullptr;
constexpr DWORD kWriteEveryMs = 5000;

inline std::uint32_t ThreadId() noexcept { return __readgsdword(0x48); }

void* SB_EtsLookup(void* ets, bool* exists) {
    void* value;
    if (sb::ets::RootHit(ets, ThreadId(), &value)) {
        *exists = true;
        return value;
    }
    return g_lookupNext(ets, exists);
}

void* SB_EtsLookupVerify(void* ets, bool* exists) {
    sb::Stats& s = EU4SB_EtsLookupStats;
    void* ours = nullptr;
    const bool hit = sb::ets::RootHit(ets, ThreadId(), &ours);
    void* game = g_lookupNext(ets, exists);
    InterlockedIncrement64(&s.requests);
    if (hit) {
        InterlockedIncrement64(&s.hits);
        InterlockedIncrement64(&s.verifications);
        if (game != ours || !*exists) InterlockedIncrement64(&s.mismatches);
    }
    return game;
}

void* SB_EtsModifiers(void* cached) {
    unsigned char* modifiers = static_cast<unsigned char*>(cached) + g_modifiersOffset;
    if (*reinterpret_cast<const volatile std::int32_t*>(modifiers) != g_calculating) return modifiers;
    bool exists = false;
    if (*static_cast<void* const*>(g_lookupEntry(g_calculatingObject, &exists)) == modifiers) return modifiers;
    return g_modifiersNext(cached);
}

void* SB_EtsModifiersVerify(void* cached) {
    sb::Stats& s = EU4SB_EtsModifiersStats;
    unsigned char* modifiers = static_cast<unsigned char*>(cached) + g_modifiersOffset;
    bool answer = *reinterpret_cast<const volatile std::int32_t*>(modifiers) != g_calculating;
    if (!answer) {
        // The game's own lookup (not the entry, so the lookup counters see only the game's calls); the game's
        // function below repeats it and finds the element this call may have created.
        bool exists = false;
        answer = *static_cast<void* const*>(g_lookupNext(g_calculatingObject, &exists)) == modifiers;
    }
    void* game = g_modifiersNext(cached);
    InterlockedIncrement64(&s.requests);
    if (answer) {
        InterlockedIncrement64(&s.hits);
        InterlockedIncrement64(&s.verifications);
        if (game != modifiers) InterlockedIncrement64(&s.mismatches);
    } else {
        InterlockedIncrement64(&s.skips);
    }
    return game;
}

void WriteFile() {
    const sb::Stats& l = EU4SB_EtsLookupStats;
    const sb::Stats& m = EU4SB_EtsModifiersStats;
    try {
        std::ostringstream out;
        out << "function\tcalls\tanswerable\tverifications\tmismatches\tleft_to_game\n"
            << "lookup\t" << l.requests << "\t" << l.hits << "\t" << l.verifications << "\t" << l.mismatches << "\t"
            << (l.requests - l.hits) << "\n"
            << "modifiers\t" << m.requests << "\t" << m.hits << "\t" << m.verifications << "\t" << m.mismatches << "\t"
            << m.skips << "\n";
        sb::ReplaceFileWith(*g_dir + L"\\ets_lookup.tsv", out.str());
    } catch (...) {
    }
}

DWORD WINAPI WriterThread(void*) {
    LONG64 written = -1;
    for (;;) {
        Sleep(kWriteEveryMs);
        const LONG64 now = EU4SB_EtsLookupStats.requests + EU4SB_EtsModifiersStats.requests;
        if (now != written) {
            written = now;
            WriteFile();
        }
    }
}

void HookInnermost(anvil::Host& host, std::uint32_t symbol, void* detour, void** next, anvil::Change& change,
                   const char* what) {
    AnvilChange* handle = nullptr;
    const AnvilResult r = host.c_api().hook_function_innermost(host.self(), symbol, detour, next, &handle);
    if (r != ANVIL_OK) throw anvil::Error(r, what);
    change = anvil::Change(handle);
}

}  // namespace

namespace sb {

bool InstallEtsLookup(anvil::Host& host, Mode mode) {
    // Innermost hooks need Anvil 1.28.0 (the same host call as text_lexer's).
    if (mode == Mode::Off || !TextLexerAvailable(host)) return false;
    g_verifyOnly = mode == Mode::Verify;
    if (g_verifyOnly) {
        try {
            g_dir = new std::wstring(host.data_dir().wstring());
        } catch (...) {
            return false;
        }
    }
    g_modifiersOffset = static_cast<std::size_t>(host.value(sym::country_modifiers_read, "modifiers_offset"));
    g_calculating = static_cast<std::int32_t>(host.value(sym::country_modifiers_read, "calculating_state"));
    g_calculatingObject = host.data(sym::calculating_country);
    g_lookupEntry = reinterpret_cast<LookupFn>(host.function(sym::ets_table_lookup));
    Undo undo;
    HookInnermost(host, sym::ets_table_lookup.id,
                  reinterpret_cast<void*>(g_verifyOnly ? &SB_EtsLookupVerify : &SB_EtsLookup),
                  reinterpret_cast<void**>(&g_lookupNext), g_lookupChange, "hook_function_innermost ets_table_lookup refused");
    undo.add(g_lookupChange);
    HookInnermost(host, sym::country_modifiers_read.id,
                  reinterpret_cast<void*>(g_verifyOnly ? &SB_EtsModifiersVerify : &SB_EtsModifiers),
                  reinterpret_cast<void**>(&g_modifiersNext), g_modifiersChange,
                  "hook_function_innermost country_modifiers_read refused");
    undo.keep();
    InterlockedExchange(&EU4SB_EtsLookupStats.mode, g_verifyOnly ? 2 : 1);
    InterlockedExchange(&EU4SB_EtsLookupStats.initialized, 1);
    InterlockedExchange(&EU4SB_EtsModifiersStats.mode, g_verifyOnly ? 2 : 1);
    InterlockedExchange(&EU4SB_EtsModifiersStats.initialized, 1);
    if (g_verifyOnly) {
        HANDLE thread = CreateThread(nullptr, 0, WriterThread, nullptr, 0, nullptr);
        if (thread != nullptr) {
            SetThreadDescription(thread, L"bellows ets_lookup writer");
            CloseHandle(thread);
        }
    }
    Log(ANVIL_LOG_INFO, "ets_lookup: %s the per-thread slot lookup and the country-modifier read (innermost hooks)",
        g_verifyOnly ? "checking" : "answering");
    return true;
}

// The lab's in-process switch (lab_ab.cpp), "on" only: the module keeps nothing between calls, so there is nothing
// to flush. Off removes both hooks; on requests both together. The rest of each chain is written to a slot of the
// request's own and kept only once the group is in, so a thread still inside a detour never reads a refused value.
bool SwitchEtsLookup(anvil::Host& host, bool on) {
    if (!on) {
        g_lookupChange.reset();
        g_modifiersChange.reset();
        return true;
    }
    void* lookupNext = nullptr;
    void* modifiersNext = nullptr;
    host.group([&] {
        HookInnermost(host, sym::ets_table_lookup.id, reinterpret_cast<void*>(&SB_EtsLookup), &lookupNext,
                      g_lookupChange, "hook_function_innermost ets_table_lookup refused");
        HookInnermost(host, sym::country_modifiers_read.id, reinterpret_cast<void*>(&SB_EtsModifiers),
                      &modifiersNext, g_modifiersChange, "hook_function_innermost country_modifiers_read refused");
    });
    g_lookupNext = reinterpret_cast<LookupFn>(lookupNext);
    g_modifiersNext = reinterpret_cast<ModifiersFn>(modifiersNext);
    return true;
}

void ReportEtsLookup() {
    if (g_verifyOnly && g_dir != nullptr) WriteFile();
}

}  // namespace sb
