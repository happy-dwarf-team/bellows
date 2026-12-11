// modifier_reset_once (off by default): a country's modifier recalculation (0x327DC0) resets its modifier object
// twice, the second time in 0x93D130 before anything has touched it. The module leaves the second reset (a
// destructor that frees the object's heap blocks and a constructor that allocates and fills them again) out when
// nothing ran on this thread in between that resets the object; the reasoning is in modifier_reset_once_core.hpp.
// It leaves the first reset out as well when the object already is as the constructor leaves it, compared field by
// field with one the constructor built: the state of a country that no longer exists, reset every month.
//
// It redirects four calls: the destructor and constructor of the first reset in 0x327DC0 (the second one marks the
// object), and those of the second reset in 0x93D130. The game's reset runs whenever the mark is not this object's.
//
// "verify" keeps every reset the game's and compares, at every second reset it could leave out, the object and its
// value array with a copy taken right after the first reset. "on" leaves the reset out and makes the same comparison
// for every 64th; after a difference it runs the game's reset for good. A first reset that could be left out is
// checked at the same rate against an object the game's constructor builds at that moment, and "verify" times the
// module's comparisons and the game's resets they could save. A background thread writes the counters every 5 s to
// modifier_reset_once.tsv in the data directory.
#include "modifier_reset_once_core.hpp"
#include "../file_write.hpp"
#include "modules.hpp"

#include <cstdlib>
#include <sstream>
#include <string>

extern "C" {
// requests = second resets reached, hits = second resets left out, skips = second resets that ran because another
// reset came in between, verifications = comparisons (with the copy, or of a fresh object with a built one),
// mismatches = those that differed,
// cacheDisabled = 1 after a difference in "on", mode = 1 on / 2 verify.
__declspec(dllexport) sb::Stats EU4SB_ModifierResetOnceStats = SB_STATS_INIT;
}

namespace {

namespace rip = sb::reset_in_place;
using sb::reset_once::Snapshot;
using sb::reset_once::Tracker;

anvil::FunctionHook<void(void*)> g_firstDestroySite;
anvil::FunctionHook<void*(void*, const void*)> g_firstSite;
anvil::FunctionHook<void(void*)> g_destroySite;
anvil::FunctionHook<void*(void*, const void*)> g_constructSite;
void (*g_firstDestroy)(void*) = nullptr;
void* (*g_firstConstruct)(void*, const void*) = nullptr;
// The game's own functions, for the pattern and the check's objects (another module may redirect the calls).
sym::Types::modifier_object_destroy::Pointer g_objectDestroy = nullptr;
sym::Types::modifier_object_construct::Pointer g_objectConstruct = nullptr;
volatile LONG64 g_firstResets = 0, g_fresh = 0, g_firstLeftOut = 0, g_freshWrong = 0;
volatile LONG64 g_compareTicks = 0, g_resetTicks = 0;  // "verify": the comparisons, and the resets of fresh objects
volatile LONG64 g_freshSequence = 0;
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
thread_local void* t_pattern = nullptr;       // an object the game's constructor built; never freed
thread_local void* t_scratch = nullptr;       // room for the check's object
thread_local const void* t_keep = nullptr;    // the object whose first reset is left out: the constructor is next
thread_local LONG64 t_resetStart = 0;         // "verify": when the destructor of a fresh object was called

void* Build(void* room, const void* country) {
    return g_objectConstruct(room, const_cast<void*>(country));
}

// The country's object is fresh, compared with the pattern.
bool Fresh(const void* object, const void* country) {
    if (rip::U32(static_cast<const std::uint8_t*>(object)) != 0) return false;
    if (t_pattern == nullptr) {
        void* room = std::malloc(rip::kObjectBytes);
        if (room == nullptr) return false;
        t_pattern = Build(room, country);
    }
    return sb::reset_once::Fresh(object, country, t_pattern);
}

// The fresh object against one the game's constructor builds now. True when there was no room to ask.
bool SameAsBuilt(const void* object, const void* country) {
    if (t_scratch == nullptr) t_scratch = std::malloc(rip::kObjectBytes);
    if (t_scratch == nullptr) return true;
    InterlockedIncrement64(&EU4SB_ModifierResetOnceStats.verifications);
    Build(t_scratch, country);
    const rip::Difference d = rip::Compare(object, t_scratch);
    g_objectDestroy(t_scratch);
    if (d.Same()) return true;
    InterlockedIncrement64(&g_freshWrong);
    InterlockedIncrement64(&EU4SB_ModifierResetOnceStats.mismatches);
    sb::Log(ANVIL_LOG_WARNING, "modifier_reset_once: a fresh modifier object differs from a built one at 0x%X+0x%X%s",
            d.at, d.field, g_verifyOnly ? "" : "; back to the game's reset");
    if (!g_verifyOnly) InterlockedExchange(&EU4SB_ModifierResetOnceStats.cacheDisabled, 1);
    return false;
}

void FirstDestroyDetour(void* object) {
    t_resetStart = 0;
    if (EU4SB_ModifierResetOnceStats.cacheDisabled != 0) {
        g_firstDestroy(object);
        return;
    }
    if (g_verifyOnly) InterlockedIncrement64(&g_firstResets);
    // 0x327F8A: the object is at country + 0x28C8, and the word before it is the constructor's argument.
    const void* country = rip::Ptr(static_cast<const std::uint8_t*>(object) - 8);
    const LONG64 start = g_verifyOnly ? sb::Ticks() : 0;
    const bool fresh = Fresh(object, country);
    if (g_verifyOnly) InterlockedExchangeAdd64(&g_compareTicks, sb::Ticks() - start);
    if (!fresh) {
        g_firstDestroy(object);
        return;
    }
    InterlockedIncrement64(&g_fresh);
    const bool check = g_verifyOnly || InterlockedIncrement64(&g_freshSequence) % kCheckEvery == 0;
    if (check && !SameAsBuilt(object, country)) {
        g_firstDestroy(object);
        return;
    }
    if (g_verifyOnly) {
        t_resetStart = sb::Ticks();
        g_firstDestroy(object);
        return;
    }
    InterlockedIncrement64(&g_firstLeftOut);
    t_keep = object;
}

void* FirstConstructDetour(void* object, const void* country) {
    void* result = object;
    if (t_keep == object) {
        t_keep = nullptr;  // the first reset is left out: the object is as this call would leave it
    } else {
        result = g_firstConstruct(object, country);
        if (t_resetStart != 0) InterlockedExchangeAdd64(&g_resetTicks, sb::Ticks() - t_resetStart);
        t_resetStart = 0;
    }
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
        const double ms = sb::TicksToMs(1);
        out << "mode\tsecond_resets\tleft_out\tran_after_another_reset\tverifications\tmismatches\tdisabled\t"
               "first_resets\tfirst_fresh\tfirst_left_out\tfresh_wrong\tcompare_ms\tfresh_reset_ms\n"
            << (g_verifyOnly ? "verify" : "on") << "\t" << s.requests << "\t" << s.hits << "\t" << s.skips << "\t"
            << s.verifications << "\t" << s.mismatches << "\t" << s.cacheDisabled << "\t" << g_firstResets << "\t"
            << g_fresh << "\t" << g_firstLeftOut << "\t" << g_freshWrong << "\t"
            << static_cast<double>(g_compareTicks) * ms << "\t" << static_cast<double>(g_resetTicks) * ms << "\n";
        sb::ReplaceFileWith(*g_dir + L"\\modifier_reset_once.tsv", out.str());
    } catch (...) {
    }
}

void Request(anvil::Host& host) {
    host.redirect(g_destroySite, sym::modifier_second_reset_destroy_call, &DestroyDetour);
    g_destroy = g_destroySite.next_pointer();
    host.redirect(g_constructSite, sym::modifier_second_reset_construct_call, &ConstructDetour);
    g_construct = g_constructSite.next_pointer();
    // The next two last: until the first is in place no object is marked, so every second reset stays the game's, and
    // until the second is, no first reset is left out.
    host.redirect(g_firstSite, sym::modifier_first_reset_call, &FirstConstructDetour);
    g_firstConstruct = g_firstSite.next_pointer();
    host.redirect(g_firstDestroySite, sym::modifier_first_reset_destroy_call, &FirstDestroyDetour);
    g_firstDestroy = g_firstDestroySite.next_pointer();
}

DWORD WINAPI WriterThread(void*) {
    LONG64 written = -1;
    for (;;) {
        Sleep(kWriteEveryMs);
        const LONG64 now = EU4SB_ModifierResetOnceStats.requests + g_fresh;
        if (now != written) {
            written = now;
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
    g_objectDestroy = host.function(sym::modifier_object_destroy);
    g_objectConstruct = host.function(sym::modifier_object_construct);
    Undo undo;
    undo.add(g_destroySite);
    undo.add(g_constructSite);
    undo.add(g_firstSite);
    undo.add(g_firstDestroySite);
    Request(host);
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

// The lab's in-process switch (lab_ab.cpp), "on" only. What outlives a recalculation is the thread's mark, which every
// first reset sets again before a second one can read it, and the pattern, which the game does not touch: nothing to
// forget. The first reset's destructor goes first, so no object's reset is left half out.
bool SwitchModifierResetOnce(anvil::Host& host, bool on) {
    if (!on) {
        g_firstDestroySite.remove();
        g_firstSite.remove();
        g_destroySite.remove();
        g_constructSite.remove();
        return true;
    }
    Request(host);
    return true;
}

// The same for the first reset alone: with it off, every first reset is the game's and the second ones stay left out.
bool SwitchModifierResetFresh(anvil::Host& host, bool on) {
    if (!on) {
        g_firstDestroySite.remove();
        return true;
    }
    host.redirect(g_firstDestroySite, sym::modifier_first_reset_destroy_call, &FirstDestroyDetour);
    g_firstDestroy = g_firstDestroySite.next_pointer();
    return true;
}

}  // namespace sb
