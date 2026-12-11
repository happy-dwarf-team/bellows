#pragma once

// variable_index: the parts of the index that need no game code (see variable_index.cpp).
//
// A province's script variables live in an MSVC std::unordered_map of string -> fixed-point inside the province.
// The game finds a name by its own byte-wise hash and a walk of the hash's bucket (0x1FD1A0), which compares sizes
// and bytes; the node it finds holds the value at +0x30. The index answers the same question - which node of this
// province's map has this name - from two tables of its own:
//
//   Names:  the caller's hash and the name's bytes -> a small id (1, 2, ... in the order names are first seen, so
//           the names one script block uses get neighbouring ids). Our own copy of every name.
//   Owners: per province, an open-addressed table id -> node whose first slot is id & mask, so neighbouring ids sit
//           in the same cache lines.
//
// It never stores a value and never remembers that a name is absent: the value stays in the game's node, and an
// insert can only add nodes. A node stays where it is until the game clears the map (the map type has no erase,
// and an insert or a rehash relinks the node list without moving or freeing a node), so a province's table is
// dropped when the game clears that province's map.

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>

namespace sb::vi {

inline constexpr std::size_t kStringSize = 0x10;      // MSVC std::string: size
inline constexpr std::size_t kStringCapacity = 0x18;  // capacity; >= 16 means the bytes are on the heap

struct Name {
    const char* data = nullptr;
    std::size_t size = 0;
};

// The bytes of an MSVC std::string (SSO below 16 bytes of capacity), as the game's lookup compares them.
inline Name ReadName(const void* string) noexcept {
    const auto* s = static_cast<const unsigned char*>(string);
    std::size_t size, capacity;
    std::memcpy(&size, s + kStringSize, sizeof size);
    std::memcpy(&capacity, s + kStringCapacity, sizeof capacity);
    const char* data;
    if (capacity >= 16)
        std::memcpy(&data, s, sizeof data);
    else
        data = reinterpret_cast<const char*>(s);
    return {data, size};
}

// The game's hash of a name: from 0x811C9DC5, for each byte up to the first NUL, multiply by 0x1000193 and then xor
// the sign-extended byte. Every caller of the walk computes it inline and passes it along; the index takes the
// caller's value and compares the whole name, so two names that hash alike stay apart.
inline std::uint32_t GameHash(const char* bytes) noexcept {
    std::uint32_t h = 0x811C9DC5u;
    for (const char* p = bytes; *p != 0; ++p) h = (h * 0x1000193u) ^ static_cast<std::uint32_t>(static_cast<std::int32_t>(*p));
    return h;
}

// Names -> ids 1..kMaxIds (0 = none).
class Names {
public:
    static constexpr std::uint32_t kMaxIds = 0xFFFF;      // an id fits the 16 top bits of an owner slot
    static constexpr std::size_t kMaxName = 1u << 16;     // longer names are left to the game

    // The id of the name, or 0 when it was never added.
    std::uint32_t Find(std::uint32_t hash, Name n) const noexcept {
        if (slots_.empty()) return 0;
        const std::size_t mask = slots_.size() - 1;
        for (std::size_t i = Start(hash, mask);; i = (i + 1) & mask) {
            const Slot& s = slots_[i];
            if (s.id == 0) return 0;
            if (Same(s, hash, n)) return s.id;
        }
    }

    // The id of the name, adding it when new; 0 when the table is full or the name too long.
    std::uint32_t Get(std::uint32_t hash, Name n) {
        if (const std::uint32_t id = Find(hash, n)) return id;
        if (n.size > kMaxName || count_ >= kMaxIds) return 0;
        if (slots_.empty()) slots_.assign(4096, Slot{});
        if ((count_ + 1) * 2 > slots_.size()) Grow();
        const std::size_t mask = slots_.size() - 1;
        std::size_t i = Start(hash, mask);
        while (slots_[i].id != 0) i = (i + 1) & mask;
        Slot& s = slots_[i];
        s.hash = hash;
        s.size = static_cast<std::uint32_t>(n.size);
        s.offset = static_cast<std::uint32_t>(bytes_.size());
        std::memset(s.prefix, 0, sizeof s.prefix);
        std::memcpy(s.prefix, n.data, n.size < kPrefix ? n.size : kPrefix);
        bytes_.insert(bytes_.end(), n.data, n.data + n.size);
        s.id = static_cast<std::uint32_t>(++count_);
        return s.id;
    }

    std::size_t Count() const noexcept { return count_; }
    void Clear() noexcept {
        std::vector<Slot>().swap(slots_);
        std::vector<char>().swap(bytes_);
        count_ = 0;
    }

private:
    static constexpr std::size_t kPrefix = 16;
    struct Slot {
        std::uint32_t hash = 0;
        std::uint32_t id = 0;
        std::uint32_t size = 0;
        std::uint32_t offset = 0;  // of our copy in bytes_
        char prefix[kPrefix] = {};
    };
    static_assert(sizeof(Slot) == 32);

    static std::size_t Start(std::uint32_t hash, std::size_t mask) noexcept {
        return static_cast<std::size_t>((hash * 0x9E3779B1u) >> 8) & mask;
    }
    bool Same(const Slot& s, std::uint32_t hash, Name n) const noexcept {
        if (s.hash != hash || s.size != n.size) return false;
        if (n.size <= kPrefix) return std::memcmp(s.prefix, n.data, n.size) == 0;
        return std::memcmp(s.prefix, n.data, kPrefix) == 0 &&
               std::memcmp(bytes_.data() + s.offset + kPrefix, n.data + kPrefix, n.size - kPrefix) == 0;
    }
    void Grow() {
        std::vector<Slot> old;
        old.swap(slots_);
        slots_.assign(old.size() * 2, Slot{});
        const std::size_t mask = slots_.size() - 1;
        for (const Slot& s : old) {
            if (s.id == 0) continue;
            std::size_t i = Start(s.hash, mask);
            while (slots_[i].id != 0) i = (i + 1) & mask;
            slots_[i] = s;
        }
    }

    std::vector<Slot> slots_;
    std::vector<char> bytes_;
    std::size_t count_ = 0;
};

// One owner's ids -> nodes. A slot is id << 48 | node (user-mode addresses fit 47 bits); 0 is empty.
class OwnerTable {
public:
    static constexpr std::uint64_t kNodeMask = (std::uint64_t{1} << 48) - 1;

    void* Find(std::uint32_t id) const noexcept {
        if (slots_ == nullptr) return nullptr;
        for (std::uint32_t i = id & mask_;; i = (i + 1) & mask_) {
            const std::uint64_t e = slots_[i];
            if ((e >> 48) == id) return reinterpret_cast<void*>(e & kNodeMask);
            if (e == 0) return nullptr;
        }
    }

    // Remembers the node of `id` (a node the game's walk found). False when the node does not fit a slot.
    bool Put(std::uint32_t id, void* node) {
        const auto address = reinterpret_cast<std::uint64_t>(node);
        if (id == 0 || id > 0xFFFF || address == 0 || address > kNodeMask) return false;
        if ((count_ + 1) * 2 > Capacity()) Grow();
        for (std::uint32_t i = id & mask_;; i = (i + 1) & mask_) {
            std::uint64_t& e = slots_[i];
            if (e == 0 || (e >> 48) == id) {
                if (e == 0) ++count_;
                e = (std::uint64_t{id} << 48) | address;
                return true;
            }
        }
    }

    void Clear() noexcept {
        slots_.reset();
        mask_ = 0;
        count_ = 0;
    }
    std::size_t Count() const noexcept { return count_; }
    std::size_t Capacity() const noexcept { return slots_ ? std::size_t{mask_} + 1 : 0; }

private:
    void Grow() {
        const std::size_t capacity = Capacity() == 0 ? 16 : Capacity() * 2;
        std::unique_ptr<std::uint64_t[]> old = std::move(slots_);
        const std::size_t oldCapacity = old ? std::size_t{mask_} + 1 : 0;
        slots_.reset(new std::uint64_t[capacity]());
        mask_ = static_cast<std::uint32_t>(capacity - 1);
        for (std::size_t j = 0; j < oldCapacity; ++j) {
            const std::uint64_t e = old[j];
            if (e == 0) continue;
            std::uint32_t i = static_cast<std::uint32_t>(e >> 48) & mask_;
            while (slots_[i] != 0) i = (i + 1) & mask_;
            slots_[i] = e;
        }
    }

    std::unique_ptr<std::uint64_t[]> slots_;
    std::uint32_t mask_ = 0;
    std::uint32_t count_ = 0;
};

// The index over every province: names, then a table per province. Main thread only.
class Index {
public:
    // Bound on remembered nodes over all provinces (8 bytes each, at most twice that in slots).
    static constexpr std::size_t kMaxEntries = std::size_t{1} << 24;

    void Resize(std::size_t owners) {
        DropAll();
        owners_.clear();
        owners_.resize(owners);
    }
    std::size_t Owners() const noexcept { return owners_.size(); }

    void* Find(std::size_t owner, std::uint32_t id) const noexcept { return owners_[owner].Find(id); }

    bool Put(std::size_t owner, std::uint32_t id, void* node) {
        if (entries_ >= kMaxEntries) {
            ++full_;
            return false;
        }
        OwnerTable& t = owners_[owner];
        const std::size_t before = t.Count();
        if (!t.Put(id, node)) return false;
        entries_ += t.Count() - before;
        return true;
    }

    // The game cleared this owner's map: its nodes are gone. True when the table had any.
    bool Drop(std::size_t owner) noexcept {
        OwnerTable& t = owners_[owner];
        if (t.Count() == 0) return false;
        entries_ -= t.Count();
        t.Clear();
        return true;
    }
    void DropAll() noexcept {
        for (OwnerTable& t : owners_) t.Clear();
        entries_ = 0;
    }

    Names& names() noexcept { return names_; }
    std::size_t Entries() const noexcept { return entries_; }
    std::uint64_t Full() const noexcept { return full_; }

private:
    Names names_;
    std::vector<OwnerTable> owners_;
    std::size_t entries_ = 0;
    std::uint64_t full_ = 0;
};

// Which province's variables map `map` is: the provinces are one array of `provinceSize`-byte objects from `begin`
// to `end`, each with its map `mapOffset` bytes in. -1 for any other address.
inline std::int64_t ProvinceOf(std::uintptr_t map, std::uintptr_t begin, std::uintptr_t end, std::size_t provinceSize,
                               std::size_t mapOffset) noexcept {
    const std::uintptr_t first = begin + mapOffset;
    if (begin == 0 || map < first || end <= begin) return -1;
    const std::uintptr_t d = map - first;
    if (d >= end - begin) return -1;
    const std::uintptr_t index = d / provinceSize;
    if (index * provinceSize != d) return -1;
    return static_cast<std::int64_t>(index);
}

}  // namespace sb::vi
