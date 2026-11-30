#pragma once

// variable_index: script variables found through an index, without the game (see variable_index.cpp).
//
// A province's and a country's script variables live in an MSVC std::unordered_map of string -> fixed-point
// (int32, x1000) inside a 0x50-byte object: the object's vtable at +0, the map at +0x10. The map keeps its nodes in
// a std::list: next +0, prev +8, the key (an MSVC std::string) at +0x10, the value at +0x30. The game looks a name up
// by a byte-wise hash of the name and a walk of the hash's bucket, which compares sizes and bytes.
//
// The index answers the same question - which node of this map has this name - from two small tables:
//
//   Names: the name's bytes -> a small id (an intern table with our own copy of every name), with a front cache by
//          the address of the game's string object, always checked against our copy of the bytes.
//   Maps:  per map, an open-addressed table id -> node pointer.
//
// It never stores a value: the value is read and written in the node, so the game's map stays the only store.
// A node pointer stays valid until the map is cleared (the game has no erase for this map, and inserting or
// rehashing relinks the list without freeing or moving a node), so a map's table is dropped when the game clears
// that map, and a name the map lacks is never remembered (an insert would make it stale).

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>

namespace sb::vi {

inline constexpr std::size_t kNodeKey = 0x10;
inline constexpr std::size_t kNodeValue = 0x30;
inline constexpr std::size_t kStringSize = 0x10;      // MSVC std::string: size
inline constexpr std::size_t kStringCapacity = 0x18;  // capacity; >= 16 means the bytes are on the heap

struct Name {
    const char* data = nullptr;
    std::size_t size = 0;
};

// The bytes of an MSVC std::string (SSO below 16 bytes of capacity), as the game's lookup reads them.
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

// The game's hash of a name (every caller computes it inline before the bucket walk): from 0x811C9DC5, for each
// byte up to the first NUL, multiply by 0x1000193 and then xor the sign-extended byte. The lookup itself compares
// the whole name, so a NUL inside a name only shortens the hash.
inline std::uint32_t GameHash(const char* bytes) noexcept {
    std::uint32_t h = 0x811C9DC5u;
    for (const char* p = bytes; *p != 0; ++p) h = (h * 0x1000193u) ^ static_cast<std::uint32_t>(static_cast<std::int32_t>(*p));
    return h;
}

inline Name NodeName(const void* node) noexcept { return ReadName(static_cast<const unsigned char*>(node) + kNodeKey); }

inline std::int32_t* NodeValue(void* node) noexcept {
    return reinterpret_cast<std::int32_t*>(static_cast<unsigned char*>(node) + kNodeValue);
}

inline bool SameName(Name a, Name b) noexcept { return a.size == b.size && (a.size == 0 || std::memcmp(a.data, b.data, a.size) == 0); }

// Our hash of a name's bytes: 8 bytes at a time, much shorter than the game's dependency chain of one multiply per
// byte. Any well-mixed hash works; the tables compare the bytes.
inline std::uint64_t FastHash(Name n) noexcept {
    std::uint64_t h = 0x9E3779B97F4A7C15ull ^ (n.size * 0xFF51AFD7ED558CCDull);
    std::size_t i = 0;
    for (; i + 8 <= n.size; i += 8) {
        std::uint64_t w;
        std::memcpy(&w, n.data + i, 8);
        h = (h ^ w) * 0xC4CEB9FE1A85EC53ull;
        h ^= h >> 29;
    }
    if (i < n.size) {
        std::uint64_t w = 0;
        std::memcpy(&w, n.data + i, n.size - i);
        h = (h ^ w) * 0xC4CEB9FE1A85EC53ull;
    }
    h ^= h >> 32;
    h *= 0xFF51AFD7ED558CCDull;
    return h ^ (h >> 29);
}

inline std::size_t PowerOfTwoAtLeast(std::size_t n) noexcept {
    std::size_t p = 16;
    while (p < n) p <<= 1;
    return p;
}

// Names -> ids 1, 2, ... (0 = none). Our own copy of every name, so a name is compared against hot memory.
class Names {
public:
    // The id of `n`, adding it when new; 0 if the table is full (kMaxNames) or the name is longer than kMaxName.
    static constexpr std::size_t kMaxNames = 1u << 20;
    static constexpr std::size_t kMaxName = 1u << 12;

    std::uint32_t Get(Name n) {
        if (n.size > kMaxName) return 0;
        if (slots_.empty()) slots_.assign(1024, Slot{});
        const std::uint64_t h = FastHash(n);
        const std::size_t mask = slots_.size() - 1;
        for (std::size_t i = h & mask;; i = (i + 1) & mask) {
            Slot& s = slots_[i];
            if (s.id == 0) {
                if (count_ >= kMaxNames) return 0;
                if ((count_ + 1) * 2 > slots_.size()) {
                    Grow();
                    return Get(n);
                }
                s.hash = h;
                s.offset = static_cast<std::uint32_t>(bytes_.size());
                s.size = static_cast<std::uint32_t>(n.size);
                s.id = static_cast<std::uint32_t>(++count_);
                bytes_.insert(bytes_.end(), n.data, n.data + n.size);
                offsets_.push_back({s.offset, s.size});
                return s.id;
            }
            if (s.hash == h && s.size == n.size && (n.size == 0 || std::memcmp(bytes_.data() + s.offset, n.data, n.size) == 0))
                return s.id;
        }
    }

    // Our copy of the name of `id` (valid until the next Get).
    Name Of(std::uint32_t id) const noexcept {
        const auto& o = offsets_[id - 1];
        return {bytes_.data() + o.first, o.second};
    }

    std::size_t Count() const noexcept { return count_; }

private:
    struct Slot {
        std::uint64_t hash = 0;
        std::uint32_t offset = 0, size = 0, id = 0;
    };
    void Grow() {
        std::vector<Slot> old;
        old.swap(slots_);
        slots_.assign(old.size() * 2, Slot{});
        const std::size_t mask = slots_.size() - 1;
        for (const Slot& s : old) {
            if (s.id == 0) continue;
            std::size_t i = s.hash & mask;
            while (slots_[i].id != 0) i = (i + 1) & mask;
            slots_[i] = s;
        }
    }
    std::vector<Slot> slots_;
    std::vector<char> bytes_;
    std::vector<std::pair<std::uint32_t, std::uint32_t>> offsets_;
    std::size_t count_ = 0;
};

// The id of the name in a game string object, through a direct-mapped cache by the object's address. An entry is
// used only when the object's bytes still equal our copy of the name, so a reused address costs a hash, never a
// wrong id.
class NameCache {
public:
    std::uint32_t Get(Names& names, const void* string) {
        const Name n = ReadName(string);
        const auto a = reinterpret_cast<std::uintptr_t>(string);
        Entry& e = entries_[((a >> 3) ^ (a >> 15)) & (kEntries - 1)];
        if (e.address == string && e.id != 0 && SameName(names.Of(e.id), n)) {
            ++hits_;
            return e.id;
        }
        const std::uint32_t id = names.Get(n);
        e.address = string;
        e.id = id;
        return id;
    }
    std::uint64_t Hits() const noexcept { return hits_; }

private:
    static constexpr std::size_t kEntries = 4096;
    struct Entry {
        const void* address = nullptr;
        std::uint32_t id = 0;
    };
    std::unique_ptr<Entry[]> owned_{new Entry[kEntries]};
    Entry* entries_ = owned_.get();
    std::uint64_t hits_ = 0;
};

// One map's ids -> nodes.
class MapTable {
public:
    void* Find(std::uint32_t id) const noexcept {
        if (slots_.empty()) return nullptr;
        const std::size_t mask = slots_.size() - 1;
        for (std::size_t i = Mix(id) & mask;; i = (i + 1) & mask) {
            const Slot& s = slots_[i];
            if (s.id == id) return s.node;
            if (s.id == 0) return nullptr;
        }
    }
    void Put(std::uint32_t id, void* node) {
        if ((count_ + 1) * 4 > slots_.size() * 3) Grow();
        const std::size_t mask = slots_.size() - 1;
        for (std::size_t i = Mix(id) & mask;; i = (i + 1) & mask) {
            Slot& s = slots_[i];
            if (s.id == id) {
                s.node = node;
                return;
            }
            if (s.id == 0) {
                s.id = id;
                s.node = node;
                ++count_;
                return;
            }
        }
    }
    void Clear() noexcept {
        std::vector<Slot>().swap(slots_);
        count_ = 0;
    }
    std::size_t Count() const noexcept { return count_; }

private:
    struct Slot {
        std::uint32_t id = 0;
        void* node = nullptr;
    };
    static std::size_t Mix(std::uint32_t id) noexcept { return static_cast<std::size_t>(id * 0x9E3779B1u); }
    void Grow() {
        std::vector<Slot> old;
        old.swap(slots_);
        slots_.assign(old.empty() ? 16 : old.size() * 2, Slot{});
        count_ = 0;
        for (const Slot& s : old)
            if (s.id != 0) Put(s.id, s.node);
    }
    std::vector<Slot> slots_;
    std::size_t count_ = 0;
};

// Map address -> its MapTable. Bounded: past kMaxMaps tables everything is dropped (heap temporaries of the game
// come and go at new addresses).
class Maps {
public:
    static constexpr std::size_t kMaxMaps = 1u << 16;

    // The table of `map`, created when `create`; null when absent (or when creating fails the bound and drops all).
    MapTable* Get(const void* map, bool create) {
        if (slots_.empty()) {
            if (!create) return nullptr;
            slots_.resize(1024);
        }
        const std::size_t mask = slots_.size() - 1;
        for (std::size_t i = Mix(map) & mask;; i = (i + 1) & mask) {
            Slot& s = slots_[i];
            if (s.map == map) return s.table.get();
            if (s.map == nullptr) {
                if (!create) return nullptr;
                if (count_ >= kMaxMaps) {
                    Clear();
                    ++overflows_;
                    return Get(map, true);
                }
                if ((count_ + 1) * 2 > slots_.size()) {
                    Grow();
                    return Get(map, true);
                }
                s.map = map;
                s.table = std::make_unique<MapTable>();
                ++count_;
                return s.table.get();
            }
        }
    }
    // The game cleared `map`: its nodes are gone. True when it had a table.
    bool Drop(const void* map) noexcept {
        MapTable* t = Get(map, false);
        if (t == nullptr) return false;
        t->Clear();
        return true;
    }
    void Clear() noexcept {
        std::vector<Slot>().swap(slots_);
        count_ = 0;
    }
    std::size_t Count() const noexcept { return count_; }
    std::uint64_t Overflows() const noexcept { return overflows_; }

private:
    struct Slot {
        const void* map = nullptr;
        std::unique_ptr<MapTable> table;
    };
    static std::size_t Mix(const void* p) noexcept {
        const auto a = reinterpret_cast<std::uintptr_t>(p);
        return static_cast<std::size_t>((a >> 4) * 0x9E3779B97F4A7C15ull >> 20);
    }
    void Grow() {
        std::vector<Slot> old;
        old.swap(slots_);
        slots_.resize(old.size() * 2);
        const std::size_t mask = slots_.size() - 1;
        for (Slot& s : old) {
            if (s.map == nullptr) continue;
            std::size_t i = Mix(s.map) & mask;
            while (slots_[i].map != nullptr) i = (i + 1) & mask;
            slots_[i] = std::move(s);
        }
    }
    std::vector<Slot> slots_;
    std::size_t count_ = 0;
    std::uint64_t overflows_ = 0;
};

// The index of one thread (the game's main thread). `find` is the game's lookup of a map: (map, name object) ->
// node or null; it runs on a miss and its node is remembered. Lookup is noexcept towards the game: an allocation
// failure inside answers through `find` without remembering.
class Index {
public:
    template <class Find>
    void* Lookup(const void* map, const void* string, Find&& find) noexcept {
        try {
            const std::uint32_t id = cache_.Get(names_, string);
            if (id == 0) return find(map, string);
            MapTable* table = maps_.Get(map, true);
            if (void* node = table->Find(id)) {
                ++hits_;
                return node;
            }
            void* node = find(map, string);
            if (node != nullptr) {
                table->Put(id, node);
                ++fills_;
            } else {
                ++absent_;
            }
            return node;
        } catch (...) {
            Clear();
            return find(map, string);
        }
    }
    // The node the index holds for (map, name), without asking the game (for checks).
    void* Peek(const void* map, const void* string) noexcept {
        try {
            const std::uint32_t id = cache_.Get(names_, string);
            MapTable* table = id == 0 ? nullptr : maps_.Get(map, false);
            return table == nullptr ? nullptr : table->Find(id);
        } catch (...) {
            return nullptr;
        }
    }
    bool Drop(const void* map) noexcept { return maps_.Drop(map); }
    void Clear() noexcept { maps_.Clear(); }

    std::uint64_t hits_ = 0, fills_ = 0, absent_ = 0;
    const Names& names() const noexcept { return names_; }
    const Maps& maps() const noexcept { return maps_; }
    std::uint64_t name_cache_hits() const noexcept { return cache_.Hits(); }

private:
    Names names_;
    NameCache cache_;
    Maps maps_;
};

}  // namespace sb::vi
