// port_table's second part, border_distance_pairs (a prototype, off by default): the all-country pass of
// 0x7760B0 (a save's load, the game data setup after it, a multiplayer resync) works out each pair of countries'
// border distance once instead of twice. border_pairs_core.hpp gives the reason it ends with the same rows.
//
// A hook on the entry of 0x2D0B30 knows a call of the pass by its return address (+0x3C in the pinned loop of
// 0x7760B0) and its turn by the pass's order (sb::border::Turn). For a turn i >= 1 a mid hook at the store of
// the inner loop's count (0x2D1188, mov [rsp+0x70], r15) lowers r15 from the list's length to i, so the loop
// stops before the countries a later turn writes again. Calls from elsewhere (a country's daily update after a
// border change, a new country) and turn 0 run whole.
//
// It shares port_table's switch and check. "verify" runs each pass so and then the game's function once more
// for every country of the list in order, unchanged, and compares both rows of every country with what the pass
// left; the game's rows stay. "on" does that for every 16th pass and runs every later pass whole after a
// difference. A background thread writes the counters every 5 s to border_pairs.tsv in the data directory.
//
// border_distance_scan (a prototype, off by default) uses the same mid hook for every call of 0x2D0B30, the daily
// ones too: with the count stored, it works out each other country's two values in [1, count) itself
// (border_scan_core.hpp: one overseas test per province instead of one per pair, the neighbour probes only for
// ids in both lists, one distance conversion per value), writes them through the game's 0x2D2120 in the loop's
// order and sets r15 to 1, so the game's loop does not run. A province id out of range, another distance kind
// than 0 or a probe that would not end leaves the call to the game. "verify" works the values out for every call,
// lets the game's loop run and compares the cells it wrote; "on" does that for every 64th call and leaves every
// later call to the game after a difference. Its counters go to border_scan.tsv.
#include "modules.hpp"
#include "../file_write.hpp"
#include "border_pairs_core.hpp"
#include "border_scan_core.hpp"

#include <intrin.h>

#include <algorithm>
#include <cstring>
#include <sstream>
#include <string>
#include <vector>

extern "C" {
// requests = calls of 0x2D0B30, hits = turns whose inner loop was cut, skips = calls run whole (not from the
// pass, turn 0, or after a difference), misses = passes completed, verifications = passes compared,
// mismatches = passes whose rows differed, duplicateKeys = cells that differed, cacheDisabled = 1 after a
// difference in "on", mode = 1 on / 2 verify.
__declspec(dllexport) sb::Stats EU4SB_BorderPairsStats = SB_STATS_INIT;
// border_distance_scan: requests = calls whose loop it saw, hits = calls it answered (the game's loop skipped),
// skips = calls left to the game, verifications = calls compared, mismatches = calls whose cells differed,
// duplicateKeys = cells that differed, cacheDisabled = 1 after a difference in "on", mode = 1 on / 2 verify.
__declspec(dllexport) sb::Stats EU4SB_BorderScanStats = SB_STATS_INIT;
}

namespace {

namespace border = sb::border;

using UpdateFn = void (*)(void* country, std::uint8_t flag);

constexpr DWORD kWriteEveryMs = 5000;
constexpr LONG64 kCheckEvery = 16;  // passes; "on" compares every 16th

anvil::HookOf<sym::border_distance_update> g_hook;
anvil::Change g_count;
UpdateFn g_next = nullptr;
std::uintptr_t g_passReturn = 0;
const unsigned char* const* g_state = nullptr;
std::size_t g_countriesBegin = 0, g_countriesEnd = 0;
std::size_t g_rowBegin = 0, g_rowEnd = 0, g_row2Begin = 0, g_row2End = 0;
bool g_verifyOnly = false;
volatile LONG64 g_passSequence = 0;
volatile LONG64 g_passTicks = 0, g_gameTicks = 0, g_cells = 0, g_turns = 0;
std::wstring* g_dir = nullptr;

// The pass runs on the main thread; everything here belongs to the thread that runs it.
struct ThreadState {
    border::Pass pass;
    std::int64_t expected = 0;  // the list's length the call saw: the r15 the mid hook may lower
    std::int64_t bound = 0;     // 0: leave r15
    bool checkPass = false;
    LONG64 passStart = 0;
};
thread_local ThreadState t_state;

template <class T> T At(const void* base, std::size_t offset) {
    T value;
    std::memcpy(&value, static_cast<const unsigned char*>(base) + offset, sizeof(T));
    return value;
}

// --- border_distance_scan ---------------------------------------------------------------------------------------

namespace bscan = sb::bscan;

using OverseasFn = char (*)(const void* province, const void* capital, char flag);  // 0x9FABE0
using SubjectTypeFn = const void* (*)(const void* country);                         // 0x3D79F0
using ConvertFn = std::int32_t* (*)(std::int32_t* out, std::int32_t quick, char kind);  // 0x88A230
using SetCacheFn = void (*)(void* country, std::uint64_t tag, std::uint16_t home, std::uint16_t all);  // 0x2D2120

constexpr LONG64 kScanCheckEvery = 64;  // calls; "on" compares every 64th
constexpr std::uint8_t kAlwaysType = 7;  // a country of this type gets values without provinces (pinned by the hash)

bool g_pairsOn = false, g_scanOn = false;
OverseasFn g_overseas = nullptr;
SubjectTypeFn g_subjectType = nullptr;
ConvertFn g_convert = nullptr;
SetCacheFn g_setCache = nullptr;
const unsigned char* const* g_countryDb = nullptr;
const unsigned char* const* g_map = nullptr;
volatile LONG64 g_scanSequence = 0, g_scanTicks = 0, g_scanGameTicks = 0, g_scanPairs = 0, g_scanCells = 0;

// The offsets the body and the distance function read, from plugin/symbols.toml.
struct Offsets {
    std::ptrdiff_t selfSlot = 0, listData = 0, listCount = 0;
    std::size_t tag = 0, table = 0, ownedCount = 0, type = 0, borderBegin = 0, borderEnd = 0, extra = 0,
                extraCount = 0, extraData = 0, provincesBegin = 0, provincesEnd = 0, provinceSize = 0, capital = 0,
                templ = 0, neighboursBegin = 0, neighboursEnd = 0, provinceId = 0, subjectsBegin = 0, subjectsEnd = 0,
                subjectFlag = 0, owned = 0, positions = 0, width = 0, positionSize = 0, kind = 0, position = 0;
} g_o;

struct ScanResult {
    const unsigned char* other = nullptr;
    std::uint64_t tag = 0;
    std::int16_t id = 0;
    bool skip = false;  // the country itself: the game's loop writes nothing
    std::uint16_t home = 0, all = 0;
};

// Per thread: the call the mid hook may answer, and the scratch it reuses.
struct ScanState {
    bool armed = false;    // set around the game's call; the mid hook takes it once
    bool pending = false;  // values worked out for a call the game's loop runs: compare after it
    const unsigned char* self = nullptr;
    std::vector<ScanResult> results;
    std::vector<bscan::Near> mine;
    std::vector<bscan::Far> theirs;
    bscan::Marks marks;
    std::vector<std::uint8_t> tags;  // per tag id: seen in this call
};
thread_local ScanState t_scan;

class Scanner {
public:
    Scanner(ScanState& s, const unsigned char* self) : s_(s), self_(self) {}
    ~Scanner() {
        for (const bscan::Near& p : s_.mine) s_.marks.state[static_cast<std::size_t>(p.id)] = 0;
        for (const ScanResult& r : s_.results)
            if (r.id >= 0) s_.tags[static_cast<std::size_t>(r.id)] = 0;
    }

    // The values of others [1, count) as the game's loop would write them; false leaves the call to the game.
    bool Run(const std::int32_t* list, std::int32_t listCount, std::int64_t count, LONG64& pairs) {
        s_.results.clear();
        s_.mine.clear();
        map_ = *g_map;
        const unsigned char* db = *g_countryDb;
        const unsigned char* state = *g_state;
        if (map_ == nullptr || db == nullptr || state == nullptr || listCount < 0) return false;
        if (At<std::uint8_t>(map_, g_o.kind) != 0) return false;  // only the flat map's distance
        provinces_ = At<const unsigned char*>(map_, g_o.provincesBegin);
        const auto* provincesEnd = At<const unsigned char*>(map_, g_o.provincesEnd);
        if (provinces_ == nullptr || provincesEnd < provinces_) return false;
        provinceCount_ = (provincesEnd - provinces_) / static_cast<std::ptrdiff_t>(g_o.provinceSize);
        positions_ = At<const unsigned char*>(map_, g_o.positions);
        width_ = At<std::int32_t>(map_, g_o.width);
        table_ = At<const unsigned char* const*>(db, g_o.table);
        const auto* countries = At<const unsigned char* const*>(state, g_countriesBegin);
        const auto* countriesEnd = At<const unsigned char* const*>(state, g_countriesEnd);
        if (positions_ == nullptr || table_ == nullptr || countries == nullptr || count > countriesEnd - countries)
            return false;
        if (s_.marks.state.size() < static_cast<std::size_t>(provinceCount_))
            s_.marks.state.resize(static_cast<std::size_t>(provinceCount_), 0);
        if (s_.tags.empty()) s_.tags.assign(0x8000, 0);

        const std::uint64_t selfTag = At<std::uint64_t>(self_, g_o.tag);
        const auto selfId = static_cast<std::int16_t>(selfTag >> 32);
        if (selfId < 0 || table_[selfId] == nullptr) return false;
        const unsigned char* selfCapital = At<const unsigned char*>(table_[selfId], g_o.capital);
        for (std::int32_t k = 0; k < listCount; ++k) {
            const std::int32_t id = list[k];
            const unsigned char* p = Province(id);
            if (p == nullptr) return false;
            const bool away = selfCapital != nullptr && g_overseas(p, selfCapital, 1) != 0;
            s_.mine.push_back({id, Position(id), away});
            s_.marks.state[static_cast<std::size_t>(id)] = away ? 2 : 1;
        }

        for (std::int64_t j = 1; j < count; ++j) {
            ScanResult r;
            r.other = countries[j];
            r.tag = At<std::uint64_t>(r.other, g_o.tag);
            r.id = static_cast<std::int16_t>(r.tag >> 32);
            if (r.id == selfId) {
                r.skip = true;
                r.id = -1;  // no tag mark to clear
                s_.results.push_back(r);
                continue;
            }
            if (r.id < 0 || s_.tags[static_cast<std::size_t>(r.id)] != 0) return false;  // one cell, one write
            s_.tags[static_cast<std::size_t>(r.id)] = 1;
            s_.results.push_back(r);
            ScanResult& out = s_.results.back();
            out.home = out.all = bscan::kFar;
            const unsigned char* c = table_[r.id];
            if (c == nullptr) return false;
            if (At<std::int32_t>(c, g_o.ownedCount) == 0 && At<std::uint8_t>(c, g_o.type) != kAlwaysType) continue;
            if (s_.mine.empty()) continue;  // no pairs: 64000 both
            if (!Others(c)) return false;
            bscan::Least l;
            if (!bscan::Pairs(s_.mine, s_.marks, s_.theirs, width_, l)) return false;
            pairs += static_cast<LONG64>(s_.mine.size() * s_.theirs.size());
            const auto convert = [](std::int32_t quick) {
                std::int32_t d = 0;
                g_convert(&d, quick, 0);
                return d;
            };
            out.home = bscan::Finish(l.zeroHome, l.anyHome, l.home, convert);
            out.all = bscan::Finish(l.zeroAll, l.anyAll, l.all, convert);
        }
        return true;
    }

private:
    // A province by id, when its id is in range and the province says the same id (the game's ids are).
    const unsigned char* Province(std::int32_t id) const {
        if (id <= 0 || id > 0x7FFF || id >= provinceCount_) return nullptr;
        const unsigned char* p = provinces_ + static_cast<std::size_t>(id) * g_o.provinceSize;
        return At<std::int32_t>(p, g_o.provinceId) == id ? p : nullptr;
    }

    bscan::Pos Position(std::int32_t id) const {
        const std::uint32_t xy =
            At<std::uint32_t>(positions_, static_cast<std::size_t>(id) * g_o.positionSize + g_o.position);
        return {static_cast<std::int16_t>(xy & 0xFFFF), static_cast<std::int16_t>(xy >> 16)};
    }

    bool AddFar(std::int32_t id, const unsigned char* capital) {
        const unsigned char* q = Province(id);
        if (q == nullptr) return false;
        const unsigned char* templ = At<const unsigned char*>(q, g_o.templ);
        if (templ == nullptr) return false;
        const auto* keys = At<const std::int32_t*>(templ, g_o.neighboursBegin);
        const auto* keysEnd = At<const std::int32_t*>(templ, g_o.neighboursEnd);
        if (keysEnd < keys) return false;
        const bool away = capital != nullptr && g_overseas(q, capital, 1) != 0;
        s_.theirs.push_back({id, Position(id), away, keys, keysEnd - keys});
        return true;
    }

    // The other country's border list, its extra list, and the owned provinces of its subjects whose type has
    // the flag, as 0x2D0B30 walks them.
    bool Others(const unsigned char* c) {
        s_.theirs.clear();
        const unsigned char* capital = At<const unsigned char*>(c, g_o.capital);
        const auto* b = At<const std::int32_t*>(c, g_o.borderBegin);
        const auto* e = At<const std::int32_t*>(c, g_o.borderEnd);
        for (; b != nullptr && b < e; ++b)
            if (!AddFar(*b, capital)) return false;
        if (const unsigned char* extra = At<const unsigned char*>(c, g_o.extra)) {
            const auto* data = At<const std::int32_t*>(extra, g_o.extraData);
            const auto n = At<std::int32_t>(extra, g_o.extraCount);
            for (std::int32_t k = 0; k < n; ++k)
                if (!AddFar(data[k], capital)) return false;
        }
        const auto* first = At<const std::uint64_t*>(c, g_o.subjectsBegin);
        const auto* last = At<const std::uint64_t*>(c, g_o.subjectsEnd);
        for (const std::uint64_t* t = first; t != nullptr && t < last; ++t) {
            const auto id = static_cast<std::int16_t>(*t >> 32);
            if (id < 0) return false;
            const unsigned char* subject = table_[id];
            if (subject == nullptr) return false;
            const auto* type = static_cast<const unsigned char*>(g_subjectType(subject));
            if (type == nullptr || At<std::uint8_t>(type, g_o.subjectFlag) == 0) continue;
            const auto* owned = At<const std::int32_t*>(subject, g_o.owned);
            const auto n = At<std::int32_t>(subject, g_o.ownedCount);
            for (std::int32_t k = 0; k < n; ++k)
                if (!AddFar(owned[k], capital)) return false;
        }
        return true;
    }

    ScanState& s_;
    const unsigned char* self_;
    const unsigned char* map_ = nullptr;
    const unsigned char* provinces_ = nullptr;
    std::ptrdiff_t provinceCount_ = 0;
    const unsigned char* positions_ = nullptr;
    std::int32_t width_ = 0;
    const unsigned char* const* table_ = nullptr;
};

void ScanAtCount(anvil::Cpu& cpu) noexcept {
    ScanState& s = t_scan;
    if (!s.armed) return;
    s.armed = false;  // one inner loop per call
    if (EU4SB_BorderScanStats.cacheDisabled != 0) return;
    const auto count = static_cast<std::int64_t>(cpu.r15);
    if (count <= 1) return;  // the game's loop does nothing
    InterlockedIncrement64(&EU4SB_BorderScanStats.requests);
    const LONG64 start = sb::Ticks();
    const auto* self = *reinterpret_cast<const unsigned char* const*>(cpu.rbp + g_o.selfSlot);
    const auto* list = *reinterpret_cast<const std::int32_t* const*>(cpu.rbp + g_o.listData);
    const auto listCount = *reinterpret_cast<const std::int32_t*>(cpu.rbp + g_o.listCount);
    LONG64 pairs = 0;
    bool ok = false;
    try {
        Scanner scanner(s, self);
        ok = scanner.Run(list, listCount, count, pairs);
    } catch (...) {
        ok = false;  // only the scratch allocates
    }
    if (!ok) {
        InterlockedIncrement64(&EU4SB_BorderScanStats.skips);
        return;
    }
    InterlockedExchangeAdd64(&g_scanPairs, pairs);
    const bool check = g_verifyOnly || (InterlockedIncrement64(&g_scanSequence) & (kScanCheckEvery - 1)) == 0;
    if (check) {
        s.pending = true;  // the game's loop runs; Compare after the call
        s.self = self;
        return;
    }
    const std::uint64_t selfTag = At<std::uint64_t>(self, g_o.tag);
    for (const ScanResult& r : s.results) {
        if (r.skip) continue;
        g_setCache(const_cast<unsigned char*>(self), r.tag, r.home, r.all);
        g_setCache(const_cast<unsigned char*>(r.other), selfTag, r.home, r.all);
    }
    cpu.r15 = 1;  // the loop's check (count <= 1) skips it
    InterlockedIncrement64(&EU4SB_BorderScanStats.hits);
    InterlockedExchangeAdd64(&g_scanTicks, sb::Ticks() - start);
}

std::uint16_t Cell(const unsigned char* country, std::size_t beginAt, std::size_t endAt, std::int16_t id, bool& missing) {
    const auto* begin = At<const std::uint16_t*>(country, beginAt);
    const auto* end = At<const std::uint16_t*>(country, endAt);
    if (begin == nullptr || id < 0 || end - begin <= id) {
        missing = true;
        return 0;
    }
    return begin[id];
}

// After a call the game's loop ran: the cells it wrote against the values worked out before it.
void Compare(ScanState& s) {
    s.pending = false;
    const auto selfId = static_cast<std::int16_t>(At<std::uint64_t>(s.self, g_o.tag) >> 32);
    LONG64 diff = 0, cells = 0;
    for (const ScanResult& r : s.results) {
        if (r.skip) continue;
        const std::int16_t id = static_cast<std::int16_t>(r.tag >> 32);
        bool missing = false;
        diff += Cell(s.self, g_rowBegin, g_rowEnd, id, missing) != r.home;
        diff += Cell(s.self, g_row2Begin, g_row2End, id, missing) != r.all;
        diff += Cell(r.other, g_rowBegin, g_rowEnd, selfId, missing) != r.home;
        diff += Cell(r.other, g_row2Begin, g_row2End, selfId, missing) != r.all;
        diff += missing ? 1 : 0;
        cells += 4;
    }
    InterlockedExchangeAdd64(&g_scanCells, cells);
    InterlockedIncrement64(&EU4SB_BorderScanStats.verifications);
    if (diff != 0) {
        InterlockedIncrement64(&EU4SB_BorderScanStats.mismatches);
        InterlockedExchangeAdd64(&EU4SB_BorderScanStats.duplicateKeys, diff);
        if (!g_verifyOnly && InterlockedExchange(&EU4SB_BorderScanStats.cacheDisabled, 1) == 0) {
            sb::Log(ANVIL_LOG_WARNING, "port_table: a border distance scan differed from the game's; calls run whole");
        }
    }
}

// The game's 0x2D0B30, with the scan armed for its loop when border_distance_scan is on.
void CallGame(void* country, std::uint8_t flag) {
    if (!g_scanOn) return g_next(country, flag);
    ScanState& s = t_scan;
    s.armed = true;
    s.pending = false;
    const LONG64 start = sb::Ticks();
    g_next(country, flag);
    s.armed = false;  // a call that returned before its loop
    if (s.pending) {
        InterlockedExchangeAdd64(&g_scanGameTicks, sb::Ticks() - start);
        try {
            Compare(s);
        } catch (...) {
        }
    }
}

// ---------------------------------------------------------------------------------------------------------------

void AtCount(anvil::Cpu& cpu) noexcept {
    ThreadState& s = t_state;
    if (s.bound != 0) {
        if (static_cast<std::int64_t>(cpu.r15) == s.expected) {
            cpu.r15 = static_cast<std::uintptr_t>(s.bound);
            InterlockedIncrement64(&EU4SB_BorderPairsStats.hits);
        } else {
            InterlockedIncrement64(&EU4SB_BorderPairsStats.skips);  // another count than the list's: left
        }
        s.bound = 0;  // one inner loop per call
    }
    ScanAtCount(cpu);  // the countries the loop still visits
}

using Row = std::vector<std::uint16_t>;

void ReadRow(const void* country, std::size_t beginAt, std::size_t endAt, Row& out) {
    const auto* begin = At<const std::uint16_t*>(country, beginAt);
    const auto* end = At<const std::uint16_t*>(country, endAt);
    out.assign(begin, begin != nullptr && end > begin ? end : begin);
}

LONG64 Differences(const Row& a, const Row& b) {
    LONG64 diff = a.size() > b.size() ? static_cast<LONG64>(a.size() - b.size()) : static_cast<LONG64>(b.size() - a.size());
    const std::size_t n = std::min(a.size(), b.size());
    for (std::size_t k = 0; k < n; ++k) diff += a[k] != b[k] ? 1 : 0;
    return diff;
}

// After the pass: the game's function once more for every country in list order, unchanged; then the rows.
void Check(const void* const* countries, std::size_t count, std::uint8_t flag) {
    std::vector<Row> rows(count * 2);
    for (std::size_t k = 0; k < count; ++k) {
        ReadRow(countries[k], g_rowBegin, g_rowEnd, rows[2 * k]);
        ReadRow(countries[k], g_row2Begin, g_row2End, rows[2 * k + 1]);
    }
    const LONG64 start = sb::Ticks();
    for (std::size_t k = 0; k < count; ++k) g_next(const_cast<void*>(countries[k]), flag);
    InterlockedExchangeAdd64(&g_gameTicks, sb::Ticks() - start);
    LONG64 diff = 0, cells = 0;
    Row game;
    for (std::size_t k = 0; k < count; ++k) {
        ReadRow(countries[k], g_rowBegin, g_rowEnd, game);
        diff += Differences(rows[2 * k], game);
        cells += static_cast<LONG64>(game.size());
        ReadRow(countries[k], g_row2Begin, g_row2End, game);
        diff += Differences(rows[2 * k + 1], game);
        cells += static_cast<LONG64>(game.size());
    }
    InterlockedExchangeAdd64(&g_cells, cells);
    InterlockedIncrement64(&EU4SB_BorderPairsStats.verifications);
    if (diff != 0) {
        InterlockedIncrement64(&EU4SB_BorderPairsStats.mismatches);
        InterlockedExchangeAdd64(&EU4SB_BorderPairsStats.duplicateKeys, diff);
        if (!g_verifyOnly && InterlockedExchange(&EU4SB_BorderPairsStats.cacheDisabled, 1) == 0) {
            sb::Log(ANVIL_LOG_WARNING, "port_table: a border distance pass differed from the game's; passes run whole");
        }
    }
}

void Detour(void* country, std::uint8_t flag) {
    if (!g_pairsOn) return CallGame(country, flag);  // border_distance_scan alone
    InterlockedIncrement64(&EU4SB_BorderPairsStats.requests);
    if (reinterpret_cast<std::uintptr_t>(_ReturnAddress()) != g_passReturn) {
        InterlockedIncrement64(&EU4SB_BorderPairsStats.skips);
        return CallGame(country, flag);
    }
    ThreadState& s = t_state;
    const unsigned char* state = *g_state;
    const auto* begin = At<const void* const*>(state, g_countriesBegin);
    const auto* end = At<const void* const*>(state, g_countriesEnd);
    const std::size_t turn = border::Turn(s.pass, begin, end, country);
    const auto count = static_cast<std::int64_t>(end - begin);
    if (turn == 0) {
        s.checkPass = g_verifyOnly || (InterlockedIncrement64(&g_passSequence) & (kCheckEvery - 1)) == 0;
        s.passStart = sb::Ticks();
    }
    if (turn != border::kNoTurn) InterlockedIncrement64(&g_turns);
    const std::int64_t bound = EU4SB_BorderPairsStats.cacheDisabled != 0 ? count : border::Bound(turn, count);
    s.expected = count;
    s.bound = bound < count ? bound : 0;
    if (s.bound == 0) InterlockedIncrement64(&EU4SB_BorderPairsStats.skips);
    CallGame(country, flag);
    s.bound = 0;  // when the call had no inner loop (an early return), nothing used it
    if (turn == border::kNoTurn || turn + 1 != static_cast<std::size_t>(count)) return;
    InterlockedExchangeAdd64(&g_passTicks, sb::Ticks() - s.passStart);
    InterlockedIncrement64(&EU4SB_BorderPairsStats.misses);
    if (s.checkPass) {
        s.checkPass = false;
        try {
            Check(begin, static_cast<std::size_t>(count), flag);
        } catch (...) {
            // Only the copies of the rows allocate; the game's rows are whatever its calls left.
        }
    }
}

void WriteScanFile() {
    const sb::Stats& s = EU4SB_BorderScanStats;
    try {
        std::ostringstream out;
        const double ms = sb::TicksToMs(1);
        out << "mode\tcalls\tanswered\tleft\tpairs\tanswered_ms\tverifications\tmismatches\tcells\tdiffering_cells\t"
               "game_checked_ms\tdisabled\n"
            << (g_verifyOnly ? "verify" : "on") << "\t" << s.requests << "\t" << s.hits << "\t" << s.skips << "\t"
            << g_scanPairs << "\t" << g_scanTicks * ms << "\t" << s.verifications << "\t" << s.mismatches << "\t"
            << g_scanCells << "\t" << s.duplicateKeys << "\t" << g_scanGameTicks * ms << "\t" << s.cacheDisabled
            << "\n";
        sb::ReplaceFileWith(*g_dir + L"\\border_scan.tsv", out.str());
    } catch (...) {
    }
}

void WriteFile() {
    if (g_scanOn) WriteScanFile();
    if (!g_pairsOn) return;
    const sb::Stats& s = EU4SB_BorderPairsStats;
    try {
        std::ostringstream out;
        const double ms = sb::TicksToMs(1);
        out << "mode\tcalls\tturns\tcut\twhole\tpasses\tpass_ms\tverifications\tmismatches\tcells\tdiffering_cells\t"
               "game_pass_ms\tdisabled\n"
            << (g_verifyOnly ? "verify" : "on") << "\t" << s.requests << "\t" << g_turns << "\t" << s.hits << "\t"
            << s.skips << "\t" << s.misses << "\t" << g_passTicks * ms << "\t" << s.verifications << "\t"
            << s.mismatches << "\t" << g_cells << "\t" << s.duplicateKeys << "\t" << g_gameTicks * ms << "\t"
            << s.cacheDisabled << "\n";
        sb::ReplaceFileWith(*g_dir + L"\\border_pairs.tsv", out.str());
    } catch (...) {
    }
}

DWORD WINAPI WriterThread(void*) {
    LONG64 written = -1;
    for (;;) {
        Sleep(kWriteEveryMs);
        const LONG64 now = EU4SB_BorderPairsStats.requests + EU4SB_BorderPairsStats.verifications +
                           EU4SB_BorderScanStats.requests + EU4SB_BorderScanStats.verifications;
        if (now != written) {
            written = now;
            WriteFile();
        }
    }
}

}  // namespace

namespace sb {

// border_distance_pairs (off by default): set before the modules install.
bool g_borderPairsWanted = false;
// border_distance_scan (off by default): set before the modules install.
bool g_borderScanWanted = false;

void SetBorderPairs(bool on) { g_borderPairsWanted = on; }
void SetBorderScan(bool on) { g_borderScanWanted = on; }

namespace {

// border_distance_scan's symbols; false (logged) leaves the daily calls to the game.
bool ResolveScan(anvil::Host& host) {
    const auto body = [&](const char* name) { return host.value(sym::border_scan_body, name); };
    const auto dist = [&](const char* name) {
        return static_cast<std::size_t>(host.value(sym::border_scan_distance, name));
    };
    const auto disp8 = [](std::int64_t v) { return static_cast<std::ptrdiff_t>(static_cast<std::int8_t>(v)); };
    if (body("far_value") != bscan::kFar) return false;
    Offsets o;
    o.selfSlot = static_cast<std::ptrdiff_t>(body("self_slot"));
    o.listData = disp8(body("list_data_slot"));
    o.listCount = disp8(body("list_count_slot"));
    const auto u = [&](const char* name) { return static_cast<std::size_t>(body(name)); };
    o.tag = u("tag_offset");
    o.table = u("countries_table_offset");
    o.ownedCount = u("owned_count_offset");
    o.type = u("type_offset");
    o.borderBegin = u("border_begin_offset");
    o.borderEnd = u("border_end_offset");
    o.extra = u("extra_offset");
    o.extraCount = u("extra_count_offset");
    o.extraData = u("extra_data_offset");
    o.provincesBegin = u("provinces_begin_offset");
    o.provincesEnd = u("provinces_end_offset");
    o.provinceSize = u("province_size");
    o.capital = u("capital_offset");
    o.templ = u("template_offset");
    o.neighboursBegin = u("neighbours_begin_offset");
    o.neighboursEnd = u("neighbours_end_offset");
    o.provinceId = u("province_id_offset");
    o.subjectsBegin = u("subjects_begin_offset");
    o.subjectsEnd = u("subjects_end_offset");
    o.subjectFlag = u("subject_flag_offset");
    o.owned = u("owned_offset");
    o.positions = dist("positions_offset");
    o.width = dist("width_offset");
    o.positionSize = dist("position_size");
    o.kind = dist("kind_offset");
    o.position = dist("position_offset");
    if (o.provinceSize == 0) return false;
    // The calls the body and the distance function make are the functions pinned here.
    const void* overseas = host.address(sym::border_scan_overseas);
    const void* subjectType = host.address(sym::border_scan_subject_type);
    const void* convert = host.address(sym::border_scan_convert);
    const void* setCache = host.address(sym::border_scan_set_cache);
    (void)host.address(sym::border_scan_quick);
    if (host.data(sym::scan_is_overseas) != overseas || host.data(sym::scan_subject_type) != subjectType ||
        host.data(sym::scan_convert_distance) != convert || host.data(sym::scan_set_cache) != setCache ||
        host.data(sym::scan_quick_distance) != host.address(sym::border_scan_quick)) {
        return false;
    }
    g_countryDb = host.data(sym::scan_countries_db);
    g_map = host.data(sym::scan_border_map);
    g_overseas = reinterpret_cast<OverseasFn>(const_cast<void*>(overseas));
    g_subjectType = reinterpret_cast<SubjectTypeFn>(const_cast<void*>(subjectType));
    g_convert = reinterpret_cast<ConvertFn>(const_cast<void*>(convert));
    g_setCache = reinterpret_cast<SetCacheFn>(const_cast<void*>(setCache));
    g_o = o;
    return true;
}

}  // namespace

bool InstallBorderPairs(anvil::Host& host, Mode mode) {
    if (mode == Mode::Off || (!g_borderPairsWanted && !g_borderScanWanted)) return false;
    g_verifyOnly = mode == Mode::Verify;
    if (g_borderScanWanted) {
        try {
            g_scanOn = ResolveScan(host);
        } catch (...) {
            g_scanOn = false;
        }
        if (!g_scanOn) Log(ANVIL_LOG_WARNING, "port_table: the daily border distances stay the game's (symbols)");
        if (!g_scanOn && !g_borderPairsWanted) return false;
    }
    g_pairsOn = g_borderPairsWanted;
    try {
        g_dir = new std::wstring(host.data_dir().wstring());
    } catch (...) {
        return false;
    }
    g_state = host.data(sym::border_game_state);
    g_countriesBegin = static_cast<std::size_t>(host.value(sym::border_distance_setup, "countries_begin"));
    g_countriesEnd = static_cast<std::size_t>(host.value(sym::border_distance_setup, "countries_end"));
    g_rowBegin = static_cast<std::size_t>(host.value(sym::border_distance_rows, "row_begin"));
    g_rowEnd = static_cast<std::size_t>(host.value(sym::border_distance_rows, "row_end"));
    g_row2Begin = static_cast<std::size_t>(host.value(sym::border_distance_rows, "row2_begin"));
    g_row2End = static_cast<std::size_t>(host.value(sym::border_distance_rows, "row2_end"));
    // The loop's reload and step, which the lowered count must reach; pinned, not hooked.
    (void)host.address(sym::border_distance_reload);
    (void)host.address(sym::border_distance_next);
    g_passReturn = reinterpret_cast<std::uintptr_t>(host.address(sym::border_distance_pass)) + 0x3C;
    Undo undo;
    g_count = host.mid_hook(sym::border_distance_count, &AtCount);
    undo.add(g_count);
    host.hook(g_hook, sym::border_distance_update, &Detour);
    g_next = g_hook.next_pointer();
    undo.keep();
    for (sb::Stats* s : {&EU4SB_BorderPairsStats, &EU4SB_BorderScanStats}) {
        if (s == &EU4SB_BorderPairsStats ? !g_pairsOn : !g_scanOn) continue;
        InterlockedExchange(&s->mode, g_verifyOnly ? 2 : 1);
        InterlockedExchange(&s->initialized, 1);
    }
    HANDLE thread = CreateThread(nullptr, 0, WriterThread, nullptr, 0, nullptr);
    if (thread != nullptr) {
        SetThreadDescription(thread, L"bellows border_pairs writer");
        CloseHandle(thread);
    }
    if (g_pairsOn) {
        Log(ANVIL_LOG_INFO, "port_table: %s each pair's border distance once in the all-country pass",
            g_verifyOnly ? "verifying" : "working out");
    }
    if (g_scanOn) {
        Log(ANVIL_LOG_INFO, "port_table: %s the border distances of each call with one test per province",
            g_verifyOnly ? "verifying" : "working out");
    }
    return true;
}

void ReportBorderPairs() {
    if (g_dir == nullptr) return;  // not installed (border_distance_pairs and _scan off, or port_table off)
    WriteFile();
    if (g_pairsOn) LogStats("port_table border pairs", EU4SB_BorderPairsStats);
    if (g_scanOn) LogStats("port_table border scan", EU4SB_BorderScanStats);
}

}  // namespace sb
