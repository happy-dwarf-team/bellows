// favors_scan: one country's monthly favor update the module's way (the live countries listed once, the country's
// wars and rivals as bit tables) against the game's loop written out step by step from the decompiled 0x2F99E0, on
// random worlds: dead and special countries, ids shared by two countries, war entries outside the id range, gains
// that wrap in 32 bits, favors next to both clamps. After every month both worlds' favors must be the same.
#include "modules/favors_scan_core.hpp"

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <random>
#include <vector>

namespace {

namespace fav = sb::fav;

struct Country {
    std::uint64_t tag = 0;  // id in bits 32..47, type in 48..55, valid in 56..63
    std::int32_t owned = 0;
    std::vector<std::int32_t> wars;    // the first int of each 16-byte entry
    std::vector<std::uint64_t> rivals; // each rival's tag
    std::vector<std::int32_t> gains;   // per id
    std::vector<std::int32_t> favors;  // the status rows' favors, per id
};

constexpr std::int32_t kIdSpace = 300;

std::uint64_t Tag(std::int32_t id, std::uint8_t type, bool valid) {
    return (std::uint64_t{valid ? 1u : 0u} << 56) | (std::uint64_t{type} << 48) |
           (std::uint64_t{static_cast<std::uint16_t>(id)} << 32) | 0x544147u;
}

// The game's 0x2F99E0 for `self`, as decompiled (favors available).
void Game(std::vector<Country>& all, std::size_t selfIndex, const fav::Specials& sp) {
    Country& self = all[selfIndex];
    if (static_cast<std::uint8_t>(self.tag >> 56) == 0 || static_cast<std::uint8_t>(self.tag >> 48) == 7) return;
    const std::int32_t selfIdInt = static_cast<std::int16_t>(self.tag >> 32);
    if (selfIdInt == sp.rebels || selfIdInt == sp.pirates || selfIdInt == sp.natives || self.owned == 0) return;
    for (std::size_t k = 0; k < all.size(); ++k) {
        Country& other = all[k];
        const std::uint64_t tag = other.tag;
        if (static_cast<std::uint8_t>(tag >> 56) == 0 || static_cast<std::uint8_t>(tag >> 48) == 7) continue;
        const auto otherId16 = static_cast<std::int16_t>(tag >> 32);
        const std::int32_t otherId = otherId16;
        if (otherId == sp.rebels || otherId == sp.pirates || otherId == sp.natives || other.owned == 0) continue;
        const auto selfId16 = static_cast<std::int16_t>(self.tag >> 32);
        const auto row = static_cast<std::size_t>(static_cast<std::uint32_t>(static_cast<std::int32_t>(selfId16)));
        bool zero = false;
        if (k == selfIndex) {
            zero = true;
        } else {
            if (otherId16 != selfId16) {
                for (std::int32_t w : self.wars)
                    if (w == otherId) { zero = true; break; }
                if (!zero && (otherId16 == sp.rebels || otherId16 == sp.pirates || otherId16 == sp.natives ||
                              selfIdInt == sp.rebels || selfIdInt == sp.pirates || selfIdInt == sp.natives))
                    zero = true;
            }
            if (!zero)
                for (std::uint64_t r : self.rivals)
                    if (static_cast<std::int16_t>(r >> 32) == otherId16) { zero = true; break; }
        }
        if (zero) {
            other.favors[row] = 0;
        } else {
            const std::int32_t gain = self.gains[static_cast<std::size_t>(otherId)];
            std::int32_t v = static_cast<std::int32_t>(static_cast<std::uint32_t>(other.favors[row]) + static_cast<std::uint32_t>(gain));
            other.favors[row] = v;
            if (v < 0) other.favors[row] = 0;
            else if (v > 100000) other.favors[row] = 100000;
        }
    }
}

struct Listed {
    std::size_t index;
    std::int32_t id;
};

// The module: the list taken once per loop, then each country's walk over it.
void Module(std::vector<Country>& all, const std::vector<Listed>& listed, std::size_t selfIndex, const fav::Specials& sp,
            fav::Bits& wars, fav::Bits& rivals) {
    Country& self = all[selfIndex];
    if (!fav::Live(self.tag, self.owned, sp)) return;
    const std::int32_t selfId = fav::Id(self.tag);
    const auto row = static_cast<std::size_t>(static_cast<std::uint32_t>(selfId));
    for (std::int32_t w : self.wars) wars.Set(w);
    for (std::uint64_t r : self.rivals) rivals.Set(fav::Id(r));
    for (const Listed& o : listed) {
        Country& other = all[o.index];
        std::int32_t& favor = other.favors[row];
        favor = fav::Zeroed(o.index == selfIndex, o.id, selfId, wars, rivals, sp)
                    ? 0
                    : fav::Added(favor, self.gains[static_cast<std::size_t>(o.id)]);
    }
    for (std::int32_t w : self.wars) wars.Clear(w);
    for (std::uint64_t r : self.rivals) rivals.Clear(fav::Id(r));
}

}  // namespace

int main() {
    std::mt19937 rng(3122026);
    auto pick = [&](int lo, int hi) { return std::uniform_int_distribution<int>(lo, hi)(rng); };
    fav::Bits wars, rivals;
    long rows = 0, zeroed = 0, clampedHigh = 0, worlds = 0;
    for (int world = 0; world < 400; ++world, ++worlds) {
        fav::Specials sp{pick(0, 5), pick(6, 10), pick(11, 15)};
        std::vector<Country> all(static_cast<std::size_t>(pick(1, 120)));
        for (auto& c : all) {
            const int kind = pick(0, 19);
            std::int32_t id = pick(0, kIdSpace - 1);
            if (kind == 0) id = sp.rebels;
            if (kind == 1) id = sp.natives;
            c.tag = Tag(id, static_cast<std::uint8_t>(kind == 2 ? 7 : pick(0, 6)), kind != 3);
            c.owned = kind == 4 ? 0 : pick(1, 50);
            for (int w = pick(0, 12); w > 0; --w) c.wars.push_back(pick(0, 9) == 0 ? pick(-5, 9000) : pick(0, kIdSpace - 1));
            for (int r = pick(0, 3); r > 0; --r) c.rivals.push_back(Tag(pick(0, 9) == 0 ? pick(-3, 400) : pick(0, kIdSpace - 1), 0, true));
            c.gains.resize(kIdSpace);
            for (auto& g : c.gains) {
                const int k = pick(0, 19);
                g = k == 0 ? INT32_MAX - pick(0, 1000) : k == 1 ? INT32_MIN + pick(0, 1000) : pick(-3000, 3000);
            }
            c.favors.resize(kIdSpace);
            for (auto& f : c.favors) f = pick(0, 3) == 0 ? 100000 - pick(0, 2000) : pick(0, 100000);
        }
        std::vector<Country> mine = all;
        for (int month = 0; month < 6; ++month) {
            std::vector<Listed> listed;
            for (std::size_t i = 0; i < mine.size(); ++i)
                if (fav::Live(mine[i].tag, mine[i].owned, sp)) listed.push_back({i, fav::Id(mine[i].tag)});
            for (std::size_t s = 0; s < all.size(); ++s) {
                Game(all, s, sp);
                Module(mine, listed, s, sp, wars, rivals);
            }
            for (std::size_t i = 0; i < all.size(); ++i) {
                for (std::size_t r = 0; r < kIdSpace; ++r) {
                    assert(all[i].favors[r] == mine[i].favors[r]);
                    ++rows;
                    const std::int32_t v = all[i].favors[r];
                    zeroed += v == 0;
                    clampedHigh += v == 100000;
                }
            }
            // Between months: some countries die, come alive or change their lists.
            for (std::size_t i = 0; i < all.size(); ++i) {
                if (pick(0, 9) == 0) all[i].owned = all[i].owned == 0 ? pick(1, 9) : 0;
                if (pick(0, 9) == 0) all[i].wars.push_back(pick(0, kIdSpace - 1));
                if (pick(0, 9) == 0 && !all[i].rivals.empty()) all[i].rivals.pop_back();
                mine[i].owned = all[i].owned;
                mine[i].wars = all[i].wars;
                mine[i].rivals = all[i].rivals;
            }
        }
    }
    // The add's edges on their own.
    assert(fav::Added(99990, 20) == 100000 && fav::Added(5, -6) == 0 && fav::Added(100000, 0) == 100000);
    assert(fav::Added(1, INT32_MAX) == 0);  // wraps negative in 32 bits: the game writes 0
    // The bit tables: ids outside 0..kIds-1 are never marked (the game's linear scan finds them, but no listed
    // country has such an id: a loop with one is left to the game).
    for (std::int32_t id : {0, 63, 64, fav::kIds - 1}) {
        fav::Bits b;
        b.Set(id);
        assert(b.Has(id));
        assert(!b.Has(id == 0 ? 1 : id - 1));
        b.Clear(id);
        assert(!b.Has(id));
    }
    {
        fav::Bits b;
        b.Set(-1);
        b.Set(fav::kIds);
        assert(!b.Has(-1) && !b.Has(fav::kIds));
        for (const auto w : b.words) assert(w == 0);
    }
    // After every walk both tables are empty again.
    for (const auto w : wars.words) assert(w == 0);
    for (const auto w : rivals.words) assert(w == 0);
    std::printf("favors_scan ok (%ld worlds, %ld favor rows compared after each month, %ld at 0, %ld at the cap)\n", worlds,
                rows, zeroed, clampedHigh);
    return 0;
}
