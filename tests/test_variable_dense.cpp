// variable_dense_core.hpp: name ids, ids remembered per string object, and the per-province dense copies filled from a
// map laid out as the game keeps it (the list head at map + 8, nodes with next +0, the key +0x10, the value +0x30),
// checked against a reference model over random fills, stores, drops and string reuse.
#include "../src/modules/variable_dense_core.hpp"

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <random>
#include <string>
#include <vector>

namespace vd = sb::vd;

namespace {

struct Node {
    Node* next;
    Node* prev;
    std::string key;  // 32 bytes in MSVC's library, as in the game's nodes
    std::int32_t value;
};
static_assert(offsetof(Node, key) == vd::kNodeKey, "node layout");
static_assert(offsetof(Node, value) == vd::kNodeValue, "node layout");

// A map: its list head (a sentinel node) at +8, as the game's std::unordered_map keeps it.
struct Map {
    void* pad = nullptr;
    Node* head = nullptr;  // set in the body: the sentinel is built after it
    std::vector<std::unique_ptr<Node>> nodes;
    std::unique_ptr<Node> sentinel = std::make_unique<Node>();

    Map() {
        head = sentinel.get();
        head->next = head->prev = head;
    }
    void Set(const std::string& key, std::int32_t value) {
        for (auto& n : nodes)
            if (n->key == key) {
                n->value = value;
                return;
            }
        auto n = std::make_unique<Node>();
        n->key = key;
        n->value = value;
        n->prev = head->prev;
        n->next = head;
        head->prev->next = n.get();
        head->prev = n.get();
        nodes.push_back(std::move(n));
    }
    void Clear() {
        nodes.clear();
        head->next = head->prev = head;
    }
    const Node* Find(const std::string& key) const {
        for (auto& n : nodes)
            if (n->key == key) return n.get();
        return nullptr;
    }
};
static_assert(offsetof(Map, head) == vd::kMapHead, "map layout");

void TestNames() {
    vd::Names names;
    assert(names.Get("a") == 1);
    assert(names.Get("bb") == 2);
    assert(names.Get("a") == 1);
    assert(names.Get(std::string_view("a\0c", 3)) == 3);  // a NUL inside a name is part of it
    assert(names.Get(std::string(40, 'x')) == 4);
    assert(names.Count() == 4);
}

void TestStringIds() {
    vd::Names names;
    vd::StringIds ids;
    const auto put = [&](const std::string& s) {
        const std::uint32_t id = names.Get(vd::StringView(&s));
        ids.Put(&s, id, names.View(id).data());
        return id;
    };
    std::string s = "pop";
    assert(ids.Find(&s) == 0);
    assert(put(s) == 1);
    assert(ids.Find(&s) == 1);
    s = "pip";  // the same object, another name: not the remembered id
    assert(ids.Find(&s) == 0);
    assert(put(s) == 2);
    assert(ids.Find(&s) == 2);
    std::string longName(30, 'q');
    assert(put(longName) == 3);
    assert(ids.Find(&longName) == 3);
    longName[5] = 'r';  // the same heap buffer, pointer and size, another name
    assert(ids.Find(&longName) == 0);
    std::string other = "pip";  // another object with the same name: not remembered yet
    assert(ids.Find(&other) == 0);
}

void TestProvinceOfMap() {
    const std::uintptr_t begin = 0x10000, size = 0x2E10, mapOffset = 0x248, end = begin + 10 * size;
    assert(vd::ProvinceOfMap(begin + mapOffset, begin, end, size, mapOffset) == 0);
    assert(vd::ProvinceOfMap(begin + 7 * size + mapOffset, begin, end, size, mapOffset) == 7);
    assert(vd::ProvinceOfMap(begin + 7 * size + mapOffset + 8, begin, end, size, mapOffset) == -1);
    assert(vd::ProvinceOfMap(begin + 10 * size + mapOffset, begin, end, size, mapOffset) == -1);
    assert(vd::ProvinceOfMap(begin, begin, end, size, mapOffset) == -1);
}

void TestFillReadWrite() {
    vd::Names names;
    vd::Store store;
    store.Reset(3);
    Map m;
    m.Set("a", 5);
    m.Set("b", -7);
    m.Set("c", 0);
    assert(store.StateOf(1) == vd::Store::kEmpty);
    assert(store.Fill(1, &m, names));
    assert(store.StateOf(1) == vd::Store::kFilled);
    const std::uint32_t a = names.Get("a"), b = names.Get("b"), c = names.Get("c"), d = names.Get("d");
    assert(store.Read(1, a) == 5 && store.Read(1, b) == -7 && store.Read(1, c) == 0);
    assert(store.Read(1, d) == vd::kAbsent && store.Slot(1, d) == nullptr);
    assert(store.Slot(1, c) != nullptr && *store.Slot(1, c) == 0);
    store.Write(1, d, 11);
    assert(store.Read(1, d) == 11);
    store.Write(1, 5000, 3);  // an id past the array grows it
    assert(store.Read(1, 5000) == 3 && store.Read(1, 4999) == vd::kAbsent);
    store.Write(2, a, 1);  // a province not filled keeps nothing
    assert(store.StateOf(2) == vd::Store::kEmpty && store.Read(2, a) == vd::kAbsent);
    store.Write(1, a, vd::kAbsent);  // a value the array cannot hold: the province goes back to the game
    assert(store.StateOf(1) == vd::Store::kUnsupported);
    Map bad;
    bad.Set("x", vd::kAbsent);
    assert(!store.Fill(0, &bad, names) && store.StateOf(0) == vd::Store::kUnsupported);
    store.Drop(0);
    assert(store.StateOf(0) == vd::Store::kEmpty);
    store.Reset(2);
    assert(store.Provinces() == 2 && store.Bytes() == 0);
}

// Random fills, stores, clears and reads against the maps themselves.
void TestRandom() {
    std::mt19937 rng(12345);
    std::vector<std::string> pool;
    for (int i = 0; i < 300; ++i) {
        std::string s = "v" + std::to_string(i);
        if (i % 37 == 0) s += std::string(20, 'L');  // heap-held names
        pool.push_back(s);
    }
    constexpr std::size_t kProvinces = 40;
    std::vector<Map> maps(kProvinces);
    vd::Names names;
    vd::StringIds ids;
    vd::Store store;
    store.Reset(kProvinces);
    // A few string objects reused for different names, like a caller's temporaries.
    std::vector<std::string> temps(8);
    std::uint64_t reads = 0;
    for (int step = 0; step < 200000; ++step) {
        const std::size_t p = rng() % kProvinces;
        std::string& name = temps[rng() % temps.size()];
        name = pool[rng() % pool.size()];
        std::uint32_t id = ids.Find(&name);
        if (id == 0) {
            id = names.Get(vd::StringView(&name));
            ids.Put(&name, id, names.View(id).data());
        }
        assert(id == names.Get(name));
        const int op = static_cast<int>(rng() % 10);
        if (op < 3) {  // the game's store, then the copy's
            const auto value = static_cast<std::int32_t>(rng() % 2001) - 1000;
            maps[p].Set(name, value);
            store.Write(p, id, value);
        } else if (op == 3 && rng() % 50 == 0) {  // a clear drops the copy
            maps[p].Clear();
            store.Drop(p);
        } else {  // a read: fill when empty, then compare with the map
            if (store.StateOf(p) == vd::Store::kEmpty) assert(store.Fill(p, &maps[p], names));
            const Node* n = maps[p].Find(name);
            const std::int32_t want = n != nullptr ? n->value : vd::kAbsent;
            assert(store.Read(p, id) == want);
            const std::int32_t* slot = store.Slot(p, id);
            assert((slot != nullptr) == (n != nullptr));
            if (slot != nullptr) {
                // The walk's answer the effects read: the slot as a node whose +0x30 is the value.
                const auto* node = reinterpret_cast<const unsigned char*>(slot) - vd::kNodeValue;
                std::int32_t v;
                std::memcpy(&v, node + vd::kNodeValue, sizeof v);
                assert(v == n->value);
            }
            ++reads;
        }
    }
    std::printf("random: %llu reads, %u names, %zu bytes\n", static_cast<unsigned long long>(reads), names.Count(),
                store.Bytes());
}

}  // namespace

int main() {
    TestNames();
    TestStringIds();
    TestProvinceOfMap();
    TestFillReadWrite();
    TestRandom();
    std::printf("test_variable_dense: ok\n");
    return 0;
}
