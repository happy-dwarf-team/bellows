// The distance loop of the AI's naval-base rating (0x2E3E10, the block 0x2E4309..0x2E43DE), written out with
// integers.
//
// For one candidate province P (the int at [r15 + 0x20]) the block walks an int list of provinces Q (rdi..rbp)
// and adds a closeness score to r14d: 100 when Q == P, otherwise, for a map of type 0 (byte map + 0x31),
//   d2 = 0x88A390(pixel P, pixel Q, width, ...)   dy^2 + dx^2 of the int16 differences, dx the short way round
//   v  = cvttss2si(float(sqrt(double(d2))) * 1000.0f + 0.5f)      the constants in xmm6 and xmm7
//   d  = v / 1000, and 100 - d when d < 100.
// A province's pixel is the dword at (map + 0x6C0) + (int16)id * 0x230 + 0x7C, x in the low word.
//
// For 0 <= d2 < 10000 the float steps give d = isqrt(d2) exactly, and every step is monotone in d2, so d >= 100
// beyond: the score is kScore[d2] below 10000 and nothing above. The lab checked the game's own tail for every d2
// below 2^20 under a CPU emulator, and the whole block on 30,000 generated cases (eu4-engine-lab
// scripts/naval_bases_loop_corpus.py); test_naval_bases runs the same tail natively and that corpus.
//
// RunLoop answers false, and the game runs the block, for what it does not stand for: an id whose int16 is
// negative (the game would index gigabytes away) and a d2 below 0 (an int32 overflow, which takes the game to
// its CRT sqrt). The caller checks the map type, the constants and MXCSR.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace sb::naval {

constexpr std::size_t kMapWidth = 0x28;       // int32
constexpr std::size_t kMapType = 0x31;        // byte: 0 flat, the case written out here
constexpr std::size_t kMapPixels = 0x6C0;     // pointer to the provinces' records
constexpr std::size_t kPixelStride = 0x230;
constexpr std::size_t kPixelAt = 0x7C;        // dword: x low word, y high word
constexpr std::size_t kProvinceAt = 0x20;     // [r15 + 0x20]: P
constexpr std::int32_t kNear = 10000;         // d2 below which Q scores

constexpr std::uint32_t kXmm6 = 0x447A0000;   // 1000.0f
constexpr std::uint32_t kXmm7 = 0x3F000000;   // 0.5f
constexpr std::uint32_t kXmm8 = 0;            // +0.0f, the sign test
// MXCSR: round to nearest and every exception masked (bits 7..14); FTZ and DAZ do not matter (no denormal).
constexpr std::uint32_t kMxcsrModeMask = 0x7F80, kMxcsrMode = 0x1F80, kMxcsrPrecision = 0x20;

// The block's stack slots, relative to rsp at 0x2E4309.
constexpr std::size_t kSlotArg5 = 0x20;   // 0x88A390's fifth argument; it stores P's pixel over it
constexpr std::size_t kSlotPixelP = 0x30, kSlotPixelQ = 0x34;
constexpr std::size_t kSlotSavedRsi = 0xF0;  // the instruction after the block: mov rsi, [rsp + 0xF0]

inline constexpr std::array<std::uint8_t, kNear> kScore = [] {
    std::array<std::uint8_t, kNear> t{};
    std::int32_t r = 0;
    for (std::int32_t d2 = 0; d2 < kNear; ++d2) {
        while ((r + 1) * (r + 1) <= d2) ++r;
        t[static_cast<std::size_t>(d2)] = static_cast<std::uint8_t>(100 - r);
    }
    return t;
}();

// 0x88A390 for a map of type 0 (0x88A514..0x88A57A), with its int16 and int32 wrapping.
inline std::int32_t QuickDistanceFlat(std::uint32_t a, std::uint32_t b, std::int32_t width) noexcept {
    const auto dx = static_cast<std::int16_t>(static_cast<std::uint16_t>(a) - static_cast<std::uint16_t>(b));
    const auto dy = static_cast<std::int16_t>(static_cast<std::uint16_t>(a >> 16) - static_cast<std::uint16_t>(b >> 16));
    const std::int32_t ax = dx < 0 ? -static_cast<std::int32_t>(dx) : dx;  // 32768 for -32768
    const std::int32_t half = width / 2;                                    // cdq; sub; sar: toward zero
    const std::int16_t x = static_cast<std::int16_t>(static_cast<std::uint16_t>(ax)) > half
                               ? static_cast<std::int16_t>(static_cast<std::uint16_t>(width) - static_cast<std::uint16_t>(ax))
                               : dx;
    const auto sum = static_cast<std::uint32_t>(dy * dy) + static_cast<std::uint32_t>(x * x);
    return static_cast<std::int32_t>(sum);
}

inline std::uint32_t PixelOf(const unsigned char* pixels, std::int16_t id) noexcept {
    std::uint32_t value;
    std::memcpy(&value, pixels + static_cast<std::size_t>(id) * kPixelStride + kPixelAt, sizeof value);
    return value;
}

struct LoopResult {
    std::uint32_t sum = 0;      // added to r14d, wrapping
    bool added = false;         // an add ran (it zero-extends r14)
    bool measured = false;      // a Q != P ran the distance (stack slots, rbx, MXCSR's precision flag)
    std::uint32_t pixelP = 0, pixelQ = 0;  // the last pixels the block stored
    std::size_t entries = 0;
};

// The block for P over [first, last) on `map`; false where the game must run it.
inline bool RunLoop(const unsigned char* map, std::int32_t p, const std::int32_t* first, const std::int32_t* last,
                    LoopResult& out) noexcept {
    const unsigned char* pixels = nullptr;
    std::int32_t width = 0;
    for (const std::int32_t* it = first; it != last; ++it) {
        const std::int32_t q = *it;
        ++out.entries;
        if (q == p) {
            out.sum += 100;
            out.added = true;
            continue;
        }
        const auto p16 = static_cast<std::int16_t>(p), q16 = static_cast<std::int16_t>(q);
        if (p16 < 0 || q16 < 0) return false;
        if (pixels == nullptr) {
            std::memcpy(&pixels, map + kMapPixels, sizeof pixels);
            std::memcpy(&width, map + kMapWidth, sizeof width);
            out.pixelP = PixelOf(pixels, p16);
        }
        out.pixelQ = PixelOf(pixels, q16);
        out.measured = true;
        const std::int32_t d2 = QuickDistanceFlat(out.pixelP, out.pixelQ, width);
        if (d2 < 0) return false;
        if (d2 < kNear) {
            out.sum += kScore[static_cast<std::size_t>(d2)];
            out.added = true;
        }
    }
    return true;
}

// r14 as the block leaves it.
inline std::uint64_t R14After(std::uint64_t r14, const LoopResult& r) noexcept {
    return r.added ? static_cast<std::uint32_t>(static_cast<std::uint32_t>(r14) + r.sum) : r14;
}

}  // namespace sb::naval
