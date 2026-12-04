// save_checksum (prototype, off by default): the save checksum 0x171F3F0 on several threads, with the game's value.
//
// 0x171F3F0 sums a memory file's bytes (the inline buffer, then the vector's) into a 32-bit value. The game takes it
// over the whole gamestate when it writes a save (the value of its trailing checksum line, through 0x14E3390), twice
// over the unzipped gamestate when it loads one (0x97500, once per load step) and over the file on disk when a game
// is hosted (0xD7AAD0). On a large save that is a quarter of a second or more of one thread per pass.
// save_checksum_core.hpp says why the parallel sums are the game's.
//
// Hooks the entry of 0x171F3F0. The module does what the function does: it rewinds the file through the same
// virtual slot, sums the same bytes and moves the position by the same amount, and answers the same value.
//
// "verify" also runs the game's function after the module's on every call (it rewinds as well, so it sees what
// the module saw), answers with the game's value and position and counts differences. "on" does that for every
// 16th call and goes back to the game's function for good after a difference. Each call adds a row to
// save_checksum.tsv in the data directory.
#include "save_checksum_core.hpp"
#include "modules.hpp"

#include <algorithm>
#include <bit>
#include <cstdio>
#include <mutex>
#include <string>

extern "C" {
// requests = calls, hits = calls answered by the module, skips = calls left to the game (after a difference),
// verifications = calls compared with the game's function, mismatches = comparisons that differed,
// cacheDisabled = 1 after a difference in "on", mode = 1 on / 2 verify.
__declspec(dllexport) sb::Stats EU4SB_SaveChecksumStats = SB_STATS_INIT;
}

namespace {

namespace sc = sb::save_checksum;
using ChecksumFn = std::uint32_t (*)(void* file, int count);

anvil::HookOf<sym::save_checksum> g_hook;
ChecksumFn g_game = nullptr;
bool g_verifyOnly = false;
volatile LONG64 g_checkSequence = 0;
std::size_t g_vectorOffset = 0, g_inlineLengthOffset = 0, g_inlineDataOffset = 0, g_positionOffset = 0,
            g_rewindSlot = 0, g_vectorEndOffset = 0;
std::wstring* g_dir = nullptr;
std::mutex* g_fileLock = nullptr;
constexpr LONG64 kCheckEvery = 16;

unsigned Threads() {
    DWORD_PTR process = 0, system = 0;
    const unsigned cpus = GetProcessAffinityMask(GetCurrentProcess(), &process, &system) ? std::popcount(process) : 1;
    return std::clamp(cpus, 1u, 8u);
}

struct Row {
    const char* path = "module";
    std::int32_t count = 0;
    std::uint32_t bytes = 0;
    unsigned threads = 1;
    std::size_t chunks = 0, met = 0, replayed = 0;
    LONG64 moduleTicks = 0, gameTicks = 0;
    bool compared = false, mismatch = false;
};

void AppendRow(const Row& row) {
    try {
        std::lock_guard lock(*g_fileLock);
        const std::wstring path = *g_dir + L"\\save_checksum.tsv";
        const bool fresh = GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES;
        FILE* file = nullptr;
        if (_wfopen_s(&file, path.c_str(), L"ab") != 0 || file == nullptr) return;
        if (fresh)
            std::fputs("time\tmode\tpath\tcount\tbytes\tthreads\tchunks\tmet\treplayed\tmodule_ms\tgame_ms\tcompared\tmismatch\n", file);
        SYSTEMTIME t;
        GetLocalTime(&t);
        const double ms = sb::TicksToMs(1);
        std::fprintf(file, "%04u-%02u-%02u %02u:%02u:%02u.%03u\t%s\t%s\t%d\t%u\t%u\t%zu\t%zu\t%zu\t%.3f\t%.3f\t%d\t%d\n",
                     t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, t.wMilliseconds,
                     g_verifyOnly ? "verify" : "on", row.path, row.count, row.bytes, row.threads, row.chunks, row.met,
                     row.replayed, row.moduleTicks * ms, row.gameTicks * ms, row.compared ? 1 : 0, row.mismatch ? 1 : 0);
        std::fclose(file);
    } catch (...) {
    }
}

std::uint32_t Position(void* file) { return sb::Read<std::uint32_t>(file, g_positionOffset); }

// 0x171F3F0's work, with the sums of save_checksum_core.hpp.
std::uint32_t Sum(void* file, int count, Row& row) {
    const auto vector = sb::Read<const std::uint8_t*>(file, g_vectorOffset);
    std::int32_t vectorLength = 0;
    const std::uint8_t* vectorData = nullptr;
    if (vector != nullptr) {
        vectorData = sb::Read<const std::uint8_t*>(vector, 0);
        const auto end = sb::Read<std::uint32_t>(vector, g_vectorEndOffset);
        vectorLength = static_cast<std::int32_t>(end - static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(vectorData)));
    }
    const auto inlineLength = sb::Read<std::int32_t>(file, g_inlineLengthOffset);
    const sc::Plan plan = sc::MakePlan(count, inlineLength, vector != nullptr, vectorLength);
    // The rewind, through the file's own slot as the game calls it.
    reinterpret_cast<void (*)(void*)>((*static_cast<void***>(file))[g_rewindSlot / 8])(file);
    const unsigned threads = Threads();
    sc::State s{};
    sc::Run run;
    if (plan.first > 0) {
        s = sc::Parallel(sb::Read<const std::uint8_t*>(file, g_inlineDataOffset), plan.first, s, threads, &run);
        row.chunks += run.chunks, row.met += run.met, row.replayed += run.replayed;
        row.threads = std::max(row.threads, run.threads);
    }
    if (plan.second > 0) {
        s = sc::Parallel(vectorData, plan.second, s, threads, &run);
        row.chunks += run.chunks, row.met += run.met, row.replayed += run.replayed;
        row.threads = std::max(row.threads, run.threads);
    }
    std::uint32_t position = Position(file) + plan.positionAdd;
    std::memcpy(static_cast<std::uint8_t*>(file) + g_positionOffset, &position, sizeof position);
    row.bytes = plan.first + plan.second;
    return s.Value();
}

std::uint32_t SaveChecksumDetour(void* file, int count) {
    InterlockedIncrement64(&EU4SB_SaveChecksumStats.requests);
    if (EU4SB_SaveChecksumStats.cacheDisabled != 0) {
        InterlockedIncrement64(&EU4SB_SaveChecksumStats.skips);
        return g_game(file, count);
    }
    Row row;
    row.count = count;
    LONG64 t0 = sb::Ticks();
    const std::uint32_t mine = Sum(file, count, row);
    const std::uint32_t myPosition = Position(file);
    row.moduleTicks = sb::Ticks() - t0;
    if (!g_verifyOnly && (InterlockedIncrement64(&g_checkSequence) % kCheckEvery) != 1) {
        InterlockedIncrement64(&EU4SB_SaveChecksumStats.hits);
        AppendRow(row);
        return mine;
    }
    InterlockedIncrement64(&EU4SB_SaveChecksumStats.verifications);
    t0 = sb::Ticks();
    const std::uint32_t game = g_game(file, count);
    row.gameTicks = sb::Ticks() - t0;
    row.compared = true;
    row.path = "game";
    if (game != mine || Position(file) != myPosition) {
        row.mismatch = true;
        InterlockedIncrement64(&EU4SB_SaveChecksumStats.mismatches);
        if (!g_verifyOnly && InterlockedExchange(&EU4SB_SaveChecksumStats.cacheDisabled, 1) == 0)
            sb::Log(ANVIL_LOG_WARNING, "save_checksum: a value differed from the game's; back to the game's function");
    }
    AppendRow(row);
    return game;
}

}  // namespace

namespace sb {

bool InstallSaveChecksum(anvil::Host& host, Mode mode) {
    if (mode == Mode::Off) return false;
    g_verifyOnly = mode == Mode::Verify;
    try {
        g_dir = new std::wstring(host.data_dir().wstring());
        g_fileLock = new std::mutex;
    } catch (...) {
        return false;
    }
    g_vectorOffset = static_cast<std::size_t>(host.value(sym::save_checksum, "vector_offset"));
    g_vectorEndOffset = static_cast<std::size_t>(host.value(sym::save_checksum, "vector_end_offset"));
    g_inlineLengthOffset = static_cast<std::size_t>(host.value(sym::save_checksum, "inline_length_offset"));
    g_inlineDataOffset = static_cast<std::size_t>(host.value(sym::save_checksum, "inline_data_offset"));
    g_positionOffset = static_cast<std::size_t>(host.value(sym::save_checksum, "position_offset"));
    g_rewindSlot = static_cast<std::size_t>(host.value(sym::save_checksum, "rewind_slot"));
    Undo undo;
    host.hook(g_hook, sym::save_checksum, &SaveChecksumDetour);
    undo.add(g_hook);
    g_game = g_hook.next_pointer();
    undo.keep();
    InterlockedExchange(&EU4SB_SaveChecksumStats.mode, g_verifyOnly ? 2 : 1);
    InterlockedExchange(&EU4SB_SaveChecksumStats.initialized, 1);
    Log(ANVIL_LOG_INFO, "save_checksum: %s the save checksum on up to %u threads", g_verifyOnly ? "checking" : "summing",
        Threads());
    return true;
}

}  // namespace sb
