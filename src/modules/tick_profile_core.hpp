#pragma once

// tick_profile counters (lab docs/simulation-profile.md): the daily tick (0x758430) cut into
// segments at the calls of 0x769EA0, the "draw a frame if enough time passed" check the game
// makes about 40 times between the stages of the daily, monthly and yearly tick. A segment is
// named by the return addresses (RVAs) of the checkpoints at its two ends; time spent inside
// 0x769EA0 itself (the frames it draws) is counted per checkpoint and left out of the segments.
// Plain data, no Windows calls: the module feeds it ticks and RVAs, a test feeds it numbers.

#include "day_kind.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <map>
#include <ostream>
#include <string>
#include <utility>
#include <vector>

namespace sb {

struct TickSpan {
    std::int64_t calls = 0;
    std::int64_t total = 0;  // ticks
    std::int64_t max = 0;

    void Add(std::int64_t ticks) {
        ++calls;
        total += ticks;
        max = std::max(max, ticks);
    }
};

struct TickDay {
    std::int32_t day = 0;          // days since 1 January of year 0 (365-day years)
    std::int64_t total = 0;        // ticks from entering to leaving 0x758430
    std::int64_t frames = 0;       // ticks inside 0x769EA0 during the day
    std::int32_t checkpoints = 0;  // calls of 0x769EA0 during the day
    std::int32_t after = 0;        // the date on leaving 0x758430 (day + 1 when the call ran one day)
};

// One call of the AI pool job 0x77D8A0 (parallel_for over the per-country AI updates 0xB0FA0).
struct TickJob {
    std::int32_t day = 0;
    std::int64_t wall = 0;         // ticks inside 0x77D8A0 on the main thread
    std::int32_t items = 0;        // 0xB0FA0 calls inside it
    std::int64_t sum = 0;          // ticks of all items
    std::int64_t max_item = 0;     // the longest item
    std::int32_t threads = 0;      // threads that ran at least one item
    std::int64_t main_busy = 0;    // item ticks on the main thread
    std::int64_t max_busy = 0;     // item ticks of the busiest thread
};

class TickProfile {
public:
    static constexpr std::uint32_t kDayStart = 0;           // segment end: entering 0x758430
    static constexpr std::uint32_t kDayEnd = 0xFFFFFFFFu;  // segment end: leaving 0x758430

    void DayStart(std::int32_t day, std::int64_t now) {
        in_day_ = true;
        first_of_month_ = DayOfMonth(day) == 1;
        current_ = TickDay{day, 0, 0, 0, day};
        day_start_ = now;
        last_site_ = kDayStart;
        last_time_ = now;
    }

    // Entering 0x769EA0 from `site`; `now` is before the original runs.
    void CheckpointEnter(std::uint32_t site, std::int64_t now) {
        if (!in_day_) return;
        AddSegment({last_site_, site}, now - last_time_);
        ++current_.checkpoints;
    }

    // Leaving 0x769EA0 that was entered from `site` at `entered`.
    void CheckpointLeave(std::uint32_t site, std::int64_t entered, std::int64_t now) {
        frames_[site].Add(now - entered);
        if (!in_day_) return;
        current_.frames += now - entered;
        last_site_ = site;
        last_time_ = now;
    }

    // `after`: the date on leaving the call (the "after" convention of day_kind.hpp).
    void DayEnd(std::int64_t now, std::int32_t after) {
        if (!in_day_) return;
        current_.after = after;
        AddSegment({last_site_, kDayEnd}, now - last_time_);
        current_.total = now - day_start_;
        days_.push_back(current_);
        in_day_ = false;
    }

    std::size_t days() const { return days_.size(); }

    // Each job is stamped with the day being run (or the last one when outside a day).
    void AddJob(TickJob job) {
        job.day = current_.day;
        jobs_.push_back(job);
    }

    std::size_t jobs() const { return jobs_.size(); }

    // Per job: the wall time, the items, and the lower bound any order of the same items on the
    // same threads could reach: max(longest item, sum / threads).
    void WriteJobs(std::ostream& out, double ms_per_tick) const {
        out << "date\twall_ms\titems\tsum_ms\tmax_item_ms\tthreads\tmain_busy_ms\tmax_busy_ms\tbound_ms\n";
        for (const auto& j : jobs_) {
            const double bound = static_cast<double>(std::max(j.max_item, j.threads > 0 ? j.sum / j.threads : j.sum));
            out << Date(j.day) << "\t" << j.wall * ms_per_tick << "\t" << j.items << "\t" << j.sum * ms_per_tick
                << "\t" << j.max_item * ms_per_tick << "\t" << j.threads << "\t" << j.main_busy * ms_per_tick << "\t"
                << j.max_busy * ms_per_tick << "\t" << bound * ms_per_tick << "\n";
        }
    }

    // All days, or (first_of_month) only the days whose row is dated the 1st of a month. The day row
    // carries the date on entering 0x758430, before the date moves on, so the monthly tick is in the
    // row of a month's last day and the 1st is the day after it.
    void WriteSegments(std::ostream& out, double ms_per_tick, bool first_of_month = false) const {
        out << "from\tto\tcalls\ttotal_ms\tmax_ms\n";
        for (const auto& [key, span] : first_of_month ? segments_first_ : segments_) {
            out << Site(key.first) << "\t" << Site(key.second) << "\t" << span.calls << "\t"
                << span.total * ms_per_tick << "\t" << span.max * ms_per_tick << "\n";
        }
    }

    void WriteFrames(std::ostream& out, double ms_per_tick) const {
        out << "site\tcalls\ttotal_ms\tmax_ms\n";
        for (const auto& [site, span] : frames_) {
            out << Site(site) << "\t" << span.calls << "\t" << span.total * ms_per_tick << "\t"
                << span.max * ms_per_tick << "\n";
        }
    }

    void WriteDays(std::ostream& out, double ms_per_tick) const {
        out << "date\ttotal_ms\tframes_ms\tcheckpoints\n";
        for (const auto& d : days_) {
            out << Date(d.day) << "\t" << d.total * ms_per_tick << "\t" << d.frames * ms_per_tick << "\t"
                << d.checkpoints << "\n";
        }
    }

    // Per day class, in both conventions (day_kind.hpp): the entry date's class and the after date's. tick_ms is
    // total - frames, the time of the day's own work. Days whose call did not move the date by exactly one day
    // are counted in `odd_days` and still classed by their dates.
    void WriteClasses(std::ostream& out, double ms_per_tick) const {
        out << "convention\tclass\tdays\ttotal_ms\tframes_ms\ttick_ms\tmean_tick_ms\tmedian_tick_ms\tmax_tick_ms\n";
        int odd = 0;
        for (const auto& d : days_) odd += d.after != d.day + 1;
        for (int convention = 0; convention < 2; ++convention) {
            for (int c = 0; c < kDayClasses; ++c) {
                std::vector<std::int64_t> ticks;
                std::int64_t total = 0, frames = 0;
                for (const auto& d : days_) {
                    if (ClassOfDay(convention == 0 ? d.day : d.after) != c) continue;
                    ticks.push_back(d.total - d.frames);
                    total += d.total;
                    frames += d.frames;
                }
                if (ticks.empty()) continue;
                std::sort(ticks.begin(), ticks.end());
                const std::size_t n = ticks.size();
                const double median = n % 2 ? static_cast<double>(ticks[n / 2])
                                            : (static_cast<double>(ticks[n / 2 - 1]) + static_cast<double>(ticks[n / 2])) / 2;
                out << (convention == 0 ? "entry" : "after") << "\t" << DayClassName(c) << "\t" << n << "\t"
                    << total * ms_per_tick << "\t" << frames * ms_per_tick << "\t" << (total - frames) * ms_per_tick
                    << "\t" << static_cast<double>(total - frames) / static_cast<double>(n) * ms_per_tick << "\t"
                    << median * ms_per_tick << "\t" << ticks.back() * ms_per_tick << "\n";
            }
        }
        out << "odd_days\t\t" << odd << "\t\t\t\t\t\t\n";
    }

    // 1..31 for a day index (EU4's calendar: 365-day years, no leap days).
    static int DayOfMonth(std::int32_t day) {
        static constexpr int kMonths[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
        int rest = day % 365;
        int month = 0;
        while (month < 11 && rest >= kMonths[month]) rest -= kMonths[month++];
        return rest + 1;
    }

    // "1720.3.1" for a day index (EU4's calendar: 365-day years, no leap days).
    static std::string Date(std::int32_t day) {
        static constexpr int kMonths[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
        const int year = day / 365;
        int rest = day % 365;
        int month = 0;
        while (month < 11 && rest >= kMonths[month]) rest -= kMonths[month++];
        return std::to_string(year) + "." + std::to_string(month + 1) + "." + std::to_string(rest + 1);
    }

private:
    void AddSegment(const std::pair<std::uint32_t, std::uint32_t>& key, std::int64_t ticks) {
        segments_[key].Add(ticks);
        if (first_of_month_) segments_first_[key].Add(ticks);
    }

    static std::string Site(std::uint32_t site) {
        if (site == kDayStart) return "start";
        if (site == kDayEnd) return "end";
        char text[16];
        std::snprintf(text, sizeof text, "0x%X", site);
        return text;
    }

    bool in_day_ = false;
    bool first_of_month_ = false;
    TickDay current_;
    std::int64_t day_start_ = 0;
    std::uint32_t last_site_ = kDayStart;
    std::int64_t last_time_ = 0;
    std::map<std::pair<std::uint32_t, std::uint32_t>, TickSpan> segments_;
    std::map<std::pair<std::uint32_t, std::uint32_t>, TickSpan> segments_first_;  // days dated the 1st
    std::map<std::uint32_t, TickSpan> frames_;
    std::vector<TickDay> days_;
    std::vector<TickJob> jobs_;
};

}  // namespace sb
