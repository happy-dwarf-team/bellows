#pragma once
// port_table's border_distance_scan: one country's pair values of 0x2D0B30's loop, worked out with the per-pair
// work taken out of the pairs. No game code here, so the tests check it.
//
// For a country (self) and another one, 0x2D0B30 walks every pair (p, q) of self's province list P (built before
// the loop) and the other's list Q (its border provinces, its extra list, and the owned provinces of its subjects
// whose subject type has the flag). Per pair it asks:
//   - whether p is a neighbour of q: p's id in q's template set, an open-addressing table of ints with 0 for an
//     empty slot, probed from (2 * id) mod n;
//   - whether q is overseas from the other's capital (0x9FABE0), and once per p whether p is overseas from self's
//     capital;
//   - the map distance of p's and q's ids (0x88A1A0): the conversion (0x88A230) of their quick distance (0x88A390),
//     unless the pair is neighbours or the ids are equal, which give 0.
// The value of a pair is distance / 1000 as a uint16. The first result is the least value over pairs where neither
// province is overseas, the second the least over all pairs, each starting from 64000.
//
// Here the overseas tests run once per province (they read only the province, the capital and the map), the
// neighbour test runs only for the pairs that can be neighbours (an id of P that is in q's set; a probe that finds
// a key always finds it in the set, so the others are not neighbours), and the distance is converted once per
// result: the conversion is int(float(sqrt(q)) * 1000 + 0.5) for kind 0, which never falls as q grows, and so is
// distance / 1000 below 65536, so the least converted value is the conversion of the least quick distance.
#include <cstdint>
#include <vector>

namespace sb::bscan {

constexpr std::uint16_t kFar = 64000;

struct Pos {
    std::int16_t x = 0, y = 0;
};

// 0x88A390 for kind 0: x wrapped at half the map width, everything in 16 bits as the game has it.
constexpr std::int32_t Quick(Pos a, Pos b, std::int32_t width) noexcept {
    auto dx = static_cast<std::uint16_t>(a.x - b.x);
    const auto s = static_cast<std::int16_t>(dx);
    const auto ad = static_cast<std::int16_t>((s ^ (s >> 15)) - (s >> 15));
    if (width / 2 < static_cast<std::int32_t>(ad)) dx = static_cast<std::uint16_t>(static_cast<std::int16_t>(width) - ad);
    const auto dy = static_cast<std::int16_t>(a.y - b.y);
    const auto ddx = static_cast<std::int16_t>(dx);
    return static_cast<std::int32_t>(static_cast<std::uint32_t>(std::int32_t{dy} * dy) +
                                     static_cast<std::uint32_t>(std::int32_t{ddx} * ddx));
}

enum class Probe { No, Yes, Endless };

// 0x2D0B30's neighbour test: the set's probe for `key`, as the game runs it.
inline Probe Find(const std::int32_t* keys, std::int64_t slots, std::int32_t key) noexcept {
    if (slots == 0) return Probe::No;
    const auto n = static_cast<std::int32_t>(slots);
    if (n <= 0) return Probe::Endless;  // the game would index out of its table; never the case
    auto at = static_cast<std::uint64_t>(static_cast<std::int64_t>(static_cast<std::int32_t>(
                                              static_cast<std::uint32_t>(key) * 2u)) % n) & 0xFFFFFFFFu;
    if (at >= static_cast<std::uint64_t>(n)) return Probe::Endless;
    for (std::int32_t steps = 0; steps <= n; ++steps) {
        const std::int32_t k = keys[at];
        if (k == key) return Probe::Yes;
        if (k == 0) return Probe::No;
        const auto next = static_cast<std::int32_t>(at) + 1;
        at = next < n ? static_cast<std::uint64_t>(next) : 0;
    }
    return Probe::Endless;  // a full table without the key: the game would not return
}

// One province of self's list: its id, position and whether it is overseas from self's capital.
struct Near {
    std::int32_t id = 0;
    Pos pos;
    bool away = false;
};

// One province of the other country's list.
struct Far {
    std::int32_t id = 0;
    Pos pos;
    bool away = false;
    const std::int32_t* keys = nullptr;  // its template's neighbour set
    std::int64_t slots = 0;
};

// What self's list holds per province id: 0 = not in it, 1 = in it and not overseas, 2 = in it and overseas
// (one province, one capital: one answer).
struct Marks {
    std::vector<std::uint8_t> state;
    bool Has(std::int32_t id) const noexcept {
        return id >= 0 && static_cast<std::size_t>(id) < state.size() && state[static_cast<std::size_t>(id)] != 0;
    }
    bool Away(std::int32_t id) const noexcept { return state[static_cast<std::size_t>(id)] == 2; }
};

// The two least values over the pairs, in quick-distance terms until Finish.
struct Least {
    bool zeroHome = false, zeroAll = false;  // a pair worth 0 (neighbours or the same id)
    bool anyHome = false, anyAll = false;    // any pair at all
    std::int32_t home = 0, all = 0;          // the least quick distance (when any)
};

// The pairs of `near` (marked in `marks`) and `far`. False when a pair needs the game's own code: an id outside
// the marks, a probe that would not end, an id of 0 or below in self's list (the probe treats 0 as empty), or a quick
// distance below 0.
inline bool Pairs(const std::vector<Near>& mine, const Marks& marks, const std::vector<Far>& theirs, std::int32_t width,
                  Least& out) noexcept {
    Least l;
    for (const Near& p : mine)
        if (p.id <= 0 || !marks.Has(p.id)) return false;
    for (const Far& q : theirs) {
        const auto zero = [&](std::int32_t pid) {
            l.zeroAll = true;
            if (!marks.Away(pid) && !q.away) l.zeroHome = true;
        };
        if (marks.Has(q.id)) zero(q.id);
        for (std::int64_t s = 0; s < q.slots; ++s) {
            const std::int32_t k = q.keys[s];
            if (k == 0 || !marks.Has(k)) continue;
            const Probe f = Find(q.keys, q.slots, k);
            if (f == Probe::Endless) return false;
            if (f == Probe::Yes) zero(k);
        }
        // A full table: a probe for an id of self's list that is not in it would not end.
        if (q.slots > 0) {
            bool empty = false;
            for (std::int64_t s = 0; s < q.slots && !empty; ++s) empty = q.keys[s] == 0;
            if (!empty && !mine.empty()) {
                for (const Near& p : mine)
                    if (Find(q.keys, q.slots, p.id) == Probe::Endless) return false;
            }
        }
        if (l.zeroHome) break;  // both results are 0
    }
    if (!l.zeroHome) {
        for (const Near& p : mine) {
            for (const Far& q : theirs) {
                const std::int32_t d = Quick(p.pos, q.pos, width);
                if (d < 0) return false;
                if (!p.away && !q.away) {
                    if (!l.anyHome || d < l.home) l.home = d;
                    l.anyHome = true;
                }
                if (!l.anyAll || d < l.all) l.all = d;
                l.anyAll = true;
            }
        }
    }
    out = l;
    return true;
}

// A result as the game leaves it: 64000 with no pair, 0 with a pair worth 0, else the least converted value.
// `convert` is the game's conversion (0x88A230 for kind 0).
template <class Convert>
std::uint16_t Finish(bool zero, bool any, std::int32_t least, Convert&& convert) {
    if (zero) return 0;
    if (!any) return kFar;
    const auto v = static_cast<std::uint16_t>(convert(least) / 1000);
    return v < kFar ? v : kFar;
}

}  // namespace sb::bscan
