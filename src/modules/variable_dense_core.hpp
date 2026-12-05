// variable_dense_probe: the parts that need no game (tests/test_variable_dense.cpp).
//
// A province's script variables live in an MSVC std::unordered_map of string -> fixed-point (int32) inside a
// variables object (variable_read_core.hpp): the map at +0x10, its list head (a sentinel node) at map + 8; a node
// keeps next at +0, prev at +8, the key (an MSVC std::string) at +0x10 and the value at +0x30.
//
// The probe keeps a copy of every province's values in a dense array indexed by a name id: one id per distinct name,
// the same in every province. The id of a name a script node passes is remembered per address of its string (the
// effect's or trigger's own member), checked against the string's 32 bytes, so a string object reused for another
// name gets the other name's id. A province's array is filled from its map, updated by every store of the game's
// that the module sees, and dropped on a clear; the game's map stays the record.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <limits>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace sb::vd {

inline constexpr std::int32_t kAbsent = std::numeric_limits<std::int32_t>::min();  // "no variable" in an array
inline constexpr std::size_t kMap = 0x10;       // the map inside the variables object
inline constexpr std::size_t kMapHead = 0x08;   // the list head inside the map
inline constexpr std::size_t kNodeKey = 0x10;   // a node's key (MSVC std::string)
inline constexpr std::size_t kNodeValue = 0x30; // a node's fixed-point value
inline constexpr std::size_t kStringSize = 0x10;
inline constexpr std::size_t kStringCapacity = 0x18;

// The bytes of an MSVC std::string (inline below 16 bytes of capacity).
inline std::string_view StringView(const void* string) noexcept {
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

// Distinct names -> ids from 1, for the life of the process (ids never change, so arrays and remembered ids stay
// valid across a drop).
class Names {
public:
    std::uint32_t Get(std::string_view name) {
        if (auto it = ids_.find(name); it != ids_.end()) return it->second;
        const std::string& kept = names_.emplace_back(name);
        const auto id = static_cast<std::uint32_t>(names_.size());
        ids_.emplace(std::string_view(kept), id);
        return id;
    }
    std::uint32_t Count() const noexcept { return static_cast<std::uint32_t>(names_.size()); }
    std::string_view View(std::uint32_t id) const { return names_[id - 1]; }

private:
    std::deque<std::string> names_;  // stable addresses for the views
    std::unordered_map<std::string_view, std::uint32_t> ids_;
};

// The id of the name in a std::string object, remembered by the object's address together with its 32 bytes (the
// inline bytes or the heap pointer, the size, the capacity). A name held on the heap (16 bytes or more) is also
// compared with the remembered name's bytes, since its buffer can be reused for another name of the same length.
class StringIds {
public:
    static constexpr std::size_t kSlots = std::size_t{1} << 16;

    StringIds() : slots_(kSlots) {}

    std::uint32_t Find(const void* string) const noexcept {
        const Slot& s = slots_[Index(string)];
        if (s.address != string || std::memcmp(s.bytes, string, sizeof s.bytes) != 0) return 0;
        if (s.heap) {
            const std::string_view now = StringView(string);
            if (std::memcmp(now.data(), s.name, now.size()) != 0) return 0;
        }
        return s.id;
    }
    // `name` = the remembered name's own bytes (Names::View), which outlive the table.
    void Put(const void* string, std::uint32_t id, const char* name) noexcept {
        Slot& s = slots_[Index(string)];
        s.address = string;
        std::memcpy(s.bytes, string, sizeof s.bytes);
        std::size_t capacity;
        std::memcpy(&capacity, static_cast<const unsigned char*>(string) + kStringCapacity, sizeof capacity);
        s.heap = capacity >= 16;
        s.name = name;
        s.id = id;
    }

private:
    struct Slot {
        const void* address = nullptr;
        unsigned char bytes[32] = {};
        const char* name = nullptr;
        std::uint32_t id = 0;
        bool heap = false;
    };
    static std::size_t Index(const void* p) noexcept {
        return static_cast<std::size_t>((reinterpret_cast<std::uintptr_t>(p) >> 3) * 0x9E3779B97F4A7C15ull >> 48);
    }
    std::vector<Slot> slots_;
};

// The dense copies, one per province (an index into the game state's province array).
class Store {
public:
    enum State : std::uint8_t { kEmpty = 0, kFilled = 1, kUnsupported = 2 };

    ~Store() { Reset(0); }

    // Drops every array and sizes the store for `provinces` provinces.
    void Reset(std::size_t provinces) {
        for (Array& a : arrays_) std::free(a.values);
        arrays_.assign(provinces, Array{});
        bytes_ = 0;
    }
    std::size_t Provinces() const noexcept { return arrays_.size(); }
    State StateOf(std::size_t p) const noexcept { return arrays_[p].state; }
    std::size_t Bytes() const noexcept { return bytes_; }

    void Drop(std::size_t p) noexcept {
        Array& a = arrays_[p];
        std::free(a.values);
        bytes_ -= std::size_t{a.capacity} * sizeof(std::int32_t);
        a = Array{};
    }

    // Copies a province's map (the variables object's map at `map`) into its array. False when the map holds the
    // value kAbsent (the province then stays the game's) or memory runs out.
    bool Fill(std::size_t p, const void* map, Names& names) {
        Drop(p);
        const auto* m = static_cast<const unsigned char*>(map);
        const unsigned char* head;
        std::memcpy(&head, m + kMapHead, sizeof head);
        if (!Grow(p, names.Count() + 1)) return Unsupported(p);
        const unsigned char* node;
        std::memcpy(&node, head, sizeof node);
        while (node != head) {
            std::int32_t value;
            std::memcpy(&value, node + kNodeValue, sizeof value);
            if (value == kAbsent) return Unsupported(p);
            const std::uint32_t id = names.Get(StringView(node + kNodeKey));
            if (id >= arrays_[p].capacity && !Grow(p, id + 1)) return Unsupported(p);
            arrays_[p].values[id] = value;
            std::memcpy(&node, node, sizeof node);
        }
        arrays_[p].state = kFilled;
        return true;
    }

    // The value of name `id` in a filled province, kAbsent when the province has no such variable.
    std::int32_t Read(std::size_t p, std::uint32_t id) const noexcept {
        const Array& a = arrays_[p];
        return id < a.capacity ? a.values[id] : kAbsent;
    }
    // The slot of name `id` in a filled province, or null when it holds no value.
    const std::int32_t* Slot(std::size_t p, std::uint32_t id) const noexcept {
        const Array& a = arrays_[p];
        return id < a.capacity && a.values[id] != kAbsent ? &a.values[id] : nullptr;
    }

    // A store of the game's into a filled province; other provinces are filled from the map when next read.
    void Write(std::size_t p, std::uint32_t id, std::int32_t value) {
        if (arrays_[p].state != kFilled) return;
        if (value == kAbsent) {
            Unsupported(p);
            return;
        }
        if (id >= arrays_[p].capacity && !Grow(p, id + 1)) {
            Unsupported(p);
            return;
        }
        arrays_[p].values[id] = value;
    }

private:
    struct Array {
        std::int32_t* values = nullptr;
        std::uint32_t capacity = 0;
        State state = kEmpty;
    };

    bool Unsupported(std::size_t p) noexcept {
        Drop(p);
        arrays_[p].state = kUnsupported;
        return false;
    }

    bool Grow(std::size_t p, std::uint32_t needed) noexcept {
        Array& a = arrays_[p];
        if (needed <= a.capacity) return true;
        const std::uint32_t capacity = (needed + needed / 8 + 63) & ~63u;
        void* grown = std::realloc(a.values, std::size_t{capacity} * sizeof(std::int32_t));
        if (grown == nullptr) return false;
        a.values = static_cast<std::int32_t*>(grown);
        for (std::uint32_t i = a.capacity; i < capacity; ++i) a.values[i] = kAbsent;
        bytes_ += std::size_t{capacity - a.capacity} * sizeof(std::int32_t);
        a.capacity = capacity;
        return true;
    }

    std::vector<Array> arrays_;
    std::size_t bytes_ = 0;
};

// The index of the province whose variables map is at `map`, or -1 (another map, or not at a province's offset).
inline std::int64_t ProvinceOfMap(std::uintptr_t map, std::uintptr_t begin, std::uintptr_t end, std::size_t size,
                                  std::size_t mapOffset) noexcept {
    if (map < begin + mapOffset || map >= end || size == 0) return -1;
    const std::uintptr_t at = map - begin - mapOffset;
    if (at % size != 0) return -1;
    return static_cast<std::int64_t>(at / size);
}

}  // namespace sb::vd
