// core_expiry: the module's proof that a core stays (core_expiry_core.hpp) against the game's rule written out
// (0x302FF2..0x3032E3 of 0x302EE0, and 0x9FA230), on random provinces laid out as in eu4.exe. Whenever the module
// says "kept" the game must keep the core, and the module must find every core the game keeps unless it has a reason
// to leave it to the game.
#include "modules/core_expiry_core.hpp"

#include <algorithm>
#include <cassert>
#include <cstdio>
#include <deque>
#include <random>
#include <vector>

namespace ce = sb::core_expiry;

namespace {

using ce::Byte;

template <class T> void Put(Byte* base, std::size_t offset, T value) { std::memcpy(base + offset, &value, sizeof value); }

struct Memory {
    std::deque<std::vector<Byte>> blocks;
    Byte* New(std::size_t size) { return blocks.emplace_back(size).data(); }
};

constexpr std::int32_t kZero = 43800000;
std::int32_t Date(int year, int day = 0) { return kZero + (year * 365 + day) * 24; }

std::uint64_t Tag(int index) { return (static_cast<std::uint64_t>(static_cast<std::uint16_t>(index)) << 32) | 0x414141; }

// The history entries keep their kind at +0x68 here (the game's entries answer it through their vtable).
struct Game {
    std::int32_t Kind(const Byte* entry) { return ce::At<std::int32_t>(entry, 0x68); }
};

Byte* Entry(Memory& m, int kind, int tag, std::int32_t date) {
    Byte* e = m.New(0x80);
    Put(e, 0x10, date);
    Put(e, 0x58, Tag(tag));
    Put(e, 0x68, kind);
    return e;
}

// A list at history + 0x20 of nodes (+0 entry, +0x10 next).
void Link(Memory& m, Byte* history, const std::vector<Byte*>& entries) {
    Byte* next = nullptr;
    for (std::size_t i = entries.size(); i-- > 0;) {
        Byte* node = m.New(0x18);
        Put<const Byte*>(node, 0, entries[i]);
        Put<const Byte*>(node, 0x10, next);
        next = node;
    }
    Put<const Byte*>(history, 0x20, next);
}

void Vector(Memory& m, Byte* base, std::size_t offset, const std::vector<Byte*>& entries) {
    Byte* data = m.New(entries.size() * 8 + 8);
    for (std::size_t i = 0; i < entries.size(); ++i) Put<const Byte*>(data, 8 * i, entries[i]);
    Put<const Byte*>(base, offset, data);
    Put<const Byte*>(base, offset + 8, data + 8 * entries.size());
}

// 0xCFD70, written out: floor divisions by hand.
std::int32_t GameYear(std::int32_t date) {
    const auto floor = [](std::int32_t a, std::int32_t b) {
        return a / b - ((a < 0 && -a != (-a / b) * b) ? 1 : 0);
    };
    return floor(floor(date - 0x29C55C0, 24), 365);
}

// 0x9FA230, written out.
std::int32_t GameLost(const Byte* province, const Byte* history, std::uint64_t own, const std::int32_t* owned,
                      std::int32_t* flag) {
    assert(ce::Index(ce::At<std::uint64_t>(province, 0x468)) != ce::Index(own));
    Game g;
    for (const Byte* node = ce::At<const Byte*>(history, 0x20); node != nullptr; node = ce::At<const Byte*>(node, 0x10)) {
        const Byte* e = ce::At<const Byte*>(node, 0);
        const int kind = g.Kind(e);
        if ((kind == 0x2841 || kind == 0x33D1) && ce::Index(ce::At<std::uint64_t>(e, 0x58)) != ce::Index(own) &&
            GameYear(*owned) > 1) {
            const std::int32_t date = ce::At<std::int32_t>(e, 0x10);
            if (*flag < date && *flag <= *owned) *flag = date;
        }
        const std::int32_t inner = GameLost(province, e, own, owned, flag);
        if (GameYear(inner) > 1 && *flag < inner) *flag = inner;
    }
    return *flag;
}

std::int32_t GameNewest(const Byte* province, std::size_t offset, int own) {
    const auto* const* p = ce::At<const Byte* const*>(province, offset + 8);
    const auto* const* begin = ce::At<const Byte* const*>(province, offset);
    while (p != begin) {
        --p;
        if (ce::Index(ce::At<std::uint64_t>(*p, 0x58)) != own) continue;
        std::int32_t date = ce::At<std::int32_t>(*p, 0x10);
        if (GameYear(date) == 1) date += 0x2238;
        return date;
    }
    return 0x29C77F8;
}

// The game's rule; `years` after the owner's modifier.
bool GameKeeps(const ce::In& in, int own, const Byte* owner, std::int32_t years) {
    const std::int32_t owned = GameNewest(in.province, 0x88, own);
    std::int32_t flag = 0x29C77F8;
    std::int32_t day = GameLost(in.province, in.province + 0x30, Tag(own), &owned, &flag);
    day = std::max({day, GameNewest(in.province, 0xA0, own),
                    ce::At<std::int32_t>(ce::At<const Byte*>(owner, 0x1510) + own * 72, 0x34), in.start});
    return years == -1 || day + years * 0x2238 > in.today;
}

}  // namespace

int main() {
    assert(ce::kYearZero == kZero && GameYear(ce::kNoDate) == 1);
    std::mt19937 rng(20261209);
    for (int i = 0; i < 100000; ++i) {
        const auto date = static_cast<std::int32_t>(rng() % 120000000);
        assert(ce::Year(date) == GameYear(date));
    }
    for (std::int32_t d = kZero - 20000; d < kZero + 20000; ++d) assert(ce::Year(d) == GameYear(d));

    constexpr int kCountries = 6, kOwn = 2, kOwner = 4;
    int kept = 0, lost = 0, answers[ce::kAnswers] = {}, left = 0;
    for (int round = 0; round < 60000; ++round) {
        Memory m;
        std::vector<const Byte*> countries;
        std::vector<Byte*> cultures;
        for (int c = 0; c < 3; ++c) {
            Byte* culture = m.New(0x100);
            Put<std::uint64_t>(culture, 0x88, rng() % 2 + 1);
            Put(culture, 0x14, Tag(static_cast<int>(rng() % 3) + 1));
            cultures.push_back(culture);
        }
        for (int c = 0; c < kCountries; ++c) {
            Byte* country = m.New(0x2A00);
            Put(country, 0x20, Tag(c));
            Put<const Byte*>(country, 0x1228, cultures[rng() % 3]);
            Byte* rows = m.New(kCountries * 72);
            for (int r = 0; r < kCountries; ++r)
                Put(rows + r * 72, 0x34, rng() % 3 ? ce::kNoDate : Date(static_cast<int>(1400 + rng() % 320), static_cast<int>(rng() % 365)));
            Put<const Byte*>(country, 0x1510, rows);
            // the modifiers: state, then the list (dense flag, entries, count)
            Byte* modifiers = country + 0x28C8;
            Put<std::int32_t>(modifiers, 0, rng() % 20 == 0 ? 1 : 0);
            const bool dense = rng() % 3 == 0;
            const std::int32_t value = rng() % 2 ? static_cast<std::int32_t>(rng() % 1500) - 1200 : 0;
            Put<std::uint8_t>(modifiers + 8, 0x10, dense ? 1 : 0);
            const int count = dense ? 0x286 : 3;
            Byte* entries = m.New(static_cast<std::size_t>(count) * 8);
            if (dense) {
                Put(entries, 8 * 0x114, std::int32_t{0x114});
                Put(entries, 8 * 0x114 + 4, value);
            } else {
                Put(entries, 0, std::int32_t{0x20});
                Put(entries, 4, std::int32_t{77});
                Put(entries, 8, std::int32_t{0x114});
                Put(entries, 12, value);
                Put(entries, 16, std::int32_t{0x114});  // only the first counts
                Put(entries, 20, value + 400);
            }
            Put<const Byte*>(modifiers + 8, 0x58, entries);
            Put<std::int32_t>(modifiers + 8, 0x64, count);
            countries.push_back(country);
        }
        Byte* state = m.New(0x2200);
        Byte* mode = m.New(0x40);
        Put<std::int32_t>(mode, 0x34, static_cast<std::int32_t>(rng() % 5));
        Put<const Byte*>(state, 0x2150, mode);
        Byte* province = m.New(0x2E10);
        Put(province, 0x468, Tag(kOwner));
        Put<const Byte*>(province, 0x440, cultures[rng() % 3]);

        // The history: owner entries at rising dates in the game (here mostly), some inside other entries, some with
        // the first years' dates, and entries of other kinds.
        std::vector<Byte*> top, owners, cores;
        int year = rng() % 6 ? static_cast<int>(1440 + rng() % 200) : static_cast<int>(rng() % 3);
        for (int n = static_cast<int>(rng() % 7); n > 0; --n) {
            const int tag = rng() % 2 ? kOwn : static_cast<int>(rng() % kCountries);
            const int kinds[] = {0x2841, 0x2841, 0x33D1, 0x1234};
            const int kind = kinds[rng() % 4];
            Byte* e = Entry(m, kind, tag, Date(year, static_cast<int>(rng() % 365)));
            if (kind != 0x1234) owners.push_back(e);
            if (rng() % 2) {
                Byte* around = Entry(m, 0x1234, 0, Date(year));
                Link(m, around, {e});
                top.push_back(around);
            } else {
                top.push_back(e);
            }
            year += static_cast<int>(rng() % 90) - (rng() % 5 == 0 ? 40 : 0);
        }
        Link(m, province + 0x30, top);
        Vector(m, province, 0x88, owners);
        for (int n = static_cast<int>(rng() % 3); n > 0; --n)
            cores.push_back(Entry(m, 0x1234, rng() % 2 ? kOwn : 1, rng() % 4 ? Date(static_cast<int>(1440 + rng() % 270)) : Date(1)));
        Vector(m, province, 0xA0, cores);

        ce::In in{};
        in.country = countries[kOwn];
        in.province = province;
        in.countries = countries.data();
        in.state = state;
        in.today = Date(static_cast<int>(1450 + rng() % 300), static_cast<int>(rng() % 365));
        in.start = Date(1444, 314);
        in.years = {50, 150, rng() % 3 ? -1 : 20};
        in.yearsTransformed = rng() % 30 == 0;

        // The years, written out.
        const Byte* culture = ce::At<const Byte*>(province, 0x440);
        const Byte* ownCulture = ce::At<const Byte*>(countries[kOwn], 0x1228);
        std::int32_t years = 50;
        if (ce::At<std::uint64_t>(culture, 0x88) == ce::At<std::uint64_t>(ownCulture, 0x88)) {
            const int s = ce::At<std::int32_t>(mode, 0x34);
            const int primary = (s == 2 || s == 3) ? 0 : ce::Index(ce::At<std::uint64_t>(culture, 0x14));
            years = primary == kOwn ? in.years.ownCulture : 150;
        }
        const Byte* modifiers = countries[kOwner] + 0x28C8;
        const bool leave = years > 0 && (in.yearsTransformed || ce::At<std::int32_t>(modifiers, 0) == 1);
        if (years > 0) {
            const auto* entries = ce::At<const std::int32_t*>(modifiers + 8, 0x58);
            const std::int32_t value = ce::At<std::uint8_t>(modifiers + 8, 0x10) ? entries[2 * 0x114 + 1] : entries[3];
            years = static_cast<std::int32_t>((value + 1000LL) * (years * 1000LL) / 1000) / 1000;
        }

        Game g;
        const ce::Answer answer = ce::Kept(in, g);
        ++answers[static_cast<int>(answer)];
        if (leave) {
            assert(answer == ce::Answer::Ask);
            ++left;
            continue;
        }
        const bool game = GameKeeps(in, kOwn, countries[kOwner], years);
        assert((answer != ce::Answer::Ask) == game);
        ++(game ? kept : lost);
    }
    for (int n : answers) assert(n > 100);
    assert(kept > 5000 && lost > 5000 && left > 100);
    std::printf("ok: %d kept, %d lost, %d left to the game\n", kept, lost, left);
    return 0;
}
