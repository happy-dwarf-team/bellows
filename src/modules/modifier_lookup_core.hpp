#pragma once

// The value lookup of a modifier list, 0x8E6BD0 (part of modifier_merge; docs/design.md, "modifier_merge").
// list +0x10 marks a dense list, +0x58 holds the (id, value) int32 pairs, +0x64 the count (as in
// modifier_merge_core.hpp). The game answers a dense list's id up to 0x286 by index; every other list,
// and a dense one for a higher id, is scanned in order for the first entry with the id (0 when none has
// it; a count <= 0 scans nothing). The value then goes through the id's value object, if the definitions
// table has one, or is written to out. Province lists hold hundreds of entries, so a lookup of an id the
// province does not have reads all of them, one compare and branch per entry.
//
// ScanValue gives the same answer as the game's loop with SSE2: eight entries per step, ids compared in
// lanes 0 and 2 of four 16-byte loads; a step with a hit is walked in order, so the first entry with the
// id wins, and it reads exactly the bytes of the `count` entries. RawValue is the whole lookup without the
// value object. Plain data, no Windows calls.

#include <cstdint>
#include <emmintrin.h>

#include "modifier_merge_core.hpp"

namespace sb {

// The game's loop, written out (tests and checks).
inline std::int32_t ScanValueReference(const std::int32_t* entries, std::int32_t count, std::int32_t id) {
    for (std::int64_t i = 0; i < count; ++i)
        if (entries[2 * i] == id) return entries[2 * i + 1];
    return 0;
}

inline std::int32_t ScanValue(const std::int32_t* entries, std::int32_t count, std::int32_t id) {
    std::int64_t i = 0;
    const std::int64_t n = count;
    if (n >= 8) {
        const __m128i key = _mm_set1_epi32(id);
        for (; i + 8 <= n; i += 8) {
            const auto* p = reinterpret_cast<const __m128i*>(entries + 2 * i);
            const __m128i a = _mm_cmpeq_epi32(_mm_loadu_si128(p), key);
            const __m128i b = _mm_cmpeq_epi32(_mm_loadu_si128(p + 1), key);
            const __m128i c = _mm_cmpeq_epi32(_mm_loadu_si128(p + 2), key);
            const __m128i d = _mm_cmpeq_epi32(_mm_loadu_si128(p + 3), key);
            const __m128i any = _mm_or_si128(_mm_or_si128(a, b), _mm_or_si128(c, d));
            if (_mm_movemask_ps(_mm_castsi128_ps(any)) & 0x5) {  // an id lane, not a value lane, matched
                for (std::int64_t j = i;; ++j)
                    if (entries[2 * j] == id) return entries[2 * j + 1];
            }
        }
    }
    for (; i < n; ++i)
        if (entries[2 * i] == id) return entries[2 * i + 1];
    return 0;
}

// The value 0x8E6BD0 hands to the value object or writes, for an id >= 0 (a negative id reads outside
// the table in the game; the hook leaves it to the game's function).
inline std::int32_t RawValue(bool dense, const std::int32_t* entries, std::int32_t count, std::int32_t id) {
    if (dense && id <= kModStaticEnd) return entries[2 * static_cast<std::int64_t>(id) + 1];
    return ScanValue(entries, count, id);
}

inline std::int32_t RawValueReference(bool dense, const std::int32_t* entries, std::int32_t count, std::int32_t id) {
    if (dense && id <= kModStaticEnd) return entries[2 * static_cast<std::int64_t>(id) + 1];
    return ScanValueReference(entries, count, id);
}

}  // namespace sb
