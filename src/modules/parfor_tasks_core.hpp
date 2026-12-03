#pragma once

// parfor_tasks: the parts that do not touch the game, so that tests/test_parfor_tasks.cpp can run them.
//
// The game's parallel loop (start 0x1798A0, wait 0x179E90) queues the machine's threads - 1 tasks whatever the item
// count. The tasks and the waiting caller claim one index at a time (`lock xadd` on the next index) until the last;
// the wait ends once the finished count reaches the last index, and nothing waits for a task that found no index
// left. So with c items, at most c - 1 tasks can ever run one while the caller claims too: the others only cost
// their allocations and signals on the caller's thread and a wake-up on a worker. TaskCap keeps the first c - 1.
// Which thread runs which index already varies from run to run (a worker that wakes late finds the indices taken),
// and a pool with fewer tasks gives one of those schedules: the game's machines with fewer threads run exactly that.

#include <algorithm>
#include <cstdint>
#include <memory>
#include <new>

namespace sb::parfor_tasks {

// The tasks a behaviour 2 loop without an end function needs: none for 0 or 1 items, else the game's count but at
// most items - 1.
inline std::int32_t TaskCap(std::int32_t nativeTasks, std::int32_t items) noexcept {
    if (items <= 1) return 0;
    return std::min(nativeTasks, items - 1);
}

// The check: each index's runs, from any thread. Complete() when every index ran exactly once.
class ItemRuns {
public:
    explicit ItemRuns(std::int32_t count) : count_(count > 0 ? count : 0) {
        if (count_ != 0) runs_.reset(new (std::nothrow) volatile long[count_]());
    }
    bool ok() const noexcept { return count_ == 0 || runs_ != nullptr; }
    std::int32_t count() const noexcept { return count_; }

    // `index` is relative to the loop's first index. Returns false for an index outside the loop.
    template <class Increment> bool Ran(std::int32_t index, Increment&& increment) noexcept {
        if (index < 0 || index >= count_ || runs_ == nullptr) {
            outside_ = true;
            return false;
        }
        increment(&runs_[index]);
        return true;
    }

    struct Result {
        std::int32_t missing = 0;  // indices that never ran
        std::int32_t twice = 0;    // indices that ran more than once
        bool outside = false;      // an index outside the loop ran
        bool same() const noexcept { return missing == 0 && twice == 0 && !outside; }
    };
    Result Check() const noexcept {
        Result r;
        r.outside = outside_;
        for (std::int32_t i = 0; i < count_; ++i) {
            if (runs_[i] == 0) ++r.missing;
            if (runs_[i] > 1) ++r.twice;
        }
        return r;
    }

private:
    std::int32_t count_;
    std::unique_ptr<volatile long[]> runs_;
    bool outside_ = false;
};

}  // namespace sb::parfor_tasks
