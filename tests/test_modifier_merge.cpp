// MergeFast against MergeReference (the game's loop written out): same entries, order, count,
// capacity and sequence of capacity changes, on random lists of every shape the game uses.
#include "../src/modules/modifier_merge_core.hpp"

#include <algorithm>
#include <cassert>
#include <cstdio>
#include <random>

namespace {

std::mt19937 g_rng(12345);

int Rand(int lo, int hi) { return std::uniform_int_distribution<int>(lo, hi)(g_rng); }

// A random id: mostly static, some dynamic, some 0x286, a few repeats come from the small range.
std::int32_t RandomId() {
    switch (Rand(0, 9)) {
    case 0: return sb::kModStaticEnd;
    case 1: case 2: case 3: return Rand(sb::kModStaticEnd + 1, sb::kModStaticEnd + 60);
    default: return Rand(0, sb::kModStaticEnd - 1);
    }
}

sb::VectorModList RandomDest(bool dense) {
    sb::VectorModList d;
    d.is_dense = dense;
    const int cap = dense ? sb::kModStaticEnd + Rand(0, 64) : Rand(0, 80);
    d.data.assign(2 * static_cast<std::size_t>(cap), 0);
    if (dense) {
        for (int j = 0; j < sb::kModStaticEnd; ++j) {
            d.data[2 * j] = Rand(0, 3) == 0 ? sb::kModStaticEnd : j;  // unset static slots hold 0x286
            d.data[2 * j + 1] = Rand(-50, 50);
        }
        d.n = sb::kModStaticEnd + Rand(0, cap - sb::kModStaticEnd);
        for (int j = sb::kModStaticEnd; j < d.n; ++j) {
            d.data[2 * j] = Rand(sb::kModStaticEnd + 1, sb::kModStaticEnd + 60);
            d.data[2 * j + 1] = Rand(-50, 50);
        }
    } else {
        d.n = Rand(0, cap);
        for (int j = 0; j < d.n; ++j) {
            d.data[2 * j] = RandomId();
            d.data[2 * j + 1] = Rand(-50, 50);
        }
    }
    return d;
}

std::vector<std::int32_t> RandomSource(bool dense, int count) {
    std::vector<std::int32_t> s(2 * static_cast<std::size_t>(count));
    for (int i = 0; i < count; ++i) {
        s[2 * i] = dense && i < sb::kModStaticEnd ? i : RandomId();
        s[2 * i + 1] = Rand(-1000, 1000);
    }
    return s;
}

bool Same(const sb::VectorModList& a, const sb::VectorModList& b) {
    return a.n == b.n && a.data == b.data && a.growths == b.growths;
}

}  // namespace

int main() {
    sb::ModIndex index;
    int compared = 0;
    for (int round = 0; round < 4000; ++round) {
        const bool destDense = Rand(0, 1) == 1;
        const bool srcDense = Rand(0, 1) == 1;
        const int count = srcDense ? sb::kModStaticEnd + Rand(1, 60) : Rand(1, 120);
        const std::vector<std::int32_t> entries = RandomSource(srcDense, count);
        const sb::ModSource src{srcDense, entries.data(), count};
        sb::VectorModList ref = RandomDest(destDense);
        sb::VectorModList fast = ref;
        if (!sb::MergeFastApplies(fast, src)) continue;
        sb::MergeReference(ref, src);
        sb::MergeFast(fast, src, index);
        assert(Same(ref, fast));
        ++compared;
    }
    assert(compared > 3000);

    // The game's capacity rule: 0 -> 1 -> 2 -> 4 ... and count + 1 when doubling is not enough.
    {
        sb::VectorModList d;
        const std::int32_t e[] = {700, 1, 701, 2, 702, 3};
        sb::MergeFast(d, {false, e, 3}, index);
        assert(d.n == 3 && (d.growths == std::vector<std::int32_t>{1, 2, 4}));
    }
    // A repeated source id is added to the entry appended by its first occurrence.
    {
        sb::VectorModList d;
        const std::int32_t e[] = {700, 5, 700, 7};
        sb::MergeFast(d, {false, e, 2}, index);
        assert(d.n == 1 && d.data[0] == 700 && d.data[1] == 12);
    }
    // Ids the index does not cover, and a dense destination with a dynamic id below 0x286, go to the game.
    {
        sb::VectorModList d;
        const std::int32_t negative[] = {-3, 1};
        assert(!sb::MergeFastApplies(d, {false, negative, 1}));
        const std::int32_t large[] = {sb::kModMaxId, 1};
        assert(!sb::MergeFastApplies(d, {false, large, 1}));
        sb::VectorModList dense = RandomDest(true);
        dense.data[2 * 7] = 900;
        const std::int32_t one[] = {1, 1};
        assert(!sb::MergeFastApplies(dense, {false, one, 1}));
    }
    // A dense destination with fewer than 0x286 entries: an appended dynamic id sits in a static id's slot,
    // which the in-place write of that static id then overwrites. The game scans again and appends the
    // dynamic id once more; an index would still point at the overwritten slot. Such a call goes to the game.
    {
        sb::VectorModList d;
        d.is_dense = true;
        d.data.assign(2 * static_cast<std::size_t>(sb::kModStaticEnd + 8), 0);
        d.n = 3;
        for (int j = 0; j < 3; ++j) d.data[2 * j] = j;
        const std::int32_t e[] = {1000, 1, 3, 10, 1000, 100};
        const sb::ModSource src{false, e, 3};
        assert(!sb::MergeFastApplies(d, src));
        sb::VectorModList ref = d;
        sb::MergeReference(ref, src);
        assert(ref.n == 5 && ref.data[2 * 3] == 3 && ref.data[2 * 4] == 1000 && ref.data[2 * 4 + 1] == 100);
    }
    // ScanWork counts the scans of the entries appended during the call: 700 new ids into an empty list.
    {
        sb::VectorModList d;
        std::vector<std::int32_t> e;
        for (int i = 0; i < 700; ++i) e.insert(e.end(), {1000 + i, 1});
        assert(sb::ScanWork(d, {false, e.data(), 700}) == 700LL * 699 / 2);
        std::int32_t id = 0;
        const std::int32_t bad[] = {5, 1, -9, 1};
        assert(sb::FirstUncoveredId({false, bad, 2}, &id) && id == -9);
        // A source without entries is left to the game's function, which reads it; Bellows does not.
        assert(sb::ScanWork(d, {false, nullptr, 700}) == 0);
    }
    // The index survives generation wrap-around.
    {
        index.generation = 0xFFFFFFFFu;
        sb::VectorModList d;
        const std::int32_t e[] = {800, 1};
        sb::MergeFast(d, {false, e, 1}, index);
        sb::MergeFast(d, {false, e, 1}, index);
        assert(d.n == 1 && d.data[1] == 2 && index.generation == 2);
    }
    // MergeDense against MergeReference: dense sources with placeholders, stray ids in their static slots
    // (another static id, a dynamic id, a repeat), dynamic tails; dense destinations with and without
    // dynamic ids in static slots, short counts and full capacities, values that wrap.
    int dense = 0;
    for (int round = 0; round < 6000; ++round) {
        const int count = sb::kModStaticEnd + Rand(0, 40);
        std::vector<std::int32_t> entries(2 * static_cast<std::size_t>(count));
        const int stray = Rand(0, 3);  // 0: a clean source
        for (int i = 0; i < count; ++i) {
            std::int32_t id = i < sb::kModStaticEnd ? (Rand(0, 2) == 0 ? sb::kModStaticEnd : i)
                                                    : Rand(sb::kModStaticEnd + 1, sb::kModStaticEnd + 30);
            if (stray != 0 && Rand(0, 60) == 0) id = RandomId();
            entries[2 * i] = id;
            entries[2 * i + 1] = Rand(0, 20) == 0 ? (Rand(0, 1) ? 0x7FFFFFF0 : -0x7FFFFFF0) : Rand(-1000, 1000);
        }
        const sb::ModSource src{true, entries.data(), count};
        sb::VectorModList ref = RandomDest(true);
        if (Rand(0, 4) == 0) ref.data[2 * Rand(0, sb::kModStaticEnd - 1)] = Rand(sb::kModStaticEnd + 1, sb::kModStaticEnd + 30);
        if (Rand(0, 6) == 0) ref.n = Rand(0, sb::kModStaticEnd);  // a short count; the buffer still holds the slots
        if (Rand(0, 3) == 0) ref.data.resize(2 * static_cast<std::size_t>(ref.n));  // full: the next append grows
        if (ref.capacity() < sb::kModStaticEnd) ref.data.resize(2 * static_cast<std::size_t>(sb::kModStaticEnd), 0);
        sb::VectorModList fast = ref;
        assert(sb::MergeDenseApplies(fast, src));
        sb::MergeReference(ref, src);
        sb::MergeDense(fast, src);
        assert(Same(ref, fast));
        ++dense;
    }
    // What MergeDense leaves to the game: a negative id, a sparse side, a short source, a short buffer.
    {
        sb::VectorModList d = RandomDest(true);
        std::vector<std::int32_t> e(2 * static_cast<std::size_t>(sb::kModStaticEnd + 3));
        for (int i = 0; i < sb::kModStaticEnd + 3; ++i) e[2 * i] = i < sb::kModStaticEnd ? i : 700;
        const sb::ModSource ok{true, e.data(), sb::kModStaticEnd + 3};
        assert(sb::MergeDenseApplies(d, ok));
        e[2 * (sb::kModStaticEnd + 2)] = -5;
        assert(!sb::MergeDenseApplies(d, ok));
        e[2 * (sb::kModStaticEnd + 2)] = 700;
        e[2 * 17] = -1;
        assert(!sb::MergeDenseApplies(d, ok));
        e[2 * 17] = 17;
        e[2 * 17 + 1] = -1;  // a negative value is fine
        assert(sb::MergeDenseApplies(d, ok));
        assert(!sb::MergeDenseApplies(d, {false, e.data(), sb::kModStaticEnd + 3}));
        assert(!sb::MergeDenseApplies(d, {true, e.data(), sb::kModStaticEnd - 1}));
        assert(!sb::MergeDenseApplies(d, {true, nullptr, sb::kModStaticEnd + 3}));
        sb::VectorModList sparse = RandomDest(false);
        assert(!sb::MergeDenseApplies(sparse, ok));
        d.data.resize(2 * static_cast<std::size_t>(sb::kModStaticEnd - 1));
        d.n = std::min(d.n, sb::kModStaticEnd - 1);
        assert(!sb::MergeDenseApplies(d, ok));
    }
    // FirstSlot is the game's scan: the first entry with the id, in lanes of ids only.
    {
        const std::int32_t e[] = {1, 900, 900, 5, 3, 900, 900, 7, 900, 1};
        assert(sb::FirstSlot(e, 5, 900) == 1);  // entry 0's value is 900, not its id
        assert(sb::FirstSlot(e, 5, 7) == -1);
        assert(sb::FirstSlot(e, 4, 900) == 1 && sb::FirstSlot(e, 1, 900) == -1);
    }
    // 0x8EA730: the value is negated before the add or the append, with 32-bit wrapping (INT_MIN stays INT_MIN).
    {
        sb::VectorModList d;
        const std::int32_t e[] = {700, 5, 701, INT32_MIN, 700, -2};
        sb::MergeReference<true>(d, {false, e, 3});
        assert(d.n == 2 && d.data[0] == 700 && d.data[1] == -3 && d.data[2] == 701 && d.data[3] == INT32_MIN);
        sb::VectorModList dense = RandomDest(true);
        const std::int32_t before = dense.data[2 * 9 + 1];
        const std::int32_t one[] = {9, 4};
        sb::MergeReference<true>(dense, {false, one, 1});
        assert(dense.data[2 * 9] == 9 && dense.data[2 * 9 + 1] == before - 4);
    }
    // MergeFast and MergeDense subtracting, against MergeReference<true>.
    int subtracted = 0;
    for (int round = 0; round < 3000; ++round) {
        const bool destDense = Rand(0, 1) == 1;
        const bool srcDense = Rand(0, 1) == 1;
        const int count = srcDense ? sb::kModStaticEnd + Rand(1, 60) : Rand(1, 120);
        std::vector<std::int32_t> entries = RandomSource(srcDense, count);
        if (Rand(0, 9) == 0) entries[2 * Rand(0, count - 1) + 1] = INT32_MIN;
        const sb::ModSource src{srcDense, entries.data(), count};
        sb::VectorModList ref = RandomDest(destDense);
        sb::VectorModList fast = ref;
        sb::MergeReference<true>(ref, src);
        if (srcDense && destDense && sb::MergeDenseApplies(fast, src)) {
            sb::MergeDense<true>(fast, src);
        } else if (sb::MergeFastApplies(fast, src)) {
            sb::MergeFast<true>(fast, src, index);
        } else {
            continue;
        }
        assert(Same(ref, fast));
        ++subtracted;
    }
    assert(subtracted > 2000);
    // MergeScan (the small calls) against MergeReference, adding and subtracting: sparse and dense lists of every
    // size, short dense destinations (appends land in static slots), dynamic ids in static slots, ids past the
    // index's range, repeated ids, full buffers, wrapping values.
    int scanned = 0;
    for (int round = 0; round < 20000; ++round) {
        const bool sub = Rand(0, 1) == 1;
        const bool destDense = Rand(0, 1) == 1;
        const bool srcDense = Rand(0, 3) == 0;
        const int count = srcDense ? sb::kModStaticEnd + Rand(0, 20) : Rand(0, Rand(0, 1) ? 8 : 60);
        std::vector<std::int32_t> entries = RandomSource(srcDense, count);
        for (int i = 0; i < count; ++i) {
            if (Rand(0, 30) == 0) entries[2 * i] = sb::kModMaxId + Rand(0, 5);
            if (Rand(0, 40) == 0) entries[2 * i + 1] = Rand(0, 1) ? INT32_MIN : 0x7FFFFFFF;
        }
        const sb::ModSource src{srcDense, entries.data(), count};
        sb::VectorModList ref = RandomDest(destDense);
        if (destDense && Rand(0, 4) == 0) ref.data[2 * Rand(0, sb::kModStaticEnd - 1)] = Rand(sb::kModStaticEnd + 1, sb::kModStaticEnd + 60);
        if (destDense && Rand(0, 5) == 0) ref.n = Rand(0, sb::kModStaticEnd);
        if (Rand(0, 3) == 0) ref.data.resize(2 * static_cast<std::size_t>(ref.n));  // full: the next append grows
        if (destDense && ref.capacity() < sb::kModStaticEnd) ref.data.resize(2 * static_cast<std::size_t>(sb::kModStaticEnd), 0);
        sb::VectorModList fast = ref;
        const sb::ModSurvey survey = sb::Survey(fast, src);
        assert(!survey.negative);
        assert(sb::SurveyWork(fast, survey) == sb::ScanWork(fast, src));
        if (sub) {
            sb::MergeReference<true>(ref, src);
            sb::MergeScan<true>(fast, src, survey.scanned);
        } else {
            sb::MergeReference(ref, src);
            sb::MergeScan(fast, src, survey.scanned);
        }
        assert(Same(ref, fast));
        ++scanned;
    }
    // A dense destination whose static slots are clean: the scans start at 0x286 and still find the dynamic ids.
    {
        sb::VectorModList d = RandomDest(true);
        for (int j = 0; j < sb::kModStaticEnd; ++j) d.data[2 * j] = j;
        d.data.resize(2 * static_cast<std::size_t>(d.n));
        const std::int32_t e[] = {900, 1, 3, 2, 901, 3, 900, 4};
        const sb::ModSource src{false, e, 4};
        sb::VectorModList ref = d;
        sb::MergeReference(ref, src);
        const sb::ModSurvey survey = sb::Survey(d, src);
        assert(survey.scanned == 3 && !survey.negative);
        sb::MergeScan(d, src, survey.scanned);
        assert(Same(ref, d));
        const std::int32_t negative[] = {5, 1, -1, 1};
        assert(sb::Survey(d, {false, negative, 2}).negative);
    }
    std::printf("modifier_merge ok (%d random merges compared, %d dense, %d subtracted, %d small)\n", compared, dense,
                subtracted, scanned);
    return 0;
}
