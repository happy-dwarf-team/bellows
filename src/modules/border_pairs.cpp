// port_table's second part, border_distance_pairs (a prototype, off by default): the all-country pass of
// 0x7760B0 (a save's load, the game data setup after it, a multiplayer resync) works out each pair of countries'
// border distance once instead of twice. border_pairs_core.hpp gives the reason it ends with the same rows.
//
// A hook on the entry of 0x2D0B30 knows a call of the pass by its return address (+0x3C in the pinned loop of
// 0x7760B0) and its turn by the pass's order (sb::border::Turn). For a turn i >= 1 a mid hook at the store of
// the inner loop's count (0x2D1188, mov [rsp+0x70], r15) lowers r15 from the list's length to i, so the loop
// stops before the countries a later turn writes again. Calls from elsewhere (a country's daily update after a
// border change, a new country) and turn 0 run whole.
//
// It shares port_table's switch and check. "verify" runs each pass so and then the game's function once more
// for every country of the list in order, unchanged, and compares both rows of every country with what the pass
// left; the game's rows stay. "on" does that for every 16th pass and runs every later pass whole after a
// difference. A background thread writes the counters every 5 s to border_pairs.tsv in the data directory.
#include "modules.hpp"
#include "../file_write.hpp"
#include "border_pairs_core.hpp"

#include <intrin.h>

#include <algorithm>
#include <cstring>
#include <sstream>
#include <string>
#include <vector>

extern "C" {
// requests = calls of 0x2D0B30, hits = turns whose inner loop was cut, skips = calls run whole (not from the
// pass, turn 0, or after a difference), misses = passes completed, verifications = passes compared,
// mismatches = passes whose rows differed, duplicateKeys = cells that differed, cacheDisabled = 1 after a
// difference in "on", mode = 1 on / 2 verify.
__declspec(dllexport) sb::Stats EU4SB_BorderPairsStats = SB_STATS_INIT;
}

namespace {

namespace border = sb::border;

using UpdateFn = void (*)(void* country, std::uint8_t flag);

constexpr DWORD kWriteEveryMs = 5000;
constexpr LONG64 kCheckEvery = 16;  // passes; "on" compares every 16th

anvil::HookOf<sym::border_distance_update> g_hook;
anvil::Change g_count;
UpdateFn g_next = nullptr;
std::uintptr_t g_passReturn = 0;
const unsigned char* const* g_state = nullptr;
std::size_t g_countriesBegin = 0, g_countriesEnd = 0;
std::size_t g_rowBegin = 0, g_rowEnd = 0, g_row2Begin = 0, g_row2End = 0;
bool g_verifyOnly = false;
volatile LONG64 g_passSequence = 0;
volatile LONG64 g_passTicks = 0, g_gameTicks = 0, g_cells = 0, g_turns = 0;
std::wstring* g_dir = nullptr;

// The pass runs on the main thread; everything here belongs to the thread that runs it.
struct ThreadState {
    border::Pass pass;
    std::int64_t expected = 0;  // the list's length the call saw: the r15 the mid hook may lower
    std::int64_t bound = 0;     // 0: leave r15
    bool checkPass = false;
    LONG64 passStart = 0;
};
thread_local ThreadState t_state;

template <class T> T At(const void* base, std::size_t offset) {
    T value;
    std::memcpy(&value, static_cast<const unsigned char*>(base) + offset, sizeof(T));
    return value;
}

void AtCount(anvil::Cpu& cpu) noexcept {
    ThreadState& s = t_state;
    if (s.bound == 0) return;
    if (static_cast<std::int64_t>(cpu.r15) == s.expected) {
        cpu.r15 = static_cast<std::uintptr_t>(s.bound);
        InterlockedIncrement64(&EU4SB_BorderPairsStats.hits);
    } else {
        InterlockedIncrement64(&EU4SB_BorderPairsStats.skips);  // another count than the list's: left
    }
    s.bound = 0;  // one inner loop per call
}

using Row = std::vector<std::uint16_t>;

void ReadRow(const void* country, std::size_t beginAt, std::size_t endAt, Row& out) {
    const auto* begin = At<const std::uint16_t*>(country, beginAt);
    const auto* end = At<const std::uint16_t*>(country, endAt);
    out.assign(begin, begin != nullptr && end > begin ? end : begin);
}

LONG64 Differences(const Row& a, const Row& b) {
    LONG64 diff = a.size() > b.size() ? static_cast<LONG64>(a.size() - b.size()) : static_cast<LONG64>(b.size() - a.size());
    const std::size_t n = std::min(a.size(), b.size());
    for (std::size_t k = 0; k < n; ++k) diff += a[k] != b[k] ? 1 : 0;
    return diff;
}

// After the pass: the game's function once more for every country in list order, unchanged; then the rows.
void Check(const void* const* countries, std::size_t count, std::uint8_t flag) {
    std::vector<Row> rows(count * 2);
    for (std::size_t k = 0; k < count; ++k) {
        ReadRow(countries[k], g_rowBegin, g_rowEnd, rows[2 * k]);
        ReadRow(countries[k], g_row2Begin, g_row2End, rows[2 * k + 1]);
    }
    const LONG64 start = sb::Ticks();
    for (std::size_t k = 0; k < count; ++k) g_next(const_cast<void*>(countries[k]), flag);
    InterlockedExchangeAdd64(&g_gameTicks, sb::Ticks() - start);
    LONG64 diff = 0, cells = 0;
    Row game;
    for (std::size_t k = 0; k < count; ++k) {
        ReadRow(countries[k], g_rowBegin, g_rowEnd, game);
        diff += Differences(rows[2 * k], game);
        cells += static_cast<LONG64>(game.size());
        ReadRow(countries[k], g_row2Begin, g_row2End, game);
        diff += Differences(rows[2 * k + 1], game);
        cells += static_cast<LONG64>(game.size());
    }
    InterlockedExchangeAdd64(&g_cells, cells);
    InterlockedIncrement64(&EU4SB_BorderPairsStats.verifications);
    if (diff != 0) {
        InterlockedIncrement64(&EU4SB_BorderPairsStats.mismatches);
        InterlockedExchangeAdd64(&EU4SB_BorderPairsStats.duplicateKeys, diff);
        if (!g_verifyOnly && InterlockedExchange(&EU4SB_BorderPairsStats.cacheDisabled, 1) == 0) {
            sb::Log(ANVIL_LOG_WARNING, "port_table: a border distance pass differed from the game's; passes run whole");
        }
    }
}

void Detour(void* country, std::uint8_t flag) {
    InterlockedIncrement64(&EU4SB_BorderPairsStats.requests);
    if (reinterpret_cast<std::uintptr_t>(_ReturnAddress()) != g_passReturn) {
        InterlockedIncrement64(&EU4SB_BorderPairsStats.skips);
        return g_next(country, flag);
    }
    ThreadState& s = t_state;
    const unsigned char* state = *g_state;
    const auto* begin = At<const void* const*>(state, g_countriesBegin);
    const auto* end = At<const void* const*>(state, g_countriesEnd);
    const std::size_t turn = border::Turn(s.pass, begin, end, country);
    const auto count = static_cast<std::int64_t>(end - begin);
    if (turn == 0) {
        s.checkPass = g_verifyOnly || (InterlockedIncrement64(&g_passSequence) & (kCheckEvery - 1)) == 0;
        s.passStart = sb::Ticks();
    }
    if (turn != border::kNoTurn) InterlockedIncrement64(&g_turns);
    const std::int64_t bound = EU4SB_BorderPairsStats.cacheDisabled != 0 ? count : border::Bound(turn, count);
    s.expected = count;
    s.bound = bound < count ? bound : 0;
    if (s.bound == 0) InterlockedIncrement64(&EU4SB_BorderPairsStats.skips);
    g_next(country, flag);
    s.bound = 0;  // when the call had no inner loop (an early return), nothing used it
    if (turn == border::kNoTurn || turn + 1 != static_cast<std::size_t>(count)) return;
    InterlockedExchangeAdd64(&g_passTicks, sb::Ticks() - s.passStart);
    InterlockedIncrement64(&EU4SB_BorderPairsStats.misses);
    if (s.checkPass) {
        s.checkPass = false;
        try {
            Check(begin, static_cast<std::size_t>(count), flag);
        } catch (...) {
            // Only the copies of the rows allocate; the game's rows are whatever its calls left.
        }
    }
}

void WriteFile() {
    const sb::Stats& s = EU4SB_BorderPairsStats;
    try {
        std::ostringstream out;
        const double ms = sb::TicksToMs(1);
        out << "mode\tcalls\tturns\tcut\twhole\tpasses\tpass_ms\tverifications\tmismatches\tcells\tdiffering_cells\t"
               "game_pass_ms\tdisabled\n"
            << (g_verifyOnly ? "verify" : "on") << "\t" << s.requests << "\t" << g_turns << "\t" << s.hits << "\t"
            << s.skips << "\t" << s.misses << "\t" << g_passTicks * ms << "\t" << s.verifications << "\t"
            << s.mismatches << "\t" << g_cells << "\t" << s.duplicateKeys << "\t" << g_gameTicks * ms << "\t"
            << s.cacheDisabled << "\n";
        sb::ReplaceFileWith(*g_dir + L"\\border_pairs.tsv", out.str());
    } catch (...) {
    }
}

DWORD WINAPI WriterThread(void*) {
    LONG64 written = -1;
    for (;;) {
        Sleep(kWriteEveryMs);
        const LONG64 now = EU4SB_BorderPairsStats.requests + EU4SB_BorderPairsStats.verifications;
        if (now != written) {
            written = now;
            WriteFile();
        }
    }
}

}  // namespace

namespace sb {

// border_distance_pairs (off by default): set before the modules install.
bool g_borderPairsWanted = false;

void SetBorderPairs(bool on) { g_borderPairsWanted = on; }

bool InstallBorderPairs(anvil::Host& host, Mode mode) {
    if (mode == Mode::Off || !g_borderPairsWanted) return false;
    g_verifyOnly = mode == Mode::Verify;
    try {
        g_dir = new std::wstring(host.data_dir().wstring());
    } catch (...) {
        return false;
    }
    g_state = host.data(sym::border_game_state);
    g_countriesBegin = static_cast<std::size_t>(host.value(sym::border_distance_setup, "countries_begin"));
    g_countriesEnd = static_cast<std::size_t>(host.value(sym::border_distance_setup, "countries_end"));
    g_rowBegin = static_cast<std::size_t>(host.value(sym::border_distance_rows, "row_begin"));
    g_rowEnd = static_cast<std::size_t>(host.value(sym::border_distance_rows, "row_end"));
    g_row2Begin = static_cast<std::size_t>(host.value(sym::border_distance_rows, "row2_begin"));
    g_row2End = static_cast<std::size_t>(host.value(sym::border_distance_rows, "row2_end"));
    // The loop's reload and step, which the lowered count must reach; pinned, not hooked.
    (void)host.address(sym::border_distance_reload);
    (void)host.address(sym::border_distance_next);
    g_passReturn = reinterpret_cast<std::uintptr_t>(host.address(sym::border_distance_pass)) + 0x3C;
    Undo undo;
    g_count = host.mid_hook(sym::border_distance_count, &AtCount);
    undo.add(g_count);
    host.hook(g_hook, sym::border_distance_update, &Detour);
    g_next = g_hook.next_pointer();
    undo.keep();
    InterlockedExchange(&EU4SB_BorderPairsStats.mode, g_verifyOnly ? 2 : 1);
    InterlockedExchange(&EU4SB_BorderPairsStats.initialized, 1);
    HANDLE thread = CreateThread(nullptr, 0, WriterThread, nullptr, 0, nullptr);
    if (thread != nullptr) {
        SetThreadDescription(thread, L"bellows border_pairs writer");
        CloseHandle(thread);
    }
    Log(ANVIL_LOG_INFO, "port_table: %s each pair's border distance once in the all-country pass",
        g_verifyOnly ? "verifying" : "working out");
    return true;
}

void ReportBorderPairs() {
    if (g_dir == nullptr) return;  // not installed (border_distance_pairs off, or port_table off)
    WriteFile();
    LogStats("port_table border pairs", EU4SB_BorderPairsStats);
}

}  // namespace sb
