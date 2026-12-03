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
// Pick() applies the game's own rule to the CPUs of the top efficiency class in the mask only, and keeps the game's
// CPU whenever every CPU in the mask is of one class: then the call is the game's, byte for byte.

#include <bit>
#include <cstdint>
#include <span>

namespace sb::main_affinity {

// One logical CPU of processor group 0, from GetSystemCpuSetInformation.
struct Cpu {
    std::uint8_t index = 0;            // its bit in an affinity mask
    std::uint8_t efficiencyClass = 0;  // higher = faster (performance cores on hybrid CPUs)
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
    std::uint64_t chosen = 0;     // the module's: the game's when the mask is of one class
    bool oneClass = true;         // every CPU of the mask has the same efficiency class
    std::uint64_t topMask = 0;    // the mask's CPUs of the top class
};

// The CPU for the main thread. `cpus` lists group 0's CPUs; a CPU of the mask that is not listed leaves the game's
// pick (the information is incomplete), as does an empty list.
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
    if (listed != processMask || top == low) return c;
    c.oneClass = false;
    for (const Cpu& cpu : cpus) {
        if (cpu.index < 64 && ((processMask >> cpu.index) & 1) != 0 && cpu.efficiencyClass == top) {
            c.topMask |= std::uint64_t{1} << cpu.index;
        }
    }
    // The game's rule over the top class; one CPU of it is taken as it is.
    const std::uint64_t pick = std::popcount(c.topMask) == 1 ? c.topMask : MiddleCpu(c.topMask);
    if (pick != 0) c.chosen = pick;
    return c;
}

}  // namespace sb::main_affinity
