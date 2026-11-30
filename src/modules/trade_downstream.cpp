// port_table's second hook: the trade-node downstream test 0xB5BD90 answered by a walk of the same links that
// enters each node once (trade_downstream_core.hpp), instead of the game's depth-first walk that enters a node
// once per path to it. Its callers are the AI's merchant placement and the best trade capital.
//
// It shares port_table's switch and check. "verify" runs the game's function on every call the walk can answer
// and returns the game's answer, counting the calls where the walk differed. "on" answers from the walk and
// compares every 1024th such call of a thread with the game's function, going back to the game's function for
// good after a difference. The walk reads the live graph on every call, so nothing goes stale; every call it
// cannot answer (see Downstream) goes to the game's function. A background thread writes the counters every 5 s
// to trade_downstream.tsv in the data directory.
#include "modules.hpp"
#include "../file_write.hpp"
#include "trade_downstream_core.hpp"

#include <sstream>
#include <string>

extern "C" {
// requests = calls (counted in steps of 4096 per thread), hits = calls answered by the table, skips = calls left
// to the game's function, verifications = calls compared, mismatches = differences, cacheDisabled = 1 after a
// difference in "on", mode = 1 on / 2 verify.
__declspec(dllexport) sb::Stats EU4SB_TradeDownstreamStats = SB_STATS_INIT;
}

namespace {

namespace trade = sb::trade;

using DownstreamFn = bool (*)(const void* unused, const void* a, const void* b, const void* manager);

constexpr LONG64 kFlushEvery = 4096;
constexpr DWORD kWriteEveryMs = 5000;

anvil::HookOf<sym::trade_downstream> g_hook;
DownstreamFn g_next = nullptr;
bool g_verifyOnly = false;
volatile LONG64 g_visited = 0, g_gameTicks = 0;
std::wstring* g_dir = nullptr;

struct ThreadCounters {
    LONG64 calls = 0, hits = 0, skips = 0;
};
thread_local ThreadCounters t_counters;
thread_local trade::Walk t_walk;

void Flush(ThreadCounters& c) {
    InterlockedExchangeAdd64(&EU4SB_TradeDownstreamStats.requests, c.calls);
    InterlockedExchangeAdd64(&EU4SB_TradeDownstreamStats.hits, c.hits);
    InterlockedExchangeAdd64(&EU4SB_TradeDownstreamStats.skips, c.skips);
    InterlockedExchangeAdd64(&g_visited, static_cast<LONG64>(t_walk.visited));
    t_walk.visited = 0;
    c = {};
}

bool Detour(const void* unused, const void* a, const void* b, const void* managerPtr) {
    ThreadCounters& c = t_counters;
    if (++c.calls >= kFlushEvery) Flush(c);
    if (EU4SB_TradeDownstreamStats.cacheDisabled != 0 || a == nullptr || managerPtr == nullptr) {
        ++c.skips;
        return g_next(unused, a, b, managerPtr);
    }
    int answer = -1;
    try {
        answer = trade::Downstream(static_cast<const unsigned char*>(managerPtr), a, b, t_walk);
    } catch (...) {
        answer = -1;  // the scratch could not grow
    }
    if (answer < 0) {
        ++c.skips;
        return g_next(unused, a, b, managerPtr);
    }
    if (!g_verifyOnly && (c.calls & 1023) != 0) {
        ++c.hits;
        return answer != 0;
    }
    LONG64 start = sb::Ticks();
    const bool game = g_next(unused, a, b, managerPtr);
    InterlockedExchangeAdd64(&g_gameTicks, sb::Ticks() - start);
    InterlockedIncrement64(&EU4SB_TradeDownstreamStats.verifications);
    if (game != (answer != 0)) {
        InterlockedIncrement64(&EU4SB_TradeDownstreamStats.mismatches);
        if (!g_verifyOnly && InterlockedExchange(&EU4SB_TradeDownstreamStats.cacheDisabled, 1) == 0)
            sb::Log(ANVIL_LOG_WARNING, "port_table: a downstream test differed from the game's; back to the game's walk");
    }
    if (!g_verifyOnly) ++c.hits;
    return game;
}

void WriteFile() {
    const sb::Stats& s = EU4SB_TradeDownstreamStats;
    try {
        std::ostringstream out;
        const double ms = sb::TicksToMs(1);
        out << "mode\trequests\thits\tskips\tverifications\tmismatches\tdisabled\tvisited\tgame_ms\n"
            << (g_verifyOnly ? "verify" : "on") << "\t" << s.requests << "\t" << s.hits << "\t" << s.skips << "\t"
            << s.verifications << "\t" << s.mismatches << "\t" << s.cacheDisabled << "\t" << g_visited << "\t"
            << g_gameTicks * ms << "\n";
        sb::ReplaceFileWith(*g_dir + L"\\trade_downstream.tsv", out.str());
    } catch (...) {
    }
}

DWORD WINAPI WriterThread(void*) {
    LONG64 written = -1;
    for (;;) {
        Sleep(kWriteEveryMs);
        const LONG64 now = EU4SB_TradeDownstreamStats.requests + EU4SB_TradeDownstreamStats.verifications;
        if (now != written) {
            written = now;
            WriteFile();
        }
    }
}

}  // namespace

namespace sb {

bool InstallTradeDownstream(anvil::Host& host, Mode mode) {
    if (mode == Mode::Off) return false;
    g_verifyOnly = mode == Mode::Verify;
    try {
        g_dir = new std::wstring(host.data_dir().wstring());
    } catch (...) {
        return false;
    }
    host.hook(g_hook, sym::trade_downstream, &Detour);
    g_next = g_hook.next_pointer();
    InterlockedExchange(&EU4SB_TradeDownstreamStats.mode, g_verifyOnly ? 2 : 1);
    InterlockedExchange(&EU4SB_TradeDownstreamStats.initialized, 1);
    HANDLE thread = CreateThread(nullptr, 0, WriterThread, nullptr, 0, nullptr);
    if (thread != nullptr) {
        SetThreadDescription(thread, L"bellows trade_downstream writer");
        CloseHandle(thread);
    }
    Log(ANVIL_LOG_INFO, "port_table: %s trade-node downstream tests with a walk that enters each node once",
        g_verifyOnly ? "verifying" : "answering");
    return true;
}

void ReportTradeDownstream() {
    Flush(t_counters);
    WriteFile();
    LogStats("port_table downstream", EU4SB_TradeDownstreamStats);
}

}  // namespace sb
