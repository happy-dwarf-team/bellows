// timed_modifier_skip: the date arithmetic of the game's prune of a province's timed modifiers (0x9F6FD0), and the
// per-province memo that skips the prune while nothing can expire. No game code here, so the tests check it.
//
// The prune walks the province's vector of timed-modifier pointers from the back and removes an entry iff the date
// is after its end date (end < today) and the end date's year is above 1: the end date (hours) less 43,800,000 in
// 32 bits, divided by 24 and then by 365, each rounding down (0x9F6FD0 +0x78..+0x105). Entries with an earlier end
// date (a permanent modifier's, for one) are never removed. The prune changes nothing else when it removes nothing.
//
// So with min = the least end date over the entries whose year is above 1 (INT32_MAX when there is none), the prune
// removes something iff min < today, and a call with today <= min can be skipped. The minimum stays a lower bound
// while entries are only removed (a removal can only raise it); an insert can lower it, so every insert invalidates
// the memo (an add counter per province, odd while an add runs; a generation for loads). The memo also keys on the
// vector's begin and end, so a vector that changed in any other way is pruned by the game again.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>

namespace sb::tms {

// The game's year of an end date: floor(floor((end + kYearBase) / 24) / 365), the addition wrapping in 32 bits.
constexpr std::uint32_t kYearBase = 0xFD63AA40u;  // -43,800,000

constexpr std::int32_t FloorDiv(std::int32_t x, std::int32_t d) noexcept {
    const std::int32_t q = x / d;
    return (x % d != 0 && x < 0) ? q - 1 : q;
}

constexpr std::int32_t Year(std::int32_t end) noexcept {
    const auto shifted = static_cast<std::int32_t>(static_cast<std::uint32_t>(end) + kYearBase);
    return FloorDiv(FloorDiv(shifted, 24), 365);
}

// The prune may remove an entry with this end date on some day (its year is above 1).
constexpr bool CanExpire(std::int32_t end) noexcept { return Year(end) > 1; }

// The prune removes an entry with this end date today.
constexpr bool Removed(std::int32_t end, std::int32_t today) noexcept { return today > end && CanExpire(end); }

constexpr std::int32_t kNone = std::numeric_limits<std::int32_t>::max();

// The least end date of the entries that can expire, over a vector of pointers to entries whose end date is the
// int32 at +endOffset; kNone when none can.
inline std::int32_t MinExpiring(const void* const* begin, const void* const* end, std::size_t endOffset) noexcept {
    std::int32_t least = kNone;
    for (const void* const* p = begin; p != end; ++p) {
        std::int32_t date;
        std::memcpy(&date, static_cast<const unsigned char*>(*p) + endOffset, sizeof date);
        if (date < least && CanExpire(date)) least = date;
    }
    return least;
}

// A province's memo: the vector it was taken from, the add count and load generation it saw, and the minimum.
struct Memo {
    const void* begin = nullptr;
    const void* end = nullptr;
    std::uint32_t adds = 0;
    std::uint32_t generation = 0;
    std::int32_t least = 0;
    bool valid = false;
};

// The memo still describes the vector: nothing was inserted since (same even add count, same generation) and the
// vector's begin and end are the ones it was taken from.
constexpr bool Fresh(const Memo& m, const void* begin, const void* end, std::uint32_t adds,
                     std::uint32_t generation) noexcept {
    return m.valid && (adds & 1u) == 0 && m.adds == adds && m.generation == generation && m.begin == begin &&
           m.end == end;
}

// The call can be skipped: the memo is fresh and nothing in it can have expired by today.
constexpr bool CanSkip(const Memo& m, const void* begin, const void* end, std::uint32_t adds,
                       std::uint32_t generation, std::int32_t today) noexcept {
    return Fresh(m, begin, end, adds, generation) && today <= m.least;
}

}  // namespace sb::tms
