// unit_name_index: the set against the game's walk on unit lists laid out as in eu4.exe (unit_name_index_core.hpp).
#include "modules/unit_name_index_core.hpp"

#include <cassert>
#include <cstdio>
#include <cstring>
#include <deque>
#include <random>
#include <string>
#include <vector>

namespace un = sb::unit_name_index;

namespace {

// A unit whose name is a std::string as the game lays it out (the unit itself stands for its name string here).
struct FakeUnit {
    unsigned char bytes[32] = {};
    std::string heap;  // the text of a long name
};

struct FakeNode {
    void* unit = nullptr;
    void* unused = nullptr;
    FakeNode* next = nullptr;
};

struct FakeList {
    std::deque<FakeUnit> units;
    std::deque<FakeNode> nodes;
    unsigned char country[un::kUnitList + 8] = {};

    void Add(const std::string& name) {
        FakeUnit& u = units.emplace_back();
        const std::size_t size = name.size();
        std::size_t cap = 15;
        if (size < 16) {
            std::memcpy(u.bytes, name.data(), size);
        } else {
            u.heap = name;
            const char* p = u.heap.data();
            std::memcpy(u.bytes, &p, sizeof p);
            cap = size;
        }
        std::memcpy(u.bytes + 0x10, &size, sizeof size);
        std::memcpy(u.bytes + 0x18, &cap, sizeof cap);
        FakeNode& n = nodes.emplace_back();
        n.unit = &u;
        if (nodes.size() > 1) nodes[nodes.size() - 2].next = &n;
        void* head = &nodes.front();
        std::memcpy(country + un::kUnitList, &head, sizeof head);
    }

    void* Head() const { return un::Head(country); }
};

const unsigned char* NameOf(void* unit) { return static_cast<FakeUnit*>(unit)->bytes; }

// The set and the walk agree for this candidate; returns the node.
void* Same(const FakeList& list, un::NameSet& set, const std::string& candidate) {
    const un::WalkAnswer walk = un::Walk(list.Head(), candidate, NameOf);
    void* found = set.Find(candidate);
    assert(found == walk.node);
    assert(set.empty() == walk.empty);
    return found;
}

void TestEmptyList() {
    FakeList list;
    un::NameSet set;
    assert(set.Build(list.Head(), NameOf));
    assert(set.built() && set.empty() && set.read() == 0);
    const un::WalkAnswer walk = un::Walk(list.Head(), "1st Army", NameOf);
    assert(walk.empty && walk.node == nullptr && walk.read == 0);
    assert(Same(list, set, "1st Army") == nullptr);
    assert(Same(list, set, "") == nullptr);
}

void TestDuplicatesFirstWins() {
    FakeList list;
    for (const char* n : {"Army of Moscow", "2nd Army", "Army of Moscow", "2nd Army", "Army of Moscow"}) list.Add(n);
    un::NameSet set;
    assert(set.Build(list.Head(), NameOf) && set.read() == 5);
    assert(Same(list, set, "Army of Moscow") == &list.nodes[0]);
    assert(Same(list, set, "2nd Army") == &list.nodes[1]);
    assert(Same(list, set, "3rd Army") == nullptr);
}

void TestEmptyName() {
    FakeList list;
    list.Add("1st Army");
    list.Add("");
    list.Add("");
    un::NameSet set;
    assert(set.Build(list.Head(), NameOf));
    assert(Same(list, set, "") == &list.nodes[1]);
}

void TestInlineLimit() {
    FakeList list;
    const std::string n15(15, 'a'), n16(16, 'a'), n17(17, 'a'), n31(31, 'b');
    for (const auto& n : {n15, n16, n17, n31}) list.Add(n);
    un::NameSet set;
    assert(set.Build(list.Head(), NameOf));
    assert(Same(list, set, n15) == &list.nodes[0]);
    assert(Same(list, set, n16) == &list.nodes[1]);
    assert(Same(list, set, n17) == &list.nodes[2]);
    assert(Same(list, set, n31) == &list.nodes[3]);
    assert(Same(list, set, std::string(14, 'a')) == nullptr);
    assert(Same(list, set, std::string(18, 'a')) == nullptr);
    assert(un::View(list.units[0].bytes).data() == reinterpret_cast<const char*>(list.units[0].bytes));
    assert(un::View(list.units[1].bytes).data() == list.units[1].heap.data());
}

void TestBytesAndCase() {
    FakeList list;
    const std::string polish = "1. Armia Wielkopolska \xC5\x81\xC3\xB3\x64\xC5\xBA";  // Łódź
    const std::string cjk = "\xE7\xAC\xAC\xE4\xB8\x80\xE5\x86\x9B";                    // 第一军
    const std::string latin1 = "Arm\xE9\x65 du Nord";                                  // a Latin-1 byte
    for (const auto& n : {polish, cjk, latin1, std::string("1st Army")}) list.Add(n);
    un::NameSet set;
    assert(set.Build(list.Head(), NameOf));
    assert(Same(list, set, polish) == &list.nodes[0]);
    assert(Same(list, set, cjk) == &list.nodes[1]);
    assert(Same(list, set, latin1) == &list.nodes[2]);
    assert(Same(list, set, "1st army") == nullptr);  // a case-only difference is another name
    assert(Same(list, set, "1ST ARMY") == nullptr);
    assert(Same(list, set, cjk.substr(0, 6)) == nullptr);
    std::string nul = "1st Army";
    nul.push_back('\0');
    assert(Same(list, set, nul) == nullptr);  // the size counts
}

// Random lists with many duplicates and numbered names: the set answers every candidate as the walk does.
void TestRandom() {
    std::mt19937 rng(0x2CE9D0);
    for (int round = 0; round < 50; ++round) {
        FakeList list;
        const int units = static_cast<int>(rng() % 400);
        for (int i = 0; i < units; ++i) {
            const int k = static_cast<int>(rng() % 300);
            list.Add(k % 7 == 0 ? std::string("Garrison") : std::to_string(k) + (k % 2 ? "th Regiment of the Line" : "th"));
        }
        un::NameSet set;
        assert(set.Build(list.Head(), NameOf) && set.read() == static_cast<std::size_t>(units));
        for (int k = 0; k < 320; ++k) {
            Same(list, set, std::to_string(k) + "th");
            Same(list, set, std::to_string(k) + "th Regiment of the Line");
        }
        Same(list, set, "Garrison");
    }
}

// A set built for one list and built again for another answers for the second only.
void TestRebuild() {
    FakeList a, b;
    a.Add("1st Army");
    b.Add("2nd Army");
    un::NameSet set;
    assert(set.Build(a.Head(), NameOf));
    assert(set.Find("1st Army") == &a.nodes[0]);
    assert(set.Build(b.Head(), NameOf));
    assert(set.Find("1st Army") == nullptr && set.Find("2nd Army") == &b.nodes[0]);
    set.Reset();
    assert(!set.built() && set.empty());
}

// The crash of 6 December (Russia 1719): a set of a small list in a table grown for a large one, whose units were
// renamed or freed before the set was emptied. Emptying it must not read their names (MSVC's clear() then erases
// node by node and placed each key again by hashing its text).
void TestStaleKeys() {
    FakeList big;
    for (int i = 0; i < 3000; ++i) big.Add(std::to_string(i) + "th Regiment");
    un::NameSet set;
    assert(set.Build(big.Head(), NameOf) && set.read() == 3000);
    for (int round = 0; round < 20; ++round) {
        FakeList small;
        for (int i = 0; i < 5; ++i) small.Add("Army of Province " + std::to_string(round * 10 + i));
        assert(set.Build(small.Head(), NameOf) && set.read() == 5);
        assert(set.Find("Army of Province " + std::to_string(round * 10 + 2)) == &small.nodes[2]);
        // the units go away or are renamed before the next call
        for (auto& u : small.units) {
            std::memset(u.bytes, 0xCD, sizeof u.bytes);
            u.heap.assign(40, '\xCD');
        }
        set.Reset();
        assert(!set.built() && set.empty());
    }
    FakeList last;
    last.Add("1st Army");
    assert(set.Build(last.Head(), NameOf));
    assert(Same(last, set, "1st Army") == &last.nodes[0]);
    assert(Same(last, set, "2nd Army") == nullptr);
}

void TestUseSet() {
    assert(!un::UseSet(0));
    assert(un::UseSet(1) && un::UseSet(50));
}

// The game's sequences of walks and the checker's verdicts.
void TestChecker() {
    {  // list name free at once: one walk, then the return
        un::Checker c;
        assert(c.WalkStarts(false, true) == 0);
        assert(c.Returns() == 0 && c.checked() == 1);
    }
    {  // three list names taken, the fourth free
        un::Checker c;
        assert(c.WalkStarts(true, true) == 0);
        assert(c.WalkStarts(true, true) == 0);
        assert(c.WalkStarts(true, true) == 0);
        assert(c.WalkStarts(false, true) == 0);
        assert(c.Returns() == 0 && c.checked() == 4);
    }
    {  // the set says taken, the game's walk did not find it (it returned)
        un::Checker c;
        assert(c.WalkStarts(true, true) == 0);
        assert(c.Returns() == 1);
    }
    {  // the set says free, the game's walk found it (another walk followed)
        un::Checker c;
        assert(c.WalkStarts(false, true) == 0);
        assert(c.WalkStarts(false, true) == 1);
        assert(c.Returns() == 0 && c.checked() == 2);
    }
    {  // a numbered candidate equal to the key: the game returns either way, nothing to check
        un::Checker c;
        assert(c.WalkStarts(true, true) == 0);
        assert(c.WalkStarts(true, false) == 0);
        assert(c.Returns() == 0 && c.checked() == 1);
    }
    {  // a return with no walk (an empty call) checks nothing
        un::Checker c;
        assert(c.Returns() == 0 && c.checked() == 0);
    }
}

}  // namespace

int main() {
    TestEmptyList();
    TestDuplicatesFirstWins();
    TestEmptyName();
    TestInlineLimit();
    TestBytesAndCase();
    TestRandom();
    TestRebuild();
    TestStaleKeys();
    TestUseSet();
    TestChecker();
    std::puts("unit_name_index: ok");
    return 0;
}
