// reform_attr_filter: the id-set lookup of reform_attr_core.hpp against a model of the game's set (an MSVC
// unordered_set<int>: one list, a bucket's nodes adjacent, a bucket vector of first/last pointers), and the FNV-1a
// hash against known values.
#include "../src/modules/reform_attr_core.hpp"

#include <cassert>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <map>
#include <random>
#include <set>
#include <vector>

namespace {

struct Node {
    Node* next;
    Node* prev;
    std::int32_t id;  // at +0x10
};
static_assert(offsetof(Node, id) == 0x10);

// One object with set A at the declared offsets (set B empty), built from `ids`.
struct Object {
    std::vector<unsigned char> bytes = std::vector<unsigned char>(0x600, 0);
    Node head{};
    std::vector<Node> nodes;
    std::vector<Node*> buckets;

    Object(const std::set<std::int32_t>& ids, std::uint64_t mask, Node* headB, std::vector<Node*>* bucketsB) {
        const sb::ra::Layout l;
        std::map<std::uint64_t, std::vector<std::int32_t>> byBucket;
        for (std::int32_t id : ids) byBucket[sb::ra::Hash(id) & mask].push_back(id);
        nodes.resize(ids.size());
        buckets.assign(2 * (mask + 1), &head);
        std::size_t k = 0;
        Node* last = &head;
        for (auto& [b, list] : byBucket) {
            for (std::size_t j = 0; j < list.size(); ++j) {
                Node& n = nodes[k++];
                n.id = list[j];
                n.prev = last;
                last->next = &n;
                last = &n;
                if (j == 0) buckets[2 * b] = &n;
                buckets[2 * b + 1] = &n;
            }
        }
        last->next = &head;
        head.prev = last;
        Put(l.a.head, &head);
        Put(l.a.mask, mask);
        Put(l.a.buckets, buckets.data());
        Put(l.b.head, headB);
        Put(l.b.mask, std::uint64_t{0});
        Put(l.b.buckets, bucketsB->data());
    }
    template <class T> void Put(std::size_t at, T v) { std::memcpy(bytes.data() + at, &v, sizeof(T)); }
};

}  // namespace

int main() {
    // FNV-1a 64 over the four little-endian bytes of the id.
    std::uint64_t h = 0xCBF29CE484222325ull;
    for (unsigned char c : {0x01, 0x00, 0x00, 0x00}) h = (h ^ c) * 0x100000001B3ull;
    assert(sb::ra::Hash(1) == h);

    Node emptyHead{};
    emptyHead.next = emptyHead.prev = &emptyHead;
    std::vector<Node*> emptyBuckets(2, &emptyHead);
    std::mt19937 rng(7);
    long long checks = 0;
    for (int round = 0; round < 400; ++round) {
        const std::uint64_t mask = (1ull << (rng() % 7)) - 1;
        std::set<std::int32_t> ids;
        const int n = static_cast<int>(rng() % 40);
        while (static_cast<int>(ids.size()) < n) ids.insert(static_cast<std::int32_t>(rng() % 600) - 50);
        Object o(ids, mask, &emptyHead, &emptyBuckets);
        const sb::ra::Layout l;
        for (std::int32_t id = -60; id < 560; ++id) {
            const bool want = ids.contains(id);
            assert(sb::ra::Contains(o.bytes.data(), l.a, id) == want);
            assert(!sb::ra::Contains(o.bytes.data(), l.b, id));
            assert(sb::ra::InEither(o.bytes.data(), l, id) == want);
            ++checks;
        }
    }
    std::printf("reform_attr ok (%lld lookups)\n", checks);
}
