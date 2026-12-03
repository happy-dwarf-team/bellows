// fleet_reach: the game's per-province list of fleets in reach (0x780770), from one snapshot of the fleets per call
// of its parallel loop (0x7802C0). Pure code, unit-tested against the game's loop in tests/test_fleet_reach.cpp.
//
// The game, for one province: unless its template has flag 8 (+0x28 -> +0x228), it clears the province's vector of
// country tags (+0x118..+0x120, capacity +0x128) and walks the global fleet cache (16-byte entries: a province id,
// a range at +4, a tag at +8). For each entry it takes the sea index (+0x1B0) of the fleet's province record and of
// this province's record (the map's records, +0x6C0, 0x230 bytes each); when both are >= 0 the distance is
// distances[provinceSea * width + fleetSea] (the map's +0x17C8 and +0x17C0, the index in 32 bits), otherwise 0. A tag
// whose distance is below the entry's range goes to the back of the vector.
//
// Nothing writes the fleet cache, the records' sea indices or the distance table while the loop runs (the cache is
// rebuilt before it by 0x9F3210, the table only when the map is read), so one snapshot taken on the main thread
// right before the loop serves every province of that call: the fleets' sea indices resolved once, and the tags of
// the fleets that reach a province without a sea index (distance 0 < range) listed once.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace sb::fr {

struct Fleet {
    std::int32_t sea;    // the sea index of the fleet's province, < 0 for none
    std::int32_t range;  // the entry's range
    std::uint64_t tag;   // the entry's tag
};

// The game's distance: 0 unless both sea indices are >= 0, the index computed in 32 bits.
inline std::int32_t Distance(const std::int32_t* distances, std::int32_t width, std::int32_t provinceSea,
                             std::int32_t fleetSea) noexcept {
    if (fleetSea < 0 || provinceSea < 0) return 0;
    const auto index = static_cast<std::int32_t>(static_cast<std::uint32_t>(provinceSea) * static_cast<std::uint32_t>(width) +
                                                 static_cast<std::uint32_t>(fleetSea));
    return distances[index];
}

struct Snapshot {
    const Fleet* fleets = nullptr;
    std::size_t count = 0;
    const std::uint64_t* zero = nullptr;  // the tags with 0 < range, in order: the list of a province without a sea index
    std::size_t zeroCount = 0;
    const std::int32_t* distances = nullptr;
    std::int32_t width = 0;
};

// The list of one province: writes the first `room` tags to out and returns how many there are in all.
inline std::size_t Reach(const Snapshot& s, std::int32_t provinceSea, std::uint64_t* out, std::size_t room) noexcept {
    if (provinceSea < 0) {
        const std::size_t n = s.zeroCount < room ? s.zeroCount : room;
        if (n != 0) std::memcpy(out, s.zero, n * sizeof(std::uint64_t));
        return s.zeroCount;
    }
    std::size_t n = 0;
    for (std::size_t i = 0; i < s.count; ++i) {
        const Fleet& f = s.fleets[i];
        if (Distance(s.distances, s.width, provinceSea, f.sea) < f.range) {
            if (n < room) out[n] = f.tag;
            ++n;
        }
    }
    return n;
}

}  // namespace sb::fr
