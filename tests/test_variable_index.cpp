// variable_index: the index answers what the game's lookup answers, on stand-ins with the game's node and string
// layout, while maps grow, are cleared and refilled, and string objects are reused with other names. That the game
// keeps the same nodes is a lab test ("verify").
#include "modules/variable_index_core.hpp"

#include <cassert>
#include <cstdio>
#include <list>
#include <map>
#include <random>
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

    explicit GameString(const std::string& s) { Set(s); }
    GameString(const GameString&) = delete;
    ~GameString() { Free(); }
    void Free() {
        if (capacity >= 16) delete[] pointer;
        capacity = 15;
    }
    void Set(const std::string& s) {
        Free();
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
};
static_assert(sizeof(GameString) == 32);
static_assert(offsetof(GameString, size) == sb::vi::kStringSize);
static_assert(offsetof(GameString, capacity) == sb::vi::kStringCapacity);

struct GameNode {
    GameNode* next = nullptr;
    GameNode* prev = nullptr;
    GameString key;
    std::int32_t value = 0;
    explicit GameNode(const std::string& k) : key(k) {}
};
static_assert(offsetof(GameNode, key) == sb::vi::kNodeKey);
static_assert(offsetof(GameNode, value) == sb::vi::kNodeValue);

// The game's map: nodes that stay put until the map is cleared.
struct GameMap {
    std::list<GameNode> nodes;
    GameNode* Find(const GameString& name) {
        const sb::vi::Name n = sb::vi::ReadName(&name);
        for (GameNode& node : nodes)
            if (sb::vi::SameName(sb::vi::NodeName(&node), n)) return &node;
        return nullptr;
    }
    GameNode* Set(const std::string& name, std::int32_t value) {
        GameString s(name);
        GameNode* node = Find(s);
        if (node == nullptr) node = &nodes.emplace_back(name);
        node->value = value;
        return node;
    }
};

int g_finds = 0;
void* GameFind(const void* map, const void* string) {
    ++g_finds;
    return const_cast<GameMap*>(static_cast<const GameMap*>(map))->Find(*static_cast<const GameString*>(string));
}

}  // namespace

int main() {
    using namespace sb::vi;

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

    // Names: SSO and heap strings read the same bytes.
    {
        GameString shortName("abc"), longName("a_variable_name_longer_than_sixteen");
        assert(SameName(ReadName(&shortName), Name{"abc", 3}));
        assert(ReadName(&longName).size == 35 && std::memcmp(ReadName(&longName).data, "a_variable_name", 15) == 0);
        Names names;
        const std::uint32_t a = names.Get(ReadName(&shortName));
        const std::uint32_t b = names.Get(ReadName(&longName));
        assert(a == 1 && b == 2 && names.Get(Name{"abc", 3}) == 1 && SameName(names.Of(2), ReadName(&longName)));
        // Many names: ids stay dense and stable through growth.
        for (int i = 0; i < 5000; ++i) {
            const std::string s = "v" + std::to_string(i);
            assert(names.Get(Name{s.data(), s.size()}) == static_cast<std::uint32_t>(i + 3) || s == "abc");
        }
        assert(names.Get(Name{"v4999", 5}) == 5002);
    }

    // Lookups against a game map: first a miss through the game, then hits; a name the map lacks is never
    // remembered, so a later insert is found.
    {
        Index index;
        GameMap map;
        GameNode* x = map.Set("x_short", 1000);
        GameNode* y = map.Set("y_a_long_name_with_more_than_16_bytes", 2000);
        GameString qx("x_short"), qy("y_a_long_name_with_more_than_16_bytes"), qz("z_absent");
        g_finds = 0;
        assert(index.Lookup(&map, &qx, GameFind) == x && g_finds == 1);
        assert(index.Lookup(&map, &qx, GameFind) == x && g_finds == 1);
        assert(index.Lookup(&map, &qy, GameFind) == y && g_finds == 2);
        assert(index.Lookup(&map, &qz, GameFind) == nullptr && g_finds == 3);
        GameNode* z = map.Set("z_absent", 5);
        assert(index.Lookup(&map, &qz, GameFind) == z && g_finds == 4);
        // A value written in the node is the value the index's node holds: nothing is copied.
        *NodeValue(index.Lookup(&map, &qy, GameFind)) = 7;
        assert(y->value == 7);
        // Another string object with the same bytes: same node, no game lookup.
        GameString qx2("x_short");
        assert(index.Lookup(&map, &qx2, GameFind) == x && g_finds == 4);
        // A reused string object with other bytes: the id follows the bytes.
        qx2.Set("y_a_long_name_with_more_than_16_bytes");
        assert(index.Lookup(&map, &qx2, GameFind) == y && g_finds == 4);

        // Two maps with the same names keep their own nodes.
        GameMap other;
        GameNode* ox = other.Set("x_short", 9);
        assert(index.Lookup(&other, &qx, GameFind) == ox && index.Lookup(&map, &qx, GameFind) == x);

        // The game clears a map: the table is dropped, the new nodes are found through the game.
        assert(index.Drop(&map));
        map.nodes.clear();
        GameNode* x2 = map.Set("x_short", 3);
        const int before = g_finds;
        assert(index.Lookup(&map, &qx, GameFind) == x2 && g_finds == before + 1);
        assert(index.Lookup(&map, &qy, GameFind) == nullptr);
        assert(!index.Drop(reinterpret_cast<const void*>(0x1234)));
    }

    // Random operations against a reference: every answer equals the game's lookup.
    {
        std::mt19937 rng(7);
        Index index;
        std::vector<GameMap> maps(40);
        std::vector<std::string> pool;
        for (int i = 0; i < 300; ++i) pool.push_back((i % 3 == 0 ? "s" : "a_long_variable_name_") + std::to_string(i));
        std::vector<std::unique_ptr<GameString>> strings;
        for (int i = 0; i < 64; ++i) strings.push_back(std::make_unique<GameString>(pool[i]));
        for (int step = 0; step < 200000; ++step) {
            GameMap& m = maps[rng() % maps.size()];
            const int op = static_cast<int>(rng() % 100);
            if (op < 30) {
                m.Set(pool[rng() % pool.size()], static_cast<std::int32_t>(rng()));
            } else if (op < 31) {
                index.Drop(&m);
                m.nodes.clear();
            } else if (op < 35) {
                strings[rng() % strings.size()]->Set(pool[rng() % pool.size()]);
            } else {
                GameString& q = *strings[rng() % strings.size()];
                void* got = index.Lookup(&m, &q, GameFind);
                assert(got == m.Find(q));
            }
        }
        assert(index.hits_ > 0 && index.fills_ > 0 && index.absent_ > 0);
    }

    // Many maps: the bound drops everything, answers stay right.
    {
        Maps maps;
        for (std::size_t i = 1; i <= Maps::kMaxMaps + 10; ++i) maps.Get(reinterpret_cast<const void*>(i * 64), true)->Put(1, nullptr);
        assert(maps.Overflows() == 1 && maps.Count() == 10);
    }

    std::puts("variable_index: ok");
    return 0;
}
