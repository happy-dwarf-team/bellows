#pragma once

// The lab's in-process A/B switch (lab_ab.cpp), as plain data so a test can feed it days.
//
// BELLOWS_LAB_AB=<module>:<block days>:<phase> turns one module off and on again inside one game process, by blocks of
// game days, so one process measures both arms. Phase 0 starts with the module on (as installed), phase 1 with it
// off; a batch alternates the phase between processes, so each block of days is measured in both arms across a pair.
// A day on which the switch happened is a switch day: the lab leaves it out of both arms' sums.

#include <cstdint>
#include <cstdlib>
#include <string>
#include <string_view>

namespace sb::lab_ab {

inline constexpr int kMaxBlockDays = 365;

struct Spec {
    std::string module;  // a name of lab_ab.cpp's table, or empty when the variable is unset
    int block = 0;       // days per block, 1..kMaxBlockDays
    int phase = 0;       // 0: the first block on, 1: off
    std::string error;   // why the value was refused; empty when it was accepted (or unset)
};

inline bool ParseInt(std::string_view text, int lo, int hi, int* out) noexcept {
    if (text.empty() || text.size() > 4) return false;
    int value = 0;
    for (char c : text) {
        if (c < '0' || c > '9') return false;
        value = value * 10 + (c - '0');
    }
    if (value < lo || value > hi) return false;
    *out = value;
    return true;
}

// The value of BELLOWS_LAB_AB: empty means unset (no switch, no error).
inline Spec ParseSpec(std::string_view text) {
    Spec spec;
    if (text.empty()) return spec;
    const std::size_t a = text.find(':');
    const std::size_t b = a == std::string_view::npos ? a : text.find(':', a + 1);
    if (a == std::string_view::npos || b == std::string_view::npos || text.find(':', b + 1) != std::string_view::npos) {
        spec.error = "write <module>:<block days>:<phase>, e.g. parfor_pool:5:0";
        return spec;
    }
    const std::string_view name = text.substr(0, a);
    if (name.empty() || name.size() > 40) {
        spec.error = "no module name";
        return spec;
    }
    for (char c : name) {
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) {
            spec.error = "a module name has lower-case letters, digits and '_' only";
            return spec;
        }
    }
    if (!ParseInt(text.substr(a + 1, b - a - 1), 1, kMaxBlockDays, &spec.block)) {
        spec.error = "the block is 1 to 365 days";
        return spec;
    }
    if (!ParseInt(text.substr(b + 1), 0, 1, &spec.phase)) {
        spec.error = "the phase is 0 (first block on) or 1 (first block off)";
        return spec;
    }
    spec.module = std::string(name);
    return spec;
}

// Whether the module runs on the day `index` days after the first day of the session the switch saw (0 = that day).
inline bool ArmOn(std::int64_t index, int block, int phase) noexcept {
    if (index < 0 || block <= 0) return true;
    return ((index / block) + phase) % 2 == 0;
}

// The schedule of one session: Day() says, for each day at its start, which arm it belongs to and whether the module
// has to change before it runs. Days come in order; a day already seen (a reload of an earlier date) or a jump back
// starts a new session count.
class Schedule {
public:
    Schedule(int block, int phase) noexcept : block_(block), phase_(phase) {}

    struct Step {
        bool on;      // the module runs on this day
        bool change;  // the module's state has to change before the day runs (a switch day)
        std::int64_t index;
    };

    // `day` is the day index of the entry date; `installed_on` the module's state now.
    Step Day(std::int64_t day, bool installed_on) noexcept {
        if (first_ < 0 || day < last_) first_ = day;
        last_ = day;
        const std::int64_t index = day - first_;
        const bool on = ArmOn(index, block_, phase_);
        return {on, on != installed_on, index};
    }

    void Reset() noexcept { first_ = last_ = -1; }

private:
    int block_;
    int phase_;
    std::int64_t first_ = -1;
    std::int64_t last_ = -1;
};

// "Y.M.D" of a day index (days since 1 January of year 0, 365-day years), as tick_profile_days.tsv writes dates.
inline std::string DateOf(std::int64_t day) {
    static constexpr int kMonths[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    const std::int64_t year = day >= 0 ? day / 365 : -((-day + 364) / 365);
    int rest = static_cast<int>(day - year * 365), month = 0;
    while (month < 11 && rest >= kMonths[month]) rest -= kMonths[month++];
    return std::to_string(year) + "." + std::to_string(month + 1) + "." + std::to_string(rest + 1);
}

}  // namespace sb::lab_ab
