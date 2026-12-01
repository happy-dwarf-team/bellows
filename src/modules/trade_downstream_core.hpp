#pragma once

// The trade-node downstream test 0xB5BD90 (part of port_table; docs/design.md, "trade_downstream"). It answers
// whether node B is node A or lies downstream of it. The game walks A's outgoing links depth first, with no
// visited set: node +0xA8 holds the node's definition, whose vector +0x98..+0xA0 has 0x78-byte outgoing records;
// record +0x30 points to an object whose int +0xD8 is the target's index. An index in 1..count-1 (manager +0x24)
// is the node at manager +0x18 + index * 0x138; any other index is the null trade node. A node reached along
// several paths is walked once per path, so one call on the base game's graph takes ~130,000 instructions on
// average and up to ~4.4 million (lab emulator, all ordered pairs of its 80 nodes).
//
// Downstream walks the same links of the live graph in the same order, but enters each node once: a node it
// finished holds neither B nor a way out of the walk, so the game's walk through it again returns false as well.
// Nothing is kept between calls, so a graph the game changes in place (a random New World rewrites the links of
// the existing definitions) needs no invalidation. It leaves to the game's function (answer -1) every case the
// game's walk does not end in a plain answer for: a link back to a node on the walk's path (the game's walk would
// recurse until the stack runs out), a link to an index outside 1..count-1 (the null node, whose links it does not
// read), a node without a definition or with a broken vector, A outside the node array. Plain data, no Windows calls.

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace sb::trade {

constexpr std::size_t kManagerNodes = 0x18, kManagerCount = 0x24;
constexpr std::size_t kNodeStride = 0x138, kNodeDefinition = 0xA8;
constexpr std::size_t kDefinitionOutBegin = 0x98, kDefinitionOutEnd = 0xA0;
constexpr std::size_t kRecordStride = 0x78, kRecordTarget = 0x30, kTargetIndex = 0xD8;
constexpr std::int32_t kMaxNodes = 4096;

template <typename T>
inline T At(const void* base, std::size_t offset) noexcept {
    T value;
    std::memcpy(&value, static_cast<const unsigned char*>(base) + offset, sizeof(T));
    return value;
}

// A walk's scratch, one per thread. A node's stamp is 2 * epoch while it is on the walk's path and 2 * epoch + 1
// once it is finished; anything lower means not entered in this walk.
struct Walk {
    struct Frame {
        const unsigned char* record;
        const unsigned char* end;
        std::int32_t node;
    };
    std::vector<std::uint64_t> stamps;
    std::vector<Frame> path;
    std::uint64_t epoch = 0;
    std::uint64_t visited = 0;  // nodes entered, over all walks (counters)
};

// The node index of a pointer into the node array, or -1.
inline std::int32_t IndexOf(const unsigned char* base, std::int32_t count, const void* node) noexcept {
    const auto offset = static_cast<std::ptrdiff_t>(static_cast<const unsigned char*>(node) - base);
    if (offset < 0 || offset % static_cast<std::ptrdiff_t>(kNodeStride) != 0) return -1;
    const auto i = offset / static_cast<std::ptrdiff_t>(kNodeStride);
    return i < count ? static_cast<std::int32_t>(i) : -1;
}

// 0xB5BD90's answer for a and b over the graph the manager holds now: 1 or 0, or -1 when only the game's walk can
// answer. Reads only.
inline int Downstream(const unsigned char* manager, const void* a, const void* b, Walk& w) {
    if (a == b) return 1;
    const auto* base = At<const unsigned char*>(manager, kManagerNodes);
    const auto count = At<std::int32_t>(manager, kManagerCount);
    if (base == nullptr || count <= 0 || count > kMaxNodes) return -1;
    const std::int32_t start = IndexOf(base, count, a);
    if (start < 0) return -1;
    if (w.stamps.size() < static_cast<std::size_t>(count)) w.stamps.resize(static_cast<std::size_t>(count), 0);
    const std::uint64_t open = 2 * ++w.epoch, done = open + 1;
    w.path.clear();
    // Enters node i (not b, not entered before): its records go on the path. False when its links cannot be read.
    const auto enter = [&](std::int32_t i) {
        const unsigned char* node = base + static_cast<std::size_t>(i) * kNodeStride;
        const auto* definition = At<const unsigned char*>(node, kNodeDefinition);
        if (definition == nullptr) return false;
        const auto* begin = At<const unsigned char*>(definition, kDefinitionOutBegin);
        const auto* end = At<const unsigned char*>(definition, kDefinitionOutEnd);
        if (end < begin || (end - begin) % static_cast<std::ptrdiff_t>(kRecordStride) != 0) return false;
        w.stamps[static_cast<std::size_t>(i)] = open;
        w.path.push_back({begin, end, i});
        ++w.visited;
        return true;
    };
    if (!enter(start)) return -1;
    while (!w.path.empty()) {
        Walk::Frame& f = w.path.back();
        if (f.record == f.end) {
            w.stamps[static_cast<std::size_t>(f.node)] = done;
            w.path.pop_back();
            continue;
        }
        const auto* target = At<const unsigned char*>(f.record, kRecordTarget);
        f.record += kRecordStride;
        if (target == nullptr) return -1;
        const auto t = At<std::int32_t>(target, kTargetIndex);
        if (t < 1 || t >= count) return -1;  // the null node
        const std::uint64_t stamp = w.stamps[static_cast<std::size_t>(t)];
        if (stamp == done) continue;   // walked before in this call: neither b nor a way out below it
        if (stamp == open) return -1;  // a cycle: the game's walk would not end
        if (base + static_cast<std::size_t>(t) * kNodeStride == b) return 1;
        if (!enter(t)) return -1;
    }
    return 0;
}

// The game's walk, written out (tests). nullNode stands for the null trade node.
inline bool DownstreamReference(const unsigned char* a, const unsigned char* b, const unsigned char* manager,
                                const unsigned char* nullNode) {
    if (a == b) return true;
    const auto* definition = At<const unsigned char*>(a, kNodeDefinition);
    const auto* begin = At<const unsigned char*>(definition, kDefinitionOutBegin);
    const auto* end = At<const unsigned char*>(definition, kDefinitionOutEnd);
    for (const auto* record = begin; record != end; record += kRecordStride) {
        const auto index = At<std::int32_t>(At<const unsigned char*>(record, kRecordTarget), kTargetIndex);
        const unsigned char* next = index < 1 || index >= At<std::int32_t>(manager, kManagerCount)
                                        ? nullNode
                                        : At<const unsigned char*>(manager, kManagerNodes) + index * kNodeStride;
        if (DownstreamReference(next, b, manager, nullNode)) return true;
    }
    return false;
}

}  // namespace sb::trade
