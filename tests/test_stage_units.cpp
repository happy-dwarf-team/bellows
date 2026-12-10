// stage_units_core.hpp against straightforward walks of random unit lists: when the module says a province has no
// land unit but the asker, the game's walks (as 0xEDD00, 0xED7F0 and 0x10D600 select units) find none.
#include "../src/modules/stage_units_core.hpp"

#include <cassert>
#include <cstdio>
#include <random>
#include <thread>

namespace su = sb::stage_units;

namespace {

struct Unit {
    bool fleet = false;
    std::vector<int> path;
};
struct Node {
    const Unit* unit;
    const Node* next;
};
struct Fake {
    std::vector<std::vector<Node>> lists;  // per province
    std::vector<std::vector<int>> neighbours;
    int ahead = 0;

    std::size_t Provinces() const { return lists.size(); }
    void Ahead(std::size_t) { ++ahead; }
    const Node* First(std::size_t i) const { return lists[i].empty() ? nullptr : lists[i].data(); }
    const Node* Next(const Node* n) const { return n->next; }
    const void* Unit(const Node* n) const { return n->unit; }
    bool Fleet(const void* u) const { return static_cast<const ::Unit*>(u)->fleet; }
    std::int64_t PathStart(const void* u) const {
        const auto& path = static_cast<const ::Unit*>(u)->path;
        return path.empty() ? su::kNoPath : path[0];
    }
};

// The land units the game's walk of the province's own list looks at (0xEDD00's first loop, 0x10D600).
bool GameStanding(const Fake& w, std::size_t province, const void* asker) {
    for (const Node* n = w.First(province); n != nullptr; n = n->next)
        if (!n->unit->fleet && n->unit != asker) return true;
    return false;
}
// The land units of the neighbours whose path starts with the province (0xEDD00's second loop, 0xED7F0).
bool GameIncoming(const Fake& w, std::size_t province, const void* asker) {
    for (int from : w.neighbours[province])
        for (const Node* n = w.First(static_cast<std::size_t>(from)); n != nullptr; n = n->next)
            if (!n->unit->fleet && n->unit != asker && !n->unit->path.empty() &&
                n->unit->path[0] == static_cast<int>(province))
                return true;
    return false;
}

}  // namespace

int main() {
    std::mt19937 rng(20261209);
    std::size_t answered[3] = {}, asked = 0;
    su::Stage stage;  // reused, as the module reuses it from stage to stage
    for (int round = 0; round < 200; ++round) {
        const std::size_t provinces = 1 + rng() % 60;
        Fake w;
        w.lists.resize(provinces);
        w.neighbours.resize(provinces);
        for (auto& n : w.neighbours)
            for (unsigned k = rng() % 5; k > 0; --k) n.push_back(static_cast<int>(rng() % provinces));
        std::vector<Unit> units(rng() % 80);
        for (auto& u : units) {
            u.fleet = rng() % 3 == 0;
            const std::size_t at = rng() % provinces;
            if (rng() % 2 == 0)
                for (unsigned k = 1 + rng() % 3; k > 0; --k)
                    u.path.push_back(k == 1 && !w.neighbours[at].empty() ? w.neighbours[at][rng() % w.neighbours[at].size()]
                                                                        : static_cast<int>(rng() % provinces));
            w.lists[at].push_back(Node{&u, nullptr});
        }
        for (auto& list : w.lists)
            for (std::size_t i = 0; i + 1 < list.size(); ++i) list[i].next = &list[i + 1];
        assert(su::Build(w, stage));
        assert(w.ahead == static_cast<int>(provinces));
        assert(stage.found.size() == units.size());
        for (std::size_t p = 0; p < provinces; ++p) {
            for (int k = 0; k < 8; ++k) {
                const void* asker = units.empty() ? nullptr : static_cast<const void*>(&units[rng() % units.size()]);
                const su::Presence& at = *stage.At(p);
                ++asked;
                if (su::NoneStanding(at, asker)) {
                    assert(!GameStanding(w, p, asker));
                    ++answered[0];
                } else {
                    assert(GameStanding(w, p, asker));  // and not needlessly left to the game
                }
                if (su::NoArrival(at, asker)) {
                    assert(!GameIncoming(w, p, asker));
                    ++answered[1];
                }
                if (su::NoEnemyAt(at, asker)) {
                    assert(!GameStanding(w, p, asker) && !GameIncoming(w, p, asker));
                    ++answered[2];
                }
            }
        }
        assert(stage.At(provinces) == nullptr);
        // Every unit of the lists is in the table, nothing else is.
        for (const Unit& u : units) {
            const su::Strength* s = stage.units.Find(&u);
            assert(s != nullptr && s->unit == &u && !s->Ready());
        }
        const Unit other;
        assert(stage.units.Find(&other) == nullptr && stage.units.Find(nullptr) == nullptr);
        if (!units.empty()) {  // a value of this stage must be gone in the next
            su::Strength* s = stage.units.Find(&units[0]);
            assert(s->Claim() && !s->Claim() && !s->Ready());
            s->Publish(7 + round, 3);
            assert(s->Ready() && s->value == 7 + round && s->most == 3 && !s->Claim());
        }
    }
    assert(answered[0] > 100 && answered[1] > 100 && answered[2] > 100 && answered[2] < asked);

    // Two units in one place are never "only the asker", whichever of them asks.
    {
        Unit a, b;
        const void* at = nullptr;
        su::Add(at, &a);
        assert(su::NoneBut(at, &a) && !su::NoneBut(at, &b) && !su::NoneBut(at, nullptr));
        su::Add(at, &a);
        assert(su::NoneBut(at, &a));
        su::Add(at, &b);
        assert(!su::NoneBut(at, &a) && !su::NoneBut(at, &b));
    }
    // A path to no province leaves the stage to the game.
    for (int id : {-5, 1, 99}) {
        Unit u;
        u.path = {id};
        Fake w;
        w.lists.resize(1);
        w.lists[0].push_back(Node{&u, nullptr});
        assert(!su::Build(w, stage));
    }
    // One thread works a strength out; the others see all of it or none.
    {
        su::UnitTable table;
        std::vector<Unit> units(500);
        table.Reset(units.size());
        for (const Unit& u : units) table.Insert(&u);
        std::atomic<int> worked{0};
        std::vector<std::thread> threads;
        for (int t = 0; t < 4; ++t)
            threads.emplace_back([&] {
                for (int pass = 0; pass < 20; ++pass)
                    for (std::size_t i = 0; i < units.size(); ++i) {
                        su::Strength* s = table.Find(&units[i]);
                        if (s->Ready()) {
                            assert(s->value == static_cast<std::int64_t>(i) * 1000 && s->most == static_cast<int>(i));
                        } else if (s->Claim()) {
                            ++worked;
                            s->Publish(static_cast<std::int64_t>(i) * 1000, static_cast<int>(i));
                        }
                    }
            });
        for (auto& t : threads) t.join();
        assert(worked == static_cast<int>(units.size()));
    }
    std::printf("stage_units: ok (%zu asked; answered %zu standing, %zu arrival, %zu enemy)\n", asked, answered[0], answered[1],
                answered[2]);
    return 0;
}
