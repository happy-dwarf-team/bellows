// month_loops: the module's logic without the game (tests/test_month_loops.cpp).
//
// Three loops of the monthly update that do nothing on most calls, and what each leaves behind. The offsets and the
// helpers' behaviour come from the pinned bytes in plugin/symbols.toml (month_*).
//
// 1. 0x2F73C5..0x2F75C8 in the monthly country update 0x2F36C0 ("n6"): for every element of the country vector
//    [rbp-0x10], the game's find 0x289A10 looks the element's tag up in the country's list (+0x14F8, its items at
//    +0x98, its count at +0xA4: country +0x159C). With a count of 0 the find returns null, so the loop only walks
//    the vector: the leaf helpers 0xC9720 (begin), 0xC3050 (end), 0xC9A20 (compare), 0x9A010 (deref) and 0xC9A30
//    (next) write the loop's iterators into its stack slots, and null into [rbp-0x70].
// 2. 0x2F60F1..0x2F614F in the same function ("n7"): for every element of the same vector the game calls 0x2C6F10,
//    which looks the element's tag up in the list (+0x17A0, its count at +0x17AC) of the country with the tag
//    [r13] and adds a rate to the item it finds. With a count of 0 the lookup returns before it finds one.
// 3. 0x75DD87..0x75DE0F in the monthly game update 0x75D690 ("post"): for every country of the vector at r15+0x1CE8
//    and every country of the vector at state+0x1CE8, it reads the second country's tag index and, when the first
//    country's table (+0x1800, 24-byte entries, count at +0x180C) has that entry, copies the byte +0x24 to +0x25 of
//    every object the entry lists. The module reads the second vector's tag indices once, not once per country;
//    the copies are the same set, and a copy reads only +0x24 and writes only +0x25, so their order cannot matter.
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace sb::month_loops {

template <class T> T At(const void* base, std::size_t offset) noexcept {
    T v;
    std::memcpy(&v, static_cast<const unsigned char*>(base) + offset, sizeof(T));
    return v;
}

// The tag index the game takes from a tag (`shr 0x20`, then the low 16 bits sign-extended).
inline std::int64_t TagIndex(std::uint64_t tag) noexcept {
    return static_cast<std::int16_t>(static_cast<std::uint16_t>(tag >> 32));
}

// Offsets, from the pinned bytes.
struct Layout {
    std::size_t n6List = 0x14F8;   // n6: the country's list (lea rcx,[r12+0x14F8])
    std::size_t listItems = 0x98;      // its items (0x289A10)
    std::size_t listCount = 0xA4;      // its count (0x289A10)
    std::size_t countryList = 0x118;   // n7: the country database's array (0x2C6F10)
    std::size_t n7Items = 0x17A0;    // n7: the list's items (0x2C6F10)
    std::size_t n7Count = 0x17AC;    // n7: the list's count (0x2C6F10)
};
constexpr std::size_t kTag = 0x20;          // an element's tag (both loops)
constexpr std::size_t kVecBegin = 0x1CE8;   // post: the vectors of countries
constexpr std::size_t kVecEnd = 0x1CF0;
constexpr std::size_t kSlots = 0x1800;      // post: a country's table
constexpr std::size_t kSlotCount = 0x180C;
constexpr std::size_t kSlotSize = 24;
constexpr std::size_t kSlotItems = 8;
constexpr std::size_t kSlotItemCount = 0x14;
constexpr std::size_t kFrom = 0x24;         // post: the byte copied ...
constexpr std::size_t kTo = 0x25;           // ... and where it goes

// What the n6 loop leaves at 0x2F75C8 when the country's list is empty. `vec` is [rbp-0x10].
struct N6Exit {
    std::uint64_t begin = 0, end = 0, vec = 0;
    std::uint64_t lastTag = 0;  // [rbp+0x18]: the end iterator, or the last element's tag
    bool any = false;           // the vector has elements: [rbp-0x70] = 0, r8 = the list's items
};

inline bool N6Empty(const unsigned char* country, const Layout& l) noexcept {
    return At<std::int32_t>(country, l.n6List + l.listCount) == 0;
}

inline N6Exit N6(const unsigned char* vec) noexcept {
    N6Exit x;
    x.vec = reinterpret_cast<std::uintptr_t>(vec);
    x.begin = At<std::uint64_t>(vec, 0);
    x.end = At<std::uint64_t>(vec, 8);
    x.any = x.begin != x.end;
    x.lastTag = x.any ? At<std::uint64_t>(reinterpret_cast<const void*>(At<std::uintptr_t>(
                                              reinterpret_cast<const void*>(x.end - 8), 0)),
                                          kTag)
                      : x.end;
    return x;
}

// The country 0x2C6F10 reads for the tag in [r13], or null when the module leaves the loop to the game (a negative
// index, no database, no country).
inline const unsigned char* N7Country(const unsigned char* db, std::uint64_t tag, const Layout& l) noexcept {
    const std::int64_t index = TagIndex(tag);
    if (db == nullptr || index < 0) return nullptr;
    const auto* list = At<const unsigned char* const*>(db, l.countryList);
    return list != nullptr ? list[index] : nullptr;
}

inline bool N7Empty(const unsigned char* country, const Layout& l) noexcept {
    return At<std::int32_t>(country, l.n7Count) == 0;
}

// The post loop: the copies it makes. Returns false (and copies nothing more) where the game's loop would not end
// (a negative item count): the module then leaves the call to the game, which repeats the copies made so far.
struct PostScratch {
    std::vector<std::int64_t> index;  // the second vector's tag indices, in its order
};

// What the game's loop leaves in the registers the module sets (the others are dead at 0x75DE0F).
struct PostExit {
    std::uint64_t rbx = 0;  // the first vector's end
    bool ran = false;       // the first vector has elements: r9 = r11 = the second vector's end, r10 = its last
    std::uint64_t r9 = 0, r10 = 0, r11 = 0;
};

template <class Copy>
bool Post(const unsigned char* first, const unsigned char* state, PostScratch& s, PostExit& out, Copy copy) {
    const auto aBegin = At<const unsigned char* const*>(first, kVecBegin);
    const auto aEnd = At<const unsigned char* const*>(first, kVecEnd);
    const auto bBegin = At<const unsigned char* const*>(state, kVecBegin);
    const auto bEnd = At<const unsigned char* const*>(state, kVecEnd);
    out.rbx = reinterpret_cast<std::uintptr_t>(aEnd);
    out.ran = aBegin != aEnd;
    if (out.ran) {
        out.r9 = out.r11 = reinterpret_cast<std::uintptr_t>(bEnd);
        out.r10 = reinterpret_cast<std::uintptr_t>(aEnd[-1]);
    }
    if (!out.ran) return true;
    s.index.clear();
    for (auto b = bBegin; b != bEnd; ++b) s.index.push_back(TagIndex(At<std::uint64_t>(*b, kTag)));
    for (auto a = aBegin; a != aEnd; ++a) {
        const unsigned char* c = *a;
        const std::int32_t n = At<std::int32_t>(c, kSlotCount);
        const unsigned char* slots = At<const unsigned char*>(c, kSlots);
        for (const std::int64_t i : s.index) {
            if (i < 0 || i >= n) continue;
            const unsigned char* e = slots + i * static_cast<std::int64_t>(kSlotSize);
            const std::int32_t count = At<std::int32_t>(e, kSlotItemCount);
            if (count == 0) continue;
            if (count < 0) return false;
            auto* const* items = At<unsigned char* const*>(e, kSlotItems);
            for (std::int32_t k = 0; k < count; ++k) copy(items[k]);
        }
    }
    return true;
}

// The game's loop as it is, for the check: every copy it makes, a country pair at a time.
template <class Copy> bool PostAsGame(const unsigned char* first, const unsigned char* state, Copy copy) {
    for (auto a = At<const unsigned char* const*>(first, kVecBegin); a != At<const unsigned char* const*>(first, kVecEnd);
         ++a) {
        const unsigned char* c = *a;
        for (auto b = At<const unsigned char* const*>(state, kVecBegin);
             b != At<const unsigned char* const*>(state, kVecEnd); ++b) {
            const std::int64_t i = TagIndex(At<std::uint64_t>(*b, kTag));
            if (i < 0 || i >= At<std::int32_t>(c, kSlotCount)) continue;
            const unsigned char* e = At<const unsigned char*>(c, kSlots) + i * static_cast<std::int64_t>(kSlotSize);
            const std::int64_t count = At<std::int32_t>(e, kSlotItemCount);
            if (count == 0) continue;
            if (count < 0) return false;
            auto* const* items = At<unsigned char* const*>(e, kSlotItems);
            for (std::int64_t k = 0; k < count; ++k) copy(items[k]);
        }
    }
    return true;
}

// Sorted, without repeats: the objects a set of copies touches.
inline void Unique(std::vector<unsigned char*>& v) {
    std::sort(v.begin(), v.end());
    v.erase(std::unique(v.begin(), v.end()), v.end());
}

}  // namespace sb::month_loops
