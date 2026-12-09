// separatism_end: the module's choice leads where the game's own code (0xA08E58..0xA08F47, written out here) does, for
// random provinces and histories; what it remembers about a history is forgotten when told to.
#include "../src/modules/separatism_end_core.hpp"

#include <cassert>
#include <cstdio>
#include <cstring>
#include <deque>
#include <memory>
#include <random>
#include <vector>

using namespace sb::separatism_end;

namespace {

template <class T> void Put(Byte* at, T value) {
    std::memcpy(at, &value, sizeof value);
}

struct Entry {
    Byte bytes[0x60] = {};
    std::int32_t kind = 0;
};
struct Node {
    Byte bytes[0x18] = {};
};

constexpr std::uint64_t Tag(int index) { return static_cast<std::uint64_t>(index) << 32 | 0x2D2D2D; }

struct Game {
    int kinds = 0, added = 0;
    std::int32_t coreAdded = kNoDate;
    std::int32_t Kind(const Byte* entry) {
        ++kinds;
        return reinterpret_cast<const Entry*>(entry)->kind;
    }
    std::int32_t CoreAdded(const Byte*, std::uint64_t) {
        ++added;
        return coreAdded;
    }
};

struct World {
    std::deque<Entry> entries;
    std::deque<Node> nodes;
    std::vector<std::unique_ptr<Byte[]>> countryBytes;
    std::vector<const Byte*> countries;
    std::unique_ptr<Byte[]> province{new Byte[0x600]()};
    std::vector<std::uint64_t> cores;

    explicit World(int n) {
        for (int i = 0; i < n; ++i) {
            countryBytes.emplace_back(new Byte[0x1200]());
            Put(countryBytes.back().get() + 0x20, Tag(i));
            countries.push_back(countryBytes.back().get());
        }
    }
    Entry* NewEntry(std::int32_t kind, std::int32_t day, std::uint64_t tag) {
        Entry& e = entries.emplace_back();
        e.kind = kind;
        Put(e.bytes + 0x10, day);
        Put(e.bytes + 0x40, tag);
        return &e;
    }
    // Appends to the list whose first node's pointer is at `head`.
    void Append(Byte* head, Entry* entry) {
        Node& node = nodes.emplace_back();
        Put(node.bytes, static_cast<const Byte*>(entry->bytes));
        Byte* at = head;
        while (At<Byte*>(at, 0) != nullptr) at = At<Byte*>(at, 0) + 0x10;
        Put(at, node.bytes);
    }
    void Owner(int index) { Put(province.get() + 0x468, Tag(index)); }
    void Cores(std::vector<std::uint64_t> list) {
        cores = std::move(list);
        Put(province.get() + 0x490, cores.data());
        Put(province.get() + 0x498, cores.data() + cores.size());
    }
};

// The game's own: true for "no end".
bool GameNoEnd(const Byte* province, const Byte* const* countries, std::int32_t owned, Game& game) {
    const std::int16_t owner = Index(At<std::uint64_t>(province, 0x468));
    const std::int32_t added = game.coreAdded;
    const Byte* country = countries[owner];
    std::int16_t found = Index(At<std::uint64_t>(country, 0x20));
    bool done = false;
    for (const Byte* n = At<const Byte*>(country, 0x11C8); n != nullptr && !done; n = At<const Byte*>(n, 0x10)) {
        const Byte* e = At<const Byte*>(n, 0);
        if (game.Kind(e) == kTagChange) {
            if (At<std::int32_t>(e, 0x10) >= owned) {
                found = Index(At<std::uint64_t>(e, 0x40));
                done = true;
            }
            continue;
        }
        for (const Byte* m = At<const Byte*>(e, 0x20); m != nullptr && !done; m = At<const Byte*>(m, 0x10)) {
            const Byte* sub = At<const Byte*>(m, 0);
            if (game.Kind(sub) == kTagChange && At<std::int32_t>(sub, 0x10) >= owned) {
                found = Index(At<std::uint64_t>(sub, 0x40));
                done = true;
            }
        }
    }
    if (added > owned && found == owner) return false;
    const auto* tag = At<const std::uint64_t*>(province, 0x490);
    for (; tag != At<const std::uint64_t*>(province, 0x498); ++tag) {
        if (Index(*tag) == owner) return true;
    }
    return false;
}

void Random() {
    std::mt19937 rng(20261209);
    const auto pick = [&](int n) { return static_cast<int>(rng() % static_cast<unsigned>(n)); };
    long counts[kAnswers] = {};
    for (int round = 0; round < 4000; ++round) {
        World w(6);
        auto memo = std::make_unique<Memo>();
        Game game;
        for (int c = 0; c < 6; ++c) {
            Byte* head = w.countryBytes[c].get() + 0x11C8;
            const bool changes = pick(3) == 0;
            for (int i = pick(6); i > 0; --i) {
                Entry* top = w.NewEntry(changes && pick(6) == 0 ? kTagChange : 1, kNoDate + pick(100), Tag(pick(6)));
                w.Append(head, top);
                for (int j = pick(4); j > 0; --j) {
                    const std::int32_t kind = changes && pick(3) == 0 ? kTagChange : 2 + pick(5);
                    w.Append(top->bytes + 0x20, w.NewEntry(kind, kNoDate + pick(100), Tag(pick(6))));
                }
            }
        }
        for (int ask = 0; ask < 12; ++ask) {
            w.Owner(pick(6));
            std::vector<std::uint64_t> cores;
            for (int i = pick(4); i > 0; --i) cores.push_back(Tag(pick(6)));
            w.Cores(cores);
            game.coreAdded = kNoDate + pick(100);
            const std::int32_t owned = kNoDate + pick(100);
            const Answer a = Decide(w.province.get(), w.countries.data(), owned, *memo, game);
            ++counts[static_cast<int>(a)];
            if (a != Answer::Ask)
                assert((a == Answer::NoEnd) == GameNoEnd(w.province.get(), w.countries.data(), owned, game));
            if (pick(8) == 0) {  // a new change of tag: the game's hook forgets, then the entry goes in
                memo->Forget();
                Byte* head = w.countryBytes[pick(6)].get() + 0x11C8;
                Entry* top = w.NewEntry(1, kNoDate + pick(100), 0);
                w.Append(head, top);
                w.Append(top->bytes + 0x20, w.NewEntry(kTagChange, kNoDate + pick(100), Tag(pick(6))));
            }
        }
    }
    for (long n : counts) assert(n > 100);
    std::printf("separatism_end: %ld left to the game, %ld without a core, %ld same tag, %ld no end\n", counts[0],
                counts[1], counts[2], counts[3]);
}

// A history is walked once; other entries in it change nothing; Forget (also the in-process switch) walks again.
void Remembers() {
    World w(2);
    auto memo = std::make_unique<Memo>();
    Game game;
    Byte* head = w.countryBytes[0].get() + 0x11C8;
    assert(!memo->HasTagChange(0, w.countries[0], game) && memo->Walks() == 0);  // an empty history
    w.Append(head, w.NewEntry(1, kNoDate, 0));
    assert(!memo->HasTagChange(0, w.countries[0], game) && memo->Walks() == 1);
    w.Append(head, w.NewEntry(5, kNoDate, 0));
    assert(!memo->HasTagChange(0, w.countries[0], game) && memo->Walks() == 1);
    memo->Forget();
    w.Append(head, w.NewEntry(kTagChange, kNoDate, 0));
    assert(memo->HasTagChange(0, w.countries[0], game) && memo->Walks() == 2);
    assert(memo->HasTagChange(0, w.countries[0], game) && memo->Walks() == 2);
    // another history under the same tag (another game loaded)
    Byte* other = w.countryBytes[1].get() + 0x11C8;
    w.Append(other, w.NewEntry(1, kNoDate, 0));
    assert(!memo->HasTagChange(0, w.countries[1], game) && memo->Walks() == 3);
    // an index the memo does not cover is left to the game
    assert(memo->HasTagChange(kCountries, w.countries[1], game) && memo->HasTagChange(-1, w.countries[1], game));
}

// A core that counts: a core added the day the owner got the province is "no end", one day later is not.
void Edges() {
    World w(2);
    auto memo = std::make_unique<Memo>();
    Game game;
    w.Owner(1);
    w.Cores({Tag(0)});
    game.coreAdded = kNoDate + 500;
    assert(Decide(w.province.get(), w.countries.data(), kNoDate + 24, *memo, game) == Answer::NoCore);
    assert(game.added == 0);
    w.Cores({Tag(0), Tag(1)});
    game.coreAdded = kNoDate + 24;
    assert(Decide(w.province.get(), w.countries.data(), kNoDate + 24, *memo, game) == Answer::NoEnd);
    game.coreAdded = kNoDate + 48;
    assert(Decide(w.province.get(), w.countries.data(), kNoDate + 24, *memo, game) == Answer::SameTag);
    game.coreAdded = kNoDate;  // no date for the core
    assert(Decide(w.province.get(), w.countries.data(), kNoDate + 24, *memo, game) == Answer::NoEnd);
}

}  // namespace

int main() {
    Random();
    Remembers();
    Edges();
    return 0;
}
