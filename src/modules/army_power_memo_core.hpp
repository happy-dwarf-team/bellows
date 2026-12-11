#pragma once

// army_power_memo: the parts that do not touch the game, so that tests/test_army_power_memo.cpp can run them.
//
// 0x93C790 sums the strength of a country's armies (0xD46800 per army, 0xAE0F00 per regiment). Walk() visits every
// word of game state that this sum reads on the daily path (province null, no attachments, no morale) and hands each
// to a sink, in a fixed order:
//   - the country: its tag word, its modifier state, max morale, the technology object and its 9 words from +0x38, the modifier
//     list (dense byte, count, every (id, value) pair), the special-unit array (each entry and the static modifier it
//     points at), the rented-army list (id, company, the company's start date);
//   - every unit of the country's unit list: its pointer and vtable and whether it is an army; for an army its owner
//     word, rebel faction, leader (vtable and modifier list), mercenary company, the word at +0x220 (the rented
//     army's tag and, at +0x227, its flag), and every regiment: pointer, vtable, type, strength, drill, category
//     and used category;
//   - the number of units.
// The day's other inputs (date, the thread's DLC override byte, MXCSR, the rebel tag index) are compared by the
// caller once per lookup. Defines, unit definitions and the static modifiers do not change after the load.
//
// A Recorder keeps the words; a Comparer checks the live words against kept ones and stops at the first
// difference. Walk refuses (and nothing is kept) when the sum would read state outside its list: the modifiers are
// being recalculated (state 1), the country's tag leads to another country (0xAE1330 would read that one's special
// units), an army's owner is the rebel tag (0xD46800 then reads the rebel faction's country) or another country (its
// data would be read), a regiment's unit is not its army (0xADCB50 reads that unit's company and owner), a unit
// without vtable, or a count outside the bounds below.

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace sb::army_power {

struct Layout {
    // country
    std::size_t countryTag = 0x20;       // tag word: the special units are read from the country of this tag
    std::size_t units = 0xD18;         // CList of units: node +0 unit, +0x10 next
    std::size_t modifierState = 0x28C8;  // int: 1 while the modifiers are recalculated
    std::size_t modifiers = 0x28D0;      // the modifier list
    std::size_t maxMorale = 0x9878;
    std::size_t technology = 0x2440;
    std::size_t techFirst = 0x38;        // 9 int32 words from here (fire, shock, ..., tactics at +0x58)
    std::size_t techWords = 9;
    std::size_t specials = 0x210;        // array of pointers, count (int32) at specialCount
    std::size_t specialCount = 0x21C;
    std::size_t specialModifier = 0x30;  // entry -> static modifier
    std::size_t hired = 0x17A0;          // array of 16-byte entries (int32 id, company*), count at hiredCount
    std::size_t hiredCount = 0x17AC;
    std::size_t hireDate = 0x20;         // company -> start date
    // modifier list
    std::size_t listDense = 0x10;
    std::size_t listPairs = 0x58;
    std::size_t listCount = 0x64;
    // unit
    std::size_t owner = 0xD0;            // tag word: the tag index is the int16 at +0xD4
    std::size_t rebel = 0x188;
    std::size_t leader = 0xD8;
    std::size_t leaderModifiers = 0x68;  // leader -> modifier list
    std::size_t mercenary = 0x48;
    std::size_t rentedTag = 0x220;       // 8 bytes, +0x227 the rented flag
    std::size_t regiments = 0x30;        // begin, end (pointers) at +0x38
    std::size_t regimentsEnd = 0x38;
    // regiment
    std::size_t regimentType = 0x20;
    std::size_t regimentStrength = 0x28;
    std::size_t regimentDrill = 0x30;
    std::size_t regimentUnit = 0x40;
    std::size_t regimentCategory = 0x60;
    std::size_t regimentUsedCategory = 0x64;
};

constexpr std::int32_t kCalculating = 1;
constexpr std::int64_t kMaxUnits = 1 << 16;
constexpr std::int64_t kMaxRegiments = 1 << 14;
constexpr std::int32_t kMaxPairs = 1 << 20;
constexpr std::int32_t kMaxEntries = 1 << 16;

enum class Result { Same, Refused, Differs };

template <class T>
inline T At(const void* base, std::size_t offset) noexcept {
    T v;
    std::memcpy(&v, static_cast<const unsigned char*>(base) + offset, sizeof(T));
    return v;
}

inline std::uint64_t Pack(std::uint32_t low, std::uint32_t high) noexcept {
    return static_cast<std::uint64_t>(low) | static_cast<std::uint64_t>(high) << 32;
}

// Keeps every word.
struct Recorder {
    std::vector<std::uint64_t>* words;
    bool Put(std::uint64_t w) {
        words->push_back(w);
        return true;
    }
    bool Block(const std::uint64_t* p, std::size_t n) {
        words->insert(words->end(), p, p + n);
        return true;
    }
};

// Compares every word with kept ones; false at the first difference.
struct Comparer {
    const std::uint64_t* at;
    const std::uint64_t* end;
    bool Put(std::uint64_t w) noexcept {
        if (at == end || *at != w) return false;
        ++at;
        return true;
    }
    bool Block(const std::uint64_t* p, std::size_t n) noexcept {
        if (static_cast<std::size_t>(end - at) < n || (n != 0 && std::memcmp(at, p, n * 8) != 0)) return false;
        at += n;
        return true;
    }
    bool Done() const noexcept { return at == end; }
};

// The modifier list at `list`: the dense byte and the count, then the pairs as 8-byte words.
template <class Sink>
Result List(const Layout& L, const unsigned char* list, Sink& sink) {
    const std::uint8_t dense = At<std::uint8_t>(list, L.listDense);
    const std::int32_t count = At<std::int32_t>(list, L.listCount);
    if (count < 0 || count > kMaxPairs) return Result::Refused;
    if (!sink.Put(Pack(static_cast<std::uint32_t>(count), dense))) return Result::Differs;
    if (count == 0) return Result::Same;
    const auto* pairs = At<const std::uint64_t*>(list, L.listPairs);
    if (pairs == nullptr) return Result::Refused;
    return sink.Block(pairs, static_cast<std::size_t>(count)) ? Result::Same : Result::Differs;
}

// isArmy(unit) is the unit's own test (vtable +0x80). countries is the game's list of countries by tag index.
template <class Sink, class IsArmy>
Result Walk(const Layout& L, const unsigned char* country, const unsigned char* const* countries, std::int32_t rebelTag,
            IsArmy&& isArmy, Sink& sink) {
#define SB_PUT(w)                                     \
    do {                                              \
        if (!sink.Put(w)) return Result::Differs;     \
    } while (0)
#define SB_SUB(expr)                                  \
    do {                                              \
        const Result r_ = (expr);                     \
        if (r_ != Result::Same) return r_;            \
    } while (0)
    // 0xAE1330 finds the special units through the country's tag, 0xD46800 and 0xADCB50 the strength's country
    // through each army's owner tag: both must lead back to this country.
    const auto tagWord = At<std::uint64_t>(country, L.countryTag);
    const std::int32_t ownTag = static_cast<std::int16_t>(tagWord >> 32);
    if (ownTag < 0 || ownTag == rebelTag || countries[ownTag] != country) return Result::Refused;
    SB_PUT(tagWord);
    const std::int32_t state = At<std::int32_t>(country, L.modifierState);
    if (state == kCalculating) return Result::Refused;
    SB_PUT(Pack(static_cast<std::uint32_t>(state), static_cast<std::uint32_t>(At<std::int32_t>(country, L.maxMorale))));
    const auto* tech = At<const unsigned char*>(country, L.technology);
    SB_PUT(reinterpret_cast<std::uintptr_t>(tech));
    if (tech != nullptr)
        for (std::size_t i = 0; i < L.techWords; ++i) SB_PUT(At<std::uint32_t>(tech, L.techFirst + 4 * i));
    SB_SUB(List(L, country + L.modifiers, sink));

    const std::int32_t specials = At<std::int32_t>(country, L.specialCount);
    const auto* special = At<const unsigned char* const*>(country, L.specials);
    if (specials < 0 || specials > kMaxEntries || (specials > 0 && special == nullptr)) return Result::Refused;
    SB_PUT(static_cast<std::uint32_t>(specials));
    for (std::int32_t i = 0; i < specials; ++i) {
        SB_PUT(reinterpret_cast<std::uintptr_t>(special[i]));
        if (special[i] != nullptr) SB_PUT(At<std::uintptr_t>(special[i], L.specialModifier));
    }

    const std::int32_t hired = At<std::int32_t>(country, L.hiredCount);
    const auto* hire = At<const unsigned char*>(country, L.hired);
    if (hired < 0 || hired > kMaxEntries || (hired > 0 && hire == nullptr)) return Result::Refused;
    SB_PUT(static_cast<std::uint32_t>(hired));
    for (std::int32_t i = 0; i < hired; ++i) {
        const unsigned char* e = hire + 16 * static_cast<std::size_t>(i);
        const auto* company = At<const unsigned char*>(e, 8);
        SB_PUT(At<std::uint32_t>(e, 0));
        SB_PUT(reinterpret_cast<std::uintptr_t>(company));
        if (company != nullptr) SB_PUT(At<std::uint32_t>(company, L.hireDate));
    }

    std::int64_t units = 0;
    for (const auto* node = At<const unsigned char*>(country, L.units); node != nullptr;
         node = At<const unsigned char*>(node, 0x10)) {
        if (++units > kMaxUnits) return Result::Refused;
        const auto* unit = At<const unsigned char*>(node, 0);
        SB_PUT(reinterpret_cast<std::uintptr_t>(unit));
        const auto vtable = At<std::uintptr_t>(unit, 0);
        if (vtable == 0) return Result::Refused;
        const bool army = isArmy(unit);
        SB_PUT(vtable ^ (army ? 1u : 0u));  // vtables are 8-aligned: bit 0 is free
        if (!army) continue;
        const auto owner = At<std::uint64_t>(unit, L.owner);
        const std::int32_t tag = static_cast<std::int16_t>(owner >> 32);
        if (tag == rebelTag || tag < 0 || countries[tag] != country) return Result::Refused;
        SB_PUT(owner);
        SB_PUT(At<std::uintptr_t>(unit, L.rebel));
        const auto* leader = At<const unsigned char*>(unit, L.leader);
        SB_PUT(reinterpret_cast<std::uintptr_t>(leader));
        if (leader != nullptr) {
            SB_PUT(At<std::uintptr_t>(leader, 0));
            const auto* list = At<const unsigned char*>(leader, L.leaderModifiers);
            SB_PUT(reinterpret_cast<std::uintptr_t>(list));
            if (list != nullptr) SB_SUB(List(L, list, sink));
        }
        SB_PUT(At<std::uintptr_t>(unit, L.mercenary));
        SB_PUT(At<std::uint64_t>(unit, L.rentedTag));
        const auto* const* begin = At<const unsigned char* const*>(unit, L.regiments);
        const auto* const* end = At<const unsigned char* const*>(unit, L.regimentsEnd);
        const std::int64_t n = end - begin;
        if (n < 0 || n > kMaxRegiments) return Result::Refused;
        SB_PUT(static_cast<std::uint64_t>(n));
        for (std::int64_t i = 0; i < n; ++i) {
            const unsigned char* r = begin[i];
            SB_PUT(reinterpret_cast<std::uintptr_t>(r));
            if (r == nullptr) return Result::Refused;  // the game would read through it
            SB_PUT(At<std::uintptr_t>(r, 0));
            SB_PUT(At<std::uintptr_t>(r, L.regimentType));
            SB_PUT(Pack(At<std::uint32_t>(r, L.regimentStrength), At<std::uint32_t>(r, L.regimentDrill)));
            // 0xADCB50 reads the mercenary company and the owner's modifiers through the regiment's unit: it must be
            // this army, whose words are kept above.
            if (At<const unsigned char*>(r, L.regimentUnit) != unit) return Result::Refused;
            SB_PUT(Pack(At<std::uint32_t>(r, L.regimentCategory), At<std::uint32_t>(r, L.regimentUsedCategory)));
        }
    }
    SB_PUT(static_cast<std::uint64_t>(units));
    return Result::Same;
#undef SB_PUT
#undef SB_SUB
}

// The day's inputs outside the country, compared once per lookup.
struct Globals {
    std::int32_t date = 0;
    std::int32_t rebelTag = 0;
    std::uint32_t mxcsr = 0;
    std::uint8_t dlcOverride = 0;
    bool operator==(const Globals&) const = default;
};

}  // namespace sb::army_power
