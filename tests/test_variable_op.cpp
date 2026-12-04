// variable_op_core.hpp: the node the effect's own walk left in its frame, against a model of the store 0xD7C450 (its
// own lookup of the same name in the same map, then a write of the value), over a real std::unordered_map laid out
// as the game keeps it only in what the module reads: the map's head pointer in the variables object (+0x18) and
// the walk's result pair in the caller's frame.
#include "../src/modules/variable_op_core.hpp"

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <random>
#include <string>
#include <vector>

namespace vo = sb::vo;

namespace {

struct Node {
    Node* next;
    Node* prev;
    std::string key;  // 32 bytes in MSVC's library, as in the game's nodes
    std::int32_t value;
};
static_assert(offsetof(Node, value) == 0x30, "node layout");

// A variables object: its map's list head (the walk's "end") at +0x18, then a list of nodes.
struct Vars {
    unsigned char head_pad[0x18];
    Node* head;
    std::vector<Node*> nodes;
};

Node* Find(const Vars& v, const std::string& key) {
    for (Node* n : v.nodes)
        if (n->key == key) return n;
    return nullptr;
}

// The store: its own lookup, a write when found, an insert otherwise.
void Store(Vars& v, const std::string& key, std::int32_t value) {
    Node* n = Find(v, key);
    if (n == nullptr) {
        n = new Node{};
        n->key = key;
        v.nodes.push_back(n);
    }
    n->value = value;
}

// The caller's frame: the walk's pair at +0x20 (first word anything, the node or null at +0x28).
std::vector<unsigned char> Frame(Node* found, Node* garbage) {
    std::vector<unsigned char> f(0x40, 0xCC);
    std::memcpy(f.data() + 0x20, &garbage, sizeof(garbage));
    std::memcpy(f.data() + 0x28, &found, sizeof(found));
    return f;
}

}  // namespace

int main() {
    Vars vars{};
    Node headNode{};
    vars.head = &headNode;
    std::mt19937 rng(1360);
    const vo::Frame frame{0x20, 8};
    long long written = 0, inserted = 0;
    for (int i = 0; i < 200000; ++i) {
        const std::string key = "v" + std::to_string(rng() % 3000);
        const std::int32_t value = static_cast<std::int32_t>(rng());
        // What the effect's walk leaves: the node, or null / the head when the name is missing.
        Node* walk = Find(vars, key);
        Node* left = walk != nullptr ? walk : ((rng() & 1) ? nullptr : vars.head);
        const auto f = Frame(left, reinterpret_cast<Node*>(0x1234));
        void* ours = vo::FoundNode(f.data(), frame, &vars);
        Vars model = vars;  // shares the nodes: the model's store writes the same node the game's would
        if (ours == nullptr) {
            assert(walk == nullptr);
            Store(vars, key, value);  // the game's store
            ++inserted;
        } else {
            assert(ours == walk);
            vo::Store(ours, value);
            assert(Find(model, key)->value == value && vo::Value(ours) == value);
            ++written;
        }
    }
    assert(written > 0 && inserted > 0);
    for (Node* n : vars.nodes) delete n;
    std::printf("variable_op: %lld stores written to the walk's node, %lld new variables left to the store\n", written,
                inserted);
    return 0;
}
