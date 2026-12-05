// variable_write: the game's fixed-point text, the game's order of a block and the block's bytes, against references
// built the way 0xD7C500 does it (pair<std::string, int>::operator< with a stable sort, five pieces per line,
// snprintf of "%d.%03d"). With BELLOWS_VARIABLE_WRITE_CORPUS set, also against the blocks the game's own 0xD7C500
// wrote under the lab's emulator (scripts/variable_write_corpus.py); without it that part is skipped, as in CI.
#include "modules/variable_write_core.hpp"
#include "modules/variable_write_prefetch.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cassert>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <random>
#include <string>
#include <utility>
#include <vector>

namespace {

// 0x246BC0 as written: the format string chosen by the sign of r and q, then snprintf.
std::string GameFixed(std::int32_t v) {
    const std::int32_t q = v / 1000;
    std::int32_t r = v - 1000 * q;
    const char* format = "%d.%03d";
    if (r < 0) {
        r = -r;
        if (q >= 0) format = "-%d.%03d";
    }
    char buffer[0x200];
    std::snprintf(buffer, 0x1FF, format, q, r);
    return buffer;
}

std::string Module(std::int32_t v) {
    char buffer[16];
    return std::string(buffer, sb::vw::FormatFixed(v, buffer));
}

void TestFormat() {
    const std::int32_t edges[] = {0,       1,          -1,         999,      -999,     1000,      -1000, 1001,
                                  -1001,   999999,     -999999,    1000000,  -1000000, INT_MAX,   INT_MIN, INT_MAX - 1,
                                  INT_MIN + 1, 2147483000, -2147483000, 2147482999, -2147482999, 500, -500, -1500};
    for (std::int32_t v : edges) {
        if (GameFixed(v) != Module(v)) std::printf("fixed %d: game '%s', module '%s'\n", v, GameFixed(v).c_str(), Module(v).c_str());
        assert(GameFixed(v) == Module(v));
    }
    for (std::int32_t v = -(1 << 21); v <= (1 << 21); ++v) assert(GameFixed(v) == Module(v));
    std::mt19937 random(12345);
    std::uniform_int_distribution<std::int32_t> any(INT_MIN, INT_MAX);
    for (int i = 0; i < 1000000; ++i) {
        const std::int32_t v = any(random);
        assert(GameFixed(v) == Module(v));
    }
    assert(Module(-500) == "-0.500" && Module(-1500) == "-1.500" && Module(INT_MIN) == "-2147483.648" && Module(7) == "0.007");
}

// The game's block: the pairs sorted by operator< (stable), then indent, name, equals, value, newline per line.
std::string GameBlock(std::vector<std::pair<std::string, std::int32_t>> pairs, const sb::vw::Pieces& pieces) {
    std::stable_sort(pairs.begin(), pairs.end());
    std::string out;
    for (const auto& [name, value] : pairs) out += pieces.indent + name + pieces.equals + GameFixed(value) + pieces.newline;
    return out;
}

std::string ModuleBlock(const std::vector<std::pair<std::string, std::int32_t>>& pairs, const sb::vw::Pieces& pieces) {
    std::vector<sb::vw::Entry> entries;
    for (const auto& [name, value] : pairs) entries.push_back(sb::vw::MakeEntry(name.c_str(), value));
    sb::vw::Sort(entries);
    std::string out;
    sb::vw::Emit(entries, pieces, out);
    return out;
}

std::string RandomName(std::mt19937& random, const std::vector<std::string>& earlier) {
    // Short names as in saves ("aab"), long ones, bytes above 0x7F (memcmp is unsigned) and prefixes of earlier
    // names (the shorter name first).
    static const std::string alphabet = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.\xC3\xA9\xFF\x80";
    std::uniform_int_distribution<int> pick(0, static_cast<int>(alphabet.size()) - 1);
    std::uniform_int_distribution<int> shape(0, 9);
    const int kind = shape(random);
    if (kind == 0 && !earlier.empty()) {
        const std::string& base = earlier[std::uniform_int_distribution<std::size_t>(0, earlier.size() - 1)(random)];
        return base.substr(0, std::uniform_int_distribution<std::size_t>(1, base.size())(random));
    }
    if (kind == 1 && !earlier.empty()) {
        std::string base = earlier[std::uniform_int_distribution<std::size_t>(0, earlier.size() - 1)(random)];
        base += alphabet[pick(random)];
        return base;
    }
    const int length = kind < 6 ? std::uniform_int_distribution<int>(1, 4)(random) : std::uniform_int_distribution<int>(5, 40)(random);
    std::string name;
    for (int i = 0; i < length; ++i) name += alphabet[pick(random)];
    return name;
}

void TestBlocks() {
    const sb::vw::Pieces save{"\t\t\t", "=", "\n"};
    const sb::vw::Pieces odd{std::string(0x1FF, ' '), " = ", "\r\n"};
    std::mt19937 random(777);
    std::uniform_int_distribution<std::int32_t> value(-5000000, 5000000);
    for (int size : {0, 1, 2, 31, 32, 33, 100, 4705}) {
        for (int round = 0; round < 20; ++round) {
            std::vector<std::pair<std::string, std::int32_t>> pairs;
            std::vector<std::string> names;
            while (static_cast<int>(pairs.size()) < size) {
                std::string name = RandomName(random, names);
                if (std::find(names.begin(), names.end(), name) != names.end()) continue;  // a map's keys are unique
                names.push_back(name);
                pairs.emplace_back(name, round % 5 == 0 ? INT_MIN + round : value(random));
            }
            for (const sb::vw::Pieces& pieces : {save, odd}) {
                const std::string game = GameBlock(pairs, pieces);
                const std::string module = ModuleBlock(pairs, pieces);
                if (game != module) std::printf("block of %d (round %d) differs\n", size, round);
                assert(game == module);
            }
        }
    }
    // Names equal up to a NUL (std::string keys "a\0b", "a\0c"): the game copies them up to the NUL, so equal entries
    // write equal lines whatever their order.
    const char a[] = "ab\0x", b[] = "ab\0y";
    std::vector<sb::vw::Entry> entries = {sb::vw::MakeEntry(a, 5), sb::vw::MakeEntry(b, 5), sb::vw::MakeEntry("ab", 4)};
    sb::vw::Sort(entries);
    std::string out;
    sb::vw::Emit(entries, save, out);
    assert(out == "\t\t\tab=0.004\n\t\t\tab=0.005\n\t\t\tab=0.005\n");
}

void TestPieces() {
    assert(sb::vw::Indent(0, '\t').empty() && sb::vw::Indent(-3, '\t').empty() && sb::vw::Indent(3, '\0').empty());
    assert(sb::vw::Indent(3, '\t') == "\t\t\t" && sb::vw::Indent(0x7FFFFFFF, '\t').size() == 0x1FF);
    // An MSVC std::string: the SSO buffer, or a pointer when the capacity is 16 or more.
    unsigned char small[32] = {};
    std::memcpy(small, "=", 2);
    std::size_t capacity = 15;
    std::memcpy(small + sb::vw::kStringCapacity, &capacity, sizeof capacity);
    assert(std::string(sb::vw::StringText(small)) == "=");
    const char* text = "a long string of more than sixteen bytes";
    unsigned char large[32] = {};
    std::memcpy(large, &text, sizeof text);
    capacity = 40;
    std::memcpy(large + sb::vw::kStringCapacity, &capacity, sizeof capacity);
    assert(sb::vw::StringText(large) == text);
    assert(sb::vw::Prefix("abc", 3) == 0x6162630000000000ull && sb::vw::Prefix("\xFF\x01", 2) == 0xFF01000000000000ull);
}

std::string Unhex(const std::string& hex) {
    std::string out;
    for (std::size_t i = 0; i + 1 < hex.size(); i += 2) out += static_cast<char>(std::stoi(hex.substr(i, 2), nullptr, 16));
    return out;
}

// The corpus: per block, a line "B <level> <count> <tab hex> <equals hex> <newline hex>", <count> lines
// "<name hex> <value>" in the game's list order, and a line with the hex of the bytes the game's 0xD7C500 wrote.
void TestCorpus() {
    const char* path = std::getenv("BELLOWS_VARIABLE_WRITE_CORPUS");
    if (path == nullptr || *path == '\0') {
        std::printf("variable_write corpus: skipped (BELLOWS_VARIABLE_WRITE_CORPUS not set)\n");
        return;
    }
    std::ifstream in(path);
    assert(in);
    std::size_t blocks = 0, variables = 0, bytes = 0, differ = 0;
    std::string tag;
    while (in >> tag) {
        assert(tag == "B");
        int level = 0;
        std::size_t count = 0;
        std::string tab, equals, newline;
        in >> level >> count >> tab >> equals >> newline;
        const std::string tabText = Unhex(tab == "-" ? "" : tab);
        sb::vw::Pieces pieces{sb::vw::Indent(level, tabText.empty() ? '\0' : tabText[0]), Unhex(equals == "-" ? "" : equals),
                              Unhex(newline == "-" ? "" : newline)};
        std::vector<std::string> names(count);
        std::vector<sb::vw::Entry> entries;
        for (std::size_t i = 0; i < count; ++i) {
            std::string hex;
            std::int32_t value = 0;
            in >> hex >> value;
            names[i] = Unhex(hex);
            entries.push_back({0, nullptr, 0, value});
        }
        for (std::size_t i = 0; i < count; ++i) entries[i] = sb::vw::MakeEntry(names[i].c_str(), entries[i].value);
        std::string gameHex;
        in >> gameHex;
        const std::string game = Unhex(gameHex == "-" ? "" : gameHex);
        sb::vw::Sort(entries);
        std::string module;
        sb::vw::Emit(entries, pieces, module);
        ++blocks;
        variables += count;
        bytes += game.size();
        if (module != game) {
            if (differ++ < 5) std::printf("corpus block %zu (%zu variables) differs\n", blocks, count);
        }
    }
    std::printf("variable_write corpus: %zu blocks, %zu variables, %zu bytes, %zu differ\n", blocks, variables, bytes, differ);
    assert(blocks > 0 && differ == 0);
}

}  // namespace

// variable_write_threads' session: every listed block taken in list order comes back with the worker's text, blocks
// the main thread skips are cancelled or waited for, a block outside the list drains the session, and no worker
// formats a block after the drain. Each order is run with several thread counts and windows.
void TestPrefetch() {
    using sb::vw::Prefetch;
    std::mt19937 random(7);
    for (int round = 0; round < 60; ++round) {
        const std::size_t n = 1 + random() % 400;
        std::vector<int> values(n);
        std::vector<const void*> order;
        for (std::size_t i = 0; i < n; ++i) {
            values[i] = static_cast<int>(random());
            order.push_back(&values[i]);
        }
        int outside = 0;
        std::atomic<bool> drained{false};
        std::atomic<int> afterDrain{0};
        const unsigned threads = static_cast<unsigned>(random() % 8);
        const std::size_t ahead = 1 + random() % 64;
        Prefetch p(order, ahead, std::chrono::seconds(5));
        p.Start(
            [&](const void* vars, std::string& out, std::size_t& count) {
                if (drained.load()) afterDrain.fetch_add(1);
                if (*static_cast<const int*>(vars) % 97 == 0) return false;  // a rare failure, from the value
                out = std::to_string(*static_cast<const int*>(vars));
                count = 1;
                return true;
            },
            threads);
        // The main thread takes most blocks in order, skips some and leaves a tail untaken.
        const std::size_t tail = random() % 4 == 0 ? random() % (n + 1) : n;
        std::size_t fromWorkers = 0;
        for (std::size_t i = 0; i < tail; ++i) {
            if (random() % 10 == 0) continue;
            std::string text;
            std::size_t count = 0;
            const Prefetch::Take t = p.TakeBlock(order[i], text, count);
            if (t == Prefetch::Take::Ready || t == Prefetch::Take::Waited) {
                assert(text == std::to_string(values[i]) && count == 1);
                ++fromWorkers;
            }
            // A second take of the same block is never a worker's text.
            std::string again;
            const Prefetch::Take t2 = p.TakeBlock(order[i], again, count);
            assert(t2 == Prefetch::Take::Self && again.empty());
        }
        std::string text;
        std::size_t count = 0;
        assert(p.TakeBlock(&outside, text, count) == Prefetch::Take::NotListed);
        drained = true;
        assert(p.drained());
        for (int k = 0; k < 3; ++k) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        assert(afterDrain.load() == 0);
        if (threads == 0) assert(fromWorkers == 0);
        p.Stop();
    }
    // The fence: with no take for longer than it, the workers start nothing.
    {
        std::vector<int> values(50, 1);
        std::vector<const void*> order;
        for (int& v : values) order.push_back(&v);
        std::atomic<int> formatted{0};
        Prefetch p(order, 64, std::chrono::milliseconds(0));
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        p.Start(
            [&](const void*, std::string& out, std::size_t& count) {
                formatted.fetch_add(1);
                out = "x";
                count = 1;
                return true;
            },
            4);
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        assert(formatted.load() == 0);
        p.Stop();
    }
}

int main() {
    TestFormat();
    TestBlocks();
    TestPieces();
    TestCorpus();
    TestPrefetch();
    std::printf("variable_write ok\n");
    return 0;
}
