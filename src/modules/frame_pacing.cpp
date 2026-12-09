// frame_pacing: at the fastest speed, frames drawn from inside the daily tick come less often
// (lab docs/simulation-profile.md, "Klatki rysowane w trakcie ticku").
//
// 0x769EA0 is called about 40 times between the stages of the daily tick. It draws a frame
// (0x14C25A0 with outer = 0) when the time since the last one exceeds a threshold:
// base [0x245B070] (1.0 unless the player's settings object says otherwise) times a table
// indexed by the game speed at +0x1E08 (0.02 for indexes 0-3, 0.05 for 4). In the lab these
// frames took about 16% of the main thread's time at speed 5. A mid hook after the clock read
// replaces the threshold in xmm6 for index 4 only; the game still decides, with its own clock
// and its own last-frame time, whether to draw. The simulation does not depend on these
// frames: they only draw and handle input sooner. A second mid hook on the drawing branch
// counts the frames per speed index.
//
// frame_pacing_interval_ms and frame_pacing_input change while the game runs (restart = false, the
// overlay): the thread that changed them stores the new values, and the next check reads them.
//
// With frame_pacing_input = "draw" (the default) frames are skipped only while no input waits: a
// waiting key press, click or wheel turn gets a frame at the next check (it takes the input out of the
// queue), mouse motion the game's own threshold. Input waits in the main thread's Windows queue
// (GetQueueStatus; SDL reads it only when a frame pumps events) or in SDL's own queue (SDL_PeepEvents
// with no buffer counts the events; another plugin's SDL_PushEvent puts them there).
//
// The outer cadence (frame_pacing_outer_fps, 0 = off, not installed): at the fastest speed every frame of the main
// loop (0x14C25A0 with outer = 1) runs the day the frame before posted, posts the next one (0x757AD0), refreshes the
// HUD and draws. While nobody touches the input in a single-player game in the foreground, only about
// frame_pacing_outer_fps frames a second (a token bucket, frame_pacing_outer_core.hpp) refresh the HUD and draw;
// the others skip the in-game render (0x8183B0) and four HUD refreshes: alerts (0xDF5860), top bar (0x1435530),
// outliner (0x128CD30) and the membership buttons (0x80C9F0). Every day still runs in its own frame, in the same
// order with the same posted commands; none of the skipped functions posts one. Frames drawn from inside the
// daily tick are never skipped. With Diagnostics' frame_pacing_check the module decides and counts the same
// way but draws every frame.
//
// The HUD throttle (frame_pacing_hud_ms, 0 = off): in frames that bring no new game day (paused, between the days of
// speeds 1-4, the frames drawn from inside the daily tick) the same four HUD refreshes run at most every
// frame_pacing_hud_ms, and at once after a new day, with input waiting or seen in the last 400 ms, and in
// multiplayer (frame_pacing_outer_core.hpp, sb::hud). Paused, alerts alone took about 4.8 ms of an 18 ms frame in
// the lab. At speed 5 every frame of the main loop has a new day, so it changes nothing there. frame_pacing_check
// counts what it would skip.
#include "../settings.hpp"
#include "../file_write.hpp"
#include "frame_pacing_core.hpp"
#include "frame_pacing_outer_core.hpp"

#include <algorithm>
#include "modules.hpp"

#include <atomic>
#include <sstream>
#include <string>

namespace {

constexpr std::int32_t kFastest = 4;  // the last entry of the 5-entry table at 0x1C33E18
constexpr int kIndexes = 6;           // 0-4, and 5 for anything else

constexpr int kPeekEvent = 1;                  // SDL_PEEKEVENT
constexpr std::uint32_t kFirstKey = 0x300;     // SDL_KEYDOWN, up to the text events
constexpr std::uint32_t kLastKey = 0x3FF;
constexpr std::uint32_t kMouseMotion = 0x400;  // SDL_MOUSEMOTION
constexpr std::uint32_t kFirstButton = 0x401;  // SDL_MOUSEBUTTONDOWN, SDL_MOUSEBUTTONUP, SDL_MOUSEWHEEL
constexpr std::uint32_t kLastButton = 0x403;
constexpr double kProbeGap = 0.002;            // seconds: the queues are probed at most this often
constexpr std::int64_t kGameIntervalMs = 50;   // the game's threshold at index 4 with its default base 1.0

std::atomic<std::int64_t> g_intervalMs{100};  // 0: keep the game's threshold, count only
std::atomic<float> g_interval{0.1f};          // seconds, the unit of the game's clock in 0x769EA0
std::atomic<bool> g_drawOnInput{true};
std::size_t g_speedOffset = 0, g_lastFrameOffset = 0;
sym::Types::sdl_peep_events::Pointer g_peepEvents = nullptr;
double g_lastProbe = -1.0;  // main thread only: the clock at the last probe and what it found
sb::Waiting g_lastWaiting = sb::Waiting::Nothing;
anvil::Change g_compare, g_render;
volatile LONG64 g_calls[kIndexes] = {}, g_frames[kIndexes] = {};
volatile LONG64 g_replaced = 0, g_inputProbes = 0, g_inputPress = 0, g_inputMotion = 0;
volatile LONG64 g_changes = 0;  // values changed while the game runs
volatile LONG g_dirty = 0;
std::wstring* g_dir = nullptr;

// The outer cadence. Main thread only, unless atomic or volatile.
double g_outerFps = 0.0;  // set before the install
bool g_outerCountOnly = false;
bool g_outerOn = false;   // the hooks are installed
anvil::HookOf<sym::outer_frame> g_frameHook;
anvil::HookOf<sym::daily_tick> g_outerDayHook;
anvil::HookOf<sym::ingame_render> g_renderHook;
anvil::HookOf<sym::alerts_update> g_alertsHook;
anvil::HookOf<sym::topbar_refresh> g_topbarHook;
anvil::HookOf<sym::outliner_update> g_outlinerHook;
anvil::HookOf<sym::membership_update> g_membershipHook;
sym::Types::outer_frame::Pointer g_frame = nullptr;
sym::Types::daily_tick::Pointer g_outerDay = nullptr;
sym::Types::ingame_render::Pointer g_inGameRender = nullptr;
sym::Types::alerts_update::Pointer g_alerts = nullptr;
sym::Types::topbar_refresh::Pointer g_topbar = nullptr;
sym::Types::outliner_update::Pointer g_outliner = nullptr;
sym::Types::membership_update::Pointer g_membership = nullptr;
int g_outerDepth = 0, g_nestedDepth = 0;
bool g_skipFrame = false;  // the current outer frame skips its render and HUD refreshes
bool g_wouldSkip = false;  // the current outer frame was decided as a skip (also in count-only mode)
// The in-game screen object's autosave request and AUTOSAVING text flags (symbol idler_autosave).
std::size_t g_autosavePleaseOffset = 0, g_autosaveTextOffset = 0;
sb::outer::Bucket g_bucket;
LONG64 g_daysAtFrame = 0;
double g_lastInputSeenMs = -1e9;
volatile LONG g_outerMultiplayer = 0;
volatile LONG g_outerSpeed = -1;  // at the last game day
volatile LONG64 g_outerDays = 0;
enum OuterCount { kFrames, kWouldSkip, kSkipped, kDrawBucket, kDrawNotRunning, kDrawMultiplayer, kDrawBackground,
                  kDrawInput, kDrawOff, kRenderSkipped, kAlertsSkipped, kTopbarSkipped, kOutlinerSkipped,
                  kMembershipSkipped, kDrawAutosave, kOuterCounts };
constexpr const char* kOuterNames[kOuterCounts] = {
    "outer_frames", "outer_would_skip", "outer_skipped", "outer_draw_bucket", "outer_draw_not_running",
    "outer_draw_multiplayer", "outer_draw_background", "outer_draw_input", "outer_draw_off", "render_skipped",
    "alerts_skipped", "topbar_skipped", "outliner_skipped", "membership_skipped", "outer_draw_autosave"};
volatile LONG64 g_outer[kOuterCounts] = {};

// The HUD throttle. Main thread only, unless volatile.
double g_hudMs = 0.0;       // set before the install; 0 = off
bool g_hudOn = false;       // decides (with g_outerCountOnly: counts only)
bool g_frameInput = false;  // input waits or came in the last grace, read at the start of each frame
enum Hud { kAlerts, kTopbar, kOutliner, kMembership, kHuds };
sb::hud::Gate g_hudGate[kHuds];
enum HudCount { kHudChecks, kHudWouldSkip, kHudSkipped, kHudFirst, kHudNewDay, kHudInput, kHudMultiplayer,
                kHudInterval, kHudAlertsSkipped, kHudTopbarSkipped, kHudOutlinerSkipped, kHudMembershipSkipped,
                kHudCounts };
constexpr const char* kHudNames[kHudCounts] = {
    "hud_checks", "hud_would_skip", "hud_skipped", "hud_call_first", "hud_call_new_day", "hud_call_input",
    "hud_call_multiplayer", "hud_call_interval", "hud_alerts_skipped", "hud_topbar_skipped", "hud_outliner_skipped",
    "hud_membership_skipped"};
volatile LONG64 g_hud[kHudCounts] = {};

int IndexOf(const anvil::Cpu& cpu) noexcept {
    const auto index = sb::Read<std::int32_t>(reinterpret_cast<const void*>(cpu.rsi), g_speedOffset);
    return index >= 0 && index < kIndexes - 1 ? index : kIndexes - 1;
}

// Called on the main thread, which owns the game's window and its message queue.
int SdlCount(std::uint32_t first, std::uint32_t last) noexcept {
    return g_peepEvents(nullptr, 0, kPeekEvent, first, last);
}

sb::Waiting InputWaiting() noexcept {
    const DWORD queued = HIWORD(GetQueueStatus(QS_KEY | QS_MOUSEMOVE | QS_MOUSEBUTTON));
    if ((queued & (QS_KEY | QS_MOUSEBUTTON)) != 0) return sb::Waiting::Press;
    // One count over keys, motion and buttons; only when something waits, a second one tells motion apart.
    const int sdl = SdlCount(kFirstKey, kLastButton);
    if (sdl > 0) return SdlCount(kMouseMotion, kMouseMotion) < sdl ? sb::Waiting::Press : sb::Waiting::Motion;
    return (queued & QS_MOUSEMOVE) != 0 ? sb::Waiting::Motion : sb::Waiting::Nothing;
}

// At most one probe every kProbeGap on the game's clock; checks in between reuse its answer.
sb::Waiting ProbeInput(double now) noexcept {
    if (now - g_lastProbe < kProbeGap && now >= g_lastProbe) return g_lastWaiting;
    g_lastProbe = now;
    InterlockedIncrement64(&g_inputProbes);
    return g_lastWaiting = InputWaiting();
}

// --- the outer cadence -------------------------------------------------------------------------------------------

void CountOuter(OuterCount which) noexcept { InterlockedIncrement64(&g_outer[which]); }

bool GameInForeground() noexcept {
    HWND fg = GetForegroundWindow();
    DWORD pid = 0;
    if (fg != nullptr) GetWindowThreadProcessId(fg, &pid);
    return pid == GetCurrentProcessId();
}

// Input waiting in a queue, and the time since the last input seen (ms). Session-wide (another application's input
// counts too), but it also sees input the game took out of its queue during the last frame.
struct InputNow {
    bool waiting = false;
    double sinceMs = 1e9;
};
InputNow ReadInput(double now) noexcept {
    InputNow in;
    in.waiting = InputWaiting() != sb::Waiting::Nothing;
    if (in.waiting) g_lastInputSeenMs = now;
    LASTINPUTINFO info{sizeof info, 0};
    const double idleMs = GetLastInputInfo(&info) ? static_cast<double>(GetTickCount() - info.dwTime) : 0.0;
    in.sinceMs = std::min(idleMs, now - g_lastInputSeenMs);
    return in;
}

void NoteFrameInput(const InputNow& in) noexcept {
    g_frameInput = in.waiting || in.sinceMs < sb::hud::kGraceMs;
}

// Once per frame of the main loop, at its start.
void DecideOuterFrame(double now, const InputNow& in) {
    sb::outer::Frame f;
    f.multiplayer = g_outerMultiplayer != 0;
    f.speed = g_outerSpeed;
    const LONG64 days = g_outerDays;
    f.dayInLastFrame = days != g_daysAtFrame;
    g_daysAtFrame = days;
    f.foreground = GameInForeground();
    f.inputWaiting = in.waiting;
    f.sinceInputMs = in.sinceMs;
    const sb::outer::Reason r = sb::outer::Decide(f, now, g_outerFps, g_bucket);
    CountOuter(kFrames);
    switch (r) {
        case sb::outer::Reason::Skip: CountOuter(kWouldSkip); break;
        case sb::outer::Reason::Bucket: CountOuter(kDrawBucket); break;
        case sb::outer::Reason::NotRunning: CountOuter(kDrawNotRunning); break;
        case sb::outer::Reason::Multiplayer: CountOuter(kDrawMultiplayer); break;
        case sb::outer::Reason::Background: CountOuter(kDrawBackground); break;
        case sb::outer::Reason::Input: CountOuter(kDrawInput); break;
        case sb::outer::Reason::Off: CountOuter(kDrawOff); break;
    }
    g_wouldSkip = r == sb::outer::Reason::Skip;
    g_skipFrame = g_wouldSkip && !g_outerCountOnly;
    if (g_skipFrame) CountOuter(kSkipped);
    InterlockedExchange(&g_dirty, 1);
}

void OuterFrameDetour(void* app, bool outer) {
    if (!outer) {
        // A frame from inside the daily tick: the outer cadence never skips it; the HUD throttle may.
        if (g_hudOn) NoteFrameInput(ReadInput(sb::TicksToMs(sb::Ticks())));
        ++g_nestedDepth;
        g_frame(app, outer);
        --g_nestedDepth;
        return;
    }
    if (g_outerDepth == 0 && g_nestedDepth == 0) {
        const double now = sb::TicksToMs(sb::Ticks());
        const InputNow in = ReadInput(now);
        if (g_hudOn) NoteFrameInput(in);
        if (g_outerFps > 0.0) DecideOuterFrame(now, in);
    }
    ++g_outerDepth;
    g_frame(app, outer);
    if (--g_outerDepth == 0) g_skipFrame = g_wouldSkip = false;
}

void OuterDayDetour(void* state) {
    g_outerSpeed = sb::Read<std::int32_t>(state, g_speedOffset);
    InterlockedIncrement64(&g_outerDays);
    g_outerDay(state);
}

bool Skipping(OuterCount which) noexcept {
    if (!g_skipFrame || g_nestedDepth != 0) return false;
    CountOuter(which);
    return true;
}

void CountHud(HudCount which) noexcept { InterlockedIncrement64(&g_hud[which]); }

// The HUD throttle's decision for one refresh; true when it skips. A frame the outer cadence skips never gets here.
bool HudSkipping(Hud which) noexcept {
    if (!g_hudOn) return false;
    sb::hud::Call c;
    c.multiplayer = g_outerMultiplayer != 0;
    c.input = g_frameInput;
    c.days = g_outerDays;
    c.nowMs = sb::TicksToMs(sb::Ticks());
    CountHud(kHudChecks);
    InterlockedExchange(&g_dirty, 1);
    switch (g_hudGate[which].Due(c, g_hudMs)) {
        case sb::hud::Reason::First: CountHud(kHudFirst); return false;
        case sb::hud::Reason::NewDay: CountHud(kHudNewDay); return false;
        case sb::hud::Reason::Input: CountHud(kHudInput); return false;
        case sb::hud::Reason::Multiplayer: CountHud(kHudMultiplayer); return false;
        case sb::hud::Reason::Interval: CountHud(kHudInterval); return false;
        case sb::hud::Reason::Off: return false;
        case sb::hud::Reason::Skip: break;
    }
    CountHud(kHudWouldSkip);
    if (g_outerCountOnly) return false;
    CountHud(kHudSkipped);
    CountHud(static_cast<HudCount>(static_cast<int>(kHudAlertsSkipped) + static_cast<int>(which)));
    return true;
}

// An autosave the game asked for, or its AUTOSAVING text, draws the frame after all: the player sees the text, as
// without the cadence. The render gets the in-game screen object, so the flags are read from a live object; the
// HUD refreshes of this frame that came before it stay skipped.
void RenderDetour(void* idler) {
    if (g_wouldSkip && g_nestedDepth == 0 && g_autosavePleaseOffset != 0 &&
        (sb::Read<std::uint8_t>(idler, g_autosavePleaseOffset) != 0 ||
         sb::Read<std::uint8_t>(idler, g_autosaveTextOffset) != 0)) {
        CountOuter(kDrawAutosave);
        g_skipFrame = g_wouldSkip = false;
    }
    if (!Skipping(kRenderSkipped)) g_inGameRender(idler);
}
void AlertsDetour(void* self) {
    if (!Skipping(kAlertsSkipped) && !HudSkipping(kAlerts)) g_alerts(self);
}
void TopbarDetour(void* self) {
    if (!Skipping(kTopbarSkipped) && !HudSkipping(kTopbar)) g_topbar(self);
}
void OutlinerDetour(void* self) {
    if (!Skipping(kOutlinerSkipped) && !HudSkipping(kOutliner)) g_outliner(self);
}
void MembershipDetour(void* idler) {
    if (!Skipping(kMembershipSkipped) && !HudSkipping(kMembership)) g_membership(idler);
}

void WriteFile() {
    try {
        const std::wstring path = *g_dir + L"\\frame_pacing.tsv";
        {
            std::ostringstream out;
            out << "key\tvalue\n"
                << "interval_ms\t" << g_intervalMs.load() << "\n"
                << "draw_on_input\t" << (g_drawOnInput.load() ? 1 : 0) << "\n"
                << "changes\t" << g_changes << "\n"
                << "replaced\t" << g_replaced << "\n"
                << "input_probes\t" << g_inputProbes << "\n"
                << "input_press\t" << g_inputPress << "\n"
                << "input_motion\t" << g_inputMotion << "\n";
            for (int i = 0; i < kIndexes; ++i) {
                out << "calls_" << i << "\t" << g_calls[i] << "\n"
                    << "frames_" << i << "\t" << g_frames[i] << "\n";
            }
            const bool outerDecides = g_outerOn && g_outerFps > 0.0;
            out << "outer_fps\t" << (outerDecides ? g_outerFps : 0.0) << "\n"
                << "outer_mode\t" << (!outerDecides ? "off" : g_outerCountOnly ? "count" : "on") << "\n";
            for (int i = 0; i < kOuterCounts; ++i) out << kOuterNames[i] << "\t" << g_outer[i] << "\n";
            out << "hud_ms\t" << (g_hudOn ? g_hudMs : 0.0) << "\n"
                << "hud_mode\t" << (!g_hudOn ? "off" : g_outerCountOnly ? "count" : "on") << "\n";
            for (int i = 0; i < kHudCounts; ++i) out << kHudNames[i] << "\t" << g_hud[i] << "\n";
            sb::ReplaceFileWith(path, out.str());
        }
    } catch (...) {
    }
}

DWORD WINAPI WriterThread(void*) {
    for (;;) {
        Sleep(5000);
        if (InterlockedExchange(&g_dirty, 0) != 0) WriteFile();
    }
}

}  // namespace

extern "C" {
// requests = threshold checks, hits = thresholds replaced, skips = frames drawn, mode = 1 on.
__declspec(dllexport) sb::Stats EU4SB_FramePacingStats = SB_STATS_INIT;
}

namespace sb {

void SetFramePacingInterval(std::int64_t milliseconds, bool draw_on_input) {
    g_interval.store(static_cast<float>(milliseconds) / 1000.0f, std::memory_order_relaxed);
    g_drawOnInput.store(draw_on_input, std::memory_order_relaxed);
    g_intervalMs.store(milliseconds, std::memory_order_relaxed);
}

void ChangeFramePacing(std::int64_t milliseconds, bool draw_on_input) {
    SetFramePacingInterval(milliseconds, draw_on_input);
    if (EU4SB_FramePacingStats.initialized == 0) return;  // frame_pacing is off: the values wait for its next start
    InterlockedIncrement64(&g_changes);
    InterlockedExchange(&g_dirty, 1);
    Log(ANVIL_LOG_INFO, "frame_pacing: changed while the game runs: interval %lld ms%s",
        static_cast<long long>(milliseconds),
        milliseconds <= 0 ? " (the game's own, counting only)"
        : milliseconds <= kGameIntervalMs ? " (no longer than the game's own, 50 ms by default, which stays)"
                          : (draw_on_input ? ", the game's interval while input waits" : ", also while input waits"));
}

bool InstallFramePacing(anvil::Host& host, Mode mode) {
    if (mode == Mode::Off) return false;
    try {
        g_dir = new std::wstring(host.data_dir().wstring());
    } catch (...) {
        return false;
    }
    g_speedOffset = static_cast<std::size_t>(host.value(sym::nested_frame_threshold, "speed_offset"));
    g_lastFrameOffset = static_cast<std::size_t>(host.value(sym::nested_frame_compare, "last_frame_offset"));
    g_peepEvents = host.function(sym::sdl_peep_events);
    Undo undo;
    g_compare = host.mid_hook(sym::nested_frame_compare, [](anvil::Cpu& cpu) {
        const int index = IndexOf(cpu);
        InterlockedIncrement64(&g_calls[index]);
        InterlockedIncrement64(&EU4SB_FramePacingStats.requests);
        // Longer than the game's own threshold, except a frame at once for a waiting press.
        if (index != kFastest || g_intervalMs.load(std::memory_order_relaxed) <= 0) return;
        const float game = cpu.xmm[6].f32[0];
        // xmm0 = the clock now, [rsi + last_frame_offset] = the time of the last frame (seconds, double).
        const double now = cpu.xmm[0].f64[0];
        const double elapsed = now - sb::Read<double>(reinterpret_cast<const void*>(cpu.rsi), g_lastFrameOffset);
        sb::Waiting waiting = sb::Waiting::Nothing;
        const float threshold = PacedThreshold(game, g_interval.load(std::memory_order_relaxed), elapsed,
                                               g_drawOnInput.load(std::memory_order_relaxed),
                                               [&] { return waiting = ProbeInput(now); });
        if (waiting == sb::Waiting::Press && threshold == 0.0f) InterlockedIncrement64(&g_inputPress);
        if (waiting == sb::Waiting::Motion) InterlockedIncrement64(&g_inputMotion);
        if (threshold == game) return;
        cpu.xmm[6].f32[0] = threshold;
        InterlockedIncrement64(&g_replaced);
        InterlockedIncrement64(&EU4SB_FramePacingStats.hits);
    });
    undo.add(g_compare);
    g_render = host.mid_hook(sym::nested_frame_render, [](anvil::Cpu& cpu) {
        InterlockedIncrement64(&g_frames[IndexOf(cpu)]);
        InterlockedIncrement64(&EU4SB_FramePacingStats.skips);
        InterlockedExchange(&g_dirty, 1);
    });
    undo.add(g_render);
    if (g_outerFps > 0.0 || g_hudMs > 0.0 || g_outerCountOnly) {
        // Count-only with no FPS or interval chosen decides as 15 FPS and 100 ms would.
        if (g_outerCountOnly && !(g_outerFps > 0.0)) g_outerFps = 15.0;
        if (g_outerCountOnly && !(g_hudMs > 0.0)) g_hudMs = 100.0;
        g_hudOn = g_hudMs > 0.0;
        host.hook(g_frameHook, sym::outer_frame, &OuterFrameDetour);
        undo.add(g_frameHook);
        g_frame = g_frameHook.next_pointer();
        host.hook(g_outerDayHook, sym::daily_tick, &OuterDayDetour);
        undo.add(g_outerDayHook);
        g_outerDay = g_outerDayHook.next_pointer();
        g_autosavePleaseOffset = static_cast<std::size_t>(host.value(sym::idler_autosave, "autosave_please_offset"));
        g_autosaveTextOffset = static_cast<std::size_t>(host.value(sym::idler_autosave, "autosave_text_offset"));
        host.hook(g_renderHook, sym::ingame_render, &RenderDetour);
        undo.add(g_renderHook);
        g_inGameRender = g_renderHook.next_pointer();
        host.hook(g_alertsHook, sym::alerts_update, &AlertsDetour);
        undo.add(g_alertsHook);
        g_alerts = g_alertsHook.next_pointer();
        host.hook(g_topbarHook, sym::topbar_refresh, &TopbarDetour);
        undo.add(g_topbarHook);
        g_topbar = g_topbarHook.next_pointer();
        host.hook(g_outlinerHook, sym::outliner_update, &OutlinerDetour);
        undo.add(g_outlinerHook);
        g_outliner = g_outlinerHook.next_pointer();
        host.hook(g_membershipHook, sym::membership_update, &MembershipDetour);
        undo.add(g_membershipHook);
        g_membership = g_membershipHook.next_pointer();
        g_outerOn = true;
    }
    undo.keep();
    HANDLE thread = CreateThread(nullptr, 0, WriterThread, nullptr, 0, nullptr);
    if (thread != nullptr) {
        SetThreadDescription(thread, L"bellows frame_pacing writer");
        CloseHandle(thread);
    }
    InterlockedExchange(&EU4SB_FramePacingStats.mode, 1);
    InterlockedExchange(&EU4SB_FramePacingStats.initialized, 1);
    if (g_intervalMs.load() > 0) {
        // PacedThreshold keeps the game's threshold whenever it is not shorter, so 10-50 ms act like 0 at the
        // game's default 50 ms.
        Log(ANVIL_LOG_INFO, "frame_pacing: frames inside the daily tick at most every %lld ms at the fastest speed, "
                            "or the game's own interval where that is longer (50 ms by default)%s; "
                            "counters in frame_pacing.tsv every 5 s",
            static_cast<long long>(g_intervalMs.load()),
            g_drawOnInput.load() ? ", at the game's interval while input waits" : "");
    } else {
        Log(ANVIL_LOG_INFO, "frame_pacing: the game's own interval, counting only; counters in frame_pacing.tsv every 5 s");
    }
    if (g_outerOn && g_outerFps > 0.0) {
        Log(ANVIL_LOG_INFO, "frame_pacing: %s the screen and the HUD at about %.0f frames a second at speed 5 while "
                            "nobody touches the input (single player, game in the foreground)",
            g_outerCountOnly ? "counting what would draw" : "drawing", g_outerFps);
    }
    if (g_hudOn) {
        Log(ANVIL_LOG_INFO, "frame_pacing: %s the alerts, the top bar, the outliner and the membership buttons at most "
                            "every %.0f ms in frames without a new day (paused, speeds 1-4, inside the daily tick), "
                            "at once on a new day or input",
            g_outerCountOnly ? "counting what would skip refreshing" : "refreshing", g_hudMs);
    }
    return true;
}

void SetFramePacingOuter(double fps, bool count_only) {
    g_outerFps = fps;
    g_outerCountOnly = count_only;
}

void SetFramePacingHud(double milliseconds) { g_hudMs = milliseconds; }

void NoteFramePacingSession(bool multiplayer) noexcept { InterlockedExchange(&g_outerMultiplayer, multiplayer ? 1 : 0); }

void ReportFramePacing() {
    if (EU4SB_FramePacingStats.initialized == 0) return;
    bench::Get().set("frame_pacing.interval_ms", g_intervalMs.load());
    bench::Get().set("frame_pacing.draw_on_input", g_drawOnInput.load());
}

}  // namespace sb
