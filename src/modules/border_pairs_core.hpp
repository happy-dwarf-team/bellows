#pragma once
// port_table's border_distance_pairs: the all-country pass of 0x7760B0 over 0x2D0B30, each pair once.
//
// 0x7760B0 calls, for every country k of the game state's country list (+0x1CE8, in list order from 0),
// 0x329230 and then 0x2D0B30. A call of 0x2D0B30 for the country at index i walks the list from index 1 to its
// end (the loop at 0x2D11B0) and, for every other index j, writes the pair's two cells: its own row's cell for j
// and j's row's cell for i (two calls of 0x2D2120), with a computed value or 64000. In that pass a pair {i, j}
// with 1 <= i < j is written at i's turn and again at j's turn, and j's turn writes last. Nothing between the
// two turns reads the cells: 0x2D0B30 reads its rows only for their size, and 0x329230 resets other fields of
// the country. So i's turn can leave out every j > i: the inner loop of turn i >= 1 stops at i. Turn 0 stays
// whole, since no later turn's loop reaches index 0.
//
// Turn() finds the index of the call from the pass's own order, without searching the list: index 0 opens a
// pass and each later call must be the next country of the same list.
#include <cstddef>
#include <cstdint>

namespace sb::border {

constexpr std::size_t kNoTurn = static_cast<std::size_t>(-1);

// Where the pass stands. One per thread that runs it (the main thread).
struct Pass {
    const void* const* begin = nullptr;
    std::size_t count = 0;
    std::size_t next = 0;  // the index the next call must have
    bool open = false;
};

// The index of `country` in the pass, or kNoTurn when the call does not continue one (then the pass is closed,
// and only a call for index 0 opens the next).
inline std::size_t Turn(Pass& pass, const void* const* begin, const void* const* end, const void* country) noexcept {
    const std::size_t count = begin != nullptr && end > begin ? static_cast<std::size_t>(end - begin) : 0;
    std::size_t index = kNoTurn;
    if (count > 0 && begin[0] == country) {
        index = 0;
    } else if (pass.open && pass.begin == begin && pass.count == count && pass.next < count &&
               begin[pass.next] == country) {
        index = pass.next;
    }
    if (index == kNoTurn) {
        pass.open = false;
        return kNoTurn;
    }
    pass.begin = begin;
    pass.count = count;
    pass.next = index + 1;
    pass.open = pass.next < count;
    return index;
}

// The inner loop's end (its r15) for a turn: the game's `count` for turn 0 or no turn, else the turn's index.
inline std::int64_t Bound(std::size_t turn, std::int64_t count) noexcept {
    if (turn == kNoTurn || turn == 0) return count;
    const auto t = static_cast<std::int64_t>(turn);
    return t < count ? t : count;
}

}  // namespace sb::border
