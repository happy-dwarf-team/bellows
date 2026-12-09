#pragma once

// core_expiry (docs/design.md §6a): whether a core on a foreign province is kept this month (0x302EE0), as plain data
// reads.
//
// Each month the game computes, for every core a country has on a province of another country, the day the core is
// lost: the latest of four dates plus a number of years,
//   max(last owned, core added, last war, start of the game) + years * 365 days
// and keeps the core while that day is ahead, or for good when the years are -1. "Last owned" comes from a recursive
// walk over the province's whole history (0x9FA230), and the game does the walk first, whatever the other three say.
//
// Kept proves "the core stays" from as few of the dates as it can, the cheap ones first: the maximum is ahead as
// soon as one of the four is. It writes nothing and keeps nothing. It never answers "lost": without a proof the
// game's own code runs.
//
// G (the game, or the test's) has: std::int32_t Kind(const uchar* entry), the history entry's kind (its vtable).
// Plain data, no Windows calls.

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace sb::core_expiry {

using Byte = unsigned char;

constexpr std::int32_t kNoDate = 0x29C77F8;   // the game's "no date", in hours: its year is 1
constexpr std::int32_t kYearZero = 0x29C55C0;
constexpr std::int32_t kYear = 0x2238;        // 365 days
constexpr std::int32_t kOwnerKind = 0x2841, kOtherOwnerKind = 0x33D1;  // history entries that name an owner
constexpr std::int32_t kYearsModifier = 0x114;  // the modifier of the owner that scales the years
constexpr std::int32_t kManyYears = 10000;      // past it the game's 32-bit sums could wrap: left to the game

enum class Answer { Ask, Never, War, Start, Added, Owned };
constexpr int kAnswers = 6;

template <class T> inline T At(const Byte* base, std::size_t offset) noexcept {
    T value;
    std::memcpy(&value, base + offset, sizeof value);
    return value;
}

inline std::int16_t Index(std::uint64_t tag) noexcept { return static_cast<std::int16_t>(tag >> 32); }

constexpr std::int32_t FloorDiv(std::int32_t a, std::int32_t b) noexcept { return a / b - (a % b < 0 ? 1 : 0); }

// 0xCFD70: the year of a date.
constexpr std::int32_t Year(std::int32_t date) noexcept {
    return FloorDiv(FloorDiv(static_cast<std::int32_t>(static_cast<std::uint32_t>(date) - kYearZero), 24), 365);
}

constexpr std::int32_t Sum(std::int32_t a, std::int32_t b) noexcept {
    return static_cast<std::int32_t>(static_cast<std::uint32_t>(a) + static_cast<std::uint32_t>(b));
}

struct Years {
    std::int32_t plain, sameGroup, ownCulture;  // the three defines
};

struct In {
    const Byte* country;           // whose core it is
    const Byte* province;
    const Byte* const* countries;  // by tag index
    const Byte* state;             // the game state
    std::int32_t today, start;
    Years years;
    bool yearsTransformed;         // the years modifier has a value object (it gets the owner's whole list)
};

// The number of years for this province, as 0x303153..0x3032A6 computes it. False: left to the game.
inline bool YearsFor(const In& in, const Byte* owner, std::int32_t& years) noexcept {
    const std::int16_t own = Index(At<std::uint64_t>(in.country, 0x20));
    const auto* culture = At<const Byte*>(in.province, 0x440);
    const auto* ownCulture = At<const Byte*>(in.countries[own], 0x1228);
    years = in.years.plain;
    if (At<const void*>(culture, 0x88) == At<const void*>(ownCulture, 0x88)) {
        const std::uint32_t era = At<std::uint32_t>(At<const Byte*>(in.state, 0x2150), 0x34);
        // in two modes of the game the culture has no primary country: the tag "---", whose index is 0
        const std::int16_t primary = era - 2 <= 1 ? std::int16_t{0} : Index(At<std::uint64_t>(culture, 0x14));
        years = primary == own ? in.years.ownCulture : in.years.sameGroup;
    }
    if (years <= 0) return true;
    if (in.yearsTransformed || years > kManyYears) return false;
    const Byte* modifiers = owner + 0x28C8;
    if (At<std::int32_t>(modifiers, 0) == 1) return false;  // being calculated
    const Byte* list = modifiers + 8;
    const auto* entries = At<const std::int32_t*>(list, 0x58);
    std::int32_t value = 0;
    if (At<std::uint8_t>(list, 0x10) != 0) {
        value = entries[2 * kYearsModifier + 1];
    } else {
        const std::int32_t count = At<std::int32_t>(list, 0x64);
        for (std::int32_t i = 0; i < count; ++i) {
            if (entries[2 * i] != kYearsModifier) continue;
            value = entries[2 * i + 1];
            break;
        }
    }
    const std::int64_t scaled = static_cast<std::int64_t>(Sum(value, 1000)) * (years * 1000) / 1000;
    years = static_cast<std::int32_t>(scaled) / 1000;
    return years >= -kManyYears && years <= kManyYears;
}

// The date of the newest entry of a history vector (begin at `vector`) that names the country, one year later when
// its year is 1; kNoDate without one.
inline std::int32_t Newest(const Byte* province, std::size_t vector, std::int16_t own) noexcept {
    const auto* const* begin = At<const Byte* const*>(province, vector);
    const auto* const* end = At<const Byte* const*>(province, vector + 8);
    while (end != begin) {
        const Byte* entry = *--end;
        if (Index(At<std::uint64_t>(entry, 0x58)) != own) continue;
        const std::int32_t date = At<std::int32_t>(entry, 0x10);
        return Year(date) == 1 ? Sum(date, kYear) : date;
    }
    return kNoDate;
}

// 0x9FA230's walk over a history and the histories in it, for the day the country last lost the province: `lost`
// takes the date of an entry that names another owner while it is not past `owned`, and only rises. So the walk is
// over once `lost` is past `owned`, or (true) as soon as `lost` keeps the core.
template <class G>
bool Lost(const Byte* history, std::int16_t own, std::int32_t owned, std::int32_t term, std::int32_t today,
          std::int32_t& lost, bool& over, G& g) {
    for (const Byte* node = At<const Byte*>(history, 0x20); node != nullptr && !over;) {
        const Byte* entry = At<const Byte*>(node, 0);
        node = At<const Byte*>(node, 0x10);
        const std::int32_t kind = g.Kind(entry);
        if ((kind == kOwnerKind || kind == kOtherOwnerKind) && Index(At<std::uint64_t>(entry, 0x58)) != own) {
            const std::int32_t date = At<std::int32_t>(entry, 0x10);
            if (date > lost) {
                lost = date;
                if (Sum(lost, term) > today) return true;
                if (lost > owned) {
                    over = true;
                    return false;
                }
            }
        }
        if (Lost(entry, own, owned, term, today, lost, over, g)) return true;
    }
    return false;
}

// Why the core is kept, or Ask: the game decides.
template <class G> Answer Kept(const In& in, G& g) {
    const std::int16_t own = Index(At<std::uint64_t>(in.country, 0x20));
    const std::int16_t ownerIndex = Index(At<std::uint64_t>(in.province, 0x468));
    if (own < 0 || ownerIndex < 0) return Answer::Ask;
    const Byte* owner = in.countries[ownerIndex];
    std::int32_t years = 0;
    if (!YearsFor(in, owner, years)) return Answer::Ask;
    if (years == -1) return Answer::Never;
    const std::int32_t term = years * kYear;
    const Byte* row = At<const Byte*>(owner, 0x1510) + static_cast<std::size_t>(own) * 72;
    if (Sum(At<std::int32_t>(row, 0x34), term) > in.today) return Answer::War;
    if (Sum(in.start, term) > in.today) return Answer::Start;
    if (Sum(Newest(in.province, 0xA0, own), term) > in.today) return Answer::Added;
    const std::int32_t owned = Newest(in.province, 0x88, own);
    std::int32_t lost = kNoDate;
    if (Sum(lost, term) > in.today) return Answer::Owned;
    // Year(owned) <= 1 (the country never owned it): the walk changes nothing.
    if (Year(owned) <= 1 || lost > owned) return Answer::Ask;
    bool over = false;
    return Lost(in.province + 0x30, own, owned, term, in.today, lost, over, g) ? Answer::Owned : Answer::Ask;
}

}  // namespace sb::core_expiry
