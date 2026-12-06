// main_affinity (main_affinity_core.hpp): the game's rule, and the module's choice on symmetric, hybrid and
// stacked-cache topologies. On every mask of one CPU class and one cache size the choice is the game's mask, unchanged,
// as it is whenever the game's CPU is already one of the narrowed CPUs.
#include "../src/modules/main_affinity_core.hpp"

#include <cassert>
#include <cstdio>
#include <initializer_list>
#include <utility>
#include <vector>

namespace ma = sb::main_affinity;

namespace {

// `performance` CPUs of class 1 (indices 0..), then `efficiency` CPUs of class 0, as Windows numbers Intel hybrids.
std::vector<ma::Cpu> Hybrid(int performance, int efficiency) {
    std::vector<ma::Cpu> cpus;
    for (int i = 0; i < performance + efficiency; ++i) {
        cpus.push_back({static_cast<std::uint8_t>(i), static_cast<std::uint8_t>(i < performance ? 1 : 0), 36 * 1024});
    }
    return cpus;
}

// Two dies of `perDie` CPUs each, one efficiency class: die 0's last-level cache `first` KB, die 1's `second` KB (an
// AMD part with a stacked-cache die is 96 MB and 32 MB).
std::vector<ma::Cpu> TwoDies(int perDie, std::uint32_t first, std::uint32_t second) {
    std::vector<ma::Cpu> cpus;
    for (int i = 0; i < 2 * perDie; ++i) {
        cpus.push_back({static_cast<std::uint8_t>(i), 0, i < perDie ? first : second});
    }
    return cpus;
}

std::uint64_t Range(int from, int to) {  // CPUs from..to
    std::uint64_t m = 0;
    for (int c = from; c <= to; ++c) m |= std::uint64_t{1} << c;
    return m;
}

// `classes` CPUs per efficiency class, top class first (indices 0..), each with `cacheKb` of last-level cache.
std::vector<ma::Cpu> Classes(std::initializer_list<std::pair<int, std::uint32_t>> classes) {
    std::vector<ma::Cpu> cpus;
    int cls = static_cast<int>(classes.size()) - 1, i = 0;
    for (const auto& [count, cacheKb] : classes) {
        for (int k = 0; k < count; ++k, ++i) cpus.push_back({static_cast<std::uint8_t>(i), static_cast<std::uint8_t>(cls), cacheKb});
        --cls;
    }
    return cpus;
}

}  // namespace

int main() {
    // The game's rule, as the lab saw it live: 0xFE -> CPU4, 0x1FF -> CPU4, 0xFFFF -> CPU8; one CPU: no pin.
    assert(ma::GameRule(0xFE) == 0x10 && ma::GameRule(0x1FF) == 0x10 && ma::GameRule(0xFFFF) == 0x100);
    assert(ma::GameRule(0x1) == 0 && ma::GameRule(0) == 0 && ma::GameRule(0x3) == 0x2);
    assert(ma::GameRule(Range(0, 31)) == (std::uint64_t{1} << 16));  // 32 CPUs: CPU 16
    // Its 32-bit shift: CPU 31 sign-extends, CPU 32 and above wrap.
    assert(ma::GameRule(Range(0, 61)) == 0xFFFFFFFF80000000ull);  // 62 CPUs: k = 32, CPU 31
    assert(ma::MiddleCpu(Range(0, 61)) == (std::uint64_t{1} << 31));

    // The lab: an i9-13900KF (8 performance cores with two threads each, CPUs 0-15, then 16 efficiency cores).
    const std::vector<ma::Cpu> lab = Hybrid(16, 16);
    for (const std::uint64_t mask : {0xFEull, 0x1FFull, 0xFFFFull, Range(1, 7), Range(0, 15), 0x10ull}) {
        const ma::Choice c = ma::Pick(mask, lab);
        assert(c.oneClass && c.chosen == c.game && c.game == ma::GameRule(mask));  // the game's call, unchanged
    }
    // The whole machine: the game picks CPU 16 (the first efficiency core), the module CPU 8 (a performance core),
    // the game's rule over CPUs 0-15.
    ma::Choice full = ma::Pick(Range(0, 31), lab);
    assert(full.game == (std::uint64_t{1} << 16) && !full.oneClass && full.topMask == Range(0, 15));
    assert(full.chosen == (std::uint64_t{1} << 8));
    // Efficiency cores only: one class, the game's pick.
    ma::Choice eOnly = ma::Pick(Range(16, 31), lab);
    assert(eOnly.oneClass && eOnly.chosen == eOnly.game);
    // One performance CPU and the efficiency cores: that CPU.
    ma::Choice oneP = ma::Pick(Range(15, 31), lab);
    assert(!oneP.oneClass && oneP.chosen == (std::uint64_t{1} << 15));

    // 6 performance (12 CPUs) + 8 efficiency: 20 CPUs, the game picks CPU 10, already a performance core: kept.
    ma::Choice i5 = ma::Pick(Range(0, 19), Hybrid(12, 8));
    assert(!i5.oneClass && i5.topMask == Range(0, 11));
    assert(i5.game == (std::uint64_t{1} << 10) && i5.chosen == i5.game);
    // 4 performance (8 CPUs) + 8 efficiency: 16 CPUs, the game CPU 8 (an efficiency core), the module CPU 4.
    ma::Choice i3 = ma::Pick(Range(0, 15), Hybrid(8, 8));
    assert(i3.game == (std::uint64_t{1} << 8) && i3.chosen == (std::uint64_t{1} << 4));
    // Symmetric 8 cores / 16 threads: one class, CPU 8 as the game.
    ma::Choice sym = ma::Pick(Range(0, 15), Hybrid(16, 0));
    assert(sym.oneClass && sym.chosen == (std::uint64_t{1} << 8) && sym.chosen == sym.game);

    // Two dies, the first with the larger cache (16 cores / 32 CPUs, 96 MB + 32 MB): the whole machine gives the game
    // CPU 16 (the second die), the module CPU 8 (the game's rule over the first die's 16 CPUs).
    const std::vector<ma::Cpu> stacked = TwoDies(16, 96 * 1024, 32 * 1024);
    ma::Choice big = ma::Pick(Range(0, 31), stacked);
    assert(big.oneClass && big.largestCache && big.cacheMask == Range(0, 15));
    assert(big.game == (std::uint64_t{1} << 16) && big.chosen == (std::uint64_t{1} << 8));
    // 12 cores / 24 CPUs: the game CPU 12 (the second die), the module CPU 6.
    ma::Choice big12 = ma::Pick(Range(0, 23), TwoDies(12, 96 * 1024, 32 * 1024));
    assert(big12.game == (std::uint64_t{1} << 12) && big12.chosen == (std::uint64_t{1} << 6));
    // The larger cache on the second die: the game's CPU 16 is already on it, so it is kept.
    ma::Choice second = ma::Pick(Range(0, 31), TwoDies(16, 32 * 1024, 96 * 1024));
    assert(second.largestCache && second.cacheMask == Range(16, 31) && second.chosen == second.game);
    // The cache comes before the class: a part whose higher-clocked small-cache die reports the higher class still
    // gets the large-cache die (the game's CPU 16 is on the small one; the module's CPU 8).
    std::vector<ma::Cpu> fastSmall = TwoDies(16, 96 * 1024, 32 * 1024);
    for (ma::Cpu& cpu : fastSmall) cpu.efficiencyClass = cpu.index >= 16 ? 1 : 0;
    ma::Choice x3d = ma::Pick(Range(0, 31), fastSmall);
    assert(!x3d.oneClass && x3d.largestCache && x3d.cacheMask == Range(0, 15));
    assert(x3d.chosen == (std::uint64_t{1} << 8));
    // A mask on one die only, or one die's CPU plus nothing else: unchanged.
    for (const std::uint64_t mask : {Range(0, 15), Range(16, 31), Range(1, 7), 0xFEull}) {
        const ma::Choice c = ma::Pick(mask, stacked);
        assert(!c.largestCache && c.chosen == c.game);
    }
    // Two dies of one size (no stacked cache): unchanged, as is an unknown size.
    ma::Choice equal = ma::Pick(Range(0, 31), TwoDies(16, 32 * 1024, 32 * 1024));
    assert(!equal.largestCache && equal.chosen == equal.game);
    ma::Choice unknown = ma::Pick(Range(0, 31), TwoDies(16, 96 * 1024, 0));
    assert(!unknown.largestCache && unknown.chosen == unknown.game);
    // A mask with one CPU of the large die and the small die: that CPU.
    ma::Choice one = ma::Pick(Range(15, 31), stacked);
    assert(one.largestCache && one.chosen == (std::uint64_t{1} << 15));
    // Three classes (performance, efficiency, low-power efficiency cores without a level-3 cache): an unknown size
    // narrows nothing, the top class decides. 6 + 8 + 2 cores (12 + 8 + 2 CPUs): the game's CPU 11 is a performance
    // thread and is kept; 4 + 8 + 2 cores (8 + 8 + 2 CPUs): the game CPU 9 (an efficiency core), the module CPU 4.
    ma::Choice lp = ma::Pick(Range(0, 21), Classes({{12, 24 * 1024}, {8, 24 * 1024}, {2, 0}}));
    assert(!lp.oneClass && !lp.largestCache && lp.topMask == Range(0, 11));
    assert(lp.game == (std::uint64_t{1} << 11) && lp.chosen == lp.game);
    ma::Choice lp2 = ma::Pick(Range(0, 17), Classes({{8, 24 * 1024}, {8, 24 * 1024}, {2, 0}}));
    assert(lp2.game == (std::uint64_t{1} << 9) && lp2.chosen == (std::uint64_t{1} << 4));
    // Hybrid with one cache: the lab's CPU has one cache, so the top class alone decides.
    ma::Choice hyb = ma::Pick(Range(0, 31), Hybrid(16, 16));
    assert(!hyb.largestCache && hyb.chosen == (std::uint64_t{1} << 8));

    // Incomplete information keeps the game's pick: no list, or a CPU of the mask that is not listed.
    assert(ma::Pick(Range(0, 31), {}).chosen == ma::GameRule(Range(0, 31)));
    assert(ma::Pick(Range(0, 31), Hybrid(16, 8)).chosen == ma::GameRule(Range(0, 31)));

    // This machine, for the record (no assertion: CI runs on other CPUs).
    const std::vector<ma::Cpu> here = ma::ReadCpus(ma::CurrentGroup());
    std::uint64_t all = 0;
    for (const ma::Cpu& cpu : here) all |= std::uint64_t{1} << cpu.index;
    for (const std::uint64_t mask : {0xFEull, Range(0, 15), all}) {
        const ma::Choice c = ma::Pick(mask, here);
        std::printf("this machine: mask 0x%llX: game CPU %d, chosen CPU %d (%s, %s)\n",
                    static_cast<unsigned long long>(mask), std::countr_zero(c.game), std::countr_zero(c.chosen),
                    c.oneClass ? "one class" : "more than one class",
                    c.largestCache ? "cache sizes differ" : "one cache size or unknown");
    }

    std::printf("main_affinity ok\n");
    return 0;
}
