// country_flag_scan: the search against the game's loop (one 16-bit compare per id, first to last), on random
// vectors of every length from 0 to 100, with the id at every position, missing, and repeated; each vector ends at a
// no-access page and starts right after one, so a read outside [begin, end) fails the test. The two vectors of a
// country are searched in the game's order. That the game's own function answers the same is a lab test (the
// offline bench against its copied code, and "verify").
#include "modules/country_flag_scan_core.hpp"

#include <windows.h>

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <random>
#include <vector>

namespace {

bool GameLoop(const std::uint16_t* begin, const std::uint16_t* end, std::uint16_t id) {
    for (const std::uint16_t* p = begin; p != end; ++p) {
        if (*p == id) return true;
    }
    return false;
}

// A page of ids with no-access pages on both sides; Place puts n ids against its end or its start.
struct Fenced {
    unsigned char* base = nullptr;
    DWORD page = 0;
    Fenced() {
        SYSTEM_INFO si;
        GetSystemInfo(&si);
        page = si.dwPageSize;
        base = static_cast<unsigned char*>(VirtualAlloc(nullptr, page * 3, MEM_RESERVE | MEM_COMMIT, PAGE_NOACCESS));
        assert(base != nullptr);
        DWORD old = 0;
        assert(VirtualProtect(base + page, page, PAGE_READWRITE, &old));
    }
    ~Fenced() { VirtualFree(base, 0, MEM_RELEASE); }
    std::uint16_t* AtEnd(std::size_t n) { return reinterpret_cast<std::uint16_t*>(base + 2 * page) - n; }
    std::uint16_t* AtStart() { return reinterpret_cast<std::uint16_t*>(base + page); }
};

}  // namespace

int main() {
    std::mt19937 rng(0xC49DC0);
    Fenced fence;
    std::size_t checks = 0, hits = 0;
    for (std::size_t n = 0; n <= 100; ++n) {
        for (int round = 0; round < 40; ++round) {
            // Ids from a small range so repeats and hits are common; the test id is sometimes absent.
            std::uniform_int_distribution<int> pick(0, round < 20 ? 40 : 65535);
            std::vector<std::uint16_t> ids(n);
            for (auto& v : ids) v = static_cast<std::uint16_t>(pick(rng));
            for (std::uint16_t* where : {fence.AtEnd(n), fence.AtStart()}) {
                if (n != 0) std::memcpy(where, ids.data(), n * sizeof(std::uint16_t));
                const std::uint16_t* b = where;
                const std::uint16_t* e = where + n;
                for (int q = 0; q < 8; ++q) {
                    const auto id = static_cast<std::uint16_t>(pick(rng));
                    const bool want = GameLoop(b, e, id);
                    assert(sb::cfs::HasId(b, e, id) == want);
                    hits += want;
                    ++checks;
                }
                // The id at every position, alone in a vector of another id (0xFFFF never matches 0x0000).
                for (std::size_t at = 0; at < n; ++at) {
                    std::uint16_t* w = const_cast<std::uint16_t*>(b);
                    for (std::size_t k = 0; k < n; ++k) w[k] = 0xFFFF;
                    w[at] = 0x1234;
                    assert(sb::cfs::HasId(b, e, 0x1234));
                    assert(!sb::cfs::HasId(b, e, 0x0000));
                    assert(!sb::cfs::HasId(b, e, 0x1235));
                    // Only the high or low byte of an id equal: no match (a 16-bit compare, not 8-bit).
                    assert(!sb::cfs::HasId(b, e, 0x12FF) && !sb::cfs::HasId(b, e, 0xFF34));
                    checks += 5;
                }
            }
        }
    }

    // A country: the flags vector, then the second one; an empty vector is begin == end (both null too).
    struct Country {
        unsigned char pad[0x280];
        const std::uint16_t* flags[2];
        unsigned char pad2[0x300 - 0x290];
        const std::uint16_t* second[2];
    } country{};
    const sb::cfs::Layout layout{0x280, 0x288, 0x300, 0x308};
    static_assert(offsetof(Country, flags) == 0x280 && offsetof(Country, second) == 0x300);
    const std::uint16_t flags[] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12};
    const std::uint16_t second[] = {500, 600};
    const auto* c = reinterpret_cast<const unsigned char*>(&country);
    assert(!sb::cfs::CountryHasFlag(c, layout, 1));  // both empty (null)
    country.flags[0] = flags;
    country.flags[1] = flags + 12;
    assert(sb::cfs::CountryHasFlag(c, layout, 12) && !sb::cfs::CountryHasFlag(c, layout, 600));
    country.second[0] = second;
    country.second[1] = second + 2;
    assert(sb::cfs::CountryHasFlag(c, layout, 600) && sb::cfs::CountryHasFlag(c, layout, 1));
    assert(!sb::cfs::CountryHasFlag(c, layout, 13));
    country.flags[1] = flags;  // empty, not null
    assert(!sb::cfs::CountryHasFlag(c, layout, 1) && sb::cfs::CountryHasFlag(c, layout, 500));

    // Verify's length histogram: every length below the last bucket is its own, the rest share the last.
    for (std::ptrdiff_t n = 0; n < static_cast<std::ptrdiff_t>(sb::cfs::kLengthBuckets - 1); ++n) {
        assert(sb::cfs::LengthBucket(n) == static_cast<std::size_t>(n));
    }
    assert(sb::cfs::LengthBucket(sb::cfs::kLengthBuckets - 1) == sb::cfs::kLengthBuckets - 1);
    assert(sb::cfs::LengthBucket(100000) == sb::cfs::kLengthBuckets - 1);
    assert(sb::cfs::LengthBucket(-1) == sb::cfs::kLengthBuckets - 1);

    std::printf("country_flag_scan ok (%zu checks, %zu hits)\n", checks, hits);
    return 0;
}
