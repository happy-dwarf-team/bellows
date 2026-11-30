// fixed_read: Parse against the game's 0x170F620 written out in C++ with the C runtime's sscanf, on fixed cases,
// on every shape of the accepted subset and on random texts. With SB_FIXED_READ_CORPUS set to a file of tokens (one
// per line, e.g. every number token of a mod set and its saves), each of them as well, with the times of both.
// With SB_FIXED_READ_GAME_CORPUS set to the game's own answers of 0x170F620 (the lab runs the function on eu4.exe's
// bytes under a CPU emulator, its sscanf and strstr included), GameRead and Parse are checked against those.
#include "modules/fixed_read_core.hpp"

#include <cassert>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

namespace {

// 0x170F620 as the disassembly reads it, the token's text in place of the token. 32-bit arithmetic wraps as the
// game's imul and add do.
bool GameRead(const char* text, std::int32_t* out) {
    int whole = 0;
    int fraction = 0;
    if (std::sscanf(text, "%i", &whole) == 0) return false;  // EOF (-1) passes the game's test as well
    const char* dot = std::strstr(text, ".");
    if (dot == nullptr) {
        *out = static_cast<std::int32_t>(static_cast<std::uint32_t>(whole) * 1000u);
        return true;
    }
    const char* first = dot + 1;
    char buffer[4] = {'0', '0', '0', '\0'};
    if (*first != '\0') {
        for (const char* c = first; c - first < 3;) {
            buffer[c - first] = *c;
            ++c;
            if (*c == '\0') break;
        }
    }
    std::size_t skip = 0;
    while (buffer[skip] == '0') ++skip;
    std::sscanf(buffer + skip, "%i", &fraction);
    std::uint32_t value = static_cast<std::uint32_t>(whole) * 1000u;
    value += static_cast<std::uint32_t>(whole < 0 ? -fraction : fraction);
    *out = static_cast<std::int32_t>(value);
    if (text[0] == '-' && whole == 0) *out = static_cast<std::int32_t>(0u - value);
    return true;
}

int g_checked = 0;

// Parse answers `text` and agrees with the game.
void Same(const std::string& text) {
    std::int32_t ours = 0x7EADBEEF;
    std::int32_t game = 0x7EADBEEF;
    const bool answered = sb::fixed_read::Parse(text.c_str(), ours);
    const bool read = GameRead(text.c_str(), &game);
    if (!answered || !read || ours != game) {
        std::printf("\"%s\": Parse %d %d, game %d %d\n", text.c_str(), answered, ours, read, game);
        std::abort();
    }
    ++g_checked;
}

// Parse leaves `text` to the game, and `value` untouched.
void ToGame(const char* text) {
    std::int32_t value = 12345;
    if (sb::fixed_read::Parse(text, value) || value != 12345) {
        std::printf("\"%s\" should go to the game\n", text);
        std::abort();
    }
}

std::int32_t Expect(const char* text) {
    std::int32_t value = 0;
    assert(sb::fixed_read::Parse(text, value));
    Same(text);
    return value;
}

std::int32_t Game(const char* text) {
    std::int32_t value = 0;
    assert(GameRead(text, &value));
    return value;
}

std::uint64_t g_seed = 0x9E3779B97F4A7C15ull;
std::uint32_t Next() {
    g_seed ^= g_seed << 13;
    g_seed ^= g_seed >> 7;
    g_seed ^= g_seed << 17;
    return static_cast<std::uint32_t>(g_seed);
}

void Corpus(const char* path) {
    std::ifstream in(path, std::ios::binary);
    assert(in);
    std::vector<std::string> tokens;
    for (std::string line; std::getline(in, line);) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (!line.empty()) tokens.push_back(line);
    }
    std::size_t answered = 0;
    for (const auto& token : tokens) {
        std::int32_t ours = 0;
        if (sb::fixed_read::Parse(token.c_str(), ours)) {
            Same(token);
            ++answered;
        }
    }
    using Clock = std::chrono::steady_clock;
    volatile std::int64_t sink = 0;
    const auto t0 = Clock::now();
    for (const auto& token : tokens) {
        std::int32_t v = 0;
        if (sb::fixed_read::Parse(token.c_str(), v)) sink = sink + v;
    }
    const auto t1 = Clock::now();
    for (const auto& token : tokens) {
        std::int32_t v = 0;
        if (GameRead(token.c_str(), &v)) sink = sink + v;
    }
    const auto t2 = Clock::now();
    const double n = static_cast<double>(tokens.size());
    std::printf("corpus %s: %zu tokens, %zu answered (%.2f %%), %zu to the game; Parse %.1f ns, "
                "the game's code with this CRT %.1f ns per token\n",
                path, tokens.size(), answered, 100.0 * static_cast<double>(answered) / n, tokens.size() - answered,
                std::chrono::duration<double, std::nano>(t1 - t0).count() / n,
                std::chrono::duration<double, std::nano>(t2 - t1).count() / n);
}

// The game's own answers (eu4-engine-lab scripts/fixed_read_corpus.py; the file comes from eu4.exe, so it is neither
// here nor in CI). Line: kind, the text in hex (empty for the empty text), <returned 0|1>:<out as int32>, the out
// value preset to 0x7EADBEEF before the call. Any other result (undef, fault:...) counts as a difference.
std::string Unhex(const std::string& hex) {
    std::string out;
    for (std::size_t i = 0; i + 1 < hex.size(); i += 2) out.push_back(static_cast<char>(std::stoi(hex.substr(i, 2), nullptr, 16)));
    return out;
}

void GameCorpus(const char* path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        std::fprintf(stderr, "game corpus %s: cannot open\n", path);
        std::exit(1);
    }
    long cases = 0, referenceDiffers = 0, moduleDiffers = 0, answered = 0;
    for (std::string line; std::getline(in, line);) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        const std::size_t t1 = line.find('\t');
        const std::size_t t2 = t1 == std::string::npos ? t1 : line.find('\t', t1 + 1);
        if (t2 == std::string::npos) {
            std::fprintf(stderr, "game corpus: line without three fields: %s\n", line.c_str());
            std::exit(1);
        }
        ++cases;
        const std::string text = Unhex(line.substr(t1 + 1, t2 - t1 - 1));
        const std::string result = line.substr(t2 + 1);
        const bool known = result.size() > 2 && (result[0] == '0' || result[0] == '1') && result[1] == ':';
        const bool gameReturned = known && result[0] == '1';
        const std::int32_t gameOut = known ? static_cast<std::int32_t>(std::stol(result.substr(2))) : 0;
        std::int32_t out = 0x7EADBEEF;
        const bool read = GameRead(text.c_str(), &out);
        if (!known || read != gameReturned || out != gameOut) {
            if (++referenceDiffers <= 5)
                std::fprintf(stderr, "reference differs from the game: %s (reference %d:%d)\n", line.c_str(), read, out);
        }
        std::int32_t ours = 0;
        if (sb::fixed_read::Parse(text.c_str(), ours)) {
            ++answered;
            if (!known || !gameReturned || ours != gameOut) {
                if (++moduleDiffers <= 5)
                    std::fprintf(stderr, "module differs from the game: %s (Parse %d)\n", line.c_str(), ours);
            }
        }
    }
    std::printf("game corpus: %ld texts; module answered %ld itself, left %ld to the game; "
                "differences: reference %ld, module %ld\n",
                cases, answered, cases - answered, referenceDiffers, moduleDiffers);
    if (cases == 0 || referenceDiffers != 0 || moduleDiffers != 0) std::exit(1);
}

}  // namespace

int main() {
    // Values.
    assert(Expect("0") == 0);
    assert(Expect("1") == 1000);
    assert(Expect("-1") == -1000);
    assert(Expect("1.5") == 1500);
    assert(Expect("1.08") == 1080);
    assert(Expect("0.05") == 50);
    assert(Expect("0.001") == 1);
    assert(Expect("0.0009") == 0);
    assert(Expect("1.123456") == 1123);  // truncated
    assert(Expect("-0.5") == -500);
    assert(Expect("-0.001") == -1);
    assert(Expect("-0") == 0);
    assert(Expect("-0.") == 0);
    assert(Expect("12.") == 12000);
    assert(Expect("-12.75") == -12750);
    assert(Expect("999999.999") == 999999999);
    assert(Expect("-999999.9999") == -999999999);
    assert(Expect("1124.689") == 1124689);

    // The game's own readings that the subset leaves out: octal and hex for "%i", text after the number, a sign.
    assert(Game("010") == 8000);
    assert(Game("0x10") == 16000);
    assert(Game("1.5a") == 1005);  // "5a0": the copy takes the a along
    assert(Game("1e5") == 1000);
    assert(Game("+2") == 2000);
    assert(Game("1.1x") == 1001);  // "1x0": "%i" stops at the x
    std::int32_t none = 0;
    assert(!GameRead(".5", &none) && !GameRead("abc", &none));
    for (const char* text : {"", "-", "+1", " 1", "1 ", ".5", "-.5", "01", "00", "-01", "00.5", "010", "0x10", "0X1",
                             "1234567", "-1234567", "1234567.5", "1e5", "1.5a", "1.2.3", "1,5", "--1", "-+1", "1-2",
                             "0.5f", "1.-5", "yes", "\xA0" "1", "1\t"})
        ToGame(text);

    // Every whole part up to 9999, a stride to 999999, both signs, with fractions of every length.
    const char* fractions[] = {"", ".", ".0", ".5", ".05", ".005", ".000", ".1", ".12", ".123", ".1234", ".999",
                               ".0001", ".9999999", ".010", ".007", ".0990", ".100000000000"};
    for (int whole = 0; whole <= 999999; whole += whole < 10000 ? 1 : 997) {
        for (const char* fraction : fractions) {
            const std::string digits = std::to_string(whole) + fraction;
            Same(digits);
            Same("-" + digits);
        }
    }
    Same("999999");
    Same("-999999.999");

    // Random texts over digits and the characters around numbers: whatever Parse answers, the game reads the same.
    const char alphabet[] = "0123456789-.x+ e0123456789";
    int answered = 0;
    for (int i = 0; i < 2000000; ++i) {
        char text[16];
        const int length = 1 + static_cast<int>(Next() % 12);
        for (int k = 0; k < length; ++k) text[k] = alphabet[Next() % (sizeof(alphabet) - 1)];
        text[length] = '\0';
        std::int32_t ours = 0;
        if (sb::fixed_read::Parse(text, ours)) {
            Same(text);
            ++answered;
        }
    }
    assert(answered > 10000);

    if (const char* corpus = std::getenv("SB_FIXED_READ_CORPUS")) Corpus(corpus);
    if (const char* corpus = std::getenv("SB_FIXED_READ_GAME_CORPUS"); corpus != nullptr && *corpus != '\0') {
        GameCorpus(corpus);
    } else {
        std::printf("game corpus: skipped (SB_FIXED_READ_GAME_CORPUS not set)\n");
    }
    std::printf("fixed_read: %d texts agree with the game's code\n", g_checked);
    return 0;
}
