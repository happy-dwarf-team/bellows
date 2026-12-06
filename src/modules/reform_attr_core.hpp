// reform_attr_filter: the layouts 0x7A6020 reads, its attribute-set lookup and the module's decision to answer
// without the entries' triggers (declared offsets in symbols.toml, tested in tests/test_reform_attr.cpp).
//
// 0x7A6020 answers whether a government reform has an attribute id. A reform (and each of its conditional entries)
// keeps two hash sets of ids: an MSVC unordered_set<int>, its list head at `head`, its bucket vector (pairs of the
// bucket's first and last node) at `buckets`, the mask at `mask`; a node is next, prev, the id at +0x10. The id is
// hashed with FNV-1a over its four bytes. The game walks a bucket from its last node back to its first.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace sb::ra {

struct IdSet {
    std::size_t buckets = 0x500, mask = 0x518, head = 0x4F0;
};

struct Layout {
    std::size_t entries = 0x5B0, entryCount = 0x5BC;        // in the reform: the conditional entries, an array of pointers
    std::size_t triggers = 0x2A8, triggerCount = 0x2B4;     // in an entry: its trigger list
    IdSet a{0x500, 0x518, 0x4F0}, b{0x580, 0x598, 0x570};  // in the reform and in each entry
};

inline std::uint64_t Hash(std::int32_t id) noexcept {
    unsigned char bytes[4];
    std::memcpy(bytes, &id, 4);
    std::uint64_t h = 0xCBF29CE484222325ull;
    for (unsigned char c : bytes) h = (h ^ c) * 0x100000001B3ull;
    return h;
}

template <class T> T Read(const unsigned char* p, std::size_t at) noexcept {
    T v;
    std::memcpy(&v, p + at, sizeof(T));
    return v;
}

// The game's lookup of `id` in one set of `object`.
inline bool Contains(const unsigned char* object, const IdSet& set, std::int32_t id) noexcept {
    const auto* head = Read<const unsigned char*>(object, set.head);
    const auto mask = Read<std::uint64_t>(object, set.mask);
    const auto* bucket = Read<const unsigned char*>(object, set.buckets) + ((Hash(id) & mask) << 4);
    const auto* first = Read<const unsigned char*>(bucket, 0);
    const auto* node = Read<const unsigned char*>(bucket, 8);
    if (node == head) return false;
    for (;;) {
        if (Read<std::int32_t>(node, 0x10) == id) return true;
        if (node == first) return false;
        node = Read<const unsigned char*>(node, 8);
    }
}

inline bool InEither(const unsigned char* object, const Layout& l, std::int32_t id) noexcept {
    return Contains(object, l.a, id) || Contains(object, l.b, id);
}

// The trigger kinds whose evaluation only reads game state, by the Evaluate in their vtable slot +0x30: leaves, and
// containers (AND, OR, NOT) whose children, an array of pointers at +0x08 with a count at +0x14, are such kinds too.
struct Kinds {
    std::uintptr_t leaf[3] = {};
    std::uintptr_t container[3] = {};
};
inline constexpr int kMaxDepth = 8;  // container nesting deeper than this goes to the game's function

// Does evaluating `trigger` only read game state? `other(evaluate)` is told of a kind not on the list.
template <class Other>
bool ReadOnly(const unsigned char* trigger, const Kinds& kinds, int depth, Other&& other) noexcept {
    const auto* vtable = Read<const unsigned char*>(trigger, 0);
    const auto evaluate = Read<std::uintptr_t>(vtable, 0x30);
    for (std::uintptr_t leaf : kinds.leaf)
        if (evaluate == leaf) return true;
    for (std::uintptr_t container : kinds.container) {
        if (evaluate != container) continue;
        if (depth >= kMaxDepth) return false;
        const auto* children = Read<const unsigned char* const*>(trigger, 0x08);
        const std::int32_t n = Read<std::int32_t>(trigger, 0x14);
        for (std::int32_t i = 0; i < n; ++i)
            if (!ReadOnly(children[i], kinds, depth + 1, other)) return false;
        return true;
    }
    other(evaluate);
    return false;
}

enum class Why { Answered, EntryHasId, OtherTrigger };

// The answer of 0x7A6020 for a reform with conditional entries without evaluating their triggers: 1 or 0, or -1 when
// the game's function has to run (an entry holds the id, or a trigger is not a kind that only reads).
//
// The game's loop: for each entry, if every trigger of it passes and its sets hold the id, the answer is true; after
// the entries, the reform's own sets. An entry whose sets lack the id cannot make it true, whatever its triggers say,
// so when no entry holds the id the answer is the reform's own sets, provided skipping the triggers changes nothing.
template <class Other>
int Answer(const unsigned char* reform, const Layout& l, const Kinds& kinds, std::int32_t id, Why& why,
           Other&& other) noexcept {
    const std::int32_t n = Read<std::int32_t>(reform, l.entryCount);
    const auto* entries = Read<const unsigned char* const*>(reform, l.entries);
    for (std::int32_t i = 0; i < n; ++i) {
        const unsigned char* e = entries[i];
        if (InEither(e, l, id)) {
            why = Why::EntryHasId;
            return -1;
        }
        const auto* list = Read<const unsigned char* const*>(e, l.triggers);
        const std::int32_t t = Read<std::int32_t>(e, l.triggerCount);
        for (std::int32_t k = 0; k < t; ++k) {
            if (!ReadOnly(list[k], kinds, 0, other)) {
                why = Why::OtherTrigger;
                return -1;
            }
        }
    }
    why = Why::Answered;
    return InEither(reform, l, id) ? 1 : 0;
}

}  // namespace sb::ra
