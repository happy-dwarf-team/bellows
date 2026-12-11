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
#include <unordered_map>
#include <vector>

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
// The special country indexes are written when the country database loads (0x281E60), after the plugin installs,
// so the stage hook reads them again before each stage; the float constants are read-only data.
const int* g_rebels = nullptr;
const int* g_pirates = nullptr;
const int* g_natives = nullptr;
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
            g_c.rebels = *g_rebels;  // no worker runs between stages; the release below publishes them
            g_c.pirates = *g_pirates;
            g_c.natives = *g_natives;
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

// verify's diagnosis. Every answer is also worked out without the memo (the copy's walk) and from the live bucket
// (the reference loop), and a difference is put in one class: memo (only the memo's answer differs), copy (the
// copy's walk differs, the live loop does not), walk (the live loop differs too) or other. For a memo difference the
// reads of the walk that filled the memo are compared with the fresh walk's (the first read that differs names the
// input that changed); for a copy difference the kept entries are compared with a fresh copy. The first kMaxDiffs
// differences go to threat_table_diffs.tsv.
enum DiffClass { kMemo, kCopy, kWalk, kOther, kClasses };
constexpr std::size_t kMaxDiffs = 400;
volatile LONG64 g_diff[2][kClasses] = {};       // [unit, country][class]
volatile LONG64 g_copyWrong[2] = {}, g_liveWrong[2] = {};  // the copy's walk, the live loop differ from the game
volatile LONG64 g_memoRead[2][8] = {};          // memo differences by the kind of the first read that differs
volatile LONG64 g_copyField[2][6] = {};         // copy differences by the field that differs
SRWLOCK g_diffLock = SRWLOCK_INIT;
std::vector<std::string>* g_diffLines = nullptr;

struct Stored {
    std::vector<tt::Read> log;
    void* asker = nullptr;
    float own = 0.0f;
    std::uint64_t call = 0;   // the thread's call ordinal when stored
    std::uint32_t reuses = 0;
};
struct ThreadDiag {
    std::uint64_t gen = 0, cgen = 0, calls = 0;
    std::unordered_map<std::uint64_t, Stored> unit, country;
    std::vector<tt::Read> walk, fresh;
};
thread_local ThreadDiag t_diag;

struct DiffNote {
    int which = 0;          // 0 unit, 1 country
    DiffClass cls = kOther;
    bool hit = false;
    std::size_t bucket = 0;
    int delta = 0, trust = 0, side = 0;
    void* asker = nullptr;
    float own = 0.0f;
    int game = 0, answer = 0, copy = 0, live = 0;
    const Stored* stored = nullptr;
    std::ptrdiff_t at = -1;  // the read or entry that differs
    const tt::Read* was = nullptr;
    const tt::Read* now = nullptr;
    int field = 0;
    std::size_t kept = 0, fresh = 0;
};

void NoteDiff(const DiffNote& d) {
    InterlockedIncrement64(&g_diff[d.which][d.cls]);
    if (d.cls == kMemo && d.was != nullptr) InterlockedIncrement64(&g_memoRead[d.which][d.was->kind & 7]);
    if (d.cls == kMemo && d.was == nullptr && d.now != nullptr) InterlockedIncrement64(&g_memoRead[d.which][d.now->kind & 7]);
    if (d.cls == kCopy) InterlockedIncrement64(&g_copyField[d.which][d.field % 6]);
    if (g_diffLines == nullptr) return;
    std::ostringstream o;
    static const char* const kClass[] = {"memo", "copy", "walk", "other"};
    o << EU4SB_ThreatTableStats.requests << "\t" << g_stages << "\t" << GetCurrentThreadId() << "\t" << t_diag.calls << "\t"
      << (d.which == 0 ? "unit" : "country") << "\t" << kClass[d.cls] << "\t" << (d.hit ? 1 : 0) << "\t" << d.side << "\t"
      << d.bucket << "\t" << d.delta << "\t" << d.trust << "\t" << d.asker << "\t" << d.own << "\t" << d.game << "\t"
      << d.answer << "\t" << d.copy << "\t" << d.live << "\t";
    if (d.stored != nullptr)
        o << d.stored->asker << "\t" << d.stored->own << "\t" << (t_diag.calls - d.stored->call) << "\t" << d.stored->reuses;
    else
        o << "\t\t\t";
    o << "\t" << d.at << "\t";
    if (d.was != nullptr) o << int(d.was->kind) << ":" << reinterpret_cast<void*>(d.was->arg) << "=" << d.was->value;
    o << "\t";
    if (d.now != nullptr) o << int(d.now->kind) << ":" << reinterpret_cast<void*>(d.now->arg) << "=" << d.now->value;
    o << "\t" << d.field << "\t" << d.kept << "\t" << d.fresh;
    AcquireSRWLockExclusive(&g_diffLock);
    try {
        if (g_diffLines->size() < kMaxDiffs) g_diffLines->push_back(o.str());
    } catch (...) {
    }
    ReleaseSRWLockExclusive(&g_diffLock);
}

// After a difference that the copy's walk shares and the live loop does not: the kept entries against a fresh copy.
void CopyDetail(World& w, const Bucket& b, const std::int64_t* bucket, DiffNote& d) {
    std::vector<tt::Rec> fresh;
    try {
        const auto* entries = reinterpret_cast<const tt::Entry*>(bucket[0]);
        tt::Build(w, g_c, entries, static_cast<std::int32_t>((bucket[1] - bucket[0]) >> 4), fresh);
    } catch (...) {
        return;
    }
    d.at = tt::FirstRecDiff(b.recs, fresh, d.field);
    d.kept = b.recs.size();
    d.fresh = fresh.size();
}

int DiagnoseUnit(World& w, const Bucket& b, std::size_t index, std::int64_t* bucket, int delta, std::int64_t stamps,
                 std::int64_t* eval, int* out) {
    const auto& ev = *reinterpret_cast<const tt::UnitEval*>(eval);
    const tt::Allegiance qa{w.Allegiance(ev.unit)};
    ThreadDiag& t = t_diag;
    ++t.calls;
    int value = 0;
    bool hit = false;
    const Stored* stored = nullptr;
    const std::uint64_t key = tt::Memo<tt::UnitSums, 12>::Key(index, delta, ev.trust);
    if (Caching(ev.strength)) {
        ThreadMemo& m = t_memo;
        const std::uint64_t gen = g_generation.load(std::memory_order_relaxed);
        if (m.gen != gen || m.evaluator != ev.strength || m.side != qa.tag()) {
            m.unit.Reset();
            t.unit.clear();
            m.gen = gen;
            m.evaluator = ev.strength;
            m.side = qa.tag();
        }
        t.walk.clear();
        tt::Recording<World> rw(w, t.walk);
        bool put = false;
        value = tt::MemoUnit(rw, g_c, m.unit, index, b.recs.data(), b.recs.size(), delta, ev, qa, hit, &put);
        if (hit) {
            InterlockedIncrement64(&g_memoHits);
            auto it = t.unit.find(key);
            if (it != t.unit.end()) stored = &it->second;
        }
        if (put) {
            Stored& s = t.unit[key];
            s.log.swap(t.walk);
            s.asker = ev.unit;
            s.own = ev.own;
            s.call = t.calls;
            s.reuses = 0;
        }
    } else {
        tt::UnitSums s;
        tt::WalkUnit(w, g_c, b.recs.data(), b.recs.size(), delta, ev, qa, s);
        value = tt::FinishUnit(g_c, s, ev.own);
    }
    g_unitNext(out, bucket, delta, stamps, eval);
    const int game = *out;
    t.fresh.clear();
    tt::Recording<World> rf(w, t.fresh);
    tt::UnitSums s2;
    tt::WalkUnit(rf, g_c, b.recs.data(), b.recs.size(), delta, ev, qa, s2);
    const int copy = tt::FinishUnit(g_c, s2, ev.own);
    const auto* entries = reinterpret_cast<const tt::Entry*>(bucket[0]);
    const int live = tt::ReferenceUnit(w, g_c, entries, static_cast<std::int32_t>((bucket[1] - bucket[0]) >> 4), delta, ev);
    if (copy != game) InterlockedIncrement64(&g_copyWrong[0]);
    if (live != game) InterlockedIncrement64(&g_liveWrong[0]);
    if (value != game) {
        DiffNote d;
        d.which = 0;
        d.hit = hit;
        d.bucket = index;
        d.delta = delta;
        d.trust = ev.trust;
        d.side = qa.tag();
        d.asker = ev.unit;
        d.own = ev.own;
        d.game = game;
        d.answer = value;
        d.copy = copy;
        d.live = live;
        d.stored = stored;
        if (live != game) {
            d.cls = kWalk;
        } else if (copy != game) {
            d.cls = kCopy;
            CopyDetail(w, b, bucket, d);
        } else if (hit) {
            d.cls = kMemo;
            if (stored != nullptr) {
                d.at = tt::FirstDiff(stored->log, t.fresh);
                if (d.at >= 0 && static_cast<std::size_t>(d.at) < stored->log.size()) d.was = &stored->log[d.at];
                if (d.at >= 0 && static_cast<std::size_t>(d.at) < t.fresh.size()) d.now = &t.fresh[d.at];
            }
        } else {
            d.cls = kOther;
        }
        NoteDiff(d);
    }
    InterlockedIncrement64(&EU4SB_ThreatTableStats.verifications);
    if (value != game) InterlockedIncrement64(&EU4SB_ThreatTableStats.mismatches);
    if (stored != nullptr) ++const_cast<Stored*>(stored)->reuses;
    return game;
}

int DiagnoseCountry(World& w, const Bucket& b, std::size_t index, std::int64_t* bucket, int delta, std::int64_t stamps,
                    std::int64_t* eval, int* out) {
    const auto& ev = *reinterpret_cast<const tt::CountryEval*>(eval);
    ThreadDiag& t = t_diag;
    ++t.calls;
    int value = 0;
    bool hit = false;
    const Stored* stored = nullptr;
    const std::uint64_t key = tt::Memo<int, 12>::Key(index, delta, ev.trust);
    const std::int64_t side = tt::Allegiance{ev.tag}.tag();
    if (Caching(ev.strength)) {
        ThreadMemo& m = t_memo;
        const std::uint64_t gen = g_generation.load(std::memory_order_relaxed);
        if (m.cgen != gen || m.cevaluator != ev.strength || m.cside != side) {
            m.country.Reset();
            t.country.clear();
            m.cgen = gen;
            m.cevaluator = ev.strength;
            m.cside = side;
        }
        t.walk.clear();
        tt::Recording<World> rw(w, t.walk);
        value = tt::MemoCountry(rw, g_c, m.country, index, b.recs.data(), b.recs.size(), delta, ev, hit);
        if (hit) {
            InterlockedIncrement64(&g_memoHits);
            auto it = t.country.find(key);
            if (it != t.country.end()) stored = &it->second;
        } else {
            Stored& s = t.country[key];
            s.log.swap(t.walk);
            s.call = t.calls;
            s.reuses = 0;
        }
    } else {
        value = tt::QueryCountry(w, g_c, b.recs.data(), b.recs.size(), delta, ev);
    }
    g_countryNext(out, bucket, delta, stamps, eval);
    const int game = *out;
    t.fresh.clear();
    tt::Recording<World> rf(w, t.fresh);
    const int copy = tt::QueryCountry(rf, g_c, b.recs.data(), b.recs.size(), delta, ev);
    const auto* entries = reinterpret_cast<const tt::Entry*>(bucket[0]);
    const int live = tt::ReferenceCountry(w, g_c, entries, static_cast<std::int32_t>((bucket[1] - bucket[0]) >> 4), delta, ev);
    if (copy != game) InterlockedIncrement64(&g_copyWrong[1]);
    if (live != game) InterlockedIncrement64(&g_liveWrong[1]);
    if (value != game) {
        DiffNote d;
        d.which = 1;
        d.hit = hit;
        d.bucket = index;
        d.delta = delta;
        d.trust = ev.trust;
        d.side = static_cast<int>(side);
        d.game = game;
        d.answer = value;
        d.copy = copy;
        d.live = live;
        d.stored = stored;
        if (live != game) {
            d.cls = kWalk;
        } else if (copy != game) {
            d.cls = kCopy;
            CopyDetail(w, b, bucket, d);
        } else if (hit) {
            d.cls = kMemo;
            if (stored != nullptr) {
                d.at = tt::FirstDiff(stored->log, t.fresh);
                if (d.at >= 0 && static_cast<std::size_t>(d.at) < stored->log.size()) d.was = &stored->log[d.at];
                if (d.at >= 0 && static_cast<std::size_t>(d.at) < t.fresh.size()) d.now = &t.fresh[d.at];
            }
        } else {
            d.cls = kOther;
        }
        NoteDiff(d);
    }
    InterlockedIncrement64(&EU4SB_ThreatTableStats.verifications);
    if (value != game) InterlockedIncrement64(&EU4SB_ThreatTableStats.mismatches);
    if (stored != nullptr) ++const_cast<Stored*>(stored)->reuses;
    return game;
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
    if (g_verifyOnly) {
        DiagnoseUnit(w, *b, index, bucket, delta, stamps, eval, out);
        return out;
    }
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
    if (g_verifyOnly) {
        DiagnoseCountry(w, *b, index, bucket, delta, stamps, eval, out);
        return out;
    }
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
        if (!g_verifyOnly) return;
        // verify's diagnosis (DiagnoseUnit): differences by class, the copy's walk and the live loop against the
        // game, the first read a memo difference changes (1 country, 2 allegiance, 3 enemy, 4 relation, 5 trust,
        // 6 strength) and the field a copy difference changes (1 unit, 2 date, 3 powers, 4 allegiance, 5 count).
        std::ostringstream d;
        d << "query\tmemo\tcopy\twalk\tother\tcopy_walk_wrong\tlive_loop_wrong\tmemo_read_1..6\tcopy_field_1..5\n";
        for (int q = 0; q < 2; ++q) {
            d << (q == 0 ? "unit" : "country");
            for (int c = 0; c < kClasses; ++c) d << "\t" << g_diff[q][c];
            d << "\t" << g_copyWrong[q] << "\t" << g_liveWrong[q] << "\t";
            for (int k = 1; k <= 6; ++k) d << (k > 1 ? "," : "") << g_memoRead[q][k];
            d << "\t";
            for (int k = 1; k <= 5; ++k) d << (k > 1 ? "," : "") << g_copyField[q][k];
            d << "\n";
        }
        d << "\nrequest\tstage\tthread\tthread_call\tquery\tclass\tmemo_hit\tside\tbucket\tdelta\ttrust\tasker\town\tgame\t"
             "answer\tcopy_walk\tlive_loop\tstored_by\tstored_own\tcalls_since_stored\treuses_before\tat\twas\tnow\tfield\t"
             "kept\tfresh\n";
        AcquireSRWLockShared(&g_diffLock);
        for (const auto& line : *g_diffLines) d << line << "\n";
        ReleaseSRWLockShared(&g_diffLock);
        sb::ReplaceFileWith(*g_dir + L"\\threat_table_diffs.tsv", d.str());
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
        if (g_verifyOnly) g_diffLines = new std::vector<std::string>();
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
    g_rebels = host.data(sym::threat_rebels);
    g_pirates = host.data(sym::threat_pirates);
    g_natives = host.data(sym::threat_natives);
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
