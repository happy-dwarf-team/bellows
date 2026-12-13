#pragma once

#include <cstdint>

// frame_pacing's HUD throttle (frame_pacing_hud_ms): how often the four HUD refreshes run in frames that bring no new
// game day (paused, between the days of speeds 1-4, and the frames drawn from inside the daily tick). Their content
// changes with a day, the player's input or a command; a refresh runs when a day ran since its last call, when input
// waits or came in the last kGraceMs, in multiplayer, or when `intervalMs` passed. Anything else (a console command,
// a change of the played country) shows at most `intervalMs` late.
namespace sb::hud {

inline constexpr double kGraceMs = 400.0;  // input this recent refreshes at once

// Why a refresh runs, or Skip.
enum class Reason { Skip, First, NewDay, Input, Multiplayer, Interval, Off };

struct Call {
    bool multiplayer = false;
    bool input = false;       // input waits, or the session saw some in the last kGraceMs
    std::int64_t days = 0;    // game days run so far (a counter)
    double nowMs = 0.0;
};

// One HUD refresh's last run. Due() decides and, when the refresh runs, records it.
class Gate {
public:
    Reason Due(const Call& c, double intervalMs) noexcept {
        Reason r;
        if (!(intervalMs > 0.0)) r = Reason::Off;
        else if (lastMs_ < 0.0) r = Reason::First;
        else if (c.multiplayer) r = Reason::Multiplayer;
        else if (c.days != days_) r = Reason::NewDay;
        else if (c.input) r = Reason::Input;
        else if (c.nowMs - lastMs_ >= intervalMs || c.nowMs < lastMs_) r = Reason::Interval;
        else r = Reason::Skip;
        if (r != Reason::Skip) {
            lastMs_ = c.nowMs;
            days_ = c.days;
        }
        return r;
    }

private:
    double lastMs_ = -1.0;
    std::int64_t days_ = 0;
};

}  // namespace sb::hud
