// knowledge_index_core.hpp: the tag reading, the body test, the registers of the walk, the stamped arrays, the
// reverse neighbours and the culture groups.
#include "../src/modules/knowledge_index_core.hpp"

#include <algorithm>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <vector>

namespace ki = sb::knowledge_index;

int main() {
    // A tag: index in the low 16 bits of the high half (with its sign), kind in byte 6, set in byte 7.
    assert(ki::TagIndex(0x0100004200000000ull) == 0x42);
    assert(ki::TagIndex(0x0000FFFF00000000ull) == -1);
    assert(ki::TagSet(0x0100000000000000ull) && !ki::TagSet(0x00FF123412345678ull));
    assert(ki::TagKind(0x0001000000000000ull) == 1 && ki::TagKind(0x0107000000000000ull) == 7);

    // 16-byte entries, the index first; a count out of range holds everything.
    std::vector<unsigned char> entries(3 * 16, 0xEE);
    for (int i = 0; i < 3; ++i) {
        const std::int32_t v = 10 + i;
        std::memcpy(entries.data() + i * 16, &v, 4);
    }
    assert(ki::HoldsIndex(entries.data(), 3, 12) && !ki::HoldsIndex(entries.data(), 2, 12));
    assert(!ki::HoldsIndex(entries.data(), 0, 10) && !ki::HoldsIndex(nullptr, 0, 10));
    assert(ki::HoldsIndex(nullptr, 1, 10) && ki::HoldsIndex(entries.data(), (1 << 20) + 1, 99));

    // The body test: everything shut is trivial; each branch alone opens it.
    ki::PairFacts f;
    f.today = 50'000'000;
    f.start = 49'000'000;
    assert(ki::BodyIsTrivial(f));
    auto open = [&](auto change) {
        ki::PairFacts g = f;
        change(g);
        return !ki::BodyIsTrivial(g);
    };
    assert(open([](ki::PairFacts& g) { g.rowFlags = 2; }));
    assert(!open([](ki::PairFacts& g) { g.rowFlags = 0xFD; }));  // only the embargo bit counts
    assert(open([](ki::PairFacts& g) { g.reverseFlags = 2; }));
    assert(open([](ki::PairFacts& g) { g.rowSpy = 100; }));
    assert(!open([](ki::PairFacts& g) { g.rowSpy = 99; }));
    assert(!open([](ki::PairFacts& g) { g.rowSpy = -5; }));
    assert(open([](ki::PairFacts& g) { g.reverseSpy = 250; }));
    assert(open([](ki::PairFacts& g) { g.atWarInSet = true; }));
    assert(open([](ki::PairFacts& g) { g.inLists = true; }));
    assert(open([](ki::PairFacts& g) { g.coalition = true; }));
    assert(open([](ki::PairFacts& g) { g.parentHolds = true; }));
    assert(open([](ki::PairFacts& g) { g.league = true; }));
    assert(open([](ki::PairFacts& g) { g.rowSurrender = ki::kYearTwo; }));
    assert(!open([](ki::PairFacts& g) { g.rowSurrender = ki::kYearTwo - 1; }));
    // Below the lowest date the 32-bit subtraction of 0xCFD70 wraps to a large year.
    assert(!open([](ki::PairFacts& g) { g.rowSurrender = ki::kYearLow; }));
    assert(open([](ki::PairFacts& g) { g.rowSurrender = ki::kYearLow - 1; }));
    assert(open([](ki::PairFacts& g) { g.rowSurrender = INT32_MIN; }));
    assert(static_cast<std::int32_t>(static_cast<std::uint32_t>(ki::kYearLow) - static_cast<std::uint32_t>(ki::kYearZero)) == INT32_MIN);

    // A province's cores: 8-byte tags compared by the 16-bit index, as the walk does.
    const std::uint64_t cores[] = {0x0100000500000000ull, 0x0000002A00000000ull, 0x01000000FFFF0000ull};
    assert(ki::TagsHold(cores, cores + 3, 5) && ki::TagsHold(cores, cores + 3, 0x2A));  // the set byte is not read
    assert(!ki::TagsHold(cores, cores + 1, 0x2A) && !ki::TagsHold(cores, cores + 3, 6));
    assert(ki::TagsHold(cores, cores + 3, 0) && !ki::TagsHold(nullptr, nullptr, 5) && !ki::TagsHold(cores + 2, cores, 5));
    assert(open([](ki::PairFacts& g) { g.rowAttitude = 3; }));
    assert(open([](ki::PairFacts& g) { g.rowBits = 1; }));
    assert(!open([](ki::PairFacts& g) { g.rowBits = 0xFE; }));  // the four bits and the others: not the truce
    // The last war: after today or not after the start, the truce update does nothing.
    assert(!open([](ki::PairFacts& g) { g.rowLastWar = g.today + 1; }));
    assert(!open([](ki::PairFacts& g) { g.rowLastWar = g.start; }));
    assert(open([](ki::PairFacts& g) { g.rowLastWar = g.start + 1; }));
    assert(open([](ki::PairFacts& g) { g.rowLastWar = g.today; }));

    // The trivial body: +0x1C to 0, bits 5 and 7 of +0x45 cleared, nothing else.
    unsigned char row[ki::kRowSize];
    std::memset(row, 0xAB, sizeof row);
    unsigned char before[ki::kRowSize];
    std::memcpy(before, row, sizeof row);
    ki::ApplyTrivialBody(row);
    assert(row[0x1C] == 0 && row[0x1D] == 0 && row[0x45] == (0xAB & 0x5F));
    for (std::size_t i = 0; i < ki::kRowSize; ++i) {
        if (i != 0x1C && i != 0x1D && i != 0x45) assert(row[i] == before[i]);
    }
    assert(ki::FirstDifference(row, before, ki::kRowSize) == 0x1C);
    assert(ki::FirstDifference(row, row, ki::kRowSize) == -1);

    // The registers the walk leaves, and what 0x941FD7 writes from them: every combination round-trips.
    for (unsigned bits = 0; bits < 256; ++bits) {
        const auto b = static_cast<std::uint8_t>(bits & ki::kWalkBits);
        const ki::WalkRegisters r = ki::Registers(b);
        for (unsigned old : {0x00u, 0xFFu, 0xA3u, 0x5Cu}) {
            const std::uint8_t v = ki::WriteBits(static_cast<std::uint8_t>(old), r);
            assert((v & ki::kWalkBits) == b && (v & 0xA3) == (old & 0xA3));
        }
    }

    // The call of 0x38B340: when the claim bit of the old +0x45 differs from r9b; the colony bit as 0xFF or 0.
    for (unsigned bits = 0; bits < 256; ++bits) {
        const auto b = static_cast<std::uint8_t>(bits & ki::kWalkBits);
        const ki::WalkRegisters r = ki::Registers(b);
        for (unsigned old : {0x00u, 0x04u, 0xFBu, 0xFFu}) {
            assert(ki::ClaimChanged(static_cast<std::uint8_t>(old), r) == (((old & ki::kClaimBit) != 0) != ((b & ki::kClaimBit) != 0)));
        }
        assert(ki::ColonyArgument(r) == ((b & ki::kColonyBit) ? 0xFF : 0x00));
    }

    // The loop head's filter.
    const std::uint64_t sTag = 0x0100000500000000ull;
    assert(!ki::LoopSkipsPair(sTag, 0x0100000600000000ull, 1, 2, 3));
    assert(ki::LoopSkipsPair(sTag, 0x0100000500000000ull, 1, 2, 3));   // S itself, by the 16-bit index
    assert(ki::LoopSkipsPair(sTag, 0x0101000500000000ull | (1ull << 40), 1, 2, 3) == false);
    assert(ki::LoopSkipsPair(sTag, 0x0000000600000000ull, 1, 2, 3));   // not set
    assert(ki::LoopSkipsPair(sTag, 0x0107000600000000ull, 1, 2, 3));   // kind 7
    assert(!ki::LoopSkipsPair(sTag, 0x0106000600000000ull, 1, 2, 3));
    assert(ki::LoopSkipsPair(sTag, 0x0100000100000000ull, 1, 2, 3) && ki::LoopSkipsPair(sTag, 0x0100000200000000ull, 1, 2, 3) &&
           ki::LoopSkipsPair(sTag, 0x0100000300000000ull, 1, 2, 3));

    // The friend bitset.
    std::uint32_t words[3] = {0, 0xFFFFFFFFu, 0};
    ki::SetFriendBit(words, 33, false);
    ki::SetFriendBit(words, 64, true);
    ki::SetFriendBit(words, 0, true);
    assert(words[0] == 1u && words[1] == 0xFFFFFFFDu && words[2] == 1u);
    ki::SetFriendBit(words, 0, false);
    assert(words[0] == 0u);

    // A save loaded on the same date: the save read (0x74B8A0) and the setup (0x81AB20, whose 0x777B80 refreshes
    // every country) each bump the session and mark the index, so the next refresh on the old date rebuilds it.
    {
        int provinceArray = 0, staticData = 0;
        long session = 1;
        bool dirty = false;
        const ki::IndexKey built{session, 1000, 5000, &provinceArray, &staticData};
        assert(ki::IndexFresh(built, built, dirty));
        ++session, dirty = true;  // into the save read; refreshes inside it are the game's
        ++session, dirty = true;  // out of it
        ++session, dirty = true;  // into the setup
        ++session, dirty = true;  // out of it
        const ki::IndexKey sameDay{session, 1000, 5000, &provinceArray, &staticData};
        assert(!ki::IndexFresh(built, sameDay, dirty));
        assert(!ki::IndexFresh(built, sameDay, false));                   // the session alone is enough
        assert(!ki::IndexFresh(built, ki::IndexKey{1, 1000, 5000, &provinceArray, &staticData}, true));  // the mark alone too
        assert(!ki::IndexFresh(built, ki::IndexKey{1, 1001, 5000, &provinceArray, &staticData}, false));
        assert(!ki::IndexFresh(built, ki::IndexKey{1, 1000, 5000, &staticData, &staticData}, false));
    }

    // S's lists against the provinces: an add_claim on a cored province (0xE74424 appends to S's list, 0xA069C0
    // returns early) leaves an entry no province confirms, and a province can hold S's index the list lacks.
    {
        // Provinces 0..5; S = 5. Claims of S on 1 and 3 (3 twice in its own list), 4 holds only 7.
        const std::vector<std::vector<int>> claims = {{}, {5}, {7}, {5, 5}, {7}, {}};
        ki::Tally tally;
        tally.Begin(8);
        for (const auto& c : claims) tally.AddProvince(c.data(), c.data() + c.size());
        assert(tally.Count(5) == 2 && tally.Count(7) == 2 && tally.Count(0) == 0 && tally.Count(8) == -1 && tally.Count(-1) == -1);
        const auto run = [&](const std::vector<int>& list, std::vector<int>* marked, std::int64_t* unconfirmed) {
            ki::Stamped<std::uint8_t> listed;
            listed.Begin(claims.size());
            *unconfirmed = 0;
            return ki::MarkConfirmed(
                [&](auto fn) { for (int id : list) fn(id); }, claims.size(), listed, 2,
                [&](int id) { return std::find(claims[id].begin(), claims[id].end(), 5) != claims[id].end(); },
                [&](int id) { marked->push_back(id); }, *unconfirmed);
        };
        std::vector<int> marked;
        std::int64_t unconfirmed = 0;
        // The phantom (0, and 4 which holds another index), a repeat and an id out of range: only 1 and 3 count.
        assert(run({1, 0, 3, 3, 4, 9, -2}, &marked, &unconfirmed) == tally.Count(5));
        assert((marked == std::vector<int>{1, 3}) && unconfirmed == 2);
        // A list that misses province 3: the count falls short, so the walks are the game's.
        marked.clear();
        assert(run({1, 0}, &marked, &unconfirmed) != tally.Count(5) && (marked == std::vector<int>{1}) && unconfirmed == 1);
    }

    // Stamped values: cleared by Begin, out of range is null.
    ki::Stamped<std::uint8_t> s;
    s.Begin(4);
    assert(s.Get(2) == 0 && s.At(4) == nullptr && s.At(-1) == nullptr);
    *s.At(2) |= 8;
    *s.At(2) |= 4;
    assert(s.Get(2) == 12 && s.Get(3) == 0);
    s.Begin(4);
    assert(s.Get(2) == 0);
    s.Begin(10);
    *s.At(9) = 1;
    assert(s.Get(9) == 1 && s.Get(2) == 0 && s.size() == 10);

    // Reverse neighbours: who lists each province; links out of range are left out.
    ki::Reverse rev;
    rev.Build(5, {{1, 2}, {3, 2}, {2, 1}, {4, 7}, {-1, 2}, {0, 4}});
    std::vector<int> got;
    rev.Each(2, [&](int p) { got.push_back(p); });
    assert((got == std::vector<int>{1, 3}));
    got.clear();
    rev.Each(4, [&](int p) { got.push_back(p); });
    assert((got == std::vector<int>{0}));
    got.clear();
    rev.Each(3, [&](int p) { got.push_back(p); });
    rev.Each(9, [&](int p) { got.push_back(p); });
    assert(got.empty() && rev.provinces() == 5 && rev.links() == 4);

    // Culture groups, a null group included.
    ki::Groups g;
    int a = 0, b2 = 0;
    g.Add(&a, 3);
    g.Add(&a, 7);
    g.Add(nullptr, 1);
    assert(g.Find(&a) != nullptr && g.Find(&a)->size() == 2 && g.Find(&b2) == nullptr);
    assert(g.Find(nullptr) != nullptr && g.Find(nullptr)->front() == 1 && g.size() == 2);

    std::puts("test_knowledge_index: ok");
    return 0;
}
