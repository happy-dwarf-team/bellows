// border_distance_scan: the module's pair values (overseas tests once per province, neighbour probes only for ids in
// both lists, one conversion per result) against 0x2D0B30's per-pair loop written out as decompiled, on random maps:
// wrapped x, neighbour sets with holes (a key behind an empty slot is not found), empty sets, duplicate and shared
// ids, overseas provinces on both sides, empty lists.
#include "modules/border_scan_core.hpp"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <random>
#include <vector>

namespace {

namespace bs = sb::bscan;

// 0x88A230 for kind 0, step by step in float as the game's SSE code does it.
std::int32_t Convert(std::int32_t q) {
    const double r = std::sqrt(static_cast<double>(q));
    volatile float f = static_cast<float>(r);
    volatile float m = f * 1000.0f;
    volatile float x = m + 0.5f;
    return static_cast<std::int32_t>(x);
}

struct Province {
    bs::Pos pos;
    std::vector<std::int32_t> keys;  // the template's neighbour set
};

struct World {
    std::int32_t width = 0;
    std::vector<Province> provinces;  // by id, 0 unused
    std::uint32_t salt = 0;
    // Whether a province is overseas from a capital (the game's 0x9FABE0 reads only; any fixed answer will do).
    bool Away(std::int32_t id, std::int32_t capital) const {
        if (capital == 0) return false;
        const std::uint32_t h = (static_cast<std::uint32_t>(id) * 2654435761u) ^ (static_cast<std::uint32_t>(capital) * 40503u) ^ salt;
        return (h >> 7) % 3 == 0;
    }
};

// Inserts with the game's probe, so a key is found unless a hole is punched in its chain later.
void Insert(std::vector<std::int32_t>& keys, std::int32_t key) {
    const auto n = static_cast<std::int32_t>(keys.size());
    auto at = static_cast<std::int32_t>((static_cast<std::int64_t>(key) * 2) % n);
    while (keys[static_cast<std::size_t>(at)] != 0 && keys[static_cast<std::size_t>(at)] != key) at = at + 1 < n ? at + 1 : 0;
    keys[static_cast<std::size_t>(at)] = key;
}

// 0x2D0B30's loop for one other country, as decompiled: every pair, every test.
void Game(const World& w, const std::vector<std::int32_t>& own, std::int32_t ownCapital,
          const std::vector<std::int32_t>& other, std::int32_t otherCapital, std::uint16_t& home, std::uint16_t& all) {
    home = all = bs::kFar;
    for (std::int32_t p : own) {
        const bool pAway = w.Away(p, ownCapital);
        for (std::int32_t q : other) {
            const Province& qp = w.provinces[static_cast<std::size_t>(q)];
            const bool neighbour =
                bs::Find(qp.keys.data(), static_cast<std::int64_t>(qp.keys.size()), p) == bs::Probe::Yes;
            const bool qAway = w.Away(q, otherCapital);
            std::uint16_t v;
            if (neighbour) {
                v = 0;
            } else {
                const std::int32_t d =
                    q == p ? 0 : Convert(bs::Quick(w.provinces[static_cast<std::size_t>(p)].pos, qp.pos, w.width));
                v = static_cast<std::uint16_t>(d / 1000);
            }
            if (!pAway && !qAway) {
                if (v < home) home = v;
                if (v < all) all = v;
            } else if (v < all) {
                all = v;
            }
        }
    }
}

// The module: overseas once per province, the marks, Pairs and Finish.
bool Module(const World& w, const std::vector<std::int32_t>& own, std::int32_t ownCapital,
            const std::vector<std::int32_t>& other, std::int32_t otherCapital, bs::Marks& marks, std::uint16_t& home,
            std::uint16_t& all) {
    std::vector<bs::Near> mine;
    for (std::int32_t p : own) {
        const bool away = w.Away(p, ownCapital);
        mine.push_back({p, w.provinces[static_cast<std::size_t>(p)].pos, away});
        marks.state[static_cast<std::size_t>(p)] = away ? 2 : 1;
    }
    std::vector<bs::Far> theirs;
    for (std::int32_t q : other) {
        const Province& qp = w.provinces[static_cast<std::size_t>(q)];
        theirs.push_back({q, qp.pos, w.Away(q, otherCapital), qp.keys.data(), static_cast<std::int64_t>(qp.keys.size())});
    }
    bs::Least l;
    const bool ok = bs::Pairs(mine, marks, theirs, w.width, l);
    for (std::int32_t p : own) marks.state[static_cast<std::size_t>(p)] = 0;
    if (!ok) return false;
    home = bs::Finish(l.zeroHome, l.anyHome, l.home, Convert);
    all = bs::Finish(l.zeroAll, l.anyAll, l.all, Convert);
    return true;
}

}  // namespace

int main() {
    std::mt19937 rng(20261203);
    auto pick = [&](int lo, int hi) { return std::uniform_int_distribution<int>(lo, hi)(rng); };
    long pairs = 0, zeroHome = 0, zeroAll = 0, farHome = 0, holes = 0;
    for (int world = 0; world < 300; ++world) {
        World w;
        w.width = pick(0, 4) == 0 ? pick(50, 400) : pick(2000, 5632);
        w.salt = static_cast<std::uint32_t>(rng());
        const int n = pick(2, 400);
        w.provinces.resize(static_cast<std::size_t>(n) + 1);
        for (int id = 1; id <= n; ++id) {
            auto& pr = w.provinces[static_cast<std::size_t>(id)];
            pr.pos = {static_cast<std::int16_t>(pick(0, w.width - 1)), static_cast<std::int16_t>(pick(0, 2047))};
            const int degree = pick(0, 9);
            if (degree == 0 && pick(0, 1) == 0) continue;  // no set at all
            pr.keys.assign(static_cast<std::size_t>(degree * 2 + 1), 0);
            for (int k = 0; k < degree; ++k) Insert(pr.keys, pick(1, n));
            if (pick(0, 5) == 0) {  // a hole: keys behind it are no longer found
                const auto at = static_cast<std::size_t>(pick(0, static_cast<int>(pr.keys.size()) - 1));
                holes += pr.keys[at] != 0;
                pr.keys[at] = 0;
            }
        }
        bs::Marks marks;
        marks.state.assign(static_cast<std::size_t>(n) + 1, 0);
        for (int call = 0; call < 20; ++call) {
            // Lists cluster around a few seeds so that neighbours and shared ids happen.
            auto list = [&](int len) {
                std::vector<std::int32_t> v;
                const int seed = pick(1, n);
                for (int k = 0; k < len; ++k) v.push_back(pick(0, 2) == 0 ? pick(1, n) : std::clamp(seed + pick(-6, 6), 1, n));
                return v;
            };
            const auto own = list(pick(0, 40));
            const auto other = list(pick(0, 40));
            const std::int32_t ownCapital = pick(0, 3) == 0 ? 0 : pick(1, n);
            const std::int32_t otherCapital = pick(0, 3) == 0 ? 0 : pick(1, n);
            std::uint16_t gh, ga, mh, ma;
            Game(w, own, ownCapital, other, otherCapital, gh, ga);
            const bool ok = Module(w, own, ownCapital, other, otherCapital, marks, mh, ma);
            assert(ok);
            assert(gh == mh && ga == ma);
            pairs += static_cast<long>(own.size() * other.size());
            zeroHome += gh == 0;
            zeroAll += ga == 0;
            farHome += gh == bs::kFar;
        }
        for (auto s : marks.state) assert(s == 0);
    }
    // A full set without an id of the own list: the game's probe would not end, so the module leaves it.
    {
        World w;
        w.width = 100;
        w.provinces.resize(4);
        w.provinces[1].keys = {2, 3};
        bs::Marks marks;
        marks.state.assign(4, 0);
        std::uint16_t h, a;
        assert(!Module(w, {1}, 0, {1}, 0, marks, h, a));
        assert(Module(w, {2}, 0, {1}, 0, marks, h, a) && h == 0 && a == 0);
    }
    // The wrap: two provinces near both edges are close.
    assert(bs::Quick({0, 0}, {5631, 0}, 5632) == 1 && bs::Quick({10, 3}, {10, 0}, 5632) == 9);
    // The conversion never falls (checked over its range on real maps).
    for (std::int32_t q = 1, last = 0; q < 40000000; q += 1 + q / 4096) {
        const std::int32_t c = Convert(q);
        assert(c >= last);
        last = c;
    }
    std::printf("border_scan ok (%ld pairs in 6000 calls; %ld home results 0, %ld all results 0, %ld home results 64000; "
                "%ld holes punched)\n",
                pairs, zeroHome, zeroAll, farHome, holes);
    return 0;
}
