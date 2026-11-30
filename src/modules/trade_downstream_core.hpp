#pragma once

// The trade-node downstream test 0xB5BD90 (part of port_table; docs/design.md, "trade_downstream"). It answers
// whether node B is node A or lies downstream of it. The game walks A's outgoing links depth first, with no
// visited set: node +0xA8 holds the node's definition, whose vector +0x98..+0xA0 has 0x78-byte outgoing records;
// record +0x30 points to an object whose int +0xD8 is the target's index. An index in 1..count-1 (manager +0x24)
// is the node at manager +0x18 + index * 0x138; any other index is the null trade node. A node reached along
// several paths is walked once per path, so one call on the base game's graph takes ~130,000 instructions on
// average and up to ~4.4 million (lab emulator, all ordered pairs of its 80 nodes).
//
// Table holds what the walk can reach from every node, built once from the same links: a bit row per node and a
// flag for nodes that can reach an index outside 1..count-1 (the null node, whose own links the table does not
// know). Build refuses a graph with a cycle (the game's walk would not end), a definition without a valid vector
// or more than kMaxNodes nodes. Plain data, no Windows calls.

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

struct Table {
    const unsigned char* manager = nullptr;
    const unsigned char* base = nullptr;
    std::int32_t count = 0;
    std::size_t words = 0;
    std::vector<const unsigned char*> definitions;  // node i's definition when the table was built
    std::vector<std::uint8_t> reachesOther;         // node i can reach an index outside 1..count-1
    std::vector<std::uint64_t> rows;                // count rows of `words` words: bit j = node j downstream

    bool Downstream(std::int32_t a, std::int32_t b) const noexcept {
        return (rows[static_cast<std::size_t>(a) * words + static_cast<std::size_t>(b) / 64] >> (b % 64)) & 1;
    }

    // The node index of a pointer into the node array, or -1.
    std::int32_t IndexOf(const void* node) const noexcept {
        const auto offset = static_cast<std::ptrdiff_t>(static_cast<const unsigned char*>(node) - base);
        if (offset < 0 || offset % static_cast<std::ptrdiff_t>(kNodeStride) != 0) return -1;
        const auto i = offset / static_cast<std::ptrdiff_t>(kNodeStride);
        return i < count ? static_cast<std::int32_t>(i) : -1;
    }
};

// Reads the graph the way 0xB5BD90 reads it and fills `out`. False when the table cannot stand for the walk.
inline bool Build(const unsigned char* manager, Table& out) {
    const auto* base = At<const unsigned char*>(manager, kManagerNodes);
    const auto count = At<std::int32_t>(manager, kManagerCount);
    if (base == nullptr || count <= 0 || count > kMaxNodes) return false;
    const auto n = static_cast<std::size_t>(count);
    std::vector<std::vector<std::int32_t>> edges(n);
    out.definitions.assign(n, nullptr);
    for (std::size_t i = 0; i < n; ++i) {
        const auto* definition = At<const unsigned char*>(base + i * kNodeStride, kNodeDefinition);
        if (definition == nullptr) return false;
        out.definitions[i] = definition;
        const auto* begin = At<const unsigned char*>(definition, kDefinitionOutBegin);
        const auto* end = At<const unsigned char*>(definition, kDefinitionOutEnd);
        if (end < begin || (end - begin) % static_cast<std::ptrdiff_t>(kRecordStride) != 0) return false;
        for (const auto* record = begin; record != end; record += kRecordStride) {
            const auto* target = At<const unsigned char*>(record, kRecordTarget);
            if (target == nullptr) return false;
            edges[i].push_back(At<std::int32_t>(target, kTargetIndex));
        }
    }
    out.manager = manager;
    out.base = base;
    out.count = count;
    out.words = (n + 63) / 64;
    out.rows.assign(n * out.words, 0);
    out.reachesOther.assign(n, 0);
    // Depth first in post order, iterative; 0 = new, 1 = on the stack, 2 = done. A node met again while on the
    // stack closes a cycle.
    std::vector<std::uint8_t> state(n, 0);
    std::vector<std::pair<std::size_t, std::size_t>> stack;
    for (std::size_t root = 0; root < n; ++root) {
        if (state[root] != 0) continue;
        stack.push_back({root, 0});
        state[root] = 1;
        while (!stack.empty()) {
            auto& [node, next] = stack.back();
            if (next < edges[node].size()) {
                const std::int32_t t = edges[node][next++];
                if (t < 1 || t >= count) continue;
                const auto u = static_cast<std::size_t>(t);
                if (state[u] == 1) return false;
                if (state[u] == 0) {
                    state[u] = 1;
                    stack.push_back({u, 0});
                }
                continue;
            }
            std::uint64_t* row = &out.rows[node * out.words];
            for (const std::int32_t t : edges[node]) {
                if (t < 1 || t >= count) {
                    out.reachesOther[node] = 1;
                    continue;
                }
                const auto u = static_cast<std::size_t>(t);
                row[u / 64] |= std::uint64_t{1} << (u % 64);
                const std::uint64_t* from = &out.rows[u * out.words];
                for (std::size_t w = 0; w < out.words; ++w) row[w] |= from[w];
                out.reachesOther[node] |= out.reachesOther[u];
            }
            state[node] = 2;
            stack.pop_back();
        }
    }
    return true;
}

// The table's answer for a and b, or -1 when only the game's walk can answer (a outside the array, a definition
// that changed, a node that can reach the null node).
inline int Answer(const Table& table, const void* a, const void* b) noexcept {
    if (a == b) return 1;
    const std::int32_t i = table.IndexOf(a);
    if (i < 0) return -1;
    if (At<const unsigned char*>(a, kNodeDefinition) != table.definitions[static_cast<std::size_t>(i)]) return -1;
    if (table.reachesOther[static_cast<std::size_t>(i)] != 0) return -1;
    const std::int32_t j = table.IndexOf(b);
    return j < 0 ? 0 : table.Downstream(i, j) ? 1 : 0;  // the walk only ever compares nodes of the array with b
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
