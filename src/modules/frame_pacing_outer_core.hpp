#pragma once

// frame_pacing's outer cadence (frame_pacing_outer_fps): which frames of the main loop draw at the fastest speed.
// Plain data; the module passes the clock and what it probed, a test passes numbers.
//
// At speed 5 every frame of the main loop runs one game day and posts the next, then refreshes the HUD and draws.
// While nobody touches the input, the cadence lets only about `fps` frames a second refresh the HUD and draw; the
// others run their day and the rest of the frame as before. A frame decides once, at its start, from:
// single player, the last game day at the fastest speed and run by the frame before (so a pause or a menu draws
// every frame), the game window in the foreground, no input waiting and none in the last kGraceMs.

#include <algorithm>
#include <cstdint>

namespace sb::outer {

inline constexpr std::int32_t kFastest = 4;  // the game's speed index at speed 5
inline constexpr double kGraceMs = 400.0;    // input this recent keeps every frame drawn
inline constexpr double kBurst = 2.0;        // frames the bucket may owe after a long day

// Why a frame draws.
enum class Reason { Skip, Bucket, NotRunning, Multiplayer, Background, Input, Off };

struct Frame {
    bool multiplayer = false;
    std::int32_t speed = -1;      // the speed index of the last game day (-1 before the first)
    bool dayInLastFrame = false;  // the frame before this one ran a game day
    bool foreground = false;      // the game window is the foreground window
    bool inputWaiting = false;    // a key, click, wheel turn or mouse motion waits in a queue
    double sinceInputMs = 1e9;    // since the last input the session saw
};

// Token bucket: `fps` tokens a second, at most kBurst; a frame that draws takes one. Average draws a second =
// min(fps, frames a second); a frame that draws for another reason takes its token too, so the next idle draw is
// about 1/fps later.
class Bucket {
public:
    // Adds the tokens since the last call; true when this frame may draw on the bucket's account.
    bool Due(double nowMs, double fps) noexcept {
        if (last_ >= 0.0 && nowMs > last_) tokens_ = std::min(kBurst, tokens_ + (nowMs - last_) * fps / 1000.0);
        last_ = nowMs;
        return tokens_ >= 1.0;
    }
    void Take() noexcept { tokens_ = std::max(0.0, tokens_ - 1.0); }
    double tokens() const noexcept { return tokens_; }

private:
    double tokens_ = 1.0;
    double last_ = -1.0;
};

// The decision of one frame of the main loop. Takes a token whenever the frame draws.
inline Reason Decide(const Frame& f, double nowMs, double fps, Bucket& bucket) noexcept {
    const bool due = bucket.Due(nowMs, fps);
    Reason r;
    if (!(fps > 0.0)) r = Reason::Off;
    else if (f.multiplayer) r = Reason::Multiplayer;
    else if (f.speed != kFastest || !f.dayInLastFrame) r = Reason::NotRunning;
    else if (!f.foreground) r = Reason::Background;
    else if (f.inputWaiting || f.sinceInputMs < kGraceMs) r = Reason::Input;
    else r = due ? Reason::Bucket : Reason::Skip;
    if (r != Reason::Skip) bucket.Take();
    return r;
}

}  // namespace sb::outer
