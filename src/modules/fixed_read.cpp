// fixed_read: reads a token as a fixed-point number (0x170F620) without the C runtime's sscanf, for the plain
// decimal texts that make up nearly all of them (fixed_read_core.hpp); everything else goes to the game's code.
//
// An entry hook through Anvil's chain, on for the whole session: start-up, the main menu and every save load.
// "on" also runs the game's code for every 256th text it answers on a thread and compares, and goes back to the
// game's code for good after a difference. "verify" runs the game's code on every call, returns its answer and
// counts the differences; it also times the game's code on the texts Parse answers, and logs the first texts that
// go to the game. A background thread writes the counters every 5 s to fixed_read.tsv in the data directory.
#include "fixed_read_core.hpp"
#include "../file_write.hpp"
#include "modules.hpp"

#include <sstream>
#include <string>

extern "C" {
// requests = calls, hits = answered here, misses = sent to the game (outside the subset), verifications = answers
// compared with the game's, mismatches = differences, cacheDisabled = 1 after a difference, mode = 1 on / 2 verify.
// In "on" the calls are added per thread in steps of 256, so they lag by up to 255 per thread.
__declspec(dllexport) sb::Stats EU4SB_FixedReadStats = SB_STATS_INIT;
}

namespace {

anvil::HookOf<sym::fixed_read> g_hook;
decltype(g_hook.next_pointer()) g_next = nullptr;
bool g_verifyOnly = false;
std::wstring* g_dir = nullptr;
volatile LONG64 g_gameTicks = 0;       // verify: time in the game's code on the texts Parse answers
volatile LONG g_loggedMisses = 0;      // verify: texts sent to the game logged so far
volatile LONG g_loggedMismatches = 0;  // differences logged so far
constexpr LONG kLogMisses = 40;
constexpr LONG kLogMismatches = 20;
constexpr std::uint32_t kFlushEvery = 256;
constexpr std::uint32_t kCheckEvery = 256;  // a power of two
constexpr DWORD kWriteEveryMs = 5000;

struct Local {
    std::uint32_t calls = 0;
    std::uint32_t hits = 0;
    std::uint32_t answered = 0;  // the sampling sequence, never reset
};
thread_local Local t_local;

const char* Text(const void* token) noexcept { return static_cast<const char*>(token) + sb::fixed_read::kTokenText; }

void Count(Local& local, bool hit) noexcept {
    ++local.calls;
    local.hits += hit ? 1 : 0;
    if (local.calls < kFlushEvery) return;
    sb::Stats& s = EU4SB_FixedReadStats;
    InterlockedAdd64(&s.requests, local.calls);
    InterlockedAdd64(&s.hits, local.hits);
    InterlockedAdd64(&s.misses, local.calls - local.hits);
    local.calls = local.hits = 0;
}

void NoteMismatch(const char* text, bool gameRead, std::int32_t game, std::int32_t ours) noexcept {
    InterlockedIncrement64(&EU4SB_FixedReadStats.mismatches);
    if (InterlockedIncrement(&g_loggedMismatches) <= kLogMismatches)
        sb::Log(ANVIL_LOG_WARNING, "fixed_read: \"%.48s\": the game read %s%d, Bellows %d", text,
                gameRead ? "" : "nothing (false), ", gameRead ? game : 0, ours);
}

bool VerifyCall(const void* token, std::int32_t* out) noexcept {
    sb::Stats& s = EU4SB_FixedReadStats;
    InterlockedIncrement64(&s.requests);
    const char* text = Text(token);
    std::int32_t ours = 0;
    if (!sb::fixed_read::Parse(text, ours)) {
        InterlockedIncrement64(&s.misses);
        if (InterlockedIncrement(&g_loggedMisses) <= kLogMisses)
            sb::Log(ANVIL_LOG_INFO, "fixed_read: to the game: \"%.48s\"", text);
        return g_next(token, out);
    }
    InterlockedIncrement64(&s.hits);
    const LONG64 start = sb::Ticks();
    const bool read = g_next(token, out);
    InterlockedExchangeAdd64(&g_gameTicks, sb::Ticks() - start);
    InterlockedIncrement64(&s.verifications);
    if (!read || *out != ours) NoteMismatch(text, read, *out, ours);
    return read;
}

bool Detour(const void* token, std::int32_t* out) noexcept {
    if (g_verifyOnly) return VerifyCall(token, out);
    if (EU4SB_FixedReadStats.cacheDisabled != 0) return g_next(token, out);
    Local& local = t_local;
    const char* text = Text(token);
    std::int32_t ours = 0;
    if (!sb::fixed_read::Parse(text, ours)) {
        Count(local, false);
        return g_next(token, out);
    }
    Count(local, true);
    if ((++local.answered & (kCheckEvery - 1)) == 0) {
        std::int32_t game = *out;
        const bool read = g_next(token, &game);
        InterlockedIncrement64(&EU4SB_FixedReadStats.verifications);
        if (!read || game != ours) {
            NoteMismatch(text, read, game, ours);
            if (InterlockedExchange(&EU4SB_FixedReadStats.cacheDisabled, 1) == 0)
                sb::Log(ANVIL_LOG_WARNING, "fixed_read: a difference from the game's reading; back to the game's code");
            if (read) *out = game;
            return read;
        }
    }
    *out = ours;
    return true;
}

void WriteFile() {
    const sb::Stats& s = EU4SB_FixedReadStats;
    try {
        std::ostringstream out;
        out << "mode\tcalls\tanswered\tto_game\tcompared\tmismatches\tdisabled\tgame_ms\n"
            << (g_verifyOnly ? "verify" : "on") << "\t" << s.requests << "\t" << s.hits << "\t" << s.misses << "\t"
            << s.verifications << "\t" << s.mismatches << "\t" << s.cacheDisabled << "\t"
            << sb::TicksToMs(g_gameTicks) << "\n";
        sb::ReplaceFileWith(*g_dir + L"\\fixed_read.tsv", out.str());
    } catch (...) {
    }
}

DWORD WINAPI WriterThread(void*) {
    LONG64 written = -1;
    for (;;) {
        Sleep(kWriteEveryMs);
        const LONG64 now = EU4SB_FixedReadStats.requests + EU4SB_FixedReadStats.mismatches;
        if (now != written) {
            written = now;
            WriteFile();
        }
    }
}

}  // namespace

namespace sb {

bool InstallFixedRead(anvil::Host& host, Mode mode) {
    if (mode == Mode::Off) return false;
    g_verifyOnly = mode == Mode::Verify;
    try {
        g_dir = new std::wstring(host.data_dir().wstring());
    } catch (...) {
        return false;
    }
    Undo undo;
    host.hook(g_hook, sym::fixed_read, &Detour);
    undo.add(g_hook);
    g_next = g_hook.next_pointer();
    undo.keep();
    InterlockedExchange(&EU4SB_FixedReadStats.mode, g_verifyOnly ? 2 : 1);
    InterlockedExchange(&EU4SB_FixedReadStats.initialized, 1);
    HANDLE thread = CreateThread(nullptr, 0, WriterThread, nullptr, 0, nullptr);
    if (thread != nullptr) {
        SetThreadDescription(thread, L"bellows fixed_read writer");
        CloseHandle(thread);
    }
    Log(ANVIL_LOG_INFO, "fixed_read: %s plain decimal fixed-point texts without sscanf, for the whole session",
        g_verifyOnly ? "verifying" : "reading");
    return true;
}

void ReportFixedRead() {
    LogStats("fixed_read", EU4SB_FixedReadStats);
    if (g_verifyOnly) Log(ANVIL_LOG_INFO, "fixed_read: %.1f ms in the game's code on the texts compared", TicksToMs(g_gameTicks));
}

}  // namespace sb
