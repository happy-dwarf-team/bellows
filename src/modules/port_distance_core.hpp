// The nearest-port loop of the province distance 0x2D2520 (the block 0x2D29A8..0x2D2A54), written out without
// the call of 0x9AA80 per port.
//
// The block walks a list of 8-byte pointers to the country's ports and keeps the port whose sea zone is nearest
// to the target's by the map's zone matrix. For each port object O:
//   A = [O + 0x28]; id = (int32)[A + 0x1A0]; B = 0x9AA80(map, id): the province array map +0x6F0..+0x6F8, stride
//   0x2E10 (an id outside it logs an error and is left to the game); b = [B + 0x20]; t = [target + 0x20];
//   d = r12d when b == t or a zone index is negative (dword +0x1B0 of the record at map +0x6C0 +
//   (uint32)id * 0x230), else the int32 at [map +0x17C8] + (int32)(zone(b) * [map +0x17C0] + zone(t)) * 4;
//   when d < the running minimum (signed, starting at ebx), the answer becomes [O + 0x20].
// The block leaves the answer in r13d and [rbp + 0x7F]; the minimum is not read after it.
//
// The lab ran the game's block against this model on 20,000 generated cases under a CPU emulator (eu4-engine-lab
// scripts/port_distance_loop_corpus.py): 0 differences. test_port_distance runs the same file.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace sb::portdist {

constexpr std::size_t kMapRecords = 0x6C0;       // pointer: per-province records, stride 0x230
constexpr std::size_t kRecordStride = 0x230;
constexpr std::size_t kRecordZone = 0x1B0;       // int32: zone index, negative for none
constexpr std::size_t kMapProvinces = 0x6F0;     // begin, end of the province array
constexpr std::size_t kProvinceStride = 0x2E10;
constexpr std::size_t kProvinceId = 0x20;
constexpr std::size_t kMapZoneCount = 0x17C0;    // int32
constexpr std::size_t kMapZoneMatrix = 0x17C8;   // pointer to int32[count * count]
constexpr std::size_t kPortId = 0x20;            // the answer
constexpr std::size_t kPortProvince = 0x28;      // pointer to A
constexpr std::size_t kSeaId = 0x1A0;            // int32 in A

// rbp-relative slots of 0x2D2520's frame.
constexpr std::ptrdiff_t kSlotTarget = -0x41;    // the target province
constexpr std::ptrdiff_t kSlotAnswer = 0x7F;     // the answer, kept in memory
constexpr std::ptrdiff_t kSlotSavedRsi = 0x5F;   // the two loads after the block
constexpr std::ptrdiff_t kSlotSavedR15 = -0x49;

template <class T>
inline T At(const void* base, std::ptrdiff_t offset) noexcept {
    T value;
    std::memcpy(&value, static_cast<const unsigned char*>(base) + offset, sizeof value);
    return value;
}

// 0x9AA80's test and address for a valid id: the count is (end - begin) / 0x2E10 as the game computes it
// (an arithmetic shift by 4 and the inverse of 0x2E1).
inline const unsigned char* Province(const unsigned char* map, std::int32_t id) noexcept {
    const auto* begin = At<const unsigned char*>(map, kMapProvinces);
    const auto* end = At<const unsigned char*>(map, kMapProvinces + 8);
    const auto span = static_cast<std::int64_t>(reinterpret_cast<std::uintptr_t>(end) - reinterpret_cast<std::uintptr_t>(begin));
    const std::uint64_t count = static_cast<std::uint64_t>(span >> 4) * 0x8A3F37EC8C54C121ull;
    const auto index = static_cast<std::uint64_t>(static_cast<std::int64_t>(id));
    if (index >= count) return nullptr;
    return begin + index * kProvinceStride;
}

inline std::int32_t Zone(const unsigned char* records, std::uint32_t id) noexcept {
    return At<std::int32_t>(records, static_cast<std::ptrdiff_t>(static_cast<std::size_t>(id) * kRecordStride + kRecordZone));
}

struct LoopResult {
    std::uint32_t answer = 0;
    std::size_t ports = 0;
};

// The block for the ports [first, last) (non-empty) and the target; false where the game must run it. `none` is
// r12d, `minimum` ebx at the block's start, `answer` the slot [rbp + 0x7F].
inline bool RunLoop(const unsigned char* map, const void* const* first, const void* const* last, const unsigned char* target,
                    std::int32_t none, std::int32_t minimum, std::uint32_t answer, LoopResult& out) noexcept {
    const auto* records = At<const unsigned char*>(map, kMapRecords);
    const auto zones = At<std::int32_t>(map, kMapZoneCount);
    const auto* matrix = At<const unsigned char*>(map, kMapZoneMatrix);
    for (const void* const* it = first; it != last; ++it) {
        const void* port = *it;
        const auto* a = At<const unsigned char*>(port, kPortProvince);
        const unsigned char* b = Province(map, At<std::int32_t>(a, kSeaId));
        if (b == nullptr) return false;
        const auto bid = At<std::uint32_t>(b, kProvinceId);
        const auto tid = At<std::uint32_t>(target, kProvinceId);
        std::int32_t d = none;
        if (bid != tid) {
            const std::int32_t zt = Zone(records, tid);
            if (zt >= 0) {
                const std::int32_t zb = Zone(records, bid);
                if (zb >= 0) {
                    const auto cell = static_cast<std::int32_t>(static_cast<std::uint32_t>(zb) * static_cast<std::uint32_t>(zones) +
                                                                static_cast<std::uint32_t>(zt));
                    d = At<std::int32_t>(matrix, static_cast<std::ptrdiff_t>(cell) * 4);
                }
            }
        }
        if (d < minimum) answer = At<std::uint32_t>(port, kPortId);
        if (d < minimum) minimum = d;
        ++out.ports;
    }
    out.answer = answer;
    return true;
}

}  // namespace sb::portdist
