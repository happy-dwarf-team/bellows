#pragma once

// The hit path of tbb's per-thread slot lookup (0xDF320), as the game runs it (ets_lookup.cpp).
//
// The object: +0x08 the root array (newest first), +0x10 the count. An array: +0x00 the next (older) array,
// +0x08 lg, the log2 of its slot count, +0x10 the slots, 16 bytes each: a 32-bit thread id (0 = empty) and, at +8,
// the thread's element. The game hashes the thread id as id * 0x9E3779B97F4A7C15 >> (64 - lg) and probes linearly
// until an empty slot; it never empties a slot of a live array. A thread's id is in an array at most once: only that
// thread inserts it, and only after a probe of that array missed.

#include <cstddef>
#include <cstdint>

namespace sb::ets {

constexpr std::uint64_t kHashMultiplier = 0x9E3779B97F4A7C15ull;
constexpr std::size_t kRoot = 0x08;     // in the object
constexpr std::size_t kLg = 0x08;       // in an array
constexpr std::size_t kSlots = 0x10;    // in an array
constexpr std::size_t kSlotSize = 0x10;
constexpr std::size_t kSlotValue = 0x08;

template <typename T>
inline T LoadVolatile(const void* base, std::size_t offset) noexcept {
    return *reinterpret_cast<const volatile T*>(static_cast<const unsigned char*>(base) + offset);
}

// The slot of `tid` in the root array, found as the game finds it, while the root is still the array probed.
// False when the object has no root, the root lacks the id, or the root changed under the probe: the game's own
// function then decides (it also copies an id found only in an older array into the root).
inline bool RootHit(const void* ets, std::uint32_t tid, void** value) noexcept {
    const unsigned char* root = LoadVolatile<const unsigned char*>(ets, kRoot);
    if (root == nullptr) return false;
    const std::uint64_t lg = LoadVolatile<std::uint64_t>(root, kLg);
    const std::uint64_t mask = (std::uint64_t{1} << (lg & 63)) - 1;
    // x64 `shr` masks the count to 6 bits; so does this.
    std::uint64_t h = (std::uint64_t{tid} * kHashMultiplier) >> ((64 - lg) & 63);
    for (;;) {
        const unsigned char* slot = root + kSlots + kSlotSize * h;
        const std::uint32_t key = LoadVolatile<std::uint32_t>(slot, 0);
        if (key == 0) return false;
        if (key == tid) {
            if (LoadVolatile<const unsigned char*>(ets, kRoot) != root) return false;
            *value = LoadVolatile<void*>(slot, kSlotValue);
            return true;
        }
        h = (h + 1) & mask;
    }
}

}  // namespace sb::ets
