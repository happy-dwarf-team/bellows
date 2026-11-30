// port_table's second part: the nearest-port loop of the province distance 0x2D2520 (block 0x2D29A8..0x2D2A54)
// without the call of 0x9AA80 per port (port_distance_core.hpp). Its callers are the trading range (0x3526B0) and
// the supply-range cache (0x350B80), and port_table's own table.
//
// A mid hook at the start of the block runs RunLoop and, when every port's sea province is inside the province
// array, leaves r13, r14, rsi, r15 and the slot [rbp + 0x7F] as the block and its next two loads would and jumps
// past them. Otherwise the game runs the block.
//
// It shares port_table's switch. "verify" lets the game run every block and compares r13 and the slot at the
// block's end (a second mid hook, 0x2D2A54) with the model; "on" does that for every 1024th block of a thread
// and goes back to the game's loop for good after a difference. A background thread writes the counters every
// 5 s to port_distance.tsv in the data directory.
#include "modules.hpp"
#include "../file_write.hpp"
#include "port_distance_core.hpp"

#include <sstream>
#include <string>

extern "C" {
// requests = blocks reached (counted in steps of 4096 per thread), hits = blocks computed by the hook, skips =
// blocks left to the game, verifications = blocks compared, mismatches = differences, duplicateKeys = ports
// walked by the hook, cacheDisabled = 1 after a difference in "on", mode = 1 on / 2 verify.
__declspec(dllexport) sb::Stats EU4SB_PortDistanceStats = SB_STATS_INIT;
}

namespace {

namespace pd = sb::portdist;

constexpr LONG64 kFlushEvery = 4096;
constexpr DWORD kWriteEveryMs = 5000;

anvil::Change g_loop, g_loopEnd;
std::uintptr_t g_afterLoop = 0;
const unsigned char* const* g_map = nullptr;
bool g_verifyOnly = false;
volatile LONG64 g_gameTicks = 0, g_ownTicks = 0;
std::wstring* g_dir = nullptr;

struct ThreadState {
    LONG64 calls = 0, hits = 0, skips = 0, ports = 0;
    bool pending = false;
    std::uintptr_t rsp = 0;
    std::uint32_t answer = 0;
    LONG64 start = 0;
};
thread_local ThreadState t_state;

void Flush(ThreadState& s) {
    InterlockedExchangeAdd64(&EU4SB_PortDistanceStats.requests, s.calls);
    InterlockedExchangeAdd64(&EU4SB_PortDistanceStats.hits, s.hits);
    InterlockedExchangeAdd64(&EU4SB_PortDistanceStats.skips, s.skips);
    InterlockedExchangeAdd64(&EU4SB_PortDistanceStats.duplicateKeys, s.ports);
    s.calls = s.hits = s.skips = s.ports = 0;
}

const unsigned char* Frame(const anvil::Cpu& cpu) { return reinterpret_cast<const unsigned char*>(cpu.rbp); }

// rdi = the first port, rax = the end, ebx = the minimum's start, r12d = the distance for no zone.
void AtLoop(anvil::Cpu& cpu) noexcept {
    ThreadState& s = t_state;
    s.pending = false;
    if (++s.calls >= kFlushEvery) Flush(s);
    const unsigned char* map = *g_map;
    if (EU4SB_PortDistanceStats.cacheDisabled != 0 || map == nullptr) {
        ++s.skips;
        return;
    }
    const LONG64 start = g_verifyOnly ? sb::Ticks() : 0;
    const unsigned char* frame = Frame(cpu);
    pd::LoopResult r;
    if (!pd::RunLoop(map, reinterpret_cast<const void* const*>(cpu.rdi), reinterpret_cast<const void* const*>(cpu.rax),
                     pd::At<const unsigned char*>(frame, pd::kSlotTarget), static_cast<std::int32_t>(cpu.r12),
                     static_cast<std::int32_t>(cpu.rbx), pd::At<std::uint32_t>(frame, pd::kSlotAnswer), r)) {
        ++s.skips;
        return;
    }
    s.ports += static_cast<LONG64>(r.ports);
    if (g_verifyOnly || (s.calls & 1023) == 0) {
        if (g_verifyOnly) InterlockedExchangeAdd64(&g_ownTicks, sb::Ticks() - start);
        s.pending = true;
        s.rsp = cpu.rsp;
        s.answer = r.answer;
        s.start = sb::Ticks();
        return;  // the game runs the block; AtLoopEnd compares
    }
    ++s.hits;
    std::memcpy(const_cast<unsigned char*>(frame) + pd::kSlotAnswer, &r.answer, sizeof r.answer);
    cpu.r13 = r.answer;
    cpu.r14 = reinterpret_cast<std::uintptr_t>(map);
    cpu.rsi = pd::At<std::uint64_t>(frame, pd::kSlotSavedRsi);
    cpu.r15 = pd::At<std::uint64_t>(frame, pd::kSlotSavedR15);
    cpu.rip = g_afterLoop;
}

void AtLoopEnd(anvil::Cpu& cpu) noexcept {
    ThreadState& s = t_state;
    if (!s.pending) return;
    s.pending = false;
    if (s.rsp != cpu.rsp) return;
    InterlockedExchangeAdd64(&g_gameTicks, sb::Ticks() - s.start);
    InterlockedIncrement64(&EU4SB_PortDistanceStats.verifications);
    const bool same = cpu.r13 == s.answer && pd::At<std::uint32_t>(Frame(cpu), pd::kSlotAnswer) == s.answer &&
                      cpu.r14 == reinterpret_cast<std::uintptr_t>(*g_map);
    if (!same) {
        InterlockedIncrement64(&EU4SB_PortDistanceStats.mismatches);
        if (!g_verifyOnly && InterlockedExchange(&EU4SB_PortDistanceStats.cacheDisabled, 1) == 0)
            sb::Log(ANVIL_LOG_WARNING, "port_table: a nearest-port loop differed from the game's; back to the game's loop");
    }
}

void WriteFile() {
    const sb::Stats& s = EU4SB_PortDistanceStats;
    try {
        std::ostringstream out;
        const double ms = sb::TicksToMs(1);
        out << "mode\tblocks\tcomputed\tleft\tverifications\tmismatches\tdisabled\tports\tgame_ms\town_ms\n"
            << (g_verifyOnly ? "verify" : "on") << "\t" << s.requests << "\t" << s.hits << "\t" << s.skips << "\t"
            << s.verifications << "\t" << s.mismatches << "\t" << s.cacheDisabled << "\t" << s.duplicateKeys << "\t"
            << g_gameTicks * ms << "\t" << g_ownTicks * ms << "\n";
        sb::ReplaceFileWith(*g_dir + L"\\port_distance.tsv", out.str());
    } catch (...) {
    }
}

DWORD WINAPI WriterThread(void*) {
    LONG64 written = -1;
    for (;;) {
        Sleep(kWriteEveryMs);
        const LONG64 now = EU4SB_PortDistanceStats.requests + EU4SB_PortDistanceStats.verifications;
        if (now != written) {
            written = now;
            WriteFile();
        }
    }
}

}  // namespace

namespace sb {

bool InstallPortDistance(anvil::Host& host, Mode mode) {
    if (mode == Mode::Off) return false;
    g_verifyOnly = mode == Mode::Verify;
    try {
        g_dir = new std::wstring(host.data_dir().wstring());
    } catch (...) {
        return false;
    }
    // 0x9AA80's valid path, which RunLoop writes out; pinned, not hooked.
    (void)host.address(sym::get_province_entry);
    (void)host.address(sym::get_province_exit);
    g_map = host.data(sym::port_map_root);  // the map global the block's first instruction reads
    g_afterLoop = reinterpret_cast<std::uintptr_t>(host.address(sym::port_distance_after_loop));
    Undo undo;
    g_loop = host.mid_hook(sym::port_distance_loop, &AtLoop);
    undo.add(g_loop);
    g_loopEnd = host.mid_hook(sym::port_distance_loop_end, &AtLoopEnd);
    undo.add(g_loopEnd);
    undo.keep();
    InterlockedExchange(&EU4SB_PortDistanceStats.mode, g_verifyOnly ? 2 : 1);
    InterlockedExchange(&EU4SB_PortDistanceStats.initialized, 1);
    HANDLE thread = CreateThread(nullptr, 0, WriterThread, nullptr, 0, nullptr);
    if (thread != nullptr) {
        SetThreadDescription(thread, L"bellows port_distance writer");
        CloseHandle(thread);
    }
    Log(ANVIL_LOG_INFO, "port_table: %s the nearest-port loop of the province distance without its calls",
        g_verifyOnly ? "verifying" : "running");
    return true;
}

void ReportPortDistance() {
    Flush(t_state);
    WriteFile();
    LogStats("port_table distance", EU4SB_PortDistanceStats);
}

}  // namespace sb
