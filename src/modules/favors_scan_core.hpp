// favors_scan: the monthly favor update of one country (0x2F99E0), with the live countries listed once per parallel
// loop and the country's wars and rivals marked once per call. No game code here, so the tests check it.
//
// 0x2F99E0 (self) runs for every country in a parallel loop of the monthly update (0x77EE90, whose body only calls
// it). When favors are available and self is live, it walks every country of the game state's list (+0x1D08, count
// +0x1D14) and, for each live one (other):
//   - other == self: other's status row toward self gets favors 0;
//   - else, when other's id differs from self's and other's id is in self's war list (+0x1548, 16-byte entries whose
//     first int is the id, count +0x1554): 0; when other's or self's id is the rebels', pirates' or natives' (never,
//     both are live): 0;
//   - else, when other's id is in self's rival list (+0x2248, a linked list: the tag at +0x10, next at +0x28): 0;
//   - else self's gain toward other (+0x9980, an int per id) is added to the row's favors in 32 bits, and the sum is
//     clamped to 0..100,000.
// "Live" is the tag's valid byte (+0x27) set, its type (+0x26) not 7, its id (+0x24, 16 bits) not the rebels',
// pirates' or natives', and owned provinces (+0x1344) not 0. The row is other's status array (+0x1510) at self's id
// (entries of 0x48 bytes), favors at +0x20.
//
// Within the loop every call writes only favors fields, so which countries are live and their ids, lists and gains
// stay as they were when the loop started: one list of the live countries serves the whole loop, and self's two
// lists become two bit tables, each read once per other country.
#pragma once

#include <cstdint>

namespace sb::fav {

constexpr std::int32_t kIds = 1 << 13;  // country ids below this; a loop with another id is left to the game
constexpr std::int32_t kFavorCap = 100000;

struct Specials {
    std::int32_t rebels = -1, pirates = -1, natives = -1;
};

// The game's test of a live country from its 8-byte tag and its owned-province count.
constexpr bool Live(std::uint64_t tag, std::int32_t owned, const Specials& sp) noexcept {
    if (static_cast<std::uint8_t>(tag >> 56) == 0 || static_cast<std::uint8_t>(tag >> 48) == 7) return false;
    const std::int32_t id = static_cast<std::int16_t>(tag >> 32);
    return id != sp.rebels && id != sp.pirates && id != sp.natives && owned != 0;
}

constexpr std::int32_t Id(std::uint64_t tag) noexcept { return static_cast<std::int16_t>(tag >> 32); }

struct Bits {
    std::uint64_t words[kIds / 64] = {};
    void Set(std::int32_t id) noexcept {
        if (id >= 0 && id < kIds) words[id >> 6] |= std::uint64_t{1} << (id & 63);
    }
    bool Has(std::int32_t id) const noexcept {
        return id >= 0 && id < kIds && (words[id >> 6] >> (id & 63) & 1u) != 0;
    }
    void Clear(std::int32_t id) noexcept {
        if (id >= 0 && id < kIds) words[id >> 6] = 0;
    }
};

// What becomes of other's row toward self: true = favors 0, false = the gain is added.
// `same` is other == self (the pointer); ids are the 16-bit tag ids.
constexpr bool Zeroed(bool same, std::int32_t otherId, std::int32_t selfId, const Bits& wars, const Bits& rivals,
                      const Specials& sp) noexcept {
    if (same) return true;
    if (static_cast<std::int16_t>(otherId) != static_cast<std::int16_t>(selfId)) {
        if (wars.Has(otherId)) return true;
        if (otherId == sp.rebels || otherId == sp.pirates || otherId == sp.natives || selfId == sp.rebels ||
            selfId == sp.pirates || selfId == sp.natives)
            return true;
    }
    return rivals.Has(otherId);
}

// The game's add: 32-bit wrap, then below 0 -> 0, above the cap -> the cap.
constexpr std::int32_t Added(std::int32_t favors, std::int32_t gain) noexcept {
    const auto sum = static_cast<std::int32_t>(static_cast<std::uint32_t>(favors) + static_cast<std::uint32_t>(gain));
    if (sum < 0) return 0;
    return sum > kFavorCap ? kFavorCap : sum;
}

}  // namespace sb::fav
