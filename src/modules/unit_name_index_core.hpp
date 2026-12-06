#pragma once

// unit_name_index: the parts that need no game (tests/test_unit_name_index.cpp).
//
// 0x2CE9D0 walks a country's unit list (head at +0xD18; a node holds the unit at +0x0 and the next node at +0x10)
// once per candidate name and stops at the first unit whose name (virtual +0x40, a std::string) has the
// candidate's size and bytes. Walk() is that walk; NameSet answers the same question from one read of the list;
// Checker tells, in verify, whether the set agreed with the walk the game's own code made.
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <string_view>
#include <unordered_map>

namespace sb::unit_name_index {

inline constexpr std::size_t kUnitList = 0xD18;  // country: the first node of its unit list
inline constexpr std::size_t kNextNode = 0x10;   // node: the next node

// A std::string as the game lays it out: the text (inline below 16 bytes of capacity, else a pointer), the size
// at +0x10, the capacity at +0x18.
inline std::string_view View(const unsigned char* s) {
    std::size_t size = 0, cap = 0;
    std::memcpy(&size, s + 0x10, sizeof size);
    std::memcpy(&cap, s + 0x18, sizeof cap);
    const char* text = nullptr;
    if (cap >= 16) {
        std::memcpy(&text, s, sizeof text);
    } else {
        text = reinterpret_cast<const char*>(s);
    }
    return {text, size};
}

inline void* Head(const unsigned char* country) {
    void* head = nullptr;
    std::memcpy(&head, country + kUnitList, sizeof head);
    return head;
}

inline void* NextNode(void* node) {
    void* next = nullptr;
    std::memcpy(&next, static_cast<unsigned char*>(node) + kNextNode, sizeof next);
    return next;
}

inline void* UnitOf(void* node) {
    void* unit = nullptr;
    std::memcpy(&unit, node, sizeof unit);
    return unit;
}

struct WalkAnswer {
    void* node = nullptr;                // the first node whose unit has the candidate's name, or nullptr
    const unsigned char* name = nullptr;  // the name the walk read last (the game's registers point at it)
    bool empty = true;                    // the list has no node
    std::size_t read = 0;                 // names read
};

// The game's walk. NameOf(unit) returns the unit's name string (the game's virtual +0x40).
template <class NameOf> WalkAnswer Walk(void* head, std::string_view candidate, NameOf&& name_of) {
    WalkAnswer a;
    for (void* node = head; node != nullptr; node = NextNode(node)) {
        a.empty = false;
        a.name = name_of(UnitOf(node));
        ++a.read;
        if (View(a.name) == candidate) {
            a.node = node;
            break;
        }
    }
    return a;
}

// A key of the set: a view of a unit's own name string and the text's hash, taken while the view was valid.
// The table never reads the text to place a key again: MSVC's clear() of a small table with many buckets erases
// node by node and hashes every key to find its bucket, and a set left from an earlier call holds views of units
// that may since be gone or renamed. Hashing their text there broke the buckets (an access violation inside the
// table on the next call, Russia 1719).
struct Key {
    std::string_view text;
    std::size_t hash;
};
struct KeyHash {
    std::size_t operator()(const Key& k) const noexcept { return k.hash; }
};
struct KeyEqual {
    bool operator()(const Key& a, const Key& b) const noexcept { return a.hash == b.hash && a.text == b.text; }
};
inline Key MakeKey(std::string_view text) noexcept { return {text, std::hash<std::string_view>{}(text)}; }

// The names of one unit list: name -> the first node holding it, which is the node the game's walk stops at.
// The keys are views of the units' own name strings, valid while the units are (one call of 0x2CE9D0); the owner
// resets the set before the call ends.
class NameSet {
public:
    // Reads the whole list. false: out of memory, and the set is unbuilt.
    template <class NameOf> bool Build(void* head, NameOf&& name_of) noexcept {
        try {
            names_.clear();
            if (hint_ != 0) names_.reserve(hint_);
            std::size_t n = 0;
            for (void* node = head; node != nullptr; node = NextNode(node)) {
                names_.try_emplace(MakeKey(View(name_of(UnitOf(node)))), node);  // keeps the first node of a name
                ++n;
            }
            read_ = n;
            if (n > hint_) hint_ = n;
            built_ = true;
            return true;
        } catch (...) {
            Reset();
            return false;
        }
    }

    void Reset() noexcept {
        names_.clear();
        built_ = false;
        read_ = 0;
    }

    bool built() const noexcept { return built_; }
    bool empty() const noexcept { return names_.empty(); }
    std::size_t read() const noexcept { return read_; }  // names read by the last Build

    // The node the game's walk stops at for this candidate, or nullptr.
    void* Find(std::string_view candidate) const noexcept {
        const auto it = names_.find(MakeKey(candidate));
        return it == names_.end() ? nullptr : it->second;
    }

private:
    std::unordered_map<Key, void*, KeyHash, KeyEqual> names_;
    std::size_t hint_ = 0;  // the largest list read on this thread: reserve() before the next build
    std::size_t read_ = 0;
    bool built_ = false;
};

// Which answer a walk of a call takes in "on": the first walk of a call is the plain walk (a call that takes a
// list name at once reads no more names than the game), and from the second on the set, built once per call.
inline bool UseSet(std::int64_t walks_before) { return walks_before >= 1; }

// Verify against the game's own walk: at a walk's start the module records whether the set finds the candidate;
// what the game's code does next tells what its walk found. After a found walk, 0x2CE9D0 goes on to another
// candidate, so the next event is another walk; after a walk that found nothing it returns with the candidate.
// One case says nothing: a numbered candidate equal to the key string, where the game returns either way.
class Checker {
public:
    // A walk starts. Resolves the pending walk (the game found its candidate, since another walk follows) and
    // records this one. Returns 1 for a mismatch of the walk it resolved, else 0.
    int WalkStarts(bool set_found, bool decidable) noexcept {
        const int mismatch = Resolve(true);
        pending_ = decidable;
        expect_ = set_found;
        return mismatch;
    }

    // 0x2CE9D0 returns: the pending walk found nothing.
    int Returns() noexcept { return Resolve(false); }

    std::int64_t checked() const noexcept { return checked_; }

private:
    int Resolve(bool game_found) noexcept {
        if (!pending_) return 0;
        pending_ = false;
        ++checked_;
        return expect_ != game_found ? 1 : 0;
    }

    bool pending_ = false;
    bool expect_ = false;
    std::int64_t checked_ = 0;
};

}  // namespace sb::unit_name_index
