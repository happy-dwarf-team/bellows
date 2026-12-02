// modifier_reset_once (off by default): a country's modifier recalculation (0x327DC0) resets its modifier object
// twice, the second time in 0x93D130 before anything has touched it. The module leaves the second reset (a
// destructor that frees the object's heap blocks and a constructor that allocates and fills them again) out when
// nothing ran on this thread in between that resets the object; the reasoning is in modifier_reset_once_core.hpp.
//
// It redirects three calls: the constructor of the first reset in 0x327DC0 (to mark the object), and the destructor
// and constructor of the second reset in 0x93D130. The game's reset runs whenever the mark is not this object's.
//
// "verify" keeps every reset the game's and compares, at every second reset it could leave out, the object and its
// value array with a copy taken right after the first reset. "on" leaves the reset out and makes the same comparison
// for every 64th; after a difference it runs the game's reset for good. A background thread writes the counters every
// 5 s to modifier_reset_once.tsv in the data directory.
#include "modifier_reset_once_core.hpp"
#include "../file_write.hpp"
#include "modules.hpp"

#include <sstream>
#include <string>

extern "C" {
// requests = second resets reached, hits = second resets left out, skips = second resets that ran because another
// reset came in between, verifications = comparisons with the copy, mismatches = comparisons that differed,
// cacheDisabled = 1 after a difference in "on", mode = 1 on / 2 verify.
__declspec(dllexport) sb::Stats EU4SB_ModifierResetOnceStats = SB_STATS_INIT;
}

namespace {

using sb::reset_once::Snapshot;
using sb::reset_once::Tracker;

anvil::FunctionHook<void*(void*, const void*)> g_firstSite;
anvil::FunctionHook<void(void*)> g_destroySite;
anvil::FunctionHook<void*(void*, const void*)> g_constructSite;
void* (*g_firstConstruct)(void*, const void*) = nullptr;
void (*g_destroy)(void*) = nullptr;
void* (*g_construct)(void*, const void*) = nullptr;
bool g_verifyOnly = false;
volatile LONG64 g_checkSequence = 0;
std::wstring* g_dir = nullptr;
constexpr DWORD kWriteEveryMs = 5000;
constexpr LONG64 kCheckEvery = 64;

thread_local Tracker t_tracker;
thread_local Snapshot* t_snapshot = nullptr;  // allocated on the first check of the thread
thread_local const void* t_checked = nullptr;  // the object whose copy t_snapshot holds

void* FirstConstructDetour(void* object, const void* country) {
    void* result = g_firstConstruct(object, country);
    sb::reset_once::FirstResetDone(t_tracker, object);
    t_checked = nullptr;
    if (EU4SB_ModifierResetOnceStats.cacheDisabled == 0 &&
        (g_verifyOnly || (InterlockedIncrement64(&g_checkSequence) % kCheckEvery) == 0)) {
        try {
            if (t_snapshot == nullptr) t_snapshot = new Snapshot();
            t_snapshot->Take(object);
            t_checked = object;
        } catch (...) {
        }
    }
    return result;
}

void DestroyDetour(void* object) {
    InterlockedIncrement64(&EU4SB_ModifierResetOnceStats.requests);
    const bool fresh = sb::reset_once::Claim(t_tracker, object);
    const bool checked = t_checked == object;
    t_checked = nullptr;
    if (!fresh) {
        InterlockedIncrement64(&EU4SB_ModifierResetOnceStats.skips);
        g_destroy(object);
        return;
    }
    if (EU4SB_ModifierResetOnceStats.cacheDisabled != 0) {
        g_destroy(object);
        return;
    }
    if (checked) {
        InterlockedIncrement64(&EU4SB_ModifierResetOnceStats.verifications);
        if (!t_snapshot->Same(object)) {
            InterlockedIncrement64(&EU4SB_ModifierResetOnceStats.mismatches);
            if (!g_verifyOnly && InterlockedExchange(&EU4SB_ModifierResetOnceStats.cacheDisabled, 1) == 0)
                sb::Log(ANVIL_LOG_WARNING,
                        "modifier_reset_once: a modifier object changed between its resets; back to the game's reset");
            g_destroy(object);
            return;
        }
    }
    if (g_verifyOnly) {
        g_destroy(object);
        return;
    }
    InterlockedIncrement64(&EU4SB_ModifierResetOnceStats.hits);
    t_tracker.skipConstruct = true;
}

void* ConstructDetour(void* object, const void* country) {
    if (t_tracker.skipConstruct) {
        t_tracker.skipConstruct = false;
        return object;
    }
    return g_construct(object, country);
}

void WriteFile() {
    const sb::Stats& s = EU4SB_ModifierResetOnceStats;
    try {
        std::ostringstream out;
        out << "mode\tsecond_resets\tleft_out\tran_after_another_reset\tverifications\tmismatches\tdisabled\n"
            << (g_verifyOnly ? "verify" : "on") << "\t" << s.requests << "\t" << s.hits << "\t" << s.skips << "\t"
            << s.verifications << "\t" << s.mismatches << "\t" << s.cacheDisabled << "\n";
        sb::ReplaceFileWith(*g_dir + L"\\modifier_reset_once.tsv", out.str());
    } catch (...) {
    }
}

DWORD WINAPI WriterThread(void*) {
    LONG64 written = -1;
    for (;;) {
        Sleep(kWriteEveryMs);
        if (EU4SB_ModifierResetOnceStats.requests != written) {
            written = EU4SB_ModifierResetOnceStats.requests;
            WriteFile();
        }
    }
}

}  // namespace

namespace sb {

bool InstallModifierResetOnce(anvil::Host& host, Mode mode) {
    if (mode == Mode::Off) return false;
    g_verifyOnly = mode == Mode::Verify;
    try {
        g_dir = new std::wstring(host.data_dir().wstring());
    } catch (...) {
        return false;
    }
    Undo undo;
    host.redirect(g_destroySite, sym::modifier_second_reset_destroy_call, &DestroyDetour);
    undo.add(g_destroySite);
    g_destroy = g_destroySite.next_pointer();
    host.redirect(g_constructSite, sym::modifier_second_reset_construct_call, &ConstructDetour);
    undo.add(g_constructSite);
    g_construct = g_constructSite.next_pointer();
    // Last: until it is in place no object is marked, so every second reset stays the game's.
    host.redirect(g_firstSite, sym::modifier_first_reset_call, &FirstConstructDetour);
    undo.add(g_firstSite);
    g_firstConstruct = g_firstSite.next_pointer();
    undo.keep();
    InterlockedExchange(&EU4SB_ModifierResetOnceStats.mode, g_verifyOnly ? 2 : 1);
    InterlockedExchange(&EU4SB_ModifierResetOnceStats.initialized, 1);
    HANDLE thread = CreateThread(nullptr, 0, WriterThread, nullptr, 0, nullptr);
    if (thread != nullptr) {
        SetThreadDescription(thread, L"bellows modifier_reset_once writer");
        CloseHandle(thread);
    }
    Log(ANVIL_LOG_INFO, "modifier_reset_once: %s the second reset of a country's modifier object",
        g_verifyOnly ? "verifying" : "leaving out");
    return true;
}

}  // namespace sb
