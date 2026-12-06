#pragma once

// main_affinity: the parts that do not touch the game, so that tests/test_main_affinity.cpp can run them.
//
// At the start of its main loop the game pins its main thread to one CPU of the process mask: with n CPUs in the
// mask (n >= 2), the (n / 2 + 1)-th of them counted from CPU 0. The only SetThreadAffinityMask call in eu4.exe does
// it. On a symmetric CPU that is a CPU like any other. On a hybrid one Windows numbers the performance cores (and
// their second hardware threads) before the efficiency cores, so with the whole machine in the mask the pick lands
// in the middle of the list: on 8 performance and 16 efficiency cores (32 CPUs) it is CPU 16, the first efficiency
// core, which then runs the daily tick's serial part.
//
// Pick() narrows the mask in two steps and applies the game's own rule to what is left. First, when the mask's CPUs
// sit behind last-level caches of different sizes (an AMD part with one stacked-cache die: its CCD0 has 96 MB of L3,
// CCD1 32 MB), it keeps the CPUs of the largest cache; the cache comes first because such a part may give its
// higher-clocked small-cache die the higher efficiency class. Then it keeps the CPUs of the top efficiency class among
// those (performance cores on a hybrid CPU, whose cores share one cache). With the whole machine in the mask the game's
// pick lands on the second die (CPU 16 of 32), or on the first efficiency core; the module's on the first die, or a
// performance core. It keeps the game's CPU whenever that CPU is among the narrowed ones (a 6 + 8 core CPU's whole
// mask already gives a performance core), and whenever nothing narrows the mask: then the call is the game's, byte
// for byte. Equal caches (two dies of one size, or a single die) and unknown sizes never narrow it.
//
// ReadCpus() lists one processor group's CPUs with their classes and level-3 cache sizes, for the module and its test.

#include <windows.h>

#include <bit>
#include <cstdint>
#include <memory>
#include <new>
#include <span>
#include <vector>

namespace sb::main_affinity {

// One logical CPU of the process's processor group, from GetSystemCpuSetInformation.
struct Cpu {
    std::uint8_t index = 0;            // its bit in an affinity mask
    std::uint8_t efficiencyClass = 0;  // higher = faster (performance cores on hybrid CPUs)
    std::uint32_t cacheKb = 0;         // the size of its last-level cache in KB; 0 when not known
};

// The (n / 2 + 1)-th CPU of a mask of n >= 2 CPUs, as a mask; 0 for fewer CPUs.
inline std::uint64_t MiddleCpu(std::uint64_t mask) noexcept {
    const int n = std::popcount(mask);
    if (n <= 1) return 0;
    int k = n / 2 + 1;  // 1-based position among the mask's CPUs
    for (int c = 0; c < 64; ++c) {
        if (((mask >> c) & 1) != 0 && --k == 0) return std::uint64_t{1} << c;
    }
    return 0;
}

// The mask the game passes for a process mask, 0 when it pins nothing. It shifts a 32-bit 1 and sign-extends it,
// so for CPU 31 and above its mask is not that CPU's (no 1.37.5 player has 61 CPUs in one group).
inline std::uint64_t GameRule(std::uint64_t processMask) noexcept {
    const std::uint64_t middle = MiddleCpu(processMask);
    if (middle == 0) return 0;
    const int c = std::countr_zero(middle);
    return static_cast<std::uint64_t>(static_cast<std::int64_t>(static_cast<std::int32_t>(1u << (c & 31))));
}

struct Choice {
    std::uint64_t game = 0;       // the game's pick
    std::uint64_t chosen = 0;     // the module's: the game's when neither rule narrows the mask
    bool oneClass = true;         // every CPU of the mask has the same efficiency class
    std::uint64_t topMask = 0;    // the CPUs of the top class among those behind the largest cache
    bool largestCache = false;    // the mask's CPUs had caches of different sizes
    std::uint64_t cacheMask = 0;  // the CPUs the game's rule was applied to (largest cache, then top class)
};

// The CPUs of `mask` behind the largest last-level cache, or 0 when every CPU of it has the same known size (or a size
// is not known).
inline std::uint64_t LargestCache(std::uint64_t mask, std::span<const Cpu> cpus) noexcept {
    std::uint32_t big = 0, small = 0xFFFFFFFFu;
    for (const Cpu& cpu : cpus) {
        if (cpu.index >= 64 || ((mask >> cpu.index) & 1) == 0) continue;
        if (cpu.cacheKb == 0) return 0;
        if (cpu.cacheKb > big) big = cpu.cacheKb;
        if (cpu.cacheKb < small) small = cpu.cacheKb;
    }
    if (big == 0 || big == small) return 0;
    std::uint64_t out = 0;
    for (const Cpu& cpu : cpus) {
        if (cpu.index < 64 && ((mask >> cpu.index) & 1) != 0 && cpu.cacheKb == big) out |= std::uint64_t{1} << cpu.index;
    }
    return out;
}

// The CPU for the main thread. `cpus` lists the process group's CPUs; a CPU of the mask that is not listed leaves the
// game's pick (the information is incomplete), as does an empty list.
inline Choice Pick(std::uint64_t processMask, std::span<const Cpu> cpus) noexcept {
    Choice c;
    c.game = GameRule(processMask);
    c.chosen = c.game;
    if (c.game == 0 || cpus.empty()) return c;
    std::uint64_t listed = 0;
    int top = -1, low = 256;
    for (const Cpu& cpu : cpus) {
        if (cpu.index >= 64 || ((processMask >> cpu.index) & 1) == 0) continue;
        listed |= std::uint64_t{1} << cpu.index;
        if (cpu.efficiencyClass > top) top = cpu.efficiencyClass;
        if (cpu.efficiencyClass < low) low = cpu.efficiencyClass;
    }
    if (listed != processMask) return c;
    c.oneClass = top == low;
    // 1. The largest last-level cache, over the whole mask.
    std::uint64_t narrowed = processMask;
    if (const std::uint64_t largest = LargestCache(processMask, cpus); largest != 0) {
        c.largestCache = true;
        narrowed = largest;
    }
    // 2. The top efficiency class among those.
    int best = -1;
    for (const Cpu& cpu : cpus) {
        if (cpu.index < 64 && ((narrowed >> cpu.index) & 1) != 0 && cpu.efficiencyClass > best) best = cpu.efficiencyClass;
    }
    for (const Cpu& cpu : cpus) {
        if (cpu.index < 64 && ((narrowed >> cpu.index) & 1) != 0 && cpu.efficiencyClass == best) {
            c.topMask |= std::uint64_t{1} << cpu.index;
        }
    }
    c.cacheMask = c.topMask;
    if (c.cacheMask == processMask) return c;      // nothing narrowed: the game's call
    if ((c.game & ~c.cacheMask) == 0) return c;    // the game's CPU is already one of the narrowed CPUs
    // The game's rule over the narrowed CPUs; one CPU of them is taken as it is.
    const std::uint64_t pick = std::popcount(c.cacheMask) == 1 ? c.cacheMask : MiddleCpu(c.cacheMask);
    if (pick != 0) c.chosen = pick;
    return c;
}

// The size in KB of the level-3 cache of each listed CPU of `group` (0 for a CPU no level-3 cache names).
inline void ReadCaches(std::vector<Cpu>& cpus, WORD group) {
    DWORD length = 0;
    GetLogicalProcessorInformationEx(RelationCache, nullptr, &length);
    if (length == 0) return;
    std::unique_ptr<unsigned char[]> buffer(new (std::nothrow) unsigned char[length]);
    if (!buffer || !GetLogicalProcessorInformationEx(
                       RelationCache, reinterpret_cast<PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX>(buffer.get()), &length)) {
        return;
    }
    for (DWORD at = 0; at < length;) {
        const auto* info = reinterpret_cast<const SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*>(buffer.get() + at);
        if (info->Size == 0) break;
        if (info->Relationship == RelationCache && info->Cache.Level == 3 && info->Cache.GroupMask.Group == group) {
            const std::uint64_t shares = info->Cache.GroupMask.Mask;
            for (Cpu& cpu : cpus) {
                if (cpu.index < 64 && ((shares >> cpu.index) & 1) != 0) cpu.cacheKb = info->Cache.CacheSize / 1024;
            }
        }
        at += info->Size;
    }
}

// The logical CPUs of `group`, their efficiency classes and level-3 cache sizes; empty when Windows does not say.
inline std::vector<Cpu> ReadCpus(WORD group) {
    std::vector<Cpu> cpus;
    ULONG length = 0;
    GetSystemCpuSetInformation(nullptr, 0, &length, GetCurrentProcess(), 0);
    if (length == 0) return cpus;
    std::unique_ptr<unsigned char[]> buffer(new (std::nothrow) unsigned char[length]);
    if (!buffer || !GetSystemCpuSetInformation(reinterpret_cast<PSYSTEM_CPU_SET_INFORMATION>(buffer.get()), length,
                                               &length, GetCurrentProcess(), 0)) {
        return cpus;
    }
    for (ULONG at = 0; at < length;) {
        const auto* info = reinterpret_cast<const SYSTEM_CPU_SET_INFORMATION*>(buffer.get() + at);
        if (info->Size == 0) break;
        if (info->Type == CpuSetInformation && info->CpuSet.Group == group && info->CpuSet.LogicalProcessorIndex < 64) {
            cpus.push_back({info->CpuSet.LogicalProcessorIndex, info->CpuSet.EfficiencyClass, 0});
        }
        at += info->Size;
    }
    ReadCaches(cpus, group);
    return cpus;
}

// The processor group of the calling thread (the process's primary group for the main thread); 0 when unknown.
inline WORD CurrentGroup() noexcept {
    GROUP_AFFINITY affinity{};
    return GetThreadGroupAffinity(GetCurrentThread(), &affinity) ? affinity.Group : 0;
}

}  // namespace sb::main_affinity
