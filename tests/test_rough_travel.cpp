// rough_travel_core.hpp against the steps of 0x96C400 written out: Newton's integer square root from d / 2 with
// a division per step, for every d below 2^24, around every square up to 2^31 and the top of int32 (all d below
// 2^31 with BELLOWS_ROUGH_TRAVEL_FULL=1, minutes), in all four rounding modes for the squares' neighbours; the
// tail's two magic-number divisions; the pixel distance at the int16 and int32 edges. With
// BELLOWS_ROUGH_TRAVEL_CORPUS, against the game's own values: a corpus the lab writes by running the function
// under a CPU emulator (eu4-engine-lab scripts/rough_travel_corpus.py --out). Without the variable (CI) that part
// is skipped.
#include "../src/modules/rough_travel_core.hpp"

#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <random>
#include <sstream>
#include <string>

#ifdef _MSC_VER
#include <intrin.h>
#endif

using namespace sb::rough;

namespace {

std::int32_t Half(std::int32_t v) { return v / 2; }

// +0x7C..+0xA7: the loop runs for d > 1 and leaves the last x that did not shrink.
std::int32_t Newton(std::int32_t d) {
    if (d <= 1) return d;
    std::int32_t x = Half(d);
    for (;;) {
        const std::int32_t old = x;
        x = Half(static_cast<std::int32_t>(static_cast<std::uint32_t>(d / old) + static_cast<std::uint32_t>(old)));
        if (x >= old) return old;
    }
}

std::int64_t MulHigh(std::int64_t a, std::int64_t b) {
#ifdef _MSC_VER
    return __mulh(a, b);
#else
    return static_cast<std::int64_t>((static_cast<__int128>(a) * b) >> 64);
#endif
}

// +0xAA..+0x10B.
std::int32_t TailSteps(std::int32_t r) {
    const auto ecx = static_cast<std::int32_t>(static_cast<std::uint32_t>(r) * 1000u);
    if (static_cast<std::uint32_t>(ecx) + 0x189373u <= 0x39580Du) {
        std::int32_t edx = static_cast<std::int32_t>((static_cast<std::int64_t>(ecx) * 1000 * 0x57619F1) >> 32);
        edx >>= 6;
        return edx + static_cast<std::int32_t>(static_cast<std::uint32_t>(edx) >> 31);
    }
    const std::int64_t rcx = static_cast<std::int64_t>(ecx) * 1000;
    std::int64_t rdx = MulHigh(rcx, static_cast<std::int64_t>(0xAEC33E1F671529A5ull)) + rcx;
    rdx >>= 11;
    return static_cast<std::int32_t>(rdx + static_cast<std::int64_t>(static_cast<std::uint64_t>(rdx) >> 63));
}

void CheckRoot(std::int64_t from, std::int64_t to) {
    for (std::int64_t d = from; d < to; ++d) {
        const auto v = static_cast<std::int32_t>(d);
        if (Root(v) != Newton(v)) {
            std::fprintf(stderr, "root of %d: %d, Newton %d\n", v, Root(v), Newton(v));
            assert(false);
        }
    }
}

void TestRoot() {
    CheckRoot(INT32_MIN, INT32_MIN + 4);
    CheckRoot(-70000, 1 << 24);
    CheckRoot(0x7FF00000, 0x80000000LL);
    const unsigned saved = _mm_getcsr();
    std::size_t near = 0;
    for (unsigned mode : {0x0000u, 0x2000u, 0x4000u, 0x6000u}) {  // nearest, down, up, toward zero
        _mm_setcsr((saved & ~0x6000u) | mode);
        for (std::int64_t k = 1; k <= 46341; ++k) {
            for (std::int64_t e = -1; e <= 1; ++e) {
                const std::int64_t d = k * k + e;
                if (d > INT32_MAX) continue;
                const auto v = static_cast<std::int32_t>(d);
                assert(Root(v) == Newton(v));
                ++near;
            }
        }
    }
    _mm_setcsr(saved);
    std::mt19937 rng(2026);
    for (int i = 0; i < 2000000; ++i) {
        const auto v = static_cast<std::int32_t>(rng() & 0x7FFFFFFFu);
        assert(Root(v) == Newton(v));
    }
    std::printf("root: every d in [-70000, 2^24) and [2^31 - 2^20, 2^31), %zu around squares in 4 rounding modes, "
                "2,000,000 draws: = Newton\n", near);
    if (const char* full = std::getenv("BELLOWS_ROUGH_TRAVEL_FULL"); full != nullptr && full[0] == '1') {
        CheckRoot(0, 0x80000000LL);
        std::printf("root: every d in [0, 2^31) = Newton\n");
    }
}

void TestTail() {
    for (std::int32_t r = -100000; r <= 100000; ++r) assert(Tail(r) == TailSteps(r));
    for (std::int32_t r : {INT32_MIN, INT32_MIN + 1, INT32_MAX, INT32_MAX - 1, 2147483, 2147484, -2147483, -2147484})
        assert(Tail(r) == TailSteps(r));
    std::mt19937 rng(1130);
    for (int i = 0; i < 4000000; ++i) {
        const auto r = static_cast<std::int32_t>(rng());
        assert(Tail(r) == TailSteps(r));
    }
    std::printf("tail: every r in [-100000, 100000], int32 edges, 4,000,000 draws: = the game's divisions\n");
}

std::uint32_t Pixel(int x, int y) { return static_cast<std::uint16_t>(x) | static_cast<std::uint32_t>(static_cast<std::uint16_t>(y)) << 16; }

void TestDistance() {
    assert(Distance2(Pixel(0, 0), Pixel(3, 4), 5632) == 25);
    assert(Distance2(Pixel(5631, 0), Pixel(0, 0), 5632) == 1);   // the short way round
    assert(Distance2(Pixel(0, 0), Pixel(5631, 0), 5632) == 1);
    assert(Distance2(Pixel(2816, 0), Pixel(0, 0), 5632) == 2816 * 2816);
    assert(Distance2(Pixel(0, 0), Pixel(0x8000, 0x8000), 0) == INT32_MIN);  // both -32768: the sum wraps
    assert(Estimate(Pixel(0, 0), Pixel(0x8000, 0x8000), 0) == TailSteps(INT32_MIN));
    assert(Estimate(Pixel(10, 10), Pixel(10, 10), 5632) == 0);
    assert(Estimate(Pixel(0, 0), Pixel(1, 0), 5632) == 333);
    std::printf("distance: edges as the game computes them\n");
}

void TestCorpus(const char* path) {
    std::ifstream in(path);
    assert(in);
    std::size_t cases = 0;
    std::string line;
    while (std::getline(in, line)) {
        if (line.size() < 2 || line[0] != 'C') continue;
        std::istringstream s(line.substr(2));
        std::uint32_t width, a, b, value;
        std::string eq;
        s >> std::hex >> width >> a >> b >> eq >> value;
        assert(eq == "=");
        const std::int32_t got = Estimate(a, b, static_cast<std::int32_t>(width));
        if (static_cast<std::uint32_t>(got) != value) {
            std::fprintf(stderr, "difference: %s (got %x)\n", line.c_str(), static_cast<unsigned>(got));
            assert(false);
        }
        ++cases;
    }
    std::printf("corpus: %zu cases, 0 differences\n", cases);
}

}  // namespace

int main() {
    TestRoot();
    TestTail();
    TestDistance();
    if (const char* corpus = std::getenv("BELLOWS_ROUGH_TRAVEL_CORPUS")) {
        TestCorpus(corpus);
    } else {
        std::printf("corpus: skipped (BELLOWS_ROUGH_TRAVEL_CORPUS not set)\n");
    }
    return 0;
}
