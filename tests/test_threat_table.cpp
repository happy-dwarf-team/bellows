// threat_table: on random buckets, units, countries and evaluators, the answers from the kept entries
// (Build + QueryUnit / QueryCountry) equal the game's loops as the disassembly reads them (ReferenceUnit /
// ReferenceCountry) bit for bit, with the same strength and trust calls in the same order; and the answers through
// the per-side memos (MemoUnit / MemoCountry, with evictions) equal the reference for any asking unit of the side.
#include "../src/modules/threat_table_core.hpp"

#include <cassert>
#include <cstdio>
#include <map>
#include <random>
#include <utility>
#include <vector>

namespace tt = sb::threat_table;

namespace {

std::mt19937 rng(20261209);

int Pick(int lo, int hi) { return std::uniform_int_distribution<int>(lo, hi)(rng); }

// The game's values (eu4.exe 1.37.5: 0x1D99D94, 0x1DC1604, 0x1DC15B4, 0x1DC1548, 0x1DC14CC, 0x1DC14EC, 0x1DC1938).
constexpr tt::Consts kC{0.5f, 1.0f, 0.75f, 0.25f, 1.0f / 32768.0f, 0.01f, 1000.0f, 1, 2, 3};

struct Unit {
    int owner;
    std::uint64_t alleg;
    bool known;
    std::int64_t strength;
};

struct Country {
    int tag;
    std::vector<int> enemies;
    std::vector<int> relations;
};

std::uint64_t MakeAllegiance(int tag, int b6, int b7) {
    return (static_cast<std::uint64_t>(static_cast<std::uint16_t>(tag)) << 32) | (static_cast<std::uint64_t>(b6) << 48) |
           (static_cast<std::uint64_t>(b7) << 56) | 0x1234u;
}

struct World {
    std::vector<Unit> units;
    std::vector<Country> countries;
    std::map<std::pair<std::uint32_t, std::uint32_t>, std::uint8_t> stamps;
    std::vector<std::pair<char, std::intptr_t>> log;  // strength (unit) and trust (pair) calls in order

    bool StampValid(const tt::Entry& e) const {
        const auto it = stamps.find({e.id[0], e.id[1]});
        return it != stamps.end() && it->second == e.stamp;
    }
    void* Unit(const tt::Entry& e) {
        if (e.id[1] >= units.size()) return nullptr;
        return &units[e.id[1]];
    }
    int OwnerTag(const void* u) const { return static_cast<const ::Unit*>(u)->owner; }
    bool KnownAllegiance(const void* u, std::uint64_t& out) const {
        const auto* unit = static_cast<const ::Unit*>(u);
        if (!unit->known) return false;
        out = unit->alleg;
        return true;
    }
    std::uint64_t Allegiance(void* u) const { return static_cast<const ::Unit*>(u)->alleg; }
    void* Country(int tag) { return &countries[static_cast<std::size_t>(static_cast<std::int16_t>(tag))]; }
    int CountryTag(const void* c) const { return static_cast<std::int16_t>(static_cast<const ::Country*>(c)->tag); }
    bool Enemy(const void* c, int tag) const {
        for (int e : static_cast<const ::Country*>(c)->enemies)
            if (e == static_cast<std::int16_t>(tag)) return true;
        return false;
    }
    int Relation(const void* c, int tag) const {
        return static_cast<const ::Country*>(c)->relations[static_cast<std::size_t>(static_cast<std::int16_t>(tag))];
    }
    bool Trust(void* c, void* other) {
        const int a = static_cast<::Country*>(c)->tag, b = static_cast<::Country*>(other)->tag;
        log.emplace_back('t', a * 1000 + b);
        return ((a * 31 + b * 17) % 3) != 0;
    }
    std::int64_t Strength(void* evaluator, void* u) {
        log.emplace_back('s', reinterpret_cast<std::intptr_t>(u));
        return static_cast<::Unit*>(u)->strength + reinterpret_cast<std::intptr_t>(evaluator);
    }
};

World RandomWorld(int countryCount, int unitCount) {
    World w;
    for (int t = 0; t < countryCount; ++t) {
        Country c;
        c.tag = t;
        for (int k = Pick(0, 4); k > 0; --k) c.enemies.push_back(Pick(0, countryCount - 1));
        for (int o = 0; o < countryCount; ++o) c.relations.push_back(Pick(0, 4) == 0 ? Pick(1, 3) : 0);
        w.countries.push_back(c);
    }
    for (int u = 0; u < unitCount; ++u) {
        const int tag = Pick(0, countryCount - 1);
        w.units.push_back(
            {Pick(0, 5) == 0 ? Pick(1, 3) : Pick(0, countryCount - 1),
             MakeAllegiance(Pick(0, 6) == 0 ? Pick(1, 3) : tag, Pick(0, 9) == 0 ? 7 : Pick(0, 9), Pick(0, 3) == 0 ? 0 : 1),
             Pick(0, 7) != 0, static_cast<std::int64_t>(Pick(-1000, 4000000)) * (Pick(0, 20) == 0 ? 1000 : 1)});
    }
    return w;
}

std::vector<tt::Entry> RandomBucket(World& w, int unitCount) {
    std::vector<tt::Entry> b;
    for (int k = Pick(0, 40); k > 0; --k) {
        tt::Entry e{};
        e.date = static_cast<std::int16_t>(Pick(-5, 60));
        e.dist = static_cast<std::uint8_t>(Pick(0, 9) == 0 ? Pick(0, 40) : Pick(0, 6));
        e.stamp = static_cast<std::uint8_t>(Pick(0, 3));
        e.id[0] = 54;
        e.id[1] = static_cast<std::uint32_t>(Pick(0, unitCount + 2));  // a few missing units
        e.flag = static_cast<std::uint8_t>(Pick(0, 3) == 0);
        if (Pick(0, 5) != 0) w.stamps[{e.id[0], e.id[1]}] = Pick(0, 4) == 0 ? static_cast<std::uint8_t>(e.stamp + 1) : e.stamp;
        b.push_back(e);
    }
    return b;
}

}  // namespace

int main() {
    // The power keeps the game's order of multiplications.
    assert(tt::Power(1.0f, 0.75f, 0) == 1.0f);
    assert(tt::Power(1.0f, 0.75f, 2) == 0.75f * 0.75f);
    assert(tt::Round(kC, -0.0015f) == -1 && tt::Round(kC, 0.0015f) == 2 && tt::Round(kC, 0.0f) == 0);

    long unitQueries = 0, countryQueries = 0, nonzero = 0, overflow = 0;
    for (int round = 0; round < 400; ++round) {
        const int countries = Pick(4, 12), unitCount = Pick(1, 30);
        World w = RandomWorld(countries, unitCount);
        const std::vector<tt::Entry> bucket = RandomBucket(w, unitCount);
        std::vector<tt::Rec> recs;
        w.log.clear();
        tt::Build(w, kC, bucket.data(), static_cast<std::int64_t>(bucket.size()), recs);
        assert(w.log.empty());  // the copy calls neither strength nor trust
        for (int q = 0; q < 30; ++q) {
            const int delta = Pick(-6, 62);
            void* evaluator = reinterpret_cast<void*>(static_cast<std::intptr_t>(Pick(0, 3)));
            tt::UnitEval ue{};
            ue.unit = Pick(0, 3) == 0 && unitCount > 0 ? static_cast<void*>(&w.units[Pick(0, unitCount - 1)]) : nullptr;
            if (ue.unit == nullptr) {
                static Unit asker;
                asker = {Pick(0, countries - 1), MakeAllegiance(Pick(0, countries - 1), Pick(0, 8), 1), true, 1};
                ue.unit = &asker;
            }
            ue.trust = static_cast<std::uint8_t>(Pick(0, 1));
            ue.strength = evaluator;
            ue.own = Pick(0, 6) == 0 ? (Pick(0, 1) ? 0.0f : -1.0f) : static_cast<float>(Pick(1, 300000)) / 64.0f;
            w.log.clear();
            const int ref = tt::ReferenceUnit(w, kC, bucket.data(), static_cast<std::int64_t>(bucket.size()), delta, ue);
            const auto refLog = w.log;
            w.log.clear();
            const int got = tt::QueryUnit(w, kC, recs.data(), recs.size(), delta, ue);
            if (got != ref || w.log != refLog) {
                std::printf("unit query differs: round %d query %d: %d against %d\n", round, q, got, ref);
                return 1;
            }
            ++unitQueries;
            nonzero += ref != 0 && ref != 1000000000;
            overflow += ref == 1000000000;

            tt::CountryEval ce{};
            ce.tag = MakeAllegiance(Pick(0, countries - 1), 0, 0);
            ce.trust = static_cast<std::uint8_t>(Pick(0, 1));
            ce.strength = evaluator;
            w.log.clear();
            const int cref = tt::ReferenceCountry(w, kC, bucket.data(), static_cast<std::int64_t>(bucket.size()), delta, ce);
            const auto crefLog = w.log;
            w.log.clear();
            const int cgot = tt::QueryCountry(w, kC, recs.data(), recs.size(), delta, ce);
            if (cgot != cref || w.log != crefLog) {
                std::printf("country query differs: round %d query %d: %d against %d\n", round, q, cgot, cref);
                return 1;
            }
            ++countryQueries;
            nonzero += cref != 0;
        }
    }
    assert(nonzero > unitQueries / 4 && overflow > 0);

    // The memos: one side asks many times with its own units (some in the bucket, so some answers must not come
    // from the memo) and with units outside it, across several buckets, in a memo small enough to evict.
    long memoQueries = 0, memoHits = 0;
    for (int round = 0; round < 300; ++round) {
        const int countries = Pick(4, 10), unitCount = Pick(4, 30);
        World w = RandomWorld(countries, unitCount);
        std::vector<std::vector<tt::Entry>> buckets;
        std::vector<std::vector<tt::Rec>> kept;
        for (int k = Pick(1, 6); k > 0; --k) buckets.push_back(RandomBucket(w, unitCount));  // all stamps first
        for (const auto& b : buckets) {
            kept.emplace_back();
            tt::Build(w, kC, b.data(), static_cast<std::int64_t>(b.size()), kept.back());
        }
        const int side = Pick(0, countries - 1);
        std::vector<Unit> outside(3);
        for (auto& u : outside) u = {side, MakeAllegiance(side, Pick(0, 8), 1), true, Pick(1, 9000)};
        std::vector<void*> askers;
        for (auto& u : w.units)
            if (static_cast<std::int16_t>(u.alleg >> 32) == side) askers.push_back(&u);
        for (auto& u : outside) askers.push_back(&u);
        tt::Memo<tt::UnitSums, 3> um;
        tt::Memo<int, 3> cm;
        void* evaluator = reinterpret_cast<void*>(static_cast<std::intptr_t>(Pick(0, 3)));
        for (int q = 0; q < 80; ++q) {
            const std::size_t b = static_cast<std::size_t>(Pick(0, static_cast<int>(buckets.size()) - 1));
            const int delta = Pick(0, 3) * 20;
            tt::UnitEval ue{};
            ue.unit = askers[static_cast<std::size_t>(Pick(0, static_cast<int>(askers.size()) - 1))];
            ue.trust = static_cast<std::uint8_t>(Pick(0, 1));
            ue.strength = evaluator;
            ue.own = static_cast<float>(Pick(1, 300000)) / 64.0f;
            const int ref = tt::ReferenceUnit(w, kC, buckets[b].data(), static_cast<std::int64_t>(buckets[b].size()), delta, ue);
            bool hit = false;
            const int got = tt::MemoUnit(w, kC, um, b, kept[b].data(), kept[b].size(), delta, ue,
                                         tt::Allegiance{w.Allegiance(ue.unit)}, hit);
            if (got != ref) {
                std::printf("memo unit query differs: round %d query %d: %d against %d\n", round, q, got, ref);
                return 1;
            }
            memoHits += hit;
            tt::CountryEval ce{};
            ce.tag = MakeAllegiance(side, 0, 0);
            ce.trust = ue.trust;
            ce.strength = evaluator;
            const int cref = tt::ReferenceCountry(w, kC, buckets[b].data(), static_cast<std::int64_t>(buckets[b].size()), delta, ce);
            const int cgot = tt::MemoCountry(w, kC, cm, b, kept[b].data(), kept[b].size(), delta, ce, hit);
            if (cgot != cref) {
                std::printf("memo country query differs: round %d query %d: %d against %d\n", round, q, cgot, cref);
                return 1;
            }
            memoHits += hit;
            memoQueries += 2;
        }
    }
    assert(memoHits > memoQueries / 4 && memoHits < memoQueries);

    // verify's diagnosis: when an input changes after the memo was filled, the logs of the filling walk and of a
    // fresh walk first differ at the read of that input, and the copies FirstRecDiff compares tell a unit apart.
    {
        World w = RandomWorld(3, 0);
        for (int u = 0; u < 3; ++u) w.units.push_back({u, MakeAllegiance(u, 0, 1), true, 1000 + u});
        w.countries[0].enemies = {1};
        std::vector<tt::Entry> bucket(3);
        for (std::uint32_t u = 0; u < 3; ++u) {
            bucket[u].id[0] = 54;
            bucket[u].id[1] = u;
            w.stamps[{54, u}] = 0;
        }
        std::vector<tt::Rec> recs;
        tt::Build(w, kC, bucket.data(), 3, recs);
        Unit asker{0, MakeAllegiance(0, 0, 1), true, 5};
        tt::UnitEval ue{};
        ue.unit = &asker;
        ue.own = 10.0f;
        tt::Memo<tt::UnitSums, 3> um;
        std::vector<tt::Read> filled, fresh;
        bool hit = false, stored = false;
        tt::Recording<World> rw(w, filled);
        tt::MemoUnit(rw, kC, um, 0, recs.data(), recs.size(), 9, ue, tt::Allegiance{asker.alleg}, hit, &stored);
        assert(!hit && stored);
        w.units[1].strength = 4000000;  // the enemy's strength changes after the memo was filled
        const int got = tt::MemoUnit(w, kC, um, 0, recs.data(), recs.size(), 9, ue, tt::Allegiance{asker.alleg}, hit);
        const int ref = tt::ReferenceUnit(w, kC, bucket.data(), 3, 9, ue);
        assert(hit && got != ref);
        tt::Recording<World> rf(w, fresh);
        tt::UnitSums s;
        tt::WalkUnit(rf, kC, recs.data(), recs.size(), 9, ue, tt::Allegiance{asker.alleg}, s);
        assert(tt::FinishUnit(kC, s, ue.own) == ref);
        const std::ptrdiff_t at = tt::FirstDiff(filled, fresh);
        assert(at >= 0 && fresh[at].kind == tt::kReadStrength && fresh[at].arg == reinterpret_cast<std::int64_t>(&w.units[1]));
        assert(tt::FirstDiff(fresh, fresh) == -1);
        std::vector<tt::Rec> other = recs;
        other[2].unit = &asker;
        int field = 0;
        assert(tt::FirstRecDiff(recs, other, field) == 2 && field == 1);
        assert(tt::FirstRecDiff(recs, recs, field) == -1 && field == 0);
        other.pop_back();
        assert(tt::FirstRecDiff(recs, other, field) == 2 && field == 5);
    }
    // The first verify run's 15,829 differences: the special country indexes are 0 until the country database loads
    // (0x281E60 writes them, after the plugin installs), so constants read at install miss a special-country unit (here a pirate), the only
    // hostile one in the window, and answer 0 where the game answers more. The module reads them before each stage.
    {
        World w = RandomWorld(5, 0);
        for (auto& c : w.countries) {
            c.enemies.clear();
            std::fill(c.relations.begin(), c.relations.end(), 0);
        }
        w.units.push_back({4, MakeAllegiance(4, 0, 1), true, 2000});    // the asking side
        w.units.push_back({kC.pirates, MakeAllegiance(kC.pirates, 0, 1), true, 3000000});
        std::vector<tt::Entry> bucket(2);
        for (std::uint32_t u = 0; u < 2; ++u) {
            bucket[u].id[0] = 54;
            bucket[u].id[1] = u;
            w.stamps[{54, u}] = 0;
        }
        Unit asker{4, MakeAllegiance(4, 0, 1), true, 5};
        tt::UnitEval ue{};
        ue.unit = &asker;
        ue.own = 10.0f;
        tt::CountryEval ce{};
        ce.tag = MakeAllegiance(4, 0, 1);
        tt::Consts install = kC;
        install.rebels = install.pirates = install.natives = 0;
        std::vector<tt::Rec> stale, live;
        tt::Build(w, install, bucket.data(), 2, stale);
        tt::Build(w, kC, bucket.data(), 2, live);
        const int game = tt::ReferenceUnit(w, kC, bucket.data(), 2, 9, ue);
        assert(game > 0);
        assert(tt::QueryUnit(w, install, stale.data(), stale.size(), 9, ue) == 0);
        assert(tt::QueryUnit(w, kC, live.data(), live.size(), 9, ue) == game);
        const int gameCountry = tt::ReferenceCountry(w, kC, bucket.data(), 2, 9, ce);
        assert(gameCountry > 0);
        assert(tt::QueryCountry(w, install, stale.data(), stale.size(), 9, ce) == 0);
        assert(tt::QueryCountry(w, kC, live.data(), live.size(), 9, ce) == gameCountry);
    }
    std::printf("threat_table: %ld memo queries equal the reference (%ld from the memo)\n", memoQueries, memoHits);
    std::printf("threat_table: %ld unit and %ld country queries equal the reference (%ld non-zero)\n", unitQueries,
                countryQueries, nonzero);
    return 0;
}
