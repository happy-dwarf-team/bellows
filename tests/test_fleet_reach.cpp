// fleet_reach: the list from the snapshot against the game's loop (0x780770) written out as the game runs it: raw
// 16-byte fleet cache entries, the map's records with their sea indices, a distance table, provinces with and
// without a sea index, ranges at and around the distances (zero and negative included), and a short room (the
// list then gives its full count and the first tags, as the game's body would write them before growing the vector).
#include "modules/fleet_reach_core.hpp"

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <random>
#include <vector>

namespace {

namespace fr = sb::fr;

constexpr std::size_t kRecord = 0x230, kSea = 0x1B0;

struct World {
    std::vector<unsigned char> records;  // the map's records, kRecord bytes each
    std::vector<unsigned char> cache;    // the fleet cache, 16-byte entries
    std::vector<std::int32_t> distances;
    std::int32_t width = 0;

    std::int32_t Sea(std::uint32_t id) const {
        std::int32_t v;
        std::memcpy(&v, records.data() + id * kRecord + kSea, 4);
        return v;
    }
};

// The game's body, step by step: for each entry the fleet's sea index, then the province's, then the distance.
std::vector<std::uint64_t> GameList(const World& w, std::uint32_t province) {
    std::vector<std::uint64_t> out;
    for (std::size_t at = 0; at < w.cache.size(); at += 16) {
        std::uint32_t pid;
        std::int32_t range;
        std::uint64_t tag;
        std::memcpy(&pid, &w.cache[at], 4);
        std::memcpy(&range, &w.cache[at + 4], 4);
        std::memcpy(&tag, &w.cache[at + 8], 8);
        std::int32_t d = 0;
        const std::int32_t fleetSea = w.Sea(pid);
        if (fleetSea >= 0) {
            const std::int32_t provSea = w.Sea(province);
            if (provSea >= 0) d = w.distances[static_cast<std::size_t>(provSea * w.width + fleetSea)];
        }
        if (d < range) out.push_back(tag);
    }
    return out;
}

struct Snap {
    std::vector<fr::Fleet> fleets;
    std::vector<std::uint64_t> zero;
    fr::Snapshot s;
};

// The module's snapshot, as fleet_reach.cpp takes it.
Snap Take(const World& w) {
    Snap out;
    for (std::size_t at = 0; at < w.cache.size(); at += 16) {
        fr::Fleet f;
        std::uint32_t pid;
        std::memcpy(&pid, &w.cache[at], 4);
        f.sea = w.Sea(pid);
        std::memcpy(&f.range, &w.cache[at + 4], 4);
        std::memcpy(&f.tag, &w.cache[at + 8], 8);
        out.fleets.push_back(f);
        if (0 < f.range) out.zero.push_back(f.tag);
    }
    out.s.fleets = out.fleets.data();
    out.s.count = out.fleets.size();
    out.s.zero = out.zero.data();
    out.s.zeroCount = out.zero.size();
    out.s.distances = w.distances.data();
    out.s.width = w.width;
    return out;
}

}  // namespace

int main() {
    // Distance: 0 unless both indices are >= 0.
    const std::int32_t table[6] = {1, 2, 3, 4, 5, 6};
    assert(fr::Distance(table, 3, 1, 2) == 6 && fr::Distance(table, 3, 0, 0) == 1);
    assert(fr::Distance(table, 3, -1, 2) == 0 && fr::Distance(table, 3, 1, -1) == 0);

    std::mt19937 rng(0x780770);
    std::size_t provinces = 0, tags = 0, inland = 0, short_room = 0;
    for (int round = 0; round < 400; ++round) {
        World w;
        const std::uint32_t nProv = 50 + rng() % 400;
        w.width = static_cast<std::int32_t>(10 + rng() % 120);
        w.records.assign(nProv * kRecord, 0);
        for (std::uint32_t id = 0; id < nProv; ++id) {
            const std::int32_t sea = rng() % 3 == 0 ? -1 - static_cast<std::int32_t>(rng() % 3) : static_cast<std::int32_t>(rng() % w.width);
            std::memcpy(&w.records[id * kRecord + kSea], &sea, 4);
        }
        w.distances.resize(static_cast<std::size_t>(w.width) * w.width);
        for (auto& d : w.distances) d = static_cast<std::int32_t>(rng() % 40) - 2;
        const std::uint32_t nFleets = rng() % 6 == 0 ? 0 : rng() % 200;
        w.cache.assign(nFleets * 16, 0);
        for (std::uint32_t i = 0; i < nFleets; ++i) {
            const std::uint32_t pid = rng() % nProv;
            const std::int32_t range = static_cast<std::int32_t>(rng() % 44) - 4;
            const std::uint64_t tag = (static_cast<std::uint64_t>(rng()) << 32) | rng();
            std::memcpy(&w.cache[i * 16], &pid, 4);
            std::memcpy(&w.cache[i * 16 + 4], &range, 4);
            std::memcpy(&w.cache[i * 16 + 8], &tag, 8);
        }
        const Snap snap = Take(w);
        std::vector<std::uint64_t> out(nFleets + 1);
        for (std::uint32_t id = 0; id < nProv; ++id) {
            const std::vector<std::uint64_t> want = GameList(w, id);
            const std::int32_t sea = w.Sea(id);
            if (sea < 0) ++inland;
            // Enough room: the same tags in the same order.
            std::fill(out.begin(), out.end(), 0);
            const std::size_t n = fr::Reach(snap.s, sea, out.data(), out.size());
            assert(n == want.size());
            assert(n == 0 || std::memcmp(out.data(), want.data(), n * 8) == 0);
            // A short room: the full count, the first tags, nothing written past the room.
            const std::size_t room = want.empty() ? 0 : rng() % want.size();
            std::vector<std::uint64_t> small(room + 1, 0xDEADBEEFull);
            const std::size_t m = fr::Reach(snap.s, sea, small.data(), room);
            assert(m == want.size());
            assert(room == 0 || std::memcmp(small.data(), want.data(), room * 8) == 0);
            assert(small[room] == 0xDEADBEEFull);
            if (room < want.size()) ++short_room;
            ++provinces;
            tags += n;
        }
    }
    std::printf("fleet_reach ok (%zu provinces, %zu without a sea index, %zu tags, %zu short rooms)\n", provinces, inland,
                tags, short_room);
    return 0;
}
