// naval_bases_core.hpp: the score table against the game's float steps run natively (the same SSE instructions,
// with MXCSR's precision flag), RunLoop against the loop written out with those float steps on random province
// lists at the game's offsets, its refusals, and, with BELLOWS_NAVAL_BASES_CORPUS, against the game's own
// results: a corpus the lab writes by running the block 0x2E4309..0x2E43DE under a CPU emulator
// (eu4-engine-lab scripts/naval_bases_loop_corpus.py --out). Without the variable (CI) that part is skipped.
#include "../src/modules/naval_bases_core.hpp"

#include <immintrin.h>

#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <random>
#include <sstream>
#include <string>
#include <vector>

using namespace sb::naval;

namespace {

// The block's float tail (0x2E4377..0x2E43BE): cvtdq2pd, sqrtpd, cvtsd2ss, mulss, addss, cvttss2si, / 1000.
std::int32_t GameDistance(std::int32_t d2) {
    const __m128d x = _mm_cvtepi32_pd(_mm_cvtsi32_si128(d2));
    const __m128d root = _mm_sqrt_pd(x);
    __m128 f = _mm_cvtsd_ss(_mm_setzero_ps(), root);
    f = _mm_mul_ss(f, _mm_castsi128_ps(_mm_cvtsi32_si128(static_cast<int>(kXmm6))));
    f = _mm_add_ss(f, _mm_castsi128_ps(_mm_cvtsi32_si128(static_cast<int>(kXmm7))));
    return _mm_cvttss_si32(f) / 1000;
}

std::uint32_t GameScore(std::int32_t d2) {
    const std::int32_t d = GameDistance(d2);
    return d < 100 ? static_cast<std::uint32_t>(100 - d) : 0;
}

void TestTail() {
    for (std::int32_t d2 = 0; d2 < (1 << 20); ++d2) {
        const std::uint32_t want = d2 < kNear ? kScore[static_cast<std::size_t>(d2)] : 0;
        if (GameScore(d2) != want) {
            std::fprintf(stderr, "d2 %d: float steps %u, table %u\n", d2, GameScore(d2), want);
            assert(false);
        }
    }
    std::mt19937 rng(7);
    for (int i = 0; i < 1000000; ++i) {
        const auto d2 = static_cast<std::int32_t>(rng() & 0x7FFFFFFF);
        assert(GameScore(d2) == 0 || d2 < kNear);
    }
    assert(GameScore(0x7FFFFFFF) == 0);
    // The precision flag: every pass of the tail sets it, also for d2 = 0 (cvttss2si of 0.5).
    for (const std::int32_t d2 : {0, 1, 4, 9999, 10000, 123456789}) {
        const unsigned saved = _mm_getcsr();
        _mm_setcsr(saved & ~0x3Fu);
        volatile std::int32_t sink = GameDistance(d2);
        (void)sink;
        const unsigned flags = _mm_getcsr() & 0x3Fu;
        _mm_setcsr(saved);
        assert(flags == kMxcsrPrecision);
    }
    std::printf("tail: table = the float steps for every d2 < 2^20, 1,000,000 draws above\n");
}

void TestQuickDistance() {
    // dx the short way round past half the width, int16 wrapping, int32 wrapping of the sum.
    assert(QuickDistanceFlat(0x00000000, 0x00000000, 5632) == 0);
    assert(QuickDistanceFlat(0x00020003, 0x00000000, 5632) == 4 + 9);
    assert(QuickDistanceFlat(0x00000000 | 5600, 0x00000000 | 10, 5632) == 42 * 42);  // 5590 > 2816: 5632 - 5590
    assert(QuickDistanceFlat(10, 5600, 5632) == 42 * 42);
    assert(QuickDistanceFlat(10, 2826, 5632) == 2816 * 2816);  // exactly half: not wrapped
    assert(QuickDistanceFlat(10, 2827, 5632) == 2815 * 2815);
    assert(QuickDistanceFlat(0x80000000u, 0, 0) == (1 << 30));  // dy = -32768
    // dx = dy = -32768: 2^31 wraps to INT32_MIN, which RunLoop leaves to the game.
    assert(QuickDistanceFlat(0x80008000u, 0, 0) == static_cast<std::int32_t>(0x80000000u));
    assert(QuickDistanceFlat(0x80008000u, 0, -7) == static_cast<std::int32_t>(0x80000000u));
}

struct World {
    std::vector<unsigned char> map = std::vector<unsigned char>(0x700);
    std::vector<unsigned char> pixels;

    World(std::size_t ids, std::int32_t width) : pixels(ids * kPixelStride + 8) {
        const unsigned char* base = pixels.data();
        std::memcpy(map.data() + kMapPixels, &base, sizeof base);
        std::memcpy(map.data() + kMapWidth, &width, sizeof width);
    }
    void Set(std::int16_t id, std::uint32_t pixel) {
        std::memcpy(pixels.data() + static_cast<std::size_t>(id) * kPixelStride + kPixelAt, &pixel, sizeof pixel);
    }
};

// The loop as the game runs it, with the float steps.
bool Reference(const World& w, std::int32_t p, const std::vector<std::int32_t>& ids, std::uint64_t& r14) {
    std::int32_t width;
    std::memcpy(&width, w.map.data() + kMapWidth, sizeof width);
    bool added = false;
    std::uint32_t acc = static_cast<std::uint32_t>(r14);
    for (const std::int32_t q : ids) {
        std::uint32_t add = 100;
        if (q != p) {
            if (static_cast<std::int16_t>(q) < 0 || static_cast<std::int16_t>(p) < 0) return false;
            const std::int32_t d2 = QuickDistanceFlat(PixelOf(w.pixels.data(), static_cast<std::int16_t>(p)),
                                                      PixelOf(w.pixels.data(), static_cast<std::int16_t>(q)), width);
            if (d2 < 0) return false;
            add = GameScore(d2);
            if (add == 0) continue;
        }
        acc += add;
        added = true;
    }
    if (added) r14 = acc;
    return true;
}

void TestRandom() {
    std::mt19937 rng(2026);
    std::size_t cases = 0, refused = 0;
    for (int round = 0; round < 3000; ++round) {
        const std::int32_t width = std::uniform_int_distribution<int>(0, 3)(rng) == 0 ? 3001 : 5632;
        World w(4096, width);
        std::vector<std::int16_t> pool;
        for (int i = 0; i < 40; ++i) pool.push_back(static_cast<std::int16_t>(rng() % 4096));
        const std::uint32_t centre = (rng() % 5632) | ((rng() % 2048) << 16);
        for (const std::int16_t id : pool) {
            const auto x = static_cast<std::uint16_t>((centre & 0xFFFF) + rng() % 241 - 120);
            const auto y = static_cast<std::uint16_t>((centre >> 16) + rng() % 241 - 120);
            w.Set(id, x | (static_cast<std::uint32_t>(y) << 16));
        }
        const std::int32_t p = pool[rng() % pool.size()] + (rng() % 8 == 0 ? 0x10000 : 0);
        std::vector<std::int32_t> ids(1 + rng() % 120);
        for (auto& q : ids) q = rng() % 5 == 0 ? p : pool[rng() % pool.size()];
        if (rng() % 50 == 0) ids[0] = -5;  // negative int16: the game's
        std::uint64_t want = (static_cast<std::uint64_t>(rng()) << 32) | rng();
        const std::uint64_t r14 = want;
        LoopResult r;
        const bool ok = RunLoop(w.map.data(), p, ids.data(), ids.data() + ids.size(), r);
        const bool refOk = Reference(w, p, ids, want);
        assert(ok == refOk);
        ++cases;
        if (!ok) {
            ++refused;
            continue;
        }
        assert(R14After(r14, r) == want);
    }
    std::printf("random: %zu lists, %zu left to the game, 0 differences\n", cases, refused);
}

void TestCorpus(const char* path) {
    std::ifstream in(path);
    assert(in);
    World w(0x8000, 0);
    std::size_t cases = 0, refused = 0;
    std::string line;
    while (std::getline(in, line)) {
        if (line.empty() || line[0] != 'C') continue;
        std::istringstream s(line.substr(2));
        std::uint32_t width, p, n;
        std::uint64_t r14;
        s >> std::hex >> width >> p >> r14 >> std::dec >> n >> std::hex;  // the count is decimal
        std::memcpy(w.map.data() + kMapWidth, &width, sizeof width);
        std::vector<std::int32_t> ids;
        for (std::uint32_t i = 0; i < n; ++i) {
            std::string item;
            s >> item;
            const auto colon = item.find(':');
            const auto q = static_cast<std::uint32_t>(std::stoul(item.substr(0, colon), nullptr, 16));
            const auto pixel = static_cast<std::uint32_t>(std::stoul(item.substr(colon + 1), nullptr, 16));
            ids.push_back(static_cast<std::int32_t>(q));
            w.Set(static_cast<std::int16_t>(q), pixel);
        }
        std::uint32_t pixelP;
        std::string eq, result;
        s >> pixelP >> eq >> result;
        w.Set(static_cast<std::int16_t>(p), pixelP);
        LoopResult r;
        const bool ok = RunLoop(w.map.data(), static_cast<std::int32_t>(p), ids.data(), ids.data() + ids.size(), r);
        ++cases;
        if (result == "-") {
            assert(!ok);
            ++refused;
            continue;
        }
        assert(ok);
        std::uint64_t gameR14 = std::stoull(result, nullptr, 16);
        std::uint32_t s20, s30, s34;
        int pe;
        s >> s20 >> s30 >> s34 >> pe;
        if (R14After(r14, r) != gameR14) {
            std::fprintf(stderr, "difference: %s\n", line.c_str());
            assert(false);
        }
        assert((pe != 0) == r.measured);
        if (r.measured) assert(s20 == r.pixelP && s30 == r.pixelP && s34 == r.pixelQ);
    }
    std::printf("corpus: %zu cases, %zu left to the game, 0 differences\n", cases, refused);
}

}  // namespace

int main() {
    TestTail();
    TestQuickDistance();
    TestRandom();
    if (const char* corpus = std::getenv("BELLOWS_NAVAL_BASES_CORPUS")) {
        try {
            TestCorpus(corpus);
        } catch (const std::exception& e) {
            std::fprintf(stderr, "corpus: %s\n", e.what());
            return 1;
        }
    }
    else std::printf("corpus: skipped (BELLOWS_NAVAL_BASES_CORPUS not set)\n");
    return 0;
}
