// variable_index: the name table, the per-province tables and the province arithmetic, against MSVC's own
// std::unordered_map with the game's hash as the reference walk (the game's map is the same MSVC template: its walk
// 0x1FD1A0 is that map's find). That the redirected calls in the game answer the same nodes is a lab test ("verify").
//
// With SB_VARIABLE_INDEX_CORPUS set to a file of `province<TAB>name` lines (the lab writes it from a save's
// `variables` blocks), it also builds every province's map from it, replays a census-like walk (every province,
// a run of names each) through the index and through the reference walk, checks every answer and prints the time
// per lookup of both.
#include "modules/variable_index_core.hpp"

#include <cassert>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <random>
#include <string>
#include <unordered_map>
#include <vector>

namespace {

struct GameHasher {
    std::size_t operator()(const std::string& s) const noexcept { return sb::vi::GameHash(s.c_str()); }
};
using Map = std::unordered_map<std::string, int, GameHasher>;

int g_failures = 0;
#define CHECK(cond)                                                                    \
    do {                                                                               \
        if (!(cond)) {                                                                 \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                \
            ++g_failures;                                                              \
        }                                                                              \
    } while (0)

sb::vi::Name NameOf(const std::string& s) { return {s.data(), s.size()}; }

// The reference walk: the node (the pair's address) or null.
void* Walk(Map& m, const std::string& s) {
    auto it = m.find(s);
    return it == m.end() ? nullptr : static_cast<void*>(&*it);
}

// The module's lookup for one province, as variable_index.cpp does it: the index, else the walk, whose found node
// is remembered.
void* IndexFind(sb::vi::Index& index, std::size_t owner, Map& m, const std::string& s, bool* answered = nullptr) {
    const std::uint32_t hash = sb::vi::GameHash(s.c_str());
    std::uint32_t id = index.names().Find(hash, NameOf(s));
    if (id == 0) id = index.names().Get(hash, NameOf(s));
    if (id == 0) return Walk(m, s);
    if (void* node = index.Find(owner, id)) {
        if (answered) *answered = true;
        return node;
    }
    if (answered) *answered = false;
    void* found = Walk(m, s);
    if (found != nullptr) index.Put(owner, id, found);
    return found;
}

void TestGameString() {
    // An MSVC std::string: SSO bytes or a pointer, size at +0x10, capacity at +0x18.
    struct GameString {
        union {
            char buffer[16];
            const char* pointer;
        };
        std::size_t size, capacity;
    };
    GameString shortName{};
    std::memcpy(shortName.buffer, "arg", 3);
    shortName.size = 3;
    shortName.capacity = 15;
    sb::vi::Name n = sb::vi::ReadName(&shortName);
    CHECK(n.size == 3 && std::memcmp(n.data, "arg", 3) == 0 && n.data == shortName.buffer);
    const std::string longText = "a_rather_long_variable_name_on_the_heap";
    GameString longName{};
    longName.pointer = longText.c_str();
    longName.size = longText.size();
    longName.capacity = longText.size();
    n = sb::vi::ReadName(&longName);
    CHECK(n.size == longText.size() && n.data == longText.c_str());
    // The game's hash: FNV-1 32 with the byte sign-extended, up to the first NUL.
    CHECK(sb::vi::GameHash("") == 0x811C9DC5u);
    std::uint32_t h = 0x811C9DC5u;
    for (const char c : std::string("ab\xE9")) h = (h * 0x1000193u) ^ static_cast<std::uint32_t>(static_cast<std::int32_t>(c));
    CHECK(sb::vi::GameHash("ab\xE9") == h);
    CHECK(sb::vi::GameHash("ab\0cd") == sb::vi::GameHash("ab"));
}

void TestNames() {
    sb::vi::Names names;
    CHECK(names.Find(1, NameOf("x")) == 0);
    const std::uint32_t a = names.Get(sb::vi::GameHash("arg"), NameOf("arg"));
    const std::uint32_t b = names.Get(sb::vi::GameHash("arn"), NameOf("arn"));
    CHECK(a == 1 && b == 2);
    CHECK(names.Get(sb::vi::GameHash("arg"), NameOf("arg")) == a);
    // The same hash, other bytes (a name the walk tells apart by its compare): other ids.
    const std::uint32_t c = names.Get(7, NameOf("one"));
    const std::uint32_t d = names.Get(7, NameOf("two"));
    const std::uint32_t e = names.Get(7, NameOf("one_"));
    CHECK(c != d && c != e && d != e);
    CHECK(names.Find(7, NameOf("one")) == c && names.Find(7, NameOf("two")) == d);
    // Names that hash alike only up to a NUL: told apart by their bytes.
    const std::string withNul("ab\0cd", 5), plain("ab");
    const std::uint32_t f = names.Get(sb::vi::GameHash(withNul.c_str()), NameOf(withNul));
    const std::uint32_t g = names.Get(sb::vi::GameHash(plain.c_str()), NameOf(plain));
    CHECK(f != g && f != 0 && g != 0);
    // Long names: the first 16 bytes alike, the rest not.
    const std::string l1 = "census_population_class_nobles", l2 = "census_population_class_clergy";
    const std::uint32_t i1 = names.Get(9, NameOf(l1)), i2 = names.Get(9, NameOf(l2));
    CHECK(i1 != i2 && names.Find(9, NameOf(l1)) == i1 && names.Find(9, NameOf(l2)) == i2);
    // Growth keeps every id.
    std::vector<std::pair<std::string, std::uint32_t>> all;
    for (int k = 0; k < 20000; ++k) {
        std::string s = "v" + std::to_string(k);
        all.emplace_back(s, names.Get(sb::vi::GameHash(s.c_str()), NameOf(s)));
    }
    for (const auto& [s, id] : all) CHECK(names.Find(sb::vi::GameHash(s.c_str()), NameOf(s)) == id);
    // Full: no more ids, existing ones still found.
    sb::vi::Names full;
    for (std::uint32_t k = 0; k < sb::vi::Names::kMaxIds; ++k) {
        std::string s = "n" + std::to_string(k);
        CHECK(full.Get(sb::vi::GameHash(s.c_str()), NameOf(s)) == k + 1);
    }
    CHECK(full.Get(1, NameOf("one more")) == 0);
    CHECK(full.Find(sb::vi::GameHash("n5"), NameOf("n5")) == 6);
}

void TestOwnerTable() {
    sb::vi::OwnerTable t;
    int nodes[300];
    CHECK(t.Find(1) == nullptr);
    for (std::uint32_t id = 1; id <= 300; ++id) CHECK(t.Put(id * 211 % 0xFFFF + 1, &nodes[id - 1]));
    for (std::uint32_t id = 1; id <= 300; ++id) CHECK(t.Find(id * 211 % 0xFFFF + 1) == &nodes[id - 1]);
    CHECK(t.Count() == 300 && t.Capacity() >= 600);
    CHECK(t.Find(0xFFFF) == nullptr || 0xFFFF == 300 * 211 % 0xFFFF + 1);
    CHECK(!t.Put(0, &nodes[0]));
    CHECK(!t.Put(0x10000, &nodes[0]));
    CHECK(!t.Put(5, reinterpret_cast<void*>(std::uintptr_t{1} << 48)));
    t.Clear();
    CHECK(t.Find(212) == nullptr && t.Count() == 0);
}

void TestProvinceOf() {
    using sb::vi::ProvinceOf;
    const std::uintptr_t begin = 0x100000, size = 0x2E10, map = 0x248, end = begin + 10 * size;
    CHECK(ProvinceOf(begin + map, begin, end, size, map) == 0);
    CHECK(ProvinceOf(begin + 9 * size + map, begin, end, size, map) == 9);
    CHECK(ProvinceOf(begin + 10 * size + map, begin, end, size, map) == -1);
    CHECK(ProvinceOf(begin + 3 * size + map + 8, begin, end, size, map) == -1);
    CHECK(ProvinceOf(begin + map - 1, begin, end, size, map) == -1);
    CHECK(ProvinceOf(begin + map, 0, 0, size, map) == -1);
    CHECK(ProvinceOf(0x10, begin, end, size, map) == -1);
}

// Random inserts, lookups and clears over several provinces: every answer is the reference walk's node.
void TestAgainstWalk() {
    std::mt19937 rng(12345);
    constexpr int kOwners = 40, kNames = 600;
    std::vector<std::string> pool;
    for (int k = 0; k < kNames; ++k) {
        switch (k % 5) {
        case 0: pool.push_back(std::string(1, static_cast<char>('a' + k % 26)) + std::to_string(k)); break;
        case 1: pool.push_back("pop_class_" + std::to_string(k) + "_long_enough_for_the_heap"); break;
        case 2: pool.push_back(std::string("\xC3\xA9t") + std::to_string(k)); break;
        case 3: pool.push_back(pool[k - 1] + "x"); break;  // a name that extends another
        default: pool.push_back(std::string("n\0", 2) + std::to_string(k)); break;  // a NUL inside
        }
    }
    std::vector<Map> maps(kOwners);
    sb::vi::Index index;
    index.Resize(kOwners);
    std::uint64_t answered = 0, lookups = 0;
    for (int step = 0; step < 400000; ++step) {
        const int owner = static_cast<int>(rng() % kOwners);
        const std::string& name = pool[rng() % kNames];
        const unsigned op = rng() % 1000;
        if (op < 300) {
            maps[owner][name] += 1;  // insert or update, as the game's write does
        } else if (op == 300 && rng() % 64 == 0) {
            index.Drop(owner);  // the module drops first, then the game frees the nodes
            maps[owner].clear();
        } else if (op == 301 && rng() % 512 == 0) {
            index.Resize(kOwners);  // a new array: everything dropped
        } else if (op >= 302) {
            bool hit = false;
            void* ours = IndexFind(index, owner, maps[owner], name, &hit);
            CHECK(ours == Walk(maps[owner], name));
            using Entry = std::pair<const std::string, int>;
            if (ours != nullptr) CHECK(static_cast<Entry*>(ours)->first == name);
            answered += hit;
            ++lookups;
        }
        if (g_failures > 20) return;
    }
    std::printf("against the walk: %llu lookups, %llu answered by the index\n", static_cast<unsigned long long>(lookups),
                static_cast<unsigned long long>(answered));
    CHECK(answered > lookups / 2);
}

// The corpus: each province's names from a save; a census-like replay timed both ways.
void TestCorpus(const char* path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        std::printf("FAIL: cannot open %s\n", path);
        ++g_failures;
        return;
    }
    std::vector<Map> maps;
    std::vector<std::vector<std::string>> byProvince;
    std::string line;
    std::size_t entries = 0;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const auto tab = line.find('\t');
        if (tab == std::string::npos) continue;
        const std::size_t p = std::strtoul(line.c_str(), nullptr, 10);
        if (p >= maps.size()) {
            maps.resize(p + 1);
            byProvince.resize(p + 1);
        }
        std::string name = line.substr(tab + 1);
        maps[p][name] = static_cast<int>(entries);
        byProvince[p].push_back(std::move(name));
        ++entries;
    }
    // The walk: every province in turn, the same run of K names each (a census block), names spread over the
    // province's set; then again (a second effect over the same names).
    std::mt19937 rng(7);
    std::vector<std::pair<std::size_t, const std::string*>> walk;
    for (int pass = 0; pass < 3; ++pass) {
        for (std::size_t p = 0; p < maps.size(); ++p) {
            const auto& names = byProvince[p];
            if (names.empty()) continue;
            const std::size_t start = rng() % names.size();
            for (std::size_t k = 0; k < 40; ++k) walk.emplace_back(p, &names[(start + k * 37) % names.size()]);
        }
    }
    sb::vi::Index index;
    index.Resize(maps.size());
    // Fill pass (the index's first sight of every name), then timed passes.
    std::size_t mismatches = 0;
    for (const auto& [p, s] : walk)
        if (IndexFind(index, p, maps[p], *s) != Walk(maps[p], *s)) ++mismatches;
    CHECK(mismatches == 0);
    using Clock = std::chrono::steady_clock;
    // Evict between runs: touch a buffer larger than the last-level cache.
    std::vector<char> evict(std::size_t{256} << 20, 1);
    const auto flush = [&] {
        volatile char sink = 0;
        for (std::size_t i = 0; i < evict.size(); i += 64) sink += evict[i]++;
    };
    double gameNs = 0, indexNs = 0;
    std::uintptr_t sink = 0;
    for (int rep = 0; rep < 5; ++rep) {
        flush();
        auto t0 = Clock::now();
        for (const auto& [p, s] : walk) sink += reinterpret_cast<std::uintptr_t>(Walk(maps[p], *s));
        auto t1 = Clock::now();
        flush();
        auto t2 = Clock::now();
        for (const auto& [p, s] : walk) sink += reinterpret_cast<std::uintptr_t>(IndexFind(index, p, maps[p], *s));
        auto t3 = Clock::now();
        gameNs += std::chrono::duration<double, std::nano>(t1 - t0).count();
        indexNs += std::chrono::duration<double, std::nano>(t3 - t2).count();
    }
    const double n = 5.0 * static_cast<double>(walk.size());
    std::printf("corpus: %zu provinces, %zu entries, %zu names; %zu lookups a pass, 0 mismatches=%s\n", maps.size(),
                entries, index.names().Count(), walk.size(), mismatches == 0 ? "yes" : "no");
    std::printf("time per lookup (cold caches each pass): walk %.1f ns, index %.1f ns (%llu)\n", gameNs / n,
                indexNs / n, static_cast<unsigned long long>(sink & 1));
}

}  // namespace

int main() {
    TestGameString();
    TestNames();
    TestOwnerTable();
    TestProvinceOf();
    TestAgainstWalk();
    if (const char* corpus = std::getenv("SB_VARIABLE_INDEX_CORPUS")) TestCorpus(corpus);
    if (g_failures != 0) {
        std::printf("%d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("variable_index: all tests passed\n");
    return 0;
}
