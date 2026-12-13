// modifier_reset_once: which second reset of a country's modifier object can be left out, and the check that
// compares the object with its state after the first reset. No game code here; modifier_reset_once.cpp wires it to
// the three call sites.
//
// 0x327DC0, a country's modifier recalculation, resets the object at country + 0x28C8 (destructor 0x93AE10, then
// constructor 0x939EF0) and later calls 0x93D130 (its only caller), which starts by resetting the same object again
// before it adds every contribution. In between run only the country's faction update 0x37B300, the advisors'
// modifier function 0x1ABA90 and the emperor's princes modifier 0x7055A0. None of them, nor anything they call
// directly, addresses the object or calls its class's functions, except one path: 0x37B300 calls 0x327DC0 again for
// the same country when its leading faction changes, and that nested recalculation resets and fills the object.
//
// So the second reset gives the same object as the first unless another reset ran on this thread in between. The
// tracker remembers, per thread, the object the last first reset left; the next second reset may be left out only
// for that object, and it consumes the mark. A nested recalculation consumes the mark with its own second reset,
// so the outer one runs the game's reset.
//
// The first reset can go too when the object already is what the constructor leaves. 0x327DC0 resets the object
// before it looks at the country, and leaves at once for one that no longer exists, so such a country's object is
// reset over and over without anything in between. Fresh proves it from the object itself: its own fields and all of
// its 109 sub-objects compare equal, as the game reads them, with an object the constructor built (the pattern), and
// its value array with the pattern's (modifier_reset_in_place_core.hpp has the layout and the comparison).
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

#include "modifier_reset_in_place_core.hpp"

namespace sb::reset_once {

constexpr std::size_t kObjectBytes = 0x6DF8;    // the object the constructor builds
constexpr std::size_t kValuesPointer = 0x60;    // the object's value array: one 8-byte entry per modifier kind
constexpr std::size_t kValuesBytes = 0x287 * 8;  // as many as the constructor allocates

struct Tracker {
    const void* fresh = nullptr;  // the object the last first reset on this thread left
    bool skipConstruct = false;   // the destructor of the second reset was left out: leave the constructor out too
};

inline void FirstResetDone(Tracker& tracker, const void* object) noexcept {
    tracker.fresh = object;
}

// At the second reset's destructor call: true when the object is the one the last first reset on this thread
// left, with no other second reset since. The mark is consumed either way.
inline bool Claim(Tracker& tracker, const void* object) noexcept {
    const bool fresh = tracker.fresh == object;
    tracker.fresh = nullptr;
    return fresh;
}

// Whether the object of `country` is as the constructor leaves it. `pattern` is an object the constructor built, for
// any country; nothing else uses it, so its parent field is set here. The state (0 once built, 2 once the
// contributions are in) answers for nearly every living country.
inline bool Fresh(const void* object, const void* country, void* pattern) noexcept {
    const auto* o = static_cast<const std::uint8_t*>(object);
    if (reset_in_place::U32(o + reset_in_place::kState) != 0) return false;
    if (reset_in_place::Ptr(o + reset_in_place::kParent) != country) return false;
    std::memcpy(static_cast<std::uint8_t*>(pattern) + reset_in_place::kParent, &country, sizeof country);
    return reset_in_place::Compare(object, pattern).Same();
}

// The check: the object's bytes and its value array right after the first reset, compared at the second.
struct Snapshot {
    const void* object = nullptr;
    std::vector<std::uint8_t> bytes;
    std::vector<std::uint8_t> values;
    const void* valuesAt = nullptr;

    void Take(const void* obj) {
        object = obj;
        const auto* p = static_cast<const std::uint8_t*>(obj);
        bytes.assign(p, p + kObjectBytes);
        std::memcpy(&valuesAt, p + kValuesPointer, sizeof(valuesAt));
        if (valuesAt != nullptr) {
            const auto* v = static_cast<const std::uint8_t*>(valuesAt);
            values.assign(v, v + kValuesBytes);
        } else {
            values.clear();
        }
    }

    // Same object, same bytes (the value array's pointer included), same value array.
    bool Same(const void* obj) const {
        if (obj != object || bytes.size() != kObjectBytes) return false;
        if (std::memcmp(obj, bytes.data(), kObjectBytes) != 0) return false;
        if (valuesAt == nullptr) return true;
        return std::memcmp(valuesAt, values.data(), values.size()) == 0;
    }
};

}  // namespace sb::reset_once
