// route_walk_core.hpp against the block 0xD4533A..0xD45482 written out step by step: the route copied node by node
// by its next links into a new list (0x1BEBA0), the locked location put in front (0xD45380..0xD453C1), the copy
// walked from its tail by its previous links (0xD453F0..0xD45447), with the calls recorded. Random routes at the
// game's node layout, random land flags and fort answers, sources inside and outside the route.
#include "../src/modules/route_walk_core.hpp"

#include <cassert>
#include <cstdio>
#include <cstring>
#include <random>
#include <vector>

using namespace sb::route_walk;

namespace {

// A node at the game's layout: id + 0, previous + 8, next + 0x10, a flag byte + 0x18.
struct Node {
    std::int32_t id;
    std::int32_t pad;
    Node* prev;
    Node* next;
    std::uint8_t flag;
};
static_assert(offsetof(Node, next) == kNodeNext);
static_assert(offsetof(Node, id) == kNodeId);

struct List {
    Node* head = nullptr;
    Node* tail = nullptr;
    std::int32_t count = 0;
};
static_assert(offsetof(List, head) == kListHead);

void Append(List& l, std::int32_t id) {
    auto* n = new Node{id, 0, l.tail, nullptr, 0};
    if (l.count++ == 0) {
        l.head = n;
    } else {
        l.tail->next = n;
    }
    l.tail = n;
}

void Free(List& l) {
    for (Node* n = l.head; n != nullptr;) {
        Node* next = n->next;
        delete n;
        n = next;
    }
    l = List{};
}

constexpr std::uintptr_t kTable = 0x100000, kStride = 0x2E10;

struct World {
    std::vector<bool> land;
    std::vector<bool> fortFree;
    std::uintptr_t Province(std::int32_t id) const { return kTable + static_cast<std::uintptr_t>(id) * kStride; }
    std::int32_t Id(std::uintptr_t p) const { return static_cast<std::int32_t>((p - kTable) / kStride); }
};

struct Calls {
    std::vector<std::int32_t> land, fort;
};

// The game's block: copy, prepend, walk from the tail, free.
Result GameBlock(const List& route, bool hasLocked, bool lockedCheck, std::int32_t locked, std::uintptr_t source,
                 std::uintptr_t previous, std::uintptr_t blocked, const World& w, Calls& calls) {
    List copy;
    for (Node* n = route.head; n != nullptr; n = n->next) Append(copy, n->id);
    if (hasLocked && lockedCheck && (copy.count == 0 || copy.head->id != locked)) {
        auto* n = new Node{locked, 0, nullptr, copy.head, 0};
        if (copy.count++ != 0) {
            copy.head->prev = n;
        } else {
            copy.tail = n;
        }
        copy.head = n;
    }
    Result r;
    r.previous = previous;
    r.blocked = blocked;
    bool found = false;
    for (Node* n = copy.tail; n != nullptr; n = n->prev) {
        r.walked = true;
        const std::uintptr_t p = w.Province(n->id);
        if (!found && p != source) {
            r.previous = p;
            found = true;
        }
        calls.land.push_back(n->id);
        if (w.land[static_cast<std::size_t>(n->id)]) {
            calls.fort.push_back(n->id);
            if (w.fortFree[static_cast<std::size_t>(n->id)]) {
                r.blocked = p;
                break;
            }
        }
    }
    Free(copy);
    return r;
}

Result Hook(const List& route, bool hasLocked, bool lockedCheck, std::int32_t locked, std::uintptr_t source,
            std::uintptr_t previous, std::uintptr_t blocked, const World& w, Calls& calls, bool& refused) {
    std::int32_t ids[kMaxIds];
    int count = 0;
    refused = !ReadRoute(
        reinterpret_cast<std::uintptr_t>(&route),
        [](std::uintptr_t at) {
            std::uintptr_t v;
            std::memcpy(&v, reinterpret_cast<const void*>(at), sizeof v);
            return v;
        },
        [](std::uintptr_t at) {
            std::int32_t v;
            std::memcpy(&v, reinterpret_cast<const void*>(at), sizeof v);
            return v;
        },
        ids, count);
    if (refused) return {};
    const bool prepend = hasLocked && lockedCheck && Prepends(ids, count, locked);
    return Walk(
        ids, count, prepend, locked, source, previous, blocked, [&](std::int32_t id) { return w.Province(id); },
        [&](std::uintptr_t p) {
            calls.land.push_back(w.Id(p));
            return static_cast<bool>(w.land[static_cast<std::size_t>(w.Id(p))]);
        },
        [&](std::uintptr_t p) {
            calls.fort.push_back(w.Id(p));
            return static_cast<bool>(w.fortFree[static_cast<std::size_t>(w.Id(p))]);
        });
}

void TestRandom() {
    std::mt19937 rng(20261209);
    constexpr int kProvinces = 40;
    int cases = 0, prepended = 0, blockedFound = 0;
    for (int round = 0; round < 200000; ++round) {
        World w;
        const int landShare = static_cast<int>(rng() % 101);
        const int freeShare = static_cast<int>(rng() % 101);
        for (int i = 0; i < kProvinces; ++i) {
            w.land.push_back(static_cast<int>(rng() % 100) < landShare);
            w.fortFree.push_back(static_cast<int>(rng() % 100) < freeShare);
        }
        List route;
        const int length = static_cast<int>(rng() % 12);
        for (int i = 0; i < length; ++i) Append(route, static_cast<std::int32_t>(rng() % kProvinces));
        const bool hasLocked = rng() % 4 != 0;
        const bool lockedCheck = rng() % 3 != 0;
        // The locked location is often the route's first province, as for an army that has not left it.
        const std::int32_t locked =
            length > 0 && rng() % 2 == 0 ? route.head->id : static_cast<std::int32_t>(rng() % kProvinces);
        const std::uintptr_t source = rng() % 2 == 0 && length > 0 ? w.Province(route.tail->id)
                                                                    : w.Province(static_cast<std::int32_t>(rng() % kProvinces));
        const std::uintptr_t previous = rng() % 2 == 0 ? 0 : 0x5000;
        const std::uintptr_t blocked = rng() % 2 == 0 ? 0 : 0x6000;
        Calls game, hook;
        const Result g = GameBlock(route, hasLocked, lockedCheck, locked, source, previous, blocked, w, game);
        bool refused = false;
        const Result h = Hook(route, hasLocked, lockedCheck, locked, source, previous, blocked, w, hook, refused);
        assert(!refused);
        assert(g.previous == h.previous);
        assert(g.blocked == h.blocked);
        assert(g.walked == h.walked);
        assert(game.land == hook.land);
        assert(game.fort == hook.fort);
        ++cases;
        if (hasLocked && lockedCheck && (length == 0 || route.head->id != locked)) ++prepended;
        if (g.blocked != blocked) ++blockedFound;
        Free(route);
    }
    assert(prepended > 10000 && blockedFound > 10000);
    std::printf("route_walk: %d random routes, %d with the locked location in front, %d blocked: same\n", cases,
                prepended, blockedFound);
}

void TestLimit() {
    List route;
    for (int i = 0; i <= kMaxIds; ++i) Append(route, i);
    World w;
    Calls calls;
    bool refused = false;
    (void)Hook(route, false, false, 0, 0, 0, 0, w, calls, refused);
    assert(refused);
    assert(calls.land.empty() && calls.fort.empty());
    Free(route);
}

}  // namespace

int main() {
    TestRandom();
    TestLimit();
    return 0;
}
