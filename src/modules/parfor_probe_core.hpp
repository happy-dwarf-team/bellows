#pragma once

// parfor_probe (diagnostic): the parts that do not touch the game, so that tests/test_parfor_probe.cpp can run them.
//
// One record per parallel loop (a start 0x1798A0 and its caller's wait 0x179E90), summed per call site and day
// kind. Times are QPC ticks. The loop's wall time is dispatch (the start) + wait (the caller's wait, in which the
// caller also runs items). From the items' own times the probe splits the wait into the caller's items and the
// rest, and finds the time the caller spent after the last item had finished: the final spin.

#include <algorithm>
#include <cstdint>

namespace sb::parfor {

// One loop, as the detours saw it.
struct CallRecord {
    std::int32_t items = 0;       // the count passed to the start
    std::int32_t tasks = 0;       // the tasks the start queued (the work data's task count)
    bool timedItems = false;      // the items ran through the probe's wrapper (behaviour 2, no end function)
    std::int64_t startBegin = 0;  // the start's entry
    std::int64_t startEnd = 0;    // its return
    std::int64_t waitBegin = 0;   // the wait's entry (0: no wait seen)
    std::int64_t waitEnd = 0;     // its return
    // From the wrapper (timedItems only):
    std::int32_t itemsCaller = 0;           // items the calling thread ran
    std::int32_t itemsOthers = 0;           // items the tasks ran
    std::int64_t workCaller = 0;            // their times
    std::int64_t workOthers = 0;
    std::int64_t firstOtherBegin = 0;       // the first item a task started (0: none)
    std::int64_t lastEnd = 0;               // the end of the last item to finish (0: none)
};

// Log2 classes of the item count: 0, 1, 2-3, 4-7, ... up to 32768 and more.
constexpr int kSizeClasses = 17;
inline int SizeClass(std::int32_t items) noexcept {
    if (items <= 0) return 0;
    int c = 1;
    while (c < kSizeClasses - 1 && (static_cast<std::int64_t>(items) >> c) != 0) ++c;
    return c;
}
// The smallest count of a class.
inline std::int64_t SizeClassFrom(int c) noexcept { return c == 0 ? 0 : std::int64_t{1} << (c - 1); }

// The sums of one key (call site and day kind).
struct Sums {
    std::int64_t calls = 0;
    std::int64_t items = 0;
    std::int64_t tasks = 0;
    std::int64_t dispatch = 0;       // the starts
    std::int64_t wait = 0;           // the waits
    std::int64_t waited = 0;         // calls with a wait seen
    std::int64_t timed = 0;          // calls with timed items
    std::int64_t itemsCaller = 0, itemsOthers = 0;
    std::int64_t workCaller = 0, workOthers = 0;
    std::int64_t spin = 0;           // the wait after the last item had finished
    std::int64_t wake = 0;           // the start's entry to the first item of a task, over `woken` calls
    std::int64_t woken = 0;
    std::int64_t idleTasks = 0;      // timed calls in which no task ran an item
    std::int64_t slower = 0;         // timed calls whose wall time exceeded all their items' time together
    std::int64_t maxItems = 0;

    void Add(const CallRecord& r) noexcept {
        ++calls;
        items += r.items;
        tasks += r.tasks;
        dispatch += r.startEnd - r.startBegin;
        maxItems = std::max<std::int64_t>(maxItems, r.items);
        if (r.waitBegin != 0) {
            ++waited;
            wait += r.waitEnd - r.waitBegin;
        }
        if (!r.timedItems) return;
        ++timed;
        itemsCaller += r.itemsCaller;
        itemsOthers += r.itemsOthers;
        workCaller += r.workCaller;
        workOthers += r.workOthers;
        if (r.itemsOthers == 0) ++idleTasks;
        if (r.firstOtherBegin != 0) {
            ++woken;
            wake += r.firstOtherBegin - r.startBegin;
        }
        if (r.waitBegin != 0) {
            spin += FinalSpin(r);
            const std::int64_t wall = r.waitEnd - r.startBegin;
            if (wall > r.workCaller + r.workOthers) ++slower;
        }
    }

    // The caller's time in its wait after every item had finished (none ran: the whole wait).
    static std::int64_t FinalSpin(const CallRecord& r) noexcept {
        if (r.waitBegin == 0) return 0;
        const std::int64_t from = std::max(r.lastEnd, r.waitBegin);
        return std::max<std::int64_t>(0, r.waitEnd - from);
    }

    void Add(const Sums& s) noexcept {
        calls += s.calls;
        items += s.items;
        tasks += s.tasks;
        dispatch += s.dispatch;
        wait += s.wait;
        waited += s.waited;
        timed += s.timed;
        itemsCaller += s.itemsCaller;
        itemsOthers += s.itemsOthers;
        workCaller += s.workCaller;
        workOthers += s.workOthers;
        spin += s.spin;
        wake += s.wake;
        woken += s.woken;
        idleTasks += s.idleTasks;
        slower += s.slower;
        maxItems = std::max(maxItems, s.maxItems);
    }
};

// A key: the start's return address (an RVA in eu4.exe: the loop template's instance, one per loop body), the day
// kind and whether the caller is the thread that runs the daily tick (0) or another one (1, a loop inside an item).
inline std::uint64_t Key(std::uint32_t site, int kind, bool nested) noexcept {
    return (static_cast<std::uint64_t>(site) << 32) | (static_cast<std::uint64_t>(kind & 0xFF) << 8) |
           (nested ? 1u : 0u);
}
inline std::uint32_t SiteOf(std::uint64_t key) noexcept { return static_cast<std::uint32_t>(key >> 32); }
inline int KindOf(std::uint64_t key) noexcept { return static_cast<int>((key >> 8) & 0xFF); }
inline bool NestedOf(std::uint64_t key) noexcept { return (key & 1) != 0; }

// The minimum and maximum of a value shared between threads: a compare-and-swap loop over any 64-bit atomic
// `exchange(expected, desired) -> previous` operation (InterlockedCompareExchange64 in the module).
template <class Cas> void StoreMin(volatile std::int64_t* where, std::int64_t value, Cas&& cas) noexcept {
    std::int64_t seen = *where;
    while ((seen == 0 || value < seen)) {
        const std::int64_t previous = cas(where, value, seen);
        if (previous == seen) return;
        seen = previous;
    }
}
template <class Cas> void StoreMax(volatile std::int64_t* where, std::int64_t value, Cas&& cas) noexcept {
    std::int64_t seen = *where;
    while (value > seen) {
        const std::int64_t previous = cas(where, value, seen);
        if (previous == seen) return;
        seen = previous;
    }
}

}  // namespace sb::parfor
