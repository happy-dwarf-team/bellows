// timed_modifier_skip: the year of an end date against a 64-bit reference (the 32-bit wrap included), the boundary
// of the dates the prune never removes, and the skip against the prune's rule on random vectors: a fresh memo
// skips a call iff the prune would remove nothing that day, and stays a lower bound while entries are only removed.
// That the game's own arithmetic gives the same years is a lab test (all 2^32 end dates against the copied code).
#include "modules/timed_modifier_skip_core.hpp"

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <random>
#include <vector>

namespace {

namespace tms = sb::tms;

std::int64_t FloorDiv64(std::int64_t x, std::int64_t d) {
    const std::int64_t q = x / d;
    return (x % d != 0 && x < 0) ? q - 1 : q;
}

// The reference: the 32-bit wrapped shift, then one floor division by 24 * 365 hours.
std::int32_t YearReference(std::int32_t end) {
    const auto shifted = static_cast<std::int32_t>(static_cast<std::uint32_t>(end) + 0xFD63AA40u);
    return static_cast<std::int32_t>(FloorDiv64(shifted, 24 * 365));
}

struct Entry {
    unsigned char pad[0x44];
    std::int32_t end;
};

// The prune's rule: does it remove anything today?
bool PruneRemoves(const std::vector<Entry*>& v, std::int32_t today) {
    for (const Entry* e : v)
        if (tms::Removed(e->end, today)) return true;
    return false;
}

void PruneLikeTheGame(std::vector<Entry*>& v, std::int32_t today) {
    for (std::size_t i = v.size(); i-- > 0;)
        if (tms::Removed(v[i]->end, today)) v.erase(v.begin() + static_cast<std::ptrdiff_t>(i));
}

tms::Memo Take(const std::vector<Entry*>& v, std::uint32_t adds, std::uint32_t generation) {
    tms::Memo m;
    m.begin = v.data();
    m.end = v.data() + v.size();
    m.adds = adds;
    m.generation = generation;
    m.least = tms::MinExpiring(reinterpret_cast<const void* const*>(v.data()),
                               reinterpret_cast<const void* const*>(v.data() + v.size()), offsetof(Entry, end));
    m.valid = true;
    return m;
}

}  // namespace

int main() {
    // Years: every end date around the boundaries and the wrap, and a stride over the whole range.
    constexpr std::int32_t kYear0 = 43800000, kYear2 = kYear0 + 2 * 365 * 24;
    std::size_t years = 0;
    for (std::int64_t base : {std::int64_t{INT32_MIN}, std::int64_t{INT32_MIN} + kYear0, std::int64_t{-1}, std::int64_t{kYear0},
                              std::int64_t{kYear2}, std::int64_t{INT32_MAX} - 100000}) {
        for (std::int64_t d = -100000; d <= 100000; ++d) {
            const std::int64_t x = base + d;
            if (x < INT32_MIN || x > INT32_MAX) continue;
            const auto end = static_cast<std::int32_t>(x);
            assert(tms::Year(end) == YearReference(end));
            ++years;
        }
    }
    for (std::int64_t x = INT32_MIN; x <= INT32_MAX; x += 9973) {
        assert(tms::Year(static_cast<std::int32_t>(x)) == YearReference(static_cast<std::int32_t>(x)));
        ++years;
    }
    // The boundary: year 1 never expires, year 2 does; an end date far below year 0 never does, unless the 32-bit
    // shift wraps (the game's arithmetic, kept as it is).
    assert(!tms::CanExpire(kYear2 - 1) && tms::CanExpire(kYear2));
    assert(!tms::CanExpire(0) && !tms::CanExpire(-1) && !tms::CanExpire(kYear0));
    assert(tms::CanExpire(INT32_MIN));
    assert(tms::Removed(kYear2, kYear2 + 1) && !tms::Removed(kYear2, kYear2) && !tms::Removed(kYear2 - 1, INT32_MAX));

    // Skips on random vectors: permanent entries (end dates of year 0 or 1), near and far end dates.
    std::mt19937 rng(0x9F6FD0);
    const std::int32_t today0 = kYear0 + 1444 * 8760;
    std::uniform_int_distribution<int> kind(0, 9), len(0, 60), near(-48, 24 * 40);
    std::size_t skips = 0, runs = 0;
    for (int round = 0; round < 20000; ++round) {
        std::vector<Entry> store(64);
        std::vector<Entry*> v;
        const int n = len(rng);
        std::int32_t today = today0 + 24 * (round % 500);
        for (int i = 0; i < n; ++i) {
            const int k = kind(rng);
            store[i].end = k == 0 ? kYear0 + 8760 : k == 1 ? 0 : today + near(rng);
            v.push_back(&store[i]);
        }
        // The memo taken after the game's prune of today, then the next days with no insert.
        PruneLikeTheGame(v, today);
        tms::Memo m = Take(v, 2, 4);
        for (int day = 1; day <= 30; ++day) {
            today += 24;
            const bool skip = tms::CanSkip(m, v.data(), v.data() + v.size(), 2, 4, today);
            assert(skip == !PruneRemoves(v, today));
            if (skip) {
                ++skips;
                continue;
            }
            ++runs;
            PruneLikeTheGame(v, today);
            m = Take(v, 2, 4);
        }
        // A removal by another function keeps the old memo a lower bound, but the vector's end moved: not fresh.
        if (!v.empty()) {
            const tms::Memo before = Take(v, 2, 4);
            v.pop_back();
            assert(!tms::Fresh(before, v.data(), v.data() + v.size(), 2, 4));
            assert(before.least <= Take(v, 2, 4).least);
        }
    }

    // Freshness: an add running (odd), an add done, a load, another vector.
    std::vector<Entry> one(1);
    one[0].end = today0;
    std::vector<Entry*> v{&one[0]};
    const tms::Memo m = Take(v, 2, 4);
    const void* b = v.data();
    const void* e = v.data() + 1;
    assert(tms::Fresh(m, b, e, 2, 4));
    assert(!tms::Fresh(m, b, e, 3, 4) && !tms::Fresh(m, b, e, 4, 4) && !tms::Fresh(m, b, e, 2, 6));
    assert(!tms::Fresh(m, b, b, 2, 4) && !tms::Fresh(tms::Memo{}, b, e, 0, 0));
    assert(tms::CanSkip(m, b, e, 2, 4, today0) && !tms::CanSkip(m, b, e, 2, 4, today0 + 1));
    // An empty vector: nothing can expire.
    std::vector<Entry*> empty;
    assert(Take(empty, 0, 0).least == tms::kNone);

    std::printf("timed_modifier_skip ok (%zu years, %zu skips, %zu game runs)\n", years, skips, runs);
    return 0;
}
