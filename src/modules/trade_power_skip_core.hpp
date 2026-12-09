// trade_power_skip: the per-province memo of a province's daily trade power (0xA21650, whose only caller is the
// province's daily update 0x9F52E0 on the main thread). No game code here, so the tests check it.
//
// 0xA21650 stores 0xA20CA0(province) into province + 0x890. With no description string asked for (0xA21650 passes
// none), 0xA20CA0 reads only:
//   - the trade node pointer (+0xE8) and the node's virtual +0x40 (0 when the pointer is null or the call is false);
//   - the controller's (+0x470) country through the country table, and its technology status byte (+0x2440, +0x79);
//   - when +0x958 bit 2 is set: the byte +0x40 of the trade company entry found for the owner (+0x468) in the
//     province's trade company region (+0x8A8);
//   - two keys of the province's modifiers (+0x998), one key of the province's autonomy modifier (+0x2438), one key
//     of the controller country's modifiers (country + 0x28C0), the static modifier transformers and one define.
// The module reads the first three live on every call (they are cheap) and puts them in the key. The modifier blocks
// are written only inside the province's modifier recalculation 0x9F9500 (whose move 0x9F95D0 and calculation
// 0x960330 have no other caller), the country's 0x327DC0 (the one caller of 0x93D130) and the two cache resets
// (0xA2B850, 0x329230: load and reset). A counter per province and one per country go up before and after the two
// recalculations (odd while one runs), and a generation goes up around them and at a session change; the
// transformers and the define do not change within a session. So with the same key the result is the same.
#pragma once

#include <cstdint>

namespace sb::tps {

struct Key {
    const void* node = nullptr;     // province + 0xE8, non-null, its virtual +0x40 true
    const void* country = nullptr;  // the controller's country, its technology byte non-zero
    std::int32_t company = 0;       // the trade company byte (0 when +0x958 bit 2 is clear or no entry was found)
    std::uint32_t province = 0;     // the province's recalculation counter
    std::uint32_t controller = 0;   // the controller's recalculation counter
    std::uint32_t generation = 0;   // the cache resets and session changes
    bool operator==(const Key&) const = default;
};

// No recalculation and no load is running: a counter is odd while its writer runs.
constexpr bool Stable(const Key& k) noexcept { return ((k.province | k.controller | k.generation) & 1u) == 0; }

struct Memo {
    bool valid = false;
    Key key{};
    std::int32_t power = 0;  // what the game stored into province + 0x890 for this key
};

constexpr bool CanUse(const Memo& m, const Key& k) noexcept { return m.valid && Stable(k) && m.key == k; }

// After the game's call: keep its result only when no writer ran meanwhile (the counters read before the call equal
// the ones read after it, and none was odd).
constexpr void Remember(Memo& m, const Key& before, const Key& after, std::int32_t power) noexcept {
    m.valid = Stable(before) && before == after;
    if (m.valid) {
        m.key = before;
        m.power = power;
    }
}

}  // namespace sb::tps
