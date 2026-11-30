// conquer_scan: the candidate list, the fill in index order with its prefetch positions, the pool's index
// mapping, the choice of the way, and the comparisons of a checked call.
#include "../src/modules/serial_loop_core.hpp"

#include <cassert>
#include <cstdio>
#include <vector>

using sb::serial_loop::Pair;

int main() {
    namespace sl = sb::serial_loop;

    // Land provinces only, in index order.
    const std::vector<bool> land = {false, true, true, false, true, true, true, false, true, true, true, true};
    const auto list = sl::CandidateList(static_cast<std::int32_t>(land.size()), [&](std::int32_t i) { return land[i]; });
    assert((list == std::vector<std::int32_t>{1, 2, 4, 5, 6, 8, 9, 10, 11}));

    // The game's item for each: a value, appended only when above 0; the prefetch looks `distance` ahead.
    const auto value = [](std::int32_t i) { return i % 3 == 0 ? 0 : i * 10 - 30; };  // 0 or below for 1, 2, 3
    std::vector<Pair> out(list.size());
    std::vector<std::int32_t> ahead, half;
    const std::size_t written = sl::FillPairs(list, value, [&](std::int32_t i) { ahead.push_back(i); },
                                              [&](std::int32_t i) { half.push_back(i); }, 4, out.data());
    out.resize(written);
    assert((out == std::vector<Pair>{{4, 10}, {5, 20}, {8, 50}, {10, 70}, {11, 80}}));
    assert((ahead == std::vector<std::int32_t>{6, 8, 9, 10, 11}));  // list[k + 4] while it exists
    assert((half == std::vector<std::int32_t>{4, 5, 6, 8, 9, 10, 11}));  // list[k + 2]

    // Without a prefetch distance: the same pairs, no prefetch.
    std::vector<Pair> plain(list.size());
    ahead.clear();
    half.clear();
    plain.resize(sl::FillPairs(list, value, [&](std::int32_t i) { ahead.push_back(i); },
                               [&](std::int32_t i) { half.push_back(i); }, 0, plain.data()));
    assert(plain == out && ahead.empty() && half.empty());

    // The game's buffer comes in the pool's order; after its sort by index it is the same list.
    std::vector<Pair> game = {{10, 70}, {4, 10}, {11, 80}, {8, 50}, {5, 20}};
    std::vector<Pair> mine = out;
    assert(sl::Differences(mine, game) == 0);
    std::vector<Pair> other = {{10, 70}, {4, 11}, {11, 80}, {8, 50}};  // a value differs, one entry missing
    mine = out;
    assert(sl::Differences(mine, other) != 0);
    std::vector<Pair> sameButOne = {{4, 10}, {5, 20}, {8, 51}, {10, 70}, {11, 80}};
    mine = out;
    assert(sl::Differences(mine, sameButOne) == 1);
    std::vector<Pair> empty1, empty2;
    assert(sl::Differences(empty1, empty2) == 0);

    // The pool's way: positions in the land list map back to province indices, in the same order.
    std::vector<Pair> pooled = {{9, 1}, {2, 3}, {0, 5}, {3, 7}};  // positions 9, 2, 0, 3 of `list`
    sl::MapToProvinces(pooled.data(), 1, 4, list);  // the entry before `from` is not the pool's
    assert((pooled == std::vector<Pair>{{9, 1}, {4, 3}, {1, 5}, {5, 7}}));

    // The choice of the way: each once to start, then the cheaper, and the other every 16th call.
    sl::WayChooser way;
    assert(way.Pick(1) == sl::WayChooser::kSerial);
    way.Add(sl::WayChooser::kSerial, 800);
    assert(way.Pick(2) == sl::WayChooser::kPool);
    way.Add(sl::WayChooser::kPool, 400);
    assert(way.Pick(3) == sl::WayChooser::kPool && way.Pick(16) == sl::WayChooser::kSerial);
    for (int k = 0; k < 40; ++k) way.Add(sl::WayChooser::kSerial, 100);  // the serial loop became cheap
    assert(way.Average(sl::WayChooser::kSerial) < 400 && way.Pick(17) == sl::WayChooser::kSerial);
    assert(way.Pick(32) == sl::WayChooser::kPool);

    // Checked calls: every one in "verify", one in 256 in "on"; which loop runs first goes round the three.
    assert(sl::Checked(true, 1) && sl::Checked(true, 7));
    assert(!sl::Checked(false, 1) && !sl::Checked(false, 255) && sl::Checked(false, 256) && sl::Checked(false, 512));
    assert(sl::FirstOf3(1) == 1 && sl::FirstOf3(2) == 2 && sl::FirstOf3(3) == 0);
    sl::OrderedTimes t;
    t.Add(0, true, 10);
    t.Add(1, false, 4);
    t.Add(2, true, 6);
    assert(t.ticks[0][0] == 10 && t.calls[0][0] == 1 && t.ticks[1][1] == 4 && t.ticks[2][0] == 6 && t.calls[0][1] == 0);

    // The strategy's tag: index in bits 32-47, type in 48-55, valid in 56-63; the discovery test needs a valid tag
    // of a type other than the unscoped one (7).
    const auto tag = sl::DecodeTag(0x0102'0123'0000'0000ull, 7);
    assert(tag.index == 0x123 && tag.discoveryApplies);
    assert(!sl::DecodeTag(0x0107'0123'0000'0000ull, 7).discoveryApplies);  // unscoped type
    assert(!sl::DecodeTag(0x0002'0123'0000'0000ull, 7).discoveryApplies);  // not valid
    assert(sl::DecodeTag(0x0102'FFFF'0000'0000ull, 7).index == -1);
    assert(sl::TagIndex(0xABCD'0123'4142'4344ull) == 0x123 && sl::TagIndex(0x0000'8000'0000'0000ull) == -32768);

    // The discovery bitset in 32-bit words.
    const std::uint32_t words[2] = {0x0000'0001u, 0x8000'0004u};
    assert(sl::BitSet(words, 0) && !sl::BitSet(words, 1) && sl::BitSet(words, 34) && sl::BitSet(words, 63));
    assert(!sl::BitSet(words, 32));

    // The pool's way runs on the positions the first tests keep, in order.
    std::vector<std::int32_t> kept = {99};
    sl::FilterList(list, [](std::int32_t i) { return i % 2 == 0; }, kept);
    assert((kept == std::vector<std::int32_t>{2, 4, 6, 8, 10}));

    // The free-city case: only with a non-empty per-tag array that is 0 for the tag; the game's tests in order.
    int calls = 0;
    const auto yes = [&] { ++calls; return true; };
    const auto no = [&] { ++calls; return false; };
    assert(sl::AllZero(5, 0, yes, no) && calls == 2);
    calls = 0;
    assert(!sl::AllZero(0, 0, yes, no) && !sl::AllZero(5, 1, yes, no) && calls == 0);  // the DLC path may give 200
    assert(!sl::AllZero(5, 0, no, no) && calls == 1);                                  // not a free city
    calls = 0;
    assert(!sl::AllZero(5, 0, yes, yes) && calls == 2);  // militarist

    std::puts("serial_loop: ok");
    return 0;
}
