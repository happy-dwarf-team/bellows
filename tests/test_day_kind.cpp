// Day kinds and classes (day_kind.hpp): every entry date has one kind, and its kind gives the class of the entry
// date and of the date after it.
#include "../src/modules/day_kind.hpp"

#include <cassert>
#include <cstdio>

int main() {
    const std::int64_t year = 1720 * 365;
    // Each day of a year: the kind's entry class is the entry date's class, its after class the next date's.
    for (std::int64_t d = year - 1; d < year + 365; ++d) {
        const int kind = sb::KindOfEntry(d);
        assert(kind >= 0 && kind < sb::kDayKindsInDay);
        assert(sb::EntryClass(kind) == sb::ClassOfDay(d));
        assert(sb::AfterClass(kind) == sb::ClassOfDay(d + 1));
    }
    assert(sb::KindOfEntry(year - 1) == sb::kDec31);   // 1719.12.31
    assert(sb::KindOfEntry(year) == sb::kJan1Day);
    assert(sb::KindOfEntry(year + 1) == sb::kJan2Day);
    assert(sb::KindOfEntry(year + 30) == sb::kJan31);  // the call of February's monthly tick
    assert(sb::KindOfEntry(year + 31) == sb::kFeb1Day);
    assert(sb::KindOfEntry(year + 32) == sb::kFeb2);
    assert(sb::KindOfEntry(year + 58) == sb::kMonthLast);  // 28 February
    assert(sb::KindOfEntry(year + 59) == sb::kFirstDay);   // 1 March
    assert(sb::KindOfEntry(year + 60) == sb::kSecondDay);
    assert(sb::KindOfEntry(year + 100) == sb::kNormalDay);
    assert(sb::ClassOfDay(year + 31) == sb::kFeb1 && sb::ClassOfDay(year + 32) == sb::kSecond);
    assert(sb::DayOfRawDate(43'800'000 + static_cast<std::int32_t>(year) * 24 + 23) == year);
    assert(sb::EntryClass(sb::kOutside) == -1 && sb::AfterClass(sb::kOutside) == -1);

    // A counter per kind summed in both conventions: the 31 January call counts as "normal" by its entry date
    // and as "feb1" by the date after it.
    long long perKind[sb::kDayKinds] = {};
    perKind[sb::kJan31] = 7;
    perKind[sb::kFeb1Day] = 3;
    perKind[sb::kOutside] = 100;  // never in a class
    long long entry[sb::kDayClasses], after[sb::kDayClasses];
    sb::SumByClass(perKind, entry, after);
    assert(entry[sb::kNormal] == 7 && entry[sb::kFeb1] == 3 && entry[sb::kSecond] == 0);
    assert(after[sb::kFeb1] == 7 && after[sb::kSecond] == 3 && after[sb::kNormal] == 0);
    long long sum = 0;
    for (int c = 0; c < sb::kDayClasses; ++c) sum += entry[c];
    assert(sum == 10);
    std::printf("day_kind ok\n");
    return 0;
}
