#pragma once

// Day classes for the Diagnostics probes (plain data, no Windows calls, so a test can feed it dates).
//
// One call of the daily tick 0x758430 runs one game day. Two conventions name that day:
//   - entry: the date on entering the call, before the date moves on (tick_profile's day rows). The monthly
//     tick then sits in the row of a month's last day, the yearly tick in the row of 31 December.
//   - after: the date the call leaves behind (entry + 1 day), which is how some external tools label a day.
//     The call that runs the monthly tick of February is "feb1" in this convention and "normal" (31 January)
//     in the entry one.
// The classes are the same in both: Jan 1, Jan 2, Feb 1, any other 1st, any other 2nd, every other day.
//
// A probe counts into one cell per DayKind, the joint class of a call in both conventions (ten kinds cover
// every pair of entry and after date), plus kOutside for work outside any daily tick (menus, loads, frames
// between days, other threads while no day runs). The files then sum the cells either way.

#include <cstdint>

namespace sb {

enum DayClass : int { kJan1, kJan2, kFeb1, kFirst, kSecond, kNormal, kDayClasses };

inline const char* DayClassName(int c) noexcept {
    static const char* const kNames[kDayClasses] = {"jan1", "jan2", "feb1", "first", "second", "normal"};
    return c >= 0 && c < kDayClasses ? kNames[c] : "?";
}

// The joint class of one daily tick call, from its entry date.
enum DayKind : int {
    kDec31,      // entry normal, after jan1
    kJan1Day,    // entry jan1, after jan2
    kJan2Day,    // entry jan2, after normal
    kJan31,      // entry normal, after feb1 (the call that runs February's monthly tick)
    kFeb1Day,    // entry feb1, after second
    kFeb2,       // entry second, after normal
    kMonthLast,  // the last day of another month: entry normal, after first
    kFirstDay,   // another 1st: entry first, after second
    kSecondDay,  // another 2nd: entry second, after normal
    kNormalDay,  // entry normal, after normal
    kOutside,    // not inside a daily tick
    kDayKinds
};

constexpr int kDayKindsInDay = kOutside;  // the kinds of a day; kOutside is the last

inline int EntryClass(int kind) noexcept {
    static constexpr int kMap[kDayKindsInDay] = {kNormal, kJan1, kJan2, kNormal, kFeb1,
                                                 kSecond, kNormal, kFirst, kSecond, kNormal};
    return kind >= 0 && kind < kDayKindsInDay ? kMap[kind] : -1;
}

inline int AfterClass(int kind) noexcept {
    static constexpr int kMap[kDayKindsInDay] = {kJan1, kJan2, kNormal, kFeb1, kSecond,
                                                 kNormal, kFirst, kSecond, kNormal, kNormal};
    return kind >= 0 && kind < kDayKindsInDay ? kMap[kind] : -1;
}

struct MonthDay {
    int month = 0;  // 0..11
    int day = 1;    // 1..31
    int length = 31;
};

// Month and day of a day index (days since 1 January of year 0; EU4 has 365-day years, no leap days).
inline MonthDay MonthDayOf(std::int64_t day) noexcept {
    static constexpr int kMonths[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    int rest = static_cast<int>(((day % 365) + 365) % 365), month = 0;
    while (month < 11 && rest >= kMonths[month]) rest -= kMonths[month++];
    return {month, rest + 1, kMonths[month]};
}

// The class of a date on its own (the entry date gives the entry class, the after date the after class).
inline int ClassOfDay(std::int64_t day) noexcept {
    const MonthDay d = MonthDayOf(day);
    if (d.month == 0 && d.day == 1) return kJan1;
    if (d.month == 0 && d.day == 2) return kJan2;
    if (d.month == 1 && d.day == 1) return kFeb1;
    if (d.day == 1) return kFirst;
    if (d.day == 2) return kSecond;
    return kNormal;
}

// The kind of a daily tick call from its entry date.
inline int KindOfEntry(std::int64_t day) noexcept {
    const MonthDay d = MonthDayOf(day);
    if (d.month == 11 && d.day == 31) return kDec31;
    if (d.month == 0) {
        if (d.day == 1) return kJan1Day;
        if (d.day == 2) return kJan2Day;
        if (d.day == 31) return kJan31;
        return kNormalDay;
    }
    if (d.month == 1 && d.day == 1) return kFeb1Day;
    if (d.month == 1 && d.day == 2) return kFeb2;
    if (d.day == 1) return kFirstDay;
    if (d.day == 2) return kSecondDay;
    if (d.day == d.length) return kMonthLast;
    return kNormalDay;
}

// The game's raw date (int32 hours since year -5000) as a day index.
inline std::int64_t DayOfRawDate(std::int32_t raw) noexcept {
    return (static_cast<std::int64_t>(raw) - 43'800'000) / 24;
}

// Sums one counter per kind into per-class counters of both conventions (out arrays of kDayClasses).
template <class T> void SumByClass(const T* per_kind, T* entry, T* after) noexcept {
    for (int c = 0; c < kDayClasses; ++c) entry[c] = after[c] = T{};
    for (int k = 0; k < kDayKindsInDay; ++k) {
        entry[EntryClass(k)] += per_kind[k];
        after[AfterClass(k)] += per_kind[k];
    }
}

}  // namespace sb
