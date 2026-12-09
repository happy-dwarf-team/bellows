// transfer_read (prototype, off by default): the game's text-block read 0x170B150 joins a long text value (a chunk
// of a multiplayer save transfer, about a hundredth of the save's text) from tokens of at most 510 characters, and
// copies everything read so far at every token. A joining player's game reads each chunk that way: about 60 ms of
// copies per 300 KB chunk, and seconds for a large save. transfer_read_core.hpp says what the module does instead.
//
// Replaces the block at 0x170B456 (64 bytes: the copy of the text so far into a new string, before the game appends
// the next token to it) with a callback that moves the text's storage instead. The game's append then grows one
// buffer geometrically, and the free of the old string that follows frees nothing (its capacity is the inline 15).
// The function's frame is fixed (rbp = rsp + 0x100; the symbol transfer_read_function proves the whole function):
// the text so far at rsp + 0x30, the new string at rsp + 0x70.
//
// "verify" ends every moved text at its first NUL, as the game's copy would, and counts the texts that had one. "on"
// does that for every 256th step, and for every step after a difference. A background thread writes the counters
// every 5 s to transfer_read.tsv in the data directory, with the steps per caller of 0x170B150 (its return address,
// read above the pinned frame): eu4.exe calls it directly from the session's sync request handler (the call at
// 0x14CB49C, returning to 0x14CB4A1 on Steam) and through a tail jump at 0x1527F8B from 0x1527F20, the read of a
// received chunk message, which returns to that function's own caller.
#include "transfer_read_core.hpp"
#include "../file_write.hpp"
#include "modules.hpp"

#include <sstream>
#include <string>

extern "C" {
// requests = steps, hits = steps not checked, verifications = steps checked, mismatches = checked texts that held a
// NUL, cacheDisabled = 1 once every step is checked (after a difference in "on"), mode = 1 on / 2 verify.
__declspec(dllexport) sb::Stats EU4SB_TransferReadStats = SB_STATS_INIT;
}

namespace {

namespace tr = sb::transfer_read;

anvil::Change g_block;  // kept for the process
bool g_verifyOnly = false;
std::uintptr_t g_joinedAt = 0, g_nextAt = 0;  // their offsets from rsp in the block
std::uintptr_t g_returnAt = 0;                 // the return address's offset from rsp (frame + five pushes)
std::uintptr_t g_image = 0;                    // eu4.exe's base, for the callers' return addresses as offsets
tr::Callers g_callers;                         // steps per caller of 0x170B150
volatile LONG64 g_bytesKept = 0;               // bytes the game's step would have copied
std::wstring* g_dir = nullptr;
constexpr DWORD kWriteEveryMs = 5000;
constexpr LONG64 kCheckEvery = 256;

void Step(anvil::Cpu& cpu) {
    auto& joined = *reinterpret_cast<tr::Text*>(cpu.rsp + g_joinedAt);
    auto& next = *reinterpret_cast<tr::Text*>(cpu.rsp + g_nextAt);
    const LONG64 step = InterlockedIncrement64(&EU4SB_TransferReadStats.requests);
    InterlockedAdd64(&g_bytesKept, static_cast<LONG64>(joined.size));
    g_callers.Count(*reinterpret_cast<const std::uintptr_t*>(cpu.rsp + g_returnAt) - g_image);
    const bool check = g_verifyOnly || EU4SB_TransferReadStats.cacheDisabled != 0 || step % kCheckEvery == 0;
    if (!check) {
        InterlockedIncrement64(&EU4SB_TransferReadStats.hits);
        tr::Take(joined, next, false);
        return;
    }
    InterlockedIncrement64(&EU4SB_TransferReadStats.verifications);
    if (tr::Take(joined, next, true)) {
        InterlockedIncrement64(&EU4SB_TransferReadStats.mismatches);
        if (!g_verifyOnly && InterlockedExchange(&EU4SB_TransferReadStats.cacheDisabled, 1) == 0) {
            sb::Log(ANVIL_LOG_WARNING, "transfer_read: a joined text held a NUL; every step is checked from now on");
        }
    }
}

void WriteFile() {
    const sb::Stats& s = EU4SB_TransferReadStats;
    try {
        std::ostringstream out;
        out << "mode\tsteps\tunchecked\tchecked\tcut_at_nul\tall_checked\tbytes_not_copied\n"
            << (g_verifyOnly ? "verify" : "on") << "\t" << s.requests << "\t" << s.hits << "\t" << s.verifications
            << "\t" << s.mismatches << "\t" << s.cacheDisabled << "\t" << g_bytesKept << "\n";
        // Steps per caller: the return address of 0x170B150's call, as an offset from eu4.exe's base.
        out << "caller_return\tsteps\n";
        for (std::size_t i = 0; i < tr::Callers::kCallers; ++i) {
            const std::uint64_t rva = g_callers.rva[i].load();
            if (rva != 0) out << "0x" << std::hex << std::uppercase << rva << std::dec << "\t" << g_callers.steps[i].load() << "\n";
        }
        if (g_callers.other.load() != 0) out << "other\t" << g_callers.other.load() << "\n";
        sb::ReplaceFileWith(*g_dir + L"\\transfer_read.tsv", out.str());
    } catch (...) {
    }
}

DWORD WINAPI WriterThread(void*) {
    LONG64 written = 0;  // nothing to write before the first step
    for (;;) {
        Sleep(kWriteEveryMs);
        if (EU4SB_TransferReadStats.requests != written) {
            written = EU4SB_TransferReadStats.requests;
            WriteFile();
        }
    }
}

}  // namespace

namespace sb {

bool InstallTransferRead(anvil::Host& host, Mode mode) {
    if (mode == Mode::Off) return false;
    g_verifyOnly = mode == Mode::Verify;
    try {
        g_dir = new std::wstring(host.data_dir().wstring());
    } catch (...) {
        return false;
    }
    g_joinedAt = static_cast<std::uintptr_t>(host.value(sym::transfer_read_join, "joined_offset"));
    g_nextAt = static_cast<std::uintptr_t>(host.value(sym::transfer_read_join, "next_offset"));
    // The whole function is pinned (transfer_read_function): five pushes, then `sub rsp,frame_size`.
    g_returnAt = static_cast<std::uintptr_t>(host.value(sym::transfer_read_function, "frame_size")) + 5 * 8;
    g_image = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
    Undo undo;
    // The block is the copy of the text so far into the new string: `lea rdx,[rsp+30h]` ... `call` of the string's
    // assign. The callback runs instead and the game resumes after it, at the append; the block's registers are dead
    // there (rdx, r8 and rcx are set again for the append, rax is not read).
    g_block = host.replace_block(sym::transfer_read_join, [](anvil::Cpu& cpu) { Step(cpu); });
    undo.add(g_block);
    undo.keep();
    InterlockedExchange(&EU4SB_TransferReadStats.mode, g_verifyOnly ? 2 : 1);
    InterlockedExchange(&EU4SB_TransferReadStats.initialized, 1);
    HANDLE thread = CreateThread(nullptr, 0, WriterThread, nullptr, 0, nullptr);
    if (thread != nullptr) {
        SetThreadDescription(thread, L"bellows transfer_read writer");
        CloseHandle(thread);
    }
    Log(ANVIL_LOG_INFO, "transfer_read: %s the join of long text values", g_verifyOnly ? "checking" : "moving");
    return true;
}

void ReportTransferRead() {
    if (EU4SB_TransferReadStats.initialized == 0) return;
    WriteFile();
    Log(ANVIL_LOG_INFO, "transfer_read: %lld steps, %lld checked, %lld cut at a NUL, %lld bytes not copied",
        static_cast<long long>(EU4SB_TransferReadStats.requests),
        static_cast<long long>(EU4SB_TransferReadStats.verifications),
        static_cast<long long>(EU4SB_TransferReadStats.mismatches), static_cast<long long>(g_bytesKept));
}

}  // namespace sb
