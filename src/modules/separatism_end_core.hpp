#pragma once

// separatism_end (docs/design.md §6a): when a province's separatism ends (0xA08C10), without the walk over its
// owner's history.
//
// The end is the day the owner got the province plus a number of years, or "no end" (the date in kNoDate). A province
// with a core of its owner can have "no end"; to decide that, the game looks up the day the core was added and then
// walks the owner's whole history for a change of tag on or after the day the province changed hands. Two things
// make the walk unnecessary:
// - the owner's tag is not in the province's list of cores: both outcomes lead to the same end;
// - the owner's history has no change of tag at all, which Memo remembers per country.
//
// Such an entry is made in two places only, 0x763B70 (a country changes its tag) and 0x2976F0 (a save or a history
// file is read); the module hooks both and forgets everything there. An entry that leaves a history does not matter:
// what Memo says then stays true.
//
// G (the game, or the test's) has: std::int32_t Kind(const uchar* entry), a history entry's kind (its vtable), and
// std::int32_t CoreAdded(const uchar* province, std::uint64_t tag), the day the tag's core was added (0x9FA1A0).
// Plain data, no Windows calls.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace sb::separatism_end {

using Byte = unsigned char;

constexpr std::int32_t kNoDate = 0x29C77F8;  // the game's "no date"
constexpr std::int32_t kTagChange = 0x2D1F;  // the kind of a history entry that records a change of tag
constexpr int kCountries = 4096;             // tag indices the memo covers

// What the game goes on to: its own code, the years' computation (0xA08F49) or "no end" (0xA08FD8).
enum class Answer { Ask, NoCore, SameTag, NoEnd };
constexpr int kAnswers = 4;

template <class T> inline T At(const Byte* base, std::size_t offset) noexcept {
    T value;
    std::memcpy(&value, base + offset, sizeof value);
    return value;
}

inline std::int16_t Index(std::uint64_t tag) noexcept { return static_cast<std::int16_t>(tag >> 32); }

// A list of the game's: the first node at `head`, in a node the element at 0 and the next node at 0x10.
template <class F> inline bool AnyOf(const Byte* node, F&& f) {
    for (; node != nullptr; node = At<const Byte*>(node, 0x10)) {
        if (f(At<const Byte*>(node, 0))) return true;
    }
    return false;
}

// Whether a country's history has a change of tag: its entries, and theirs (one level, like the game's walk).
template <class G> inline bool HasTagChange(const Byte* head, G& game) {
    return AnyOf(head, [&](const Byte* entry) {
        if (game.Kind(entry) == kTagChange) return true;
        return AnyOf(At<const Byte*>(entry, 0x20), [&](const Byte* sub) { return game.Kind(sub) == kTagChange; });
    });
}

// Per country, the history (its first node) last walked and whether it had a change of tag (bit 0; nodes are aligned).
class Memo {
public:
    void Forget() noexcept {
        m_generation.fetch_add(1, std::memory_order_acq_rel);
        for (auto& k : m_known) k.store(0, std::memory_order_relaxed);
    }

    template <class G> bool HasTagChange(std::int16_t index, const Byte* country, G& game) {
        const auto* head = At<const Byte*>(country, 0x11C8);
        if (head == nullptr) return false;
        if (index < 0 || index >= kCountries) return true;  // left to the game
        const auto key = reinterpret_cast<std::uintptr_t>(head);
        const std::uintptr_t known = m_known[index].load(std::memory_order_relaxed);
        if ((known & ~std::uintptr_t{1}) == key) return (known & 1) != 0;
        const std::uint32_t generation = m_generation.load(std::memory_order_acquire);
        const bool has = separatism_end::HasTagChange(head, game);
        m_walks.fetch_add(1, std::memory_order_relaxed);
        if (m_generation.load(std::memory_order_acquire) == generation)
            m_known[index].store(key | (has ? 1 : 0), std::memory_order_relaxed);
        return has;
    }

    std::uint32_t Walks() const noexcept { return m_walks.load(std::memory_order_relaxed); }

private:
    std::atomic<std::uintptr_t> m_known[kCountries] = {};
    std::atomic<std::uint32_t> m_generation{0};
    std::atomic<std::uint32_t> m_walks{0};
};

inline bool HasCore(const Byte* province, std::int16_t owner) noexcept {
    const auto* tag = At<const std::uint64_t*>(province, 0x490);
    const auto* end = At<const std::uint64_t*>(province, 0x498);
    for (; tag != end; ++tag) {
        if (Index(*tag) == owner) return true;
    }
    return false;
}

// 0xA08E58..0xA08F47: `owned` is the day the owner got the province, `countries` the list by tag index.
template <class G>
inline Answer Decide(const Byte* province, const Byte* const* countries, std::int32_t owned, Memo& memo, G& game) {
    const std::uint64_t tag = At<std::uint64_t>(province, 0x468);
    const std::int16_t owner = Index(tag);
    if (!HasCore(province, owner)) return Answer::NoCore;
    if (game.CoreAdded(province, tag) <= owned) return Answer::NoEnd;
    return memo.HasTagChange(owner, countries[owner], game) ? Answer::Ask : Answer::SameTag;
}

}  // namespace sb::separatism_end
