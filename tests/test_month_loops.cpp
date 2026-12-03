// month_loops: what the n6 and n7 loops leave with an empty list, and the post loop's copies against a copy of the
// game's loop, on stand-ins with the game's layout. That the game's loops leave the same is a lab test ("verify").
#include "modules/month_loops_core.hpp"

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <random>
#include <vector>

namespace ml = sb::month_loops;

namespace {

template <class T> void Set(void* base, std::size_t offset, T v) {
    std::memcpy(static_cast<unsigned char*>(base) + offset, &v, sizeof(v));
}

std::uint64_t Tag(int index) {
    return static_cast<std::uint64_t>(static_cast<std::uint16_t>(index)) << 32 | 0x1234;
}

// An object with a tag at +0x20, the game's countries' and the vectors' elements.
struct Element {
    unsigned char bytes[0x40] = {};
    explicit Element(int index) { Set<std::uint64_t>(bytes, ml::kTag, Tag(index)); }
};

void N6AndN7() {
    // The index the game takes: bits 32..47, sign-extended.
    assert(ml::TagIndex(Tag(5)) == 5);
    assert(ml::TagIndex(Tag(-1)) == -1);
    assert(ml::TagIndex(0xFFFF'0000'0000'0000ull | Tag(7)) == 7);

    std::vector<Element> elements{Element(3), Element(9), Element(4)};
    std::vector<unsigned char*> items;
    for (auto& e : elements) items.push_back(e.bytes);
    unsigned char vec[16];
    Set<std::uint64_t>(vec, 0, reinterpret_cast<std::uintptr_t>(items.data()));
    Set<std::uint64_t>(vec, 8, reinterpret_cast<std::uintptr_t>(items.data() + items.size()));
    const ml::N6Exit x = ml::N6(vec);
    assert(x.any && x.begin == reinterpret_cast<std::uintptr_t>(items.data()));
    assert(x.end == reinterpret_cast<std::uintptr_t>(items.data() + 3) && x.vec == reinterpret_cast<std::uintptr_t>(vec));
    assert(x.lastTag == Tag(4));  // the last element's tag

    unsigned char empty[16];
    Set<std::uint64_t>(empty, 0, 0x1000);
    Set<std::uint64_t>(empty, 8, 0x1000);
    const ml::N6Exit y = ml::N6(empty);
    assert(!y.any && y.lastTag == 0x1000);  // the end iterator, as 0xC3050 wrote it

    const ml::Layout l;
    std::vector<unsigned char> country(0x2000, 0);
    assert(ml::N6Empty(country.data(), l));
    Set<std::int32_t>(country.data(), l.n6List + l.listCount, 1);
    assert(!ml::N6Empty(country.data(), l));
    assert(ml::N7Empty(country.data(), l));
    Set<std::int32_t>(country.data(), l.n7Count, 2);
    assert(!ml::N7Empty(country.data(), l));

    // The country database: +0x118 is the array of countries by index.
    unsigned char* countries[4] = {nullptr, nullptr, country.data(), nullptr};
    unsigned char db[0x200] = {};
    Set<std::uint64_t>(db, l.countryList, reinterpret_cast<std::uintptr_t>(countries));
    assert(ml::N7Country(db, Tag(2), l) == country.data());
    assert(ml::N7Country(db, Tag(1), l) == nullptr);
    assert(ml::N7Country(db, Tag(-3), l) == nullptr);
    assert(ml::N7Country(nullptr, Tag(2), l) == nullptr);
}

// A world for the post loop: countries with a tag and a table, vectors of them, objects with bytes +0x24/+0x25.
struct World {
    struct Country {
        unsigned char bytes[0x1900] = {};
    };
    std::vector<Country> countries;
    std::vector<std::vector<unsigned char>> tables;
    std::vector<std::vector<unsigned char*>> lists;
    std::vector<std::vector<unsigned char>> objects;
    std::vector<unsigned char*> first, second;
    unsigned char firstOwner[0x2000] = {};
    unsigned char state[0x2000] = {};

    World(std::mt19937& rng, int n, int objectCount) {
        countries.resize(n);
        objects.resize(objectCount, std::vector<unsigned char>(0x30));
        for (auto& o : objects) {
            o[ml::kFrom] = static_cast<unsigned char>(rng());
            o[ml::kTo] = static_cast<unsigned char>(rng());
        }
        for (int i = 0; i < n; ++i) {
            unsigned char* c = countries[i].bytes;
            Set<std::uint64_t>(c, ml::kTag, Tag(rng() % 7 == 0 ? -1 : i));  // a few negative indices
            const int slots = static_cast<int>(rng() % (n + 3));         // fewer and more entries than countries
            tables.emplace_back(static_cast<std::size_t>(slots) * ml::kSlotSize + 8, 0);
            unsigned char* table = tables.back().data();
            Set<std::uint64_t>(c, ml::kSlots, reinterpret_cast<std::uintptr_t>(table));
            Set<std::int32_t>(c, ml::kSlotCount, slots);
            for (int s = 0; s < slots; ++s) {
                if (rng() % 3 != 0) continue;
                lists.emplace_back();
                const int k = static_cast<int>(rng() % 4);
                for (int j = 0; j < k; ++j) lists.back().push_back(objects[rng() % objects.size()].data());
                unsigned char* e = table + s * ml::kSlotSize;
                Set<std::uint64_t>(e, ml::kSlotItems, reinterpret_cast<std::uintptr_t>(lists.back().data()));
                Set<std::int32_t>(e, ml::kSlotItemCount, k);
            }
        }
        for (int i = 0; i < n; ++i) {
            if (rng() % 4 != 0) first.push_back(countries[i].bytes);
            if (rng() % 3 != 0) second.push_back(countries[i].bytes);
        }
        Point(firstOwner, first);
        Point(state, second);
    }
    static void Point(unsigned char* owner, std::vector<unsigned char*>& v) {
        Set<std::uint64_t>(owner, ml::kVecBegin, reinterpret_cast<std::uintptr_t>(v.data()));
        Set<std::uint64_t>(owner, ml::kVecEnd, reinterpret_cast<std::uintptr_t>(v.data() + v.size()));
    }
};

void Post() {
    std::mt19937 rng(20261203);
    ml::PostScratch scratch;
    int nonEmpty = 0;
    for (int round = 0; round < 200; ++round) {
        World w(rng, 1 + static_cast<int>(rng() % 40), 1 + static_cast<int>(rng() % 30));
        std::vector<unsigned char*> mine, game;
        ml::PostExit out;
        assert(ml::Post(w.firstOwner, w.state, scratch, out, [&](unsigned char* o) { mine.push_back(o); }));
        assert(ml::PostAsGame(w.firstOwner, w.state, [&](unsigned char* o) { game.push_back(o); }));
        assert(mine.size() == game.size());  // the same copies, possibly in another order
        ml::Unique(mine);
        ml::Unique(game);
        assert(mine == game);
        nonEmpty += !mine.empty();
        // The registers the loop leaves.
        assert(out.rbx == reinterpret_cast<std::uintptr_t>(w.first.data() + w.first.size()));
        assert(out.ran == !w.first.empty());
        if (out.ran) {
            assert(out.r9 == reinterpret_cast<std::uintptr_t>(w.second.data() + w.second.size()) && out.r11 == out.r9);
            assert(out.r10 == reinterpret_cast<std::uintptr_t>(w.first.back()));
        }
        // Copying in place gives the bytes the game's order gives.
        std::vector<std::vector<unsigned char>> copy = w.objects;
        assert(ml::Post(w.firstOwner, w.state, scratch, out, [](unsigned char* o) { o[ml::kTo] = o[ml::kFrom]; }));
        std::vector<std::vector<unsigned char>> mineBytes = w.objects;
        w.objects = copy;  // the lists point at the objects' storage, which assignment keeps
        assert(ml::PostAsGame(w.firstOwner, w.state, [](unsigned char* o) { o[ml::kTo] = o[ml::kFrom]; }));
        assert(mineBytes == w.objects);
    }
    assert(nonEmpty > 100);

    // A negative item count: the game's loop would not end, and the module leaves the call to it.
    std::mt19937 rng2(7);
    World w(rng2, 3, 4);
    for (auto& c : w.countries) Set<std::int32_t>(c.bytes, ml::kSlotCount, 3);
    for (auto& t : w.tables) t.resize(3 * ml::kSlotSize + 8);
    for (std::size_t i = 0; i < w.countries.size(); ++i) {
        Set<std::uint64_t>(w.countries[i].bytes, ml::kTag, Tag(static_cast<int>(i)));
        Set<std::uint64_t>(w.countries[i].bytes, ml::kSlots, reinterpret_cast<std::uintptr_t>(w.tables[i].data()));
        for (int s = 0; s < 3; ++s) Set<std::int32_t>(w.tables[i].data() + s * ml::kSlotSize, ml::kSlotItemCount, 0);
    }
    w.first = {w.countries[0].bytes};
    w.second = {w.countries[1].bytes};
    World::Point(w.firstOwner, w.first);
    World::Point(w.state, w.second);
    Set<std::int32_t>(w.tables[0].data() + 1 * ml::kSlotSize, ml::kSlotItemCount, -1);
    ml::PostExit out;
    assert(!ml::Post(w.firstOwner, w.state, scratch, out, [](unsigned char*) {}));
    assert(!ml::PostAsGame(w.firstOwner, w.state, [](unsigned char*) {}));

    // An empty first vector: nothing copied, only rbx.
    w.first.clear();
    World::Point(w.firstOwner, w.first);
    assert(ml::Post(w.firstOwner, w.state, scratch, out, [](unsigned char*) { assert(false); }));
    assert(!out.ran && out.rbx == reinterpret_cast<std::uintptr_t>(w.first.data()));
}

}  // namespace

int main() {
    N6AndN7();
    Post();
    std::puts("month_loops: ok");
    return 0;
}
