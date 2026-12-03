// save_inflate: libdeflate's decode of raw DEFLATE members written by zlib (levels 0-9, one stream and the
// chunked streams of save_compress's threads way), with the exact length and CRC; every failure is reported
// (a bit flipped in the stream or the CRC, a short or long size, trailing bytes, a truncated stream); the local
// header compare equals 0x153BCE0's, written out branch by branch; and the member rule.
#include "modules/save_inflate_core.hpp"

#include <zlib.h>

#include <algorithm>
#include <cassert>
#include <cstring>
#include <cstdio>
#include <random>
#include <vector>

namespace si = sb::save_inflate;

namespace {

std::vector<std::uint8_t> Text(std::mt19937_64& rng, std::size_t n) {
    static const char* words[] = {"date=1444.11.11", "owner=FRA", "base_tax=3.000", "flags={", "}", "\t\t", "\n", "yes",
                                  "name=\"Paris\"", "history={", "1500.1.1={", "discovered_by=western", "0.500"};
    std::vector<std::uint8_t> v;
    while (v.size() < n) {
        const char* w = words[rng() % 13];
        v.insert(v.end(), w, w + std::strlen(w));
        v.push_back(rng() % 3 == 0 ? ' ' : '\n');
    }
    v.resize(n);
    return v;
}

// Raw DEFLATE at `level`; with `pieces` > 1, Z_SYNC_FLUSH between pieces (as save_compress's chunks are joined).
std::vector<std::uint8_t> Deflate(const std::vector<std::uint8_t>& in, int level, int pieces) {
    z_stream z{};
    assert(deflateInit2(&z, level, Z_DEFLATED, -15, 9, Z_DEFAULT_STRATEGY) == Z_OK);
    std::vector<std::uint8_t> out(deflateBound(&z, static_cast<uLong>(in.size())) + 64 * pieces + 64);
    z.next_out = out.data();
    z.avail_out = static_cast<uInt>(out.size());
    const std::size_t step = in.size() / static_cast<std::size_t>(pieces) + 1;
    for (int k = 0; k < pieces; ++k) {
        const std::size_t at = std::min(in.size(), step * static_cast<std::size_t>(k));
        const std::size_t m = k + 1 == pieces ? in.size() - at : std::min(step, in.size() - at);
        z.next_in = const_cast<Bytef*>(in.data() + at);
        z.avail_in = static_cast<uInt>(m);
        const bool last = k + 1 == pieces;
        const int r = deflate(&z, last ? Z_FINISH : Z_SYNC_FLUSH);
        assert(last ? r == Z_STREAM_END : (r == Z_OK || r == Z_BUF_ERROR));  // an empty piece after a flush: no progress
    }
    out.resize(z.total_out);
    deflateEnd(&z);
    return out;
}

std::uint32_t Crc(const std::vector<std::uint8_t>& v) {
    return static_cast<std::uint32_t>(crc32(0, v.data(), static_cast<uInt>(v.size())));
}

si::Decoded Run(const std::vector<std::uint8_t>& c, std::size_t size, std::uint32_t crc, std::vector<std::uint8_t>* out = nullptr) {
    std::vector<std::uint8_t> o(size);
    const si::Decoded d = si::Decode(c.data(), c.size(), o.data(), size, crc);
    if (out) *out = std::move(o);
    return d;
}

// 0x153BCE0's compare (0x153BE75..0x153BEEE), as its branches run.
bool GameCompare(const si::Central& c, const si::Local& l) {
    // dx is the central entry's flags on both paths (loaded at 0x153BE81 and again at 0x153BEBE).
    bool cl;
    const std::uint16_t dx = c.flags;
    if (c.versionNeeded == l.versionNeeded && dx == l.flags && c.method == l.method && c.time == l.time &&
        c.date == l.date && c.nameLength == l.nameLength) {
        cl = true;
    } else {
        cl = false;
    }
    if ((dx & 8) == 0) {
        const bool al = c.crc == l.crc && c.compressedSize == l.compressedSize && c.size == l.size;
        cl = cl && al;
    }
    return cl;
}

}  // namespace

int main() {
    std::mt19937_64 rng(1444);
    std::size_t decoded = 0, refused = 0;
    for (int level : {0, 1, 3, 6, 9}) {
        for (int pieces : {1, 2, 7}) {
            for (std::size_t n : {std::size_t{1}, std::size_t{1000}, std::size_t{70000}, std::size_t{3u << 20}}) {
                const auto in = rng() % 4 == 0 ? std::vector<std::uint8_t>(n, 0) : Text(rng, n);
                const auto c = Deflate(in, level, pieces);
                const std::uint32_t crc = Crc(in);
                std::vector<std::uint8_t> out;
                assert(Run(c, n, crc, &out) == si::Decoded::Ok && out == in);
                ++decoded;
                // Failures, each reported (the module then leaves the member to the game).
                assert(Run(c, n, crc ^ 1) == si::Decoded::WrongCrc);
                assert(Run(c, n + 1, crc) == si::Decoded::WrongLength);
                if (n > 1) assert(Run(c, n - 1, crc) == si::Decoded::WrongLength);
                auto trailing = c;
                trailing.push_back(0);
                assert(Run(trailing, n, crc) == si::Decoded::ShortInput);
                auto cut = c;
                cut.resize(c.size() / 2);
                assert(Run(cut, n, crc) != si::Decoded::Ok);
                auto flipped = c;
                flipped[rng() % flipped.size()] ^= static_cast<std::uint8_t>(1u << (rng() % 8));
                std::vector<std::uint8_t> got;
                const si::Decoded d = Run(flipped, n, crc, &got);
                assert(d != si::Decoded::Ok || got == in);  // a flip that still decodes to the input passes, as for the game
                refused += 5;
            }
        }
    }
    // The header compare against the game's branches: equal fields with random single and double changes.
    std::size_t compares = 0;
    for (int r = 0; r < 200000; ++r) {
        si::Central c{static_cast<std::uint16_t>(20), static_cast<std::uint16_t>(rng() % 2 ? 0 : 8), 8,
                      static_cast<std::uint16_t>(rng()), static_cast<std::uint16_t>(rng()),
                      static_cast<std::uint32_t>(rng()), static_cast<std::uint32_t>(rng()), static_cast<std::uint32_t>(rng()),
                      static_cast<std::uint16_t>(rng() % 20), 0};
        si::Local l{si::kLocalSignature, c.versionNeeded, c.flags, c.method, c.time, c.date, c.crc, c.compressedSize, c.size,
                    c.nameLength, 0};
        for (int k = static_cast<int>(rng() % 3); k > 0; --k) {
            switch (rng() % 9) {
            case 0: l.versionNeeded ^= 1; break;
            case 1: l.flags ^= static_cast<std::uint16_t>(rng() % 2 ? 8 : 1); break;
            case 2: l.method ^= 4; break;
            case 3: l.time ^= 1; break;
            case 4: l.date ^= 1; break;
            case 5: l.crc ^= 1; break;
            case 6: l.compressedSize ^= 1; break;
            case 7: l.size ^= 1; break;
            default: l.nameLength ^= 1; break;
            }
        }
        assert(si::LocalMatches(c, l) == GameCompare(c, l));
        ++compares;
    }
    // The member rule: method 8, no data descriptor, at least the minimum, sizes positive as signed ints.
    si::Central m{20, 0, 8, 0, 0, 0, 100, 2u << 20, 4, 0};
    assert(si::Takes(m, 1u << 20));
    m.method = 0;
    assert(!si::Takes(m, 1u << 20));
    m.method = 8, m.flags = 8;
    assert(!si::Takes(m, 1u << 20));
    m.flags = 0, m.size = 1000;
    assert(!si::Takes(m, 1u << 20));
    m.size = 0x80000000u;
    assert(!si::Takes(m, 1u << 20));
    m.size = 2u << 20, m.compressedSize = 0;
    assert(!si::Takes(m, 1u << 20));
    std::printf("save_inflate ok (%zu members decoded, %zu failures reported, %zu header compares)\n", decoded, refused, compares);
    return 0;
}
