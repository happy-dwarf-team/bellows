// The rough travel-time estimate of the path search, 0x96C400 (GOG 0x96B630): the A* estimate between two
// provinces from their map pixels. Pure integers in the game: the squared pixel distance d (int16 differences,
// x the short way round past half the map width, int32 sum), r = Newton's integer square root of d from d / 2
// with one idiv per step (d itself for d < 2), and r * 1000 * 1000 / 3000 through two magic-number divisions.
//
// Here r is one double sqrt: for 0 <= d < 2^31 the double square root of an integer is within half an ulp, and
// sqrt(k^2 - 1) lies about 1 / (2k) below k (k <= 46341), far more than an ulp, so its truncation is floor(sqrt(d)),
// which is where Newton's loop from above stops. The tail is the same value as int32(r * 1000) / 3 (both magic
// divisions divide (r * 1000) * 1000 by 3000 toward zero). tests/test_rough_travel.cpp checks all three against
// the game's steps written out.
#pragma once

#include <emmintrin.h>

#include <cstdint>
#include <cstring>

namespace sb::rough {

constexpr std::size_t kProvinceRecord = 0x28;  // province -> its map record
constexpr std::size_t kRecordPixel = 0x7C;     // record: x (int16), y (int16)
constexpr std::size_t kMapWidth = 0x28;        // map: width (int32)

template <class T>
T At(const void* base, std::size_t offset) noexcept {
    T value;
    std::memcpy(&value, static_cast<const unsigned char*>(base) + offset, sizeof value);
    return value;
}

// d = dy^2 + dx^2 as the game computes it (int16 differences, int32 sum that may wrap).
inline std::int32_t Distance2(std::uint32_t from, std::uint32_t to, std::int32_t width) noexcept {
    auto rx = static_cast<std::uint16_t>(from - to);
    const auto ry = static_cast<std::uint16_t>((from >> 16) - (to >> 16));
    const std::int32_t half = width / 2;  // cdq; sub; sar: toward zero
    const auto w16 = static_cast<std::uint16_t>(width);
    if (static_cast<std::int16_t>(rx) < -half) rx = static_cast<std::uint16_t>(rx + w16);
    const auto dx = static_cast<std::int16_t>(static_cast<std::int16_t>(rx) <= half ? rx : static_cast<std::uint16_t>(rx - w16));
    const auto dy = static_cast<std::int32_t>(static_cast<std::int16_t>(ry));
    return static_cast<std::int32_t>(static_cast<std::uint32_t>(dy * dy) + static_cast<std::uint32_t>(dx * dx));
}

// floor(sqrt(d)) for d >= 2, d otherwise: what the game's Newton loop leaves. Sets MXCSR's precision flag when
// the root is not exact; the caller puts the flag back.
inline std::int32_t Root(std::int32_t d) noexcept {
    if (d < 2) return d;
    return _mm_cvttsd_si32(_mm_sqrt_sd(_mm_setzero_pd(), _mm_cvtsi32_sd(_mm_setzero_pd(), d)));
}

inline std::int32_t Tail(std::int32_t r) noexcept {
    return static_cast<std::int32_t>(static_cast<std::uint32_t>(r) * 1000u) / 3;
}

inline std::int32_t Estimate(std::uint32_t from, std::uint32_t to, std::int32_t width) noexcept {
    return Tail(Root(Distance2(from, to, width)));
}

}  // namespace sb::rough
