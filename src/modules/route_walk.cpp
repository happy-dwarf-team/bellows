// army_search_memo's fourth part: the route walk of the fort zone-of-control test 0xD45250 without the copy of the
// army's route (route_walk_core.hpp says why the walk is the same).
//
// A mid hook at the start of the block 0xD4533A..0xD45482 (the copy, the locked location in front, the walk and the
// frees) reads the route in place and walks it with the game's own calls: the army's virtual + 0x118 when it has a
// locked location, and 0xA275D0 for land provinces. It then leaves the registers the rest of 0xD45250 reads as the
// block would (r12, r13, r15 = 0; r14 and rdi are untouched; rbx, rsi and the copy's stack slots are not read
// again, rbx and the copy's slots are set as the block leaves them) and jumps to 0xD45482. A route longer than
// route_walk_core.hpp's limit, or no route at all, is the game's block.
//
// It is a prototype behind the setting army_route_walk (off by default: its series on the base game did not show
// the whole tick not slower) and takes army_search_memo's mode. "verify" walks, lets the game run the block and compares r12 and r13 at
// 0xD45482 (a second mid hook); "on" does that for every 1024th walk of a thread and goes back to the game's block
// for good after a difference. A background thread writes the counters every 5 s to route_walk.tsv in the data
// directory.
#include "modules.hpp"
#include "../file_write.hpp"
#include "route_walk_core.hpp"

#include <cstring>
#include <sstream>
#include <string>

extern "C" {
// requests = blocks reached (counted in steps of 4096 per thread), hits = walks done by the hook, skips = blocks
// left to the game, verifications = walks compared, mismatches = differences, duplicateKeys = ids walked by the
// hook, cacheDisabled = 1 after a difference in "on", mode = 1 on / 2 verify.
__declspec(dllexport) sb::Stats EU4SB_RouteWalkStats = SB_STATS_INIT;
}

namespace {

namespace rw = sb::route_walk;

using LockedCheckFn = std::uint8_t (*)(void* army);
using FortFn = void* (*)(void* province, std::uint64_t country);

constexpr LONG64 kFlushEvery = 4096;
constexpr DWORD kWriteEveryMs = 5000;

anvil::Change g_walk, g_walkEnd;
std::uintptr_t g_after = 0;
FortFn g_fort = nullptr;
const unsigned char* const* g_root = nullptr;
std::size_t g_listOffset = 0, g_lockedOffset = 0, g_lockedSlot = 0, g_lockedId = 0, g_provinces = 0,
            g_stride = 0, g_template = 0, g_landFlags = 0;
std::uint8_t g_landBit = 0;
bool g_verifyOnly = false;
std::wstring* g_dir = nullptr;

// The copy's slots in 0xD45250's frame (rsp + 0x38: head, tail, count, its flag byte at + 0x14) and the slot the
// block stores the province table in (rsp + 0x90).
constexpr std::uintptr_t kCopySlot = 0x38, kTableSlot = 0x90;

struct ThreadState {
    LONG64 calls = 0, hits = 0, skips = 0, ids = 0;
    // A block the game runs while the hook checks it.
    bool pending = false;
    std::uintptr_t rsp = 0;
    rw::Result result;
};
thread_local ThreadState t_state;

void Flush(ThreadState& s) {
    InterlockedExchangeAdd64(&EU4SB_RouteWalkStats.requests, s.calls);
    InterlockedExchangeAdd64(&EU4SB_RouteWalkStats.hits, s.hits);
    InterlockedExchangeAdd64(&EU4SB_RouteWalkStats.skips, s.skips);
    InterlockedExchangeAdd64(&EU4SB_RouteWalkStats.duplicateKeys, s.ids);
    s.calls = s.hits = s.skips = s.ids = 0;
}

template <class T>
T Load(std::uintptr_t at) noexcept {
    T value;
    std::memcpy(&value, reinterpret_cast<const void*>(at), sizeof value);
    return value;
}

template <class T>
void Store(std::uintptr_t at, T value) noexcept {
    std::memcpy(reinterpret_cast<void*>(at), &value, sizeof value);
}

void AtWalk(anvil::Cpu& cpu) noexcept {
    ThreadState& s = t_state;
    s.pending = false;
    if (++s.calls >= kFlushEvery) Flush(s);
    const unsigned char* root = *g_root;
    if (EU4SB_RouteWalkStats.cacheDisabled != 0 || root == nullptr) {
        ++s.skips;
        return;
    }
    const std::uintptr_t army = cpu.rbx;
    std::int32_t ids[rw::kMaxIds];
    int count = 0;
    if (!rw::ReadRoute(
            army + g_listOffset, [](std::uintptr_t at) { return Load<std::uintptr_t>(at); },
            [](std::uintptr_t at) { return Load<std::int32_t>(at); }, ids, count)) {
        ++s.skips;
        return;
    }
    // 0xD4534C..0xD4537E: the locked location, its virtual test (called only with a locked location), and whether
    // it goes in front.
    bool prepend = false;
    std::int32_t locked = 0;
    const auto lockedAt = Load<std::uintptr_t>(army + g_lockedOffset);
    if (lockedAt != 0) {
        const auto vtable = Load<std::uintptr_t>(army);
        const auto check = Load<LockedCheckFn>(vtable + g_lockedSlot);
        if (check(reinterpret_cast<void*>(army)) != 0) {
            locked = Load<std::int32_t>(lockedAt + g_lockedId);
            prepend = rw::Prepends(ids, count, locked);
        }
    }
    const std::uintptr_t table = Load<std::uintptr_t>(reinterpret_cast<std::uintptr_t>(root) + g_provinces);
    const std::uint64_t country = cpu.rdi;
    const rw::Result r = rw::Walk(
        ids, count, prepend, locked, cpu.rbp, cpu.r13, cpu.r12,
        [table](std::int32_t id) { return table + static_cast<std::uintptr_t>(static_cast<std::int64_t>(id) * static_cast<std::int64_t>(g_stride)); },
        [](std::uintptr_t p) { return (Load<std::uint8_t>(Load<std::uintptr_t>(p + g_template) + g_landFlags) & g_landBit) != 0; },
        [country](std::uintptr_t p) { return g_fort(reinterpret_cast<void*>(p), country) == nullptr; });
    s.ids += count + (prepend ? 1 : 0);
    if (g_verifyOnly || (s.calls & 1023) == 0) {
        s.pending = true;
        s.rsp = cpu.rsp;
        s.result = r;
        return;  // the game runs the block; AtWalkEnd compares
    }
    ++s.hits;
    cpu.r12 = r.blocked;
    cpu.r13 = r.previous;
    cpu.r15 = 0;
    cpu.rbx = 0;  // the block leaves rbx at the end of its free loop (the last node's next, null)
    // The copy's slots as the block leaves them (zero), and the province table where the walk stores it.
    Store<std::uint64_t>(cpu.rsp + kCopySlot, 0);
    Store<std::uint64_t>(cpu.rsp + kCopySlot + 8, 0);
    Store<std::uint32_t>(cpu.rsp + kCopySlot + 0x10, 0);
    Store<std::uint8_t>(cpu.rsp + kCopySlot + 0x14, 0);
    if (r.walked) Store<std::uintptr_t>(cpu.rsp + kTableSlot, table);
    cpu.rip = g_after;
}

void AtWalkEnd(anvil::Cpu& cpu) noexcept {
    ThreadState& s = t_state;
    if (!s.pending) return;
    s.pending = false;
    if (s.rsp != cpu.rsp) return;
    InterlockedIncrement64(&EU4SB_RouteWalkStats.verifications);
    if (cpu.r12 != s.result.blocked || cpu.r13 != s.result.previous) {
        InterlockedIncrement64(&EU4SB_RouteWalkStats.mismatches);
        if (!g_verifyOnly && InterlockedExchange(&EU4SB_RouteWalkStats.cacheDisabled, 1) == 0)
            sb::Log(ANVIL_LOG_WARNING, "army_search_memo: a route walk differed from the game's; back to the game's walk");
    }
}

void WriteFile() {
    const sb::Stats& s = EU4SB_RouteWalkStats;
    try {
        std::ostringstream out;
        out << "mode\tblocks\twalked\tleft\tverifications\tmismatches\tdisabled\tids\n"
            << (g_verifyOnly ? "verify" : "on") << "\t" << s.requests << "\t" << s.hits << "\t" << s.skips << "\t"
            << s.verifications << "\t" << s.mismatches << "\t" << s.cacheDisabled << "\t" << s.duplicateKeys << "\n";
        sb::ReplaceFileWith(*g_dir + L"\\route_walk.tsv", out.str());
    } catch (...) {
    }
}

DWORD WINAPI WriterThread(void*) {
    LONG64 written = -1;
    for (;;) {
        Sleep(kWriteEveryMs);
        const LONG64 now = EU4SB_RouteWalkStats.requests + EU4SB_RouteWalkStats.verifications;
        if (now != written) {
            written = now;
            WriteFile();
        }
    }
}

}  // namespace

namespace sb {

// army_route_walk (off by default): set before the modules install.
bool g_routeWalkWanted = false;

void SetRouteWalk(bool on) { g_routeWalkWanted = on; }

bool InstallRouteWalk(anvil::Host& host, Mode mode) {
    if (mode == Mode::Off || !g_routeWalkWanted) return false;
    g_verifyOnly = mode == Mode::Verify;
    try {
        g_dir = new std::wstring(host.data_dir().wstring());
    } catch (...) {
        return false;
    }
    // The route's copy 0x1BEBA0 is pinned (its walk by next links is what ReadRoute reads), not hooked.
    (void)host.address(sym::route_copy);
    g_fort = reinterpret_cast<FortFn>(host.address(sym::fort_blocking));
    g_after = reinterpret_cast<std::uintptr_t>(host.address(sym::route_walk_end));
    g_root = host.data(sym::route_root);
    g_listOffset = static_cast<std::size_t>(host.value(sym::route_walk, "route_offset"));
    g_lockedOffset = static_cast<std::size_t>(host.value(sym::route_walk, "locked_offset"));
    g_lockedSlot = static_cast<std::size_t>(host.value(sym::route_walk, "locked_slot"));
    g_lockedId = static_cast<std::size_t>(host.value(sym::route_walk, "locked_id_offset"));
    g_provinces = static_cast<std::size_t>(host.value(sym::route_walk, "provinces_offset"));
    g_stride = static_cast<std::size_t>(host.value(sym::route_walk, "province_stride"));
    g_template = static_cast<std::size_t>(host.value(sym::route_walk, "template_offset"));
    g_landFlags = static_cast<std::size_t>(host.value(sym::route_walk, "land_flags_offset"));
    g_landBit = static_cast<std::uint8_t>(host.value(sym::route_walk, "land_bit"));
    if (host.value(sym::route_copy, "node_next_offset") != rw::kNodeNext) return false;
    Undo undo;
    g_walk = host.mid_hook(sym::route_walk, &AtWalk);
    undo.add(g_walk);
    g_walkEnd = host.mid_hook(sym::route_walk_end, &AtWalkEnd);
    undo.add(g_walkEnd);
    undo.keep();
    InterlockedExchange(&EU4SB_RouteWalkStats.mode, g_verifyOnly ? 2 : 1);
    InterlockedExchange(&EU4SB_RouteWalkStats.initialized, 1);
    HANDLE thread = CreateThread(nullptr, 0, WriterThread, nullptr, 0, nullptr);
    if (thread != nullptr) {
        SetThreadDescription(thread, L"bellows route_walk writer");
        CloseHandle(thread);
    }
    Log(ANVIL_LOG_INFO, "army_search_memo: %s the route walk of the fort test without copying the route",
        g_verifyOnly ? "verifying" : "computing");
    return true;
}

void ReportRouteWalk() { LogStats("route_walk", EU4SB_RouteWalkStats); }

}  // namespace sb
