// Diagnostic (off by default): how much the game allocates per day class, thread and size.
//
// Replaces eu4.exe's imports of HeapAlloc, HeapReAlloc and HeapFree with counting functions that call the next
// link (Anvil chains import replacements). The Diagnostics module comes after the mimalloc module, so its link is
// inside mimalloc's: while mimalloc serves the game (until the main menu by default, the whole session with
// mimalloc_scope = "session") the probe sees only the calls mimalloc passes on (blocks of 1 MiB and more, other
// heaps, and frees of blocks it did not allocate). From the main menu on, with the default scope, it sees every
// new block; frees of blocks mimalloc allocated before the menu stay with mimalloc.
//
// Per thread (a slot each; the thread that runs the daily tick is "main"), day kind (day_kind.hpp, written in
// both conventions) and size class (log2 of the requested bytes): allocations, reallocations, frees, bytes.
// Every 16th call on a thread is timed, so the files carry an estimate of the time spent in the heap. It is an
// upper bound: the pair of QPC reads around a call costs tens of ns, about as much as a small block from the
// low-fragmentation heap. Each of the first 63 threads has a slot of its own, written only by that thread, so
// its hot path takes no lock and no atomic operation; slots are not given back when a thread exits, and the
// threads after those share the last slot ("others") under an exclusive lock.
//
// The game is usually closed without a clean exit, so a background thread writes alloc_probe*.tsv every 5 s.
#include "modules.hpp"
#include "../file_write.hpp"
#include "day_kind.hpp"

#include <sstream>
#include <string>

extern "C" {
// requests = allocations, hits = frees, skips = reallocations, mode = 1 on.
__declspec(dllexport) sb::Stats EU4SB_AllocProbeStats = SB_STATS_INIT;
}

namespace {

constexpr DWORD kWriteEveryMs = 5000;
// Slots are not given back when a thread exits: after 63 threads every new one counts in the shared "others"
// slot, and a slot keeps the name its thread had when the writer first read it.
constexpr int kSlots = 64;  // the last one is shared by every thread beyond it
constexpr int kSizes = 33;  // log2 classes 0..31, and 32 for 4 GiB and more
constexpr int kTimeEvery = 16;
enum Op : int { kAlloc, kRealloc, kFree, kOps };

anvil::FunctionHook<LPVOID(HANDLE, DWORD, SIZE_T)> g_allocHook;
anvil::FunctionHook<LPVOID(HANDLE, DWORD, LPVOID, SIZE_T)> g_reAllocHook;
anvil::FunctionHook<BOOL(HANDLE, DWORD, LPVOID)> g_freeHook;
LPVOID(WINAPI* g_alloc)(HANDLE, DWORD, SIZE_T) = nullptr;
LPVOID(WINAPI* g_reAlloc)(HANDLE, DWORD, LPVOID, SIZE_T) = nullptr;
BOOL(WINAPI* g_free)(HANDLE, DWORD, LPVOID) = nullptr;
HANDLE g_processHeap = nullptr;

struct Cell {
    LONG64 calls[kOps] = {};
    LONG64 bytes = 0;         // requested by allocations and reallocations
    LONG64 otherHeap = 0;     // calls on a heap other than the process heap
    LONG64 timed = 0, timedTicks = 0;
};

struct SlotData {
    volatile LONG tid = 0;
    char name[64] = {};
    LONG64 tick = 0;  // this thread's call counter, for the timing sample
    Cell byKind[sb::kDayKinds];
    LONG64 sizeCalls[sb::kDayKinds][kSizes] = {};
    LONG64 sizeBytes[sb::kDayKinds][kSizes] = {};
};
SlotData* g_slots = nullptr;
SRWLOCK g_overflowLock = SRWLOCK_INIT;  // the shared last slot
volatile LONG g_dirty = 0;
std::wstring* g_dir = nullptr;
thread_local int t_slot = -1;

int SizeClass(SIZE_T bytes) noexcept {
    if (bytes == 0) return 0;
    unsigned long index = 0;
    _BitScanReverse64(&index, static_cast<unsigned long long>(bytes));
    return index < 32 ? static_cast<int>(index) : 32;
}

int SlotOfThread() noexcept {
    if (t_slot >= 0) return t_slot;
    const auto tid = static_cast<LONG>(GetCurrentThreadId());
    for (int i = 0; i < kSlots - 1; ++i) {
        if (InterlockedCompareExchange(&g_slots[i].tid, tid, 0) == 0) {
            // Thread names are set by the game after the thread starts; the writer reads them again later.
            t_slot = i;
            return i;
        }
    }
    t_slot = kSlots - 1;
    return t_slot;
}

// Counts one call around `call` (which returns its result).
template <class Call> auto Count(int op, HANDLE heap, SIZE_T bytes, Call&& call) {
    const int slot = SlotOfThread();
    SlotData& s = g_slots[slot];
    const int kind = sb::CurrentDayKind();
    const bool shared = slot == kSlots - 1;
    const bool timed = (++s.tick % kTimeEvery) == 0;  // racy in the shared slot: only the sample's spacing
    const LONG64 start = timed ? sb::Ticks() : 0;
    auto result = call();
    const LONG64 ticks = timed ? sb::Ticks() - start : 0;
    if (shared) AcquireSRWLockExclusive(&g_overflowLock);
    Cell& c = s.byKind[kind];
    ++c.calls[op];
    if (op != kFree) {
        c.bytes += static_cast<LONG64>(bytes);
        const int size = SizeClass(bytes);
        ++s.sizeCalls[kind][size];
        s.sizeBytes[kind][size] += static_cast<LONG64>(bytes);
    }
    if (heap != g_processHeap) ++c.otherHeap;
    if (timed) {
        ++c.timed;
        c.timedTicks += ticks;
    }
    if (shared) ReleaseSRWLockExclusive(&g_overflowLock);
    return result;
}

LPVOID WINAPI ProbeHeapAlloc(HANDLE heap, DWORD flags, SIZE_T bytes) {
    return Count(kAlloc, heap, bytes, [&] { return g_alloc(heap, flags, bytes); });
}

LPVOID WINAPI ProbeHeapReAlloc(HANDLE heap, DWORD flags, LPVOID block, SIZE_T bytes) {
    return Count(kRealloc, heap, bytes, [&] { return g_reAlloc(heap, flags, block, bytes); });
}

BOOL WINAPI ProbeHeapFree(HANDLE heap, DWORD flags, LPVOID block) {
    return Count(kFree, heap, 0, [&] { return g_free(heap, flags, block); });
}

std::string SlotName(int i) {
    if (i == kSlots - 1) return "others";
    const DWORD tid = static_cast<DWORD>(g_slots[i].tid);
    std::string name = tid == sb::DayThreadId() ? "main" : "thread";
    name += " " + std::to_string(tid);
    if (g_slots[i].name[0] == '\0') {
        HANDLE thread = OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, tid);
        if (thread != nullptr) {
            PWSTR description = nullptr;
            if (SUCCEEDED(GetThreadDescription(thread, &description)) && description != nullptr) {
                int n = 0;
                for (; description[n] != 0 && n < 63; ++n) {
                    g_slots[i].name[n] = description[n] < 128 ? static_cast<char>(description[n]) : '?';
                }
                g_slots[i].name[n] = '\0';
                LocalFree(description);
            }
            CloseHandle(thread);
        }
    }
    if (g_slots[i].name[0] != '\0') name += std::string(" ") + g_slots[i].name;
    return name;
}

// Adds one cell to another.
void AddCell(Cell& to, const Cell& from) noexcept {
    for (int op = 0; op < kOps; ++op) to.calls[op] += from.calls[op];
    to.bytes += from.bytes;
    to.otherHeap += from.otherHeap;
    to.timed += from.timed;
    to.timedTicks += from.timedTicks;
}

LONG64 CallsOf(const Cell& c) noexcept { return c.calls[kAlloc] + c.calls[kRealloc] + c.calls[kFree]; }

// One row per class in both conventions and one for outside the daily tick, from cells per day kind;
// `row` writes a cell's columns.
template <class Row> void ClassRows(std::ostream& out, const std::string& head, const Cell (&perKind)[sb::kDayKinds],
                                    Row&& row) {
    for (int convention = 0; convention < 2; ++convention) {
        for (int c = 0; c < sb::kDayClasses; ++c) {
            Cell sum;
            for (int k = 0; k < sb::kDayKindsInDay; ++k) {
                if ((convention == 0 ? sb::EntryClass(k) : sb::AfterClass(k)) == c) AddCell(sum, perKind[k]);
            }
            if (CallsOf(sum) == 0) continue;
            out << head << (convention == 0 ? "entry\t" : "after\t") << sb::DayClassName(c) << "\t";
            row(sum);
            out << "\n";
        }
    }
    if (CallsOf(perKind[sb::kOutside]) != 0) {
        out << head << "outside\t-\t";
        row(perKind[sb::kOutside]);
        out << "\n";
    }
}

void WriteFiles() {
    try {
        const double ms = sb::TicksToMs(1);
        std::ostringstream threads, sizes;
        threads << "thread\tconvention\tclass\tallocs\treallocs\tfrees\tbytes\tother_heap\tsampled\test_ms\n";
        LONG64 totals[kOps] = {};
        for (int i = 0; i < kSlots; ++i) {
            if (g_slots[i].tid == 0 && i != kSlots - 1) continue;
            Cell perKind[sb::kDayKinds];
            for (int k = 0; k < sb::kDayKinds; ++k) {
                AddCell(perKind[k], g_slots[i].byKind[k]);
                for (int op = 0; op < kOps; ++op) totals[op] += perKind[k].calls[op];
            }
            ClassRows(threads, SlotName(i) + "\t", perKind, [&](const Cell& c) {
                const double est = c.timed > 0 ? static_cast<double>(c.timedTicks) * static_cast<double>(CallsOf(c)) /
                                                     static_cast<double>(c.timed) * ms
                                               : 0;
                threads << c.calls[kAlloc] << "\t" << c.calls[kRealloc] << "\t" << c.calls[kFree] << "\t" << c.bytes
                        << "\t" << c.otherHeap << "\t" << c.timed << "\t" << est;
            });
        }
        // Sizes: allocations and reallocations by the requested size, all threads together.
        sizes << "size_from\tconvention\tclass\tcalls\tbytes\n";
        for (int z = 0; z < kSizes; ++z) {
            Cell perKind[sb::kDayKinds];
            for (int k = 0; k < sb::kDayKinds; ++k) {
                for (int i = 0; i < kSlots; ++i) {
                    perKind[k].calls[kAlloc] += g_slots[i].sizeCalls[k][z];
                    perKind[k].bytes += g_slots[i].sizeBytes[k][z];
                }
            }
            ClassRows(sizes, std::to_string(z == 0 ? 0ull : 1ull << z) + "\t", perKind,
                      [&](const Cell& c) { sizes << c.calls[kAlloc] << "\t" << c.bytes; });
        }
        InterlockedExchange64(&EU4SB_AllocProbeStats.requests, totals[kAlloc]);
        InterlockedExchange64(&EU4SB_AllocProbeStats.skips, totals[kRealloc]);
        InterlockedExchange64(&EU4SB_AllocProbeStats.hits, totals[kFree]);
        sb::ReplaceFileWith(*g_dir + L"\\alloc_probe_threads.tsv", threads.str());
        sb::ReplaceFileWith(*g_dir + L"\\alloc_probe_sizes.tsv", sizes.str());
    } catch (...) {
    }
}

DWORD WINAPI WriterThread(void*) {
    for (;;) {
        Sleep(kWriteEveryMs);
        if (sb::DaySerial() != 0 || sb::ReadyReached()) WriteFiles();
    }
}

}  // namespace

namespace sb {

bool InstallAllocProbe(anvil::Host& host, Mode mode) {
    if (mode == Mode::Off) return false;
    try {
        g_dir = new std::wstring(host.data_dir().wstring());
        g_slots = new SlotData[kSlots];
    } catch (...) {
        return false;
    }
    g_processHeap = GetProcessHeap();
    Undo undo;
    host.replace_import(g_freeHook, "KERNEL32.dll", "HeapFree", &ProbeHeapFree);
    undo.add(g_freeHook);
    host.replace_import(g_reAllocHook, "KERNEL32.dll", "HeapReAlloc", &ProbeHeapReAlloc);
    undo.add(g_reAllocHook);
    host.replace_import(g_allocHook, "KERNEL32.dll", "HeapAlloc", &ProbeHeapAlloc);
    undo.add(g_allocHook);
    g_free = g_freeHook.next_pointer();
    g_reAlloc = g_reAllocHook.next_pointer();
    g_alloc = g_allocHook.next_pointer();
    InstallDayClock(host, nullptr);
    undo.keep();
    HANDLE thread = CreateThread(nullptr, 0, WriterThread, nullptr, 0, nullptr);
    if (thread != nullptr) {
        SetThreadDescription(thread, L"bellows alloc_probe writer");
        CloseHandle(thread);
    }
    InterlockedExchange(&EU4SB_AllocProbeStats.mode, 1);
    InterlockedExchange(&EU4SB_AllocProbeStats.initialized, 1);
    Log(ANVIL_LOG_INFO, "alloc_probe: counting the game's heap calls per thread, day class and size; counters in "
        "alloc_probe*.tsv every %u s", kWriteEveryMs / 1000);
    return true;
}

}  // namespace sb
