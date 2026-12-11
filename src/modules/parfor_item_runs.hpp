#pragma once

// The check of a parallel loop of the game (parfor_pool): every index runs exactly once.

#include <cstdint>
#include <memory>
#include <new>

namespace sb::parfor {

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

}  // namespace sb::parfor
