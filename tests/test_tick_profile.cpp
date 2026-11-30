// TickProfile (tick_profile counters): segments between checkpoints, frame time left out,
// day rows, checkpoints outside a day, dates, segments of the days dated the 1st of a month.
#include "../src/modules/tick_profile_core.hpp"

#include <cassert>
#include <cstdio>
#include <sstream>
#include <string>

namespace {

bool Has(const std::string& text, const std::string& line) { return text.find(line + "\n") != std::string::npos; }

}  // namespace

int main() {
    sb::TickProfile p;
    // A checkpoint outside a day: frame time counted, no segment, no day.
    p.CheckpointEnter(0x100, 0);
    p.CheckpointLeave(0x100, 0, 5);

    // Day 1720.1.1: start at 100, checkpoint A at 130 (frame until 150), B at 170 (no frame), end at 200.
    const std::int32_t day = 1720 * 365;
    p.DayStart(day, 100);
    p.CheckpointEnter(0xA, 130);
    p.CheckpointLeave(0xA, 130, 150);
    p.CheckpointEnter(0xB, 170);
    p.CheckpointLeave(0xB, 170, 170);
    p.DayEnd(200, day + 1);
    // The next day: the same path, longer first segment.
    p.DayStart(day + 31, 300);
    p.CheckpointEnter(0xA, 360);
    p.CheckpointLeave(0xA, 360, 361);
    p.CheckpointEnter(0xB, 371);
    p.CheckpointLeave(0xB, 371, 371);
    p.DayEnd(381, day + 32);
    // Leaving a day twice changes nothing.
    p.DayEnd(999, 0);
    assert(p.days() == 2);

    std::ostringstream segments, frames, days;
    p.WriteSegments(segments, 1.0);
    p.WriteFrames(frames, 1.0);
    p.WriteDays(days, 1.0);
    const std::string s = segments.str(), f = frames.str(), d = days.str();
    std::printf("%s%s%s", s.c_str(), f.c_str(), d.c_str());

    assert(Has(s, "start\t0xA\t2\t90\t60"));  // 30 + 60
    assert(Has(s, "0xA\t0xB\t2\t30\t20"));    // 20 + 10: the frame time is not in the segment
    assert(Has(s, "0xB\tend\t2\t40\t30"));    // 30 + 10
    assert(s.find("0x100") == std::string::npos);
    assert(Has(f, "0x100\t1\t5\t5"));
    assert(Has(f, "0xA\t2\t21\t20"));
    assert(Has(d, "1720.1.1\t100\t20\t2"));
    assert(Has(d, "1720.2.1\t81\t1\t2"));

    // A pool job on the second day: 4 threads, 100 ticks of items, the longest 40: bound = max(40, 25).
    sb::TickJob job;
    job.wall = 60;
    job.items = 10;
    job.sum = 100;
    job.max_item = 40;
    job.threads = 4;
    job.main_busy = 30;
    job.max_busy = 50;
    p.AddJob(job);
    std::ostringstream jobs;
    p.WriteJobs(jobs, 1.0);
    std::printf("%s", jobs.str().c_str());
    assert(p.jobs() == 1);
    assert(Has(jobs.str(), "1720.2.1\t60\t10\t100\t40\t4\t30\t50\t40"));

    assert(sb::TickProfile::Date(0) == "0.1.1");
    assert(sb::TickProfile::Date(1720 * 365 + 364) == "1720.12.31");
    assert(sb::TickProfile::Date(1720 * 365 + 59) == "1720.3.1");
    // The same segments for the days dated the 1st only: both days so far are the 1st of a month.
    {
        std::ostringstream first;
        p.WriteSegments(first, 1.0, true);
        assert(first.str() == s);
        // A day dated 1720.2.2 counts in all segments, not in the first-of-month ones.
        p.DayStart(day + 32, 400);
        p.CheckpointEnter(0xA, 405);
        p.CheckpointLeave(0xA, 405, 405);
        p.DayEnd(410, day + 33);
        std::ostringstream all, onlyFirst;
        p.WriteSegments(all, 1.0);
        p.WriteSegments(onlyFirst, 1.0, true);
        assert(Has(all.str(), "start\t0xA\t3\t95\t60"));
        assert(Has(onlyFirst.str(), "start\t0xA\t2\t90\t60"));
        assert(Has(all.str(), "0xA\tend\t1\t5\t5"));
        assert(onlyFirst.str().find("0xA\tend") == std::string::npos);
        assert(sb::TickProfile::DayOfMonth(day + 32) == 2 && sb::TickProfile::DayOfMonth(day + 364) == 31);
    }
    // Day classes in both conventions: 1720.1.1 (tick 80), 1720.2.1 (tick 80), 1720.2.2 (tick 10).
    {
        std::ostringstream classes;
        p.WriteClasses(classes, 1.0);
        const std::string c = classes.str();
        std::printf("%s", c.c_str());
        assert(Has(c, "entry\tjan1\t1\t100\t20\t80\t80\t80\t80"));
        assert(Has(c, "entry\tfeb1\t1\t81\t1\t80\t80\t80\t80"));
        assert(Has(c, "entry\tsecond\t1\t10\t0\t10\t10\t10\t10"));
        assert(Has(c, "after\tjan2\t1\t100\t20\t80\t80\t80\t80"));
        assert(Has(c, "after\tsecond\t1\t81\t1\t80\t80\t80\t80"));
        assert(Has(c, "after\tnormal\t1\t10\t0\t10\t10\t10\t10"));
        assert(c.find("entry\tnormal") == std::string::npos);
        assert(Has(c, "odd_days\t\t0\t\t\t\t\t\t"));
    }

    std::printf("tick_profile ok\n");
    return 0;
}
