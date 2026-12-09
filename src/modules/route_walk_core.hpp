#pragma once
// route_walk: the route walk of the fort zone-of-control test 0xD45250 without its copy of the route.
//
// When its fourth argument is set, 0xD45250 copies the army's route (a list of province ids at army + 0x100) with
// 0xD45346 -> 0x1BEBA0, puts the army's locked location (army + 0xE8, its id at + 0x20) in front of the copy when
// the army's virtual + 0x118 says so and the copy does not already start with it, walks the copy from its last
// node to its first, and frees every node. The walk keeps, from the starting values army + 0xF0 and army + 0xF8:
//   - "previous": the first province of the walk that is not the move's source (its third argument);
//   - "blocked": the first land province of the walk for which 0xA275D0(province, country) is null, where the walk
//     stops.
// The copy is only read, and it holds the route's ids in the route's order. Walking the route itself backwards and
// visiting the locked location last visits the same ids in the same order and calls the same functions with the
// same arguments, without the heap: Walk below does that, on the ids read from the route by its next links (the
// links the copy is made from).
#include <cstddef>
#include <cstdint>

namespace sb::route_walk {

// The route's layout (a list of ints): head at + 0, a node's id at + 0, its next node at + 0x10.
constexpr std::size_t kListHead = 0x0;
constexpr std::size_t kNodeId = 0x0;
constexpr std::size_t kNodeNext = 0x10;

// Routes longer than this are left to the game (the copy has no limit).
constexpr int kMaxIds = 512;

// The game's walk state: the two results and whether "previous" was found.
struct Result {
    std::uintptr_t previous = 0;  // r13
    std::uintptr_t blocked = 0;   // r12
    bool walked = false;          // at least one id visited (the game then stores the province table in a slot)
};

// Reads the route's ids into ids (head first). False when it has more than kMaxIds nodes.
template <class ReadPtr, class ReadId>
bool ReadRoute(std::uintptr_t list, ReadPtr readPtr, ReadId readId, std::int32_t* ids, int& count) noexcept {
    count = 0;
    for (std::uintptr_t node = readPtr(list + kListHead); node != 0; node = readPtr(node + kNodeNext)) {
        if (count == kMaxIds) return false;
        ids[count++] = readId(node + kNodeId);
    }
    return true;
}

// Whether the locked location goes in front of the copy: the game prepends it when the copy is empty or its first
// id differs (0xD4536A..0xD4537E).
inline bool Prepends(const std::int32_t* ids, int count, std::int32_t locked) noexcept {
    return count == 0 || ids[0] != locked;
}

// The walk of 0xD453F0..0xD45447 over ids[count - 1] .. ids[0], then the locked location when prepend is set.
// province(id) gives the province's address, isLand(p) its land test, fortFree(p) whether 0xA275D0(p, country) is
// null (called for land provinces only, in the walk's order, until the first true).
template <class Province, class IsLand, class FortFree>
Result Walk(const std::int32_t* ids, int count, bool prepend, std::int32_t locked, std::uintptr_t source,
            std::uintptr_t previous, std::uintptr_t blocked, Province province, IsLand isLand,
            FortFree fortFree) {
    Result r;
    r.previous = previous;
    r.blocked = blocked;
    bool found = false;
    const auto visit = [&](std::int32_t id) {
        r.walked = true;
        const std::uintptr_t p = province(id);
        if (!found && p != source) {
            r.previous = p;
            found = true;
        }
        if (isLand(p) && fortFree(p)) {
            r.blocked = p;
            return true;
        }
        return false;
    };
    for (int i = count - 1; i >= 0; --i) {
        if (visit(ids[i])) return r;
    }
    if (prepend) visit(locked);
    return r;
}

}  // namespace sb::route_walk
