// war_value_memo: the per-day memo of a province's war-score cost (0xA19330 with no tooltip). No game code here, so
// the tests check it.
//
// 0xA19330(province, out, full, tooltip, indent) writes the province's war-score cost into *out and returns out. With
// a null tooltip it reads only (`full` is the third argument):
//   - the owner tag (+0x468): with its set byte (bit 56) clear the answer is 5000 at once;
//   - the owner's country (the country database's table +0x118, by the tag's bits 32-47): its capital id (+0x14B8),
//     the object at +0x9A78 and its +0x1C/+0x20/+0x24 when the province is the capital, its subject entry
//     (0x3D79F0) and that entry's +0x145, and with `full` its fort count (+0x1FD4) and +0xE1C;
//   - the province's id (+0x20), raw tax/production/manpower (+0x3E4/+0x3E8/+0x3E0), building list (+0x3B0..+0x3B8,
//     16-byte entries whose building's +0x14 and +0x6B are tested), great project list (+0x3C8..+0x3D0, 8-byte
//     entries), autonomy (+0x428) and its bounds (+0x2DF0, +0x2DF4), colony size (+0x3F8), +0x958 bit 4, fort level
//     (+0x2DE0);
//   - five defines;
//   - the province's modifier key 0xF (+0x998) through the definition's static transformer.
// The module reads every one of these live on every call and puts it in the key, except the modifier block. That
// block is written only inside the province's modifier recalculation 0x9F9500 and its cache reset 0xA2B850 (the
// closed writer list trade_power_skip relies on; design.md, trade_power_skip); a counter per province goes up before
// and after 0x9F9500 (odd while it runs) and a generation goes up around 0xA2B850 and at a session change. The
// transformers do not change within a session. The key also holds the game date, so a memo never outlives its day.
#pragma once

#include <atomic>
#include <cstdint>
#include <cstring>

namespace sb::wvm {

struct Key {
    std::uint64_t owner = 0;          // +0x468, the whole 8 bytes
    const void* country = nullptr;    // the owner's country
    std::int32_t date = 0;            // the game date
    std::uint32_t province = 0;       // the province's recalculation counter
    std::uint32_t generation = 0;     // cache resets and session changes
    std::int32_t tax = 0;             // raw tax plus the capital bonus, as 0xA0D6B0 with its third argument 1
    std::int32_t production = 0;      // as 0xA0DFF0
    std::int32_t manpower = 0;        // as 0xA0DB50
    std::int32_t capital = 0;         // the owner's capital id (+0x14B8)
    std::int32_t buildings = 0;       // the building list's entries whose building has +0x14 != 0 and +0x6B != 0
    std::int32_t greatProjects = 0;   // the great project list's length
    std::int32_t autonomy = 0;        // +0x428
    std::int32_t autonomyLow = 0;     // +0x2DF0
    std::int32_t autonomyHigh = 0;    // +0x2DF4
    std::int32_t colony = 0;          // +0x3F8
    std::int32_t fortLevel = 0;       // +0x2DE0
    std::int32_t forts = 0;           // the owner's +0x1FD4 (read only with `full`, else 0)
    std::int32_t fortDivisor = 0;     // the owner's +0xE1C (read only with `full`, else 0)
    std::int32_t defines[5] = {};     // the province cap, capital, great project and autonomy multipliers, fort ratio
    std::uint8_t full = 0;            // the third argument
    std::uint8_t colonyFlag = 0;      // +0x958 & 0x10
    std::uint8_t subject = 0;         // the subject entry's +0x145 (0 without an entry)
    std::uint8_t pad = 0;
    bool operator==(const Key& other) const noexcept { return std::memcmp(this, &other, sizeof(Key)) == 0; }
};
static_assert(sizeof(Key) % 8 == 0, "Key is compared bytewise: no padding the reads do not fill");

// No recalculation and no cache reset is running: a counter is odd while its writer runs.
constexpr bool Stable(const Key& k) noexcept { return ((k.province | k.generation) & 1u) == 0; }

// One memo per (province, `full`). A seqlock: `seq` is odd while a thread writes; a reader copies the record and keeps
// it only when `seq` is the same even value before and after the copy. Concurrent writers: the one whose
// compare-exchange wins writes, the others leave the slot.
struct Slot {
    std::atomic<std::uint32_t> seq{0};
    bool valid = false;
    Key key{};
    std::int32_t answer = 0;
};

struct Record {
    bool valid = false;
    Key key{};
    std::int32_t answer = 0;
};

inline bool Load(const Slot& slot, Record& out) noexcept {
    const std::uint32_t before = slot.seq.load(std::memory_order_acquire);
    if ((before & 1u) != 0) return false;
    out.valid = slot.valid;
    std::memcpy(&out.key, &slot.key, sizeof(Key));
    out.answer = slot.answer;
    std::atomic_thread_fence(std::memory_order_acquire);
    return slot.seq.load(std::memory_order_relaxed) == before && out.valid;
}

// Keeps `answer` for `key` unless another thread is writing the slot.
inline bool Store(Slot& slot, const Key& key, std::int32_t answer) noexcept {
    std::uint32_t seq = slot.seq.load(std::memory_order_relaxed);
    if ((seq & 1u) != 0 || !slot.seq.compare_exchange_strong(seq, seq + 1, std::memory_order_acquire)) return false;
    std::atomic_thread_fence(std::memory_order_release);
    slot.valid = true;
    std::memcpy(&slot.key, &key, sizeof(Key));
    slot.answer = answer;
    slot.seq.store(seq + 2, std::memory_order_release);
    return true;
}

// The memo answers only for a stable key equal to the stored one.
inline bool CanUse(const Record& r, const Key& k) noexcept { return r.valid && Stable(k) && r.key == k; }

// After the game's call: keep its answer only when no writer ran and no live input moved meanwhile (the key read
// before the call equals the one read after it, and it is stable).
inline bool Remember(Slot& slot, const Key& before, const Key& after, std::int32_t answer) noexcept {
    if (!Stable(before) || !(before == after)) return false;
    return Store(slot, before, answer);
}

}  // namespace sb::wvm
