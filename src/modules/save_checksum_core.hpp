#pragma once

// save_checksum's core: the save checksum of 0x171F3F0 (a memory file's 32-bit sum over its bytes) on several
// threads, with the same value.
//
// The game's loop starts both 16-bit sums at 0 and, for each byte x: a = a + x, and when a > 0xFFFF then a = 1
// (a >> 16, which is always 1 since a + x <= 0x100FE); then b = b + a, and when b > 0xFFFF then b = 1. The value is
// (a << 16) | b. It is not Adler-32 (no modulo).
//
// Why it splits exactly: the state after a byte depends only on the state before it and the byte, so two runs that
// are in the same state at the same byte stay equal to the end. The first sum a does not depend on b, so it is
// computed exactly first (AWalk: a 64-byte block whose sum keeps a <= 0xFFFF has no overflow inside, since the
// partial sums only grow, and adds whole; any other block is stepped byte by byte). Each chunk then runs on its own
// thread from its exact a and a guessed b = 1, keeping its state every kCheckpoint bytes. In order, from the true
// state at the chunk start, the game's recurrence runs until its state equals the chunk's state at a checkpoint;
// from there the chunk's end state is the true one. A chunk that never meets is run to its end, which is the plain
// sequential answer, so the value never depends on meeting.
//
// Biased: the sequential loop keeps A = a + 0xFFFF0000, so A + x carries out of 32 bits exactly when a + x > 0xFFFF;
// the overflow test is then the carry, not a compare with 0xFFFF.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <thread>
#include <vector>

#include <emmintrin.h>

namespace sb::save_checksum {

struct State {
    std::uint32_t a = 0, b = 0;
    bool operator==(const State&) const = default;
    std::uint32_t Value() const { return a << 16 | b; }
};

// The game's loop, step by step (the reference the tests and the check compare with).
inline State Game(const std::uint8_t* p, std::size_t n, State s) {
    std::uint32_t a = s.a, b = s.b;
    for (std::size_t i = 0; i < n; ++i) {
        std::uint32_t t = p[i] + a;
        a = t > 0xFFFF ? t >> 16 : t;
        t = a + b;
        b = t > 0xFFFF ? t >> 16 : t;
    }
    return {a, b};
}

inline constexpr std::uint32_t kBias = 0xFFFF0000u, kBiasedOne = 0xFFFF0001u;

inline State Biased(const std::uint8_t* p, std::size_t n, State s) {
    std::uint32_t A = s.a + kBias, B = s.b + kBias;
    for (std::size_t i = 0; i < n; ++i) {
        const std::uint32_t t = A + p[i];
        A = t < A ? kBiasedOne : t;
        const std::uint32_t u = B + (A - kBias);
        B = u < B ? kBiasedOne : u;
    }
    return {A - kBias, B - kBias};
}

inline std::uint32_t Block64(const std::uint8_t* q) {
    const __m128i z = _mm_setzero_si128();
    __m128i s = z;
    for (int k = 0; k < 4; ++k)
        s = _mm_add_epi64(s, _mm_sad_epu8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(q + 16 * k)), z));
    return static_cast<std::uint32_t>(_mm_cvtsi128_si32(s)) +
           static_cast<std::uint32_t>(_mm_cvtsi128_si32(_mm_unpackhi_epi64(s, s)));
}

// The first sum alone over p[0..n) from a: at[k] = a after the first k * step bytes (k = 0 .. n / step).
inline void AWalk(const std::uint8_t* p, std::size_t n, std::uint32_t a, std::size_t step, std::vector<std::uint32_t>& at) {
    at.assign(n / step + 1, 0);
    at[0] = a;
    std::size_t i = 0;
    while (i < n) {
        const std::size_t next = std::min(n, (i / step + 1) * step);
        while (i < next) {
            if (next - i >= 64) {
                const std::uint32_t s = Block64(p + i);
                if (a + s <= 0xFFFF) {
                    a += s;
                    i += 64;
                    continue;
                }
                for (const std::size_t e = i + 64; i < e; ++i) {
                    const std::uint32_t t = p[i] + a;
                    a = t > 0xFFFF ? 1 : t;
                }
                continue;
            }
            const std::uint32_t t = p[i] + a;
            a = t > 0xFFFF ? 1 : t;
            ++i;
        }
        if (i % step == 0) at[i / step] = a;
    }
}

struct Run {
    unsigned threads = 1;     // threads that summed chunks, the caller's included
    std::size_t chunks = 1;   // chunks after the first
    std::size_t met = 0;      // chunks whose guessed run met the true one
    std::size_t replayed = 0; // bytes the in-order fix-up ran
};

inline constexpr std::size_t kCheckpoint = 1024;
// Below this many bytes a chunk is not worth a thread: the input is summed on the calling thread.
inline constexpr std::size_t kMinChunk = 1 << 20;

// The exact sum of p[0..n) from s0 on up to `threads` threads (the caller's included). chunkMin and checkpoint
// are parameters for the tests; the module uses kMinChunk and kCheckpoint.
inline State Parallel(const std::uint8_t* p, std::size_t n, State s0, unsigned threads, Run* run = nullptr,
                      std::size_t chunkMin = kMinChunk, std::size_t checkpoint = kCheckpoint) {
    Run local;
    Run& r = run != nullptr ? *run : local;
    r = Run{};
    r.chunks = 0;
    threads = std::max(threads, 1u);
    const std::size_t T = std::min<std::size_t>(threads, n / std::max<std::size_t>(chunkMin, 64));
    if (T <= 1) return Biased(p, n, s0);
    const std::size_t step = (n / T + 63) / 64 * 64;
    std::vector<std::uint32_t> at;
    AWalk(p, n, s0.a, step, at);
    std::vector<std::size_t> beg;
    for (std::size_t x = 0; x < n; x += step) beg.push_back(x);
    beg.push_back(n);
    const std::size_t C = beg.size() - 1;
    std::vector<State> end(C);
    std::vector<std::vector<State>> cp(C);
    auto chunk = [&](std::size_t k) {
        State s{at[k], 1};
        const std::uint8_t* q = p + beg[k];
        const std::size_t len = beg[k + 1] - beg[k];
        cp[k].reserve(len / checkpoint + 1);
        for (std::size_t i = 0; i < len;) {
            const std::size_t m = std::min(checkpoint, len - i);
            s = Biased(q + i, m, s);
            i += m;
            cp[k].push_back(s);
        }
        end[k] = s;
    };
    std::vector<std::thread> pool;
    try {
        for (std::size_t k = 1; k < C; ++k) pool.emplace_back(chunk, k);
    } catch (...) {
        for (auto& t : pool) t.join();
        return Biased(p, n, s0);  // no thread: the sequential answer
    }
    State s = Biased(p, beg[1], s0);
    for (auto& t : pool) t.join();
    r.threads = static_cast<unsigned>(pool.size()) + 1;
    r.chunks = C - 1;
    for (std::size_t k = 1; k < C; ++k) {
        const std::uint8_t* q = p + beg[k];
        const std::size_t len = beg[k + 1] - beg[k];
        std::size_t i = 0, c = 0;
        bool met = false;
        while (i < len) {
            const std::size_t m = std::min(checkpoint, len - i);
            s = Biased(q + i, m, s);
            i += m;
            r.replayed += m;
            if (s == cp[k][c++]) {
                met = true;
                break;
            }
        }
        if (met) {
            s = end[k];
            ++r.met;
        }
    }
    return s;
}

// What 0x171F3F0 sums and how far it moves the file's position, from its arguments and the file's fields: the
// count (edx; -1 = the inline length plus the vector's), the inline length (+0x48, a signed 32-bit int), whether
// the vector (+0x38) is there and its length (end - begin in 32 bits). The inline part is the first `first` bytes
// of the inline buffer, then `second` bytes from the vector's start. The position (+0x4C, 32 bits) gains
// positionAdd. Every rule is the game's 32-bit arithmetic: a non-positive length or count skips a part, and the
// count left after the inline part is count - min(inline length, count), whatever its sign.
struct Plan {
    std::uint32_t first = 0;   // bytes of the inline buffer
    std::uint32_t second = 0;  // bytes of the vector
    std::uint32_t positionAdd = 0;
};

inline Plan MakePlan(std::int32_t count, std::int32_t inlineLength, bool hasVector, std::int32_t vectorLength) {
    Plan plan;
    std::int32_t left = count;
    if (count == -1)
        left = static_cast<std::int32_t>(static_cast<std::uint32_t>(inlineLength) +
                                         static_cast<std::uint32_t>(hasVector ? vectorLength : 0));
    if (inlineLength > 0) {
        const std::int32_t take = std::min(inlineLength, left);
        if (take > 0) {
            plan.first = static_cast<std::uint32_t>(take);
            plan.positionAdd += plan.first;
        }
        left = static_cast<std::int32_t>(static_cast<std::uint32_t>(left) - static_cast<std::uint32_t>(take));
    }
    if (hasVector) {
        const std::int32_t take = std::min(vectorLength, left);
        if (take > 0) {
            plan.second = static_cast<std::uint32_t>(take);
            plan.positionAdd += plan.second;
        }
    }
    return plan;
}

}  // namespace sb::save_checksum
