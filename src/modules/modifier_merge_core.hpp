#pragma once

// modifier_merge (lab docs/simulation-profile.md, "Tick miesięczny"): 0x8EA420 adds the (id, value)
// entries of one modifier list to another. A list keeps its entries as int32 pairs at +0x58, the
// capacity at +0x60, the count at +0x64, and a byte at +0x10 that marks a dense list, where the entry
// of each static id 0..0x285 sits at index id. For every source entry the game
//   - reads the value (from the source's slot `id` when the source is dense and id <= 0x286),
//   - skips id 0x286,
//   - into a dense destination adds a static id in place (and writes the id into that slot),
//   - otherwise scans the whole destination for the first entry with that id and adds to it, or
//     appends the entry, doubling the capacity when it is full,
// and at the end records the source in a vector at +0x38. The scan makes one call O(n * m): the
// monthly ranking of the countries counts every fleet's cannons, which adds the country's dense list
// (about 700 entries) to the fleet's sparse list.
//
// 0x8EA730, its twin, subtracts one list from another: the same loop, with the value read from the source
// negated (a 32-bit negation, so INT_MIN stays INT_MIN) before it is added in place or appended. Every
// merge below takes kSub for it.
//
// MergeFast does the same with an index of the destination's ids, so each lookup is O(1), and gives the
// same entries in the same order, the same values, count and capacity, and the same sequence of
// capacity changes. When an input is outside what the index covers it returns false before changing
// anything, and the caller runs the game's function. MergeScan is the game's loop with its scan eight
// entries per SSE2 step, for the calls too small for an index. MergeReference is the game's loop written
// out, for the tests and the verify mode. Plain data, no Windows calls.

#include <cstdint>
#include <emmintrin.h>
#include <vector>

namespace sb {

constexpr std::size_t kModDense = 0x10;
constexpr std::size_t kModEntries = 0x58;
constexpr std::size_t kModCapacity = 0x60;
constexpr std::size_t kModCount = 0x64;
constexpr std::int32_t kModStaticEnd = 0x286;  // static ids are 0..0x285; id 0x286 is skipped
constexpr std::int32_t kModMaxId = 1 << 16;    // ids the index covers

// The source as the game reads it: the count once at the start, the entries as they are.
struct ModSource {
    bool dense = false;
    const std::int32_t* entries = nullptr;
    std::int32_t count = 0;
};

// Index of a destination's ids for one call: slot of the first entry with each id, valid when the
// stamp equals the current generation. One per thread.
struct ModIndex {
    std::vector<std::uint32_t> stamp = std::vector<std::uint32_t>(kModMaxId, 0);
    std::vector<std::int32_t> slot = std::vector<std::int32_t>(kModMaxId, 0);
    std::uint32_t generation = 0;

    void Next() {
        if (++generation == 0) {
            std::fill(stamp.begin(), stamp.end(), 0u);
            generation = 1;
        }
    }
};

inline std::int32_t Add32(std::int32_t a, std::int32_t b) noexcept {
    return static_cast<std::int32_t>(static_cast<std::uint32_t>(a) + static_cast<std::uint32_t>(b));
}

// The value the game adds for source entry i: 0x8EA420 adds it, 0x8EA730 adds its 32-bit negation.
template <bool kSub = false> std::int32_t SourceValue(const ModSource& src, std::int32_t i, std::int32_t id) noexcept {
    const std::int32_t v = src.dense && id <= kModStaticEnd ? src.entries[2 * static_cast<std::int64_t>(id) + 1]
                                                            : src.entries[2 * static_cast<std::int64_t>(i) + 1];
    if constexpr (kSub) return static_cast<std::int32_t>(0u - static_cast<std::uint32_t>(v));
    return v;
}

// Appends (id, value) to the destination, growing it the way the game does. L has
// entries(), count(), capacity(), set_count(n) and grow(new_capacity), which moves the entries.
template <class L> void Append(L& dest, std::int32_t id, std::int32_t value) {
    const std::int32_t count = dest.count();
    if (count + 1 > dest.capacity()) {
        const std::int32_t doubled = dest.capacity() * 2;
        dest.grow(count + 1 > doubled ? count + 1 : doubled);
    }
    std::int32_t* e = dest.entries();
    e[2 * static_cast<std::int64_t>(count)] = id;
    e[2 * static_cast<std::int64_t>(count) + 1] = value;
    dest.set_count(count + 1);
}

// The game's loop (without recording the source). The source must not be the destination.
template <bool kSub = false, class L> void MergeReference(L& dest, const ModSource& src) {
    for (std::int32_t i = 0; i < src.count; ++i) {
        const std::int32_t id = src.entries[2 * static_cast<std::int64_t>(i)];
        const std::int32_t value = SourceValue<kSub>(src, i, id);
        if (id == kModStaticEnd) continue;
        if (dest.dense() && id < kModStaticEnd) {
            std::int32_t* e = dest.entries();
            e[2 * static_cast<std::int64_t>(id)] = id;
            e[2 * static_cast<std::int64_t>(id) + 1] = Add32(e[2 * static_cast<std::int64_t>(id) + 1], value);
            continue;
        }
        std::int32_t* e = dest.entries();
        const std::int32_t count = dest.count();
        std::int32_t j = 0;
        while (j < count && e[2 * static_cast<std::int64_t>(j)] != id) ++j;
        if (j < count) {
            e[2 * static_cast<std::int64_t>(j) + 1] = Add32(e[2 * static_cast<std::int64_t>(j) + 1], value);
        } else {
            Append(dest, id, value);
        }
    }
}

// Whether MergeFast covers this call: every source id in [0, kModMaxId) (a dense destination then
// never gets an in-place write at a negative slot), and a dense destination with at least 0x286
// entries and no slot below 0x286 holding an id the scans could look for (above 0x286; 0x286 itself
// is never looked for). With fewer entries an appended id lands in a static id's slot, where that
// id's in-place write would replace it behind the index's back. Reads only.
template <class L> bool MergeFastApplies(const L& dest, const ModSource& src) {
    if (src.entries == nullptr || src.count <= 0) return false;
    for (std::int32_t i = 0; i < src.count; ++i) {
        const std::int32_t id = src.entries[2 * static_cast<std::int64_t>(i)];
        if (id < 0 || id >= kModMaxId) return false;
    }
    if (dest.dense()) {
        if (dest.count() < kModStaticEnd) return false;
        const std::int32_t* e = dest.entries();
        for (std::int32_t j = 0; j < kModStaticEnd; ++j) {
            if (e[2 * static_cast<std::int64_t>(j)] > kModStaticEnd) return false;
        }
    }
    return true;
}

// The first source id outside [0, kModMaxId), for the module's counters.
inline bool FirstUncoveredId(const ModSource& src, std::int32_t* id) {
    for (std::int32_t i = 0; i < src.count; ++i) {
        const std::int32_t v = src.entries[2 * static_cast<std::int64_t>(i)];
        if (v < 0 || v >= kModMaxId) return *id = v, true;
    }
    return false;
}

// The first id above 0x286 in a dense destination's slots below 0x286, for the module's counters.
template <class L> bool FirstDynamicStaticSlot(const L& dest, std::int32_t* id) {
    const std::int32_t* e = dest.entries();
    const std::int32_t end = dest.count() < kModStaticEnd ? dest.count() : kModStaticEnd;
    for (std::int32_t j = 0; j < end; ++j) {
        if (e[2 * static_cast<std::int64_t>(j)] > kModStaticEnd) return *id = e[2 * static_cast<std::int64_t>(j)], true;
    }
    return false;
}

// Upper bound of the entries the game's scans would compare (each scan looks at the whole destination,
// which grows by at most one per scanned entry): the caller compares it with a threshold, below which
// the game's own loop is as fast.
template <class L> std::int64_t ScanWork(const L& dest, const ModSource& src) {
    if (src.entries == nullptr) return 0;  // the game's function reads it, not Bellows
    std::int64_t scanned = 0;
    for (std::int32_t i = 0; i < src.count; ++i) {
        const std::int32_t id = src.entries[2 * static_cast<std::int64_t>(i)];
        if (id != kModStaticEnd && (!dest.dense() || id >= kModStaticEnd)) ++scanned;
    }
    return scanned * dest.count() + scanned * (scanned - 1) / 2;
}

// MergeReference with an index. Call only when MergeFastApplies.
template <bool kSub = false, class L> void MergeFast(L& dest, const ModSource& src, ModIndex& index) {
    index.Next();
    const std::uint32_t gen = index.generation;
    {
        const std::int32_t* e = dest.entries();
        const std::int32_t count = dest.count();
        for (std::int32_t j = 0; j < count; ++j) {
            const std::int32_t id = e[2 * static_cast<std::int64_t>(j)];
            if (id < 0 || id >= kModMaxId || index.stamp[id] == gen) continue;  // only the first entry counts
            index.stamp[id] = gen;
            index.slot[id] = j;
        }
    }
    for (std::int32_t i = 0; i < src.count; ++i) {
        const std::int32_t id = src.entries[2 * static_cast<std::int64_t>(i)];
        const std::int32_t value = SourceValue<kSub>(src, i, id);
        if (id == kModStaticEnd) continue;
        std::int32_t* e = dest.entries();
        if (dest.dense() && id < kModStaticEnd) {
            // Slots below 0x286 hold static ids or 0x286 (MergeFastApplies), which the scans never look for.
            e[2 * static_cast<std::int64_t>(id)] = id;
            e[2 * static_cast<std::int64_t>(id) + 1] = Add32(e[2 * static_cast<std::int64_t>(id) + 1], value);
            continue;
        }
        if (index.stamp[id] == gen) {
            const std::int64_t j = index.slot[id];
            e[2 * j + 1] = Add32(e[2 * j + 1], value);
            continue;
        }
        const std::int32_t at = dest.count();
        Append(dest, id, value);
        index.stamp[id] = gen;
        index.slot[id] = at;
    }
}

// --- Dense into dense (modifier_merge_dense) ---------------------------------------------------------
//
// Most of a country's full modifier calculation adds each owned province's modifier list to the country's:
// both lists are dense, so the source holds 0x286 static slots (slot i holds id i, or 0x286 when unset)
// and perhaps dynamic ids after them. The game's loop walks every slot with a compare and a branch each,
// and adds most of them in place. MergeDense does the same walk eight entries at a time with SSE2 where
// every id of the step is its own slot or 0x286, and runs the game's loop body for any other entry, in
// the source's order: the same in-place writes (id and value) to the same slots, the same scans from the
// first destination entry for a non-static id, the same appends and capacity changes. Additions wrap as
// the game's 32-bit adds do, and in-place adds to distinct slots of one step commute with nothing else.

// Whether MergeDense covers this call: a dense source with its static slots (the value of a static id is
// read from its slot), no negative id (the game would read and write before the lists), and a dense
// destination whose buffer holds the static slots it writes in place. Reads only the source's ids.
template <class L> bool MergeDenseApplies(const L& dest, const ModSource& src) {
    if (!src.dense || !dest.dense() || src.entries == nullptr || src.count < kModStaticEnd) return false;
    if (dest.capacity() < kModStaticEnd || dest.entries() == nullptr) return false;
    const std::int64_t n = src.count;
    std::int64_t i = 0;
    __m128i acc = _mm_setzero_si128();
    for (; i + 2 <= n; i += 2) acc = _mm_or_si128(acc, _mm_loadu_si128(reinterpret_cast<const __m128i*>(src.entries + 2 * i)));
    if (_mm_movemask_ps(_mm_castsi128_ps(acc)) & 0x5) return false;  // an id lane had its sign bit set
    for (; i < n; ++i)
        if (src.entries[2 * i] < 0) return false;
    return true;
}

// The slot of the first destination entry with this id among the first n, or -1: the game's scan.
inline std::int64_t FirstSlot(const std::int32_t* e, std::int64_t n, std::int32_t id) {
    std::int64_t i = 0;
    const __m128i key = _mm_set1_epi32(id);
    for (; i + 8 <= n; i += 8) {
        const auto* p = reinterpret_cast<const __m128i*>(e + 2 * i);
        const __m128i any = _mm_or_si128(
            _mm_or_si128(_mm_cmpeq_epi32(_mm_loadu_si128(p), key), _mm_cmpeq_epi32(_mm_loadu_si128(p + 1), key)),
            _mm_or_si128(_mm_cmpeq_epi32(_mm_loadu_si128(p + 2), key), _mm_cmpeq_epi32(_mm_loadu_si128(p + 3), key)));
        if (_mm_movemask_ps(_mm_castsi128_ps(any)) & 0x5) break;  // an id lane matched: walk the step in order
    }
    for (; i < n; ++i)
        if (e[2 * i] == id) return i;
    return -1;
}

// Whether no slot below 0x286 of a destination with at least 0x286 entries holds an id above 0x286. Then
// a scan for an id above 0x286 finds nothing below slot 0x286, and stays so for the rest of the call: the
// in-place writes store ids below 0x286, and appends land at the count, which is at least 0x286.
template <class L> bool StaticSlotsClean(const L& dest) {
    if (dest.count() < kModStaticEnd) return false;
    const std::int32_t* e = dest.entries();
    const __m128i top = _mm_set1_epi32(kModStaticEnd);
    __m128i bad = _mm_setzero_si128();
    std::int64_t j = 0;
    for (; j + 2 <= kModStaticEnd; j += 2)
        bad = _mm_or_si128(bad, _mm_cmpgt_epi32(_mm_loadu_si128(reinterpret_cast<const __m128i*>(e + 2 * j)), top));
    return (_mm_movemask_ps(_mm_castsi128_ps(bad)) & 0x5) == 0;  // 0x286 is even: no slot left over
}

// The game's loop body for source entry i of a dense source (MergeReference, one entry). scanFrom is -1
// until the first scan, then the slot the scans may start at (0, or 0x286 when StaticSlotsClean).
template <bool kSub = false, class L> void MergeDenseEntry(L& dest, const ModSource& src, std::int64_t i, std::int64_t& scanFrom) {
    const std::int32_t id = src.entries[2 * i];
    if (id == kModStaticEnd) return;
    const std::int32_t value = SourceValue<kSub>(src, static_cast<std::int32_t>(i), id);  // the source is dense
    std::int32_t* e = dest.entries();
    if (id < kModStaticEnd) {  // the destination is dense
        e[2 * static_cast<std::int64_t>(id)] = id;
        e[2 * static_cast<std::int64_t>(id) + 1] = Add32(e[2 * static_cast<std::int64_t>(id) + 1], value);
        return;
    }
    if (scanFrom < 0) scanFrom = StaticSlotsClean(dest) ? kModStaticEnd : 0;
    std::int64_t j = FirstSlot(e + 2 * scanFrom, dest.count() - scanFrom, id);
    if (j >= 0) j += scanFrom;
    if (j >= 0) {
        e[2 * j + 1] = Add32(e[2 * j + 1], value);
    } else {
        Append(dest, id, value);
    }
}

// MergeReference for a call MergeDenseApplies covers.
template <bool kSub = false, class L> void MergeDense(L& dest, const ModSource& src) {
    const std::int64_t n = src.count;
    const std::int32_t* s = src.entries;
    const __m128i placeholder = _mm_set1_epi32(kModStaticEnd);
    const __m128i valueLanes = _mm_set_epi32(-1, 0, -1, 0);
    const __m128i idLanes = _mm_set_epi32(0, -1, 0, -1);
    const __m128i step = _mm_set_epi32(0, 8, 0, 8);
    // The ids each pair would have in its own slot (value lanes 0, which the masks below never use).
    __m128i slot[4] = {_mm_set_epi32(0, 1, 0, 0), _mm_set_epi32(0, 3, 0, 2), _mm_set_epi32(0, 5, 0, 4),
                       _mm_set_epi32(0, 7, 0, 6)};
    std::int64_t scanFrom = -1;
    std::int64_t i = 0;
    for (; i + 8 <= kModStaticEnd; i += 8) {  // n >= 0x286, so the static slots are all in the source
        const auto* p = reinterpret_cast<const __m128i*>(s + 2 * i);
        __m128i v[4], own[4];
        __m128i ok = _mm_set1_epi32(-1);
        for (int k = 0; k < 4; ++k) {
            v[k] = _mm_loadu_si128(p + k);
            own[k] = _mm_cmpeq_epi32(v[k], slot[k]);
            ok = _mm_and_si128(ok, _mm_or_si128(own[k], _mm_cmpeq_epi32(v[k], placeholder)));
            slot[k] = _mm_add_epi32(slot[k], step);
        }
        if ((_mm_movemask_ps(_mm_castsi128_ps(ok)) & 0x5) != 0x5) {
            for (std::int64_t t = i; t < i + 8; ++t) MergeDenseEntry<kSub>(dest, src, t, scanFrom);
            continue;
        }
        // Each pair whose id is its slot: (id, destination value + source value); a placeholder pair: as it was.
        // Subtracting: (id, destination value + (0 - source value)), the id lanes kept.
        auto* q = reinterpret_cast<__m128i*>(dest.entries() + 2 * i);
        for (int k = 0; k < 4; ++k) {
            const __m128i pair = _mm_shuffle_epi32(own[k], _MM_SHUFFLE(2, 2, 0, 0));
            const __m128i d = _mm_loadu_si128(q + k);
            __m128i add = v[k];
            if constexpr (kSub) add = _mm_sub_epi32(_mm_and_si128(v[k], idLanes), _mm_and_si128(v[k], valueLanes));
            const __m128i sum = _mm_add_epi32(_mm_and_si128(d, valueLanes), add);
            _mm_storeu_si128(q + k, _mm_or_si128(_mm_and_si128(pair, sum), _mm_andnot_si128(pair, d)));
        }
    }
    for (; i < n; ++i) MergeDenseEntry<kSub>(dest, src, i, scanFrom);
}

// --- Small calls (MergeScan) --------------------------------------------------------------------------
//
// Most calls are small: a contributor's few modifiers into a country's dense list, a unit's or a building's
// list into a short sparse one. The game's loop then costs its in-place adds and, for every other id, a
// scan of the destination from its first entry, one compare and branch per entry. MergeScan runs the same
// loop body in the source's order and finds the same first entry with FirstSlot, eight entries per step;
// in a dense destination it starts the scans at slot 0x286 when StaticSlotsClean holds (checked once, and
// only when the call scans more than once, since the check costs about one scan). The same in-place
// writes, adds, appends and capacity changes as MergeReference.

// What the hook needs to know about a call before it changes anything: the entries the game would scan
// (ScanWork's count), and whether a source id is negative (into a dense list the game would write before
// the buffer; such a call stays the game's).
struct ModSurvey {
    std::int32_t scanned = 0;
    bool negative = false;
};

template <class L> ModSurvey Survey(const L& dest, const ModSource& src) {
    ModSurvey s;
    const bool dense = dest.dense();
    for (std::int32_t i = 0; i < src.count; ++i) {
        const std::int32_t id = src.entries[2 * static_cast<std::int64_t>(i)];
        s.negative |= id < 0;
        s.scanned += id != kModStaticEnd && (!dense || id >= kModStaticEnd);
    }
    return s;
}

// ScanWork from a survey: the entries the game's scans would compare at most.
template <class L> std::int64_t SurveyWork(const L& dest, const ModSurvey& s) {
    const std::int64_t k = s.scanned;
    return k * dest.count() + k * (k - 1) / 2;
}

// MergeReference for a source without negative ids. scanned is Survey's count.
template <bool kSub = false, class L> void MergeScan(L& dest, const ModSource& src, std::int32_t scanned) {
    const bool dense = dest.dense();
    std::int64_t scanFrom = -1;
    for (std::int32_t i = 0; i < src.count; ++i) {
        const std::int32_t id = src.entries[2 * static_cast<std::int64_t>(i)];
        const std::int32_t value = SourceValue<kSub>(src, i, id);
        if (id == kModStaticEnd) continue;
        std::int32_t* e = dest.entries();
        if (dense && id < kModStaticEnd) {
            e[2 * static_cast<std::int64_t>(id)] = id;
            e[2 * static_cast<std::int64_t>(id) + 1] = Add32(e[2 * static_cast<std::int64_t>(id) + 1], value);
            continue;
        }
        if (scanFrom < 0) scanFrom = dense && scanned > 1 && StaticSlotsClean(dest) ? kModStaticEnd : 0;
        std::int64_t j = FirstSlot(e + 2 * scanFrom, dest.count() - scanFrom, id);
        if (j >= 0) {
            j += scanFrom;
            e[2 * j + 1] = Add32(e[2 * j + 1], value);
        } else {
            Append(dest, id, value);
        }
    }
}

// A destination in a std::vector, with the game's capacity rule; for the tests and the verify mode.
struct VectorModList {
    bool is_dense = false;
    std::vector<std::int32_t> data;  // 2 * capacity ints
    std::int32_t n = 0;
    std::vector<std::int32_t> growths;  // capacities in the order grow() set them

    bool dense() const { return is_dense; }
    std::int32_t* entries() { return data.data(); }
    const std::int32_t* entries() const { return data.data(); }
    std::int32_t count() const { return n; }
    std::int32_t capacity() const { return static_cast<std::int32_t>(data.size() / 2); }
    void set_count(std::int32_t c) { n = c; }
    void grow(std::int32_t cap) {
        data.resize(2 * static_cast<std::size_t>(cap), 0);
        growths.push_back(cap);
    }
};

}  // namespace sb
