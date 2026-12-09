// ai_order_core.hpp: the search day of 0xEAB50, the weights, and the order (a permutation, heaviest first, equal
// weights in list order, NaN as 0) on random lists.
#include "../src/modules/ai_order_core.hpp"

#include <cassert>
#include <cmath>
#include <cstdio>
#include <random>
#include <vector>

using namespace sb::ai_order;

namespace {

void TestSearchDay() {
    // 0xEAB50: (year * 365 + day of year) % 3 against the country index % 3.
    assert(SearchDay(1719 * 365 + 75, 0) == ((1719 * 365 + 75) % 3 == 0));
    int hits = 0;
    for (std::int32_t country = 0; country < 900; ++country) {
        for (std::int32_t days = 600000; days < 600003; ++days) hits += SearchDay(days, country) ? 1 : 0;
    }
    assert(hits == 900);  // each country searches on exactly one of three days
}

void TestWeight() {
    assert(Weight(2.0, false, true) == 2.0);
    assert(Weight(2.0, true, true) == 6.0);
    assert(Weight(2.0, true, false) == 3.0);
}

void TestOrder() {
    std::mt19937 rng(9122026);
    std::vector<double> w;
    std::vector<std::int32_t> order;
    for (int round = 0; round < 2000; ++round) {
        const int n = static_cast<int>(rng() % 700);
        w.assign(static_cast<std::size_t>(n), 0.0);
        for (double& x : w) {
            const unsigned k = rng() % 10;
            x = k == 0 ? std::nan("") : k == 1 ? 1.0 : static_cast<double>(rng() % 1000) / 7.0;
        }
        Order(w, order);
        assert(static_cast<int>(order.size()) == n);
        assert(IsPermutation(order));
        const auto key = [&](std::int32_t i) {
            const double x = w[static_cast<std::size_t>(i)];
            return std::isnan(x) ? 0.0 : x;
        };
        for (int k = 1; k < n; ++k) {
            const std::int32_t a = order[static_cast<std::size_t>(k - 1)], b = order[static_cast<std::size_t>(k)];
            assert(key(a) >= key(b));
            if (key(a) == key(b)) assert(a < b);
        }
    }
    // The game's list is already sorted by the averages: without search days the order stays the game's.
    w = {9.0, 7.0, 7.0, 3.0, 0.5};
    Order(w, order);
    assert((order == std::vector<std::int32_t>{0, 1, 2, 3, 4}));
    assert(!IsPermutation({0, 0, 1}));
    assert(!IsPermutation({0, 3, 1}));
    std::printf("ai_order: order checked on 2000 random lists\n");
}

}  // namespace

int main() {
    TestSearchDay();
    TestWeight();
    TestOrder();
    return 0;
}
