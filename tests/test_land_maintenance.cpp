// land_maintenance: the module's walk (land_maintenance_core.hpp) against the game's written out, on random countries
// laid out as in eu4.exe. The game's 0x34AC60 builds a modifier list per regiment (here with the game's merge loop
// 0x8EA420, MergeReference of modifier_merge_core.hpp) and reads id 0x3A from it.
#include "modules/land_maintenance_core.hpp"

#include <cassert>
#include <cstdio>
#include <deque>
#include <map>
#include <random>
#include <tuple>
#include <vector>

namespace lm = sb::land_maintenance;

namespace {

using Byte = unsigned char;

template <class T> void Put(Byte* base, std::size_t offset, T value) { std::memcpy(base + offset, &value, sizeof value); }

struct Memory {
    std::deque<std::vector<Byte>> blocks;
    Byte* New(std::size_t size) { return blocks.emplace_back(size + 16).data(); }
};

// A modifier list as the game holds it (+0x10 dense, +0x58 entries, +0x64 count).
Byte* List(Memory& m, bool dense, const std::vector<std::int32_t>& entries) {
    Byte* list = m.New(lm::kListSize);
    auto* copy = reinterpret_cast<std::int32_t*>(m.New(entries.size() * 4));
    if (!entries.empty()) std::memcpy(copy, entries.data(), entries.size() * 4);
    Put<std::uint8_t>(list, sb::kModDense, dense ? 1 : 0);
    Put(list, sb::kModEntries, copy);
    Put(list, sb::kModCount, static_cast<std::int32_t>(entries.size() / 2));
    return list;
}

Byte* RandomList(Memory& m, std::mt19937& rng) {
    std::vector<std::int32_t> e;
    const auto value = [&] { return static_cast<std::int32_t>(rng() % 900) - 450; };
    if (rng() % 8 == 0) {  // dense: slot id holds id, or 0 when the list does not have it
        e.resize(2 * sb::kModStaticEnd);
        for (std::int32_t i = 0; i < sb::kModStaticEnd; ++i)
            if (rng() % 40 == 0 || (i == lm::kModifier && rng() % 2)) e[2 * i] = i, e[2 * i + 1] = value();
        return List(m, true, e);
    }
    for (int n = static_cast<int>(rng() % 5); n > 0; --n) {  // ids repeat now and then
        e.push_back(rng() % 3 == 0 ? lm::kModifier : static_cast<std::int32_t>(0x30 + rng() % 0x20));
        e.push_back(value());
    }
    return List(m, false, e);
}

sb::ModSource Source(const Byte* list) {
    return {lm::At<std::uint8_t>(list, sb::kModDense) != 0, lm::At<const std::int32_t*>(list, sb::kModEntries),
            lm::At<std::int32_t>(list, sb::kModCount)};
}

// The list on 0x34AC60's stack.
struct Stack {
    std::vector<std::int32_t> e = std::vector<std::int32_t>(16);
    std::int32_t n = 0, cap = 8;
    bool dense() const { return false; }
    std::int32_t* entries() { return e.data(); }
    const std::int32_t* entries() const { return e.data(); }
    std::int32_t count() const { return n; }
    std::int32_t capacity() const { return cap; }
    void set_count(std::int32_t c) { n = c; }
    void grow(std::int32_t c) { e.resize(2 * static_cast<std::size_t>(c)), cap = c; }
    void add(const Byte* list) { sb::MergeReference(*this, Source(list)); }
    std::int32_t value() const {
        for (std::int32_t i = 0; i < n; ++i)
            if (e[2 * i] == lm::kModifier) return e[2 * i + 1];
        return 0;
    }
};

// What the game's functions answer, by the objects they are asked about.
struct World {
    std::map<const Byte*, bool> army, rented, drills;
    std::map<const Byte*, std::int32_t> orders;
    std::map<std::tuple<std::int32_t, std::int32_t, bool>, std::int32_t> base;
    std::map<std::pair<std::int32_t, std::uint64_t>, const Byte*> category;  // a category's modifiers as one list
    std::map<const Byte*, const Byte*> company, leader;                        // their lists; null: none
    const Byte* drill = nullptr;                                               // the drill modifiers, without id 0x3A
};

struct Game {
    const World& w;
    long calls = 0;
    bool IsArmy(const Byte* unit) { return w.army.at(unit); }
    bool Rented(const Byte* unit) { return w.rented.at(unit); }
    std::int32_t Order(const Byte* order) { return w.orders.at(order); }
    const Byte* Self(const Byte* unit) { return unit; }
    std::int32_t Base(std::int32_t type, std::int32_t category, bool mercenary) {
        ++calls;
        return w.base.at({type, category, mercenary});
    }
    std::int32_t Category(const Byte*, std::int32_t category, std::uint64_t tag) {
        ++calls;
        return lm::Added(w.category.at({category, tag}), lm::kModifier);
    }
    std::int32_t Company(const Byte* c) { return lm::Added(w.company.at(c), lm::kModifier); }
    std::int32_t Leader(const Byte* l) {
        const Byte* list = w.leader.at(l);
        return list == nullptr ? 0 : lm::Added(list, lm::kModifier);
    }
    bool CountsDrill(const Byte* regiment) { return w.drills.at(regiment); }
};

std::int32_t Wrap(std::int64_t v) { return static_cast<std::int32_t>(v); }

// 0x34AF20 and 0x34AC60 written out, in the game's order.
void Reference(const lm::Layout& L, const Byte* country, std::int32_t (&out)[5], const World& w) {
    std::uint32_t total[5] = {};
    for (auto* node = lm::At<const Byte*>(country, L.units); node != nullptr; node = lm::At<const Byte*>(node, L.nodeNext)) {
        const auto* unit = lm::At<const Byte*>(node, 0);
        if (unit == nullptr || !w.army.at(unit)) continue;
        const bool rented = w.rented.at(unit);
        const auto* order = lm::At<const Byte*>(unit, L.order);
        const bool drilling = order != nullptr && w.orders.at(order) == 0xF;
        const auto* company = lm::At<const Byte*>(unit, L.company);
        std::uint32_t sums[5] = {};
        const auto* end = lm::At<const Byte* const*>(unit, L.regimentsEnd);
        for (const auto* r = lm::At<const Byte* const*>(unit, L.regiments); r != end; ++r) {
            const Byte* g = *r;
            const auto category = lm::At<std::int32_t>(g, L.category);
            const bool mercenary = company != nullptr || category == 1;
            const std::int32_t base =
                w.base.at({lm::At<std::int32_t>(lm::At<const Byte*>(g, L.type), L.typeId), category, mercenary});
            const std::int32_t strength = lm::At<std::int32_t>(g, L.strength);
            std::int32_t cost = Wrap(static_cast<std::int64_t>(strength) * base / 1000);
            Stack list;
            if (w.drills.at(g)) list.add(w.drill);
            if (category != 0) list.add(w.category.at({category, lm::At<std::uint64_t>(g, L.tag)}));
            if (const auto* of = lm::At<const Byte*>(g, L.unit)) {
                if (const auto* c = lm::At<const Byte*>(of, L.company)) list.add(w.company.at(c));
                if (const auto* l = lm::At<const Byte*>(of, L.leader))
                    if (const Byte* p = w.leader.at(l)) list.add(p);
            }
            cost = Wrap(static_cast<std::int64_t>(list.value() + 1000) * cost / 1000);
            if (company != nullptr) {
                const auto* definition = lm::At<const Byte*>(company, L.companyDefinition);
                const std::int32_t factor = definition == nullptr ? 1000 : lm::At<std::int32_t>(definition, L.companyFactor);
                sums[2] += static_cast<std::uint32_t>(Wrap(static_cast<std::int64_t>(cost) * factor / 1000));
            } else if (rented) {
                sums[3] += static_cast<std::uint32_t>(cost);
            } else if (drilling && w.drills.at(g)) {
                sums[4] += static_cast<std::uint32_t>(cost);
            } else if (category == 1) {
                sums[1] += static_cast<std::uint32_t>(cost);
            } else {
                sums[0] += static_cast<std::uint32_t>(cost);
            }
        }
        for (int i = 0; i < 5; ++i) total[i] += sums[i];
    }
    for (int i = 0; i < 5; ++i) out[i] = static_cast<std::int32_t>(total[i]);
}

void TestAdded() {
    Memory m;
    assert(lm::Added(List(m, false, {}), 0x3A) == 0);
    assert(lm::Added(List(m, false, {1, 5, 0x3A, 7, 0x3A, -2}), 0x3A) == 5);  // both entries, as the merge adds
    std::vector<std::int32_t> dense(2 * sb::kModStaticEnd);
    dense[2 * 0x3A + 1] = 9;  // the slot without its id: the merge never sees the id
    assert(lm::Added(List(m, true, dense), 0x3A) == 0);
    dense[2 * 0x3A] = 0x3A;
    assert(lm::Added(List(m, true, dense), 0x3A) == 9);
    // A dense list reads the id's slot for every entry with the id, whatever that entry holds.
    dense.push_back(0x3A), dense.push_back(100);
    assert(lm::Added(List(m, true, dense), 0x3A) == 18);
}

void TestThousandth() {
    assert(lm::Thousandth(-1, 999) == 0 && lm::Thousandth(-1, 1001) == -1);  // towards zero
    assert(lm::Thousandth(2'000'000'000, 2'000'000'000) ==
           static_cast<std::int32_t>(4'000'000'000'000'000'000ll / 1000));  // the low 32 bits
}

void TestRandom() {
    const lm::Layout L;
    std::mt19937 rng(20261209);
    long regiments = 0, asked = 0, sums[5] = {};
    for (int round = 0; round < 3000; ++round) {
        Memory m;
        World w;
        // Types and categories: usually few, now and then more than the module's stack holds.
        const int types = round % 50 == 0 ? 20 : 1 + static_cast<int>(rng() % 4);
        const int categories = round % 50 == 0 ? 0x17 : 1 + static_cast<int>(rng() % 4);
        for (int t = 0; t < types; ++t)
            for (int c = 0; c < categories; ++c)
                for (bool mercenary : {false, true}) w.base[{t, c, mercenary}] = static_cast<std::int32_t>(rng() % 3000) - 100;
        const std::uint64_t tags[2] = {0x0005'0000'0041'4243ull, 0x0009'0000'0041'4244ull};
        for (int c = 1; c < categories; ++c)
            for (std::uint64_t tag : tags) w.category[{c, tag}] = RandomList(m, rng);
        w.drill = List(m, false, {0x3B, 50, 0x10, 20});

        std::vector<const Byte*> typeObjects;
        for (int t = 0; t < types; ++t) {
            Byte* type = m.New(0x40);
            Put(type, L.typeId, t);
            typeObjects.push_back(type);
        }
        std::vector<const Byte*> companies, leaders;
        for (int i = 0; i < 3; ++i) {
            Byte* company = m.New(0x60);
            Byte* definition = i == 0 ? nullptr : m.New(0x100);
            if (definition != nullptr) Put(definition, L.companyFactor, static_cast<std::int32_t>(rng() % 2000));
            Put(company, L.companyDefinition, definition);
            w.company[company] = i == 0 ? List(m, false, {}) : RandomList(m, rng);
            companies.push_back(company);
            Byte* leader = m.New(0x80);
            w.leader[leader] = i == 0 ? nullptr : RandomList(m, rng);
            leaders.push_back(leader);
        }

        Byte* country = m.New(0x1000);
        std::vector<Byte*> units;
        for (int n = static_cast<int>(rng() % 6); n >= 0; --n) {
            Byte* unit = m.New(0x200);
            w.army[unit] = rng() % 5 != 0;
            w.rented[unit] = rng() % 5 == 0;
            if (rng() % 2) {
                Byte* order = m.New(8);
                w.orders[order] = rng() % 2 ? 0xF : 3;
                Put(unit, L.order, order);
            }
            if (rng() % 3 == 0) Put(unit, L.company, companies[rng() % 3]);
            if (rng() % 2) Put(unit, L.leader, leaders[rng() % 3]);
            units.push_back(unit);
        }
        Byte* link = country + L.units;
        for (Byte* unit : units) {
            const int count = static_cast<int>(rng() % 30);
            auto** vector = reinterpret_cast<Byte**>(m.New(sizeof(void*) * 30));
            for (int i = 0; i < count; ++i) {
                Byte* g = m.New(0x80);
                Put(g, L.type, typeObjects[rng() % types]);
                Put(g, L.strength, static_cast<std::int32_t>(rng() % 1001));
                // Usually its own army; none or another one changes whose company and leader count.
                const auto kind = rng() % 10;
                if (kind != 0) Put(g, L.unit, kind == 1 ? units[rng() % units.size()] : unit);
                Put(g, L.tag, tags[rng() % 2]);
                Put(g, L.category, static_cast<std::int32_t>(rng() % categories));
                w.drills[g] = rng() % 3 != 0;
                vector[i] = g;
            }
            if (w.army.at(unit)) regiments += count;
            Put(unit, L.regiments, vector);
            Put(unit, L.regimentsEnd, vector + count);
            Byte* node = m.New(0x18);
            if (rng() % 8 == 0) {  // a node without a unit
                Put(link, 0, node);
                link = node + L.nodeNext;
                node = m.New(0x18);
            }
            Put(node, L.nodeUnit, unit);
            Put(link, 0, node);
            link = node + L.nodeNext;
        }

        std::int32_t game[5], ours[5];
        Reference(L, country, game, w);
        Game g{w};
        lm::Compute(L, country, ours, g);
        asked += g.calls;
        for (int i = 0; i < 5; ++i) {
            assert(game[i] == ours[i]);
            if (game[i] != 0) ++sums[i];
        }
    }
    for (long n : sums) assert(n > 100);  // each of the five sums was used
    assert(asked < regiments);
    std::printf("land_maintenance: %ld regiments, %ld answers asked for\n", regiments, asked);
}

}  // namespace

int main() {
    TestAdded();
    TestThousandth();
    TestRandom();
    std::printf("land_maintenance ok\n");
    return 0;
}
