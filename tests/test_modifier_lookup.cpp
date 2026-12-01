// modifier_lookup_core.hpp: ScanValue and RawValue against the game's loop written out, on random lists, at the
// end of a page (no read past the count), and, with BELLOWS_MODIFIER_VALUE_CORPUS, against the game's own
// answers: a corpus the lab writes by running 0x8E6BD0 under a CPU emulator (eu4-engine-lab
// scripts/modifier_value_corpus.py). Without the variable (CI) that part is skipped.
#include "../src/modules/modifier_lookup_core.hpp"

#include <windows.h>

#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <random>
#include <sstream>
#include <string>
#include <vector>

namespace {

void RandomLists() {
    std::mt19937_64 rng(1);
    long long cases = 0;
    for (int round = 0; round < 300000; ++round) {
        const int n = static_cast<int>(rng() % 3 == 0 ? rng() % 9 : rng() % 3 == 0 ? rng() % 65 : rng() % 701);
        const int span = rng() % 2 ? 16 : 0x800;
        std::vector<std::int32_t> e(2 * (n + sb::kModStaticEnd + 1));
        for (std::size_t i = 0; i < e.size(); ++i) e[i] = static_cast<std::int32_t>(i % 2 ? rng() : rng() % span);
        const bool dense = rng() % 6 == 0;
        const std::int32_t count = rng() % 5 == 0 ? static_cast<std::int32_t>(rng() % (n + 4)) - 3 : n;
        const std::int32_t id = static_cast<std::int32_t>(rng() % span);
        assert(sb::ScanValue(e.data(), count, id) == sb::ScanValueReference(e.data(), count, id));
        assert(sb::RawValue(dense, e.data(), count, id) == sb::RawValueReference(dense, e.data(), count, id));
        ++cases;
    }
    std::printf("random lists: %lld cases, the same answers\n", cases);
}

// Lists that end where a no-access page starts: any read past the count would fault.
void PageEnd() {
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    const std::size_t page = si.dwPageSize;
    auto* base = static_cast<unsigned char*>(VirtualAlloc(nullptr, 2 * page, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    assert(base != nullptr);
    DWORD old = 0;
    assert(VirtualProtect(base + page, page, PAGE_NOACCESS, &old));
    for (int n = 0; n <= 64; ++n) {
        auto* e = reinterpret_cast<std::int32_t*>(base + page - 8 * static_cast<std::size_t>(n));
        for (int i = 0; i < n; ++i) {
            e[2 * i] = i;
            e[2 * i + 1] = 100 + i;
        }
        for (int id = -1; id <= n; ++id) assert(sb::ScanValue(e, n, id) == sb::ScanValueReference(e, n, id));
    }
    VirtualFree(base, 0, MEM_RELEASE);
    std::printf("page end: no read past the count\n");
}

std::vector<std::int32_t> Ints(const std::string& hex) {
    std::vector<std::int32_t> out;
    if (hex == "-") return out;
    for (std::size_t i = 0; i + 8 <= hex.size(); i += 8) {
        std::uint32_t v = 0;
        for (int b = 3; b >= 0; --b) v = (v << 8) | static_cast<std::uint32_t>(std::stoul(hex.substr(i + 2 * b, 2), nullptr, 16));
        out.push_back(static_cast<std::int32_t>(v));
    }
    return out;
}

// kind  dense  count  entries  id  result (ok:<value> / cb:<value>)
int Corpus(const char* path) {
    std::ifstream in(path);
    if (!in) {
        std::printf("game corpus: cannot open %s\n", path);
        return 1;
    }
    long long cases = 0, differences = 0;
    std::string line;
    while (std::getline(in, line)) {
        if (line.empty() || line[0] == '#') continue;
        std::istringstream fields(line);
        std::string kind, dense, count, entries, id, result;
        std::getline(fields, kind, '\t');
        std::getline(fields, dense, '\t');
        std::getline(fields, count, '\t');
        std::getline(fields, entries, '\t');
        std::getline(fields, id, '\t');
        std::getline(fields, result, '\t');
        std::vector<std::int32_t> e = Ints(entries);
        e.resize(e.size() + 2);  // a list of no entries still has a pointer
        const std::int32_t game = std::stoi(result.substr(3));
        const std::int32_t fast = sb::RawValue(std::stoi(dense) != 0, e.data(), std::stoi(count), std::stoi(id));
        ++cases;
        if (fast != game) {
            if (++differences <= 10) std::printf("difference: %s -> %d\n", line.substr(0, 120).c_str(), fast);
        }
    }
    std::printf("game corpus: %lld cases, %lld differences\n", cases, differences);
    return differences == 0 && cases > 0 ? 0 : 1;
}

}  // namespace

int main() {
    RandomLists();
    PageEnd();
    if (const char* corpus = std::getenv("BELLOWS_MODIFIER_VALUE_CORPUS"); corpus != nullptr && *corpus != '\0')
        return Corpus(corpus);
    std::printf("game corpus: skipped (BELLOWS_MODIFIER_VALUE_CORPUS not set)\n");
    return 0;
}
