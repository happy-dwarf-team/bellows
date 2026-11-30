// trade_downstream_core.hpp: Build and Answer against the game's walk written out, on graphs laid out at the
// game's offsets (random acyclic graphs with links to invalid indices and repeated links, a cycle, a changed
// definition), and, with BELLOWS_TRADE_DOWNSTREAM_CORPUS, against the game's own answers: a corpus the lab writes
// by running 0xB5BD90 under a CPU emulator (eu4-engine-lab scripts/trade_downstream_corpus.py --out). Without
// the variable (CI) that part is skipped.
#include "../src/modules/trade_downstream_core.hpp"

#include <algorithm>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <random>
#include <sstream>
#include <string>
#include <vector>

using namespace sb::trade;

namespace {

template <class T>
void Put(unsigned char* base, std::size_t offset, T value) {
    std::memcpy(base + offset, &value, sizeof(T));
}

// Nodes, definitions, records and targets at the game's offsets; index i of `edges` is node i.
struct Graph {
    std::vector<unsigned char> nodes, manager = std::vector<unsigned char>(0x40), nullNode;
    std::vector<std::unique_ptr<unsigned char[]>> blocks;

    explicit Graph(const std::vector<std::vector<std::int32_t>>& edges) {
        nodes.assign(edges.size() * kNodeStride + 1, 0);
        nullNode.assign(kNodeStride, 0);
        unsigned char* nullDefinition = Block(0xB0);
        Put(nullNode.data(), kNodeDefinition, nullDefinition);
        for (std::size_t i = 0; i < edges.size(); ++i) {
            unsigned char* definition = Block(0xB0);
            unsigned char* records = Block(kRecordStride * (edges[i].size() + 1));
            for (std::size_t j = 0; j < edges[i].size(); ++j) {
                unsigned char* target = Block(0xE0);
                Put(target, kTargetIndex, edges[i][j]);
                Put(records + j * kRecordStride, kRecordTarget, target);
            }
            Put(definition, kDefinitionOutBegin, records);
            Put(definition, kDefinitionOutEnd, records + edges[i].size() * kRecordStride);
            Put(Node(static_cast<std::int32_t>(i)), kNodeDefinition, definition);
        }
        Put(manager.data(), kManagerNodes, nodes.data());
        Put(manager.data(), kManagerCount, static_cast<std::int32_t>(edges.size()));
    }
    unsigned char* Block(std::size_t n) {
        blocks.emplace_back(new unsigned char[n]());
        return blocks.back().get();
    }
    unsigned char* Node(std::int32_t i) { return i < 0 ? nullNode.data() : nodes.data() + i * kNodeStride; }
};

std::vector<std::vector<std::int32_t>> RandomDag(std::mt19937_64& rng, int n) {
    std::vector<std::vector<std::int32_t>> edges(n);
    for (int a = 0; a < n; ++a) {
        const int k = static_cast<int>(rng() % 5);
        for (int j = 0; j < k; ++j) {
            if (rng() % 20 == 0) edges[a].push_back(static_cast<std::int32_t>(rng() % 3 == 0 ? 0 : rng() % 2 ? -1 : n + 2));
            else if (a + 1 < n) edges[a].push_back(a + 1 + static_cast<std::int32_t>(rng() % (n - a - 1)));
        }
        if (!edges[a].empty() && rng() % 10 == 0) edges[a].push_back(edges[a][0]);
    }
    return edges;
}

long long Compare(Graph& g, const Table& t, int n, long long& tabled) {
    long long cases = 0;
    for (int a = -1; a < n; ++a)
        for (int b = -1; b < n; ++b) {
            const int answer = Answer(t, g.Node(a), g.Node(b));
            const bool game = DownstreamReference(g.Node(a), g.Node(b), g.manager.data(), g.nullNode.data());
            if (answer >= 0) {
                assert((answer != 0) == game);
                ++tabled;
            }
            ++cases;
        }
    return cases;
}

void RandomGraphs() {
    std::mt19937_64 rng(1);
    long long cases = 0, tabled = 0;
    for (int round = 0; round < 3000; ++round) {
        const int n = 1 + static_cast<int>(rng() % 70);
        auto edges = RandomDag(rng, n);
        // Shuffle the node indices so links also point to lower indices (still acyclic).
        std::vector<std::int32_t> perm(n);
        for (int i = 0; i < n; ++i) perm[i] = i;
        std::shuffle(perm.begin(), perm.end(), rng);
        std::vector<std::vector<std::int32_t>> shuffled(n);
        for (int a = 0; a < n; ++a)
            for (std::int32_t t : edges[a]) shuffled[perm[a]].push_back(t >= 1 && t < n ? perm[t] : t);
        for (auto& e : shuffled)
            for (auto& t : e)
                if (t == 0) t = -1;  // perm may send a node to index 0, which the walk reads as the null node
        Graph g(shuffled);
        Table t;
        // A link to index 0 after the shuffle would make node 0 unreachable, not a cycle: Build accepts it.
        assert(Build(g.manager.data(), t));
        cases += Compare(g, t, n, tabled);
    }
    std::printf("random graphs: %lld pairs, %lld answered by the table, the same answers\n", cases, tabled);
}

void Refusals() {
    {
        Graph g({{1}, {2}, {1}});  // 1 -> 2 -> 1
        Table t;
        assert(!Build(g.manager.data(), t));
    }
    {
        Graph g({{1}, {1}});  // a node linked to itself
        Table t;
        assert(!Build(g.manager.data(), t));
    }
    {
        Graph g({{1}, {}});
        Table t;
        assert(Build(g.manager.data(), t));
        assert(Answer(t, g.Node(0), g.Node(1)) == 1);
        // Node 0 gets another definition after the build: the table no longer answers for it.
        unsigned char* other = g.Block(0xB0);
        Put(g.Node(0), kNodeDefinition, other);
        assert(Answer(t, g.Node(0), g.Node(1)) == -1);
        // A pointer that is not a node of the array, and one inside a node.
        assert(Answer(t, g.Node(0) + 8, g.Node(1)) == -1);
        assert(Answer(t, g.Node(1), g.Node(0) + 8) == 0);
    }
    {
        Graph g({{1, 5}, {}});  // 5 is outside 1..count-1: the null node, which the table does not know
        Table t;
        assert(Build(g.manager.data(), t));
        assert(Answer(t, g.Node(0), g.Node(1)) == -1);
        assert(Answer(t, g.Node(1), g.Node(1)) == 1);
    }
    std::printf("refusals: a cycle, a changed definition, a pointer off the array, a link to the null node\n");
}

// G <node links: targets comma-separated, nodes separated by ';'>   then   Q <a> <b> <game answer 0/1>
int Corpus(const char* path) {
    std::ifstream in(path);
    if (!in) {
        std::printf("game corpus: cannot open %s\n", path);
        return 1;
    }
    long long cases = 0, tabled = 0, differences = 0, graphs = 0;
    std::unique_ptr<Graph> g;
    Table t;
    bool built = false;
    int n = 0;
    std::string line;
    while (std::getline(in, line)) {
        if (line.empty() || line[0] == '#') continue;
        if (line[0] == 'G') {
            std::vector<std::vector<std::int32_t>> edges(1);
            for (std::size_t i = 2; i < line.size(); ++i) {
                if (line[i] == ';') edges.emplace_back();
                else if (line[i] == ',') continue;
                else {
                    std::size_t used = 0;
                    edges.back().push_back(std::stoi(line.substr(i), &used));
                    i += used - 1;
                }
            }
            n = static_cast<int>(edges.size());
            g = std::make_unique<Graph>(edges);
            t = Table();
            built = Build(g->manager.data(), t);
            ++graphs;
            continue;
        }
        std::istringstream q(line.substr(2));
        int a = 0, b = 0, game = 0;
        q >> a >> b >> game;
        ++cases;
        if (!built) continue;
        const int answer = Answer(t, g->Node(a), g->Node(b));
        if (answer < 0) continue;
        ++tabled;
        if (answer != game && ++differences <= 10) std::printf("difference: n=%d a=%d b=%d game=%d table=%d\n", n, a, b, game, answer);
    }
    std::printf("game corpus: %lld graphs, %lld cases, %lld answered by the table, %lld differences\n", graphs, cases,
                tabled, differences);
    return differences == 0 && tabled > 0 ? 0 : 1;
}

}  // namespace

int main() {
    RandomGraphs();
    Refusals();
    if (const char* corpus = std::getenv("BELLOWS_TRADE_DOWNSTREAM_CORPUS"); corpus != nullptr && *corpus != '\0')
        return Corpus(corpus);
    std::printf("game corpus: skipped (BELLOWS_TRADE_DOWNSTREAM_CORPUS not set)\n");
    return 0;
}
