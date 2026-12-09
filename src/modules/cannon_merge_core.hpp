#pragma once

// cannon_merge: the country's modifiers added to one ship's modifier list, for the ship's cannon count only.
//
// 0xD54600 counts a fleet's cannons, one ship at a time; the monthly country ranking (0x763470) calls it for every
// fleet through the diplomatic score (0x3BC640), and the AI's naval barrage test (0x4038C0) calls it too. For each
// ship it builds a modifier list: the drill modifier (0xAE7230, a list that is not dense, 8 entries inline), the
// mercenary company's and the admiral's personality modifiers, then all of the country's modifiers (0xD54700, the
// merge 0x8EA420 of the country's cached modifier list, hundreds of entries), then the flagship's. The ship's cannon
// count (0xAEBEB0) then reads eight ids of that list and nothing else (when no id has a value object, below), and
// the list is freed. Each of the country's entries is looked for in the ship's list, appended to it, and the list
// grows several times, for a list of which 8 ids are read.
//
// The module adds only the country's entries with those eight ids, in the country list's order and with the values
// the game's merge would add, through the game's own merge (a list of at most kMaxMatches entries in place of the
// country's): every operation the game does on an entry with one of the ids is the same, so each id's value in the
// ship's list, the dense slot or the first entry with the id, is the game's. Entries with other ids only add entries
// that the cannon count never reads.
//
// When the module leaves the call to the game:
// - one of the eight ids has a value object (the definitions table's slot +0x40 of the id): 0xAEBEB0 hands that
//   object the whole list, which may read any id;
// - the ship's list is dense with fewer than 0x286 entries: an appended entry then lands in a static id's slot, and
//   the game's in-place add of that id adds onto it;
// - the country's list has more than kMaxMatches entries with the ids, or no entries.
// Plain data, no Windows calls.

#include "modifier_merge_core.hpp"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace sb::cannon_merge {

// The ids 0xAEBEB0 reads (each compared in its list scans and read at its dense slot).
constexpr std::int32_t kIds[8] = {0x15B, 0x15C, 0x1FA, 0x201, 0x202, 0x203, 0x204, 0x23F};
constexpr std::int32_t kIdLow = 0x15B;
constexpr std::int32_t kIdHigh = 0x23F;
// The definitions table: one 0x60-byte entry per id, its value object at +0x40 (0xAEBEB0 reads [table + 0xD7E0]
// for id 0x23F).
constexpr std::size_t kDefinitionStride = 0x60;
constexpr std::size_t kDefinitionValue = 0x40;
constexpr std::int32_t kMaxMatches = 32;

inline bool IsCannonId(std::int32_t id) noexcept {
    if (id < kIdLow || id > kIdHigh) return false;
    for (std::int32_t k : kIds) {
        if (k == id) return true;
    }
    return false;
}

// Whether any of the eight ids has a value object in the definitions table.
inline bool AnyValueObject(const unsigned char* table) noexcept {
    for (std::int32_t id : kIds) {
        const unsigned char* p = table + static_cast<std::size_t>(id) * kDefinitionStride + kDefinitionValue;
        std::uintptr_t v;
        std::memcpy(&v, p, sizeof(v));
        if (v != 0) return true;
    }
    return false;
}

// The country's entries with the eight ids, in its order, with the values the game's merge adds (SourceValue).
struct Matches {
    std::int32_t entries[2 * kMaxMatches] = {};
    std::int32_t count = 0;
};

// False when the list has more than kMaxMatches such entries.
inline bool Collect(const ModSource& src, Matches& out) noexcept {
    out.count = 0;
    for (std::int32_t i = 0; i < src.count; ++i) {
        const std::int32_t id = src.entries[2 * static_cast<std::int64_t>(i)];
        if (!IsCannonId(id)) continue;
        if (out.count == kMaxMatches) return false;
        out.entries[2 * out.count] = id;
        out.entries[2 * out.count + 1] = SourceValue(src, i, id);
        ++out.count;
    }
    return true;
}

// Whether the ship's list lets the module answer (the dense case above).
inline bool DestApplies(bool dense, std::int32_t count) noexcept { return !dense || count >= kModStaticEnd; }

// What 0xAEBEB0 reads for an id: the dense slot's value, or the first entry with the id (0 without one).
inline std::int32_t Visible(bool dense, const std::int32_t* entries, std::int32_t count, std::int32_t id) noexcept {
    if (dense) return entries[2 * static_cast<std::int64_t>(id) + 1];
    for (std::int32_t j = 0; j < count; ++j) {
        if (entries[2 * static_cast<std::int64_t>(j)] == id) return entries[2 * static_cast<std::int64_t>(j) + 1];
    }
    return 0;
}

// A copy of a list for the check: MergeReference's L.
struct ListCopy {
    bool isDense = false;
    std::vector<std::int32_t> e;
    std::int32_t n = 0;
    std::int32_t cap = 0;
    bool dense() const { return isDense; }
    std::int32_t* entries() { return e.data(); }
    const std::int32_t* entries() const { return e.data(); }
    std::int32_t count() const { return n; }
    std::int32_t capacity() const { return cap; }
    void set_count(std::int32_t c) { n = c; }
    void grow(std::int32_t c) {
        e.resize(2 * static_cast<std::size_t>(c));
        cap = c;
    }
};

// The module's answer on a copy: the matches merged as the game merges a list that is not dense.
inline void MergeMatches(ListCopy& dest, const Matches& m) {
    MergeReference(dest, ModSource{false, m.entries, m.count});
}

}  // namespace sb::cannon_merge
