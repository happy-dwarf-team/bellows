// mimalloc for the game's CRT heap (ported from the lab's startup_mimalloc_hook.inc).
//
// In eu4.exe 1.37.5 the kernel32 heap functions are imported only by the
// statically linked UCRT allocator (_malloc_base, _calloc_base, _free_base,
// _realloc_base, _msize_base; Ghidra xrefs in the lab). Replacing the four IAT
// slots moves every malloc/calloc/realloc/free/_msize of the game, and
// everything built on them, to mimalloc without patching code.
//
// Installed at the executable entry point (Anvil "early" phase): after the
// executable's TLS callbacks, before its C runtime starts. Blocks allocated
// before the switch are not owned by mimalloc and keep going to kernel32
// (counted as `misses`). HeapSize/_msize stays exact (the UCRT's _recalloc
// zeroes from _msize) without a header: a block always has room after the
// requested bytes (the slack, mimalloc's usable size minus the request), and
// the slack's last bytes hold its length (see Mark). A size that fills its
// mimalloc bin exactly asks for one byte more. The 16-byte header this
// replaces cost 16 bytes on each of the 5-23 M blocks the game keeps from its
// start-up (lab: 79-348 MiB per mod set). Calls for other heaps or with unsupported flags go to
// kernel32. Mode::On: active for the whole process lifetime, including gameplay.
// Mode::Startup: from the game-ready event on, new blocks come from the
// Windows heap; frees and sizes still go to the block's owner, and a realloc
// of a mimalloc block moves it to the Windows heap. The save a player loads
// later is then allocated outside mimalloc. Calls after the switch for blocks
// mimalloc does not own are not counted as misses (that is every call).
// Nothing allocates from mimalloc after the switch, so nothing runs its
// delayed purge: CollectMimalloc returns the freed pages at the ready and
// session events (the lab saw +0.37 GiB per save load without it), and
// CollectMimallocIfDue at the next frame once 64 MiB of mimalloc blocks were
// freed since the last collect (anvil-game before Anvil 1.5.2 published no
// session event for a save loaded from the in-game menu, and the lab saw
// +0.46 GiB there; the frame check stays for any load without one).
//
// Large blocks (kLargeBlock and more) stay in the Windows heap in every mode,
// and a realloc that grows a mimalloc block to that size moves it there. The
// game reads past the end of some large tables: `owns = <id>` with a province
// id beyond the map reads the province array at id * 0x2E10 without a bounds
// check (anvil#426: a mod's `owns = 5075` on a 4942-province map). Without
// Bellows the array lies in the Windows heap and such a read usually hits
// other committed memory: a wrong answer, no crash. In mimalloc the array lay
// in an arena whose space after it was reserved but not committed, so the
// same read faulted (the lab reproduced both). Large blocks are few, and
// mimalloc's gain is in the many small ones, so they keep the layout the game
// has without Bellows.
#include "modules.hpp"

#include <mimalloc.h>
#include <psapi.h>

namespace {

// The smallest request: mimalloc's 8-byte bin would return 8-byte aligned blocks, and HeapAlloc's are
// 16-byte aligned (MEMORY_ALLOCATION_ALIGNMENT); its bins of 16 bytes and more keep that (MI_ALIGN2W).
constexpr std::size_t kMinRequest = 16;
// The flag of a slack of 128 bytes or more, stored as 8 bytes: it sets the last byte's top bit.
constexpr std::uint64_t kLongSlack = std::uint64_t{1} << 63;
// Blocks of this size and more stay in the Windows heap (see the top of the file).
constexpr std::size_t kLargeBlock = std::size_t{1} << 20;

using HeapAllocFn = LPVOID(WINAPI*)(HANDLE, DWORD, SIZE_T);
using HeapFreeFn = BOOL(WINAPI*)(HANDLE, DWORD, LPVOID);
using HeapReAllocFn = LPVOID(WINAPI*)(HANDLE, DWORD, LPVOID, SIZE_T);
using HeapSizeFn = SIZE_T(WINAPI*)(HANDLE, DWORD, LPCVOID);

HeapAllocFn g_realAlloc = nullptr;
HeapFreeFn g_realFree = nullptr;
HeapReAllocFn g_realReAlloc = nullptr;
HeapSizeFn g_realSize = nullptr;
HANDLE g_processHeap = nullptr;
bool g_startupOnly = false;  // Mode::Startup

// True once Mode::Startup handed new blocks back to the Windows heap.
inline bool Switched() noexcept { return g_startupOnly && sb::ReadyReached(); }

// Scopes (province_modifier_heap): code inside one keeps taking its new blocks from mimalloc after the switch,
// on its own thread. g_scopes is set once, before the game starts, by the first module that uses them, so the
// thread-local count is read only then.
bool g_scopes = false;
bool g_scopeCheck = false;  // count what the scopes allocate and check each block's slack when it is freed
thread_local int t_scope = 0;
volatile LONG64 g_scopeAllocs = 0, g_scopeReallocs = 0, g_scopeFrees = 0, g_scopeMismatches = 0;

inline bool InScope() noexcept { return g_scopes && t_scope != 0; }

// True when a new block goes to the Windows heap: after the switch, outside a scope.
inline bool ToWindows() noexcept { return Switched() && !InScope(); }

// Bytes of mimalloc blocks freed after the switch since the last collect.
constexpr LONG64 kCollectAfterBytes = 64ll << 20;
volatile LONG64 g_freedSinceCollect = 0;

// Counts an owned block about to be freed (its usable size, read only after the switch). A scope's frees are
// not counted: they make room for its next blocks, which mimalloc reuses without a collect.
inline void CountFreed(const void* block) noexcept {
    if (ToWindows()) InterlockedExchangeAdd64(&g_freedSinceCollect, static_cast<LONG64>(mi_usable_size(block)));
}

inline bool SizeOf(const void* block, std::size_t usable, std::size_t* size) noexcept;

// In a scope with the check on: counts a free of an owned block and checks that its slack bytes are intact.
inline void CheckScopeFree(const void* block) noexcept {
    if (!g_scopeCheck || !InScope()) return;
    InterlockedIncrement64(&g_scopeFrees);
    std::size_t size = 0;
    if (!SizeOf(block, mi_usable_size(block), &size)) InterlockedIncrement64(&g_scopeMismatches);
}

inline bool Owned(const void* pointer) noexcept { return pointer != nullptr && mi_is_in_heap_region(pointer); }

// What to ask mimalloc for `size` bytes: one byte more, so that every block has a slack of at least
// one byte. Bins are monotone, so a size below its bin's end takes the same bin with one byte more,
// and a size that fills its bin takes the next one; no mi_good_size call on the hot path. Sizes
// here are below kLargeBlock, so `size + 1` cannot wrap.
inline std::size_t Request(std::size_t size) noexcept {
    return size < kMinRequest ? kMinRequest : size + 1;
}

// Writes the slack's length into its last bytes: one byte (1-127) when it is shorter than 128 bytes,
// else 8 bytes with kLongSlack set (a slack that long has room for them). The game's bytes before
// `size` are never touched.
inline void* Mark(void* block, std::size_t size) noexcept {
    auto* bytes = static_cast<unsigned char*>(block);
    const std::size_t usable = mi_usable_size(block);
    const std::size_t slack = usable - size;  // >= 1 (Request)
    if (slack < 0x80) {
        bytes[usable - 1] = static_cast<unsigned char>(slack);
    } else {
        const std::uint64_t value = static_cast<std::uint64_t>(slack) | kLongSlack;
        std::memcpy(bytes + usable - sizeof(value), &value, sizeof(value));
    }
    return block;
}

// The requested size of an owned block, from Mark's bytes; false when they do not describe a slack of
// that block (something wrote past the requested size).
inline bool SizeOf(const void* block, std::size_t usable, std::size_t* size) noexcept {
    const auto* bytes = static_cast<const unsigned char*>(block);
    std::size_t slack = bytes[usable - 1];
    if (slack >= 0x80) {
        std::uint64_t value = 0;
        if (usable < sizeof(value)) return false;
        std::memcpy(&value, bytes + usable - sizeof(value), sizeof(value));
        slack = static_cast<std::size_t>(value & ~kLongSlack);
        if (slack < 0x80) return false;
    }
    if (slack == 0 || slack > usable) return false;
    *size = usable - slack;
    return true;
}

}  // namespace

extern "C" {
// mode = 1 when the IAT slots were replaced; misses = frees/sizes/reallocs of
// blocks mimalloc does not own (sent to kernel32), large blocks included;
// skips = calls for another heap or with unsupported flags; extra = large
// blocks allocated in or moved to the Windows heap before the switch;
// mismatches = owned blocks whose slack bytes do not hold a slack (taken as
// the block's usable size).
__declspec(dllexport) sb::Stats EU4SB_MimallocStats = SB_STATS_INIT;
}

extern "C" LPVOID WINAPI SB_HeapAlloc(HANDLE heap, DWORD flags, SIZE_T size) {
    if (ToWindows()) return g_realAlloc(heap, flags, size);
    if (heap != g_processHeap || (flags & ~static_cast<DWORD>(HEAP_ZERO_MEMORY)) != 0) {
        sb::Increment(&EU4SB_MimallocStats.skips);
        return g_realAlloc(heap, flags, size);
    }
    if (size >= kLargeBlock) {
        sb::Increment(&EU4SB_MimallocStats.duplicateKeys);
        return g_realAlloc(heap, flags, size);
    }
    const std::size_t request = Request(size);
    void* block = (flags & HEAP_ZERO_MEMORY) ? mi_zalloc(request) : mi_malloc(request);
    if (block == nullptr) {
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return nullptr;
    }
    if (g_scopeCheck && InScope()) InterlockedIncrement64(&g_scopeAllocs);
    return Mark(block, size);
}

extern "C" BOOL WINAPI SB_HeapFree(HANDLE heap, DWORD flags, LPVOID pointer) {
    if (pointer != nullptr && heap == g_processHeap && Owned(pointer)) {
        CountFreed(pointer);
        CheckScopeFree(pointer);
        mi_free(pointer);
        return TRUE;
    }
    if (pointer != nullptr && !Switched()) sb::Increment(&EU4SB_MimallocStats.misses);
    return g_realFree(heap, flags, pointer);
}

extern "C" LPVOID WINAPI SB_HeapReAlloc(HANDLE heap, DWORD flags, LPVOID pointer, SIZE_T size) {
    if (pointer != nullptr && heap == g_processHeap && Owned(pointer) &&
        (flags & ~static_cast<DWORD>(HEAP_ZERO_MEMORY)) == 0) {
        const std::size_t usable = mi_usable_size(pointer);
        std::size_t old = usable;
        if (!SizeOf(pointer, usable, &old)) sb::Increment(&EU4SB_MimallocStats.mismatches);
        if (g_scopeCheck && InScope()) InterlockedIncrement64(&g_scopeReallocs);
        const bool switched = ToWindows();
        if (switched || size >= kLargeBlock) {
            // Out of mimalloc: HEAP_ZERO_MEMORY zeroes the new block, the copy keeps the old bytes.
            if (!switched) sb::Increment(&EU4SB_MimallocStats.duplicateKeys);
            void* moved = g_realAlloc(heap, flags, size);
            if (moved == nullptr) {
                SetLastError(ERROR_NOT_ENOUGH_MEMORY);
                return nullptr;  // like HeapReAlloc: the old block stays valid
            }
            std::memcpy(moved, pointer, old < size ? old : size);
            CountFreed(pointer);
            mi_free(pointer);
            return moved;
        }
        // In place (mi_realloc keeps a block whose usable size holds the request), the slack stays at least one
        // byte: a usable size fills its own bin (mi_good_size(usable) == usable), so Request(usable) asks for more.
        void* block = mi_realloc(pointer, Request(size));
        if (block == nullptr) {
            SetLastError(ERROR_NOT_ENOUGH_MEMORY);
            return nullptr;  // like HeapReAlloc: the old block stays valid
        }
        if ((flags & HEAP_ZERO_MEMORY) && size > old) {
            std::memset(static_cast<unsigned char*>(block) + old, 0, size - old);
        }
        return Mark(block, size);
    }
    if (pointer != nullptr && !Switched()) sb::Increment(&EU4SB_MimallocStats.misses);
    return g_realReAlloc(heap, flags, pointer, size);
}

extern "C" SIZE_T WINAPI SB_HeapSize(HANDLE heap, DWORD flags, LPCVOID pointer) {
    if (pointer != nullptr && heap == g_processHeap && Owned(pointer)) {
        const std::size_t usable = mi_usable_size(pointer);
        std::size_t size = usable;
        if (!SizeOf(pointer, usable, &size)) sb::Increment(&EU4SB_MimallocStats.mismatches);
        return size;
    } else if (pointer != nullptr && !Switched()) {
        sb::Increment(&EU4SB_MimallocStats.misses);
    }
    return g_realSize(heap, flags, pointer);
}

namespace sb {

namespace {

anvil::FunctionHook<LPVOID(HANDLE, DWORD, SIZE_T)> g_allocHook;
anvil::FunctionHook<BOOL(HANDLE, DWORD, LPVOID)> g_freeHook;
anvil::FunctionHook<LPVOID(HANDLE, DWORD, LPVOID, SIZE_T)> g_reAllocHook;
anvil::FunctionHook<SIZE_T(HANDLE, DWORD, LPCVOID)> g_sizeHook;

// The pointer eu4.exe's import slot of KERNEL32.dll!<function> holds now, or 0.
uintptr_t ImportSlotValue(const char* function) {
    auto* base = reinterpret_cast<const unsigned char*>(anvil::Host{}.game().image_base);
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    const auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (dir.VirtualAddress == 0) return 0;
    for (auto* desc = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR*>(base + dir.VirtualAddress); desc->Name != 0; ++desc) {
        if (_stricmp(reinterpret_cast<const char*>(base + desc->Name), "KERNEL32.dll") != 0) continue;
        const auto* names = reinterpret_cast<const IMAGE_THUNK_DATA64*>(
            base + (desc->OriginalFirstThunk ? desc->OriginalFirstThunk : desc->FirstThunk));
        const auto* slots = reinterpret_cast<const IMAGE_THUNK_DATA64*>(base + desc->FirstThunk);
        for (; names->u1.AddressOfData != 0; ++names, ++slots) {
            if (IMAGE_SNAP_BY_ORDINAL64(names->u1.Ordinal)) continue;
            const auto* byName = reinterpret_cast<const IMAGE_IMPORT_BY_NAME*>(base + names->u1.AddressOfData);
            if (std::strcmp(reinterpret_cast<const char*>(byName->Name), function) == 0) {
                return static_cast<uintptr_t>(slots->u1.Function);
            }
        }
    }
    return 0;
}

}  // namespace

bool InstallMimalloc(anvil::Host& host, Mode mode) {
    if (mode == Mode::Off) return false;
    HMODULE kernel32 = GetModuleHandleW(L"kernel32.dll");
    if (kernel32 == nullptr) return false;
    // All four import slots must still hold exactly the kernel32 export (no
    // other hook in between) before any is replaced: mimalloc must own every
    // block it frees.
    for (const char* name : {"HeapAlloc", "HeapFree", "HeapReAlloc", "HeapSize"}) {
        const uintptr_t expected = reinterpret_cast<uintptr_t>(GetProcAddress(kernel32, name));
        if (expected == 0 || ImportSlotValue(name) != expected) {
            Log(ANVIL_LOG_WARNING, "mimalloc: import slot of %s is not the kernel32 export; module off", name);
            return false;
        }
    }
    g_processHeap = GetProcessHeap();
    g_startupOnly = mode == Mode::Startup;
    mi_process_init();
    Undo undo;
    // Anvil enables the four together when load() returns, at the entry point
    // (only the main thread runs game code); HeapAlloc is still requested last.
    host.replace_import(g_freeHook, "KERNEL32.dll", "HeapFree", &SB_HeapFree);
    undo.add(g_freeHook);
    host.replace_import(g_reAllocHook, "KERNEL32.dll", "HeapReAlloc", &SB_HeapReAlloc);
    undo.add(g_reAllocHook);
    host.replace_import(g_sizeHook, "KERNEL32.dll", "HeapSize", &SB_HeapSize);
    undo.add(g_sizeHook);
    host.replace_import(g_allocHook, "KERNEL32.dll", "HeapAlloc", &SB_HeapAlloc);
    undo.add(g_allocHook);
    g_realFree = g_freeHook.next_pointer();
    g_realReAlloc = g_reAllocHook.next_pointer();
    g_realSize = g_sizeHook.next_pointer();
    g_realAlloc = g_allocHook.next_pointer();
    undo.keep();
    InterlockedExchange(&EU4SB_MimallocStats.mode, 1);
    InterlockedExchange(&EU4SB_MimallocStats.initialized, 1);
    return true;
}

void CollectMimalloc(const char* reason) {
    if (!g_startupOnly || EU4SB_MimallocStats.mode != 1) return;
    const auto commitMiB = [] {
        PROCESS_MEMORY_COUNTERS_EX counters{};
        GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters),
                             sizeof(counters));
        return static_cast<double>(counters.PrivateUsage) / (1024.0 * 1024.0);
    };
    const double before = commitMiB();
    const LONG64 freed = InterlockedExchange64(&g_freedSinceCollect, 0);
    const LONG64 start = Ticks();
    mi_collect(true);
    Log(ANVIL_LOG_INFO, "mimalloc: freed pages returned at %s in %.1f ms (%.0f MiB freed since the last), "
        "commit %.0f -> %.0f MiB", reason, TicksToMs(Ticks() - start), static_cast<double>(freed) / (1024.0 * 1024.0),
        before, commitMiB());
}

bool CollectMimallocIfDue() {
    if (!g_startupOnly || g_freedSinceCollect < kCollectAfterBytes) return false;
    CollectMimalloc("64 MiB freed");
    return true;
}

void ReportMimalloc() {
    LogStats("mimalloc", EU4SB_MimallocStats);
    bench::SetCounters("mimalloc", EU4SB_MimallocStats);
}

bool EnableMimallocScopes(bool check) noexcept {
    if (!g_startupOnly || EU4SB_MimallocStats.mode != 1) return false;
    g_scopeCheck = g_scopeCheck || check;
    g_scopes = true;
    return true;
}

void EnterMimallocScope() noexcept { ++t_scope; }
void LeaveMimallocScope() noexcept { --t_scope; }

MimallocScopeCounts ReadMimallocScopeCounts() noexcept {
    return {g_scopeAllocs, g_scopeReallocs, g_scopeFrees, g_scopeMismatches};
}

#ifdef SB_MIMALLOC_TEST
// The heap functions without the import slots, for tests/test_mimalloc_heap.cpp.
void InitMimallocForTest(Mode mode) {
    HMODULE kernel32 = GetModuleHandleW(L"kernel32.dll");
    g_realAlloc = reinterpret_cast<HeapAllocFn>(GetProcAddress(kernel32, "HeapAlloc"));
    g_realFree = reinterpret_cast<HeapFreeFn>(GetProcAddress(kernel32, "HeapFree"));
    g_realReAlloc = reinterpret_cast<HeapReAllocFn>(GetProcAddress(kernel32, "HeapReAlloc"));
    g_realSize = reinterpret_cast<HeapSizeFn>(GetProcAddress(kernel32, "HeapSize"));
    g_processHeap = GetProcessHeap();
    g_startupOnly = mode == Mode::Startup;
    mi_process_init();
    InterlockedExchange(&EU4SB_MimallocStats.mode, 1);
}
#endif

}  // namespace sb
