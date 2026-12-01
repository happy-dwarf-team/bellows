// modifier_reset_once: the second reset may be left out only for the object the last first reset on the thread
// left, once; a nested recalculation in between consumes the mark; the check sees any change of the object or of
// its value array.
#include "../src/modules/modifier_reset_once_core.hpp"

#include <cassert>
#include <cstdio>
#include <cstring>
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

}  // namespace

int main() {
    Plain();
    Nested();
    Other();
    EarlyExit();
    Check();
    std::printf("modifier_reset_once: second reset left out only after this thread's first reset of the object\n");
    return 0;
}
