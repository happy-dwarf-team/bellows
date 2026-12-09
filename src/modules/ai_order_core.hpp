#pragma once
// parfor_pool's order of the AI stage: which country's AI task starts first.
//
// The daily AI stage (0x75B4B0) sorts the countries it updates by the time each one's task took (a moving average at
// + 0x88 of the AI object, longest first) and hands the list to its parallel loop, whose tasks claim the items in
// list order: the longest tasks start first and the short ones fill the gaps. A country's task takes much longer on
// the days its armies search for targets (0xEAB50: every third day, by the day number and the country's index,
// every day for a player-facing army), and longest at war, so on those days the moving average underestimates it and
// such a country can start late and finish last. parfor_pool hands the items to its threads in a permutation
// instead: the weight is the average, times kWarSearch on a search day at war and kSearch on a search day in peace,
// longest first, ties by the game's list position.
//
// Only the order in which the threads take the items changes: every index runs once, with the game's item function,
// as with the game's own claim on another machine.
#include <algorithm>
#include <cstdint>
#include <vector>

namespace sb::ai_order {

constexpr double kWarSearch = 3.0;
constexpr double kSearch = 1.5;

// The army search day of 0xEAB50: (year * 365 + day of year) % 3 == country index % 3.
inline bool SearchDay(std::int32_t days, std::int32_t country) noexcept {
    return days % 3 == country % 3;
}

inline double Weight(double average, bool searchDay, bool atWar) noexcept {
    if (!searchDay) return average;
    return average * (atWar ? kWarSearch : kSearch);
}

// The order: positions of weights, heaviest first, equal weights in list order. A NaN weight counts as 0.
inline void Order(const std::vector<double>& weights, std::vector<std::int32_t>& order) {
    const auto n = static_cast<std::int32_t>(weights.size());
    order.resize(static_cast<std::size_t>(n));
    for (std::int32_t i = 0; i < n; ++i) order[static_cast<std::size_t>(i)] = i;
    const auto key = [&](std::int32_t i) {
        const double w = weights[static_cast<std::size_t>(i)];
        return w == w ? w : 0.0;
    };
    std::stable_sort(order.begin(), order.end(), [&](std::int32_t a, std::int32_t b) { return key(a) > key(b); });
}

// Whether order holds each of 0 .. n - 1 once.
inline bool IsPermutation(const std::vector<std::int32_t>& order) {
    std::vector<bool> seen(order.size(), false);
    for (const std::int32_t i : order) {
        if (i < 0 || static_cast<std::size_t>(i) >= order.size() || seen[static_cast<std::size_t>(i)]) return false;
        seen[static_cast<std::size_t>(i)] = true;
    }
    return true;
}

}  // namespace sb::ai_order
