// Diagnostic (off by default): what the game's parallel loops cost, per call site and day class.
//
// Hooks the loop's start 0x1798A0 and the caller's wait 0x179E90 at their entries and calls on. Per loop it
// records the item count, the tasks the start queued (the machine's threads - 1 for behaviour 2, whatever the
// count), the start's time (dispatch: the work data, the task objects, one signal per task) and the wait's time.
// For behaviour 2 without an end function (the game's loop template) it also times the items: the start gets the
// probe's own item function, which keeps a copy of the game's and calls it, with the same index and abort flag,
// on the same thread. That gives the items each side ran (the caller, the tasks), their times, when the first
// task started an item (the wake-up) and when the last item ended, so the caller's final spin, the part of the
// wait after the last item, follows. Copying the game's item function once more is all the wrapper adds besides
// the two QPC reads and a few atomic operations per item (tens of ns: tiny items look slower than they are).
//
// Keys: the start's return address (an RVA: the template instance, one per loop body), the day kind and whether
// the caller is the daily tick's thread or another (a loop inside an item). Files every 5 s:
// parfor_probe_sites.tsv (per key, both day-class conventions) and parfor_probe_sizes.tsv (per item-count class).
#include "modules.hpp"
#include "../file_write.hpp"
#include "day_kind.hpp"
#include "parfor_probe_core.hpp"

#include <intrin.h>

#include <array>
#include <functional>
#include <memory>
#include <new>
#include <sstream>
#include <string>
#include <unordered_map>

extern "C" {
// requests = loops, hits = loops with timed items, skips = loops without (another behaviour or an end function),
// misses = loops not counted (too deep a nesting, no memory, or a start without its wait), mode = 1 on.
__declspec(dllexport) sb::Stats EU4SB_ParforProbeStats = SB_STATS_INIT;
}

namespace {

namespace pf = sb::parfor;

// The game's abort flag of a loop (one pointer); the item function only passes it on.
struct GameAtomic32 {
    void* value;
};
// The game's item function type. MSVC's std::function: 0x40 bytes, the callable's object at +0x38 (the game's
// own code reads it there, symbols.toml's function_impl_offset), and its calls through slots 0 (copy), 2 (call)
// and 4 (destroy). WrapperWorks() checks that this build's std::function does the same before the probe uses it.
using ItemFunction = std::function<void(int, GameAtomic32&)>;
static_assert(sizeof(ItemFunction) == 0x40, "the game's std::function is 0x40 bytes");

constexpr DWORD kWriteEveryMs = 5000;
constexpr int kDepth = 16;          // nested loops per thread the probe follows
constexpr int kBehaviourSteal = 2;  // the caller takes items while it waits

anvil::HookOf<sym::workset_start> g_startHook;
anvil::HookOf<sym::workset_wait> g_waitHook;
sym::Types::workset_start::Pointer g_start = nullptr;
sym::Types::workset_wait::Pointer g_wait = nullptr;
std::size_t g_behaviourOffset = 0, g_workDataOffset = 0, g_implOffset = 0, g_taskCountOffset = 0;
std::uintptr_t g_imageBase = 0, g_imageEnd = 0;
bool g_wrap = false;
std::wstring* g_dir = nullptr;

std::int64_t Cas(volatile std::int64_t* where, std::int64_t desired, std::int64_t expected) noexcept {
    return InterlockedCompareExchange64(reinterpret_cast<volatile LONG64*>(where), desired, expected);
}

// One loop between its start and its wait.
struct Loop {
    void* workset = nullptr;
    std::uint64_t key = 0;
    DWORD callerTid = 0;
    pf::CallRecord r;
    ItemFunction inner;  // the game's item function (a copy, as the work data holds one)
    // Written by the caller only:
    std::int32_t itemsCaller = 0;
    std::int64_t workCaller = 0;
    // Written by any thread:
    volatile LONG itemsOthers = 0;
    volatile std::int64_t workOthers = 0;
    volatile std::int64_t firstOtherBegin = 0;
    volatile std::int64_t lastEnd = 0;
};

thread_local Loop* t_stack[kDepth] = {};
thread_local int t_depth = 0;

SRWLOCK g_lock = SRWLOCK_INIT;
std::unordered_map<std::uint64_t, pf::Sums>* g_sites = nullptr;
pf::Sums g_sizes[sb::kDayKinds][pf::kSizeClasses];
volatile LONG64 g_days[sb::kDayKinds] = {};

void RunItem(Loop* loop, int index, GameAtomic32& abort) {
    const std::int64_t begin = sb::Ticks();
    const bool caller = GetCurrentThreadId() == loop->callerTid;
    if (!caller) pf::StoreMin(&loop->firstOtherBegin, begin, Cas);
    loop->inner(index, abort);
    const std::int64_t end = sb::Ticks();
    if (caller) {
        ++loop->itemsCaller;
        loop->workCaller += end - begin;
    } else {
        InterlockedIncrement(&loop->itemsOthers);
        InterlockedExchangeAdd64(reinterpret_cast<volatile LONG64*>(&loop->workOthers), end - begin);
    }
    pf::StoreMax(&loop->lastEnd, end, Cas);
}

void Record(Loop* loop) {
    pf::CallRecord& r = loop->r;
    if (r.timedItems) {
        r.itemsCaller = loop->itemsCaller;
        r.itemsOthers = loop->itemsOthers;
        r.workCaller = loop->workCaller;
        r.workOthers = loop->workOthers;
        r.firstOtherBegin = loop->firstOtherBegin;
        r.lastEnd = loop->lastEnd;
    }
    const int kind = pf::KindOf(loop->key);
    AcquireSRWLockExclusive(&g_lock);
    try {
        (*g_sites)[loop->key].Add(r);
    } catch (...) {
    }
    g_sizes[kind][pf::SizeClass(r.items)].Add(r);
    ReleaseSRWLockExclusive(&g_lock);
    sb::Increment(&EU4SB_ParforProbeStats.requests);
    sb::Increment(r.timedItems ? &EU4SB_ParforProbeStats.hits : &EU4SB_ParforProbeStats.skips);
}

void StartDetour(void* workset, std::int32_t unused, std::int32_t start, std::int32_t count, const void* item,
                 const void* onEnd) {
    std::unique_ptr<Loop> loop;
    if (t_depth < kDepth) loop.reset(new (std::nothrow) Loop);
    if (!loop) {
        sb::Increment(&EU4SB_ParforProbeStats.misses);
        g_start(workset, unused, start, count, item, onEnd);
        return;
    }
    const auto ret = reinterpret_cast<std::uintptr_t>(_ReturnAddress());
    const std::uint32_t site = ret >= g_imageBase && ret < g_imageEnd ? static_cast<std::uint32_t>(ret - g_imageBase) : 0;
    const DWORD tid = GetCurrentThreadId();
    loop->workset = workset;
    loop->key = pf::Key(site, sb::CurrentDayKind(), tid != sb::DayThreadId());
    loop->callerTid = tid;
    loop->r.items = count;

    // The game's loop template: behaviour 2, an item function and no end function.
    const bool steal = sb::Read<std::int32_t>(workset, g_behaviourOffset) == kBehaviourSteal;
    const bool noEnd = onEnd == nullptr || sb::Read<const void*>(onEnd, g_implOffset) == nullptr;
    const bool hasItem = item != nullptr && sb::Read<const void*>(item, g_implOffset) != nullptr;
    ItemFunction wrapper;
    const void* passed = item;
    if (g_wrap && steal && noEnd && hasItem) {
        try {
            loop->inner = *static_cast<const ItemFunction*>(item);
            Loop* const target = loop.get();
            wrapper = [target](int index, GameAtomic32& abort) { RunItem(target, index, abort); };
            passed = &wrapper;
            loop->r.timedItems = true;
        } catch (...) {
            loop->inner = nullptr;
        }
    }
    loop->r.startBegin = sb::Ticks();
    g_start(workset, unused, start, count, passed, onEnd);
    loop->r.startEnd = sb::Ticks();
    const unsigned char* data = sb::Read<const unsigned char*>(workset, g_workDataOffset);
    loop->r.tasks = data != nullptr ? sb::Read<std::int32_t>(data, g_taskCountOffset) : 0;
    t_stack[t_depth++] = loop.release();
}

void WaitDetour(void* workset) {
    const std::int64_t begin = sb::Ticks();
    g_wait(workset);
    const std::int64_t end = sb::Ticks();
    // The loop of this work set on this thread's stack. Loops inside the items were started and waited for
    // within the call, so their entries are gone again.
    int at = t_depth - 1;
    while (at >= 0 && t_stack[at]->workset != workset) --at;
    if (at < 0) return;  // a wait without a start the probe saw (a destructor's, or a start past kDepth)
    // Starts above it on this thread whose wait never came: counted without a wait. Their items may still run
    // in the tasks when they were wrapped, so those entries are never freed.
    for (int d = at + 1; d < t_depth; ++d) {
        Loop* lost = t_stack[d];
        Record(lost);
        sb::Increment(&EU4SB_ParforProbeStats.misses);
        if (!lost->r.timedItems) delete lost;
    }
    Loop* loop = t_stack[at];
    t_depth = at;
    loop->r.waitBegin = begin;
    loop->r.waitEnd = end;
    Record(loop);
    delete loop;  // every item has returned: the wait ends only after the finished count reached the last index
}

// This build's std::function calls the callable as the game's code does: slot 2 with (object, &index, &flag),
// copies it with slot 0 and destroys a copy with slot 4, the object at +0x38.
bool WrapperWorks() {
    int seen = -1;
    GameAtomic32 flag{&seen};
    ItemFunction f = [&seen](int index, GameAtomic32& a) { seen = a.value == &seen ? index : -2; };
    using Call = void(__fastcall*)(void* self, int* index, GameAtomic32* flag);
    using Copy = void*(__fastcall*)(void* self, void* where);
    using Destroy = void(__fastcall*)(void* self, bool deallocate);
    void* impl = sb::Read<void*>(&f, g_implOffset);
    if (impl != static_cast<void*>(&f)) return false;  // a small callable sits in the object itself
    void** vtable = *static_cast<void***>(impl);
    int index = 7;
    reinterpret_cast<Call>(vtable[2])(impl, &index, &flag);
    if (seen != 7) return false;
    alignas(16) unsigned char space[0x40] = {};
    void* copy = reinterpret_cast<Copy>(vtable[0])(impl, space);
    if (copy != space) return false;
    index = 9;
    reinterpret_cast<Call>((*static_cast<void***>(copy))[2])(copy, &index, &flag);
    reinterpret_cast<Destroy>((*static_cast<void***>(copy))[4])(copy, false);
    return seen == 9;
}

void OnDay(int kind, std::int64_t) { InterlockedIncrement64(&g_days[kind]); }

// One row per class in both conventions and one for outside the daily tick, from sums per day kind.
template <class Row>
void ClassRows(std::ostream& out, const std::string& head, const std::array<pf::Sums, sb::kDayKinds>& perKind,
               Row&& row) {
    for (int convention = 0; convention < 2; ++convention) {
        for (int c = 0; c < sb::kDayClasses; ++c) {
            pf::Sums sum;
            LONG64 days = 0;
            for (int k = 0; k < sb::kDayKindsInDay; ++k) {
                if ((convention == 0 ? sb::EntryClass(k) : sb::AfterClass(k)) != c) continue;
                sum.Add(perKind[k]);
                days += g_days[k];
            }
            if (sum.calls == 0) continue;
            out << head << (convention == 0 ? "entry\t" : "after\t") << sb::DayClassName(c) << "\t" << days << "\t";
            row(sum);
            out << "\n";
        }
    }
    if (perKind[sb::kOutside].calls != 0) {
        out << head << "outside\t-\t-\t";
        row(perKind[sb::kOutside]);
        out << "\n";
    }
}

void SumColumns(std::ostream& out, const pf::Sums& s) {
    const double ms = sb::TicksToMs(1);
    out << s.calls << "\t" << s.items << "\t" << s.maxItems << "\t" << s.tasks << "\t" << s.dispatch * ms << "\t"
        << s.waited << "\t" << s.wait * ms << "\t" << s.timed << "\t" << s.itemsCaller << "\t" << s.itemsOthers
        << "\t" << s.workCaller * ms << "\t" << s.workOthers * ms << "\t" << s.spin * ms << "\t" << s.woken << "\t"
        << s.wake * ms << "\t" << s.idleTasks << "\t" << s.slower;
}

constexpr const char* kColumns =
    "convention\tclass\tdays\tcalls\titems\tmax_items\ttasks\tdispatch_ms\twaited\twait_ms\ttimed\titems_caller\t"
    "items_tasks\twork_caller_ms\twork_tasks_ms\tspin_ms\twoken\twake_ms\tidle_task_calls\tslower_than_serial\n";

void WriteFiles() {
    try {
        std::unordered_map<std::uint64_t, pf::Sums> sites;
        pf::Sums sizes[sb::kDayKinds][pf::kSizeClasses];
        AcquireSRWLockShared(&g_lock);
        sites = *g_sites;
        std::memcpy(sizes, g_sizes, sizeof(sizes));
        ReleaseSRWLockShared(&g_lock);

        // Per site and caller: sums per day kind.
        std::unordered_map<std::uint64_t, std::array<pf::Sums, sb::kDayKinds>> bySite;
        for (const auto& [key, sums] : sites) {
            bySite[key & ~std::uint64_t{0xFF00}][pf::KindOf(key)].Add(sums);
        }
        std::ostringstream out;
        out << "site\tcaller\t" << kColumns;
        char site[32];
        for (const auto& [key, perKind] : bySite) {
            std::snprintf(site, sizeof(site), "0x%X\t%s\t", pf::SiteOf(key), pf::NestedOf(key) ? "nested" : "main");
            ClassRows(out, site, perKind, [&](const pf::Sums& s) { SumColumns(out, s); });
        }
        std::ostringstream bySize;
        bySize << "items_from\t" << kColumns;
        for (int z = 0; z < pf::kSizeClasses; ++z) {
            std::array<pf::Sums, sb::kDayKinds> perKind;
            for (int k = 0; k < sb::kDayKinds; ++k) perKind[k] = sizes[k][z];
            ClassRows(bySize, std::to_string(pf::SizeClassFrom(z)) + "\t", perKind,
                      [&](const pf::Sums& s) { SumColumns(bySize, s); });
        }
        sb::ReplaceFileWith(*g_dir + L"\\parfor_probe_sites.tsv", out.str());
        sb::ReplaceFileWith(*g_dir + L"\\parfor_probe_sizes.tsv", bySize.str());
    } catch (...) {
    }
}

DWORD WINAPI WriterThread(void*) {
    for (;;) {
        Sleep(kWriteEveryMs);
        if (sb::DaySerial() != 0) WriteFiles();
    }
}

}  // namespace

namespace sb {

bool InstallParforProbe(anvil::Host& host, Mode mode) {
    if (mode == Mode::Off) return false;
    try {
        g_dir = new std::wstring(host.data_dir().wstring());
        g_sites = new std::unordered_map<std::uint64_t, pf::Sums>();
    } catch (...) {
        return false;
    }
    g_behaviourOffset = static_cast<std::size_t>(sym::Types::workset_start::behaviour_offset);
    g_workDataOffset = static_cast<std::size_t>(sym::Types::workset_start::work_data_offset);
    g_implOffset = static_cast<std::size_t>(sym::Types::workset_wait::function_impl_offset);
    g_taskCountOffset = static_cast<std::size_t>(sym::Types::workset_wait::task_count_offset);
    const HMODULE image = GetModuleHandleW(nullptr);
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(image);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(reinterpret_cast<const unsigned char*>(image) + dos->e_lfanew);
    g_imageBase = reinterpret_cast<std::uintptr_t>(image);
    g_imageEnd = g_imageBase + nt->OptionalHeader.SizeOfImage;
    g_wrap = WrapperWorks();
    Undo undo;
    host.hook(g_startHook, sym::workset_start, &StartDetour);
    undo.add(g_startHook);
    host.hook(g_waitHook, sym::workset_wait, &WaitDetour);
    undo.add(g_waitHook);
    g_start = g_startHook.next_pointer();
    g_wait = g_waitHook.next_pointer();
    InstallDayClock(host, &OnDay);
    undo.keep();
    HANDLE thread = CreateThread(nullptr, 0, WriterThread, nullptr, 0, nullptr);
    if (thread != nullptr) {
        SetThreadDescription(thread, L"bellows parfor_probe writer");
        CloseHandle(thread);
    }
    InterlockedExchange(&EU4SB_ParforProbeStats.mode, 1);
    InterlockedExchange(&EU4SB_ParforProbeStats.initialized, 1);
    Log(ANVIL_LOG_INFO,
        "parfor_probe: timing the game's parallel loops (0x1798A0, 0x179E90) per call site and day class%s; "
        "parfor_probe*.tsv every %u s",
        g_wrap ? ", items included" : "; items not timed (this build's std::function differs from the game's)",
        kWriteEveryMs / 1000);
    return true;
}

}  // namespace sb
