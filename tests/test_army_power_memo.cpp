// army_power_memo: the input walk on generated countries. A walk that records and a walk that compares visit the same
// words: a country compares equal to its own record, and a change of any one input the sum reads makes the compare
// fail (or refuse). The cases the walk must refuse: modifiers being recalculated, an army of the rebel tag or of another
// country, a regiment of another unit, a country whose tag does not lead back to it. That the game's own function
// gives the kept sum whenever the walk compares equal is the module's "verify" in the game.
#include "modules/army_power_memo_core.hpp"

#include <cassert>
#include <cstdio>
#include <cstring>
#include <functional>
#include <memory>
#include <vector>

namespace {

namespace ap = sb::army_power;

constexpr std::uintptr_t kArmyVtable = 0x1000, kNavyVtable = 0x2000, kRegimentVtable = 0x3000;
constexpr std::int16_t kOwnTag = 5, kOtherTag = 6, kRebelTag = 7;

struct Block {
    std::vector<unsigned char> bytes;
    explicit Block(std::size_t n) : bytes(n, 0) {}
    unsigned char* p() { return bytes.data(); }
};

template <class T>
void Put(unsigned char* base, std::size_t offset, T value) {
    std::memcpy(base + offset, &value, sizeof(T));
}

std::uint64_t TagWord(std::int16_t index) { return static_cast<std::uint64_t>(static_cast<std::uint16_t>(index)) << 32 | 0x41; }

// One country with two armies (three regiments each, a leader on the first), a fleet, a technology object, a modifier
// list, two special units and one rented army entry.
struct World {
    ap::Layout L;
    Block country{0x9900};
    Block other{0x9900};
    Block tech{0x80};
    std::vector<std::uint64_t> pairs{0x0000000500000106ull, 0x0000000700000107ull, 0x000003E8000001D5ull};
    std::vector<std::uint64_t> leaderPairs{0x0000000200000022ull};
    Block leader{0x100};
    Block specialA{0x40}, specialB{0x40};
    std::vector<const unsigned char*> specials;
    Block company{0x40};
    Block hired{32};
    std::vector<std::unique_ptr<Block>> units, nodes, regiments;
    std::vector<std::vector<const unsigned char*>> regimentLists;
    std::vector<const unsigned char*> countries = std::vector<const unsigned char*>(16, nullptr);

    World() {
        unsigned char* c = country.p();
        Put(c, L.countryTag, TagWord(kOwnTag));
        Put<std::int32_t>(c, L.modifierState, 2);
        Put<std::int32_t>(c, L.maxMorale, 3500);
        Put(c, L.technology, tech.p());
        for (std::size_t i = 0; i < L.techWords; ++i) Put<std::int32_t>(tech.p(), L.techFirst + 4 * i, 10 + static_cast<int>(i));
        unsigned char* list = c + L.modifiers;
        Put<std::uint8_t>(list, L.listDense, 0);
        Put<std::int32_t>(list, L.listCount, static_cast<std::int32_t>(pairs.size()));
        Put(list, L.listPairs, pairs.data());
        Put(leader.p(), 0, kArmyVtable + 0x100);
        // the leader's modifier list sits inside the leader block here; the walk only needs a pointer
        Put(leader.p(), L.leaderModifiers, leader.p() + 0x80);
        Put(leader.p() + 0x80, L.listCount, static_cast<std::int32_t>(leaderPairs.size()));
        Put(leader.p() + 0x80, L.listPairs, leaderPairs.data());
        Put(specialA.p(), L.specialModifier, specialB.p());
        Put(specialB.p(), L.specialModifier, specialA.p());
        specials = {specialA.p(), specialB.p()};
        Put(c, L.specials, specials.data());
        Put<std::int32_t>(c, L.specialCount, 2);
        Put<std::int32_t>(hired.p(), 0, 9);
        Put(hired.p(), 8, company.p());
        Put<std::int32_t>(company.p(), L.hireDate, 1719 * 365);
        Put(c, L.hired, hired.p());
        Put<std::int32_t>(c, L.hiredCount, 1);
        const unsigned char* next = nullptr;
        regimentLists.resize(3);
        for (int u = 2; u >= 0; --u) {
            auto unit = std::make_unique<Block>(0x240);
            const bool army = u < 2;
            Put(unit->p(), 0, army ? kArmyVtable : kNavyVtable);
            Put(unit->p(), L.owner, TagWord(kOwnTag));
            Put(unit->p(), L.mercenary, u == 1 ? company.p() : nullptr);
            Put<std::uint64_t>(unit->p(), L.rentedTag, u == 1 ? (0x0100000000000000ull | TagWord(kOtherTag)) : 0);
            if (u == 0) Put(unit->p(), L.leader, leader.p());
            for (int r = 0; army && r < 3; ++r) {
                auto reg = std::make_unique<Block>(0x80);
                Put(reg->p(), 0, kRegimentVtable);
                Put(reg->p(), L.regimentType, reinterpret_cast<std::uintptr_t>(this) + 0x10 * r);
                Put<std::int32_t>(reg->p(), L.regimentStrength, 1000 - 100 * r);
                Put<std::int32_t>(reg->p() + 4, L.regimentStrength, 3000);  // morale: not an input
                Put<std::int32_t>(reg->p(), L.regimentDrill, 50 * r);
                Put(reg->p(), L.regimentUnit, unit->p());
                Put<std::int32_t>(reg->p(), L.regimentCategory, r % 2);
                Put<std::int32_t>(reg->p(), L.regimentUsedCategory, r);
                regimentLists[static_cast<std::size_t>(u)].push_back(reg->p());
                regiments.push_back(std::move(reg));
            }
            auto& regs = regimentLists[static_cast<std::size_t>(u)];
            Put(unit->p(), L.regiments, regs.data());
            Put(unit->p(), L.regimentsEnd, regs.data() + regs.size());
            auto node = std::make_unique<Block>(0x18);
            Put(node->p(), 0, unit->p());
            Put(node->p(), 0x10, next);
            next = node->p();
            units.push_back(std::move(unit));
            nodes.push_back(std::move(node));
        }
        Put(c, L.units, next);
        countries[kOwnTag] = country.p();
        countries[kOtherTag] = other.p();
    }

    static bool IsArmy(const unsigned char* unit) {
        std::uintptr_t v;
        std::memcpy(&v, unit, sizeof v);
        return v == kArmyVtable;
    }

    ap::Result Record(std::vector<std::uint64_t>& words) {
        ap::Recorder rec{&words};
        return ap::Walk(L, country.p(), countries.data(), kRebelTag, IsArmy, rec);
    }

    bool Compare(const std::vector<std::uint64_t>& words) {
        ap::Comparer cmp{words.data(), words.data() + words.size()};
        return ap::Walk(L, country.p(), countries.data(), kRebelTag, IsArmy, cmp) == ap::Result::Same && cmp.Done();
    }

    unsigned char* Unit(std::size_t i) { return units[units.size() - 1 - i].get()->p(); }  // list order
};

// Changes one input, checks that the compare fails, restores it and checks that the compare holds again.
template <class T>
int ChangeOne(World& w, const std::vector<std::uint64_t>& words, unsigned char* base, std::size_t offset, T value) {
    T saved;
    std::memcpy(&saved, base + offset, sizeof(T));
    assert(std::memcmp(&saved, &value, sizeof(T)) != 0);
    std::memcpy(base + offset, &value, sizeof(T));
    const bool same = w.Compare(words);
    std::memcpy(base + offset, &saved, sizeof(T));
    assert(!same);
    assert(w.Compare(words));
    return 1;
}

template <class T>
void Refuses(World& w, unsigned char* base, std::size_t offset, T value) {
    T saved;
    std::memcpy(&saved, base + offset, sizeof(T));
    std::memcpy(base + offset, &value, sizeof(T));
    std::vector<std::uint64_t> words;
    const ap::Result r = w.Record(words);
    std::memcpy(base + offset, &saved, sizeof(T));
    assert(r == ap::Result::Refused);
}

}  // namespace

int main() {
    World w;
    const ap::Layout& L = w.L;
    std::vector<std::uint64_t> words;
    assert(w.Record(words) == ap::Result::Same);
    assert(w.Compare(words));
    unsigned char* c = w.country.p();
    unsigned char* army0 = w.Unit(0);
    unsigned char* army1 = w.Unit(1);
    unsigned char* reg = const_cast<unsigned char*>(w.regimentLists[1][2]);
    int changes = 0;
    // the country
    changes += ChangeOne<std::int32_t>(w, words, c, L.modifierState, 0);
    changes += ChangeOne<std::int32_t>(w, words, c, L.maxMorale, 3400);
    changes += ChangeOne<std::int32_t>(w, words, w.tech.p(), L.techFirst + 4 * 8, 99);  // tactics
    changes += ChangeOne<std::int32_t>(w, words, w.tech.p(), L.techFirst, 1);
    changes += ChangeOne<std::uint8_t>(w, words, c + L.modifiers, L.listDense, 1);
    changes += ChangeOne<std::int32_t>(w, words, c + L.modifiers, L.listCount, 2);
    changes += ChangeOne<std::uint32_t>(w, words, reinterpret_cast<unsigned char*>(w.pairs.data()), 2 * 8 + 4, 999);
    changes += ChangeOne<std::int32_t>(w, words, c, L.specialCount, 1);
    changes += ChangeOne(w, words, w.specialA.p(), L.specialModifier, static_cast<const void*>(nullptr));
    changes += ChangeOne<std::int32_t>(w, words, c, L.hiredCount, 0);
    changes += ChangeOne<std::int32_t>(w, words, w.hired.p(), 0, 10);
    changes += ChangeOne<std::int32_t>(w, words, w.company.p(), L.hireDate, 1);
    // the units
    changes += ChangeOne(w, words, army1, 0, kNavyVtable);  // no longer an army
    changes += ChangeOne(w, words, army0, L.leader, static_cast<const void*>(nullptr));
    changes += ChangeOne<std::uint32_t>(w, words, reinterpret_cast<unsigned char*>(w.leaderPairs.data()), 4, 3);
    changes += ChangeOne(w, words, army0, L.mercenary, static_cast<const void*>(w.company.p()));
    changes += ChangeOne<std::uint8_t>(w, words, army1, L.rentedTag + 7, 0);  // the rented flag at +0x227
    changes += ChangeOne<std::int16_t>(w, words, army1, L.rentedTag + 4, kOwnTag);  // the rented army's tag
    changes += ChangeOne(w, words, army0, L.regimentsEnd, *reinterpret_cast<const unsigned char* const* const*>(army0 + L.regimentsEnd) - 1);
    // a regiment
    changes += ChangeOne<std::uintptr_t>(w, words, reg, 0, kRegimentVtable + 8);
    changes += ChangeOne<std::uintptr_t>(w, words, reg, L.regimentType, 0x1234);
    changes += ChangeOne<std::int32_t>(w, words, reg, L.regimentStrength, 1);
    changes += ChangeOne<std::int32_t>(w, words, reg, L.regimentDrill, 1);
    changes += ChangeOne<std::int32_t>(w, words, reg, L.regimentCategory, 1);
    changes += ChangeOne<std::int32_t>(w, words, reg, L.regimentUsedCategory, 7);
    // a unit added at the end of the list
    {
        Block node(0x18), fleet(0x240);
        Put(fleet.p(), 0, kNavyVtable);
        Put(node.p(), 0, fleet.p());
        unsigned char* last = w.nodes.front()->p();  // the last node of the list
        changes += ChangeOne(w, words, last, 0x10, static_cast<const unsigned char*>(node.p()));
    }
    // not inputs: a regiment's morale, a navy's fields
    Put<std::int32_t>(reg + 4, L.regimentStrength, 1234);
    assert(w.Compare(words));
    Put<std::int32_t>(w.Unit(2), L.mercenary, 77);
    assert(w.Compare(words));
    // refused: modifiers being recalculated, a rebel or foreign army, a regiment of another unit, a tag elsewhere
    Refuses<std::int32_t>(w, c, L.modifierState, ap::kCalculating);
    Refuses(w, army1, L.owner, TagWord(kRebelTag));
    Refuses(w, army1, L.owner, TagWord(kOtherTag));
    Refuses(w, reg, L.regimentUnit, static_cast<const void*>(army0));
    Refuses(w, c, L.countryTag, TagWord(kOtherTag));
    std::vector<std::uint64_t> again;
    assert(w.Record(again) == ap::Result::Same && again == words);
    std::printf("army_power_memo: %zu words, %d single changes detected, 5 refusals\n", words.size(), changes);
    return 0;
}
