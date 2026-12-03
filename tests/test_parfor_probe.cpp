// parfor_probe's sums (parfor_probe_core.hpp): size classes, keys, the final spin, the wake-up and the shared
// minimum and maximum under several threads.
#include "../src/modules/parfor_probe_core.hpp"

#include <windows.h>

#include <cassert>
#include <cstdio>
#include <thread>
#include <vector>

namespace pf = sb::parfor;

namespace {

std::int64_t Cas(volatile std::int64_t* where, std::int64_t desired, std::int64_t expected) noexcept {
    return InterlockedCompareExchange64(reinterpret_cast<volatile LONG64*>(where), desired, expected);
}

}  // namespace

int main() {
    // Size classes: 0, 1, 2-3, 4-7, ...; the last one holds every larger count.
    assert(pf::SizeClass(-1) == 0 && pf::SizeClass(0) == 0 && pf::SizeClass(1) == 1);
    assert(pf::SizeClass(2) == 2 && pf::SizeClass(3) == 2 && pf::SizeClass(4) == 3 && pf::SizeClass(7) == 3);
    assert(pf::SizeClass(1000) == 10 && pf::SizeClassFrom(10) == 512);
    assert(pf::SizeClass(1 << 20) == pf::kSizeClasses - 1);
    for (int c = 1; c < pf::kSizeClasses; ++c) assert(pf::SizeClass(static_cast<std::int32_t>(pf::SizeClassFrom(c))) == c);

    const std::uint64_t key = pf::Key(0x191F35, 9, true);
    assert(pf::SiteOf(key) == 0x191F35 && pf::KindOf(key) == 9 && pf::NestedOf(key));
    assert(!pf::NestedOf(pf::Key(0x191F35, 9, false)));

    // A loop: start 100..110, wait 110..200; the caller ran 3 items (60 ticks), the tasks 2 (50), the first from
    // 130, the last item ended at 170: 30 ticks of final spin; the wall time (100) is below the items' (110).
    pf::CallRecord r;
    r.items = 5;
    r.tasks = 6;
    r.timedItems = true;
    r.startBegin = 100;
    r.startEnd = 110;
    r.waitBegin = 110;
    r.waitEnd = 200;
    r.itemsCaller = 3;
    r.itemsOthers = 2;
    r.workCaller = 60;
    r.workOthers = 50;
    r.firstOtherBegin = 130;
    r.lastEnd = 170;
    assert(pf::Sums::FinalSpin(r) == 30);
    pf::Sums s;
    s.Add(r);
    assert(s.calls == 1 && s.items == 5 && s.tasks == 6 && s.dispatch == 10 && s.wait == 90 && s.waited == 1);
    assert(s.timed == 1 && s.spin == 30 && s.woken == 1 && s.wake == 30 && s.idleTasks == 0 && s.slower == 0);

    // Tasks never ran an item, and every item ended before the wait began: the whole wait is spin, and the
    // loop took longer than its items.
    pf::CallRecord idle = r;
    idle.itemsCaller = 5;
    idle.itemsOthers = 0;
    idle.workCaller = 20;
    idle.workOthers = 0;
    idle.firstOtherBegin = 0;
    idle.lastEnd = 105;
    assert(pf::Sums::FinalSpin(idle) == 90);
    s.Add(idle);
    assert(s.calls == 2 && s.idleTasks == 1 && s.woken == 1 && s.slower == 1 && s.spin == 120);

    // Without timed items only the start and the wait count; without a wait, no wait and no spin.
    pf::CallRecord plain;
    plain.items = 3;
    plain.startBegin = 0;
    plain.startEnd = 4;
    pf::Sums p;
    p.Add(plain);
    assert(p.calls == 1 && p.waited == 0 && p.timed == 0 && p.dispatch == 4 && p.spin == 0);
    s.Add(p);
    assert(s.calls == 3 && s.items == 13 && s.maxItems == 5);

    // The shared minimum and maximum from several threads.
    volatile std::int64_t lo = 0, hi = 0;
    std::vector<std::thread> threads;
    for (int t = 0; t < 8; ++t) {
        threads.emplace_back([&, t] {
            for (int i = 1; i <= 10000; ++i) {
                pf::StoreMin(&lo, 1000 + i * 8 + t, Cas);
                pf::StoreMax(&hi, 1000 + i * 8 + t, Cas);
            }
        });
    }
    for (auto& t : threads) t.join();
    assert(lo == 1008 && hi == 1000 + 10000 * 8 + 7);

    std::printf("parfor_probe ok\n");
    return 0;
}
