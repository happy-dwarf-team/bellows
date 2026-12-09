// parfor_pool (off by default): the game's parallel loops of the daily tick's thread run on Bellows' own pool.
//
// The loop template (start 0x1798A0, wait 0x179E90) allocates its work data and, per task, a few heap objects, a lock
// of the one short-task queue and a signal, for the machine's threads - 1 tasks whatever the work; the tasks and the
// waiting caller then claim one index at a time with `lock xadd` on one shared counter. Loops of a few thousand items
// of a fraction of a microsecond each (a country's opinion cache, every day) spend more in that than in their items.
//
// The module hooks the start. A loop of behaviour 2 (the caller takes items while it waits) with an item function,
// no end function and no work data yet, started on the daily tick's thread outside a loop of the pool, runs inside
// the start: inline on the caller when the call site's items are measured to take less than a wake-up of the
// workers, else on parfor_pool_core.hpp's pool, which claims chunks of indices sized by the same measurement and
// returns once every index has finished. The start then leaves the work set without work data, as before it, and
// the wait (hooked too) returns at once for that work set: the game's would read the work data it never got.
// Every other loop (other behaviours, an end function, loops inside items, other threads) is the game's.
//
// Why the results are the game's: every index runs exactly once, with the game's item function, index and an abort
// flag of the loop, and the caller returns only after the last one; items run inside the caller's random-draw
// guard (0x1FD10C4 is set around the start and the wait) and the template forbids random draws in them. A thread
// runs ascending indices, contiguous within a chunk: an assignment the game's own claim produces on some machine,
// and the game's multiplayer relies on loops whose results do not depend on it.
//
// The daily AI stage's loop (its item function is 0x786150, a country's AI task 0xB0FA0 on the stage's list) runs
// in the order of ai_order_core.hpp: the countries whose task takes longest that day first. The threads take pool
// indices in their order and each runs the game's index at that position of the order, so every game index still
// runs exactly once; when anything the order reads is missing, the loop keeps the game's order.
//
// The check (parfor_pool_check, and one loop in 64 when on): each index's runs are counted; after the loop every
// index must have run exactly once (a loop an item aborted is not compared). After a difference the module leaves
// every later loop to the game and logs once. parfor_pool.tsv and parfor_pool_sites.tsv every 5 s.
#include "modules.hpp"
#include "../file_write.hpp"
#include "ai_order_core.hpp"
#include "parfor_pool_core.hpp"
#include "parfor_tasks_core.hpp"
#include "workset_function.hpp"

#include <intrin.h>

#include <cstdio>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

extern "C" {
// requests = loops of the template on the tick's thread, hits = loops run on the pool, misses = loops run inline,
// skips = other loops (the game's), verifications = loops checked, mismatches = checks that differed,
// cacheDisabled = 1 after a difference, mode = 1 on / 2 verify.
__declspec(dllexport) sb::Stats EU4SB_ParforPoolStats = SB_STATS_INIT;
}

namespace {

namespace pp = sb::parfor_pool;
namespace pt = sb::parfor_tasks;
using sb::workset::GameAtomic32;
using sb::workset::ItemFunction;

constexpr DWORD kWriteEveryMs = 5000;
constexpr LONG64 kCheckEvery = 64;  // "on": one loop in 64 is checked
constexpr int kBehaviourSteal = 2;
constexpr double kSpinUs = 30.0;    // a worker's spin after a job before it parks

anvil::HookOf<sym::workset_start> g_startHook;
anvil::HookOf<sym::workset_wait> g_waitHook;
sym::Types::workset_start::Pointer g_start = nullptr;
sym::Types::workset_wait::Pointer g_wait = nullptr;
std::size_t g_behaviourOffset = 0, g_workDataOffset = 0, g_implOffset = 0;
std::uintptr_t g_imageBase = 0, g_imageEnd = 0;
bool g_verifyOnly = false;
volatile LONG64 g_checkSequence = 0;
volatile LONG64 g_items = 0, g_chunks = 0, g_helped = 0;
volatile LONG g_loggedDifference = 0;
std::wstring* g_dir = nullptr;
double g_nsPerTick = 0.0;

pp::Pool* g_pool = nullptr;  // created on the first loop, never destroyed
pp::Costs* g_costs = nullptr;
SRWLOCK g_costsLock = SRWLOCK_INIT;

// On the tick's thread: the work set whose loop this module ran (its wait returns at once), and whether a loop of
// the pool is running (a loop inside one of its items is the game's).
thread_local void* t_ranWorkset = nullptr;
thread_local bool t_inLoop = false;

struct Context {
    const ItemFunction* item;
    std::int32_t first;                    // the loop's first index
    pt::ItemRuns* runs = nullptr;          // the check, or null
    const std::int32_t* order = nullptr;   // the AI stage's order (pool index -> loop index), or null
};

// One item: the game's item function with the game's index and an abort flag that points at the job's.
void CallItem(void* context, std::int32_t index, volatile long* abort) {
    auto* c = static_cast<Context*>(context);
    const std::int32_t at = c->order != nullptr ? c->order[index] : index;
    if (c->runs != nullptr) c->runs->Ran(at, [](volatile long* n) { InterlockedIncrement(n); });
    GameAtomic32 flag{const_cast<long*>(abort)};
    (*c->item)(c->first + at, flag);
}

// The AI stage's order (ai_order_core.hpp): what it reads, from symbols.toml, or g_aiCall 0 when a part is missing.
namespace ao = sb::ai_order;
using DateFn = std::int32_t (*)(const void* date);
using AtWarFn = std::uint8_t (*)(const void* country);
std::uintptr_t g_aiCall = 0;
std::size_t g_aiCapture = 0, g_aiData = 0, g_aiAverage = 0, g_aiTag = 0, g_aiCountriesOffset = 0, g_dateOffset = 0;
const unsigned char* const* g_aiCountries = nullptr;
const unsigned char* const* g_root = nullptr;
DateFn g_year = nullptr, g_dayOfYear = nullptr;
AtWarFn g_atWar = nullptr;
volatile LONG64 g_aiOrdered = 0, g_aiMoved = 0;
thread_local std::vector<double> t_weights;
thread_local std::vector<std::int32_t> t_order;

// The order of the AI stage's loop, or null for any other loop (or when it cannot be read).
const std::int32_t* AiOrder(const void* item, std::int32_t start, std::int32_t count) {
    if (g_aiCall == 0 || start != 0 || count <= 1) return nullptr;
    const auto* impl = static_cast<const unsigned char*>(sb::workset::Impl(item, g_implOffset));
    const auto vtable = sb::Read<std::uintptr_t>(impl, 0);
    if (vtable == 0 || sb::Read<std::uintptr_t>(reinterpret_cast<const void*>(vtable), 2 * sizeof(void*)) != g_aiCall)
        return nullptr;
    const auto* list = sb::Read<const unsigned char*>(impl, g_aiCapture);
    const auto* items = list != nullptr ? sb::Read<const unsigned char* const*>(list, g_aiData) : nullptr;
    const unsigned char* root = *g_root;
    const unsigned char* countryRoot = *g_aiCountries;
    if (items == nullptr || root == nullptr || countryRoot == nullptr) return nullptr;
    const auto* countries = sb::Read<const unsigned char* const*>(countryRoot, g_aiCountriesOffset);
    if (countries == nullptr) return nullptr;
    const void* date = root + g_dateOffset;
    const std::int32_t days = g_year(date) * 365 + g_dayOfYear(date);
    try {
        t_weights.resize(static_cast<std::size_t>(count));
        for (std::int32_t i = 0; i < count; ++i) {
            const unsigned char* ai = items[i];
            if (ai == nullptr) return nullptr;
            const auto tag = static_cast<std::int16_t>(sb::Read<std::uint64_t>(ai, g_aiTag) >> 32);
            const unsigned char* country = tag >= 0 ? countries[tag] : nullptr;
            const bool search = ao::SearchDay(days, tag);
            const bool atWar = search && country != nullptr && g_atWar(country) != 0;
            t_weights[static_cast<std::size_t>(i)] = ao::Weight(sb::Read<double>(ai, g_aiAverage), search, atWar);
        }
        ao::Order(t_weights, t_order);
    } catch (...) {
        return nullptr;
    }
    LONG64 moved = 0;
    for (std::int32_t i = 0; i < count; ++i) moved += t_order[static_cast<std::size_t>(i)] != i ? 1 : 0;
    InterlockedIncrement64(&g_aiOrdered);
    InterlockedExchangeAdd64(&g_aiMoved, moved);
    return t_order.data();
}

bool Running() noexcept { return EU4SB_ParforPoolStats.cacheDisabled == 0; }

int WorkerCount() noexcept {
    DWORD_PTR process = 0, system = 0;
    if (!GetProcessAffinityMask(GetCurrentProcess(), &process, &system) || process == 0) return 0;
    return std::min(pp::kMaxWorkers, static_cast<int>(__popcnt64(process)) - 1);
}

void RunLoop(void* workset, std::int32_t start, std::int32_t count, const void* item, std::uintptr_t site) {
    if (g_pool == nullptr) {
        g_pool = new (std::nothrow) pp::Pool(WorkerCount(), static_cast<std::int64_t>(kSpinUs * 1000.0 / g_nsPerTick));
    }
    const int workers = g_pool != nullptr ? g_pool->workers() : 0;
    pp::Costs::Site* s = nullptr;
    AcquireSRWLockExclusive(&g_costsLock);
    s = g_costs->Find(site);
    const pp::Way way = pp::Costs::Choose(s, count, workers);
    ReleaseSRWLockExclusive(&g_costsLock);

    std::unique_ptr<pt::ItemRuns> runs;
    if (g_verifyOnly || (InterlockedIncrement64(&g_checkSequence) % kCheckEvery) == 0) {
        runs.reset(new (std::nothrow) pt::ItemRuns(count));
        if (runs && !runs->ok()) runs.reset();
    }
    Context context{static_cast<const ItemFunction*>(item), start, runs.get(), AiOrder(item, start, count)};
    t_inLoop = true;
    pp::RunResult r;
    if (way.inlined || g_pool == nullptr) {
        volatile long abort = 0;
        const std::int64_t begin = pp::Now();
        std::int32_t i = 0;
        for (; i < count && abort == 0; ++i) CallItem(&context, i, &abort);
        r.busyTicks = pp::Now() - begin;
        r.claimed = count;
        r.chunks = 1;
        r.aborted = abort != 0;
        sb::Increment(&EU4SB_ParforPoolStats.misses);
    } else {
        r = g_pool->Run(count, way.chunk, &CallItem, &context);
        sb::Increment(&EU4SB_ParforPoolStats.hits);
    }
    t_inLoop = false;
    t_ranWorkset = workset;
    InterlockedExchangeAdd64(&g_items, count);
    InterlockedExchangeAdd64(&g_chunks, r.chunks);
    InterlockedExchangeAdd64(&g_helped, r.helped);

    AcquireSRWLockExclusive(&g_costsLock);
    if (s != nullptr) {
        if (!r.aborted) pp::Costs::Record(s, count, static_cast<double>(r.busyTicks) * g_nsPerTick);
        ++s->calls;
        ++(way.inlined || g_pool == nullptr ? s->inlined : s->pooled);
        s->items += count;
        s->chunks += r.chunks;
        s->helped += r.helped;
    }
    ReleaseSRWLockExclusive(&g_costsLock);

    if (runs && !r.aborted) {
        const pt::ItemRuns::Result c = runs->Check();
        sb::Increment(&EU4SB_ParforPoolStats.verifications);
        if (!c.same()) {
            sb::Increment(&EU4SB_ParforPoolStats.mismatches);
            InterlockedExchange(&EU4SB_ParforPoolStats.cacheDisabled, 1);
            if (InterlockedExchange(&g_loggedDifference, 1) == 0) {
                sb::Log(ANVIL_LOG_WARNING,
                        "parfor_pool: a loop of %d items ran %d indices never and %d more than once%s; the game's "
                        "pool from now on",
                        count, c.missing, c.twice, c.outside ? ", and an index outside it" : "");
            }
        }
    }
}

void StartDetour(void* workset, std::int32_t unused, std::int32_t start, std::int32_t count, const void* item,
                 const void* onEnd) {
    // The wrapper waits right after its start: a start on this thread means the last loop's wait has come or never
    // will, so a work set at the same address later is not mistaken for it.
    t_ranWorkset = nullptr;
    const DWORD tick = sb::DayThreadId();
    const bool onTick = tick != 0 && GetCurrentThreadId() == tick && !t_inLoop;
    const bool steal = sb::Read<std::int32_t>(workset, g_behaviourOffset) == kBehaviourSteal;
    const bool noEnd = onEnd == nullptr || sb::workset::Impl(onEnd, g_implOffset) == nullptr;
    const bool hasItem = item != nullptr && sb::workset::Impl(item, g_implOffset) != nullptr;
    const bool fresh = sb::Read<const void*>(workset, g_workDataOffset) == nullptr;
    if (!onTick || !steal || !noEnd || !hasItem || !fresh || count < 0 || !Running()) {
        sb::Increment(&EU4SB_ParforPoolStats.skips);
        g_start(workset, unused, start, count, item, onEnd);
        return;
    }
    sb::Increment(&EU4SB_ParforPoolStats.requests);
    const auto ret = reinterpret_cast<std::uintptr_t>(_ReturnAddress());
    const std::uintptr_t site = ret >= g_imageBase && ret < g_imageEnd ? ret - g_imageBase : 1;
    RunLoop(workset, start, count, item, site);
}

void WaitDetour(void* workset) {
    if (workset != nullptr && workset == t_ranWorkset) {
        t_ranWorkset = nullptr;  // every item has finished inside the start
        return;
    }
    g_wait(workset);
}

void WriteFiles() {
    const sb::Stats& s = EU4SB_ParforPoolStats;
    try {
        std::ostringstream out;
        out << "mode\tloops\tpool\tinline\tother_loops\titems\tchunks\tchunks_workers\tworkers\tchecked\tdifferences\t"
               "disabled\tai_ordered\tai_moved\n"
            << (g_verifyOnly ? "verify" : "on") << "\t" << s.requests << "\t" << s.hits << "\t" << s.misses << "\t"
            << s.skips << "\t" << g_items << "\t" << g_chunks << "\t" << g_helped << "\t"
            << (g_pool != nullptr ? g_pool->workers() : 0) << "\t" << s.verifications << "\t" << s.mismatches
            << "\t" << s.cacheDisabled << "\t" << g_aiOrdered << "\t" << g_aiMoved << "\n";
        std::vector<pp::Costs::Site> sites;
        AcquireSRWLockShared(&g_costsLock);
        for (const pp::Costs::Site& site : *g_costs) {
            if (site.site != 0) sites.push_back(site);
        }
        ReleaseSRWLockShared(&g_costsLock);
        std::ostringstream bySite;
        bySite << "site\tcalls\tpool\tinline\titems\tchunks\tchunks_workers\tns_per_item\n";
        char rva[32];
        for (const pp::Costs::Site& site : sites) {
            std::snprintf(rva, sizeof(rva), "0x%llX", static_cast<unsigned long long>(site.site));
            bySite << rva << "\t" << site.calls << "\t" << site.pooled << "\t" << site.inlined << "\t" << site.items
                   << "\t" << site.chunks << "\t" << site.helped << "\t" << site.nsPerItem << "\n";
        }
        sb::ReplaceFileWith(*g_dir + L"\\parfor_pool.tsv", out.str());
        sb::ReplaceFileWith(*g_dir + L"\\parfor_pool_sites.tsv", bySite.str());
    } catch (...) {
    }
}

DWORD WINAPI WriterThread(void*) {
    LONG64 written = -1;
    for (;;) {
        Sleep(kWriteEveryMs);
        const LONG64 now = EU4SB_ParforPoolStats.requests + EU4SB_ParforPoolStats.skips;
        if (now != written) {
            written = now;
            WriteFiles();
        }
    }
}

}  // namespace

namespace sb {

bool InstallParforPool(anvil::Host& host, Mode mode) {
    if (mode == Mode::Off) return false;
    g_verifyOnly = mode == Mode::Verify;
    try {
        g_dir = new std::wstring(host.data_dir().wstring());
        g_costs = new pp::Costs();
    } catch (...) {
        return false;
    }
    g_behaviourOffset = static_cast<std::size_t>(sym::Types::workset_start::behaviour_offset);
    g_workDataOffset = static_cast<std::size_t>(sym::Types::workset_start::work_data_offset);
    g_implOffset = static_cast<std::size_t>(sym::Types::workset_wait::function_impl_offset);
    g_nsPerTick = 1e9 / static_cast<double>(pp::TicksPerSecond());
    if (!workset::WrapperWorks(g_implOffset)) {
        Log(ANVIL_LOG_WARNING, "parfor_pool: this build's std::function differs from the game's; module off");
        return false;
    }
    const HMODULE image = GetModuleHandleW(nullptr);
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(image);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(reinterpret_cast<const unsigned char*>(image) + dos->e_lfanew);
    g_imageBase = reinterpret_cast<std::uintptr_t>(image);
    g_imageEnd = g_imageBase + nt->OptionalHeader.SizeOfImage;
    Undo undo;
    // The wait first: until the start's hook runs a loop, it only calls on.
    host.hook(g_waitHook, sym::workset_wait, &WaitDetour);
    undo.add(g_waitHook);
    g_wait = g_waitHook.next_pointer();
    host.hook(g_startHook, sym::workset_start, &StartDetour);
    undo.add(g_startHook);
    g_start = g_startHook.next_pointer();
    InstallDayClock(host, nullptr);
    undo.keep();
    // The AI stage's order: without any of its parts the stage keeps the game's order.
    try {
        g_aiCapture = static_cast<std::size_t>(host.value(sym::ai_task_call, "ai_list_capture"));
        g_aiData = static_cast<std::size_t>(host.value(sym::ai_task_call, "ai_list_data"));
        g_aiAverage = static_cast<std::size_t>(host.value(sym::ai_order_sort, "ai_average_offset"));
        g_aiTag = static_cast<std::size_t>(host.value(sym::ai_country_lookup, "ai_tag_offset"));
        g_aiCountriesOffset = static_cast<std::size_t>(host.value(sym::ai_country_lookup, "ai_countries_offset"));
        g_aiCountries = host.data(sym::ai_countries);
        g_root = host.data(sym::game_root);
        g_dateOffset = static_cast<std::size_t>(host.value(sym::root_and_date, "date_offset"));
        g_year = reinterpret_cast<DateFn>(host.address(sym::date_year));
        g_dayOfYear = reinterpret_cast<DateFn>(host.address(sym::date_day_of_year));
        g_atWar = reinterpret_cast<AtWarFn>(host.address(sym::country_at_war));
        g_aiCall = reinterpret_cast<std::uintptr_t>(host.address(sym::ai_task_call));
    } catch (...) {
        g_aiCall = 0;
        Log(ANVIL_LOG_WARNING, "parfor_pool: the AI stage keeps the game's order (a part of its order was refused)");
    }
    InterlockedExchange(&EU4SB_ParforPoolStats.mode, g_verifyOnly ? 2 : 1);
    InterlockedExchange(&EU4SB_ParforPoolStats.initialized, 1);
    HANDLE thread = CreateThread(nullptr, 0, WriterThread, nullptr, 0, nullptr);
    if (thread != nullptr) {
        SetThreadDescription(thread, L"bellows parfor_pool writer");
        CloseHandle(thread);
    }
    Log(ANVIL_LOG_INFO,
        "parfor_pool: the daily tick's parallel loops run on Bellows' pool (0x1798A0, 0x179E90), %d workers from the "
        "process mask; checking %s",
        WorkerCount(), g_verifyOnly ? "every loop" : "one loop in 64");
    return true;
}

// The lab's in-process switch (lab_ab.cpp), at the start of a day on the tick's thread, so no loop of the pool is
// under way. Off: the start's hook first (no new loop on the pool), then the wait's. On: both hooks together, after
// every site's measured cost is forgotten, so an on block starts as a new process does; the pool's threads stay
// parked in between.
bool SwitchParforPool(anvil::Host& host, bool on) {
    if (!on) {
        g_startHook.remove();
        g_waitHook.remove();
        return true;
    }
    AcquireSRWLockExclusive(&g_costsLock);
    g_costs->Forget();
    ReleaseSRWLockExclusive(&g_costsLock);
    host.group([&] {
        host.hook(g_waitHook, sym::workset_wait, &WaitDetour);
        host.hook(g_startHook, sym::workset_start, &StartDetour);
    });
    g_wait = g_waitHook.next_pointer();
    g_start = g_startHook.next_pointer();
    return true;
}

}  // namespace sb
