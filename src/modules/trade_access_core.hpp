#pragma once

// trade_access (docs/design.md §6a): the trade nodes a country has access to (0x38B070), as plain data reads.
//
// A node is on the country's list when one of the countries in the node is the country itself, or one that it has a
// certain agreement with. For every country in every node the game looks that agreement up: the country's relation
// row for the other one (72 bytes of an array as long as the game has tags), the diplomacy the row belongs to, and a
// search of that diplomacy's list of agreements. But the rows of a country all belong to its own diplomacy
// (country + 0x14F8), and row i names country i (0x28A670 makes them and is pinned in plugin/symbols.toml), so every
// search is of the same short list. Partners goes through it once; then a node takes one comparison per country in
// it, and one per partner.
//
// Plain data, no Windows calls.

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace sb::trade_access {

using Byte = unsigned char;

constexpr std::size_t kDiplomacy = 0x14F8;                         // in a country
constexpr std::size_t kAgreements = 0xE0, kAgreementCount = 0xEC;  // in its diplomacy: {int key, object*}
constexpr std::size_t kAgreementBytes = 0x10, kAgreementObject = 8, kObjectTag = 0x18;
constexpr std::size_t kNodes = 0x21B0, kNodeCount = 0x21BC;        // in the game state
constexpr std::size_t kNodeBytes = 0x138, kMembers = 0x40, kMembersEnd = 0x48, kMemberBytes = 12;
constexpr std::size_t kList = 0x2368;                              // in a country: the list's begin, end and room
constexpr int kMaxAgreements = 64;                                 // past it the game's own code runs

template <class T> inline T At(const Byte* base, std::size_t offset) noexcept {
    T value;
    std::memcpy(&value, base + offset, sizeof value);
    return value;
}

inline std::int16_t Index(std::uint64_t tag) noexcept { return static_cast<std::int16_t>(tag >> 32); }

// The countries a member of a node may be for the node to count: the country itself first.
struct Partners {
    std::int16_t index[kMaxAgreements + 1];
    int count = 0;
};

// The first agreement under a key is the only one the game looks at for that country, whatever it holds. False: left
// to the game.
inline bool Collect(const Byte* country, Partners& out) noexcept {
    const Byte* dip = country + kDiplomacy;
    const std::int32_t n = At<std::int32_t>(dip, kAgreementCount);
    if (n < 0 || n > kMaxAgreements) return false;
    const auto* list = At<const Byte*>(dip, kAgreements);
    out.count = 0;
    out.index[out.count++] = Index(At<std::uint64_t>(country, 0x20));
    for (std::int32_t i = 0; i < n; ++i) {
        const Byte* a = list + static_cast<std::size_t>(i) * kAgreementBytes;
        const std::int32_t key = At<std::int32_t>(a, 0);
        const auto* object = At<const Byte*>(a, kAgreementObject);
        if (object == nullptr || Index(At<std::uint64_t>(object, kObjectTag)) != key) continue;
        bool first = true;
        for (std::int32_t j = 0; j < i && first; ++j)
            first = At<std::int32_t>(list, static_cast<std::size_t>(j) * kAgreementBytes) != key;
        if (first) out.index[out.count++] = static_cast<std::int16_t>(key);
    }
    return true;
}

inline bool Counts(const Byte* node, const Partners& partners) noexcept {
    const auto* member = At<const Byte*>(node, kMembers);
    // the game's count of them: an int
    const auto members = static_cast<std::int32_t>((At<const Byte*>(node, kMembersEnd) - member) / static_cast<int>(kMemberBytes));
    for (std::int32_t i = 0; i < members; ++i, member += kMemberBytes) {
        const std::int16_t index = At<std::int16_t>(member, 4);
        for (int p = 0; p < partners.count; ++p) {
            if (partners.index[p] == index) return true;
        }
    }
    return false;
}

// Writes the country's nodes to `out`, up to `room` of them; the number, or -1: left to the game (no room, or too
// many agreements). `first` is what the game takes for node 0 (0xB60B80).
inline std::int64_t List(const Byte* country, const Byte* state, const Byte* first, const Byte** out, std::int64_t room) noexcept {
    Partners partners;
    if (!Collect(country, partners)) return -1;
    const std::int32_t nodes = At<std::int32_t>(state, kNodeCount);
    const auto* data = At<const Byte*>(state, kNodes);
    std::int64_t n = 0;
    for (std::int32_t i = 0; i < nodes; ++i) {
        const Byte* node = i == 0 ? first : data + static_cast<std::size_t>(i) * kNodeBytes;
        if (!Counts(node, partners)) continue;
        if (n == room) return -1;
        out[n++] = node;
    }
    return n;
}

}  // namespace sb::trade_access
