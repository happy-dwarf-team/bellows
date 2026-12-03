// is_number_core.hpp against the game's way of answering: std::regex of \-?[0-9]+(\.[0-9]*)? with the ECMAScript
// grammar and no other flag, regex_match over the text up to its first NUL, built again for every text as
// 0x6A8C90 does.
//
// The texts: every text of up to two bytes (any byte but NUL), every text of up to five characters over an alphabet
// of number parts and their neighbours, random texts of number shapes up to kMaxLength, the longest texts the module
// answers, and texts one character longer, which it leaves to the game. Then the time per text of both.
#include "../src/modules/is_number_core.hpp"

#include <cassert>
#include <chrono>
#include <cstdio>
#include <random>
#include <regex>
#include <string>
#include <vector>

namespace num = sb::is_number;

namespace {

const char kPattern[] = "\\-?[0-9]+(\\.[0-9]*)?";

bool Game(const std::string& text) {
    const std::regex re(kPattern, std::regex_constants::ECMAScript);
    const char* s = text.c_str();
    return std::regex_match(s, s + std::char_traits<char>::length(s), re);
}

std::size_t g_compared = 0, g_yes = 0;

void Same(const std::string& text) {
    const num::Answer mine = num::Match(text.c_str());
    assert(mine != num::Answer::Game);
    const bool game = Game(text);
    if ((mine == num::Answer::Yes) != game) {
        std::printf("differs: \"%s\" game %d module %d\n", text.c_str(), game, mine == num::Answer::Yes);
        assert(false);
    }
    ++g_compared;
    if (game) ++g_yes;
}

void AllShort() {
    Same("");
    for (int a = 1; a < 256; ++a) {
        Same(std::string(1, static_cast<char>(a)));
        for (int b = 1; b < 256; ++b) Same(std::string{static_cast<char>(a), static_cast<char>(b)});
    }
}

void Alphabet() {
    const std::string alphabet = std::string("-.059a+ /:e,") + static_cast<char>(0xB9) + static_cast<char>(0xD9);
    std::vector<std::string> level = {""};
    for (int len = 1; len <= 5; ++len) {
        std::vector<std::string> next;
        next.reserve(level.size() * alphabet.size());
        for (const auto& s : level)
            for (char c : alphabet) next.push_back(s + c);
        for (const auto& s : next) Same(s);
        level = std::move(next);
    }
}

void Random() {
    std::mt19937_64 rng(1719);
    const std::string parts[] = {"-", ".", "0", "7", "12", "999", "a", "+", " ", "-.", "..", "\xC3\xA9", "e3", "_"};
    for (int i = 0; i < 200000; ++i) {
        std::string s;
        const int pieces = static_cast<int>(rng() % 12);
        for (int p = 0; p < pieces; ++p) s += parts[rng() % std::size(parts)];
        if (s.size() > num::kMaxLength) s.resize(num::kMaxLength);
        Same(s);
    }
}

void Long() {
    const std::size_t n = num::kMaxLength;
    Same(std::string(n, '1'));
    Same("-" + std::string(n - 1, '9'));
    Same(std::string(n / 2, '1') + "." + std::string(n - n / 2 - 1, '2'));
    Same(std::string(n - 1, '1') + ".");
    Same(std::string(n - 1, '1') + "x");
    Same(std::string(n, '-'));
    // One more character: the game's.
    assert(num::Match(std::string(n + 1, '1').c_str()) == num::Answer::Game);
    assert(num::Match(std::string(n + 1, 'x').c_str()) == num::Answer::Game);
    // A NUL ends the text, as strlen does for the game.
    assert(num::Match(std::string("12\0x", 4).c_str()) == num::Answer::Yes);
}

void Timing() {
    const std::vector<std::string> texts = {"0", "1", "-1", "0.5", "12.25", "-3.", "100", "my_variable",
                                            "base_tax", "trade_goods_size", "1e5", "", "-", "."};
    using clock = std::chrono::steady_clock;
    constexpr int kRounds = 2000;
    std::size_t sink = 0;
    auto t0 = clock::now();
    for (int r = 0; r < kRounds; ++r)
        for (const auto& t : texts) sink += Game(t);
    auto t1 = clock::now();
    for (int r = 0; r < kRounds; ++r)
        for (const auto& t : texts) sink += num::Match(t.c_str()) == num::Answer::Yes;
    auto t2 = clock::now();
    const double calls = static_cast<double>(kRounds) * static_cast<double>(texts.size());
    const double game = std::chrono::duration<double, std::nano>(t1 - t0).count() / calls;
    const double mine = std::chrono::duration<double, std::nano>(t2 - t1).count() / calls;
    std::printf("time per text: regex built per call %.0f ns, module %.1f ns (checksum %zu)\n", game, mine, sink);
    assert(mine < game);
}

}  // namespace

int main() {
    AllShort();
    Alphabet();
    Random();
    Long();
    std::printf("is_number: %zu texts, %zu numbers, the same answer as the regular expression\n", g_compared, g_yes);
    Timing();
    return 0;
}
