// PacedThreshold (frame_pacing): the module's longer interval while nothing waits, the game's own when
// it is longer or mouse motion waits, a frame at once (no sooner than kPressGap) for a waiting press,
// and no probe when the module does not lengthen the threshold or ignores input.
#include "../src/modules/frame_pacing_core.hpp"
#include "../src/modules/frame_pacing_hud_core.hpp"

#include <cassert>
#include <cstdio>

int main() {
    int probes = 0;
    auto with = [&](sb::Waiting w) {
        return [&probes, w] {
            ++probes;
            return w;
        };
    };

    // Count only (interval 0) or an interval no longer than the game's: the game's own, no probe.
    assert(sb::PacedThreshold(0.05f, 0.0f, 0.2, true, with(sb::Waiting::Press)) == 0.05f);
    assert(sb::PacedThreshold(0.05f, 0.05f, 0.2, true, with(sb::Waiting::Press)) == 0.05f);
    assert(sb::PacedThreshold(0.05f, 0.03f, 0.2, true, with(sb::Waiting::Press)) == 0.05f);
    assert(probes == 0);

    // Nothing waits: the interval. Motion: the game's own. A press: at once, after the gap.
    assert(sb::PacedThreshold(0.05f, 0.1f, 0.06, true, with(sb::Waiting::Nothing)) == 0.1f);
    assert(sb::PacedThreshold(0.05f, 0.1f, 0.02, true, with(sb::Waiting::Motion)) == 0.05f);
    assert(sb::PacedThreshold(0.05f, 0.1f, 0.02, true, with(sb::Waiting::Press)) == 0.0f);
    assert(sb::PacedThreshold(0.05f, 0.1f, sb::kPressGap, true, with(sb::Waiting::Press)) == 0.0f);
    assert(sb::PacedThreshold(0.05f, 0.1f, 0.005, true, with(sb::Waiting::Press)) == 0.1f);
    assert(probes == 5);

    // frame_pacing_input = "wait": the interval, input not probed.
    probes = 0;
    assert(sb::PacedThreshold(0.05f, 0.1f, 0.06, false, with(sb::Waiting::Press)) == 0.1f);
    assert(probes == 0);

    // The HUD throttle: paused frames of 18 ms at 100 ms refresh every sixth frame (the first one at once).
    {
        using H = sb::hud::Reason;
        sb::hud::Gate gate;
        sb::hud::Call c;
        int refreshes = 0;
        for (int i = 0; i < 100; ++i) {
            c.nowMs = i * 18.0;
            refreshes += gate.Due(c, 100.0) != H::Skip;
        }
        assert(refreshes == 17);  // at 0, 108, 216, ... 1728 ms: 1800 ms / 108 ms, rounded up
    }
    // Every reason that refreshes at once.
    {
        using H = sb::hud::Reason;
        sb::hud::Call c;
        auto after = [&](sb::hud::Call next) {
            sb::hud::Gate gate;
            sb::hud::Call first;
            gate.Due(first, 100.0);
            return gate.Due(next, 100.0);
        };
        c.nowMs = 10.0;
        assert(after(c) == H::Skip);
        c.days = 1;
        assert(after(c) == H::NewDay);
        c.days = 0;
        c.input = true;
        assert(after(c) == H::Input);
        c.input = false;
        c.multiplayer = true;
        assert(after(c) == H::Multiplayer);
        c.multiplayer = false;
        c.nowMs = 100.0;
        assert(after(c) == H::Interval);
        c.nowMs = -5.0;  // a clock that went back refreshes
        assert(after(c) == H::Interval);
        sb::hud::Gate off;
        assert(off.Due(c, 0.0) == H::Off);
        sb::hud::Gate fresh;
        assert(fresh.Due(c, 100.0) == H::First);
    }
    // A refresh for input or a new day restarts the interval; a skip does not.
    {
        using H = sb::hud::Reason;
        sb::hud::Gate gate;
        sb::hud::Call c;
        gate.Due(c, 100.0);
        c.nowMs = 60.0;
        c.input = true;
        assert(gate.Due(c, 100.0) == H::Input);
        c.input = false;
        c.nowMs = 120.0;
        assert(gate.Due(c, 100.0) == H::Skip);
        c.nowMs = 160.0;
        assert(gate.Due(c, 100.0) == H::Interval);
    }

    std::printf("frame_pacing ok\n");
    return 0;
}
