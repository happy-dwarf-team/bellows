// transfer_read (transfer_read_core.hpp): the module's join step against the game's on real strings with eu4.exe's
// layout (MSVC, 32 bytes), random token runs, texts with a NUL, and the cost of both on chunk-sized values.
#include "../src/modules/transfer_read_core.hpp"

#include <cassert>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <new>
#include <random>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace tr = sb::transfer_read;

namespace {

// The game's step: a new string of the text so far up to its first NUL, the token appended, the new string kept.
void GameStep(std::string& joined, const std::string& token) {
    std::string next(joined.c_str());
    next.append(token);
    joined = std::move(next);
}

// The module's step as the game runs it around the replaced block: Take() into the uninitialised new string, the
// game's append, the free of the old string (inline, so nothing) and the move of the new string's bytes back.
void ModuleStep(std::string& joined, const std::string& token, bool cut, bool* shortened = nullptr) {
    alignas(std::string) unsigned char raw[sizeof(std::string)];
    const bool s = tr::Take(*reinterpret_cast<tr::Text*>(&joined), *reinterpret_cast<tr::Text*>(raw), cut);
    if (shortened != nullptr) *shortened = s;
    std::string& next = *std::launder(reinterpret_cast<std::string*>(raw));
    next.append(token);
    assert(joined.empty() && joined.capacity() == tr::kInlineCapacity);
    std::memcpy(static_cast<void*>(&joined), raw, sizeof(std::string));
}

std::string Token(std::mt19937& rng, bool withNul) {
    std::uniform_int_distribution<int> length(0, 9), chars('+', 'z');
    const int kind = length(rng);
    std::string t(kind < 7 ? 510 : kind == 7 ? 0 : static_cast<std::size_t>(rng() % 510), 'A');
    for (char& c : t) c = static_cast<char>(chars(rng));
    if (withNul && !t.empty()) t[rng() % t.size()] = '\0';
    return t;
}

void Random(unsigned seed) {
    std::mt19937 rng(seed);
    for (int run = 0; run < 40; ++run) {
        std::string game, fast, checked;
        std::set<const char*> buffers;
        const int steps = 1 + static_cast<int>(rng() % 400);
        for (int i = 0; i < steps; ++i) {
            const std::string token = Token(rng, false);
            GameStep(game, token);
            ModuleStep(fast, token, false);
            bool shortened = true;
            ModuleStep(checked, token, true, &shortened);
            assert(!shortened);
            assert(fast == game && checked == game && std::strlen(fast.c_str()) == fast.size());
            buffers.insert(fast.data());
        }
        // One buffer grown geometrically: a handful of addresses, not one per step.
        assert(buffers.size() <= 40);
    }
}

// A token with a NUL: the game's next step drops what follows the NUL; Take() with `cut` does the same, without it
// the texts differ. The reader never gives such a token, so this only shows what the check is for.
void Nul() {
    for (unsigned seed = 1; seed <= 200; ++seed) {
        std::mt19937 rng(seed);
        std::string game, checked, fast;
        bool differed = false, cutOnce = false;
        for (int i = 0; i < 30; ++i) {
            const std::string token = Token(rng, i == 10);
            GameStep(game, token);
            bool shortened = false;
            ModuleStep(checked, token, true, &shortened);
            cutOnce = cutOnce || shortened;
            ModuleStep(fast, token, false);
            assert(checked == game);
            differed = differed || fast != game;
        }
        assert(cutOnce == differed);
    }
    // Inline texts: a short text moves with its bytes.
    std::string a = "abc", b = "abc";
    GameStep(a, "de");
    ModuleStep(b, "de", true);
    assert(a == b && b == "abcde");
}

// The cost of one value of `size` characters in 510-character tokens, the game's step against the module's.
void Cost(std::size_t size) {
    const std::string token(510, 'Q');
    const std::size_t tokens = size / token.size();
    auto time = [&](auto step) {
        std::string joined;
        const auto start = std::chrono::steady_clock::now();
        for (std::size_t i = 0; i < tokens; ++i) step(joined, token);
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        assert(joined.size() == tokens * token.size());
        return ms;
    };
    const double game = time([](std::string& j, const std::string& t) { GameStep(j, t); });
    const double module = time([](std::string& j, const std::string& t) { ModuleStep(j, t, false); });
    std::printf("transfer_read: a %zu KB value in %zu tokens: the game's step %.2f ms, the module's %.3f ms\n",
                size / 1024, tokens, game, module);
}

// Steps per caller: each return address keeps its slot and count, from several threads at once; a fifth address counts
// as `other`.
void Callers() {
    tr::Callers c;
    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t) {
        threads.emplace_back([&c, t] {
            for (int i = 0; i < 1000; ++i) c.Count(i % 2 == 0 ? 0x14CB4A1 : 0x1527F00 + static_cast<unsigned>(t % 2));
        });
    }
    for (auto& th : threads) th.join();
    std::int64_t total = 0;
    std::set<std::uint64_t> seen;
    for (std::size_t i = 0; i < tr::Callers::kCallers; ++i) {
        if (c.rva[i].load() != 0) assert(seen.insert(c.rva[i].load()).second);
        total += c.steps[i].load();
    }
    assert(seen == (std::set<std::uint64_t>{0x14CB4A1, 0x1527F00, 0x1527F01}) && total == 4000 && c.other.load() == 0);
    for (std::uint64_t r : {0x10ull, 0x20ull}) c.Count(r);
    assert(c.other.load() == 1);  // four slots: 0x10 took the last one, 0x20 had none left
}

}  // namespace

int main() {
    if constexpr (sizeof(std::string) != sizeof(tr::Text)) {
        // A debug standard library's string carries an iterator proxy: not eu4.exe's layout.
        std::puts("transfer_read: skipped (std::string is not 32 bytes in this build)");
        return 0;
    } else {
        for (unsigned seed : {1u, 2u, 3u, 4u}) Random(seed);
        Nul();
        Callers();
        for (std::size_t kb : {16u, 128u, 384u, 1024u}) Cost(kb * 1024);
        std::puts("transfer_read: ok");
        return 0;
    }
}
