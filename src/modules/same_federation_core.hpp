// same_federation: the answer of 0x373DC0 from the two countries' federation objects, without the shared pointers'
// reference counts (no game state; tests/test_same_federation.cpp).
#pragma once

#include <cstddef>
#include <cstdint>

namespace sb::fed {

struct Layout {
    std::size_t federation = 0x9A78;   // country: pointer to its federation object, or null
    std::size_t key = 0x48;            // federation object: the shared pointer's object the game compares
    std::size_t otherFederation = 0x9A78;
    std::size_t otherKey = 0x48;
};

template <class T>
inline T At(const void* base, std::size_t offset) noexcept {
    return *reinterpret_cast<const T*>(static_cast<const unsigned char*>(base) + offset);
}

// What 0x373DC0 answers for a country and the tag's country (other, already looked up and not null): false when the
// country has no federation object or its object's key is null; otherwise whether the other country's key (null when
// it has no federation object) is the same pointer. The game copies each key's shared pointer (a reference count
// up and down around the read); the pointers it compares are the same ones.
inline bool SameFederation(const void* country, const void* other, const Layout& l) noexcept {
    const void* federation = At<const void*>(country, l.federation);
    if (federation == nullptr) return false;
    const void* key = At<const void*>(federation, l.key);
    if (key == nullptr) return false;
    const void* otherFederation = At<const void*>(other, l.otherFederation);
    const void* otherKey = otherFederation != nullptr ? At<const void*>(otherFederation, l.otherKey) : nullptr;
    return key == otherKey;
}

}  // namespace sb::fed
