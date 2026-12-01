// border_pairs_core.hpp: Turn() and Bound() on a model of the pass of 0x7760B0 over 0x2D0B30. Each turn first
// refreshes its own country's border (the game's 0x2D0A00 at the start of 0x2D0B30), so a turn reads the old
// border of every country after it, and writes both cells of each pair with a value of the two borders, or
// 64000 for a country that does not count. The pass with the inner loop cut must leave the same rows as the
// whole pass, for random lists with repeated tags, countries that do not count and every length up to 40.
#include "../src/modules/border_pairs_core.hpp"

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <random>
#include <vector>

using namespace sb::border;

namespace {

struct World {
    std::vector<int> tag, fresh, border;
    std::vector<bool> counts;
    std::vector<std::vector<std::uint16_t>> row;  // per country, per tag
};

World Make(std::mt19937& rng, std::size_t n, int tags) {
    World w;
    for (std::size_t k = 0; k < n; ++k) {
        w.tag.push_back(static_cast<int>(rng() % tags));
        w.fresh.push_back(static_cast<int>(rng() % 1000));
        w.border.push_back(static_cast<int>(rng() % 1000));  // the border before the pass
        w.counts.push_back(rng() % 4 != 0);
        w.row.emplace_back(static_cast<std::size_t>(tags), static_cast<std::uint16_t>(rng() % 50000));
    }
    return w;
}

std::uint16_t Value(int a, int b) { return static_cast<std::uint16_t>((a * 31 + b * 17 + (a ^ b)) % 60000); }

// One call of 0x2D0B30 for index i with the inner loop ending at `bound`.
void Call(World& w, std::size_t i, std::int64_t bound) {
    w.border[i] = w.fresh[i];
    for (std::int64_t j = 1; j < bound; ++j) {
        const auto uj = static_cast<std::size_t>(j);
        if (w.tag[uj] == w.tag[i]) continue;
        // The other country is the one the tag table holds: the first of the list with that tag.
        std::size_t other = uj;
        for (std::size_t k = 0; k < w.tag.size(); ++k) {
            if (w.tag[k] == w.tag[uj]) {
                other = k;
                break;
            }
        }
        const std::uint16_t v = w.counts[other] ? Value(w.border[i], w.border[other]) : 64000;
        w.row[i][static_cast<std::size_t>(w.tag[uj])] = v;
        w.row[uj][static_cast<std::size_t>(w.tag[i])] = v;
    }
}

void TestModel() {
    std::mt19937 rng(11);
    for (int round = 0; round < 4000; ++round) {
        const std::size_t n = 1 + rng() % 40;
        const int tags = 1 + static_cast<int>(rng() % (2 * n + 1));
        const World start = Make(rng, n, tags);
        World whole = start, cut = start;
        std::vector<int> objects(n);
        std::vector<const void*> list;
        for (auto& o : objects) list.push_back(&o);
        Pass pass;
        for (std::size_t i = 0; i < n; ++i) {
            Call(whole, i, static_cast<std::int64_t>(n));
            const std::size_t turn = Turn(pass, list.data(), list.data() + n, list[i]);
            assert(turn == i);
            Call(cut, i, Bound(turn, static_cast<std::int64_t>(n)));
        }
        assert(!pass.open);
        assert(whole.row == cut.row);
    }
}

void TestTurn() {
    int a = 0, b = 0, c = 0, d = 0;
    const void* list[] = {&a, &b, &c};
    const void* other[] = {&a, &b, &c};
    Pass pass;
    // A call that does not start at index 0 has no turn.
    assert(Turn(pass, list, list + 3, &b) == kNoTurn);
    assert(Turn(pass, list, list + 3, &a) == 0);
    assert(Turn(pass, list, list + 3, &b) == 1);
    // Out of order: the pass closes, and the rest of it has no turn.
    assert(Turn(pass, list, list + 3, &d) == kNoTurn);
    assert(Turn(pass, list, list + 3, &c) == kNoTurn);
    // Another list (another vector, same countries): no turn.
    assert(Turn(pass, list, list + 3, &a) == 0);
    assert(Turn(pass, other, other + 3, &b) == kNoTurn);
    // A list of another length.
    assert(Turn(pass, list, list + 3, &a) == 0);
    assert(Turn(pass, list, list + 2, &b) == kNoTurn);
    // The last turn closes the pass.
    assert(Turn(pass, list, list + 3, &a) == 0);
    assert(Turn(pass, list, list + 3, &b) == 1);
    assert(Turn(pass, list, list + 3, &c) == 2);
    assert(!pass.open);
    assert(Turn(pass, list, list + 3, &c) == kNoTurn);
    // An empty list.
    assert(Turn(pass, list, list, &a) == kNoTurn);
    assert(Turn(pass, nullptr, nullptr, &a) == kNoTurn);
    // Bound: turn 0 and no turn keep the count, turn i cuts to i.
    assert(Bound(kNoTurn, 9) == 9);
    assert(Bound(0, 9) == 9);
    assert(Bound(1, 9) == 1);
    assert(Bound(8, 9) == 8);
    assert(Bound(12, 9) == 9);
}

}  // namespace

int main() {
    TestTurn();
    TestModel();
    std::puts("border_pairs: ok");
    return 0;
}
