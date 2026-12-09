// cannon_merge: on random ship and country lists, the eight ids the cannon count reads have the same values after
// the game's merge of the whole country list (MergeReference) and after the module's merge of the matches only, and
// again after a further merge (the flagship's) into both. Also the cases the module leaves to the game.
#include "../src/modules/cannon_merge_core.hpp"

#include <cassert>
#include <cstdio>
#include <random>

namespace cm = sb::cannon_merge;

namespace {

std::mt19937 rng(12345);

int Pick(int lo, int hi) { return std::uniform_int_distribution<int>(lo, hi)(rng); }

std::int32_t RandomId() {
    switch (Pick(0, 3)) {
    case 0: return cm::kIds[Pick(0, 7)];
    case 1: return Pick(0, sb::kModStaticEnd - 1);
    case 2: return Pick(sb::kModStaticEnd + 1, 5000);
    default: return Pick(cm::kIdLow - 2, cm::kIdHigh + 2);
    }
}

// A ship list as 0xAE7230 starts it (not dense) plus a few entries, or a dense list of at least 0x286 entries.
cm::ListCopy RandomDest(bool dense) {
    cm::ListCopy d;
    d.isDense = dense;
    if (dense) {
        d.grow(sb::kModStaticEnd + Pick(0, 50));
        for (std::int32_t i = 0; i < sb::kModStaticEnd; ++i) {
            d.e[2 * i] = Pick(0, 9) == 0 ? 0 : i;
            d.e[2 * i + 1] = Pick(-2000, 2000);
        }
        d.n = sb::kModStaticEnd;
        for (int k = Pick(0, 40); k > 0; --k) sb::Append(d, Pick(sb::kModStaticEnd + 1, 5000), Pick(-2000, 2000));
    } else {
        d.grow(8);
        for (int k = Pick(0, 12); k > 0; --k) sb::Append(d, RandomId(), Pick(-2000, 2000));
    }
    return d;
}

// A country list: dense (slot i holds id i for i < 0x286, then dynamic ids) or a plain list with repeats.
std::vector<std::int32_t> RandomSource(bool dense, std::int32_t& count) {
    std::vector<std::int32_t> e;
    if (dense) {
        for (std::int32_t i = 0; i < sb::kModStaticEnd; ++i) {
            e.push_back(Pick(0, 19) == 0 ? cm::kIds[Pick(0, 7)] : i);
            e.push_back(Pick(-100000, 100000));
        }
    }
    for (int k = Pick(0, 400); k > 0; --k) {
        e.push_back(RandomId());
        e.push_back(Pick(-100000, 100000));
    }
    count = static_cast<std::int32_t>(e.size() / 2);
    return e;
}

bool SameEight(const cm::ListCopy& a, const cm::ListCopy& b) {
    for (std::int32_t id : cm::kIds) {
        if (cm::Visible(a.isDense, a.entries(), a.n, id) != cm::Visible(b.isDense, b.entries(), b.n, id)) return false;
    }
    return true;
}

}  // namespace

int main() {
    for (std::int32_t id = -5; id < 0x300; ++id) {
        bool listed = false;
        for (std::int32_t k : cm::kIds) listed = listed || k == id;
        assert(cm::IsCannonId(id) == listed);
    }
    int cases = 0, answered = 0, refused = 0;
    for (int round = 0; round < 20000; ++round) {
        const bool destDense = Pick(0, 4) == 0;
        const bool srcDense = Pick(0, 1) == 1;
        cm::ListCopy game = RandomDest(destDense);
        cm::ListCopy ours = game;
        std::int32_t count = 0;
        const std::vector<std::int32_t> src = RandomSource(srcDense, count);
        const sb::ModSource s{srcDense, src.data(), count};
        cm::Matches m;
        assert(cm::DestApplies(game.isDense, game.n));
        if (!cm::Collect(s, m)) {
            ++refused;
            continue;
        }
        ++cases;
        sb::MergeReference(game, s);
        cm::MergeMatches(ours, m);
        assert(SameEight(game, ours));
        // The flagship's list merged into both afterwards.
        std::int32_t fc = 0;
        const std::vector<std::int32_t> flag = RandomSource(false, fc);
        sb::MergeReference(game, sb::ModSource{false, flag.data(), fc});
        sb::MergeReference(ours, sb::ModSource{false, flag.data(), fc});
        assert(SameEight(game, ours));
        if (m.count > 0) ++answered;
    }
    // A dense ship list below 0x286 entries is left to the game: there an appended id lands in a static slot.
    assert(!cm::DestApplies(true, sb::kModStaticEnd - 1) && cm::DestApplies(true, sb::kModStaticEnd));
    assert(cm::DestApplies(false, 0));
    {
        cm::ListCopy d;
        d.isDense = true;
        d.grow(0x300);
        d.n = 0x23F;  // the next append lands in id 0x23F's slot
        for (std::int32_t i = 0; i < d.n; ++i) d.e[2 * i] = i;
        cm::ListCopy ours = d;
        const std::int32_t src[] = {5000, 7, 0x23F, 11};
        sb::MergeReference(d, sb::ModSource{false, src, 2});
        cm::Matches m;
        assert(cm::Collect(sb::ModSource{false, src, 2}, m));
        cm::MergeMatches(ours, m);
        assert(!SameEight(d, ours));  // why DestApplies refuses it
    }
    // More than kMaxMatches matching entries: refused.
    {
        std::vector<std::int32_t> e;
        for (int i = 0; i <= cm::kMaxMatches; ++i) {
            e.push_back(0x201);
            e.push_back(1);
        }
        cm::Matches m;
        assert(!cm::Collect(sb::ModSource{false, e.data(), static_cast<std::int32_t>(e.size() / 2)}, m));
    }
    // A value object on one of the ids: refused.
    {
        std::vector<unsigned char> table(0x300 * cm::kDefinitionStride, 0);
        assert(!cm::AnyValueObject(table.data()));
        table[0x1FA * cm::kDefinitionStride + cm::kDefinitionValue] = 1;
        assert(cm::AnyValueObject(table.data()));
    }
    std::printf("cannon_merge ok (%d cases, %d with matches, %d refused)\n", cases, answered, refused);
    return 0;
}
