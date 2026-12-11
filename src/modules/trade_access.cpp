// trade_access (prototype, off by default): the list of trade nodes a country has access to (0x38B070), made with one
// pass over the country's agreements instead of a search for every country in every node (trade_access_core.hpp).
// It writes the list in the room the game's vector has; where that is too small, the game's own function runs.
//
// "verify" runs the game's function every time, makes the list beside it and compares the two node by node; it also
// times both. "on" does that for every 256th list and goes back to the game's function for good after a difference.
// In verify trade_access.tsv gets the counters every 5 s.
#include "modules.hpp"
#include "../file_write.hpp"
#include "trade_access_core.hpp"

#include <sstream>
#include <string>

extern "C" {
// requests = lists, hits = made by the module, skips = left to the game, verifications = lists compared with the
// game's, mismatches = those that differed; cacheDisabled = 1 after a difference in "on"; mode = 1 on / 2 verify.
__declspec(dllexport) sb::Stats EU4SB_TradeAccessStats = SB_STATS_INIT;
}

namespace {

namespace ta = sb::trade_access;
using ta::Byte;

constexpr DWORD kWriteEveryMs = 5000;
constexpr LONG64 kCheckEvery = 256;
constexpr std::int64_t kRoom = 512;  // for the check's list

anvil::HookOf<sym::trade_access> g_hook;
decltype(g_hook.next_pointer()) g_next = nullptr;
sym::Types::trade_access_first::Pointer g_first = nullptr;
const Byte* const* g_state = nullptr;

bool g_verifyOnly = false;
volatile LONG64 g_sequence = 0;
volatile LONG64 g_ourTicks = 0, g_gameTicks = 0, g_nodes = 0;
std::wstring* g_dir = nullptr;
std::int64_t g_ticksPerSecond = 1;

const Byte* First() {
    return static_cast<const Byte*>(g_first());
}

// The game's list, and the module's beside it.
void Check(void* country) {
    sb::Stats& s = EU4SB_TradeAccessStats;
    const auto* c = static_cast<const Byte*>(country);
    const Byte* ours[kRoom];
    const LONG64 start = sb::Ticks();
    const std::int64_t n = ta::List(c, *g_state, First(), ours, kRoom);
    const LONG64 middle = sb::Ticks();
    g_next(country);
    const LONG64 end = sb::Ticks();
    if (g_verifyOnly) {
        InterlockedExchangeAdd64(&g_ourTicks, middle - start);
        InterlockedExchangeAdd64(&g_gameTicks, end - middle);
    }
    if (n < 0) {
        InterlockedIncrement64(&s.skips);
        return;
    }
    InterlockedIncrement64(&s.verifications);
    const auto* const* game = ta::At<const Byte* const*>(c, ta::kList);
    const std::int64_t theirs = ta::At<const Byte* const*>(c, ta::kList + 8) - game;
    InterlockedExchangeAdd64(&g_nodes, theirs);
    if (theirs == n && (n == 0 || std::memcmp(game, ours, static_cast<std::size_t>(n) * sizeof(void*)) == 0)) return;
    if (InterlockedIncrement64(&s.mismatches) <= 8) {
        sb::Log(ANVIL_LOG_WARNING, "trade_access: country %d: the game's list has %lld nodes, the module's %lld%s",
                ta::Index(ta::At<std::uint64_t>(c, 0x20)), static_cast<long long>(theirs), static_cast<long long>(n),
                g_verifyOnly ? "" : "; back to the game's function");
    }
    if (!g_verifyOnly) InterlockedExchange(&s.cacheDisabled, 1);
}

void SB_TradeAccess(void* country) {
    sb::Stats& s = EU4SB_TradeAccessStats;
    const Byte* state = *g_state;
    if (s.cacheDisabled != 0 || state == nullptr) {
        g_next(country);
        return;
    }
    InterlockedIncrement64(&s.requests);
    if (g_verifyOnly || InterlockedIncrement64(&g_sequence) % kCheckEvery == 0) {
        Check(country);
        return;
    }
    auto* c = static_cast<Byte*>(country);
    const auto* const* begin = ta::At<const Byte* const*>(c, ta::kList);
    const auto* const* room = ta::At<const Byte* const*>(c, ta::kList + 16);
    const std::int64_t n = ta::List(c, state, First(), const_cast<const Byte**>(begin), room - begin);
    if (n < 0) {
        InterlockedIncrement64(&s.skips);
        g_next(country);  // it starts from an empty list
        return;
    }
    const auto* const* end = begin + n;
    std::memcpy(c + ta::kList + 8, &end, sizeof end);
    InterlockedIncrement64(&s.hits);
}

void WriteFile() {
    const sb::Stats& s = EU4SB_TradeAccessStats;
    const double us = 1e6 / static_cast<double>(g_ticksPerSecond);
    try {
        std::ostringstream out;
        out << "mode\tlists\tmade\tleft_to_game\tverifications\tmismatches\tdisabled\tnodes\tmodule_us\tgame_us\n"
            << (g_verifyOnly ? "verify" : "on") << "\t" << s.requests << "\t" << s.hits << "\t" << s.skips << "\t"
            << s.verifications << "\t" << s.mismatches << "\t" << s.cacheDisabled << "\t" << g_nodes << "\t"
            << static_cast<double>(g_ourTicks) * us << "\t" << static_cast<double>(g_gameTicks) * us << "\n";
        sb::ReplaceFileWith(*g_dir + L"\\trade_access.tsv", out.str());
    } catch (...) {
    }
}

DWORD WINAPI WriterThread(void*) {
    LONG64 written = -1;
    for (;;) {
        Sleep(kWriteEveryMs);
        const LONG64 now = EU4SB_TradeAccessStats.requests;
        if (now != written) {
            written = now;
            WriteFile();
        }
    }
}

void Request(anvil::Host& host) {
    host.hook(g_hook, sym::trade_access, &SB_TradeAccess);
    g_next = g_hook.next_pointer();
}

}  // namespace

namespace sb {

bool InstallTradeAccess(anvil::Host& host, Mode mode) {
    if (mode == Mode::Off) return false;
    g_verifyOnly = mode == Mode::Verify;
    try {
        g_dir = new std::wstring(host.data_dir().wstring());
    } catch (...) {
        return false;
    }
    LARGE_INTEGER frequency;
    QueryPerformanceFrequency(&frequency);
    g_ticksPerSecond = frequency.QuadPart;
    // Pinned for what the rows hold (trade_access_core.hpp), not hooked.
    if (host.address(sym::relation_rows_made) == nullptr) return false;
    g_first = host.function(sym::trade_access_first);
    g_state = host.data(sym::trade_access_state);
    Undo undo;
    undo.add(g_hook);
    Request(host);
    undo.keep();
    InterlockedExchange(&EU4SB_TradeAccessStats.mode, g_verifyOnly ? 2 : 1);
    InterlockedExchange(&EU4SB_TradeAccessStats.initialized, 1);
    if (g_verifyOnly) {
        HANDLE thread = CreateThread(nullptr, 0, WriterThread, nullptr, 0, nullptr);
        if (thread != nullptr) {
            SetThreadDescription(thread, L"bellows trade_access writer");
            CloseHandle(thread);
        }
    }
    Log(ANVIL_LOG_INFO, "trade_access: %s the lists of trade nodes with access",
        g_verifyOnly ? "checking" : "making");
    return true;
}

// The lab's in-process switch (lab_ab.cpp), "on" only. The module keeps nothing between lists: nothing to forget.
bool SwitchTradeAccess(anvil::Host& host, bool on) {
    if (!on) {
        g_hook.remove();
        return true;
    }
    Request(host);
    return true;
}

}  // namespace sb
