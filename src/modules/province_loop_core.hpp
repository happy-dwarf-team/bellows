#pragma once

// province_loop_probe helpers: plain data, no Windows calls, so a test can feed them fake objects.
//
// A script loop over provinces (every_province 0x6367A0, any_province 0xC1F860, every_owned_province 0x63C2B0,
// the continent and province-group scopes 0x635040 / 0x632B60) evaluates its limit, an array of trigger
// pointers, for each province in written order. A trigger's evaluation is the virtual slot +0x30 of its
// vtable. The AND trigger (evaluate 0xB98200) holds its children the same way; has_province_flag is the
// trigger whose evaluate is 0xC4DB60. A limit is "indexable" when a has_province_flag sits at its top level or
// inside nested ANDs, which a flag index could use to skip provinces; "flag first" when it is also the first
// trigger the game evaluates.

#include <cstdint>
#include <cstring>

namespace sb {

struct TriggerLayout {
    std::uintptr_t and_eval = 0;   // the AND trigger's evaluate, as it sits in a vtable
    std::uintptr_t flag_eval = 0;  // has_province_flag's evaluate
    std::size_t eval_slot = 0x30;  // the evaluate slot's byte offset in a vtable
    std::size_t and_children = 0x08, and_count = 0x14;
};

enum LimitKind : int { kLimitNone, kLimitFlag, kLimitFlagFirst, kLimitKinds };

inline const char* LimitKindName(int k) noexcept {
    static const char* const kNames[kLimitKinds] = {"none", "flag", "flag_first"};
    return k >= 0 && k < kLimitKinds ? kNames[k] : "?";
}

struct LimitShape {
    int triggers = 0;   // top-level triggers
    int flags = 0;      // has_province_flag at the top level or inside nested ANDs
    bool flag_first = false;
    int kind() const noexcept { return flags == 0 ? kLimitNone : flag_first ? kLimitFlagFirst : kLimitFlag; }
};

namespace detail {

template <class T> T Load(const void* p, std::size_t offset) noexcept {
    T v;
    std::memcpy(&v, static_cast<const unsigned char*>(p) + offset, sizeof v);
    return v;
}

// `first`: no leaf seen yet in evaluation order.
inline void Walk(const TriggerLayout& l, const void* const* list, int count, int depth, LimitShape& s, bool& first) {
    if (list == nullptr || count <= 0 || count > 256) return;
    for (int i = 0; i < count; ++i) {
        const void* t = list[i];
        if (t == nullptr) continue;
        const auto* vtable = Load<const unsigned char*>(t, 0);
        if (vtable == nullptr) continue;
        const auto eval = Load<std::uintptr_t>(vtable, l.eval_slot);
        if (eval == l.and_eval && depth < 8) {
            Walk(l, Load<const void* const*>(t, l.and_children), Load<std::int32_t>(t, l.and_count), depth + 1, s,
                 first);
            continue;
        }
        if (eval == l.flag_eval) {
            ++s.flags;
            if (first) s.flag_first = true;
        }
        first = false;
    }
}

}  // namespace detail

// The shape of a limit: `list` is its array of `count` trigger pointers.
inline LimitShape ShapeOfLimit(const TriggerLayout& layout, const void* const* list, int count) {
    LimitShape s;
    s.triggers = list != nullptr && count > 0 ? count : 0;
    bool first = true;
    detail::Walk(layout, list, count, 0, s, first);
    return s;
}

// The share of the candidates (provinces that reach the limit) that pass it: 0 none, 1 up to 1 %,
// 2 up to 10 %, 3 more.
enum PassBucket : int { kPassNone, kPassOnePercent, kPassTenPercent, kPassMore, kPassBuckets };

inline const char* PassBucketName(int b) noexcept {
    static const char* const kNames[kPassBuckets] = {"0", "<=1%", "<=10%", ">10%"};
    return b >= 0 && b < kPassBuckets ? kNames[b] : "?";
}

inline int PassBucketOf(std::int64_t passes, std::int64_t candidates) noexcept {
    if (passes <= 0) return kPassNone;
    if (passes * 100 <= candidates) return kPassOnePercent;
    if (passes * 10 <= candidates) return kPassTenPercent;
    return kPassMore;
}

// Histogram bucket of a flag-vector length: 0..63 exact, then one bucket per power of two (64..127, ...).
constexpr int kFlagBuckets = 64 + 16;

inline int FlagBucketOf(std::int64_t length) noexcept {
    if (length < 64) return length < 0 ? 0 : static_cast<int>(length);
    int b = 64;
    for (std::int64_t v = length >> 7; v > 0 && b < kFlagBuckets - 1; v >>= 1) ++b;
    return b;
}

inline std::int64_t FlagBucketLow(int bucket) noexcept { return bucket < 64 ? bucket : 64ll << (bucket - 64); }

}  // namespace sb
