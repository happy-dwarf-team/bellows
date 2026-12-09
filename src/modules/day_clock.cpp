// The day class in progress, for the Diagnostics probes (day_kind.hpp). One hook on the daily tick 0x758430,
// installed by the first probe that asks for it and shared by the others: on entering a day it reads the date,
// sets the day's kind, runs the probes' day-start callbacks on the main thread and calls the game; on leaving it
// sets kOutside again. The hook only observes.
#include "modules.hpp"
#include "day_kind.hpp"

namespace {

anvil::HookOf<sym::daily_tick> g_hook;
void (*g_next)(void*) = nullptr;
const unsigned char* const* g_rootGlobal = nullptr;
std::size_t g_rootDate = 0;
bool g_installed = false;

volatile LONG g_kind = sb::kOutside;
volatile LONG64 g_serial = 0;
volatile LONG64 g_day = 0;
volatile DWORD g_mainTid = 0;
volatile LONG64 g_callbackTicks = 0;  // time spent in the callbacks, for tick_profile to leave out

constexpr int kCallbacks = 4;
void (*g_callbacks[kCallbacks])(int kind, std::int64_t day) = {};
int g_callbackCount = 0;

void DayDetour(void* state) {
    const unsigned char* root = *g_rootGlobal;
    const std::int64_t day = root != nullptr ? sb::DayOfRawDate(sb::Read<std::int32_t>(root, g_rootDate)) : 0;
    const int kind = sb::KindOfEntry(day);
    g_mainTid = GetCurrentThreadId();
    InterlockedExchange64(&g_day, day);
    if (g_callbackCount != 0) {
        const LONG64 start = sb::Ticks();
        for (int i = 0; i < g_callbackCount; ++i) {
            try {
                g_callbacks[i](kind, day);
            } catch (...) {
            }
        }
        InterlockedExchangeAdd64(&g_callbackTicks, sb::Ticks() - start);
    }
    InterlockedIncrement64(&g_serial);
    InterlockedExchange(&g_kind, kind);
    // Back to kOutside also when the game's code throws through the day.
    struct Leave {
        ~Leave() { InterlockedExchange(&g_kind, sb::kOutside); }
    } leave;
    g_next(state);
}

}  // namespace

namespace sb {

bool InstallDayClock(anvil::Host& host, void (*on_day_start)(int kind, std::int64_t day)) {
    if (!g_installed) {
        g_rootGlobal = host.data(sym::game_root);
        g_rootDate = static_cast<std::size_t>(host.value(sym::root_and_date, "date_offset"));
        host.hook(g_hook, sym::daily_tick, &DayDetour);  // throws on a refusal: the probe then fails
        g_next = g_hook.next_pointer();
        g_installed = true;
    }
    // Installed while the game has not started yet (load()), so the list is complete before the first day.
    if (on_day_start == nullptr) return true;
    if (g_callbackCount >= kCallbacks) return false;  // the list is full: this callback would never run
    g_callbacks[g_callbackCount++] = on_day_start;
    return true;
}

int CurrentDayKind() noexcept { return g_kind; }
std::int64_t DaySerial() noexcept { return g_serial; }
std::int64_t CurrentDay() noexcept { return g_day; }
DWORD DayThreadId() noexcept { return g_mainTid; }
std::int64_t DayClockCallbackTicks() noexcept { return g_callbackTicks; }

}  // namespace sb
