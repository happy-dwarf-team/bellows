// country_flag_scan: the search of a country's flag ids (no game state; tests/test_country_flag_scan.cpp).
#pragma once

#include <emmintrin.h>

#include <cstddef>
#include <cstdint>

namespace sb::cfs {

// Vectors shorter than this are searched one id at a time, as the game does: an SSE2 compare costs more than the
// few scalar compares it would replace.
constexpr std::ptrdiff_t kVectorFrom = 8;

// True when [begin, end) holds id: the same answer as the game's loop (one 16-bit compare per entry, first to last,
// stop at the first match). From kVectorFrom entries on, 8 ids per compare; the last block overlaps the one before it
// instead of reading past end, so no byte outside [begin, end) is read.
inline bool HasId(const std::uint16_t* begin, const std::uint16_t* end, std::uint16_t id) noexcept {
    const std::ptrdiff_t n = end - begin;
    if (n < kVectorFrom) {
        for (const std::uint16_t* p = begin; p != end; ++p) {
            if (*p == id) return true;
        }
        return false;
    }
    const __m128i key = _mm_set1_epi16(static_cast<short>(id));
    const std::uint16_t* const last = end - 8;
    for (const std::uint16_t* p = begin; p < last; p += 8) {
        const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(p));
        if (_mm_movemask_epi8(_mm_cmpeq_epi16(v, key)) != 0) return true;
    }
    const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(last));
    return _mm_movemask_epi8(_mm_cmpeq_epi16(v, key)) != 0;
}

// Verify's length histogram: lengths 0..kLengthBuckets-2 each in their own bucket, longer ones (and a negative
// length, which a valid vector never has) in the last.
constexpr std::size_t kLengthBuckets = 128;
inline std::size_t LengthBucket(std::ptrdiff_t n) noexcept {
    return n >= 0 && n < static_cast<std::ptrdiff_t>(kLengthBuckets - 1) ? static_cast<std::size_t>(n)
                                                                          : kLengthBuckets - 1;
}

// The game's two vectors of a country, read as the game reads them: the flags, then the second vector.
struct Layout {
    std::size_t flagsBegin = 0;
    std::size_t flagsEnd = 0;
    std::size_t secondBegin = 0;
    std::size_t secondEnd = 0;
};

inline bool CountryHasFlag(const unsigned char* country, const Layout& l, std::uint16_t id) noexcept {
    const auto vec = [country](std::size_t at) { return *reinterpret_cast<const std::uint16_t* const*>(country + at); };
    if (HasId(vec(l.flagsBegin), vec(l.flagsEnd), id)) return true;
    return HasId(vec(l.secondBegin), vec(l.secondEnd), id);
}

}  // namespace sb::cfs
