// threat_table (prototype, off by default): the AI's unit threat queries 0x1998F0 and 0x199500 answer from a copy of
// their inputs taken once per AI stage (the reasoning in threat_table_core.hpp).
//
// A hook on the AI stage 0x77D8A0 opens a stage: a new generation, and on the main thread, before the workers run,
// a slot per bucket of the threat map 0x242BA00. Hooks on 0x1998F0 and 0x199500 answer inside a stage, for the
// game's threat map only: the first call on a bucket keeps its entries (threat_table_core.hpp, Build), and every
// call of the stage answers from them. A call on a bucket another thread is still copying, or outside a stage, runs
// the game's function. With the game's caching strength evaluator, each thread also keeps the asking side's answers
// per bucket, date delta and trust byte (threat_table_core.hpp, MemoUnit and MemoCountry).
//
// "verify" also runs the game's function for every answer and returns the game's value; "on" does that for every
// 1024th answer and goes back to the game's functions for good after a difference. threat_table.tsv in the data
// directory gets the counters every 5 s while they change.
#include "threat_table_core.hpp"
#include "../file_write.hpp"
#include "modules.hpp"

#include <atomic>
#include <memory>
#include <sstream>
#include <string>

extern "C" {
// requests = calls inside a stage on the game's map, hits = calls answered from the table, misses = buckets copied,
// skips = calls left to the game's function (outside a stage, another map, a bucket being copied),
// verifications and mismatches = comparisons with the game's function, cacheDisabled = 1 after a difference in
// "on", mode = 1 on / 2 verify.
__declspec(dllexport) sb::Stats EU4SB_ThreatTableStats = SB_STATS_INIT;
}

namespace {

namespace tt = sb::threat_table;

using QueryFn = int* (*)(int* out, std::int64_t* bucket, int delta, std::int64_t stamps, std::int64_t* eval);
using LookupFn = sym::Types::unit_lookup::Pointer;
using TrustFn = sym::Types::trust_country::Pointer;
using AllegianceFn = std::uint64_t* (*)(void* unit, std::uint64_t* out);
using StrengthFn = std::int64_t* (*)(void* self, std::int64_t* out, void* unit, int* most);

anvil::HookOf<sym::ai_job> g_jobHook;
anvil::HookOf<sym::score_table> g_unitHook;
anvil::HookOf<sym::threat_country> g_countryHook;
sym::Types::ai_job::Pointer g_job = nullptr;
QueryFn g_unitNext = nullptr;
QueryFn g_countryNext = nullptr;
LookupFn g_lookup = nullptr;
TrustFn g_trust = nullptr;
const void* g_armyAllegiance = nullptr;
const void* g_plainAllegiance = nullptr;
const void* g_strengthFactor = nullptr;                // 0x177DF0, the caching evaluator's slot
const unsigned char* g_map = nullptr;                  // the threat map 0x242BA00
const unsigned char* const* g_countries = nullptr;     // the country database's instance pointer
tt::Consts g_c{};
bool g_verifyOnly = false;
std::wstring* g_dir = nullptr;
constexpr LONG64 kCheckEvery = 1024;
constexpr DWORD kWriteEveryMs = 5000;

// Offsets the hooked functions' bytes pin (symbols.toml: score_table and threat_country cover the whole functions).
constexpr std::size_t kMapStamps = 0x30, kStampEnd = 0x08, kStampSlots = 0x18, kStampMask = 0x30;
constexpr std::size_t kNodePrev = 0x08, kNodeLo = 0x10, kNodeHi = 0x14, kNodeStamp = 0x18;
constexpr std::size_t kBucketSize = 0x18;
constexpr std::size_t kUnitAllegiance = 0xD0, kUnitOwner = 0xD4, kArmyCondottiero = 0x227, kAllegianceSlot = 0x138;
constexpr std::size_t kCountryTable = 0x118, kCountryTag = 0x24, kEnemies = 0x1548, kEnemyCount = 0x1554;
constexpr std::size_t kRelations = 0x1510, kRelationSize = 0x48, kRelationField = 0x1C;

struct World {
    bool StampValid(const tt::Entry& e) const noexcept {
        const unsigned char* stamps = g_map + kMapStamps;
        const std::uint64_t key =
            static_cast<std::uint32_t>(e.id[1] + (e.id[0] << 16)) & sb::Read<std::uint64_t>(stamps, kStampMask);
        const auto slots = sb::Read<const unsigned char*>(stamps, kStampSlots);
        const auto end = sb::Read<const unsigned char*>(stamps, kStampEnd);
        const unsigned char* node = sb::Read<const unsigned char*>(slots, key * 16 + 8);
        if (node == end) return false;
        const unsigned char* first = sb::Read<const unsigned char*>(slots, key * 16);
        for (;;) {
            if (sb::Read<std::uint32_t>(node, kNodeHi) == e.id[1] && sb::Read<std::uint32_t>(node, kNodeLo) == e.id[0]) break;
            if (node == first) return false;
            node = sb::Read<const unsigned char*>(node, kNodePrev);
        }
        if (node == nullptr) node = end;
        if (node == end) return false;
        return sb::Read<std::uint8_t>(node, kNodeStamp) == e.stamp;
    }
    void* Unit(const tt::Entry& e) const noexcept {
        auto* found = static_cast<unsigned char*>(g_lookup(e.id));
        return found == nullptr ? nullptr : found - 0x10;
    }
    int OwnerTag(const void* unit) const noexcept { return sb::Read<std::int16_t>(unit, kUnitOwner); }
    static const void* AllegianceSlot(const void* unit) noexcept {
        const auto vt = sb::Read<const unsigned char*>(unit, 0);
        return sb::Read<const void*>(vt, kAllegianceSlot);
    }
    // The allegiance without the call, for the two functions whose answer is the unit's +0xD0: the plain getter,
    // and the army's when the army is no condottiero (+0x227 == 0; the army's answer then reads no thread state).
    bool KnownAllegiance(const void* unit, std::uint64_t& out) const noexcept {
        const void* slot = AllegianceSlot(unit);
        if (slot == g_plainAllegiance ||
            (slot == g_armyAllegiance && sb::Read<std::uint8_t>(unit, kArmyCondottiero) == 0)) {
            out = sb::Read<std::uint64_t>(unit, kUnitAllegiance);
            return true;
        }
        return false;
    }
    std::uint64_t Allegiance(void* unit) const noexcept {
        std::uint64_t out = 0;
        return *reinterpret_cast<AllegianceFn>(const_cast<void*>(AllegianceSlot(unit)))(unit, &out);
    }
    void* Country(int tag) const noexcept {
        const auto table = sb::Read<void* const*>(*g_countries, kCountryTable);
        return table[static_cast<std::int16_t>(tag)];
    }
    int CountryTag(const void* country) const noexcept { return sb::Read<std::int16_t>(country, kCountryTag); }
    bool Enemy(const void* country, int tag) const noexcept {
        const auto* p = sb::Read<const std::int32_t*>(country, kEnemies);
        const std::int32_t n = sb::Read<std::int32_t>(country, kEnemyCount);
        const std::int32_t want = static_cast<std::int16_t>(tag);
        for (const auto* end = p + static_cast<std::int64_t>(n) * 4; p != end; p += 4)
            if (*p == want) return true;
        return false;
    }
    int Relation(const void* country, int tag) const noexcept {
        const auto rel = sb::Read<const unsigned char*>(country, kRelations);
        return sb::Read<std::int16_t>(rel, static_cast<std::int64_t>(static_cast<std::int16_t>(tag)) * kRelationSize +
                                               kRelationField);
    }
    bool Trust(void* country, void* other) const noexcept { return g_trust(country, other) != 0; }
    std::int64_t Strength(void* evaluator, void* unit) const noexcept {
        const auto vt = sb::Read<const unsigned char*>(evaluator, 0);
        const auto fn = sb::Read<StrengthFn>(vt, 8);
        std::int64_t out = 0;
        int most = 0;
        return *fn(evaluator, &out, unit, &most);
    }
};

struct Bucket {
    std::atomic<std::uint64_t> state{0};  // generation * 2, +1 once the copy is done
    std::vector<tt::Rec> recs;
};

std::unique_ptr<Bucket[]> g_buckets;
std::size_t g_bucketCount = 0;     // slots allocated
std::atomic<std::size_t> g_bucketsNow{0};  // the map's bucket count this stage
std::atomic<std::uint64_t> g_generation{0};
std::atomic<bool> g_active{false};
volatile LONG64 g_calls = 0, g_entries = 0, g_unitCalls = 0, g_countryCalls = 0, g_stages = 0, g_memoHits = 0;

// Per thread: the answers of the current asking side in this stage (threat_table_core.hpp, UnitSums and Memo). Only
// for an evaluator whose strength slot is the game's caching one (0x177DF0), which gives one value per unit for the
// whole stage on its thread, so a kept sum is what the walk would add again.
struct ThreadMemo {
    std::uint64_t gen = 0;
    const void* evaluator = nullptr;
    std::int64_t side = -1;
    tt::Memo<tt::UnitSums, 12> unit;
    std::uint64_t cgen = 0;
    const void* cevaluator = nullptr;
    std::int64_t cside = -1;
    tt::Memo<int, 12> country;
};
thread_local ThreadMemo t_memo;

bool Caching(const void* evaluator) noexcept {
    if (evaluator == nullptr || g_strengthFactor == nullptr) return false;
    const auto vt = sb::Read<const unsigned char*>(evaluator, 0);
    return vt != nullptr && sb::Read<const void*>(vt, 8) == g_strengthFactor;
}

void JobDetour(void* list, void* arg) {
    if (EU4SB_ThreatTableStats.cacheDisabled == 0 && g_map != nullptr) {
        const auto begin = sb::Read<const unsigned char*>(g_map, 0);
        const auto end = sb::Read<const unsigned char*>(g_map, 8);
        const std::size_t count = begin == nullptr || end < begin ? 0 : static_cast<std::size_t>(end - begin) / kBucketSize;
        if (count > g_bucketCount) {
            try {
                std::unique_ptr<Bucket[]> grown(new Bucket[count]);
                g_buckets = std::move(grown);  // no worker runs between stages; the old copies are only of old stages
                g_bucketCount = count;
            } catch (...) {
            }
        }
        if (count != 0 && count <= g_bucketCount) {
            g_bucketsNow.store(count, std::memory_order_relaxed);
            g_generation.fetch_add(1, std::memory_order_relaxed);
            InterlockedIncrement64(&g_stages);
            g_active.store(true, std::memory_order_release);
        }
    }
    g_job(list, arg);
    g_active.store(false, std::memory_order_release);
}

// The bucket's kept entries for this stage, copied on first use; nullptr when another thread is copying it or the
// call is not on the game's map inside a stage.
const Bucket* Acquire(const std::int64_t* bucket, std::int64_t stamps, std::size_t& index) {
    if (!g_active.load(std::memory_order_acquire) || EU4SB_ThreatTableStats.cacheDisabled != 0) return nullptr;
    if (stamps != reinterpret_cast<std::int64_t>(g_map + kMapStamps)) return nullptr;
    const auto begin = sb::Read<const unsigned char*>(g_map, 0);
    const auto at = reinterpret_cast<const unsigned char*>(bucket);
    if (at < begin) return nullptr;
    const std::size_t offset = static_cast<std::size_t>(at - begin);
    index = offset / kBucketSize;
    if (offset % kBucketSize != 0 || index >= g_bucketsNow.load(std::memory_order_relaxed)) return nullptr;
    Bucket& b = g_buckets[index];
    const std::uint64_t gen = g_generation.load(std::memory_order_relaxed);
    std::uint64_t s = b.state.load(std::memory_order_acquire);
    if (s == gen * 2 + 1) return &b;
    if ((s >> 1) == gen || !b.state.compare_exchange_strong(s, gen * 2, std::memory_order_acq_rel)) return nullptr;
    InterlockedIncrement64(&EU4SB_ThreatTableStats.misses);
    const auto* entries = reinterpret_cast<const tt::Entry*>(bucket[0]);
    const std::int64_t count = static_cast<std::int32_t>((bucket[1] - bucket[0]) >> 4);
    World w;
    try {
        tt::Build(w, g_c, entries, count, b.recs);
    } catch (...) {  // out of memory: leave the bucket to the game this stage
        b.recs.clear();
        b.state.store(0, std::memory_order_release);
        return nullptr;
    }
    InterlockedExchangeAdd64(&g_entries, static_cast<LONG64>(b.recs.size()));
    b.state.store(gen * 2 + 1, std::memory_order_release);
    return &b;
}

bool CheckDue() noexcept {
    return g_verifyOnly || InterlockedIncrement64(&g_calls) % kCheckEvery == 0;
}

void Differ(const char* which) {
    InterlockedIncrement64(&EU4SB_ThreatTableStats.mismatches);
    if (!g_verifyOnly && InterlockedExchange(&EU4SB_ThreatTableStats.cacheDisabled, 1) == 0)
        sb::Log(ANVIL_LOG_WARNING, "threat_table: a %s answer differed from the game's; back to the game's functions", which);
}

int* UnitDetour(int* out, std::int64_t* bucket, int delta, std::int64_t stamps, std::int64_t* eval) {
    std::size_t index = 0;
    const Bucket* b = Acquire(bucket, stamps, index);
    if (b == nullptr) {
        InterlockedIncrement64(&EU4SB_ThreatTableStats.skips);
        return g_unitNext(out, bucket, delta, stamps, eval);
    }
    InterlockedIncrement64(&EU4SB_ThreatTableStats.requests);
    InterlockedIncrement64(&g_unitCalls);
    World w;
    const auto& ev = *reinterpret_cast<const tt::UnitEval*>(eval);
    const tt::Allegiance qa{w.Allegiance(ev.unit)};
    int value = 0;
    if (Caching(ev.strength)) {
        ThreadMemo& m = t_memo;
        const std::uint64_t gen = g_generation.load(std::memory_order_relaxed);
        if (m.gen != gen || m.evaluator != ev.strength || m.side != qa.tag()) {
            m.unit.Reset();
            m.gen = gen;
            m.evaluator = ev.strength;
            m.side = qa.tag();
        }
        bool hit = false;
        value = tt::MemoUnit(w, g_c, m.unit, index, b->recs.data(), b->recs.size(), delta, ev, qa, hit);
        if (hit) InterlockedIncrement64(&g_memoHits);
    } else {
        tt::UnitSums s;
        tt::WalkUnit(w, g_c, b->recs.data(), b->recs.size(), delta, ev, qa, s);
        value = tt::FinishUnit(g_c, s, ev.own);
    }
    if (CheckDue()) {
        g_unitNext(out, bucket, delta, stamps, eval);
        InterlockedIncrement64(&EU4SB_ThreatTableStats.verifications);
        if (*out != value) Differ("unit");
        return out;
    }
    InterlockedIncrement64(&EU4SB_ThreatTableStats.hits);
    *out = value;
    return out;
}

int* CountryDetour(int* out, std::int64_t* bucket, int delta, std::int64_t stamps, std::int64_t* eval) {
    std::size_t index = 0;
    const Bucket* b = Acquire(bucket, stamps, index);
    if (b == nullptr) {
        InterlockedIncrement64(&EU4SB_ThreatTableStats.skips);
        return g_countryNext(out, bucket, delta, stamps, eval);
    }
    InterlockedIncrement64(&EU4SB_ThreatTableStats.requests);
    InterlockedIncrement64(&g_countryCalls);
    World w;
    const auto& ev = *reinterpret_cast<const tt::CountryEval*>(eval);
    int value = 0;
    if (Caching(ev.strength)) {
        ThreadMemo& m = t_memo;
        const std::uint64_t gen = g_generation.load(std::memory_order_relaxed);
        const std::int64_t side = tt::Allegiance{ev.tag}.tag();
        if (m.cgen != gen || m.cevaluator != ev.strength || m.cside != side) {
            m.country.Reset();
            m.cgen = gen;
            m.cevaluator = ev.strength;
            m.cside = side;
        }
        bool hit = false;
        value = tt::MemoCountry(w, g_c, m.country, index, b->recs.data(), b->recs.size(), delta, ev, hit);
        if (hit) InterlockedIncrement64(&g_memoHits);
    } else {
        value = tt::QueryCountry(w, g_c, b->recs.data(), b->recs.size(), delta, ev);
    }
    if (CheckDue()) {
        g_countryNext(out, bucket, delta, stamps, eval);
        InterlockedIncrement64(&EU4SB_ThreatTableStats.verifications);
        if (*out != value) Differ("country");
        return out;
    }
    InterlockedIncrement64(&EU4SB_ThreatTableStats.hits);
    *out = value;
    return out;
}

void WriteFile() {
    const sb::Stats& s = EU4SB_ThreatTableStats;
    try {
        std::ostringstream out;
        out << "mode\tstages\tcalls\tunit_calls\tcountry_calls\tanswered\tmemo_hits\tbuckets_copied\tentries_kept\tgame_calls\tchecks\tdifferences\toff\n"
            << (g_verifyOnly ? "verify" : "on") << "\t" << g_stages << "\t" << s.requests << "\t" << g_unitCalls << "\t"
            << g_countryCalls << "\t" << s.hits << "\t" << g_memoHits << "\t" << s.misses << "\t" << g_entries << "\t" << s.skips << "\t"
            << s.verifications << "\t" << s.mismatches << "\t" << s.cacheDisabled << "\n";
        sb::ReplaceFileWith(*g_dir + L"\\threat_table.tsv", out.str());
    } catch (...) {
    }
}

DWORD WINAPI WriterThread(void*) {
    LONG64 written = -1;
    for (;;) {
        Sleep(kWriteEveryMs);
        const LONG64 now = EU4SB_ThreatTableStats.requests + EU4SB_ThreatTableStats.skips;
        if (now != written) {
            written = now;
            WriteFile();
        }
    }
}

}  // namespace

namespace sb {

bool InstallThreatTable(anvil::Host& host, Mode mode) {
    if (mode == Mode::Off) return false;
    g_verifyOnly = mode == Mode::Verify;
    try {
        g_dir = new std::wstring(host.data_dir().wstring());
    } catch (...) {
        return false;
    }
    g_c.half = *host.data(sym::threat_half);
    g_c.start = *host.data(sym::threat_start);
    g_c.base = *host.data(sym::threat_base);
    g_c.flag = *host.data(sym::threat_flag);
    g_c.strength = *host.data(sym::threat_strength);
    g_c.country = *host.data(sym::threat_country_scale);
    g_c.result = *host.data(sym::threat_result);
    g_c.rebels = *host.data(sym::threat_rebels);
    g_c.pirates = *host.data(sym::threat_pirates);
    g_c.natives = *host.data(sym::threat_natives);
    g_countries = host.data(sym::threat_countries);
    g_map = host.data(sym::threat_map);
    g_lookup = host.function(sym::unit_lookup);
    g_trust = host.function(sym::trust_country);
    g_armyAllegiance = reinterpret_cast<const void*>(host.address(sym::army_allegiance));
    g_plainAllegiance = reinterpret_cast<const void*>(host.address(sym::plain_allegiance));
    g_strengthFactor = reinterpret_cast<const void*>(host.address(sym::strength_factor));
    (void)host.address(sym::army_condottiero);  // pinned: the +0x227 test KnownAllegiance relies on
    Undo undo;
    host.hook(g_jobHook, sym::ai_job, &JobDetour);
    undo.add(g_jobHook);
    g_job = g_jobHook.next_pointer();
    host.hook(g_unitHook, sym::score_table, &UnitDetour);
    undo.add(g_unitHook);
    g_unitNext = reinterpret_cast<QueryFn>(g_unitHook.next_pointer());
    host.hook(g_countryHook, sym::threat_country, &CountryDetour);
    undo.add(g_countryHook);
    g_countryNext = reinterpret_cast<QueryFn>(g_countryHook.next_pointer());
    undo.keep();
    InterlockedExchange(&EU4SB_ThreatTableStats.mode, g_verifyOnly ? 2 : 1);
    InterlockedExchange(&EU4SB_ThreatTableStats.initialized, 1);
    HANDLE thread = CreateThread(nullptr, 0, WriterThread, nullptr, 0, nullptr);
    if (thread != nullptr) {
        SetThreadDescription(thread, L"bellows threat_table writer");
        CloseHandle(thread);
    }
    Log(ANVIL_LOG_INFO, "threat_table: %s the unit threat queries from a copy per AI stage",
        g_verifyOnly ? "checking" : "answering");
    return true;
}

}  // namespace sb
