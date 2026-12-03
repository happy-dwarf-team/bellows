// parfor_tasks (off by default): the game's parallel loops queue no more tasks than they have items to share.
//
// The loop template (start 0x1798A0, wait 0x179E90) queues the machine's threads - 1 tasks whatever the item count:
// each is a few heap objects, a lock of the short-task queue and a signal on the caller's thread, and a wake-up on
// a worker that then finds no index left. The module hooks the start, which marks a loop of behaviour 2 without an
// end function, and the work data's allocation 0x17A070 (called only by the start), which lowers the task count
// it set to items - 1 (none for 0 or 1 items) before the start queues them. The claim protocol, the items and the
// wait stay the game's; why that gives the same results is in parfor_tasks_core.hpp. It also puts a `pause` into
// the wait's spin once every index is claimed (a byte patch in the wait's own padding): same exit, fewer rounds of
// the two atomic operations each round makes on the work data's reference count while the last items finish.
//
// The check: the start gets the module's own item function, which keeps a copy of the game's, counts each index's
// runs and calls it with the same index and abort flag on the same thread; after the wait every index must have
// run exactly once (a loop aborted by an item is not compared). "verify" checks every loop, "on" every 64th; after a
// difference the module queues the game's count again for good. Counters every 5 s in parfor_tasks.tsv.
#include "modules.hpp"
#include "../file_write.hpp"
#include "parfor_tasks_core.hpp"
#include "workset_function.hpp"

#include <array>
#include <memory>
#include <cstring>
#include <span>
#include <sstream>
#include <string>

extern "C" {
// requests = loops of the template (behaviour 2, no end function), hits = loops given fewer tasks, skips = other
// loops, verifications = loops checked, mismatches = checks that differed, cacheDisabled = 1 after a difference,
// mode = 1 on / 2 verify.
__declspec(dllexport) sb::Stats EU4SB_ParforTasksStats = SB_STATS_INIT;
}

namespace {

namespace pt = sb::parfor_tasks;
using sb::workset::GameAtomic32;
using sb::workset::ItemFunction;

constexpr DWORD kWriteEveryMs = 5000;
constexpr LONG64 kCheckEvery = 64;  // "on": one loop in 64 is checked
constexpr int kDepth = 16;          // nested checked loops per thread
constexpr int kBehaviourSteal = 2;  // the caller takes items while it waits

anvil::HookOf<sym::workset_start> g_startHook;
anvil::HookOf<sym::workset_init> g_initHook;
anvil::HookOf<sym::workset_wait> g_waitHook;
anvil::Change g_spinPatch;
sym::Types::workset_start::Pointer g_start = nullptr;
sym::Types::workset_init::Pointer g_init = nullptr;
sym::Types::workset_wait::Pointer g_wait = nullptr;
std::size_t g_behaviourOffset = 0, g_workDataOffset = 0, g_implOffset = 0, g_taskCountOffset = 0, g_abortOffset = 0;
bool g_verifyOnly = false;
bool g_canCheck = false;  // this build's std::function works as the game's
volatile LONG64 g_checkSequence = 0;
volatile LONG64 g_nativeTasks = 0, g_queuedTasks = 0;
volatile LONG g_loggedDifference = 0;
std::wstring* g_dir = nullptr;

// The item count of the loop whose start is running on this thread (-1: none, or not the template).
thread_local std::int32_t t_items = -1;

// A checked loop between its start and its wait.
struct Check {
    void* workset = nullptr;
    std::int32_t start = 0;
    pt::ItemRuns runs;
    ItemFunction inner;  // the game's item function (a copy, as the work data holds one)
    explicit Check(std::int32_t count) : runs(count) {}
};
thread_local Check* t_checks[kDepth] = {};
thread_local int t_depth = 0;

bool Capping() noexcept { return EU4SB_ParforTasksStats.cacheDisabled == 0; }

void RunItem(Check* check, int index, GameAtomic32& abort) {
    check->runs.Ran(index - check->start, [](volatile long* n) { InterlockedIncrement(n); });
    check->inner(index, abort);
}

void StartDetour(void* workset, std::int32_t unused, std::int32_t start, std::int32_t count, const void* item,
                 const void* onEnd) {
    const bool steal = sb::Read<std::int32_t>(workset, g_behaviourOffset) == kBehaviourSteal;
    const bool noEnd = onEnd == nullptr || sb::workset::Impl(onEnd, g_implOffset) == nullptr;
    const bool hasItem = item != nullptr && sb::workset::Impl(item, g_implOffset) != nullptr;
    if (!steal || !noEnd || !hasItem || !Capping()) {
        sb::Increment(&EU4SB_ParforTasksStats.skips);
        g_start(workset, unused, start, count, item, onEnd);
        return;
    }
    sb::Increment(&EU4SB_ParforTasksStats.requests);
    std::unique_ptr<Check> check;
    ItemFunction wrapper;
    const void* passed = item;
    if (g_canCheck && t_depth < kDepth &&
        (g_verifyOnly || (InterlockedIncrement64(&g_checkSequence) % kCheckEvery) == 0)) {
        try {
            check.reset(new Check(count));
            if (!check->runs.ok()) throw std::bad_alloc();
            check->workset = workset;
            check->start = start;
            check->inner = *static_cast<const ItemFunction*>(item);
            Check* const target = check.get();
            wrapper = [target](int index, GameAtomic32& abort) { RunItem(target, index, abort); };
            passed = &wrapper;
        } catch (...) {
            check.reset();
            passed = item;
        }
    }
    t_items = count;
    g_start(workset, unused, start, count, passed, onEnd);
    t_items = -1;
    if (check) t_checks[t_depth++] = check.release();
}

void* InitDetour(void* out, std::int32_t behaviour, std::int32_t* tasks, std::int32_t start, std::int32_t count) {
    void* result = g_init(out, behaviour, tasks, start, count);
    const std::int32_t items = t_items;
    t_items = -1;  // one allocation per start
    if (items < 0 || behaviour != kBehaviourSteal || items != count || tasks == nullptr) return result;
    const std::int32_t native = *tasks;
    const std::int32_t cap = pt::TaskCap(native, count);
    InterlockedExchangeAdd64(&g_nativeTasks, native);
    InterlockedExchangeAdd64(&g_queuedTasks, cap);
    if (cap >= native) return result;
    unsigned char* data = *static_cast<unsigned char**>(out);
    *tasks = cap;  // the start queues this many
    if (data != nullptr) *reinterpret_cast<std::int32_t*>(data + g_taskCountOffset) = cap;
    sb::Increment(&EU4SB_ParforTasksStats.hits);
    return result;
}

void WaitDetour(void* workset) {
    g_wait(workset);
    int at = t_depth - 1;
    while (at >= 0 && t_checks[at]->workset != workset) --at;
    if (at < 0) return;
    // Checked starts above it whose wait never came: their items may still run, so those entries are never freed.
    Check* check = t_checks[at];
    t_depth = at;
    // Every item has returned: the wait ends only after the finished count reached the last index.
    const unsigned char* data = sb::Read<const unsigned char*>(workset, g_workDataOffset);
    const long* aborted = data != nullptr ? sb::Read<const long*>(data, g_abortOffset) : nullptr;
    if (aborted == nullptr || *aborted == 0) {
        const pt::ItemRuns::Result r = check->runs.Check();
        sb::Increment(&EU4SB_ParforTasksStats.verifications);
        if (!r.same()) {
            sb::Increment(&EU4SB_ParforTasksStats.mismatches);
            InterlockedExchange(&EU4SB_ParforTasksStats.cacheDisabled, 1);
            if (InterlockedExchange(&g_loggedDifference, 1) == 0) {
                sb::Log(ANVIL_LOG_WARNING,
                        "parfor_tasks: a loop of %d items ran %d indices never and %d more than once%s; the game's "
                        "task count from now on",
                        check->runs.count(), r.missing, r.twice, r.outside ? ", and an index outside it" : "");
            }
        }
    }
    delete check;
}

void WriteFile() {
    const sb::Stats& s = EU4SB_ParforTasksStats;
    try {
        std::ostringstream out;
        out << "mode\tloops\tfewer_tasks\tother_loops\ttasks_native\ttasks_queued\tchecked\tdifferences\tdisabled\n"
            << (g_verifyOnly ? "verify" : "on") << "\t" << s.requests << "\t" << s.hits << "\t" << s.skips << "\t"
            << g_nativeTasks << "\t" << g_queuedTasks << "\t" << s.verifications << "\t" << s.mismatches << "\t"
            << s.cacheDisabled << "\n";
        sb::ReplaceFileWith(*g_dir + L"\\parfor_tasks.tsv", out.str());
    } catch (...) {
    }
}

DWORD WINAPI WriterThread(void*) {
    LONG64 written = -1;
    for (;;) {
        Sleep(kWriteEveryMs);
        if (EU4SB_ParforTasksStats.requests != written) {
            written = EU4SB_ParforTasksStats.requests;
            WriteFile();
        }
    }
}

// The wait's jump after the all-claimed test with a `pause` before it: `pause; jmp <release>`, the rest of the
// padding int3. The jump's displacement shrinks by the pause's two bytes.
std::array<std::uint8_t, 18> SpinBytes() {
    const auto release = static_cast<std::uint32_t>(sym::Types::workset_wait_spin::release_jump) - 2;
    std::array<std::uint8_t, 18> b{};
    b.fill(0xCC);
    const std::uint8_t head[] = {0xF3, 0x90, 0xE9};
    std::memcpy(b.data(), head, sizeof(head));
    std::memcpy(b.data() + sizeof(head), &release, sizeof(release));
    return b;
}

}  // namespace

namespace sb {

bool InstallParforTasks(anvil::Host& host, Mode mode) {
    if (mode == Mode::Off) return false;
    g_verifyOnly = mode == Mode::Verify;
    try {
        g_dir = new std::wstring(host.data_dir().wstring());
    } catch (...) {
        return false;
    }
    g_behaviourOffset = static_cast<std::size_t>(sym::Types::workset_start::behaviour_offset);
    g_workDataOffset = static_cast<std::size_t>(sym::Types::workset_start::work_data_offset);
    g_implOffset = static_cast<std::size_t>(sym::Types::workset_wait::function_impl_offset);
    g_taskCountOffset = static_cast<std::size_t>(sym::Types::workset_init::task_count_offset);
    g_abortOffset = static_cast<std::size_t>(sym::Types::workset_wait::abort_offset);
    g_canCheck = workset::WrapperWorks(g_implOffset);
    if (g_verifyOnly && !g_canCheck) {
        Log(ANVIL_LOG_WARNING, "parfor_tasks: this build's std::function differs from the game's; no check, module off");
        return false;
    }
    Undo undo;
    // The allocation first: until the start's hook marks a loop, it changes nothing.
    host.hook(g_initHook, sym::workset_init, &InitDetour);
    undo.add(g_initHook);
    g_init = g_initHook.next_pointer();
    host.hook(g_waitHook, sym::workset_wait, &WaitDetour);
    undo.add(g_waitHook);
    g_wait = g_waitHook.next_pointer();
    const std::array<std::uint8_t, 18> spin = SpinBytes();
    g_spinPatch = host.patch(sym::workset_wait_spin, std::span<const std::uint8_t>(spin.data(), spin.size()));
    undo.add(g_spinPatch);
    host.hook(g_startHook, sym::workset_start, &StartDetour);
    undo.add(g_startHook);
    g_start = g_startHook.next_pointer();
    undo.keep();
    InterlockedExchange(&EU4SB_ParforTasksStats.mode, g_verifyOnly ? 2 : 1);
    InterlockedExchange(&EU4SB_ParforTasksStats.initialized, 1);
    HANDLE thread = CreateThread(nullptr, 0, WriterThread, nullptr, 0, nullptr);
    if (thread != nullptr) {
        SetThreadDescription(thread, L"bellows parfor_tasks writer");
        CloseHandle(thread);
    }
    Log(ANVIL_LOG_INFO,
        "parfor_tasks: parallel loops queue at most items - 1 tasks (0x1798A0, 0x17A070), a pause in the wait's "
        "spin (0x179E90); checking %s%s",
        g_verifyOnly ? "every loop" : "one loop in 64", g_canCheck ? "" : " (off: this build's std::function differs)");
    return true;
}

}  // namespace sb
