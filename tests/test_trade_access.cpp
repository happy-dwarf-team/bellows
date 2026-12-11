// trade_access: the module's list is the game's (0x38B070, written out here with its relation rows) for random nodes
// and agreements, the odd ones included: a key twice, an object of another country, no object.
#include "../src/modules/trade_access_core.hpp"

#include <algorithm>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <memory>
#include <random>
#include <vector>

using namespace sb::trade_access;

namespace {

constexpr int kTags = 40;

template <class T> void Put(Byte* at, T value) {
    std::memcpy(at, &value, sizeof value);
}

constexpr std::uint64_t Tag(int index) { return static_cast<std::uint64_t>(index) << 32 | 0x2D2D2D; }

struct World {
    std::vector<Byte> country = std::vector<Byte>(0x2400);
    std::vector<Byte> rows = std::vector<Byte>(kTags * 72);
    std::vector<Byte> agreements;
    std::vector<Byte> objects = std::vector<Byte>(64 * 0x20);
    std::vector<Byte> state = std::vector<Byte>(0x2200);
    std::vector<Byte> nodes;
    std::vector<std::vector<Byte>> members;

    explicit World(int own) {
        Put(country.data() + 0x20, Tag(own));
        Put(country.data() + kDiplomacy + 0x18, rows.data());
        for (int i = 0; i < kTags; ++i) {
            Put(rows.data() + i * 72, country.data() + kDiplomacy);
            Put(rows.data() + i * 72 + 0x10, Tag(i));
        }
    }
    // key, the object's country (-1: no object)
    void Agreements(const std::vector<std::pair<int, int>>& list) {
        agreements.assign(list.size() * kAgreementBytes + 1, 0);
        for (std::size_t i = 0; i < list.size(); ++i) {
            Byte* a = agreements.data() + i * kAgreementBytes;
            Put(a, std::int32_t{list[i].first});
            if (list[i].second < 0) continue;
            Byte* object = objects.data() + (i % 64) * 0x20;
            Put(object + kObjectTag, Tag(list[i].second));
            Put(a + kAgreementObject, object);
        }
        Put(country.data() + kDiplomacy + kAgreements, agreements.data());
        Put(country.data() + kDiplomacy + kAgreementCount, static_cast<std::int32_t>(list.size()));
    }
    void Nodes(const std::vector<std::vector<int>>& list) {
        nodes.assign(list.size() * kNodeBytes, 0);
        members.assign(list.size(), {});
        for (std::size_t i = 0; i < list.size(); ++i) {
            members[i].assign(list[i].size() * kMemberBytes + 1, 0);
            for (std::size_t m = 0; m < list[i].size(); ++m) Put(members[i].data() + m * kMemberBytes, Tag(list[i][m]));
            Put(nodes.data() + i * kNodeBytes + kMembers, members[i].data());
            Put(nodes.data() + i * kNodeBytes + kMembersEnd, members[i].data() + list[i].size() * kMemberBytes);
        }
        Put(state.data() + kNodes, nodes.data());
        Put(state.data() + kNodeCount, static_cast<std::int32_t>(list.size()));
    }
};

std::vector<const Byte*> GameList(const World& w, const Byte* first) {
    std::vector<const Byte*> out;
    const Byte* country = w.country.data();
    const std::int16_t own = Index(At<std::uint64_t>(country, 0x20));
    const std::int32_t n = At<std::int32_t>(w.state.data(), kNodeCount);
    for (std::int32_t i = 0; i < n; ++i) {
        const Byte* node = i == 0 ? first : At<const Byte*>(w.state.data(), kNodes) + i * kNodeBytes;
        const auto* member = At<const Byte*>(node, kMembers);
        const auto* end = At<const Byte*>(node, kMembersEnd);
        for (; member != end; member += kMemberBytes) {
            const std::int16_t index = Index(At<std::uint64_t>(member, 0));
            bool counts = index == own;
            if (!counts) {
                const Byte* row = At<const Byte*>(country, 0x1510) + index * 72;
                const auto* dip = At<const Byte*>(row, 0);
                const std::int16_t target = Index(At<std::uint64_t>(row, 0x10));
                const auto* a = At<const Byte*>(dip, 0xE0);
                const auto* stop = a + At<std::int32_t>(dip, 0xEC) * 16;
                while (a != stop && At<std::int32_t>(a, 0) != target) a += 16;
                if (a != stop) {
                    const auto* object = At<const Byte*>(a, 8);
                    counts = object != nullptr && Index(At<std::uint64_t>(object, 0x18)) == target;
                }
            }
            if (counts) {
                out.push_back(node);
                break;
            }
        }
    }
    return out;
}

void Random() {
    std::mt19937 rng(379);
    const auto pick = [&](int n) { return static_cast<int>(rng() % static_cast<unsigned>(n)); };
    long lists = 0, filled = 0, partnerNodes = 0;
    for (int round = 0; round < 20000; ++round) {
        const int own = pick(kTags);
        World w(own);
        std::vector<std::pair<int, int>> agreements;
        for (int i = pick(4) == 0 ? 0 : pick(6); i > 0; --i) {
            const int key = pick(kTags);
            const int kind = pick(6);
            agreements.emplace_back(key, kind == 0 ? -1 : kind == 1 ? pick(kTags) : key);
            if (pick(4) == 0) agreements.emplace_back(key, pick(2) == 0 ? key : -1);  // the key twice
        }
        w.Agreements(agreements);
        std::vector<std::vector<int>> nodes(1 + pick(10));
        for (auto& node : nodes) {
            std::vector<int> all(kTags);
            for (int i = 0; i < kTags; ++i) all[static_cast<std::size_t>(i)] = i;
            std::shuffle(all.begin(), all.end(), rng);
            all.resize(static_cast<std::size_t>(pick(8)));
            node = all;
        }
        w.Nodes(nodes);
        World null(own);  // the game's "no node", with or without members
        null.Nodes({pick(3) == 0 ? std::vector<int>{own} : std::vector<int>{}});
        const Byte* first = null.nodes.data();
        const auto game = GameList(w, first);
        const Byte* ours[16];
        const std::int64_t n = List(w.country.data(), w.state.data(), first, ours, 16);
        assert(n == static_cast<std::int64_t>(game.size()));
        assert(std::equal(game.begin(), game.end(), ours));
        ++lists;
        filled += n > 0;
        w.Agreements({});
        partnerNodes += n - List(w.country.data(), w.state.data(), first, ours, 16);
        if (n > 0) assert(List(w.country.data(), w.state.data(), first, ours, 0) <= 0);  // no room
    }
    assert(filled > lists / 4 && partnerNodes > 1000);
    std::printf("trade_access: %ld lists, %ld nodes through an agreement\n", lists, partnerNodes);
}

void Edges() {
    World w(3);
    w.Nodes({{}, {7}, {3}});
    World null(3);
    null.Nodes({{}});
    const Byte* out[4];
    const auto list = [&](std::int64_t room) {
        return List(w.country.data(), w.state.data(), null.nodes.data(), out, room);
    };
    w.Agreements({{7, 7}});
    assert(list(4) == 2 && out[0] == w.nodes.data() + kNodeBytes && out[1] == w.nodes.data() + 2 * kNodeBytes);
    assert(list(2) == 2 && list(1) == -1);  // room for exactly as many, and for one fewer
    w.Agreements({{7, -1}, {7, 7}});        // the first one under the key decides
    assert(list(4) == 1 && out[0] == w.nodes.data() + 2 * kNodeBytes);
    w.Agreements({{7, 8}});  // its object names another country
    assert(list(4) == 1);
    w.Agreements(std::vector<std::pair<int, int>>(kMaxAgreements + 1, {7, 7}));
    assert(list(4) == -1);  // left to the game
    w.Agreements(std::vector<std::pair<int, int>>(kMaxAgreements, {7, 7}));
    assert(list(4) == 2);
}

}  // namespace

int main() {
    Random();
    Edges();
    return 0;
}
