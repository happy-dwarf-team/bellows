// ets_lookup: the root probe against a model of the whole table lookup (tbb's ets_base::table_lookup as the game
// runs it: probe every array from the root, copy an id found in an older array into the root, create and insert
// when missing, grow the root past half full), on tables built by that model from many threads, with clears and
// reused ids. That the game's own function answers the same is a lab test (the emulator corpus and "verify").
#include "modules/ets_lookup_core.hpp"

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <random>
#include <vector>

namespace {

struct Slot {
    std::uint32_t key;
    std::uint32_t pad;
    void* value;
};
struct Array {
    Array* next;
    std::uint64_t lg;
    Slot slots[1];
};
struct Ets {
    void* vtable;
    Array* root;
    std::uint64_t count;
};
static_assert(offsetof(Ets, root) == sb::ets::kRoot);
static_assert(offsetof(Array, lg) == sb::ets::kLg && offsetof(Array, slots) == sb::ets::kSlots);
static_assert(sizeof(Slot) == sb::ets::kSlotSize && offsetof(Slot, value) == sb::ets::kSlotValue);

std::vector<void*> g_blocks;

std::uint64_t Hash(std::uint32_t tid, std::uint64_t lg) { return (std::uint64_t{tid} * sb::ets::kHashMultiplier) >> ((64 - lg) & 63); }

Array* NewArray(std::uint64_t lg) {
    const std::size_t n = sizeof(Array) - sizeof(Slot) + sizeof(Slot) * (std::size_t{1} << lg);
    auto* a = static_cast<Array*>(std::calloc(1, n));
    a->lg = lg;
    g_blocks.push_back(a);
    return a;
}

void Insert(Array* a, std::uint32_t tid, void* value) {
    const std::uint64_t mask = (std::uint64_t{1} << a->lg) - 1;
    for (std::uint64_t h = Hash(tid, a->lg);; h = (h + 1) & mask) {
        if (a->slots[h].key == 0) {
            a->slots[h] = {tid, 0, value};
            return;
        }
    }
}

// The game's lookup (0xDF320), single-threaded.
void* GameLookup(Ets* ets, std::uint32_t tid, bool* exists) {
    for (Array* a = ets->root; a != nullptr; a = a->next) {
        const std::uint64_t mask = (std::uint64_t{1} << a->lg) - 1;
        for (std::uint64_t h = Hash(tid, a->lg);; h = (h + 1) & mask) {
            const Slot& s = a->slots[h];
            if (s.key == 0) break;
            if (s.key == tid) {
                *exists = true;
                if (a != ets->root) Insert(ets->root, tid, s.value);
                return s.value;
            }
        }
    }
    *exists = false;
    void* element = std::calloc(1, 64);
    g_blocks.push_back(element);
    const std::uint64_t count = ++ets->count;
    Array* root = ets->root;
    if (root == nullptr || count > (std::uint64_t{1} << root->lg) / 2) {
        std::uint64_t lg = root != nullptr ? root->lg : 2;
        while (count > (std::uint64_t{1} << (lg - 1))) ++lg;
        Array* a = NewArray(lg);
        a->next = root;
        ets->root = a;
    }
    Insert(ets->root, tid, element);
    return element;
}

}  // namespace

int main() {
    std::mt19937_64 rng(7);
    std::uint64_t hits = 0, calls = 0;
    for (int sequence = 0; sequence < 300; ++sequence) {
        Ets ets{};
        void* none = nullptr;
        assert(!sb::ets::RootHit(&ets, 1234, &none));   // no root yet
        std::vector<std::uint32_t> threads(1 + rng() % 80);
        for (auto& t : threads) t = static_cast<std::uint32_t>(rng() % 2 ? 4 * (1 + rng() % 0xFFFF) : 1 + rng() % 0xFFFFFFFEu);
        for (int i = 0; i < 600; ++i) {
            if (rng() % 100 == 0) ets = Ets{};   // clear (the arrays stay allocated here; they are not reused)
            if (rng() % 60 == 0) threads[rng() % threads.size()] = threads[rng() % threads.size()];   // a reused id
            const std::uint32_t tid = threads[rng() % threads.size()];
            void* ours = nullptr;
            const bool hit = sb::ets::RootHit(&ets, tid, &ours);
            // A hit is exactly the game's first case: the id in the root.
            bool inRoot = false;
            if (ets.root != nullptr) {
                Array* a = ets.root;
                const std::uint64_t mask = (std::uint64_t{1} << a->lg) - 1;
                for (std::uint64_t h = Hash(tid, a->lg); a->slots[h].key != 0; h = (h + 1) & mask) {
                    if (a->slots[h].key == tid) inRoot = true;
                }
            }
            assert(hit == inRoot);
            bool exists = false;
            void* game = GameLookup(&ets, tid, &exists);
            ++calls;
            if (hit) {
                ++hits;
                assert(game == ours && exists);
            }
        }
    }
    // The root changed under the probe: no answer.
    {
        Ets ets{};
        bool exists = false;
        GameLookup(&ets, 77, &exists);
        void* v = nullptr;
        assert(sb::ets::RootHit(&ets, 77, &v));
        Array* bigger = NewArray(ets.root->lg + 1);
        bigger->next = ets.root;
        ets.root = bigger;
        assert(!sb::ets::RootHit(&ets, 77, &v));   // only in the older array: the game's function copies it up
        GameLookup(&ets, 77, &exists);
        assert(exists && sb::ets::RootHit(&ets, 77, &v));
    }
    for (void* b : g_blocks) std::free(b);
    assert(hits > calls / 2);
    std::printf("ets_lookup ok (%llu calls, %llu root hits)\n", static_cast<unsigned long long>(calls),
                static_cast<unsigned long long>(hits));
    return 0;
}
