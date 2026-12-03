// PacedThreshold (frame_pacing): the module's longer interval while nothing waits, the game's own when
// it is longer or mouse motion waits, a frame at once (no sooner than kPressGap) for a waiting press,
// and no probe when the module does not lengthen the threshold or ignores input.
#include "../src/modules/frame_pacing_core.hpp"
#include "../src/modules/frame_pacing_outer_core.hpp"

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

    // The outer cadence: frames of 50 ms at 15 FPS draw 3 of 4 (15 a second), at 10 FPS every second one.
    using sb::outer::Reason;
    sb::outer::Frame idle;
    idle.speed = sb::outer::kFastest;
    idle.dayInLastFrame = true;
    idle.foreground = true;
    auto draws = [](sb::outer::Frame f, double fps, int frames, double stepMs) {
        sb::outer::Bucket bucket;
        int n = 0;
        for (int i = 0; i < frames; ++i) n += sb::outer::Decide(f, 1000.0 + i * stepMs, fps, bucket) != Reason::Skip;
        return n;
    };
    assert(draws(idle, 15.0, 400, 50.0) >= 299 && draws(idle, 15.0, 400, 50.0) <= 301);  // 20 s: 300 draws
    assert(draws(idle, 10.0, 400, 50.0) >= 199 && draws(idle, 10.0, 400, 50.0) <= 201);
    // Frames slower than the cadence: every frame draws.
    assert(draws(idle, 15.0, 100, 100.0) == 100);
    // No gap longer than two frames at 15 FPS on 50 ms frames.
    {
        sb::outer::Bucket bucket;
        int run = 0, longest = 0;
        for (int i = 0; i < 400; ++i) {
            const bool skip = sb::outer::Decide(idle, i * 50.0, 15.0, bucket) == Reason::Skip;
            run = skip ? run + 1 : 0;
            longest = run > longest ? run : longest;
        }
        assert(longest == 1);
    }
    // Every condition that keeps a frame drawn, and its token taken.
    {
        auto reason = [&](sb::outer::Frame f, double fps = 15.0) {
            sb::outer::Bucket bucket;
            sb::outer::Decide(idle, 0.0, fps, bucket);  // takes the first token
            return sb::outer::Decide(f, 10.0, fps, bucket);
        };
        assert(reason(idle) == Reason::Skip);
        sb::outer::Frame f = idle;
        f.multiplayer = true;
        assert(reason(f) == Reason::Multiplayer);
        f = idle;
        f.speed = 3;
        assert(reason(f) == Reason::NotRunning);
        f = idle;
        f.dayInLastFrame = false;  // paused, a menu, a load
        assert(reason(f) == Reason::NotRunning);
        f = idle;
        f.foreground = false;
        assert(reason(f) == Reason::Background);
        f = idle;
        f.inputWaiting = true;
        assert(reason(f) == Reason::Input);
        f = idle;
        f.sinceInputMs = sb::outer::kGraceMs - 1.0;
        assert(reason(f) == Reason::Input);
        f.sinceInputMs = sb::outer::kGraceMs;
        assert(reason(f) == Reason::Skip);
        assert(reason(idle, 0.0) == Reason::Off);
    }
    // A drawn frame for input takes the token: the next idle draw comes a whole period later.
    {
        sb::outer::Bucket bucket;
        sb::outer::Frame f = idle;
        f.inputWaiting = true;
        assert(sb::outer::Decide(f, 0.0, 10.0, bucket) == Reason::Input);
        assert(sb::outer::Decide(idle, 50.0, 10.0, bucket) == Reason::Skip);
        assert(sb::outer::Decide(idle, 100.0, 10.0, bucket) == Reason::Bucket);
    }
    // After a long day the bucket owes at most kBurst frames.
    {
        sb::outer::Bucket bucket;
        sb::outer::Decide(idle, 0.0, 15.0, bucket);
        assert(sb::outer::Decide(idle, 5000.0, 15.0, bucket) == Reason::Bucket);
        assert(sb::outer::Decide(idle, 5001.0, 15.0, bucket) == Reason::Bucket);
        assert(sb::outer::Decide(idle, 5002.0, 15.0, bucket) == Reason::Skip);
    }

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
