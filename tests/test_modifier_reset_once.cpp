// modifier_reset_once: the second reset may be left out only for the object the last first reset on the thread
// left, once; a nested recalculation in between consumes the mark; the check sees any change of the object or of
// its value array.
#include "../src/modules/modifier_reset_once_core.hpp"

#include <cassert>
#include <cstdio>
#include <cstring>
#include <deque>
#include <vector>

using namespace sb::reset_once;

namespace {

// A stand-in for the object: kObjectBytes bytes with the value array's pointer at kValuesPointer.
struct FakeObject {
    std::vector<std::uint8_t> bytes = std::vector<std::uint8_t>(kObjectBytes, 0x11);
    std::vector<std::uint8_t> values = std::vector<std::uint8_t>(kValuesBytes, 0);
    FakeObject() {
        const void* p = values.data();
        std::memcpy(bytes.data() + kValuesPointer, &p, sizeof(p));
    }
    void* get() { return bytes.data(); }
};

void Plain() {
    Tracker t;
    int a = 0;
    FirstResetDone(t, &a);
    assert(Claim(t, &a));     // nothing in between: leave it out
    assert(!Claim(t, &a));    // the mark is used once
}

void Nested() {
    // outer first reset, then the faction update recalculates the same country: its first reset marks the object
    // again, its second reset uses the mark; the outer second reset must run the game's reset.
    Tracker t;
    int a = 0;
    FirstResetDone(t, &a);
    FirstResetDone(t, &a);
    assert(Claim(t, &a));
    assert(!Claim(t, &a));
}

void Other() {
    // a nested recalculation of another country in between: its mark is not this object's.
    Tracker t;
    int a = 0, b = 0;
    FirstResetDone(t, &a);
    FirstResetDone(t, &b);
    assert(Claim(t, &b));
    assert(!Claim(t, &a));
}

void EarlyExit() {
    // a recalculation that left after its first reset leaves a mark; the next recalculation's first reset replaces
    // it before any second reset is reached.
    Tracker t;
    int a = 0, b = 0;
    FirstResetDone(t, &a);
    FirstResetDone(t, &b);
    assert(!Claim(t, &a));
}

void Check() {
    FakeObject o;
    Snapshot s;
    s.Take(o.get());
    assert(s.Same(o.get()));
    o.bytes[0x6DF0] ^= 1;  // a field of the object
    assert(!s.Same(o.get()));
    o.bytes[0x6DF0] ^= 1;
    assert(s.Same(o.get()));
    o.values[0x287 * 8 - 1] = 7;  // the last entry of the value array
    assert(!s.Same(o.get()));
    o.values[0x287 * 8 - 1] = 0;
    FakeObject other;
    assert(!s.Same(other.get()));  // another object
}

// An object as the constructor leaves it: every sub-object empty with its inline buffer as the entry data, the value
// array on the heap, one list and one name kept on the heap.
struct BuiltObject {
    std::vector<std::uint8_t> bytes;
    std::deque<std::vector<std::uint8_t>> heap;

    static void Put(std::uint8_t* p, const void* v) { std::memcpy(p, &v, sizeof v); }
    static void Put(std::uint8_t* p, std::uint64_t v) { std::memcpy(p, &v, sizeof v); }

    BuiltObject(const void* country, std::uint8_t garbage) : bytes(kObjectBytes, garbage) {
        namespace rip = sb::reset_in_place;
        std::uint8_t* o = bytes.data();
        const std::uint32_t zero = 0;
        std::memcpy(o + rip::kState, &zero, 4);
        std::memset(o + rip::kSubjectList, 0, 24);
        o[rip::kFlag] = 0;
        std::memcpy(o + rip::kUnrest, &zero, 4);
        Put(o + rip::kParent, country);
        const auto sub = [&](std::uint32_t at, bool described) {
            std::uint8_t* m = o + at;
            Put(m + rip::kVtable, std::uint64_t{described ? 0x2000u : 0x1000u});
            std::memcpy(m + rip::kToken, "\x65\x01\0\0", 4);
            std::memset(m + rip::kFlags, 0, 3);
            String(m + rip::kName);
            std::memset(m + rip::kAdded, 0, 24);
            Put(m + rip::kEntriesTag, std::uint64_t{0x3000});
            Put(m + rip::kEntries, m + 0x68);
            std::memcpy(m + rip::kCount, &zero, 4);
            std::memset(m + rip::kOwned, 0, 24);
            if (!described) return;
            m[rip::kDescFlag] = 0;
            std::memset(m + rip::kDescKinds, 0, 24);
            for (std::size_t s : rip::kDescStringLists) std::memset(m + s, 0, 24);
            for (std::size_t s : rip::kDescStrings) String(m + s);
            std::memset(m + rip::kDescBytes, 0, 3);
            std::memcpy(m + rip::kDescBytes + 4, &zero, 4);
        };
        for (std::uint32_t at : rip::kPlain) sub(at, false);
        for (std::uint32_t at : rip::kDescribed) sub(at, true);
        std::uint8_t* values = o + rip::kValueArray;
        values[rip::kFlags] = 1;
        const std::uint32_t kinds = 0x287;
        std::memcpy(values + rip::kCount, &kinds, 4);
        Put(values + rip::kEntries, heap.emplace_back(kValuesBytes, std::uint8_t{0}).data());
    }
    static void String(std::uint8_t* s) {
        s[0] = 0;
        Put(s + 0x10, std::uint64_t{0});
        Put(s + 0x18, std::uint64_t{15});
    }
    std::uint8_t* get() { return bytes.data(); }
};

void FreshObject() {
    namespace rip = sb::reset_in_place;
    int a = 0, b = 0;
    BuiltObject pattern(&b, 0xEE), object(&a, 0x33);  // other addresses, other garbage in what nothing reads
    assert(Fresh(object.get(), &a, pattern.get()));
    assert(!Fresh(object.get(), &b, pattern.get()));  // another country's
    const auto changed = [&](std::size_t at) {
        object.bytes[at] ^= 1;
        assert(!Fresh(object.get(), &a, pattern.get()));
        object.bytes[at] ^= 1;
        assert(Fresh(object.get(), &a, pattern.get()));
    };
    changed(rip::kState);
    changed(rip::kFlag);
    changed(rip::kUnrest);
    changed(rip::kParent);
    changed(rip::kSubjectList + 8);
    for (std::uint32_t at : rip::kPlain) {
        for (std::size_t f : {rip::kFlags, rip::kFlags + 1, rip::kFlags + 2, rip::kName + 0x10, rip::kAdded + 8, rip::kOwned + 8})
            changed(at + f);
    }
    for (std::uint32_t at : rip::kDescribed) {
        for (std::size_t f : {rip::kFlags, rip::kName + 0x10, rip::kAdded + 8, rip::kDescFlag, rip::kDescBytes,
                              rip::kDescBytes + 2, rip::kDescBytes + 4, rip::kDescKinds + 8})
            changed(at + f);
    }
    // an entry in an empty sub-object, whatever its value
    for (std::uint32_t at : {rip::kPlain[3], rip::kDescribed[5]}) changed(at + rip::kCount);
    for (std::size_t i : {std::size_t{0}, std::size_t{4}, kValuesBytes - 1}) {  // the value array
        object.heap[0][i] ^= 1;
        assert(!Fresh(object.get(), &a, pattern.get()));
        object.heap[0][i] ^= 1;
    }
    assert(Fresh(object.get(), &a, pattern.get()));
}

}  // namespace

int main() {
    Plain();
    FreshObject();
    Nested();
    Other();
    EarlyExit();
    Check();
    std::printf("modifier_reset_once: second reset left out only after this thread's first reset of the object\n");
    return 0;
}
