// main_affinity (off by default, on in the Default and mt3 profiles): on a hybrid CPU the main thread goes to a
// performance core, by the game's own rule.
//
// At the start of its main loop the game pins the main thread with eu4.exe's only call of SetThreadAffinityMask (the
// rule and why it lands on an efficiency core of an 8 + 16 core CPU are in main_affinity_core.hpp). The module
// replaces that import. The first call for the calling thread whose mask is the game's pick for the current process
// mask is the pin: the module reads the CPUs of the thread's processor group, their last-level cache sizes
// (GetLogicalProcessorInformationEx, level 3: an AMD part with one stacked-cache die) and efficiency classes
// (GetSystemCpuSetInformation), keeps the CPUs behind the largest cache and, among those, of the top class, and
// passes the CPU the game's rule picks among them when the game's own CPU is not one of them. When nothing narrows
// the mask (every symmetric CPU with one cache size, and the lab's masks of performance cores) or the game's CPU is
// already one of the narrowed CPUs, it passes the game's mask unchanged. Every other call goes through as it is.
//
// "verify" passes the game's mask always and only logs what "on" would choose. Thread placement changes no result.
#include "main_affinity_core.hpp"
#include "modules.hpp"

#include <vector>

extern "C" {
// requests = pins seen (one per start), hits = pins moved to another CPU, skips = pins kept, mode = 1 on / 2 verify.
__declspec(dllexport) sb::Stats EU4SB_MainAffinityStats = SB_STATS_INIT;
}

namespace {

namespace ma = sb::main_affinity;

anvil::FunctionHook<DWORD_PTR WINAPI(HANDLE, DWORD_PTR)> g_setHook;
DWORD_PTR(WINAPI* g_set)(HANDLE, DWORD_PTR) = nullptr;
bool g_verifyOnly = false;
volatile LONG g_pinned = 0;  // 1 after the pin: one per process, the game pins once

int CpuOf(std::uint64_t mask) noexcept { return mask == 0 ? -1 : std::countr_zero(mask); }

DWORD_PTR WINAPI SetDetour(HANDLE thread, DWORD_PTR mask) {
    const bool current = thread == GetCurrentThread() || GetThreadId(thread) == GetCurrentThreadId();
    DWORD_PTR process = 0, system = 0;
    if (!current || g_pinned != 0 || !GetProcessAffinityMask(GetCurrentProcess(), &process, &system) ||
        mask != ma::GameRule(process) || InterlockedExchange(&g_pinned, 1) != 0) {
        return g_set(thread, mask);
    }
    sb::Increment(&EU4SB_MainAffinityStats.requests);
    ma::Choice choice;
    try {
        const std::vector<ma::Cpu> cpus = ma::ReadCpus(ma::CurrentGroup());
        choice = ma::Pick(process, cpus);
    } catch (...) {
        choice.game = choice.chosen = mask;
    }
    const bool move = !g_verifyOnly && choice.chosen != mask;
    sb::Increment(move ? &EU4SB_MainAffinityStats.hits : &EU4SB_MainAffinityStats.skips);
    sb::Log(ANVIL_LOG_INFO,
            "main_affinity: process mask 0x%llX (%d CPUs), the game pins the main thread to CPU %d; %s; %s CPU %d",
            static_cast<unsigned long long>(process), std::popcount(static_cast<std::uint64_t>(process)),
            CpuOf(choice.game),
            choice.oneClass ? "one CPU class in the mask" : "more than one CPU class in the mask",
            g_verifyOnly ? "check: would use" : (move ? "using" : "keeping"), CpuOf(choice.chosen));
    if (!choice.oneClass) {
        sb::Log(ANVIL_LOG_INFO, "main_affinity: the top class's CPUs 0x%llX",
                static_cast<unsigned long long>(choice.topMask));
    }
    if (choice.largestCache) {
        sb::Log(ANVIL_LOG_INFO, "main_affinity: the CPUs behind the largest last-level cache 0x%llX",
                static_cast<unsigned long long>(choice.cacheMask));
    }
    return g_set(thread, move ? static_cast<DWORD_PTR>(choice.chosen) : mask);
}

}  // namespace

namespace sb {

bool InstallMainAffinity(anvil::Host& host, Mode mode) {
    if (mode == Mode::Off) return false;
    g_verifyOnly = mode == Mode::Verify;
    Undo undo;
    host.replace_import(g_setHook, "KERNEL32.dll", "SetThreadAffinityMask", &SetDetour);
    undo.add(g_setHook);
    g_set = g_setHook.next_pointer();
    undo.keep();
    InterlockedExchange(&EU4SB_MainAffinityStats.mode, g_verifyOnly ? 2 : 1);
    InterlockedExchange(&EU4SB_MainAffinityStats.initialized, 1);
    Log(ANVIL_LOG_INFO, "main_affinity: %s the main thread's CPU on masks with more than one CPU class or cache size",
        g_verifyOnly ? "checking" : "choosing");
    return true;
}

}  // namespace sb
