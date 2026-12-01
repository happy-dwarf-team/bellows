// army_search_memo's second part: the distance loop of the AI's naval-base rating (0x2E3E10, block
// 0x2E4309..0x2E43DE) computed with integers (naval_bases_core.hpp), instead of a call of 0x88A390, a double
// sqrt and a float multiply, add and truncation for every province of the country.
//
// A mid hook at the start of the block runs RunLoop and, when it stands for the block (a flat map, the function's
// constants in xmm6/xmm7/xmm8, MXCSR rounding to nearest with every exception masked, no id or distance outside
// what the block was checked on), leaves the registers, the stack slots and MXCSR's precision flag as the block
// would and jumps past it and its next instruction. Otherwise the game runs the block.
//
// It shares army_search_memo's switch. "verify" lets the game run every block and compares r14 and the stack
// slots at the block's end (a second mid hook, 0x2E43DE) with the integers; "on" does that for every 1024th
// block of a thread and goes back to the game's loop for good after a difference. A background thread writes
// the counters every 5 s to naval_bases.tsv in the data directory.
#include "modules.hpp"
#include "../file_write.hpp"
#include "naval_bases_core.hpp"

#include <immintrin.h>

#include <sstream>
#include <string>

extern "C" {
// requests = blocks reached (counted in steps of 4096 per thread), hits = blocks computed by the hook, skips =
// blocks left to the game, verifications = blocks compared, mismatches = differences, duplicateKeys = list
// entries of the computed and compared blocks, cacheDisabled = 1 after a difference in "on", mode = 1 on /
// 2 verify.
__declspec(dllexport) sb::Stats EU4SB_NavalBasesStats = SB_STATS_INIT;
}

namespace {

namespace naval = sb::naval;

constexpr LONG64 kFlushEvery = 4096;
constexpr DWORD kWriteEveryMs = 5000;

anvil::Change g_loop, g_loopEnd;
std::uintptr_t g_afterLoop = 0;
bool g_verifyOnly = false;
volatile LONG64 g_gameTicks = 0, g_ownTicks = 0;
std::wstring* g_dir = nullptr;

struct ThreadState {
    LONG64 calls = 0, hits = 0, skips = 0, entries = 0;
    // A block the game runs while the hook checks it.
    bool pending = false;
    std::uintptr_t rsp = 0;
    std::uint64_t r14 = 0;
    naval::LoopResult result;
    LONG64 start = 0;
};
thread_local ThreadState t_state;

void Flush(ThreadState& s) {
    InterlockedExchangeAdd64(&EU4SB_NavalBasesStats.requests, s.calls);
    InterlockedExchangeAdd64(&EU4SB_NavalBasesStats.hits, s.hits);
    InterlockedExchangeAdd64(&EU4SB_NavalBasesStats.skips, s.skips);
    InterlockedExchangeAdd64(&EU4SB_NavalBasesStats.duplicateKeys, s.entries);
    s.calls = s.hits = s.skips = s.entries = 0;
}

template <class T>
void Store(std::uintptr_t at, T value) noexcept {
    std::memcpy(reinterpret_cast<void*>(at), &value, sizeof value);
}

template <class T>
T Load(std::uintptr_t at) noexcept {
    T value;
    std::memcpy(&value, reinterpret_cast<const void*>(at), sizeof value);
    return value;
}

void AtLoop(anvil::Cpu& cpu) noexcept {
    ThreadState& s = t_state;
    s.pending = false;
    if (++s.calls >= kFlushEvery) Flush(s);
    const auto* map = reinterpret_cast<const unsigned char*>(cpu.r13);
    const unsigned mxcsr = _mm_getcsr();
    if (EU4SB_NavalBasesStats.cacheDisabled != 0 || map == nullptr || map[naval::kMapType] != 0 ||
        cpu.xmm[6].u32[0] != naval::kXmm6 || cpu.xmm[7].u32[0] != naval::kXmm7 || cpu.xmm[8].u32[0] != naval::kXmm8 ||
        (mxcsr & naval::kMxcsrModeMask) != naval::kMxcsrMode) {
        ++s.skips;
        return;
    }
    const LONG64 start = g_verifyOnly ? sb::Ticks() : 0;
    const auto p = sb::Read<std::int32_t>(reinterpret_cast<const void*>(cpu.r15), naval::kProvinceAt);
    naval::LoopResult r;
    if (!naval::RunLoop(map, p, reinterpret_cast<const std::int32_t*>(cpu.rdi),
                        reinterpret_cast<const std::int32_t*>(cpu.rbp), r)) {
        ++s.skips;
        return;
    }
    s.entries += static_cast<LONG64>(r.entries);
    if (g_verifyOnly || (s.calls & 1023) == 0) {
        if (g_verifyOnly) InterlockedExchangeAdd64(&g_ownTicks, sb::Ticks() - start);
        s.pending = true;
        s.rsp = cpu.rsp;
        s.r14 = cpu.r14;
        s.result = r;
        s.start = sb::Ticks();
        return;  // the game runs the block; AtLoopEnd compares
    }
    ++s.hits;
    cpu.r14 = naval::R14After(cpu.r14, r);
    if (r.measured) {
        cpu.rbx = 0;  // movzx ebx, byte [map + 0x31]
        Store<std::uint32_t>(cpu.rsp + naval::kSlotArg5, r.pixelP);
        Store<std::uint32_t>(cpu.rsp + naval::kSlotPixelP, r.pixelP);
        Store<std::uint32_t>(cpu.rsp + naval::kSlotPixelQ, r.pixelQ);
        _mm_setcsr(mxcsr | naval::kMxcsrPrecision);  // cvttss2si of x.5 is inexact
    }
    cpu.rdi = cpu.rbp;
    cpu.rsi = Load<std::uint64_t>(cpu.rsp + naval::kSlotSavedRsi);
    cpu.rip = g_afterLoop;
}

void AtLoopEnd(anvil::Cpu& cpu) noexcept {
    ThreadState& s = t_state;
    if (!s.pending) return;
    s.pending = false;
    if (s.rsp != cpu.rsp) return;
    InterlockedExchangeAdd64(&g_gameTicks, sb::Ticks() - s.start);
    InterlockedIncrement64(&EU4SB_NavalBasesStats.verifications);
    const naval::LoopResult& r = s.result;
    bool same = cpu.r14 == naval::R14After(s.r14, r);
    if (r.measured) {
        same = same && Load<std::uint32_t>(cpu.rsp + naval::kSlotArg5) == r.pixelP &&
               Load<std::uint32_t>(cpu.rsp + naval::kSlotPixelP) == r.pixelP &&
               Load<std::uint32_t>(cpu.rsp + naval::kSlotPixelQ) == r.pixelQ &&
               (_mm_getcsr() & naval::kMxcsrPrecision) != 0;
    }
    if (!same) {
        InterlockedIncrement64(&EU4SB_NavalBasesStats.mismatches);
        if (!g_verifyOnly && InterlockedExchange(&EU4SB_NavalBasesStats.cacheDisabled, 1) == 0)
            sb::Log(ANVIL_LOG_WARNING, "army_search_memo: a naval-base distance loop differed from the game's; back to the game's loop");
    }
}

void WriteFile() {
    const sb::Stats& s = EU4SB_NavalBasesStats;
    try {
        std::ostringstream out;
        const double ms = sb::TicksToMs(1);
        out << "mode\tblocks\tcomputed\tleft\tverifications\tmismatches\tdisabled\tentries\tgame_ms\town_ms\n"
            << (g_verifyOnly ? "verify" : "on") << "\t" << s.requests << "\t" << s.hits << "\t" << s.skips << "\t"
            << s.verifications << "\t" << s.mismatches << "\t" << s.cacheDisabled << "\t" << s.duplicateKeys << "\t"
            << g_gameTicks * ms << "\t" << g_ownTicks * ms << "\n";
        sb::ReplaceFileWith(*g_dir + L"\\naval_bases.tsv", out.str());
    } catch (...) {
    }
}

DWORD WINAPI WriterThread(void*) {
    LONG64 written = -1;
    for (;;) {
        Sleep(kWriteEveryMs);
        const LONG64 now = EU4SB_NavalBasesStats.requests + EU4SB_NavalBasesStats.verifications;
        if (now != written) {
            written = now;
            WriteFile();
        }
    }
}

}  // namespace

namespace sb {

bool InstallNavalBases(anvil::Host& host, Mode mode) {
    if (mode == Mode::Off) return false;
    g_verifyOnly = mode == Mode::Verify;
    try {
        g_dir = new std::wstring(host.data_dir().wstring());
    } catch (...) {
        return false;
    }
    // The flat path of 0x88A390 that RunLoop writes out; its entry and its tail are pinned, not hooked.
    (void)host.address(sym::quick_distance_entry);
    (void)host.address(sym::quick_distance_flat);
    g_afterLoop = reinterpret_cast<std::uintptr_t>(host.address(sym::naval_bases_after_loop));
    Undo undo;
    g_loop = host.mid_hook(sym::naval_bases_loop, &AtLoop);
    undo.add(g_loop);
    g_loopEnd = host.mid_hook(sym::naval_bases_loop_end, &AtLoopEnd);
    undo.add(g_loopEnd);
    undo.keep();
    InterlockedExchange(&EU4SB_NavalBasesStats.mode, g_verifyOnly ? 2 : 1);
    InterlockedExchange(&EU4SB_NavalBasesStats.initialized, 1);
    HANDLE thread = CreateThread(nullptr, 0, WriterThread, nullptr, 0, nullptr);
    if (thread != nullptr) {
        SetThreadDescription(thread, L"bellows naval_bases writer");
        CloseHandle(thread);
    }
    Log(ANVIL_LOG_INFO, "army_search_memo: %s the naval-base distance loop with integers",
        g_verifyOnly ? "verifying" : "computing");
    return true;
}

void ReportNavalBases() {
    Flush(t_state);
    WriteFile();
    LogStats("army_search_memo naval", EU4SB_NavalBasesStats);
}

}  // namespace sb
