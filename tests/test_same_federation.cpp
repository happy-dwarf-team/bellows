// same_federation: the answer against a model of 0x373DC0 (copy each country's federation key as the game does, then
// compare) on generated countries: no federation object, an object with a null key, and members of a few
// federations, every pair. That the game's own function answers the same is the module's "verify" in the game.
#include "modules/same_federation_core.hpp"

#include <cassert>
#include <cstdio>
#include <memory>
#include <random>
#include <vector>

namespace {

constexpr std::size_t kFederation = 0x9A78, kKey = 0x48;

struct Country {
    alignas(16) unsigned char bytes[kFederation + 8] = {};
};
struct Federation {
    alignas(16) unsigned char bytes[kKey + 16] = {};
};

void Put(void* base, std::size_t offset, const void* value) {
    *reinterpret_cast<const void**>(static_cast<unsigned char*>(base) + offset) = value;
}

// The game's steps: no object -> false; null key -> false; else the other's key (null without an object), compared.
bool Model(const Country& a, const Country& b) {
    const void* fa = *reinterpret_cast<const void* const*>(a.bytes + kFederation);
    if (fa == nullptr) return false;
    const void* ka = *reinterpret_cast<const void* const*>(static_cast<const unsigned char*>(fa) + kKey);
    if (ka == nullptr) return false;
    const void* fb = *reinterpret_cast<const void* const*>(b.bytes + kFederation);
    const void* kb = fb != nullptr ? *reinterpret_cast<const void* const*>(static_cast<const unsigned char*>(fb) + kKey) : nullptr;
    return ka == kb;
}

}  // namespace

int main() {
    std::mt19937 rng(0x373DC0);
    std::vector<int> keys(4);
    std::vector<Federation> federations(12);
    // Objects 0-3 null keys; 4-11 point at one of four keys (two objects per key: separate objects, same federation).
    for (std::size_t i = 4; i < federations.size(); ++i) Put(federations[i].bytes, kKey, &keys[i % 4]);
    std::vector<Country> countries(200);
    for (Country& c : countries) {
        const int pick = static_cast<int>(rng() % 16);
        Put(c.bytes, kFederation, pick < 4 ? nullptr : &federations[pick - 4]);
    }
    const sb::fed::Layout layout;
    std::size_t checks = 0, trues = 0;
    for (const Country& a : countries) {
        for (const Country& b : countries) {
            const bool want = Model(a, b);
            const bool got = sb::fed::SameFederation(a.bytes, b.bytes, layout);
            assert(got == want);
            ++checks;
            trues += want ? 1 : 0;
        }
    }
    assert(trues > 0 && trues < checks);
    std::printf("same_federation: %zu pairs, %zu true, all equal\n", checks, trues);
    return 0;
}
