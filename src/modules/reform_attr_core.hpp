// reform_attr_filter: the layouts 0x7A6020 reads and its attribute-set lookup (declared offsets in symbols.toml,
// tested in tests/test_reform_attr.cpp).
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

}  // namespace sb::ra
