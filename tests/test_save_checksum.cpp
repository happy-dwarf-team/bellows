// save_checksum: the parallel sums equal the game's loop on random, text-like, flat, mostly-zero and zero inputs,
// for every chunk count, small chunks and checkpoints (so that the fall-back runs too) and random start states;
// MakePlan equals 0x171F3F0's count, segment and position rules, written out instruction by instruction.
#include "../src/modules/save_checksum_core.hpp"

#include <cassert>
#include <cstdio>
#include <random>
#include <vector>

namespace sc = sb::save_checksum;

namespace {

// 0x171F3F0's arithmetic on its 32-bit registers (ebp = count left, r8d / r14d = the parts), over a file with an
// inline buffer and an optional vector. Returns the value; position gets what the function adds to +0x4C.
struct File {
    std::vector<std::uint8_t> inlineBytes;
    std::int32_t inlineLength = 0;  // +0x48, may differ from the buffer's size in the tests (never larger)
    bool hasVector = false;
    std::vector<std::uint8_t> vectorBytes;
    std::int32_t vectorLength = 0;  // end - begin in 32 bits
    std::uint32_t position = 0;
};

std::uint32_t GameFunction(File& f, std::int32_t edx) {
    std::uint32_t ebx = 0, edi = 0;
    auto step = [&](std::uint8_t x) {
        std::uint32_t ecx = x + ebx;
        ebx = ecx > 0xFFFF ? ecx >> 16 : ecx;
        ecx = ebx + edi;
        edi = ecx > 0xFFFF ? ecx >> 16 : ecx;
    };
    std::int32_t ebp = edx;
    if (edx == -1) {
        const std::int32_t ecx = f.hasVector ? f.vectorLength : 0;
        ebp = static_cast<std::int32_t>(static_cast<std::uint32_t>(f.inlineLength) + static_cast<std::uint32_t>(ecx));
    }
    f.position = 0;  // the rewind
    const std::int32_t eax = f.inlineLength;
    if (eax > 0) {
        const std::int32_t r8 = eax < ebp ? eax : ebp;
        std::int32_t add = 0;
        if (r8 > 0) {
            for (std::int32_t i = 0; i < r8; ++i) step(f.inlineBytes[static_cast<std::size_t>(i)]);
            add = r8;
        }
        f.position += static_cast<std::uint32_t>(add);
        ebp = static_cast<std::int32_t>(static_cast<std::uint32_t>(ebp) - static_cast<std::uint32_t>(r8));
    }
    if (f.hasVector) {
        const std::int32_t len = f.vectorLength;
        if (len < ebp) ebp = len;
        std::int32_t r14 = 0;
        if (ebp > 0) {
            for (std::int32_t i = 0; i < ebp; ++i) step(f.vectorBytes[static_cast<std::size_t>(i)]);
            r14 = ebp;
        }
        f.position += static_cast<std::uint32_t>(r14);
    }
    return ebx << 16 | edi;
}

std::uint32_t ModuleFunction(File& f, std::int32_t count, unsigned threads, std::size_t chunkMin, std::size_t checkpoint) {
    const sc::Plan plan = sc::MakePlan(count, f.inlineLength, f.hasVector, f.vectorLength);
    f.position = 0;
    sc::State s{};
    if (plan.first > 0) s = sc::Parallel(f.inlineBytes.data(), plan.first, s, threads, nullptr, chunkMin, checkpoint);
    if (plan.second > 0) s = sc::Parallel(f.vectorBytes.data(), plan.second, s, threads, nullptr, chunkMin, checkpoint);
    f.position += plan.positionAdd;
    return s.Value();
}

std::vector<std::uint8_t> Input(std::mt19937_64& rng, std::size_t n, int kind) {
    std::vector<std::uint8_t> v(n);
    const char* text = "\tprovince={ id=1 owner=\"RUS\" base_tax=3.000 }\n";
    for (std::size_t i = 0; i < n; ++i) {
        switch (kind) {
        case 0: v[i] = static_cast<std::uint8_t>(rng()); break;                     // random
        case 1: v[i] = static_cast<std::uint8_t>(text[i % 47] + (rng() % 7 == 0)); break;  // text-like
        case 2: v[i] = 0xFF; break;                                                  // flat
        case 3: v[i] = rng() % 50 == 0 ? static_cast<std::uint8_t>(rng()) : 0; break;  // mostly zeros
        default: v[i] = 0; break;                                                    // zeros: never meets
        }
    }
    return v;
}

}  // namespace

int main() {
    std::mt19937_64 rng(1719);
    std::size_t cases = 0, met = 0, chunks = 0;
    // The sums: every kind, chunk counts 1..16, small chunks and checkpoints, random start states.
    for (int kind = 0; kind < 5; ++kind) {
        for (int r = 0; r < 60; ++r) {
            const std::size_t n = static_cast<std::size_t>(rng() % 200000);
            const auto v = Input(rng, n, kind);
            const sc::State s0{static_cast<std::uint32_t>(rng() % 0x10000), static_cast<std::uint32_t>(rng() % 0x10000)};
            const sc::State want = sc::Game(v.data(), n, s0);
            assert(sc::Biased(v.data(), n, s0) == want);
            for (unsigned threads : {1u, 2u, 3u, 5u, 8u, 16u}) {
                sc::Run run;
                const std::size_t checkpoint = 16 + rng() % 600;
                const sc::State got = sc::Parallel(v.data(), n, s0, threads, &run, 64 + rng() % 4096, checkpoint);
                assert(got == want);
                met += run.met, chunks += run.chunks;
                ++cases;
            }
        }
    }
    // One large input with the module's own chunk and checkpoint sizes.
    {
        const auto v = Input(rng, 9u << 20, 1);
        const sc::State want = sc::Game(v.data(), v.size(), {});
        sc::Run run;
        assert(sc::Parallel(v.data(), v.size(), {}, 8, &run) == want);
        assert(run.threads == 8 && run.chunks == 7 && run.met == 7);
        ++cases;
    }
    // Zeros from a = 0 never meet: every chunk falls back and the answer is still the sequential one.
    {
        std::vector<std::uint8_t> z(1 << 16, 0);
        sc::Run run;
        assert(sc::Parallel(z.data(), z.size(), {}, 4, &run, 1024, 64) == sc::Game(z.data(), z.size(), {}));
        assert(run.chunks == 3 && run.met == 0);
    }
    // The count, segment and position rules: random lengths around the edges, every sign of the count.
    std::size_t plans = 0;
    for (int r = 0; r < 20000; ++r) {
        File f;
        const std::size_t inlineSize = static_cast<std::size_t>(rng() % 3000);
        f.inlineBytes = Input(rng, inlineSize, static_cast<int>(rng() % 4));
        f.inlineLength = rng() % 8 == 0 ? -static_cast<std::int32_t>(rng() % 5) : static_cast<std::int32_t>(rng() % (inlineSize + 1));
        f.hasVector = rng() % 4 != 0;
        if (f.hasVector) {
            const std::size_t vs = static_cast<std::size_t>(rng() % 3000);
            f.vectorBytes = Input(rng, vs, static_cast<int>(rng() % 4));
            f.vectorLength = rng() % 8 == 0 ? -static_cast<std::int32_t>(rng() % 5) : static_cast<std::int32_t>(vs);
        }
        std::int32_t count;
        switch (rng() % 4) {
        case 0: count = -1; break;
        case 1: count = -static_cast<std::int32_t>(rng() % 7); break;
        default: count = static_cast<std::int32_t>(rng() % 6000); break;
        }
        if (count == -1) {
            // -1 sums the inline length plus the vector's: keep that within the buffers.
            if (f.inlineLength < 0 || f.vectorLength < 0) continue;
        }
        File g = f;
        const std::uint32_t want = GameFunction(f, count);
        const std::uint32_t got = ModuleFunction(g, count, 1 + static_cast<unsigned>(rng() % 8), 64, 32);
        assert(got == want && g.position == f.position);
        ++plans;
    }
    std::printf("save_checksum ok (%zu sum cases, %zu chunks, %zu met, %zu plans)\n", cases, chunks, met, plans);
    return 0;
}
