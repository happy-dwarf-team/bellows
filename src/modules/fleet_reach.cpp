// fleet_reach (prototype, off by default): builds each province's daily list of fleets in reach (0x780770) from one
// snapshot of the fleets per call of its parallel loop (0x7802C0); fleet_reach_core.hpp has the argument.
//
// Hooks:
//   0x7802C0 (the parallel loop over the provinces, main thread, once a day from 0x75B2D0): the snapshot is taken
//   before the loop and dropped after it, so it never outlives the call whose inputs it copied.
//   0x780770 (innermost, Anvil 1.28.0; the loop's body for one province, on the workers): with a snapshot, the list
//   goes straight into the province's vector when it fits its capacity; otherwise the game's body runs (it grows
//   the vector). Without a snapshot (a call from elsewhere) the game's body runs.
//
// "verify" runs the game's body for every province and compares the vector it left with the module's list. "on"
// does that for every province of every 64th loop and goes back to the game's body for good after a mismatch. A
// background thread writes the counters every 5 s to fleet_reach.tsv.
#include "modules.hpp"
#include "../file_write.hpp"
#include "fleet_reach_core.hpp"

#include <atomic>
#include <sstream>
#include <string>
#include <vector>

extern "C" {
// requests = provinces of the loops the module served, misses = provinces left to the game's body because the list
// did not fit the vector's capacity, skips = body calls without a snapshot, verifications = provinces checked
// against the game's body, mismatches = those where the lists differed, duplicateKeys = loops served,
// cacheDisabled = 1 after a mismatch in "on", mode = 1 on / 2 verify.
__declspec(dllexport) sb::Stats EU4SB_FleetReachStats = SB_STATS_INIT;
}

namespace {

using BodyFn = void (*)(void* self, std::int32_t index, void** province);

BodyFn g_body = nullptr;
anvil::Change g_bodyChange;
anvil::HookOf<sym::fleet_reach_parallel_for> g_loopHook;
decltype(g_loopHook.next_pointer()) g_loop = nullptr;

const unsigned char* const* g_map = nullptr;    // the map
const unsigned char* const* g_cache = nullptr;  // the fleet cache: begin, end
std::size_t g_template = 0x28, g_templateFlags = 0x228, g_reach = 0x118, g_reachEnd = 0x120, g_reachCap = 0x128;
std::size_t g_records = 0x6C0, g_recordSize = 0x230, g_sea = 0x1B0, g_provinceId = 0x20, g_width = 0x17C0;
std::size_t g_distances = 0x17C8, g_range = 4, g_tag = 8, g_entrySize = 0x10, g_count = 0x14;
std::uint8_t g_templateFlag = 8;

// Built and read on the main thread before the loop, read-only on the workers during it.
std::vector<sb::fr::Fleet> g_fleets;
std::vector<std::uint64_t> g_zero;
sb::fr::Snapshot g_snapshot;
const unsigned char* g_recordBase = nullptr;
std::atomic<const sb::fr::Snapshot*> g_active{nullptr};
std::atomic<bool> g_checkLoop{false};

bool g_verifyOnly = false;
std::uint64_t g_loops = 0;
constexpr std::uint64_t kCheckEvery = 64;
std::wstring* g_dir = nullptr;
constexpr DWORD kWriteEveryMs = 5000;

template <class T>
inline T At(const void* base, std::size_t offset) noexcept {
    return *reinterpret_cast<const T*>(static_cast<const unsigned char*>(base) + offset);
}

template <class T>
inline T& Ref(void* base, std::size_t offset) noexcept {
    return *reinterpret_cast<T*>(static_cast<unsigned char*>(base) + offset);
}

std::int32_t SeaOf(std::uint32_t provinceId) noexcept {
    return At<std::int32_t>(g_recordBase + static_cast<std::size_t>(provinceId) * g_recordSize, g_sea);
}

bool TakeSnapshot() {
    const unsigned char* map = *g_map;
    if (map == nullptr) return false;
    g_recordBase = At<const unsigned char*>(map, g_records);
    const auto* begin = g_cache[0];
    const auto* end = g_cache[1];
    g_fleets.clear();
    g_zero.clear();
    for (const unsigned char* e = begin; e != nullptr && e < end; e += g_entrySize) {
        sb::fr::Fleet f;
        f.sea = SeaOf(At<std::uint32_t>(e, 0));
        f.range = At<std::int32_t>(e, g_range);
        f.tag = At<std::uint64_t>(e, g_tag);
        g_fleets.push_back(f);
        if (0 < f.range) g_zero.push_back(f.tag);
    }
    g_snapshot.fleets = g_fleets.data();
    g_snapshot.count = g_fleets.size();
    g_snapshot.zero = g_zero.data();
    g_snapshot.zeroCount = g_zero.size();
    g_snapshot.distances = At<const std::int32_t*>(map, g_distances);
    g_snapshot.width = At<std::int32_t>(map, g_width);
    return true;
}

void LoopDetour(const void* provinces, const void* body) {
    sb::Stats& s = EU4SB_FleetReachStats;
    bool served = false;
    if (s.cacheDisabled == 0) {
        try {
            served = TakeSnapshot();
        } catch (...) {  // out of memory: the game's loop as it is
            served = false;
        }
    }
    if (!served) {
        g_loop(provinces, body);
        return;
    }
    InterlockedIncrement64(&s.duplicateKeys);
    InterlockedExchangeAdd64(&s.requests, At<std::int32_t>(provinces, g_count));
    g_checkLoop.store(g_verifyOnly || ++g_loops % kCheckEvery == 0, std::memory_order_relaxed);
    g_active.store(&g_snapshot, std::memory_order_release);
    struct Clear {
        ~Clear() { g_active.store(nullptr, std::memory_order_release); }
    } clear;
    g_loop(provinces, body);
}

// The game's body for this province, then the vector it left against the module's list.
void Check(const sb::fr::Snapshot& snap, void* self, std::int32_t index, void** slot, std::int32_t sea) {
    thread_local std::vector<std::uint64_t> list;
    const std::size_t most = snap.count > snap.zeroCount ? snap.count : snap.zeroCount;
    try {
        if (list.size() < most) list.resize(most);
    } catch (...) {
        g_body(self, index, slot);
        return;
    }
    const std::size_t n = sb::fr::Reach(snap, sea, list.data(), list.size());
    g_body(self, index, slot);
    void* province = *slot;
    const auto* begin = At<const std::uint64_t*>(province, g_reach);
    const auto* end = At<const std::uint64_t*>(province, g_reachEnd);
    sb::Stats& s = EU4SB_FleetReachStats;
    InterlockedIncrement64(&s.verifications);
    const bool same = static_cast<std::size_t>(end - begin) == n && (n == 0 || std::memcmp(begin, list.data(), n * 8) == 0);
    if (!same) {
        InterlockedIncrement64(&s.mismatches);
        if (!g_verifyOnly && InterlockedExchange(&s.cacheDisabled, 1) == 0)
            sb::Log(ANVIL_LOG_WARNING, "fleet_reach: a province's list of fleets in reach differs from the game's "
                                       "(province %d); back to the game's code", At<std::int32_t>(province, g_provinceId));
    }
}

void BodyDetour(void* self, std::int32_t index, void** slot) {
    const sb::fr::Snapshot* snap = g_active.load(std::memory_order_acquire);
    if (snap == nullptr) {
        InterlockedIncrement64(&EU4SB_FleetReachStats.skips);
        g_body(self, index, slot);
        return;
    }
    void* province = *slot;
    // The game's early out: the vector stays as it is.
    if ((At<std::uint8_t>(At<const void*>(province, g_template), g_templateFlags) & g_templateFlag) != 0) return;
    const std::int32_t sea = SeaOf(At<std::uint32_t>(province, g_provinceId));
    if (g_checkLoop.load(std::memory_order_relaxed)) {
        Check(*snap, self, index, slot, sea);
        return;
    }
    auto* begin = At<std::uint64_t*>(province, g_reach);
    const auto* cap = At<const std::uint64_t*>(province, g_reachCap);
    const auto room = static_cast<std::size_t>(cap - begin);
    const std::size_t n = sb::fr::Reach(*snap, sea, begin, room);
    if (n <= room) {
        Ref<std::uint64_t*>(province, g_reachEnd) = begin + n;
        return;
    }
    // The list needs a bigger vector: the game's body grows it (it writes the same first tags again).
    InterlockedIncrement64(&EU4SB_FleetReachStats.misses);
    g_body(self, index, slot);
}

void WriteFile() {
    const sb::Stats& s = EU4SB_FleetReachStats;
    try {
        std::ostringstream out;
        out << "loops\tprovinces\tgame_runs\tverifications\tmismatches\tno_snapshot\n"
            << s.duplicateKeys << "\t" << s.requests << "\t" << s.misses << "\t" << s.verifications << "\t" << s.mismatches
            << "\t" << s.skips << "\n";
        sb::ReplaceFileWith(*g_dir + L"\\fleet_reach.tsv", out.str());
    } catch (...) {
    }
}

DWORD WINAPI WriterThread(void*) {
    LONG64 written = -1;
    for (;;) {
        Sleep(kWriteEveryMs);
        const LONG64 now = EU4SB_FleetReachStats.duplicateKeys + EU4SB_FleetReachStats.skips;
        if (now != written) {
            written = now;
            WriteFile();
        }
    }
}

}  // namespace

namespace sb {

bool InstallFleetReach(anvil::Host& host, Mode mode) {
    // The body's hook is innermost: Anvil 1.28.0 (the same host call as text_lexer's).
    if (mode == Mode::Off || !TextLexerAvailable(host)) return false;
    g_verifyOnly = mode == Mode::Verify;
    try {
        g_dir = new std::wstring(host.data_dir().wstring());
        g_fleets.reserve(1024);
        g_zero.reserve(1024);
    } catch (...) {
        return false;
    }
    const auto body = [&](const char* name) { return static_cast<std::size_t>(host.value(sym::fleet_reach_body, name)); };
    g_template = body("template_offset");
    g_templateFlags = body("template_flags_offset");
    g_templateFlag = static_cast<std::uint8_t>(body("template_flag"));
    g_reach = body("reach_offset");
    g_reachEnd = body("reach_end_offset");
    g_reachCap = body("reach_capacity_offset");
    g_records = body("records_offset");
    g_recordSize = body("record_size");
    g_sea = body("sea_index_offset");
    g_provinceId = body("province_id_offset");
    g_width = body("width_offset");
    g_distances = body("distances_offset");
    g_range = body("range_offset");
    g_tag = body("tag_offset");
    g_entrySize = body("entry_size");
    g_count = static_cast<std::size_t>(host.value(sym::fleet_reach_parallel_for, "count_offset"));
    g_map = host.data(sym::fleet_reach_map);
    g_cache = host.data(sym::fleet_reach_cache);
    Undo undo;
    host.hook(g_loopHook, sym::fleet_reach_parallel_for, &LoopDetour);
    undo.add(g_loopHook);
    g_loop = g_loopHook.next_pointer();
    AnvilChange* handle = nullptr;
    const AnvilResult r = host.c_api().hook_function_innermost(host.self(), sym::fleet_reach_body.id,
                                                               reinterpret_cast<void*>(&BodyDetour),
                                                               reinterpret_cast<void**>(&g_body), &handle);
    if (r != ANVIL_OK) throw anvil::Error(r, "hook_function_innermost fleet_reach_body refused");
    g_bodyChange = anvil::Change(handle);
    undo.keep();
    InterlockedExchange(&EU4SB_FleetReachStats.mode, g_verifyOnly ? 2 : 1);
    InterlockedExchange(&EU4SB_FleetReachStats.initialized, 1);
    HANDLE thread = CreateThread(nullptr, 0, WriterThread, nullptr, 0, nullptr);
    if (thread != nullptr) {
        SetThreadDescription(thread, L"bellows fleet_reach writer");
        CloseHandle(thread);
    }
    Log(ANVIL_LOG_INFO, "fleet_reach: %s the provinces' lists of fleets in reach", g_verifyOnly ? "checking" : "building");
    return true;
}

void ReportFleetReach() {
    if (g_dir != nullptr && EU4SB_FleetReachStats.initialized != 0) WriteFile();
}

}  // namespace sb
