#pragma once

// land_maintenance (docs/design.md §6a): a country's army maintenance, 0x34AF20, as plain data reads and six calls of
// the game.
//
// The game walks the country's units and, for each army, its regiments (0x34AC60). Per regiment it computes the base
// cost of the regiment's type and category (0x3C6970: the build cost, the technology impact, the country's
// modifiers) and builds a modifier list on the stack, from which it reads one value, id 0x3A:
//   cost = strength * base / 1000 * (value + 1000) / 1000 (64-bit, towards zero, truncated to 32 bits)
// and adds the cost to one of five sums (regular, mercenary, company, rented, drilling).
// The list is the sum of: the drill modifiers (0xAE7230, which for one regiment asks every regiment of its unit
// whether it uses drill), the category's modifiers (0xAE7600), the unit's mercenary company's and the leader's
// personality. Adding a list (0x8EA420) adds the values id by id, so the list's value for one id is the sum of the
// parts' values for it.
//
// Compute does the same walk but asks for the base cost once per (type, category, mercenary), for the category's value
// once per (category, tag) and for the company's and the leader's once per unit. Nothing is kept after the call, so
// nothing can be stale: within a call the game's functions only read. The drill modifiers are left out, which
// is the same sum only while neither of them has a value for id 0x3A; the caller checks that first (and that id 0x3A
// has no value object, which could look at other ids).
//
// G (the game, or the test's) has:
//   bool IsArmy(const uchar* unit); bool Rented(const uchar* unit); std::int32_t Order(const uchar* order);
//   const uchar* Self(const uchar* unit);
//   std::int32_t Base(std::int32_t type, std::int32_t category, bool mercenary);
//   std::int32_t Category(const uchar* regiment, std::int32_t category, std::uint64_t tag);
//   std::int32_t Company(const uchar* company); std::int32_t Leader(const uchar* leader);
//   bool CountsDrill(const uchar* regiment);
// Plain data, no Windows calls.

#include <cstddef>
#include <cstdint>
#include <cstring>

#include "modifier_merge_core.hpp"

namespace sb::land_maintenance {

constexpr std::int32_t kModifier = 0x3A;  // the value 0x34AC60 reads
constexpr std::int32_t kDrilling = 0xF;   // the order that drills
constexpr int kSums = 5;
constexpr std::size_t kListSize = 0xC0;     // a modifier list object of the game

struct Layout {
    // the country, the list's node
    std::size_t units = 0xD18, nodeUnit = 0, nodeNext = 0x10;
    // a unit
    std::size_t regiments = 0x30, regimentsEnd = 0x38, company = 0x48, leader = 0xD8, order = 0x1F8;
    // a regiment
    std::size_t type = 0x20, strength = 0x28, unit = 0x40, tag = 0x50, category = 0x64;
    std::size_t typeId = 0x10;  // in the type
    // a company: its definition; in the definition: its modifier list and its cost factor
    std::size_t companyDefinition = 0x28, companyFactor = 0x60;
};

template <class T> inline T At(const unsigned char* base, std::size_t offset) noexcept {
    T value;
    std::memcpy(&value, base + offset, sizeof value);
    return value;
}

// a * b / 1000 as the game computes it: 64-bit, towards zero, the low 32 bits.
inline std::int32_t Thousandth(std::int32_t a, std::int32_t b) noexcept {
    return static_cast<std::int32_t>(static_cast<std::int64_t>(a) * b / 1000);
}

// What adding the list to an empty one gives for the id (0x8EA420): the sum over the list's entries with it.
inline std::int32_t Added(const unsigned char* list, std::int32_t id) noexcept {
    const bool dense = At<std::uint8_t>(list, kModDense) != 0;
    const std::int32_t count = At<std::int32_t>(list, kModCount);
    const auto* entries = At<const std::int32_t*>(list, kModEntries);
    std::int32_t sum = 0;
    for (std::int64_t i = 0; i < count; ++i)
        if (entries[2 * i] == id) sum = Add32(sum, entries[2 * (dense ? static_cast<std::int64_t>(id) : i) + 1]);
    return sum;
}

// A few answers of one call by key; past its size the answer is asked for again.
template <class K, int N> struct Few {
    K keys[N];
    std::int32_t values[N];
    int count = 0;

    template <class F> std::int32_t Get(const K& key, F&& ask) {
        for (int i = 0; i < count; ++i)
            if (keys[i] == key) return values[i];
        const std::int32_t value = ask();
        if (count < N) {
            keys[count] = key;
            values[count++] = value;
        }
        return value;
    }
};

struct BaseKey {
    std::int32_t type, category;
    bool mercenary;
    bool operator==(const BaseKey&) const = default;
};

struct CategoryKey {
    std::uint64_t tag;
    std::int32_t category;
    bool operator==(const CategoryKey&) const = default;
};

template <class G> void Compute(const Layout& L, const unsigned char* country, std::int32_t (&out)[kSums], G& game) {
    Few<BaseKey, 24> bases;
    Few<CategoryKey, 24> categories;
    std::int32_t sums[kSums] = {};
    for (const auto* node = At<const unsigned char*>(country, L.units); node != nullptr;
         node = At<const unsigned char*>(node, L.nodeNext)) {
        const auto* unit = At<const unsigned char*>(node, L.nodeUnit);
        if (unit == nullptr || !game.IsArmy(unit)) continue;
        const bool rented = game.Rented(unit);
        const auto* order = At<const unsigned char*>(unit, L.order);
        const bool drilling = order != nullptr && game.Order(order) == kDrilling;
        const auto* company = At<const unsigned char*>(game.Self(unit), L.company);

        // The company's and the leader's part, for the unit the regiments name (which is this one).
        const unsigned char* known = nullptr;
        std::int32_t unitValue = 0;

        const auto* end = At<const unsigned char* const*>(unit, L.regimentsEnd);
        for (const auto* r = At<const unsigned char* const*>(unit, L.regiments); r != end; ++r) {
            const unsigned char* regiment = *r;
            const std::int32_t category = At<std::int32_t>(regiment, L.category);
            const BaseKey key{At<std::int32_t>(At<const unsigned char*>(regiment, L.type), L.typeId), category,
                              company != nullptr || category == 1};
            const std::int32_t base = bases.Get(key, [&] { return game.Base(key.type, key.category, key.mercenary); });
            std::int32_t cost = Thousandth(At<std::int32_t>(regiment, L.strength), base);

            std::int32_t value = 0;
            if (category != 0) {  // category 0 adds nothing
                const CategoryKey which{At<std::uint64_t>(regiment, L.tag), category};
                value = categories.Get(which, [&] { return game.Category(regiment, category, which.tag); });
            }
            const auto* of = At<const unsigned char*>(regiment, L.unit);
            if (of != nullptr) {
                if (of != known) {
                    unitValue = 0;
                    if (const auto* c = At<const unsigned char*>(of, L.company)) unitValue = game.Company(c);
                    if (const auto* l = At<const unsigned char*>(of, L.leader)) unitValue = Add32(unitValue, game.Leader(l));
                    known = of;
                }
                value = Add32(value, unitValue);
            }
            cost = Thousandth(Add32(value, 1000), cost);

            int slot = 0;
            if (company != nullptr) {
                const auto* definition = At<const unsigned char*>(company, L.companyDefinition);
                cost = Thousandth(cost, definition == nullptr ? 1000 : At<std::int32_t>(definition, L.companyFactor));
                slot = 2;
            } else if (rented) {
                slot = 3;
            } else if (drilling && game.CountsDrill(regiment)) {
                slot = 4;
            } else if (category == 1) {
                slot = 1;
            }
            sums[slot] = Add32(sums[slot], cost);
        }
    }
    std::memcpy(out, sums, sizeof sums);
}

}  // namespace sb::land_maintenance
