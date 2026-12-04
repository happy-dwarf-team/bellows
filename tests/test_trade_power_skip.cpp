// trade_power_skip: the memo against a model of 0xA20CA0 on random worlds. Each day every province's trade power is
// computed the module's way (the live key, the counters, a memo answer or the game's call and a memo after it) and
// compared with the model's own value. Between days the world changes: the province and country modifier blocks only
// inside counted recalculations (counter odd while they run, also while a province's power is computed), the
// node, the controller, the technology byte and the trade company byte without any counter, and the whole world
// under a generation bump (a cache reset, a load).
#include "modules/trade_power_skip_core.hpp"

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <random>
#include <vector>

namespace {

namespace tps = sb::tps;

struct Country {
    std::int32_t modifier = 0;  // the controller's country modifier key 0x11 (after the transformer)
    std::uint8_t technology = 1;
    std::uint32_t counter = 0;
};

struct Province {
    int node = 1;               // 0 = null, 1 = node whose check is true, 2 = node whose check is false
    std::int32_t controller = 0;
    bool companyFlag = false;   // +0x958 bit 2
    int companyEntry = 0;       // 0 = no entry found, else the entry's byte + 1
    std::int32_t efficiency = 0, local = 0, autonomy = 0;  // province keys 0xF and 0x10, autonomy key 0x10
    std::uint32_t counter = 0;
    std::int32_t stored = -1;   // province + 0x890
    tps::Memo memo;
};

struct World {
    std::vector<Country> countries;
    std::vector<Province> provinces;
    std::uint32_t generation = 0;
    std::int32_t define = 100;  // the trade company define, fixed within a session
    int nodes[3] = {0, 0, 0};   // addresses of the node objects
};

// The model of 0xA20CA0 with no description: the game's arithmetic as decompiled.
std::int32_t Game(const World& w, const Province& p) {
    if (p.node != 1) return 0;
    const Country& c = w.countries[static_cast<std::size_t>(p.controller)];
    if (c.technology == 0) return 0;
    const int company = p.companyFlag ? (p.companyEntry > 0 ? p.companyEntry - 1 : 0) : 0;
    const std::int32_t base = p.efficiency;
    std::int32_t factor = 1000 + c.modifier + p.local;
    if (company != 0) factor += w.define;
    const std::int32_t autonomy = p.autonomy + 1000;
    std::int32_t scaled = static_cast<std::int32_t>(static_cast<std::int64_t>(autonomy) * factor / 1000);
    if (scaled < 0) scaled = 0;
    const auto power = static_cast<std::int32_t>(static_cast<std::int64_t>(scaled) * base / 1000);
    return power > 0 ? power : 0;
}

bool LiveKey(const World& w, const Province& p, tps::Key& k) {
    if (p.node != 1) return false;
    const Country& c = w.countries[static_cast<std::size_t>(p.controller)];
    if (c.technology == 0) return false;
    k.node = &w.nodes[p.node];
    k.country = &c;
    k.company = p.companyFlag ? (p.companyEntry > 0 ? p.companyEntry - 1 : 0) : 0;
    return true;
}

void Counters(const World& w, const Province& p, tps::Key& k) {
    k.province = p.counter;
    k.controller = w.countries[static_cast<std::size_t>(p.controller)].counter;
    k.generation = w.generation;
}

struct Totals {
    long calls = 0, answered = 0, ran = 0, skipped = 0, wrongStored = 0, kept = 0, refused = 0;
};

// One call the module's way. `during` runs inside the game's call (a recalculation on another thread).
template <class During>
void Call(World& w, Province& p, Totals& t, During during) {
    ++t.calls;
    tps::Key key;
    if (!LiveKey(w, p, key)) {
        ++t.skipped;
        p.stored = Game(w, p);
        return;
    }
    Counters(w, p, key);
    if (tps::CanUse(p.memo, key)) {
        ++t.answered;
        p.stored = p.memo.power;
        return;
    }
    ++t.ran;
    during();
    p.stored = Game(w, p);
    tps::Key after = key;
    Counters(w, p, after);
    tps::Remember(p.memo, key, after, p.stored);
    if (p.memo.valid) ++t.kept; else ++t.refused;
}

}  // namespace

int main() {
    std::mt19937 rng(20261203);
    auto pick = [&](int lo, int hi) { return std::uniform_int_distribution<int>(lo, hi)(rng); };
    Totals t;
    long checked = 0;
    for (int world = 0; world < 300; ++world) {
        World w;
        w.countries.resize(static_cast<std::size_t>(pick(2, 40)));
        for (auto& c : w.countries) {
            c.modifier = pick(-300, 600);
            c.technology = static_cast<std::uint8_t>(pick(0, 5) == 0 ? 0 : 1);
        }
        w.provinces.resize(static_cast<std::size_t>(pick(10, 300)));
        for (auto& p : w.provinces) {
            p.node = pick(0, 9) == 0 ? pick(0, 2) : 1;
            p.controller = pick(0, static_cast<int>(w.countries.size()) - 1);
            p.companyFlag = pick(0, 3) == 0;
            p.companyEntry = pick(0, 3);
            p.efficiency = pick(-200, 20000);
            p.local = pick(-500, 500);
            p.autonomy = pick(-1000, 200);
        }
        const int days = pick(5, 60);
        for (int day = 0; day < days; ++day) {
            for (auto& p : w.provinces) {
                const int r = pick(0, 199);
                Province& near = w.provinces[static_cast<std::size_t>(pick(0, static_cast<int>(w.provinces.size()) - 1))];
                // Sometimes a recalculation runs on another thread while this province's power is computed.
                auto during = [&] {
                    if (r == 0) {  // the province's own modifiers
                        ++p.counter;
                        p.efficiency = pick(-200, 20000);
                        ++p.counter;
                    } else if (r == 1) {  // its controller's
                        Country& c = w.countries[static_cast<std::size_t>(p.controller)];
                        ++c.counter;
                        c.modifier = pick(-300, 600);
                        ++c.counter;
                    } else if (r == 2) {  // another province's: no effect on this one
                        ++near.counter;
                        near.local = pick(-500, 500);
                        ++near.counter;
                    }
                };
                Call(w, p, t, during);
                assert(p.stored == Game(w, p));
                ++checked;
            }
            // Changes between days.
            for (auto& p : w.provinces) {
                switch (pick(0, 39)) {
                case 0: ++p.counter; p.efficiency = pick(-200, 20000); p.local = pick(-500, 500); ++p.counter; break;
                case 1: ++p.counter; p.autonomy = pick(-1000, 200); ++p.counter; break;
                case 2: ++p.counter; ++p.counter; break;  // a recalculation that changes nothing
                case 3: p.node = pick(0, 2); break;
                case 4: p.controller = pick(0, static_cast<int>(w.countries.size()) - 1); break;
                case 5: p.companyFlag = !p.companyFlag; break;
                case 6: p.companyEntry = pick(0, 3); break;
                default: break;
                }
            }
            for (auto& c : w.countries) {
                switch (pick(0, 29)) {
                case 0: ++c.counter; c.modifier = pick(-300, 600); ++c.counter; break;
                case 1: c.technology = static_cast<std::uint8_t>(pick(0, 1)); break;
                default: break;
                }
            }
            if (pick(0, 49) == 0) {  // a cache reset or a load: everything may change under the generation
                ++w.generation;
                for (auto& p : w.provinces) p.efficiency = pick(-200, 20000);
                for (auto& c : w.countries) c.modifier = pick(-300, 600);
                ++w.generation;
            }
        }
    }
    assert(t.answered > t.ran && t.refused > 0 && t.skipped > 0);

    // A memo is never kept while a writer runs: odd counters, or counters that moved during the call.
    tps::Memo m;
    tps::Key a{reinterpret_cast<const void*>(16), reinterpret_cast<const void*>(32), 0, 2, 4, 6};
    tps::Key b = a;
    b.province = 3;
    tps::Remember(m, b, b, 7);
    assert(!m.valid);
    b = a;
    b.controller = 6;
    tps::Remember(m, a, b, 7);
    assert(!m.valid);
    tps::Remember(m, a, a, 7);
    assert(m.valid && tps::CanUse(m, a) && m.power == 7);
    b = a;
    b.company = 1;
    assert(!tps::CanUse(m, b));
    b = a;
    b.generation = 8;
    assert(!tps::CanUse(m, b));
    std::printf("trade_power_skip ok (%ld calls checked: %ld answered from a memo, %ld run by the game, %ld left at the "
                "game's early zero; %ld memos kept, %ld refused while a writer ran)\n",
                checked, t.answered, t.ran, t.skipped, t.kept, t.refused);
    return 0;
}
