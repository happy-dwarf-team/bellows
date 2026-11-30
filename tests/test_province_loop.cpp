// province_loop_probe helpers: the shape of a limit (has_province_flag at the top level, inside nested ANDs, or
// first), the share of passing candidates and the flag-length buckets, on fake trigger objects.
#include "../src/modules/province_loop_core.hpp"

#include <cassert>
#include <cstddef>
#include <cstdio>

namespace {

// A fake trigger: a vtable pointer, then the AND layout (children at +0x08, count at +0x14).
struct Trigger {
    const std::uintptr_t* vtable;
    const void* const* children;
    std::int32_t pad;
    std::int32_t count;
};
static_assert(offsetof(Trigger, children) == 0x08 && offsetof(Trigger, count) == 0x14);

std::uintptr_t g_and[8], g_flag[8], g_other[8];  // vtables: slot +0x30 is index 6

}  // namespace

int main() {
    sb::TriggerLayout layout;
    layout.and_eval = 0xA0D;
    layout.flag_eval = 0xF1A;
    g_and[6] = layout.and_eval;
    g_flag[6] = layout.flag_eval;
    g_other[6] = 0x123;

    Trigger flag{g_flag, nullptr, 0, 0}, other{g_other, nullptr, 0, 0};
    // No limit, or none with a flag.
    assert(sb::ShapeOfLimit(layout, nullptr, 0).kind() == sb::kLimitNone);
    const void* onlyOther[] = {&other, &other};
    assert(sb::ShapeOfLimit(layout, onlyOther, 2).kind() == sb::kLimitNone);
    assert(sb::ShapeOfLimit(layout, onlyOther, 2).triggers == 2);
    // A flag first, and a flag after another trigger.
    const void* first[] = {&flag, &other};
    assert(sb::ShapeOfLimit(layout, first, 2).kind() == sb::kLimitFlagFirst);
    const void* later[] = {&other, &flag};
    sb::LimitShape s = sb::ShapeOfLimit(layout, later, 2);
    assert(s.kind() == sb::kLimitFlag && s.flags == 1);
    // Inside nested ANDs: AND { AND { flag } , other } is flag first; other, AND { flag } is not.
    const void* innerList[] = {&flag};
    Trigger inner{g_and, innerList, 0, 1};
    const void* outerList[] = {&inner, &other};
    Trigger outer{g_and, outerList, 0, 2};
    const void* nested[] = {&outer};
    s = sb::ShapeOfLimit(layout, nested, 1);
    assert(s.kind() == sb::kLimitFlagFirst && s.triggers == 1 && s.flags == 1);
    const void* nestedLater[] = {&other, &inner, &flag};
    s = sb::ShapeOfLimit(layout, nestedLater, 3);
    assert(s.kind() == sb::kLimitFlag && s.flags == 2);
    // An empty AND first is no leaf: the flag after it is still first.
    Trigger empty{g_and, nullptr, 0, 0};
    const void* emptyFirst[] = {&empty, &flag};
    assert(sb::ShapeOfLimit(layout, emptyFirst, 2).kind() == sb::kLimitFlagFirst);
    // Null entries are skipped.
    const void* withNull[] = {nullptr, &flag};
    assert(sb::ShapeOfLimit(layout, withNull, 2).kind() == sb::kLimitFlagFirst);

    assert(sb::PassBucketOf(0, 1000) == sb::kPassNone);
    assert(sb::PassBucketOf(10, 1000) == sb::kPassOnePercent);
    assert(sb::PassBucketOf(11, 1000) == sb::kPassTenPercent);
    assert(sb::PassBucketOf(100, 1000) == sb::kPassTenPercent);
    assert(sb::PassBucketOf(101, 1000) == sb::kPassMore);
    assert(sb::PassBucketOf(1, 0) == sb::kPassMore);

    assert(sb::FlagBucketOf(0) == 0 && sb::FlagBucketOf(63) == 63);
    assert(sb::FlagBucketOf(64) == 64 && sb::FlagBucketOf(127) == 64 && sb::FlagBucketOf(128) == 65);
    assert(sb::FlagBucketLow(64) == 64 && sb::FlagBucketLow(65) == 128);
    assert(sb::FlagBucketOf(1ll << 40) == sb::kFlagBuckets - 1);
    std::printf("province_loop ok\n");
    return 0;
}
