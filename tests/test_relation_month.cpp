// relation_month: the copies of the two relation loops and the rules on rows and lists laid out as in eu4.exe
// (relation_month_core.hpp).
//
// With BELLOWS_RELATION_MONTH_CORPUS naming a file from the lab's scripts/relation_month_corpus.py, it also
// checks the copies and the rules against the game's own code run under an emulator: the loops' calls, their
// arguments and order, and the registers and frame slots the game's loops leave (with the calls' writes made
// at the same call), and every rule against the real callee on synthetic rows, lists and maps. Without it (CI)
// that part is skipped.
#include "modules/relation_month_core.hpp"

#include <windows.h>

#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <random>
#include <sstream>
#include <string>
#include <vector>

namespace rm = sb::relation_month;

namespace {

template <class T> void Put(unsigned char* base, std::size_t offset, T value) {
    std::memcpy(base + offset, &value, sizeof(value));
}

std::uint64_t Tag(int index, unsigned char byte6 = 0, unsigned char byte7 = 1) {
    return 0x00414243ull | (static_cast<std::uint64_t>(static_cast<std::uint16_t>(index)) << 32) |
           (static_cast<std::uint64_t>(byte6) << 48) | (static_cast<std::uint64_t>(byte7) << 56);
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

void TestTimedList() {
    std::vector<unsigned char> dip(0x400, 0);
    std::vector<unsigned char> lists(3 * 24, 0);
    Put<const unsigned char*>(dip.data(), 0x308, lists.data());
    Put<std::int32_t>(dip.data(), 0x314, 3);
    unsigned char row[rm::kRowSize] = {};
    Put<const unsigned char*>(row, 0, dip.data());
    Put<std::uint64_t>(row, 0x10, Tag(1));
    assert(rm::TimedList(row) == dip.data() + 0x318);  // the target's list is empty: the diplomacy's own
    Put<std::int32_t>(lists.data(), 24 + 0x14, 2);
    assert(rm::TimedList(row) == lists.data() + 24);
    Put<std::int32_t>(lists.data(), 24 + 0x14, -1);  // not 0: still the target's
    assert(rm::TimedList(row) == lists.data() + 24);
    Put<std::uint64_t>(row, 0x10, Tag(3));  // out of range
    assert(rm::TimedList(row) == dip.data() + 0x318);
    Put<std::uint64_t>(row, 0x10, Tag(-1));
    assert(rm::TimedList(row) == dip.data() + 0x318);
}

void TestReparations() {
    const rm::Layout l;
    std::vector<unsigned char> diplomacy(0x400, 0);
    std::vector<unsigned char> entries(4 * 16, 0);
    Put<const unsigned char*>(diplomacy.data(), l.reparations, entries.data());
    Put<std::int32_t>(diplomacy.data(), l.reparationsCount, 0);
    assert(!rm::ReparationsAct(diplomacy.data(), 7, l));  // empty list
    int object = 0;
    Put<std::int32_t>(entries.data(), 0, 3);
    Put<void*>(entries.data(), 8, &object);
    Put<std::int32_t>(entries.data(), 16, 7);
    Put<void*>(entries.data(), 24, nullptr);
    Put<std::int32_t>(entries.data(), 32, 7);
    Put<void*>(entries.data(), 40, &object);
    Put<std::int32_t>(diplomacy.data(), l.reparationsCount, 3);
    // The first entry for 7 has no object: the game finds it and returns; the later one does not count.
    assert(!rm::ReparationsAct(diplomacy.data(), 7, l));
    assert(rm::ReparationsAct(diplomacy.data(), 3, l));  // an object: the game calls into it
    assert(!rm::ReparationsAct(diplomacy.data(), 9, l));  // not in the list
    // Entries past the count are not read.
    Put<std::int32_t>(entries.data(), 48, 9);
    Put<void*>(entries.data(), 56, &object);
    assert(!rm::ReparationsAct(diplomacy.data(), 9, l));
    rm::Marks marks;
    for (int key = -2; key < 12; ++key) {
        assert(marks.RepActs(diplomacy.data(), key, l) == static_cast<int>(rm::ReparationsAct(diplomacy.data(), key, l)));
    }
    Put<std::int32_t>(diplomacy.data(), l.reparationsCount, -1);
    marks.Dirty();
    assert(marks.RepActs(diplomacy.data(), 3, l) == -1);  // a list that cannot be read: the game's call
}

// An MSVC unordered map at +0x338 (head, size), its buckets at +0x348 and mask at +0x360, as the game lays it out;
// only the fields 0x28CAE0 reads. Nodes: next +0, prev +8, key +0x10, list count +0x28.
struct CbMap {
    std::vector<unsigned char> head = std::vector<unsigned char>(0x30, 0);
    std::vector<std::vector<unsigned char>> nodes;
    void Build(unsigned char* dip, const std::vector<std::pair<std::int32_t, std::int32_t>>& keys) {
        nodes.assign(keys.size(), std::vector<unsigned char>(0x30, 0));
        std::vector<unsigned char*> ring = {head.data()};
        for (std::size_t i = 0; i < keys.size(); ++i) {
            Put<std::int32_t>(nodes[i].data(), 0x10, keys[i].first);
            Put<std::int32_t>(nodes[i].data(), 0x28, keys[i].second);
            ring.push_back(nodes[i].data());
        }
        ring.push_back(head.data());
        for (std::size_t i = 1; i + 1 < ring.size(); ++i) {
            Put<unsigned char*>(ring[i], 0, ring[i + 1]);
            Put<unsigned char*>(ring[i], 8, ring[i - 1]);
        }
        Put<unsigned char*>(head.data(), 0, ring[1]);
        Put<unsigned char*>(head.data(), 8, ring[ring.size() - 2]);
        Put<unsigned char*>(dip, 0x338, head.data());
        Put<std::uint64_t>(dip, 0x340, keys.size());
    }
};

void TestCbMarks() {
    const rm::Layout l;
    std::vector<unsigned char> dip(0x400, 0);
    rm::Marks marks;
    CbMap map;
    map.Build(dip.data(), {});
    assert(rm::CbMapEmpty(dip.data(), l));
    assert(marks.HasCb(dip.data(), 3, l) == 0);
    map.Build(dip.data(), {{3, 1}, {5, 0}, {-1, 2}, {70000, 4}, {9, -1}, {9, 2}});
    marks.Dirty();
    assert(marks.HasCb(dip.data(), 3, l) == 1);
    assert(marks.HasCb(dip.data(), 5, l) == 0);   // a node with an empty list
    assert(marks.HasCb(dip.data(), -1, l) == 1);
    assert(marks.HasCb(dip.data(), 4, l) == 0);   // no node
    assert(marks.HasCb(dip.data(), 9, l) == 1);   // of equal keys, the last in list order
    assert(marks.HasCb(dip.data(), static_cast<std::int16_t>(70000), l) == 0);  // a key outside int16 never matches
    // A size that does not match the list: the module leaves the call to the game.
    Put<std::uint64_t>(dip.data(), 0x340, 99);
    marks.Dirty();
    assert(marks.HasCb(dip.data(), 3, l) == -1);
    // Marks are of one diplomacy and stay until Dirty().
    map.Build(dip.data(), {{3, 1}});
    marks.Dirty();
    assert(marks.HasCb(dip.data(), 3, l) == 1);
    Put<std::int32_t>(map.nodes[0].data(), 0x28, 0);
    assert(marks.HasCb(dip.data(), 3, l) == 1);  // stale until forgotten: the module forgets after every call
    marks.Dirty();
    assert(marks.HasCb(dip.data(), 3, l) == 0);
    // A build that fails part-way for another diplomacy must not leave the first one's marks taken as valid: the
    // failed build has already stamped some keys under a new epoch.
    Put<std::int32_t>(map.nodes[0].data(), 0x28, 1);
    marks.Dirty();
    assert(marks.HasCb(dip.data(), 3, l) == 1);
    std::vector<unsigned char> other(0x400, 0);
    CbMap broken;
    broken.Build(other.data(), {{7, 1}, {8, 1}});
    Put<unsigned char*>(broken.nodes[1].data(), 0, nullptr);  // the list ends in a null link
    assert(marks.HasCb(other.data(), 7, l) == -1);
    assert(marks.HasCb(dip.data(), 3, l) == 1);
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
    const std::int32_t rebel = 2, pirate = 3, natives = 4;
    const rm::Specials s{&rebel, &pirate, &natives};
    std::uint64_t t = Tag(5);
    assert(rm::TagExists(reinterpret_cast<const unsigned char*>(&t), s));
    t = Tag(3);
    assert(!rm::TagExists(reinterpret_cast<const unsigned char*>(&t), s));
    t = Tag(5, 7);
    assert(!rm::TagExists(reinterpret_cast<const unsigned char*>(&t), s));
    t = Tag(5, 0, 0);
    assert(!rm::TagExists(reinterpret_cast<const unsigned char*>(&t), s));
    assert(rm::SameCountry(Tag(5), Tag(5, 7)) && !rm::SameCountry(Tag(5), Tag(6)));
    std::uint32_t words[2] = {0x10, 0x1};
    unsigned char set[16] = {};
    Put<std::uint32_t*>(set, 8, words);
    assert(rm::BitSet(set, 4) && !rm::BitSet(set, 5) && rm::BitSet(set, 32));
    std::vector<unsigned char> rows(72 * 3);
    unsigned char vec[16];
    Put<unsigned char*>(vec, 0, rows.data());
    Put<unsigned char*>(vec, 8, rows.data() + 72 * 3);
    assert(static_cast<std::int32_t>(rm::RowCount(vec)) == 3);
    assert(rm::Row(vec, 2) == rows.data() + 144);
}

// --- the loops, with a G that records the calls ------------------------------------------------------------------

struct Recorder {
    struct Call {
        std::string name;
        std::uint64_t a0, a1, a2;
    };
    std::vector<Call> calls;
    void Truce(unsigned char* row) { calls.push_back({"truce", reinterpret_cast<std::uint64_t>(row), 0, 0}); }
    void Spy(unsigned char* row) { calls.push_back({"spy", reinterpret_cast<std::uint64_t>(row), 0, 0}); }
    void RemoveTimed(unsigned char* row, unsigned char* e) {
        calls.push_back({"remove", reinterpret_cast<std::uint64_t>(row), reinterpret_cast<std::uint64_t>(e), 0xFFFFFFFF});
    }
    void Cb(unsigned char* row) { calls.push_back({"cb", reinterpret_cast<std::uint64_t>(row), 0, 0}); }
    void Expire(unsigned char* row, bool alive) {
        calls.push_back({"expire", reinterpret_cast<std::uint64_t>(row), alive ? 1u : 0u, 0});
    }
    std::uint64_t FlowBegin(const unsigned char*, std::uint64_t v) { return v; }
    std::uint64_t FlowEnd(const unsigned char*, std::uint64_t v) { return v; }
    bool FlowAtEnd(std::uint64_t, std::uint64_t, bool v) { return v; }
    bool FlowExists(const unsigned char*, bool v) { return v; }
    bool FlowSame(std::uint64_t, std::uint64_t, bool v) { return v; }
    int FlowIndex(const unsigned char*, int v) { return v; }
    unsigned char* FlowRow(const unsigned char*, std::uint32_t, unsigned char* v) { return v; }
    bool FlowByte7(const unsigned char*, bool v) { return v; }
    bool FlowIs7(const unsigned char*, bool v) { return v; }
    bool FlowBit(const unsigned char*, std::uint32_t, bool v) { return v; }
    bool FlowAlive(const unsigned char*, bool v) { return v; }
    std::uint64_t FlowCount(const unsigned char*, std::uint64_t v) { return v; }
    const unsigned char* FlowTimed(const unsigned char*, const unsigned char* v) { return v; }
    bool FlowBefore(unsigned char*, const std::int32_t*, bool v) { return v; }
    bool FlowByte26(const unsigned char*, bool v) { return v; }
    int FlowPerMille(const unsigned char*, int v) { return v; }
    bool FlowByte24(const unsigned char*, bool v) { return v; }
};

void TestRows() {
    std::vector<unsigned char> country(0x2900, 0);
    unsigned char* dip = country.data() + 0x14F8;
    std::vector<unsigned char> rows(72 * 2, 0);
    for (int i = 0; i < 2; ++i) {
        Put<unsigned char*>(rows.data(), 72 * i, dip);
        Put<std::uint64_t>(rows.data(), 72 * i + 0x10, Tag(i));
    }
    Put<unsigned char*>(country.data(), 0x1510, rows.data());
    Put<unsigned char*>(country.data(), 0x1518, rows.data() + 144);
    // Row 1 has a timed list of three entries: expired (date before the expiry, +0x26 clear), kept (value 1000),
    // expired (value 999, +0x24 clear).
    std::vector<unsigned char> lists(2 * 24, 0), e(3 * 0x30, 0);
    std::vector<unsigned char*> entries = {e.data(), e.data() + 0x30, e.data() + 0x60};
    Put<unsigned char*>(dip, 0x308, lists.data());
    Put<std::int32_t>(dip, 0x314, 2);
    Put<unsigned char**>(lists.data(), 24 + 8, entries.data());
    Put<std::int32_t>(lists.data(), 24 + 0x14, 3);
    const std::int32_t expiry = 500;
    Put<std::int32_t>(entries[0], 0x18, 499);
    Put<std::int32_t>(entries[1], 0x18, 600);
    Put<std::int32_t>(entries[1], 0x20, 1000);
    Put<std::int32_t>(entries[2], 0x18, 600);
    Put<std::int32_t>(entries[2], 0x20, 999);
    Recorder g;
    const rm::RowsIn in{country.data() + 0x14F8 + 0x18, country.data() + 0x1510, 0, &expiry};
    const rm::RowsOut out = rm::Rows(g, in);
    assert(out.any && out.esi == 2 && out.inner);
    // The recorder removes nothing, so the loop sees the same array: the game's index arithmetic takes entry 0
    // again after each removal (offset back by 8, count down by 1) until the count read at the start is used up.
    const auto r0 = reinterpret_cast<std::uint64_t>(rows.data());
    const auto r1 = r0 + 72;
    assert(g.calls.size() == 4 + 3);
    assert(g.calls[0].name == "truce" && g.calls[0].a0 == r0 && g.calls[1].name == "spy");
    assert(g.calls[2].name == "truce" && g.calls[2].a0 == r1 && g.calls[3].name == "spy");
    for (int i = 4; i < 7; ++i) {
        assert(g.calls[i].name == "remove" && g.calls[i].a0 == r1 &&
               g.calls[i].a1 == reinterpret_cast<std::uint64_t>(entries[0]));
    }
    // No rows: nothing, and the game's other exit.
    Put<unsigned char*>(country.data(), 0x1518, rows.data());
    Recorder none;
    assert(!rm::Rows(none, in).any && none.calls.empty());
}

void TestTargets() {
    const std::int32_t rebel = 90, pirate = 91, natives = 92;
    const rm::Specials s{&rebel, &pirate, &natives};
    std::vector<std::vector<unsigned char>> countries(4, std::vector<unsigned char>(0x2900, 0));
    std::vector<std::vector<unsigned char>> discs(4, std::vector<unsigned char>(0xA00, 0));
    std::uint32_t words[4] = {};
    std::vector<unsigned char> rows(72 * 4, 0);
    unsigned char* me = countries[0].data();
    Put<unsigned char*>(me, 0x1510, rows.data());
    Put<std::uint64_t>(me, 0x20, Tag(0));
    for (int i = 0; i < 4; ++i) {
        Put<std::uint64_t>(countries[i].data(), 0x20, Tag(i));
        Put<unsigned char*>(countries[i].data(), 0x14B0, discs[i].data());
        Put<std::uint32_t*>(discs[i].data(), 0x5E0, words);
    }
    discs[1][0x959] = 0x10;  // 1 tracks discovery and has not discovered country 0: casus belli expirations
    discs[2][0x959] = 0x10;
    words[0] = 1;            // ...everyone has discovered 0, so 2 gets the expirations
    std::uint32_t words1[4] = {};
    Put<std::uint32_t*>(discs[1].data(), 0x5E0, words1);
    Put<std::int32_t>(countries[2].data(), 0x1344, 3);  // 2 has provinces: alive
    Put<std::uint64_t>(countries[3].data(), 0x20, Tag(91));  // the pirates: skipped
    std::vector<unsigned char*> list = {countries[0].data(), countries[1].data(), countries[2].data(), countries[3].data()};
    std::vector<unsigned char> holder(16);
    Put<unsigned char**>(holder.data(), 0, list.data());
    Put<unsigned char**>(holder.data(), 8, list.data() + list.size());
    Recorder g;
    const rm::TargetsOut out = rm::Targets(g, rm::TargetsIn{me, me + 0x20, holder.data()}, s);
    assert(g.calls.size() == 2);
    assert(g.calls[0].name == "cb" && g.calls[0].a0 == reinterpret_cast<std::uint64_t>(rows.data() + 72));
    assert(g.calls[1].name == "expire" && g.calls[1].a0 == reinterpret_cast<std::uint64_t>(rows.data() + 144) &&
           g.calls[1].a1 == 1);
    assert(out.ran && out.lastCountry == countries[3].data() && out.slot278 == Tag(91));
    assert(out.lastTag == Tag(2) && out.lastRow == rows.data() + 144);
}

// --- the corpus ---------------------------------------------------------------------------------------------------

constexpr std::uintptr_t kArena = 0x1F00'0000'0000ull;
constexpr std::size_t kArenaSize = 0x80'0000;

struct Write {
    std::uint64_t address;
    std::vector<unsigned char> bytes;
};
struct CaseCall {
    std::string name;
    std::uint64_t a0, a1, a2;
    std::vector<Write> writes;
};
struct Case {
    std::string kind;
    std::vector<std::uint64_t> head;
    std::vector<Write> memory;
    std::vector<CaseCall> calls;
    std::vector<std::vector<std::uint64_t>> results;
};

std::vector<unsigned char> Hex(const std::string& s) {
    std::vector<unsigned char> out(s.size() / 2);
    for (std::size_t i = 0; i < out.size(); ++i) out[i] = static_cast<unsigned char>(std::stoul(s.substr(2 * i, 2), nullptr, 16));
    return out;
}

std::vector<std::uint64_t> Numbers(std::istringstream& in) {
    std::vector<std::uint64_t> v;
    std::string w;
    while (in >> w) v.push_back(std::stoull(w, nullptr, 16));
    return v;
}

void Apply(const std::vector<Write>& writes) {
    for (const Write& w : writes) std::memcpy(reinterpret_cast<void*>(w.address), w.bytes.data(), w.bytes.size());
}
void Clear(const std::vector<Write>& writes) {
    for (const Write& w : writes) std::memset(reinterpret_cast<void*>(w.address), 0, w.bytes.size());
}

// The game's calls in the case's order; each makes the writes the game's stub made.
struct Replay : Recorder {
    const Case* c = nullptr;
    std::size_t next = 0;
    bool ok = true;
    std::string why;
    void Check(const char* name, std::uint64_t a0, std::uint64_t a1, std::uint64_t a2) {
        if (!ok) return;
        if (next >= c->calls.size()) {
            ok = false;
            why = std::string("an extra call of ") + name;
            return;
        }
        const CaseCall& want = c->calls[next++];
        if (want.name != name || want.a0 != a0 || want.a1 != a1 || want.a2 != a2) {
            ok = false;
            char buf[200];
            std::snprintf(buf, sizeof(buf), "call %zu: %s %llX %llX %llX, the game's %s %llX %llX %llX", next - 1, name,
                          static_cast<unsigned long long>(a0), static_cast<unsigned long long>(a1),
                          static_cast<unsigned long long>(a2), want.name.c_str(), static_cast<unsigned long long>(want.a0),
                          static_cast<unsigned long long>(want.a1), static_cast<unsigned long long>(want.a2));
            why = buf;
            return;
        }
        Apply(want.writes);
    }
    void Truce(unsigned char* row) { Check("truce", reinterpret_cast<std::uint64_t>(row), 0, 0); }
    void Spy(unsigned char* row) { Check("spy", reinterpret_cast<std::uint64_t>(row), 0, 0); }
    void RemoveTimed(unsigned char* row, unsigned char* e) {
        Check("remove", reinterpret_cast<std::uint64_t>(row), reinterpret_cast<std::uint64_t>(e), 0xFFFFFFFF);
    }
    void Cb(unsigned char* row) { Check("cb", reinterpret_cast<std::uint64_t>(row), 0, 0); }
    void Expire(unsigned char* row, bool alive) { Check("expire", reinterpret_cast<std::uint64_t>(row), alive ? 1 : 0, 0); }
};

struct Tally {
    long cases = 0, failures = 0, idle = 0, busy = 0;
};

void Fail(Tally& t, const Case& c, const std::string& why) {
    if (++t.failures <= 20) std::printf("corpus: %s %llX: %s\n", c.kind.c_str(), static_cast<unsigned long long>(c.head[0]), why.c_str());
}

constexpr std::uint64_t kFill = 0xA5A5A5A5A5A5A5A5ull;

void CheckCase(const Case& c, Tally& t, rm::Marks& marks) {
    const rm::Layout l;
    ++t.cases;
    marks.Dirty();
    auto ptr = [](std::uint64_t v) { return reinterpret_cast<unsigned char*>(v); };
    if (c.kind == "L1") {
        const std::int32_t sp[3] = {static_cast<std::int32_t>(c.head[1]), static_cast<std::int32_t>(c.head[2]),
                                    static_cast<std::int32_t>(c.head[3])};
        const rm::Specials s{&sp[0], &sp[1], &sp[2]};
        unsigned char* me = ptr(c.head[4]);
        const std::uint64_t holder = c.head[5];
        Replay g;
        g.c = &c;
        const rm::TargetsOut out = rm::Targets(g, rm::TargetsIn{me, ptr(c.head[6]), ptr(holder + 0x1CE8)}, s);
        if (g.ok && g.next != c.calls.size()) {
            g.ok = false;
            g.why = "missed calls";
        }
        if (!g.ok) return Fail(t, c, g.why);
        const auto& r = c.results.at(0);
        const std::uint64_t countries = holder + 0x1CE8;
        const std::uint64_t want[] = {0x2F40A5,
                                      out.end,
                                      out.ran ? reinterpret_cast<std::uint64_t>(out.lastCountry) : kFill,
                                      countries,
                                      out.rowed ? reinterpret_cast<std::uint64_t>(out.lastRow) : holder,
                                      out.end, countries, countries, out.end, countries, out.slot278,
                                      out.tagged ? out.lastTag : kFill, out.owned ? out.ownTag : kFill};
        for (std::size_t i = 0; i < std::size(want); ++i) {
            if (r.at(i) != want[i]) return Fail(t, c, "state " + std::to_string(i) + " differs");
        }
        return;
    }
    if (c.kind == "L2") {
        unsigned char* me = ptr(c.head[1]);
        const auto expiry = static_cast<std::int32_t>(c.head[2]);
        Replay g;
        g.c = &c;
        const rm::RowsOut out = rm::Rows(g, rm::RowsIn{me + 0x14F8 + 0x18, me + 0x1510, 0, &expiry});
        if (g.ok && g.next != c.calls.size()) {
            g.ok = false;
            g.why = "missed calls";
        }
        if (!g.ok) return Fail(t, c, g.why);
        const auto& r = c.results.at(0);
        const std::uint64_t want[] = {out.any ? 0x2F4217u : 0x2F4220u, out.esi, out.ebxSet ? out.ebx : kFill,
                                      reinterpret_cast<std::uint64_t>(me + 0x14F8), 0, out.esi};
        for (std::size_t i = 0; i < std::size(want); ++i) {
            if (r.at(i) != want[i]) return Fail(t, c, "state " + std::to_string(i) + " differs");
        }
        return;
    }
    if (c.kind == "AT" || c.kind == "AS") {
        const auto& r = c.results.at(0);
        const bool changed = r.at(0) != 0, faulted = r.at(1) != 0;
        bool idle;
        if (c.kind == "AT") {
            rm::Dates d;
            d.current = static_cast<std::int32_t>(c.head[2]);
            d.start = static_cast<std::int32_t>(c.head[3]);
            d.unset = static_cast<std::int32_t>(c.head[4]);
            idle = rm::TruceIdle(ptr(c.head[1]), l, d);
        } else {
            idle = rm::SpyIdle(ptr(c.head[1]), l);
        }
        idle ? ++t.idle : ++t.busy;
        if (idle && (changed || faulted)) Fail(t, c, "the rule says idle, the game wrote");
        return;
    }
    if (c.kind == "AL") {
        if (reinterpret_cast<std::uint64_t>(rm::TimedList(ptr(c.head[1]))) != c.results.at(0).at(0)) Fail(t, c, "another list");
        return;
    }
    if (c.kind == "AC") {
        unsigned char* dip = ptr(c.head[1]);
        for (const auto& r : c.results) {
            const int has = marks.HasCb(dip, static_cast<std::int32_t>(r.at(0)), l);
            const bool game = r.at(2) != 0;
            has == 0 ? ++t.idle : ++t.busy;
            if (has != static_cast<int>(game)) return Fail(t, c, "a casus belli mark differs");
            if (!game && (r.at(3) != 0 || r.at(4) != 0)) return Fail(t, c, "0xA6BCF0 wrote with no casus belli");
        }
        (void)rm::ListsFingerprint(dip, l);
        return;
    }
    if (c.kind == "AR") {
        unsigned char* dip = ptr(c.head[1]);
        for (const auto& r : c.results) {
            const auto target = static_cast<std::int32_t>(r.at(0));
            const bool acts = r.at(1) != 0;
            acts ? ++t.busy : ++t.idle;
            if (rm::ReparationsAct(dip, target, l) != acts) return Fail(t, c, "the reparations search differs");
            if (marks.RepActs(dip, target, l) != static_cast<int>(acts)) return Fail(t, c, "a reparations mark differs");
            if (!acts && (r.at(2) != 0 || r.at(3) != 0)) return Fail(t, c, "0xA6BEE0 wrote with alive 0 and no object");
        }
        return;
    }
    if (c.kind == "AH") {
        const std::int32_t sp[3] = {static_cast<std::int32_t>(c.head[1]), static_cast<std::int32_t>(c.head[2]),
                                    static_cast<std::int32_t>(c.head[3])};
        const rm::Specials s{&sp[0], &sp[1], &sp[2]};
        const auto& r = c.results.at(0);
        const unsigned char* p = ptr(r[0]);
        const std::uint64_t tag = rm::At<std::uint64_t>(p, 0);
        const unsigned char* value = ptr(r[6]);
        const std::uint64_t mine[] = {
            rm::TagExists(p, s) ? 1u : 0u,
            rm::SameCountry(tag, r[1]) ? 1u : 0u,
            static_cast<std::uint32_t>(rm::TagIndex(tag)),
            rm::BitSet(ptr(r[2]), static_cast<std::uint32_t>(r[3])) ? 1u : 0u,
            rm::RowCount(ptr(r[4])),
            reinterpret_cast<std::uint64_t>(rm::Row(ptr(r[4]), static_cast<std::uint32_t>(r[5]))),
            static_cast<std::uint32_t>(rm::At<std::int32_t>(value, 0) / 1000),
            rm::At<std::int32_t>(value, 0) < rm::At<std::int32_t>(value, 4) ? 1u : 0u,
            rm::At<std::int32_t>(p, 8) == 0 ? 1u : 0u,
            p[6] == 7 ? 1u : 0u,
        };
        for (std::size_t i = 0; i < std::size(mine); ++i) {
            if (r.at(7 + i) != mine[i]) return Fail(t, c, "helper " + std::to_string(i) + " differs");
        }
        return;
    }
    Fail(t, c, "unknown kind");
}

void RunCorpus() {
    const char* path = std::getenv("BELLOWS_RELATION_MONTH_CORPUS");
    if (path == nullptr || *path == 0) {
        std::printf("relation_month corpus: skipped (BELLOWS_RELATION_MONTH_CORPUS not set)\n");
        return;
    }
    void* arena = VirtualAlloc(reinterpret_cast<void*>(kArena), kArenaSize, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (arena != reinterpret_cast<void*>(kArena)) {
        std::printf("relation_month corpus: the arena at %llX could not be mapped\n", static_cast<unsigned long long>(kArena));
        std::exit(1);
    }
    std::ifstream in(path);
    if (!in) {
        std::printf("relation_month corpus: cannot read %s\n", path);
        std::exit(1);
    }
    rm::Marks marks;
    Tally all;
    std::vector<std::pair<std::string, Tally>> kinds;
    Case c;
    std::string line;
    while (std::getline(in, line)) {
        if (line.empty() || line[0] == '#') continue;
        std::istringstream words(line);
        std::string kind;
        words >> kind;
        if (kind == "M" || kind == "W") {
            std::string a, h;
            words >> a >> h;
            Write w{std::stoull(a, nullptr, 16), Hex(h)};
            if (kind == "M") {
                Apply({w});
                c.memory.push_back(std::move(w));
            } else {
                c.calls.back().writes.push_back(std::move(w));
            }
        } else if (kind == "C") {
            CaseCall call;
            words >> call.name;
            const auto v = Numbers(words);
            call.a0 = v.at(0);
            call.a1 = v.at(1);
            call.a2 = v.at(2);
            c.calls.push_back(std::move(call));
        } else if (kind == "R") {
            c.results.push_back(Numbers(words));
        } else if (kind == "E") {
            Tally* t = nullptr;
            for (auto& k : kinds) {
                if (k.first == c.kind) t = &k.second;
            }
            if (t == nullptr) {
                kinds.push_back({c.kind, Tally{}});
                t = &kinds.back().second;
            }
            CheckCase(c, *t, marks);
            Clear(c.memory);
            for (const CaseCall& call : c.calls) Clear(call.writes);
            c = Case{};
        } else {
            c = Case{};
            c.kind = kind;
            c.head = Numbers(words);
        }
    }
    long failures = 0;
    for (const auto& [kind, t] : kinds) {
        std::printf("relation_month corpus %s: %ld cases, %ld idle / %ld busy, %ld differences\n", kind.c_str(), t.cases,
                    t.idle, t.busy, t.failures);
        failures += t.failures;
    }
    if (failures != 0) std::exit(1);
}

}  // namespace

// 0x28AB40 written out against Progress, on random diplomacies: the same relations advanced in the same order, also
// when an advance changes the lists or moves them.
struct ProgressWorld {
    std::vector<unsigned char> dip = std::vector<unsigned char>(0x60);
    std::vector<unsigned char> rows, lists, moved;
    std::vector<std::vector<unsigned char>> relations;
    std::vector<std::vector<unsigned char*>> items;
    int count = 0, moveAt = -1, clearAt = -1;
    std::vector<int> order;  // what was advanced

    ProgressWorld(std::mt19937& rng) {
        count = static_cast<int>(rng() % 60);
        rows.resize(rm::kRowSize * count + 8);
        lists.resize(rm::kListSize * count + 8);
        items.resize(count);
        relations.reserve(1000);
        for (int i = 0; i < count; ++i) {
            unsigned char* row = rows.data() + rm::kRowSize * i;
            Put<const unsigned char*>(row, 0, dip.data());
            Put(row, rm::kRowOwnerTag, Tag(7));
            Put(row, rm::kRowTargetTag, Tag(i));
            const int n = rng() % 6 == 0 ? static_cast<int>(rng() % 4) : 0;
            for (int k = 0; k < n; ++k) {
                auto& r = relations.emplace_back(0x40);
                Put<std::int32_t>(r.data(), 0, static_cast<std::int32_t>(relations.size()));
                Put(r.data(), rm::kRelationTarget, Tag(rng() % 3 ? i : static_cast<int>(rng() % 60)));
                items[i].push_back(r.data());
            }
            unsigned char* list = lists.data() + rm::kListSize * i;
            Put<unsigned char* const*>(list, rm::kListData, items[i].data());
            Put<std::int32_t>(list, rm::kListItems, n);
        }
        Put<const unsigned char*>(dip.data(), rm::kDipRows, rows.data());
        Put<const unsigned char*>(dip.data(), rm::kDipRowsEnd, rows.data() + rm::kRowSize * count);
        Put<const unsigned char*>(dip.data(), rm::kDipLists, lists.data());
        Put<std::int32_t>(dip.data(), rm::kDipListCount, count);
        moveAt = static_cast<int>(rng() % 6);
        clearAt = static_cast<int>(rng() % 6);
    }

    void Advance(unsigned char* relation) {
        order.push_back(rm::At<std::int32_t>(relation, 0));
        const int n = static_cast<int>(order.size());
        if (n == moveAt) {  // the lists move
            moved = lists;
            Put<const unsigned char*>(dip.data(), rm::kDipLists, moved.data());
        }
        if (n == clearAt && count > 0) {  // a later list empties, another fills up again
            auto* at = const_cast<unsigned char*>(rm::At<const unsigned char*>(dip.data(), rm::kDipLists));
            Put<std::int32_t>(at + rm::kListSize * (count - 1), rm::kListItems, 0);
            const int half = count / 2;
            Put<std::int32_t>(at + rm::kListSize * half, rm::kListItems, static_cast<std::int32_t>(items[half].size()));
        }
    }

    void AsGame() {
        const std::int32_t n = rm::DipRows(dip.data());
        for (std::int32_t i = 0; i < n; ++i) {
            const auto* base = rm::At<const unsigned char*>(dip.data(), 0x18);
            const auto* row = base + 0x48 * i;
            const int target = static_cast<std::int16_t>(rm::At<std::uint64_t>(row, 0x10) >> 32);
            const auto* owner = rm::At<const unsigned char*>(row, 0);
            const auto* list = rm::At<const unsigned char*>(owner, 0x38) + target * 24;
            auto* const* p = rm::At<unsigned char* const*>(list, 8);
            auto* const* e = p + rm::At<std::int32_t>(list, 0x14);
            for (; p != e; ++p) {
                if (static_cast<std::uint16_t>(rm::At<std::uint64_t>(*p, 0x18) >> 32) ==
                    static_cast<std::uint16_t>(rm::At<std::uint64_t>(row, 0x10) >> 32)) {
                    Advance(*p);
                }
            }
        }
    }
};

void TestProgress() {
    std::size_t advanced = 0;
    for (unsigned seed = 0; seed < 4000; ++seed) {
        std::mt19937 a(seed), b(seed);
        ProgressWorld game(a), module(b);
        assert(rm::RowsInPlace(module.dip.data()));
        game.AsGame();
        assert(rm::Progress(module, module.dip.data()));
        assert(game.order == module.order);
        advanced += game.order.size();
        if (module.count > 1) {  // a row that names another country is seen
            Put(module.rows.data() + rm::kRowSize, rm::kRowTargetTag, Tag(0));
            assert(!rm::RowsInPlace(module.dip.data()));
            Put<std::int32_t>(module.dip.data(), rm::kDipListCount, module.count - 1);
            const std::size_t before = module.order.size();
            assert(!rm::Progress(module, module.dip.data()) && module.order.size() == before);
        }
    }
    assert(advanced > 10000);
}

int main() {
    TestProgress();
    TestTruce();
    TestSpy();
    TestTimedList();
    TestReparations();
    TestCbMarks();
    TestCbMap();
    TestHelpers();
    TestRows();
    TestTargets();
    RunCorpus();
    std::printf("relation_month ok\n");
    return 0;
}
