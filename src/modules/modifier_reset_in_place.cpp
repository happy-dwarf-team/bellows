// modifier_reset_in_place (off by default): a country's modifier recalculation (0x327DC0) resets the country's
// modifier object (country + 0x28C8) with the destructor 0x93AE10, which frees the object's heap blocks, and the
// constructor 0x939EF0, which allocates them again. The module leaves both calls out and resets the object in place
// instead: the object's own fields as the constructor writes them, the names and descriptive parts the recalculation
// copied into the sub-objects assigned back from an object the constructor built once per thread (the pattern, kept
// for the process's life) with the game's own assignments (0x8EA2D0, 0x329EE0), and each modifier sub-object emptied
// by the game's own function for that (0x8E6190); all three keep the heap blocks. modifier_reset_in_place_core.hpp
// has the layout and why the result reads as the constructor's.
//
// It redirects the destructor and constructor calls of both resets: the first in 0x327DC0 (0x327F8A, 0x327F96) and
// the second in 0x93D130 (0x93D150, 0x93D15B). modifier_reset_once redirects three of them too; its [[modules]] entry
// comes first in plugin.toml, and Anvil chains the redirects of one call in that order (the earliest outermost), so its
// redirects are the outer ones: when it leaves the second reset out, the calls never reach this module, and its mark
// after the first reset's constructor is set after this module's reset.
//
// "verify" resets in place, then builds an object with the game's constructor beside it, compares the two
// (modifier_reset_in_place_core.hpp Compare) and frees the built one; then it runs the game's destructor and
// constructor on the object, so the game goes on with the game's own reset. "on" resets in place and makes the same
// comparison for every 64th reset; after a difference it runs the game's reset on that object and on every later one.
// An object that holds modifiers of the country's subjects gets the game's reset in every mode, so that a plugin's hook
// on the destructor (Hamweard deletes those modifiers there, which the game leaks) runs for it.
// A background thread writes the counters every 5 s to modifier_reset_in_place.tsv in the data directory.
#include "modifier_reset_in_place_core.hpp"
#include "../file_write.hpp"
#include "modules.hpp"

#include <cstdlib>
#include <sstream>
#include <string>

extern "C" {
// requests = resets reached, hits = resets made in place, verifications = comparisons with a built object,
// mismatches = comparisons that differed, cacheDisabled = 1 after a difference in "on", mode = 1 on / 2 verify.
__declspec(dllexport) sb::Stats EU4SB_ModifierResetInPlaceStats = SB_STATS_INIT;
}

namespace {

namespace rip = sb::reset_in_place;

anvil::FunctionHook<void(void*)> g_firstDestroySite;
anvil::FunctionHook<void*(void*, const void*)> g_firstConstructSite;
anvil::FunctionHook<void(void*)> g_secondDestroySite;
anvil::FunctionHook<void*(void*, const void*)> g_secondConstructSite;
// The next link of each redirected call: the game's destructor and constructor unless another redirect sits
// further in.
void (*g_firstDestroy)(void*) = nullptr;
void* (*g_firstConstruct)(void*, const void*) = nullptr;
void (*g_secondDestroy)(void*) = nullptr;
void* (*g_secondConstruct)(void*, const void*) = nullptr;
void (*g_clear)(void*) = nullptr;                      // 0x8E6190
void* (*g_assign)(void*, const void*) = nullptr;       // 0x8EA2D0
void* (*g_assignStatic)(void*, const void*) = nullptr; // 0x329EE0
bool g_verifyOnly = false;
volatile LONG64 g_checkSequence = 0;
volatile LONG g_firstDifference = -1;  // the sub-object offset of the first difference, -1 for none
volatile LONG g_firstDifferenceField = 0;
volatile LONG64 g_withSubjects = 0;  // resets left to the game for the subjects' modifiers in the object
std::wstring* g_dir = nullptr;
constexpr DWORD kWriteEveryMs = 5000;
constexpr LONG64 kCheckEvery = 64;

thread_local const void* t_pending = nullptr;  // the object whose destructor call was left out on this thread
// Room for an object the game's constructor builds for a check, which the game's destructor frees again (the room is
// reused).
thread_local void* t_scratch = nullptr;
// An object the game's constructor built on this thread at its first reset: the names and descriptive parts a reset
// in place assigns back. Never freed (one object of 0x6DF8 bytes and its blocks per thread that resets).
thread_local void* t_pattern = nullptr;

bool Disabled() {
    return EU4SB_ModifierResetInPlaceStats.cacheDisabled != 0;
}

void DestroyCall(void* object, void (*next)(void*)) {
    InterlockedIncrement64(&EU4SB_ModifierResetInPlaceStats.requests);
    if (Disabled() || t_pending != nullptr) {
        next(object);
        return;
    }
    if (!rip::CanResetInPlace(object)) {
        InterlockedIncrement64(&g_withSubjects);
        next(object);
        return;
    }
    t_pending = object;
}

void* ConstructCall(void* object, const void* parent, void (*destroy)(void*),
                    void* (*construct)(void*, const void*)) {
    if (t_pending != object) return construct(object, parent);
    t_pending = nullptr;
    if (t_pattern == nullptr) {
        void* room = std::malloc(rip::kObjectBytes);
        if (room == nullptr) {
            destroy(object);
            return construct(object, parent);
        }
        construct(room, parent);
        t_pattern = room;
    }
    rip::ResetInPlace(object, parent, t_pattern, g_clear, g_assign, g_assignStatic);
    const bool check = g_verifyOnly || (InterlockedIncrement64(&g_checkSequence) % kCheckEvery) == 0;
    bool same = true;
    if (check) {
        if (t_scratch == nullptr) t_scratch = std::malloc(rip::kObjectBytes);
        if (t_scratch != nullptr) {
            InterlockedIncrement64(&EU4SB_ModifierResetInPlaceStats.verifications);
            construct(t_scratch, parent);
            const rip::Difference d = rip::Compare(object, t_scratch);
            destroy(t_scratch);
            if (!d.Same()) {
                same = false;
                InterlockedIncrement64(&EU4SB_ModifierResetInPlaceStats.mismatches);
                if (InterlockedCompareExchange(&g_firstDifference, static_cast<LONG>(d.at), -1) == -1)
                    InterlockedExchange(&g_firstDifferenceField, static_cast<LONG>(d.field));
            }
        }
    }
    if (g_verifyOnly || !same) {
        if (!same && !g_verifyOnly && InterlockedExchange(&EU4SB_ModifierResetInPlaceStats.cacheDisabled, 1) == 0)
            sb::Log(ANVIL_LOG_WARNING,
                    "modifier_reset_in_place: an object reset in place differs from a built one; back to the game's "
                    "reset");
        destroy(object);
        return construct(object, parent);
    }
    InterlockedIncrement64(&EU4SB_ModifierResetInPlaceStats.hits);
    return object;
}

void FirstDestroyDetour(void* object) {
    DestroyCall(object, g_firstDestroy);
}
void* FirstConstructDetour(void* object, const void* parent) {
    return ConstructCall(object, parent, g_firstDestroy, g_firstConstruct);
}
void SecondDestroyDetour(void* object) {
    DestroyCall(object, g_secondDestroy);
}
void* SecondConstructDetour(void* object, const void* parent) {
    return ConstructCall(object, parent, g_secondDestroy, g_secondConstruct);
}

void WriteFile() {
    const sb::Stats& s = EU4SB_ModifierResetInPlaceStats;
    try {
        std::ostringstream out;
        out << "mode\tresets\tin_place\tverifications\tmismatches\tdisabled\tfirst_difference\tfield\twith_subjects\n"
            << (g_verifyOnly ? "verify" : "on") << "\t" << s.requests << "\t" << s.hits << "\t" << s.verifications
            << "\t" << s.mismatches << "\t" << s.cacheDisabled << "\t";
        if (g_firstDifference < 0) {
            out << "-\t-";
        } else {
            out << "0x" << std::hex << std::uppercase << g_firstDifference << "\t0x" << g_firstDifferenceField
                << std::dec;
        }
        out << "\t" << g_withSubjects << "\n";
        sb::ReplaceFileWith(*g_dir + L"\\modifier_reset_in_place.tsv", out.str());
    } catch (...) {
    }
}

DWORD WINAPI WriterThread(void*) {
    LONG64 written = -1;
    for (;;) {
        Sleep(kWriteEveryMs);
        if (EU4SB_ModifierResetInPlaceStats.requests != written) {
            written = EU4SB_ModifierResetInPlaceStats.requests;
            WriteFile();
        }
    }
}

}  // namespace

namespace sb {

bool InstallModifierResetInPlace(anvil::Host& host, Mode mode) {
    if (mode == Mode::Off) return false;
    g_verifyOnly = mode == Mode::Verify;
    try {
        g_dir = new std::wstring(host.data_dir().wstring());
    } catch (...) {
        return false;
    }
    g_clear = host.function(sym::modifier_clear);
    g_assign = host.function(sym::modifier_assign);
    g_assignStatic = host.function(sym::modifier_static_assign);
    Undo undo;
    // Constructors first: until a destructor call is redirected no object is pending, so they pass every call on.
    host.redirect(g_firstConstructSite, sym::modifier_first_reset_call, &FirstConstructDetour);
    undo.add(g_firstConstructSite);
    g_firstConstruct = g_firstConstructSite.next_pointer();
    host.redirect(g_secondConstructSite, sym::modifier_second_reset_construct_call, &SecondConstructDetour);
    undo.add(g_secondConstructSite);
    g_secondConstruct = g_secondConstructSite.next_pointer();
    host.redirect(g_firstDestroySite, sym::modifier_first_reset_destroy_call, &FirstDestroyDetour);
    undo.add(g_firstDestroySite);
    g_firstDestroy = g_firstDestroySite.next_pointer();
    host.redirect(g_secondDestroySite, sym::modifier_second_reset_destroy_call, &SecondDestroyDetour);
    undo.add(g_secondDestroySite);
    g_secondDestroy = g_secondDestroySite.next_pointer();
    undo.keep();
    InterlockedExchange(&EU4SB_ModifierResetInPlaceStats.mode, g_verifyOnly ? 2 : 1);
    InterlockedExchange(&EU4SB_ModifierResetInPlaceStats.initialized, 1);
    HANDLE thread = CreateThread(nullptr, 0, WriterThread, nullptr, 0, nullptr);
    if (thread != nullptr) {
        SetThreadDescription(thread, L"bellows modifier_reset_in_place writer");
        CloseHandle(thread);
    }
    Log(ANVIL_LOG_INFO, "modifier_reset_in_place: %s country modifier objects in place",
        g_verifyOnly ? "verifying resets of" : "resetting");
    return true;
}

}  // namespace sb
