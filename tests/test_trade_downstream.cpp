// trade_downstream_core.hpp: Downstream against the game's walk written out, on graphs laid out at the game's
// offsets (random acyclic graphs with links to invalid indices and repeated links, cycles, links rewritten in place
// between calls as a random New World does), and, with BELLOWS_TRADE_DOWNSTREAM_CORPUS, against the game's own
// answers: a corpus the lab writes by running 0xB5BD90 under a CPU emulator (eu4-engine-lab
// scripts/trade_downstream_corpus.py --out), whose first graph is the base game's; on that graph it also times the
// walk against the game's walk written out. Without the variable (CI) that part is skipped.
#include "../src/modules/trade_downstream_core.hpp"

#include <algorithm>
#include <cassert>
#include <chrono>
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

// Every ordered pair (the null node as -1 included) against the reference; the cases the walk answers must agree.
long long Compare(Graph& g, int n, Walk& w, long long& answered) {
    long long cases = 0;
    for (int a = -1; a < n; ++a)
        for (int b = -1; b < n; ++b) {
            const int answer = Downstream(g.manager.data(), g.Node(a), g.Node(b), w);
            if (answer >= 0) {
                const bool game = DownstreamReference(g.Node(a), g.Node(b), g.manager.data(), g.nullNode.data());
                assert((answer != 0) == game);
                ++answered;
            }
            ++cases;
        }
    return cases;
}

std::vector<std::vector<std::int32_t>> Shuffled(std::mt19937_64& rng, const std::vector<std::vector<std::int32_t>>& edges) {
    const int n = static_cast<int>(edges.size());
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
    return shuffled;
}

void RandomGraphs() {
    std::mt19937_64 rng(1);
    Walk w;
    long long cases = 0, answered = 0;
    for (int round = 0; round < 3000; ++round) {
        const int n = 1 + static_cast<int>(rng() % 70);
        Graph g(Shuffled(rng, RandomDag(rng, n)));
        cases += Compare(g, n, w, answered);
    }
    std::printf("random graphs: %lld pairs, %lld answered by the walk, the same answers\n", cases, answered);
    assert(answered > cases / 2);
}

// The links of the existing definitions rewritten in place between calls (what a random New World does to the
// base game's definitions), the arrays and the count unchanged: every answer follows the graph of the moment.
void RewrittenInPlace() {
    std::mt19937_64 rng(2);
    Walk w;
    long long cases = 0, answered = 0, changed = 0;
    for (int round = 0; round < 400; ++round) {
        const int n = 2 + static_cast<int>(rng() % 60);
        Graph g(Shuffled(rng, RandomDag(rng, n)));
        std::vector<int> before;
        for (int a = 0; a < n; ++a)
            for (int b = 0; b < n; ++b) before.push_back(Downstream(g.manager.data(), g.Node(a), g.Node(b), w));
        // Same nodes, same definitions, same record vectors: only the target indices change.
        Graph other(Shuffled(rng, RandomDag(rng, n)));
        for (int i = 0; i < n; ++i) {
            const auto* definition = At<const unsigned char*>(g.Node(i), kNodeDefinition);
            const auto* from = At<const unsigned char*>(At<const unsigned char*>(other.Node(i), kNodeDefinition), kDefinitionOutBegin);
            const auto* fromEnd = At<const unsigned char*>(At<const unsigned char*>(other.Node(i), kNodeDefinition), kDefinitionOutEnd);
            auto* records = const_cast<unsigned char*>(At<const unsigned char*>(definition, kDefinitionOutBegin));
            const auto* end = At<const unsigned char*>(definition, kDefinitionOutEnd);
            // As many records as fit in the old vector; the rest of the old vector's records lose their links.
            const std::size_t room = static_cast<std::size_t>(end - records) / kRecordStride;
            const std::size_t want = static_cast<std::size_t>(fromEnd - from) / kRecordStride;
            for (std::size_t j = 0; j < room; ++j) {
                auto* target = const_cast<unsigned char*>(At<const unsigned char*>(records + j * kRecordStride, kRecordTarget));
                const std::int32_t t = j < want ? At<std::int32_t>(At<const unsigned char*>(from + j * kRecordStride, kRecordTarget), kTargetIndex) : -1;
                Put(target, kTargetIndex, t);
            }
            Put(const_cast<unsigned char*>(definition), kDefinitionOutEnd, records + std::min(room, want) * kRecordStride);
        }
        std::size_t k = 0;
        for (int a = 0; a < n; ++a)
            for (int b = 0; b < n; ++b, ++k) {
                const int answer = Downstream(g.manager.data(), g.Node(a), g.Node(b), w);
                ++cases;
                if (answer < 0) continue;
                ++answered;
                assert((answer != 0) == DownstreamReference(g.Node(a), g.Node(b), g.manager.data(), g.nullNode.data()));
                if (before[k] >= 0 && before[k] != answer) ++changed;
            }
    }
    std::printf("links rewritten in place: %lld pairs, %lld answered, %lld answers changed with the graph, the same as the game's\n",
                cases, answered, changed);
    assert(changed > 0);
}

void Refusals() {
    Walk w;
    {
        Graph g({{1}, {2}, {1}});  // 1 -> 2 -> 1
        assert(Downstream(g.manager.data(), g.Node(1), g.Node(0), w) == -1);
        assert(Downstream(g.manager.data(), g.Node(0), g.Node(2), w) == 1);  // found before the cycle closes
        assert(Downstream(g.manager.data(), g.Node(1), g.Node(1), w) == 1);
    }
    {
        Graph g({{1}, {1}});  // a node linked to itself
        assert(Downstream(g.manager.data(), g.Node(1), g.Node(0), w) == -1);
    }
    {
        Graph g({{1}, {}});
        assert(Downstream(g.manager.data(), g.Node(0), g.Node(1), w) == 1);
        // A pointer that is not a node of the array, and one inside a node.
        assert(Downstream(g.manager.data(), g.Node(0) + 8, g.Node(1), w) == -1);
        assert(Downstream(g.manager.data(), g.Node(1), g.Node(0) + 8, w) == 0);
        // A node without a definition.
        Put(g.Node(1), kNodeDefinition, static_cast<const unsigned char*>(nullptr));
        assert(Downstream(g.manager.data(), g.Node(0), g.Node(0) + 8, w) == -1);
    }
    {
        Graph g({{1, 5}, {}});  // 5 is outside 1..count-1: the null node, whose links the walk does not read
        assert(Downstream(g.manager.data(), g.Node(0), g.Node(1), w) == 1);  // found first
        assert(Downstream(g.manager.data(), g.Node(0), g.Node(0) + 8, w) == -1);
        assert(Downstream(g.manager.data(), g.Node(1), g.Node(1), w) == 1);
    }
    {
        // 0 -> 1, 0 -> 2, 1 -> 3, 2 -> 3: 3 is entered once from 1, finished, and met again from 2 (not a cycle).
        Graph g({{1, 2}, {3}, {3}, {}});
        assert(Downstream(g.manager.data(), g.Node(0), g.Node(3), w) == 1);
        assert(Downstream(g.manager.data(), g.Node(1), g.Node(2), w) == 0);
        assert(Downstream(g.manager.data(), g.Node(0), g.Node(0) + 8, w) == 0);
    }
    std::printf("refusals: a cycle, a pointer off the array, a node without a definition, a link to the null node\n");
}

// Every pair of the first corpus graph, many times over: the walk against the game's walk written out (a stand-in
// for the game's own cost, which the lab measures under the emulator in instructions).
void Timing(Graph& g, const std::vector<std::pair<int, int>>& pairs, Walk& w) {
    if (pairs.empty()) return;
    constexpr int kRounds = 50;
    long long sink = 0;
    const auto t0 = std::chrono::steady_clock::now();
    for (int r = 0; r < kRounds; ++r)
        for (const auto& [a, b] : pairs) sink += Downstream(g.manager.data(), g.Node(a), g.Node(b), w);
    const auto t1 = std::chrono::steady_clock::now();
    for (int r = 0; r < kRounds; ++r)
        for (const auto& [a, b] : pairs) sink += DownstreamReference(g.Node(a), g.Node(b), g.manager.data(), g.nullNode.data());
    const auto t2 = std::chrono::steady_clock::now();
    const double calls = static_cast<double>(kRounds) * static_cast<double>(pairs.size());
    std::printf("first corpus graph, %zu pairs x %d: walk %.1f ns a call, the game's walk written out %.1f ns (%lld)\n",
                pairs.size(), kRounds, std::chrono::duration<double, std::nano>(t1 - t0).count() / calls,
                std::chrono::duration<double, std::nano>(t2 - t1).count() / calls, sink);
}

// G <node links: targets comma-separated, nodes separated by ';'>   then   Q <a> <b> <game answer 0/1>
int Corpus(const char* path) {
    std::ifstream in(path);
    if (!in) {
        std::printf("game corpus: cannot open %s\n", path);
        return 1;
    }
    long long cases = 0, answered = 0, differences = 0, graphs = 0;
    std::vector<std::unique_ptr<Graph>> kept;  // every graph, so the first one stays for the timing
    std::vector<std::pair<int, int>> first;
    Walk w;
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
            kept.push_back(std::make_unique<Graph>(edges));
            ++graphs;
            continue;
        }
        Graph& g = *kept.back();
        std::istringstream q(line.substr(2));
        int a = 0, b = 0, game = 0;
        q >> a >> b >> game;
        ++cases;
        if (graphs == 1) first.push_back({a, b});
        const int answer = Downstream(g.manager.data(), g.Node(a), g.Node(b), w);
        if (answer < 0) continue;
        ++answered;
        if (answer != game && ++differences <= 10) std::printf("difference: n=%d a=%d b=%d game=%d walk=%d\n", n, a, b, game, answer);
    }
    std::printf("game corpus: %lld graphs, %lld cases, %lld answered by the walk, %lld differences\n", graphs, cases,
                answered, differences);
    if (!kept.empty()) Timing(*kept.front(), first, w);
    return differences == 0 && answered > 0 ? 0 : 1;
}

}  // namespace

int main() {
    RandomGraphs();
    RewrittenInPlace();
    Refusals();
    if (const char* corpus = std::getenv("BELLOWS_TRADE_DOWNSTREAM_CORPUS"); corpus != nullptr && *corpus != '\0')
        return Corpus(corpus);
    std::printf("game corpus: skipped (BELLOWS_TRADE_DOWNSTREAM_CORPUS not set)\n");
    return 0;
}
