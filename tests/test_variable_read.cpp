// variable_read: the game's hash of a name, the bytes of the game's strings, a node's value and the owner a read
// for a scope picks, on stand-ins with the game's layouts. That the game's function answers the same values is a
// lab test ("verify").
#include "modules/variable_read_core.hpp"

#include <cassert>
#include <cstdio>
#include <string>
#include <vector>

namespace {

// An MSVC std::string's layout (32 bytes): 16 bytes of SSO buffer or a pointer, size, capacity.
struct GameString {
    union {
        char buffer[16];
        char* pointer;
    };
    std::size_t size = 0;
    std::size_t capacity = 15;

    explicit GameString(const std::string& s) {
        size = s.size();
        if (s.size() < 16) {
            std::memset(buffer, 0, sizeof buffer);
            std::memcpy(buffer, s.data(), s.size());
        } else {
            pointer = new char[s.size() + 1];
            std::memcpy(pointer, s.c_str(), s.size() + 1);
            capacity = s.size();
        }
    }
    GameString(const GameString&) = delete;
    ~GameString() {
        if (capacity >= 16) delete[] pointer;
    }
};
static_assert(sizeof(GameString) == 32);
static_assert(offsetof(GameString, size) == sb::vr::kStringSize);
static_assert(offsetof(GameString, capacity) == sb::vr::kStringCapacity);

struct GameNode {
    GameNode* next = nullptr;
    GameNode* prev = nullptr;
    GameString key;
    std::int32_t value = 0;
    explicit GameNode(const std::string& k) : key(k) {}
};
static_assert(offsetof(GameNode, key) == sb::vr::kNodeKey);
static_assert(offsetof(GameNode, value) == sb::vr::kNodeValue);

template <typename T>
void Put(std::vector<unsigned char>& bytes, std::size_t at, T value) {
    std::memcpy(bytes.data() + at, &value, sizeof value);
}

}  // namespace

int main() {
    using namespace sb::vr;

    // The game's hash, as its inline loop computes it (a byte >= 0x80 is sign-extended).
    assert(GameHash("") == 0x811C9DC5u);
    {
        std::uint32_t h = 0x811C9DC5u;
        for (unsigned char c : std::string("abc")) h = (h * 0x1000193u) ^ c;
        assert(GameHash("abc") == h);
        const char high[] = {'a', static_cast<char>(0xE9), 0};
        std::uint32_t g = ((0x811C9DC5u * 0x1000193u) ^ 'a') * 0x1000193u ^ 0xFFFFFFE9u;
        assert(GameHash(high) == g);
    }

    // Names: SSO and heap strings read the same bytes; the hash of a heap name is the hash of its bytes.
    {
        GameString shortName("abc"), longName("a_variable_name_longer_than_sixteen");
        const Name s = ReadName(&shortName), l = ReadName(&longName);
        assert(s.size == 3 && std::memcmp(s.data, "abc", 3) == 0 && s.data == shortName.buffer);
        assert(l.size == 35 && l.data == longName.pointer);
        assert(GameHash(l.data) == GameHash("a_variable_name_longer_than_sixteen"));
        GameString fifteen("exactly_15_char");
        assert(ReadName(&fifteen).size == 15 && ReadName(&fifteen).data == fifteen.buffer);
    }

    // A node's value at +0x30.
    {
        GameNode node("v");
        node.value = -12345;
        assert(NodeValue(&node) == -12345);
    }

    // The owner of a read for a scope.
    {
        OwnerLayout l;
        l.scopeProvince = 0x28;
        l.provinceSize = 0x2E10;
        l.provinces = 0x1CA8;
        l.provinceVars = 0x238;
        l.overrideTag = 0x44;
        l.tag = 0x2C;
        l.overrideFlag = 0x4B;
        l.countryList = 0x118;
        l.countryVars = 0x330;

        std::vector<unsigned char> provinces(0x2E10 * 8), gameState(0x2000), countryRoot(0x200), scope(0x60);
        std::vector<unsigned char> countryA(0x400), countryB(0x400);
        Put(gameState, l.provinces, provinces.data());
        unsigned char* countries[4] = {countryA.data(), nullptr, countryB.data(), nullptr};
        Put(countryRoot, l.countryList, static_cast<unsigned char* const*>(countries));
        const auto tag = [](std::int16_t index) { return (std::uint64_t{0x41} << 56) | (std::uint64_t{static_cast<std::uint16_t>(index)} << 32); };
        bool game = false;

        // A province id > 0: that province's variables, whatever the tag.
        Put(scope, l.scopeProvince, std::int32_t{3});
        Put(scope, l.tag, tag(2));
        assert(ReadOwner(scope.data(), gameState.data(), countryRoot.data(), l, &game) == provinces.data() + 0x238 + 3 * 0x2E10);
        assert(!game);

        // No province: the country of the tag.
        Put(scope, l.scopeProvince, std::int32_t{0});
        assert(ReadOwner(scope.data(), gameState.data(), countryRoot.data(), l, &game) == countryB.data() + 0x330);
        Put(scope, l.scopeProvince, std::int32_t{-1});
        assert(ReadOwner(scope.data(), gameState.data(), countryRoot.data(), l, &game) == countryB.data() + 0x330);

        // The override tag (+0x44) wins when the flag byte is set; in the game's layout that byte (+0x4B) is the
        // override tag's own top byte.
        static_assert(0x44 + 7 == 0x4B);
        Put(scope, l.overrideTag, tag(0));
        assert(scope[l.overrideFlag] != 0);
        assert(ReadOwner(scope.data(), gameState.data(), countryRoot.data(), l, &game) == countryA.data() + 0x330);
        assert(!game);

        // Without the flag, a tag without its top byte: no owner (the game reads 0).
        Put(scope, l.overrideTag, std::uint64_t{0});
        Put(scope, l.tag, std::uint64_t{2} << 32);
        assert(ReadOwner(scope.data(), gameState.data(), countryRoot.data(), l, &game) == nullptr && !game);

        // A tag whose country slot is null: left to the game.
        Put(scope, l.tag, tag(1));
        assert(ReadOwner(scope.data(), gameState.data(), countryRoot.data(), l, &game) == nullptr && game);
        game = false;
        Put(scope, l.overrideTag, tag(3));
        assert(ReadOwner(scope.data(), gameState.data(), countryRoot.data(), l, &game) == nullptr && game);
    }

    std::puts("variable_read: ok");
    return 0;
}
