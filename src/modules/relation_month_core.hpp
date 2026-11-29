#pragma once
// relation_month: what does not touch the game (tests/test_relation_month.cpp). The offsets come from
// plugin/symbols.toml (the `values` of the relation_* symbols); the tests use the same numbers.
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace sb::relation_month {

constexpr std::size_t kRowSize = 72;  // a relation row; the game's accessor is *rows + 72 i
constexpr std::size_t kRowOwnerTag = 8;  // the tag of the row's country; +0x10 is the target's (symbols.toml)

template <class T> T At(const void* base, std::size_t offset) noexcept {
    T value;
    std::memcpy(&value, static_cast<const unsigned char*>(base) + offset, sizeof(value));
    return value;
}

// The country index of a tag as the game reads it from its 8 bytes: the low 16 bits of the high half,
// sign-extended.
inline int TagIndex(std::uint64_t tag) noexcept { return static_cast<std::int16_t>(tag >> 32); }

struct Layout {
    std::size_t truceFlags = 0x45;
    unsigned char truceMask = 1;
    std::size_t targetTag = 0x10;
    std::size_t lastWar = 0x34;
    std::size_t spyFlags = 0x46;
    unsigned char spyBuildMask = 8;
    std::size_t spy = 0x18;
    std::size_t timedCount = 0x14;
    std::size_t reparations = 0x98;
    std::size_t reparationsCount = 0xA4;
    std::size_t cbMapHead = 0x338;
};

struct Dates {
    std::int32_t current = 0;
    std::int32_t start = 0;
    std::int32_t unset = 0;
};

// The truce update writes nothing but its own flags byte back: the truce bit is clear, and the last war is
// after today, today is the unset date, or the last war is not after the start date (the order of the
// function's tests; the comparisons are signed).
inline bool TruceIdle(const unsigned char* row, const Layout& l, const Dates& d) noexcept {
    if ((row[l.truceFlags] & l.truceMask) != 0) return false;
    const std::int32_t lastWar = At<std::int32_t>(row, l.lastWar);
    return lastWar > d.current || d.current == d.unset || lastWar <= d.start;
}

// The spy-network decay writes nothing: the network is being built, or it is 0 or less.
inline bool SpyIdle(const unsigned char* row, const Layout& l) noexcept {
    return (row[l.spyFlags] & l.spyBuildMask) != 0 || At<std::int16_t>(row, l.spy) <= 0;
}

// The timed-opinion loop does not run: the list the game's accessor returns has a count of 0 or less.
inline bool TimedIdle(const unsigned char* list, const Layout& l) noexcept {
    return At<std::int32_t>(list, l.timedCount) <= 0;
}

// The expirations of a row whose target has no provinces (alive = 0) do nothing: the first entry of the
// diplomacy's 16-byte list (tag index, object) with the target's index has no object, or there is none.
inline bool ReparationsIdle(const unsigned char* diplomacy, int target, const Layout& l) noexcept {
    const auto* entries = At<const unsigned char*>(diplomacy, l.reparations);
    const std::int32_t count = At<std::int32_t>(diplomacy, l.reparationsCount);
    for (std::int32_t i = 0; i < count; ++i) {
        const unsigned char* e = entries + static_cast<std::size_t>(i) * 16;
        if (At<std::int32_t>(e, 0) == target) return At<const void*>(e, 8) == nullptr;
    }
    return true;
}

// The casus belli map is empty: its size follows its list head (an MSVC unordered map: head, size, buckets).
inline bool CbMapEmpty(const unsigned char* diplomacy, const Layout& l) noexcept {
    return At<std::uint64_t>(diplomacy, l.cbMapHead + 8) == 0;
}

// FNV-1a over a byte range: the check's fingerprint of a list the game might change.
inline std::uint64_t Fingerprint(const unsigned char* data, std::size_t size) noexcept {
    std::uint64_t h = 0xCBF29CE484222325ull;
    for (std::size_t i = 0; i < size; ++i) h = (h ^ data[i]) * 0x100000001B3ull;
    return h;
}

// The module's sampled check: every `every`th call (every call with every = 1). One thread, the game's
// main thread, uses it.
class Sampler {
public:
    explicit Sampler(std::uint32_t every) noexcept : every_(every) {}
    bool Next() noexcept {
        if (++count_ < every_) return false;
        count_ = 0;
        return true;
    }

private:
    std::uint32_t every_;
    std::uint32_t count_ = 0;
};

}  // namespace sb::relation_month
