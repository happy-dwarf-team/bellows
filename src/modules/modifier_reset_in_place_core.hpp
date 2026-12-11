// modifier_reset_in_place: the layout of a country's modifier object (country + 0x28C8, 0x6DF8 bytes) that the module
// resets in place, and the comparison of an object reset in place with one the game's constructor builds. No game
// code here; modifier_reset_in_place.cpp wires it to the reset calls.
//
// The object (built by the constructor 0x939EF0, freed by the destructor 0x93AE10) is, apart from five fields of its
// own, 70 modifier sub-objects of 0xC0 bytes and 39 of 0x178 (the same 0xC0 bytes followed by 0xB8 bytes of
// descriptive fields). A sub-object holds three flags, a name, a list of added modifier pointers, a small-buffer
// array of 8-byte entries and a list of owned sub-modifiers. The constructor leaves every sub-object empty, with no
// flag set, and names the 0x178 ones with fixed names or none; at the end it marks the sub-object at 0x8 as the
// object's value array and empties it with 0x8E6190, which sizes that array to one entry per modifier kind.
//
// 0x8E6190 (the sub-object's own emptying function) sets the entry count to 0, sizes the value array again when the
// sub-object is the value array, and empties both lists (destroying the owned sub-modifiers), keeping every heap
// block. It leaves names and descriptive fields as they are, and the recalculation writes them: entries of the
// recalculation table that 0x93D130 runs copy a static modifier, with its name, lists and strings, into a 0x178-byte
// sub-object with the static modifier's assignment 0x329EE0 (0x933C30 into 0x4268,
// others into 0xD70, 0x62C8, 0x43E0 and 0x4558), and copy modifiers with their names into 0xC0-byte sub-objects with
// the modifier's assignment 0x8EA2D0 (into 0x2488, 0x26C8, 0x2788, 0x2848 and the sub-objects after it, 0x6460, ...).
// So the reset assigns back from an object the constructor built (the pattern), with the same two functions: 0x329EE0
// for every 0x178-byte sub-object (the name, the owned list, the descriptive flag, lists and strings and the bytes at
// 0x150), and 0x8EA2D0 for a 0xC0-byte one whose name differs from the pattern's (the rest of what 0x8EA2D0 writes,
// entry count 0 and the owned list emptied, 0x8E6190 writes too). Both reuse the destination's heap blocks.
//
// An object reset in place is: the own fields as the constructor writes them (the list at 0x6440 is empty already);
// each sub-object's flags cleared (before an assignment, which copies the entries when the destination's first flag is
// set), the pattern's sub-object assigned to it as above and 0x8E6190 called on it; then the flag of 0x8 set and
// 0x8E6190 called on it last, as the constructor does. The comparison below checks the result against a built object.
//
// An object whose list at 0x6440 (the modifiers the country's subjects give it) is not empty is not reset in place.
// The destructor frees that list and leaks the modifiers in it; a plugin that hooks the destructor to delete them
// (Hamweard does) must see the list, so that reset is the game's own.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace sb::reset_in_place {

constexpr std::size_t kObjectBytes = 0x6DF8;

// The 0xC0-byte sub-objects, those inside the object's two fixed-size arrays of them included.
inline constexpr std::uint32_t kPlain[] = {
    0x8,    0xC8,   0x188,  0x248,  0x308,  0x3C8,  0x488,  0x548,  0x608,  0x6C8,  0x788,  0x848,  0x1060, 0x1410,
    0x14D0, 0x1590, 0x1650, 0x1710, 0x17D0, 0x1890, 0x1950, 0x1A10, 0x1AD0, 0x1B90, 0x1C50, 0x1D10, 0x1DD0, 0x2008,
    0x20C8, 0x2188, 0x2248, 0x2308, 0x23C8, 0x2488, 0x2548, 0x2608, 0x26C8, 0x2788, 0x2848, 0x2908, 0x29C8, 0x2A88,
    0x2B48, 0x2C08, 0x2CC8, 0x2D88, 0x2E48, 0x2F08, 0x2FC8, 0x3088, 0x3148, 0x3208, 0x32C8, 0x3388, 0x3448, 0x37F8,
    0x38B8, 0x3978, 0x3A38, 0x3AF8, 0x3D30, 0x3DF0, 0x3EB0, 0x3F70, 0x4030, 0x46D0, 0x4790, 0x4850, 0x4910, 0x6460};
// The 0x178-byte sub-objects.
inline constexpr std::uint32_t kDescribed[] = {
    0x908,  0xA80,  0xBF8,  0xD70,  0xEE8,  0x1120, 0x1298, 0x1E90, 0x3508, 0x3680, 0x3BB8, 0x40F0, 0x4268,
    0x43E0, 0x4558, 0x49D0, 0x4B48, 0x4CC0, 0x4E38, 0x4FB0, 0x5128, 0x52A0, 0x5418, 0x5590, 0x5708, 0x5880,
    0x59F8, 0x5B70, 0x5CE8, 0x5E60, 0x5FD8, 0x6150, 0x62C8, 0x6520, 0x6698, 0x6810, 0x6988, 0x6B00, 0x6C78};
constexpr std::uint32_t kValueArray = 0x8;  // the sub-object the constructor makes the value array

// The object's own fields.
constexpr std::size_t kState = 0x0;          // 4 bytes, 0
constexpr std::size_t kSubjectList = 0x6440;  // a list of pointers (begin, end, capacity), empty
constexpr std::size_t kFlag = 0x6458;         // 1 byte, 0
constexpr std::size_t kUnrest = 0x645C;       // 4 bytes, 0
constexpr std::size_t kParent = 0x6DF0;       // the constructor's second argument

// A sub-object.
constexpr std::size_t kVtable = 0x0;
constexpr std::size_t kToken = 0x8;      // 4 bytes
constexpr std::size_t kFlags = 0x10;     // 3 one-byte flags; the first marks the value array
constexpr std::size_t kName = 0x18;      // a string
constexpr std::size_t kAdded = 0x38;     // a list of pointers
constexpr std::size_t kEntriesTag = 0x50;  // the small-buffer array's constant first word
constexpr std::size_t kEntries = 0x58;   // its data pointer
constexpr std::size_t kCount = 0x64;     // its entry count (4 bytes)
constexpr std::size_t kEntryBytes = 8;
constexpr std::size_t kOwned = 0xA8;     // a list of 16-byte owning pointers
// The descriptive part of a 0x178-byte sub-object.
constexpr std::size_t kDescFlag = 0xC0;                    // 1 byte
constexpr std::size_t kDescKinds = 0xC8;                   // a list of 4-byte values
constexpr std::size_t kDescStringLists[] = {0xE0, 0xF8};   // lists of strings
constexpr std::size_t kDescStrings[] = {0x110, 0x130, 0x158};
constexpr std::size_t kDescBytes = 0x150;                  // 8 bytes: three flags, padding, a 4-byte value

// The game's strings: 16 bytes of inline buffer or a pointer, the length at +0x10, the capacity at +0x18 (the
// buffer is inline while the capacity is below 16).
struct StringView {
    const char* data;
    std::uint64_t size;
};

inline std::uint64_t U64(const std::uint8_t* p) noexcept {
    std::uint64_t v;
    std::memcpy(&v, p, sizeof(v));
    return v;
}
inline std::uint32_t U32(const std::uint8_t* p) noexcept {
    std::uint32_t v;
    std::memcpy(&v, p, sizeof(v));
    return v;
}
inline const std::uint8_t* Ptr(const std::uint8_t* p) noexcept {
    return reinterpret_cast<const std::uint8_t*>(static_cast<std::uintptr_t>(U64(p)));
}

inline StringView ReadString(const std::uint8_t* s) noexcept {
    const std::uint64_t size = U64(s + 0x10);
    const std::uint64_t cap = U64(s + 0x18);
    const char* data = cap < 16 ? reinterpret_cast<const char*>(s) : reinterpret_cast<const char*>(Ptr(s));
    return {data, size};
}

inline bool SameString(const std::uint8_t* a, const std::uint8_t* b) noexcept {
    const StringView x = ReadString(a), y = ReadString(b);
    return x.size == y.size && (x.size == 0 || std::memcmp(x.data, y.data, x.size) == 0);
}

// A list (begin, end, capacity): same length in bytes and, with `contents`, the same bytes.
inline bool SameList(const std::uint8_t* a, const std::uint8_t* b, bool contents) noexcept {
    const std::uint64_t la = U64(a + 8) - U64(a), lb = U64(b + 8) - U64(b);
    if (la != lb) return false;
    return !contents || la == 0 || std::memcmp(Ptr(a), Ptr(b), la) == 0;
}

inline bool SameStringList(const std::uint8_t* a, const std::uint8_t* b) noexcept {
    if (!SameList(a, b, false)) return false;
    const std::uint64_t n = (U64(a + 8) - U64(a)) / 0x20;
    for (std::uint64_t i = 0; i < n; ++i)
        if (!SameString(Ptr(a) + i * 0x20, Ptr(b) + i * 0x20)) return false;
    return true;
}

// Where two objects first differ: the sub-object's offset (or the field's, for the object's own fields) and the
// field's offset in it; Same() when there is none.
struct Difference {
    std::uint32_t at = 0xFFFFFFFF;
    std::uint32_t field = 0;
    bool Same() const noexcept { return at == 0xFFFFFFFF; }
};

inline bool SameSubObject(const std::uint8_t* a, const std::uint8_t* b, bool described, std::uint32_t& field) noexcept {
    field = kVtable;
    if (U64(a + kVtable) != U64(b + kVtable)) return false;
    field = kToken;
    if (U32(a + kToken) != U32(b + kToken)) return false;
    field = kFlags;
    if (std::memcmp(a + kFlags, b + kFlags, 3) != 0) return false;
    field = kName;
    if (!SameString(a + kName, b + kName)) return false;
    field = kAdded;
    if (!SameList(a + kAdded, b + kAdded, true)) return false;
    field = kEntriesTag;
    if (U64(a + kEntriesTag) != U64(b + kEntriesTag)) return false;
    field = kCount;
    const std::uint32_t count = U32(a + kCount);
    if (count != U32(b + kCount)) return false;
    if (count != 0 && std::memcmp(Ptr(a + kEntries), Ptr(b + kEntries), std::size_t{count} * kEntryBytes) != 0)
        return false;
    field = kOwned;
    if (!SameList(a + kOwned, b + kOwned, false)) return false;
    if (!described) return true;
    field = kDescFlag;
    if (a[kDescFlag] != b[kDescFlag]) return false;
    field = kDescKinds;
    if (!SameList(a + kDescKinds, b + kDescKinds, true)) return false;
    for (std::size_t at : kDescStringLists) {
        field = static_cast<std::uint32_t>(at);
        if (!SameStringList(a + at, b + at)) return false;
    }
    for (std::size_t at : kDescStrings) {
        field = static_cast<std::uint32_t>(at);
        if (!SameString(a + at, b + at)) return false;
    }
    field = kDescBytes;
    if (std::memcmp(a + kDescBytes, b + kDescBytes, 3) != 0 || U32(a + kDescBytes + 4) != U32(b + kDescBytes + 4))
        return false;
    return true;
}

// Compares an object reset in place (a) with one the game's constructor built (b) as the game reads them: every
// value, length and string; not heap addresses or capacities.
inline Difference Compare(const void* objectA, const void* objectB) noexcept {
    const auto* a = static_cast<const std::uint8_t*>(objectA);
    const auto* b = static_cast<const std::uint8_t*>(objectB);
    Difference d;
    if (U32(a + kState) != U32(b + kState)) return {static_cast<std::uint32_t>(kState), 0};
    if (!SameList(a + kSubjectList, b + kSubjectList, true)) return {static_cast<std::uint32_t>(kSubjectList), 0};
    if (a[kFlag] != b[kFlag]) return {static_cast<std::uint32_t>(kFlag), 0};
    if (U32(a + kUnrest) != U32(b + kUnrest)) return {static_cast<std::uint32_t>(kUnrest), 0};
    if (U64(a + kParent) != U64(b + kParent)) return {static_cast<std::uint32_t>(kParent), 0};
    std::uint32_t field = 0;
    for (std::uint32_t at : kPlain)
        if (!SameSubObject(a + at, b + at, false, field)) return {at, field};
    for (std::uint32_t at : kDescribed)
        if (!SameSubObject(a + at, b + at, true, field)) return {at, field};
    return d;
}

// Whether an object can be reset in place: its list of subjects' modifiers is empty.
inline bool CanResetInPlace(const void* object) noexcept {
    const auto* o = static_cast<const std::uint8_t*>(object);
    return U64(o + kSubjectList) == U64(o + kSubjectList + 8);
}

// The in-place reset, of an object CanResetInPlace accepts. `pattern` is an object the constructor built (any parent);
// `clear` empties a sub-object (0x8E6190 in the game), `assign(to, from)` is the modifier's assignment (0x8EA2D0) and
// `assignStatic(to, from)` the static modifier's (0x329EE0); the tests pass stand-ins.
template <class Clear, class Assign, class AssignStatic>
void ResetInPlace(void* object, const void* parent, const void* pattern, Clear&& clear, Assign&& assign,
                  AssignStatic&& assignStatic) {
    auto* o = static_cast<std::uint8_t*>(object);
    const auto* p = static_cast<const std::uint8_t*>(pattern);
    const std::uint32_t zero = 0;
    std::memcpy(o + kState, &zero, 4);
    for (std::uint32_t at : kPlain) {
        std::memset(o + at + kFlags, 0, 3);
        if (!SameString(o + at + kName, p + at + kName)) assign(o + at, p + at);
        if (at != kValueArray) clear(o + at);
    }
    for (std::uint32_t at : kDescribed) {
        std::memset(o + at + kFlags, 0, 3);
        assignStatic(o + at, p + at);
        clear(o + at);
    }
    o[kFlag] = 0;
    std::memcpy(o + kUnrest, &zero, 4);
    std::memcpy(o + kParent, &parent, sizeof(parent));
    // As the constructor ends: the value array marked, then emptied (which sizes it).
    o[kValueArray + kFlags] = 1;
    o[kValueArray + kFlags + 1] = 0;
    o[kValueArray + kFlags + 2] = 0;
    clear(o + kValueArray);
}

}  // namespace sb::reset_in_place
