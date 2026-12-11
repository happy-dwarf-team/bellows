// modifier_reset_in_place: an object that was used and is then reset in place compares equal to a freshly built
// one, whatever heap blocks and capacities it kept; the comparison sees a value, a length, a flag or a string that
// differs, and names the sub-object and field.
#include "../src/modules/modifier_reset_in_place_core.hpp"

#include <cassert>
#include <cstdio>
#include <cstring>
#include <deque>
#include <string>
#include <vector>

using namespace sb::reset_in_place;

namespace {

constexpr std::uint64_t kModifierVtable = 0x1000;
constexpr std::uint64_t kDescribedVtable = 0x2000;
constexpr std::uint64_t kTag = 0x3000;
constexpr std::uint32_t kKinds = 0x287;  // value-array size

// Heap blocks the fake objects point to; a deque keeps them in place.
std::deque<std::vector<std::uint8_t>> g_heap;

std::uint8_t* Block(std::size_t bytes) {
    g_heap.emplace_back(bytes, 0);
    return g_heap.back().data();
}

void Put64(std::uint8_t* p, std::uint64_t v) {
    std::memcpy(p, &v, 8);
}
void Put32(std::uint8_t* p, std::uint32_t v) {
    std::memcpy(p, &v, 4);
}
void PutPtr(std::uint8_t* p, const void* v) {
    std::memcpy(p, &v, 8);
}

// A string: inline below 16 characters, else on the heap.
void PutString(std::uint8_t* s, const std::string& text) {
    std::memset(s, 0, 0x20);
    if (text.size() < 16) {
        std::memcpy(s, text.data(), text.size());
        Put64(s + 0x18, 15);
    } else {
        std::uint8_t* heap = Block(text.size() + 1);
        std::memcpy(heap, text.data(), text.size());
        PutPtr(s, heap);
        Put64(s + 0x18, text.size() | 15);
    }
    Put64(s + 0x10, text.size());
}

// A list of `bytes` bytes with that much capacity, or empty with null pointers.
void PutList(std::uint8_t* list, const void* data, std::size_t bytes, std::size_t capacity) {
    if (capacity == 0) {
        std::memset(list, 0, 24);
        return;
    }
    std::uint8_t* heap = Block(capacity);
    if (bytes != 0) std::memcpy(heap, data, bytes);
    PutPtr(list, heap);
    PutPtr(list + 8, heap + bytes);
    PutPtr(list + 16, heap + capacity);
}

void SubObject(std::uint8_t* m, bool described, const std::string& name) {
    Put64(m + kVtable, described ? kDescribedVtable : kModifierVtable);
    Put32(m + kToken, 0x165);
    std::memset(m + kFlags, 0, 3);
    PutString(m + kName, name);
    PutList(m + kAdded, nullptr, 0, 0);
    Put64(m + kEntriesTag, kTag);
    PutPtr(m + kEntries, m + 0x68);  // the inline buffer
    Put32(m + 0x60, 8);
    Put32(m + kCount, 0);
    PutList(m + kOwned, nullptr, 0, 0);
    if (!described) return;
    m[kDescFlag] = 0;
    PutList(m + kDescKinds, nullptr, 0, 0);
    for (std::size_t at : kDescStringLists) PutList(m + at, nullptr, 0, 0);
    for (std::size_t at : kDescStrings) PutString(m + at, "");
    std::memset(m + kDescBytes, 0, 8);
}

// The stand-in for 0x8E6190: count 0, the value array sized again (its entries filled), both lists emptied.
void Clear(void* modifier) {
    auto* m = static_cast<std::uint8_t*>(modifier);
    Put32(m + kCount, 0);
    if (m[kFlags] != 0) {
        std::uint32_t cap;
        std::memcpy(&cap, m + 0x60, 4);
        if (cap < kKinds) {
            PutPtr(m + kEntries, Block(kKinds * kEntryBytes));
            Put32(m + 0x60, kKinds);
        }
        std::uint8_t* e = Ptr(m + kEntries) == nullptr ? nullptr : const_cast<std::uint8_t*>(Ptr(m + kEntries));
        for (std::uint32_t i = 0; i < kKinds; ++i) Put64(e + i * kEntryBytes, 0x286);
        Put32(m + kCount, kKinds);
    }
    std::memcpy(m + kAdded + 8, m + kAdded, 8);
    std::memcpy(m + kOwned + 8, m + kOwned, 8);
}

// A list assigned from another of `element`-byte items, the destination's block reused when it has room, as the
// game's vector assignment does; strings are copied as strings.
void AssignList(std::uint8_t* to, const std::uint8_t* from, std::size_t element, bool strings) {
    const std::size_t bytes = U64(from + 8) - U64(from);
    if (bytes > U64(to + 16) - U64(to)) PutList(to, nullptr, 0, bytes);
    auto* data = const_cast<std::uint8_t*>(Ptr(to));
    for (std::size_t i = 0; i < bytes / element; ++i) {
        if (strings) {
            const StringView s = ReadString(Ptr(from) + i * element);
            PutString(data + i * element, std::string(s.data, s.size));
        } else {
            std::memcpy(data + i * element, Ptr(from) + i * element, element);
        }
    }
    PutPtr(to + 8, data + bytes);
}

// The stand-in for 0x8EA2D0 (the destination's first flag clear): the name, entry count 0, the owned list.
void* Assign(void* to, const void* from) {
    auto* t = static_cast<std::uint8_t*>(to);
    const auto* f = static_cast<const std::uint8_t*>(from);
    const StringView name = ReadString(f + kName);
    PutString(t + kName, std::string(name.data, name.size));
    Put32(t + kCount, 0);
    AssignList(t + kOwned, f + kOwned, 16, false);
    return to;
}

// The stand-in for 0x329EE0: 0x8EA2D0's part, then the descriptive flag, lists, strings and bytes.
void* AssignStatic(void* to, const void* from) {
    Assign(to, from);
    auto* t = static_cast<std::uint8_t*>(to);
    const auto* f = static_cast<const std::uint8_t*>(from);
    t[kDescFlag] = f[kDescFlag];
    AssignList(t + kDescKinds, f + kDescKinds, 4, false);
    for (std::size_t at : kDescStringLists) AssignList(t + at, f + at, 0x20, true);
    for (std::size_t at : kDescStrings) {
        const StringView s = ReadString(f + at);
        PutString(t + at, std::string(s.data, s.size));
    }
    std::memcpy(t + kDescBytes, f + kDescBytes, 3);
    std::memcpy(t + kDescBytes + 4, f + kDescBytes + 4, 4);
    return to;
}

void* AssignNothing(void* to, const void*) {
    return to;
}

// What the constructor builds: every sub-object empty, a few of the described ones named, the value array sized.
std::vector<std::uint8_t> Built(const void* parent) {
    std::vector<std::uint8_t> o(kObjectBytes, 0xCD);
    std::uint8_t* p = o.data();
    Put32(p + kState, 0);
    for (std::uint32_t at : kPlain) SubObject(p + at, false, "");
    int i = 0;
    for (std::uint32_t at : kDescribed) SubObject(p + at, true, (i++ % 5 == 0) ? "a_fixed_name_longer_than_15" : "");
    PutList(p + kSubjectList, nullptr, 0, 0);
    p[kFlag] = 0;
    Put32(p + kUnrest, 0);
    PutPtr(p + kParent, parent);
    p[kValueArray + kFlags] = 1;
    Clear(p + kValueArray);
    return o;
}

// The object after a recalculation: entries on the heap, lists filled, flags set, the value array written.
void Use(std::vector<std::uint8_t>& o) {
    std::uint8_t* p = o.data();
    Put32(p + kState, 2);
    const std::uint64_t pointers[3] = {0x10, 0x20, 0x30};
    for (std::uint32_t at : kPlain) {
        std::uint8_t* m = p + at;
        if (at != kValueArray) {
            std::uint8_t* heap = Block(40 * kEntryBytes);
            std::memset(heap, 0x5A, 40 * kEntryBytes);
            PutPtr(m + kEntries, heap);
            Put32(m + 0x60, 40);
            Put32(m + kCount, 40);
            m[kFlags + 1] = 1;  // a flag the recalculation sets
        } else {
            std::memset(const_cast<std::uint8_t*>(Ptr(m + kEntries)), 0x77, kKinds * kEntryBytes);
        }
        PutList(m + kAdded, pointers, sizeof(pointers), 64);
        PutList(m + kOwned, pointers, 16, 64);
    }
    for (std::uint32_t at : kDescribed) {
        PutList(p + at + kAdded, pointers, sizeof(pointers), 32);
        Put32(p + at + kCount, 3);
    }
    PutList(p + kSubjectList, nullptr, 0, 64);  // no subjects, the block of an earlier list kept
    p[kFlag] = 1;
    Put32(p + kUnrest, 1234);
    // Modifiers copied in with their names (0x8EA2D0 into 0xC0-byte sub-objects, the value array included) and a
    // static modifier with its descriptive part (0x329EE0 into 0x4268; 0x908 renamed).
    PutString(p + 0x2788 + kName, "a_copied_modifier_name_longer_than_15");
    PutString(p + 0x6460 + kName, "short");
    PutString(p + kValueArray + kName, "values");
    PutString(p + 0x908 + kName, "another_name");
    std::uint8_t* s = p + 0x4268;
    PutString(s + kName, "power_projection_static_modifier");
    s[kDescFlag] = 1;
    const std::uint32_t kinds[3] = {4, 5, 6};
    PutList(s + kDescKinds, kinds, sizeof(kinds), 16);
    for (std::size_t at : kDescStringLists) {
        PutList(s + at, nullptr, 0, 0x40);
        auto* data = const_cast<std::uint8_t*>(Ptr(s + at));
        PutString(data, "first");
        PutString(data + 0x20, "a_second_string_longer_than_15");
        PutPtr(s + at + 8, data + 0x40);
    }
    for (std::size_t at : kDescStrings) PutString(s + at, "a_descriptive_string_longer_than_15");
    s[kDescBytes] = 1;
    s[kDescBytes + 2] = 1;
    Put32(s + kDescBytes + 4, 7);
}

void ResetMatchesBuilt() {
    int country = 0;
    std::vector<std::uint8_t> used = Built(&country);
    Use(used);
    assert(!Compare(used.data(), Built(&country).data()).Same());
    int first = 0;
    const std::vector<std::uint8_t> pattern = Built(&first);  // built for another country
    ResetInPlace(used.data(), &country, pattern.data(), Clear, Assign, AssignStatic);
    const std::vector<std::uint8_t> built = Built(&country);
    const Difference d = Compare(used.data(), built.data());
    if (!d.Same()) std::printf("differs at 0x%X field 0x%X\n", d.at, d.field);
    assert(d.Same());
    // The heap blocks stayed: the entries of a used sub-object are still on the heap, with count 0.
    assert(Ptr(used.data() + 0xC8 + kEntries) != used.data() + 0xC8 + 0x68);
    assert(U32(used.data() + 0xC8 + kCount) == 0);
    // ...and so did the descriptive list's block of 0x4268, now empty.
    assert(Ptr(used.data() + 0x4268 + kDescKinds) != nullptr);
}

// Without the assignments the copied names and descriptive part stay, and the comparison sees them.
void ResetWithoutAssignDiffers() {
    int country = 0;
    std::vector<std::uint8_t> used = Built(&country);
    Use(used);
    const std::vector<std::uint8_t> pattern = Built(&country);
    ResetInPlace(used.data(), &country, pattern.data(), Clear, AssignNothing, AssignStatic);
    Difference d = Compare(used.data(), Built(&country).data());
    assert(d.at == kValueArray && d.field == kName);
    used = Built(&country);
    Use(used);
    ResetInPlace(used.data(), &country, pattern.data(), Clear, Assign, AssignNothing);
    d = Compare(used.data(), Built(&country).data());
    assert(d.at == 0x908 && d.field == kName);
}

void SeesDifferences() {
    int country = 0, other = 0;
    const std::vector<std::uint8_t> built = Built(&country);
    {
        std::vector<std::uint8_t> o = Built(&country);
        PutString(o.data() + 0x908 + kName, "renamed");  // a described sub-object's name
        const Difference d = Compare(o.data(), built.data());
        assert(d.at == 0x908 && d.field == kName);
    }
    {
        std::vector<std::uint8_t> o = Built(&country);
        PutString(o.data() + 0xA80 + 0x130, "a_message_type_longer_than_15");  // a descriptive string
        const Difference d = Compare(o.data(), built.data());
        assert(d.at == 0xA80 && d.field == 0x130);
    }
    {
        std::vector<std::uint8_t> o = Built(&country);
        const_cast<std::uint8_t*>(Ptr(o.data() + kValueArray + kEntries))[5 * kEntryBytes] = 1;  // a value
        const Difference d = Compare(o.data(), built.data());
        assert(d.at == kValueArray && d.field == kCount);
    }
    {
        std::vector<std::uint8_t> o = Built(&country);
        o[0x6460 + kFlags + 2] = 1;  // a flag of the last plain sub-object
        const Difference d = Compare(o.data(), built.data());
        assert(d.at == 0x6460 && d.field == kFlags);
    }
    {
        std::vector<std::uint8_t> o = Built(&other);  // another parent
        assert(Compare(o.data(), built.data()).at == kParent);
    }
    {
        std::vector<std::uint8_t> o = Built(&country);
        const std::uint32_t kinds[2] = {1, 2};
        PutList(o.data() + 0x6C78 + kDescKinds, kinds, sizeof(kinds), 8);  // a descriptive list
        const Difference d = Compare(o.data(), built.data());
        assert(d.at == 0x6C78 && d.field == kDescKinds);
    }
}

// An object that holds modifiers of the country's subjects is left to the game's destructor, which other plugins hook;
// a list with a block but no entry, or none at all, is not. A reset in place never drops an entry unseen.
void LeavesSubjectModifiersToTheGame() {
    int country = 0;
    std::vector<std::uint8_t> o = Built(&country);
    assert(CanResetInPlace(o.data()));
    Use(o);
    assert(CanResetInPlace(o.data()));
    const std::uint64_t modifiers[2] = {0x10, 0x20};
    PutList(o.data() + kSubjectList, modifiers, 8, 8);
    assert(!CanResetInPlace(o.data()));
    PutList(o.data() + kSubjectList, modifiers, sizeof(modifiers), 64);
    assert(!CanResetInPlace(o.data()));
    const std::vector<std::uint8_t> pattern = Built(&country);
    ResetInPlace(o.data(), &country, pattern.data(), Clear, Assign, AssignStatic);
    assert(!CanResetInPlace(o.data()));
    assert(Compare(o.data(), Built(&country).data()).at == kSubjectList);
}

// The tables cover the object: no two sub-objects overlap and the object's own fields lie outside them.
void TablesCover() {
    std::vector<int> owner(kObjectBytes, 0);
    auto mark = [&](std::size_t at, std::size_t bytes) {
        for (std::size_t i = at; i < at + bytes; ++i) {
            assert(i < kObjectBytes);
            assert(owner[i] == 0);
            owner[i] = 1;
        }
    };
    for (std::uint32_t at : kPlain) mark(at, 0xC0);
    for (std::uint32_t at : kDescribed) mark(at, 0x178);
    mark(kState, 4);
    mark(kSubjectList, 24);
    mark(kFlag, 1);
    mark(kUnrest, 4);
    mark(kParent, 8);
    std::size_t covered = 0;
    for (int v : owner) covered += v;
    assert(covered == kObjectBytes - 4 - 3);  // padding after the state and after the flag
}

}  // namespace

int main() {
    ResetMatchesBuilt();
    ResetWithoutAssignDiffers();
    SeesDifferences();
    LeavesSubjectModifiersToTheGame();
    TablesCover();
    std::puts("modifier_reset_in_place: ok");
    return 0;
}
