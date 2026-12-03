// province_modifier_heap (prototype, off by default): a province's modifier recalculation (0x9F9500) takes its
// heap blocks from mimalloc.
//
// 0x9F9500 builds a 0x2468-byte modifier object on the stack, moves it into the province (+0x988) and destroys the
// stack object, which frees every array the province's object held; the recalculation then allocates them again as
// it fills them, and copies each building's modifier to the heap. On a mod with many modifiers per province that
// is most of the function's time, spent in the Windows heap's allocate and free.
//
// The module hooks the entry of 0x9F9500 and runs the game's whole function inside a mimalloc scope
// (mimalloc_heap.cpp): with mimalloc in "startup" mode, new blocks normally go back to the Windows heap once the
// game is ready; inside the scope they keep coming from mimalloc, on the calling thread. Every byte the function
// writes is the game's own; only the addresses of the blocks differ, as they do between any two runs. The frees of
// those blocks, wherever they happen later, go to mimalloc as for every block it owns. Without mimalloc in
// "startup" mode the module stays off.
//
// "verify" (province_modifier_heap_check) counts the scope's allocations, reallocations and frees of mimalloc's
// blocks, and checks on every such free that the bytes after the block's requested size still hold the slack
// mimalloc_heap wrote there: a write past the end of a block would show as a mismatch. A background thread writes
// the counters every 5 s to province_modifier_heap.tsv in the data directory.
#include "modules.hpp"
#include "../file_write.hpp"

#include <sstream>
#include <string>

extern "C" {
// requests = calls of 0x9F9500 run in the scope; mode = 1 on / 2 verify (with the counts below);
// hits = blocks allocated in the scope, verifications = frees of mimalloc's blocks in the scope,
// skips = reallocations in the scope, mismatches = freed blocks whose slack bytes were overwritten.
__declspec(dllexport) sb::Stats EU4SB_ProvinceModifierHeapStats = SB_STATS_INIT;
}

namespace {

using CalculateFn = void (*)(void* province);

anvil::HookOf<sym::province_calculate_modifier> g_hook;
CalculateFn g_game = nullptr;
bool g_verifyOnly = false;
std::wstring* g_dir = nullptr;
constexpr DWORD kWriteEveryMs = 5000;

struct Scope {
    Scope() noexcept { sb::EnterMimallocScope(); }
    ~Scope() { sb::LeaveMimallocScope(); }
    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;
};

void CalculateDetour(void* province) {
    InterlockedIncrement64(&EU4SB_ProvinceModifierHeapStats.requests);
    const Scope scope;
    g_game(province);
}

void WriteFile() {
    sb::Stats& s = EU4SB_ProvinceModifierHeapStats;
    const sb::MimallocScopeCounts c = sb::ReadMimallocScopeCounts();
    s.hits = c.allocs;
    s.skips = c.reallocs;
    s.verifications = c.frees;
    s.mismatches = c.mismatches;
    try {
        std::ostringstream out;
        out << "mode\tcalls\tallocations\treallocations\tfrees\tmismatches\n"
            << (g_verifyOnly ? "verify" : "on") << "\t" << s.requests << "\t" << c.allocs << "\t" << c.reallocs << "\t"
            << c.frees << "\t" << c.mismatches << "\n";
        sb::ReplaceFileWith(*g_dir + L"\\province_modifier_heap.tsv", out.str());
    } catch (...) {
    }
}

DWORD WINAPI WriterThread(void*) {
    LONG64 written = -1;
    for (;;) {
        Sleep(kWriteEveryMs);
        if (EU4SB_ProvinceModifierHeapStats.requests != written) {
            written = EU4SB_ProvinceModifierHeapStats.requests;
            WriteFile();
        }
    }
}

}  // namespace

namespace sb {

bool InstallProvinceModifierHeap(anvil::Host& host, Mode mode) {
    if (mode == Mode::Off) return false;
    g_verifyOnly = mode == Mode::Verify;
    if (!EnableMimallocScopes(g_verifyOnly)) {
        Log(ANVIL_LOG_INFO, "province_modifier_heap: needs mimalloc in its \"startup\" scope; module off");
        return false;
    }
    try {
        g_dir = new std::wstring(host.data_dir().wstring());
    } catch (...) {
        return false;
    }
    Undo undo;
    host.hook(g_hook, sym::province_calculate_modifier, &CalculateDetour);
    undo.add(g_hook);
    g_game = g_hook.next_pointer();
    undo.keep();
    InterlockedExchange(&EU4SB_ProvinceModifierHeapStats.mode, g_verifyOnly ? 2 : 1);
    InterlockedExchange(&EU4SB_ProvinceModifierHeapStats.initialized, 1);
    HANDLE thread = CreateThread(nullptr, 0, WriterThread, nullptr, 0, nullptr);
    if (thread != nullptr) {
        SetThreadDescription(thread, L"bellows province_modifier_heap writer");
        CloseHandle(thread);
    }
    Log(ANVIL_LOG_INFO, "province_modifier_heap: province modifier recalculations allocate from mimalloc%s",
        g_verifyOnly ? " (counting and checking their blocks)" : "");
    return true;
}

}  // namespace sb
