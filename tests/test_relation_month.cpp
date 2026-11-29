// relation_month: the early-exit conditions on rows and lists laid out as in eu4.exe (relation_month_core.hpp).
#include "modules/relation_month_core.hpp"

#include <cassert>
#include <cstdio>
#include <cstring>
#include <vector>

namespace rm = sb::relation_month;

namespace {

template <class T> void Put(unsigned char* base, std::size_t offset, T value) {
    std::memcpy(base + offset, &value, sizeof(value));
}

void TestTruce() {
    const rm::Layout l;
    rm::Dates d;
    d.current = 1000;
    d.start = 100;
    d.unset = -1;
    unsigned char row[rm::kRowSize] = {};
    // No truce bit: a last war not after the start, or after today, writes nothing.
    Put<std::int32_t>(row, l.lastWar, 100);
    assert(rm::TruceIdle(row, l, d));
    Put<std::int32_t>(row, l.lastWar, 50);
    assert(rm::TruceIdle(row, l, d));
    Put<std::int32_t>(row, l.lastWar, 1001);
    assert(rm::TruceIdle(row, l, d));
    // Between the start and today the game computes the truce's end: not idle.
    Put<std::int32_t>(row, l.lastWar, 101);
    assert(!rm::TruceIdle(row, l, d));
    Put<std::int32_t>(row, l.lastWar, 1000);
    assert(!rm::TruceIdle(row, l, d));
    // ...unless today is the unset date.
    d.unset = 1000;
    assert(rm::TruceIdle(row, l, d));
    d.unset = -1;
    // The truce bit set: never idle, whatever the dates (the game may end the truce and send its messages).
    Put<std::int32_t>(row, l.lastWar, 50);
    row[l.truceFlags] = 0x01;
    assert(!rm::TruceIdle(row, l, d));
    // Other bits of the byte do not matter.
    row[l.truceFlags] = 0xFE;
    assert(rm::TruceIdle(row, l, d));
    // Signed comparisons: a negative last war is before the start.
    row[l.truceFlags] = 0;
    Put<std::int32_t>(row, l.lastWar, -5);
    assert(rm::TruceIdle(row, l, d));
}

void TestSpy() {
    const rm::Layout l;
    unsigned char row[rm::kRowSize] = {};
    assert(rm::SpyIdle(row, l));  // network 0
    Put<std::int16_t>(row, l.spy, -3);
    assert(rm::SpyIdle(row, l));
    Put<std::int16_t>(row, l.spy, 1);
    assert(!rm::SpyIdle(row, l));  // decays
    row[l.spyFlags] = 0x08;         // being built: the game skips the decay
    assert(rm::SpyIdle(row, l));
    row[l.spyFlags] = 0xF7;
    assert(!rm::SpyIdle(row, l));
}

void TestTimed() {
    const rm::Layout l;
    unsigned char list[0x18] = {};
    assert(rm::TimedIdle(list, l));
    Put<std::int32_t>(list, l.timedCount, 2);
    assert(!rm::TimedIdle(list, l));
    Put<std::int32_t>(list, l.timedCount, -1);
    assert(rm::TimedIdle(list, l));
}

void TestReparations() {
    const rm::Layout l;
    std::vector<unsigned char> diplomacy(0x400, 0);
    std::vector<unsigned char> entries(4 * 16, 0);
    Put<const unsigned char*>(diplomacy.data(), l.reparations, entries.data());
    Put<std::int32_t>(diplomacy.data(), l.reparationsCount, 0);
    assert(rm::ReparationsIdle(diplomacy.data(), 7, l));  // empty list
    int object = 0;
    Put<std::int32_t>(entries.data(), 0, 3);
    Put<void*>(entries.data(), 8, &object);
    Put<std::int32_t>(entries.data(), 16, 7);
    Put<void*>(entries.data(), 24, nullptr);
    Put<std::int32_t>(entries.data(), 32, 7);
    Put<void*>(entries.data(), 40, &object);
    Put<std::int32_t>(diplomacy.data(), l.reparationsCount, 3);
    // The first entry for 7 has no object: the game finds it and returns; the later one does not count.
    assert(rm::ReparationsIdle(diplomacy.data(), 7, l));
    assert(!rm::ReparationsIdle(diplomacy.data(), 3, l));  // an object: the game calls into it
    assert(rm::ReparationsIdle(diplomacy.data(), 9, l));   // not in the list
    // Entries past the count are not read.
    Put<std::int32_t>(entries.data(), 48, 9);
    Put<void*>(entries.data(), 56, &object);
    assert(rm::ReparationsIdle(diplomacy.data(), 9, l));
}

void TestCbMap() {
    const rm::Layout l;
    std::vector<unsigned char> diplomacy(0x400, 0);
    assert(rm::CbMapEmpty(diplomacy.data(), l));
    Put<std::uint64_t>(diplomacy.data(), l.cbMapHead + 8, 1);
    assert(!rm::CbMapEmpty(diplomacy.data(), l));
    Put<std::uint64_t>(diplomacy.data(), l.cbMapHead + 8, 0);
    Put<std::uint64_t>(diplomacy.data(), l.cbMapHead, 0x1234);  // the head pointer is not the size
    assert(rm::CbMapEmpty(diplomacy.data(), l));
}

void TestHelpers() {
    assert(rm::TagIndex(0x0000'0005'0000'0000ull) == 5);
    assert(rm::TagIndex(0x0001'FFFF'0000'0000ull) == -1);
    const unsigned char a[3] = {1, 2, 3}, b[3] = {1, 2, 4};
    assert(rm::Fingerprint(a, 3) != rm::Fingerprint(b, 3));
    assert(rm::Fingerprint(a, 0) == rm::Fingerprint(b, 0));
    rm::Sampler every(3);
    assert(!every.Next() && !every.Next() && every.Next() && !every.Next());
    rm::Sampler all(1);
    assert(all.Next() && all.Next());
}

}  // namespace

int main() {
    TestTruce();
    TestSpy();
    TestTimed();
    TestReparations();
    TestCbMap();
    TestHelpers();
    std::printf("relation_month ok\n");
    return 0;
}
