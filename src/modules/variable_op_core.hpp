// variable_op: the part that needs no game (tests/test_variable_op.cpp).
//
// change_variable, subtract_variable, multiply_variable and divide_variable (0x6636D0, 0x663C40, 0x6641B0,
// 0x664740) look the target up in the scope's variables (the game's hash and bucket walk 0x1FD1A0, result pair in
// the effect's own frame), compute the new value and store it with 0xD7C450, which hashes the same name and walks
// the same bucket again. Between the two only reads of the variables run, so the node the first walk found is the
// one the store finds. The module takes the store's call and writes that node; without a node (a new variable) the
// game's store runs.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace sb::vo {

// Where the effect left its walk's result: the pair at caller rsp + `findOut`, the node at + `nodeOffset` of it.
struct Frame {
    std::size_t findOut = 0x20;
    std::size_t nodeOffset = 8;
};

constexpr std::size_t kMapHead = 0x18;    // the variables object's map list head (the map at +0x10, its head +0x08)
constexpr std::size_t kNodeValue = 0x30;  // a node's fixed-point value

// The node the effect's own walk found, or null when it found none (the walk's "end" is the map's head).
// `callerRsp` is the caller's stack pointer at its call of the store (the return address's slot + 8).
inline void* FoundNode(const unsigned char* callerRsp, const Frame& frame, const void* vars) noexcept {
    void* node = nullptr;
    std::memcpy(&node, callerRsp + frame.findOut + frame.nodeOffset, sizeof(node));
    void* head = nullptr;
    std::memcpy(&head, static_cast<const unsigned char*>(vars) + kMapHead, sizeof(head));
    return node != nullptr && node != head ? node : nullptr;
}

inline void Store(void* node, std::int32_t value) noexcept {
    std::memcpy(static_cast<unsigned char*>(node) + kNodeValue, &value, sizeof(value));
}

inline std::int32_t Value(const void* node) noexcept {
    std::int32_t v = 0;
    std::memcpy(&v, static_cast<const unsigned char*>(node) + kNodeValue, sizeof(v));
    return v;
}

}  // namespace sb::vo
