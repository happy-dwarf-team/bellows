// The lab's in-process A/B switch (lab_ab_core.hpp): the variable's form, which arm each day belongs to, and which
// days are switch days.
#include "../src/modules/lab_ab_core.hpp"
#include "../src/modules/parfor_pool_core.hpp"

#include <cassert>
#include <cstdio>
#include <string>
#include <vector>

namespace ab = sb::lab_ab;

int main() {
    // The variable.
    assert(ab::ParseSpec("").module.empty() && ab::ParseSpec("").error.empty());
    {
        const ab::Spec s = ab::ParseSpec("parfor_pool:5:1");
        assert(s.error.empty() && s.module == "parfor_pool" && s.block == 5 && s.phase == 1);
    }
    for (const char* bad : {"parfor_pool", "parfor_pool:5", "parfor_pool:5:2", "parfor_pool:0:0", "parfor_pool:366:0",
                            "parfor_pool:x:0", ":5:0", "Parfor:5:0", "a:5:0:1", "a:-1:0", "a:5:"}) {
        const ab::Spec s = ab::ParseSpec(bad);
        assert(!s.error.empty() && s.module.empty());
    }

    // Arms by block: phase 0 starts on, phase 1 off, and the two phases are opposite on every day.
    for (int day = 0; day < 40; ++day) {
        assert(ab::ArmOn(day, 5, 0) == ((day / 5) % 2 == 0));
        assert(ab::ArmOn(day, 5, 0) != ab::ArmOn(day, 5, 1));
    }

    // A session of 20 days with blocks of 5, phase 0: the module is installed on, so the switch days are the first
    // days of blocks 2, 3 and 4.
    {
        ab::Schedule sch(5, 0);
        bool on = true;
        std::vector<int> switches;
        for (int d = 0; d < 20; ++d) {
            const auto step = sch.Day(1000 + d, on);
            assert(step.index == d);
            assert(step.on == ab::ArmOn(d, 5, 0));
            if (step.change) switches.push_back(d);
            on = step.on;
        }
        assert((switches == std::vector<int>{5, 10, 15}));
    }
    // Phase 1: the first day itself is a switch day (the module was installed on).
    {
        ab::Schedule sch(5, 1);
        bool on = true;
        std::vector<int> switches;
        for (int d = 0; d < 12; ++d) {
            const auto step = sch.Day(2000 + d, on);
            if (step.change) switches.push_back(d);
            on = step.on;
        }
        assert((switches == std::vector<int>{0, 5, 10}));
    }
    // A jump back (a save of an earlier date) or Reset() starts the count again.
    {
        ab::Schedule sch(3, 0);
        assert(sch.Day(500, true).index == 0);
        assert(sch.Day(504, true).index == 4);
        assert(sch.Day(490, true).index == 0);
        sch.Reset();
        assert(sch.Day(800, true).index == 0);
    }

    // Dates as tick_profile_days.tsv writes them.
    assert(ab::DateOf(1719 * 365) == "1719.1.1");
    assert(ab::DateOf(1719 * 365 + 75) == "1719.3.17");
    assert(ab::DateOf(1719 * 365 + 364) == "1719.12.31");

    // parfor_pool forgets its measured costs when it is switched on, and keeps its counters.
    {
        sb::parfor_pool::Costs costs;
        auto* s = costs.Find(0x1234);
        s->nsPerItem = 12.5;
        s->calls = 7;
        costs.Forget();
        assert(costs.Find(0x1234)->nsPerItem == 0.0 && costs.Find(0x1234)->calls == 7);
    }

    std::puts("lab_ab: ok");
    return 0;
}
