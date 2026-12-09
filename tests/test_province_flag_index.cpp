// province_flag_index_core.hpp: the bitsets, healing, and the indexed walk against the full walk.
//
// The walks run over a stand-in world (provinces with the two template bytes and both flag vectors, the list in
// some order, a limit of the flag test and maybe one more child with a fixed answer per province, effects that
// set or clear flags while the walk runs, or random_province's appends, logged as a<pid>). The full walk is the
// game's order (VisitEvery / VisitAny / VisitList at every position); the indexed walk must make the same calls in
// the same order and leave the same vectors.
//
// SB_PROVINCE_WALK_CORPUS names a corpus of the game's own walks (eu4-engine-lab
// scripts/province_walk_corpus.py: 0x6367A0, 0xC1F860 and 0x63FBC0 run under a CPU emulator with the game's flag
// test).
// Each case is checked twice: the full walk must give the game's calls and vectors, and so must the indexed one.
// Without the variable that part is skipped, as in CI.
#include "../src/modules/province_flag_index_core.hpp"

#include <algorithm>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <random>
#include <sstream>
#include <string>
#include <vector>

namespace pfi = sb::pfi;

namespace {

struct Mutation {
    char op;  // 's' set, 'c' clear
    int pid;
    int vec;
    std::int16_t flag;
};

struct Province {
    unsigned b228 = 8, b229 = 0;
    std::vector<std::int16_t> v[2];
};

struct World {
    bool any = false;
    bool list = false;  // random_province's list builder (0x63FBC0)
    std::int16_t flag = 0;
    int effects = 1;
    std::map<int, Province> prov;
    std::vector<int> order;
    bool hasSecond = false;
    std::map<int, bool> second;
    std::map<int, std::vector<Mutation>> mutations;  // at the k-th effect call
};

bool Has(const Province& p, std::int16_t flag) {
    for (const auto& v : p.v)
        if (std::find(v.begin(), v.end(), flag) != v.end()) return true;
    return false;
}

// One run: the world's state, the log of calls and the index the "writers" tell.
struct Run {
    World w;
    pfi::Index* index = nullptr;
    std::vector<std::string> log;
    int calls = 0;
    int pid = 0;

    // The game adapter of VisitEvery / VisitAny.
    int Element(std::size_t pos) const { return w.order[pos]; }
    bool Visible(int pid, bool any) const {
        const Province& p = w.prov.at(pid);
        if ((p.b228 & 8) == 0) return false;
        return !any || (p.b229 & 8) == 0;
    }
    void Enter(int p) { pid = p; }
    std::int32_t Children() const { return w.hasSecond ? 2 : 1; }
    bool Evaluate(std::int32_t i) {
        if (i == 0) return pid > 0 && Has(w.prov.at(pid), w.flag);  // the game's flag test
        log.push_back("h" + std::to_string(pid));
        return w.second.at(pid);
    }
    std::int32_t Effects() const { return w.effects; }
    void Execute(std::int32_t) {
        log.push_back("x" + std::to_string(pid));
        if (auto it = w.mutations.find(calls); it != w.mutations.end()) {
            for (const Mutation& m : it->second) {
                auto& v = w.prov.at(m.pid).v[m.vec];
                if (m.op == 's') {
                    if (std::find(v.begin(), v.end(), m.flag) == v.end() && m.flag != -1) v.push_back(m.flag);
                    if (index != nullptr) index->Note(m.pid, m.flag);  // the add hook runs after every set
                } else {
                    v.erase(std::remove(v.begin(), v.end(), m.flag), v.end());
                }
                log.push_back(std::string(1, m.op) + std::to_string(m.pid) + "." + std::to_string(m.vec) + "." + std::to_string(m.flag));
            }
        }
        ++calls;
    }

    void Append(int p) { log.push_back("a" + std::to_string(p)); }

    std::string Final() const {
        std::string out;
        for (int pid : w.order) {
            const Province& p = w.prov.at(pid);
            if (!out.empty()) out += ' ';
            out += std::to_string(pid) + ":";
            for (int k = 0; k < 2; ++k) {
                if (k) out += '/';
                if (p.v[k].empty()) out += '-';
                for (std::size_t i = 0; i < p.v[k].size(); ++i) out += (i ? "," : "") + std::to_string(p.v[k][i]);
            }
        }
        return out;
    }
    std::string Log() const {
        std::string out;
        for (const auto& s : log) out += (out.empty() ? "" : " ") + s;
        return out.empty() ? "-" : out;
    }
};

struct Result {
    std::string log, final;
    int any = -1;
    pfi::WalkCount count;
};

Result Full(const World& w) {
    Run r{w};
    Result res;
    bool found = false;
    for (std::size_t pos = 0; pos < w.order.size(); ++pos) {
        if (w.any) {
            if (!pfi::VisitAny(r, pos)) {
                found = true;
                break;
            }
        } else if (w.list) {
            pfi::VisitList(r, pos);
        } else {
            pfi::VisitEvery(r, pos);
        }
    }
    res.log = r.Log();
    res.final = r.Final();
    if (w.any) res.any = found ? 1 : 0;
    return res;
}

// The module's walk: a layout of the list, the flag's bitset from the vectors, the indexed (or checked) walk.
// `stale` sets extra bits first (a superset left from earlier walks), which must not change anything.
Result Indexed(const World& w, bool checked, std::mt19937* stale = nullptr) {
    pfi::Index index;
    Run r{w};
    r.index = &index;
    std::vector<std::int32_t> pids(w.order.begin(), w.order.end());
    const int maxPid = *std::max_element(w.order.begin(), w.order.end());
    pfi::Layout* layout = index.Rebuild(nullptr, static_cast<std::int32_t>(pids.size()), nullptr, pids, maxPid);
    auto has = [&](std::size_t pos) { return Has(r.w.prov.at(layout->pidAt[pos]), w.flag); };
    pfi::Bits* bits = index.Ensure(*layout, w.flag, has);
    if (stale != nullptr)
        for (std::size_t pos = 0; pos < pids.size(); ++pos)
            if ((*stale)() % 3 == 0) bits->Set(pos);
    Result res;
    bool found = false;
    auto visit = [&](std::size_t pos) {
        if (w.list) return pfi::VisitList(r, pos);
        if (!w.any) return pfi::VisitEvery(r, pos);
        if (pfi::VisitAny(r, pos)) return true;
        found = true;
        return false;
    };
    if (checked)
        pfi::WalkChecked(*layout, *bits, has, visit, res.count);
    else
        pfi::WalkIndexed(*layout, *bits, has, visit, res.count);
    res.log = r.Log();
    res.final = r.Final();
    if (w.any) res.any = found ? 1 : 0;
    return res;
}

void TestBits() {
    pfi::Bits b(130);
    assert(b.Next(0) == 130 && b.Count() == 0);
    b.Set(0);
    b.Set(64);
    b.Set(129);
    b.Set(130);  // outside: ignored
    assert(b.Count() == 3 && b.Test(64) && !b.Test(65) && !b.Test(130));
    assert(b.Next(0) == 0 && b.Next(1) == 64 && b.Next(65) == 129 && b.Next(130) == 130);
    b.Reset(64);
    assert(b.Next(1) == 129);
}

void TestIndex() {
    pfi::Index index;
    std::vector<std::vector<std::int16_t>> flags(8);
    flags[3] = {5, 7};
    flags[6] = {7};
    // List: pids 0 (an entry without a province), 1..7.
    std::vector<std::int32_t> pids = {0, 1, 2, 3, 4, 5, 6, 7};
    pfi::Layout* layout = index.Rebuild(nullptr, 8, nullptr, pids, 7);
    auto has = [&](std::size_t pos) {
        const auto& f = flags[static_cast<std::size_t>(layout->pidAt[pos])];
        return std::find(f.begin(), f.end(), std::int16_t{7}) != f.end();
    };
    pfi::Bits* bits = index.Ensure(*layout, 7, has);
    assert(index.Ensure(*layout, 7, has) == bits && index.builds_ == 1);
    assert(bits->Test(0) && bits->Test(3) && bits->Test(6) && bits->Count() == 3);  // position 0: id 0, always set
    // An add on a province of the list sets its bit; one without a bitset, outside the list or id <= 0 does nothing.
    flags[2].push_back(7);
    index.Note(2, 7);
    index.Note(9, 7);
    index.Note(-1, 7);
    index.Note(4, 8);
    assert(bits->Test(2) && bits->Count() == 4 && layout->Slot(8).load() == nullptr);
    // Healing: a set bit without the flag is cleared, one with it stays.
    flags[3] = {5};
    std::uint64_t healed = 0;
    assert(!pfi::Index::Heal(*bits, 3, has, &healed) && healed == 1 && !bits->Test(3));
    assert(pfi::Index::Heal(*bits, 6, has, &healed) && healed == 1 && bits->Test(6));
    // A new layout drops the bitsets; Drop forgets the layout.
    pfi::Layout* next = index.Rebuild(nullptr, 8, nullptr, pids, 7);
    assert(next != layout && next->Slot(7).load() == nullptr && index.Current() == next);
    index.Drop();
    assert(index.Current() == nullptr);
    index.Note(2, 7);  // no layout: nothing
    // Duplicate ids in the list keep their first position.
    pfi::Layout* dup = index.Rebuild(nullptr, 3, nullptr, {2, 2, 1}, 2);
    assert(dup->posOf[2] == 0 && dup->posOf[1] == 2);
}

// The flag test through the bitsets (province_flag_test): random adds (each seen by the writer hook, Note), clears
// (unseen: the bit stays) and tests over a stand-in world. A test the bitset answers is false only for a province
// without the flag; a test it leaves to the game gets the game's answer, and a false one settles the bit.
void TestFlagTest() {
    std::mt19937 rng(20261205);
    constexpr int kProvinces = 300;
    constexpr std::int16_t kFlags = 6;
    pfi::Index index;
    std::vector<std::int32_t> pids;
    for (int i = 1; i <= kProvinces; ++i) pids.push_back(i);
    std::shuffle(pids.begin(), pids.end(), rng);
    pfi::Layout* layout = index.Rebuild(nullptr, kProvinces, nullptr, pids, kProvinces);
    std::vector<std::vector<std::int16_t>> flags(kProvinces + 1);
    for (int pid = 1; pid <= kProvinces; ++pid)
        for (std::int16_t f = 0; f < kFlags; ++f)
            if (rng() % 4 == 0) flags[static_cast<std::size_t>(pid)].push_back(f);
    auto holds = [&](int pid, std::int16_t f) {
        const auto& v = flags[static_cast<std::size_t>(pid)];
        return std::find(v.begin(), v.end(), f) != v.end();
    };
    std::uint64_t absent = 0, asked = 0, settled = 0;
    for (int step = 0; step < 200000; ++step) {
        const int pid = 1 + static_cast<int>(rng() % kProvinces);
        const auto f = static_cast<std::int16_t>(rng() % kFlags);
        const unsigned op = rng() % 10;
        if (op == 0) {  // the game adds the flag; the writer hook notes it
            if (!holds(pid, f)) flags[static_cast<std::size_t>(pid)].push_back(f);
            index.Note(pid, f);
        } else if (op == 1) {  // the game clears it; nothing notes that
            auto& v = flags[static_cast<std::size_t>(pid)];
            v.erase(std::remove(v.begin(), v.end(), f), v.end());
        } else {
            auto has = [&](std::size_t pos) { return holds(layout->pidAt[pos], f); };
            pfi::Bits* bits = index.Ensure(*layout, f, has);
            const auto pos = static_cast<std::size_t>(layout->posOf[static_cast<std::size_t>(pid)]);
            if (pfi::Answer(*bits, pos) == pfi::TestAnswer::kAbsent) {
                assert(!holds(pid, f));
                ++absent;
            } else {
                ++asked;
                if (!holds(pid, f)) {
                    pfi::Settle(*bits, pos, has);
                    assert(!bits->Test(pos));
                    ++settled;
                }
            }
        }
    }
    // Every kind of answer happened.
    assert(absent > 0 && asked > 0 && settled > 0);
    std::printf("flag test: %llu answered absent, %llu asked, %llu settled\n", static_cast<unsigned long long>(absent),
                static_cast<unsigned long long>(asked), static_cast<unsigned long long>(settled));
}

// The game refills the province list in place (0x76E450 after map_random, 0x74E660 at setup): same buffer, same
// count, other provinces at the positions. The address, count and province array still match, so only the
// invalidation from the refill hooks makes the next walk rebuild the layout.
void TestRefillInPlace() {
    pfi::Index index;
    std::vector<std::vector<std::int16_t>> flags(9);
    flags[2] = {7};
    flags[8] = {7};
    int list[4] = {};  // stands in for the list's buffer: only its address is compared
    int provinces = 0;
    std::vector<std::int32_t> elems = {1, 2, 3, 4};  // the province id at each position of the buffer
    auto layoutNow = [&]() {
        if (pfi::Layout* l = index.Matching(list, 4, &provinces)) return l;
        return index.Rebuild(list, 4, &provinces, elems, 8);
    };
    auto walk = [&](pfi::Layout& l) {  // the provinces an indexed walk tests, by id
        pfi::Bits* bits = index.Ensure(l, 7, [&](std::size_t pos) {
            const auto& f = flags[static_cast<std::size_t>(l.pidAt[pos])];
            return std::find(f.begin(), f.end(), std::int16_t{7}) != f.end();
        });
        std::vector<std::int32_t> seen;
        for (std::size_t pos = bits->Next(0); pos < l.pidAt.size(); pos = bits->Next(pos + 1)) seen.push_back(elems[pos]);
        return seen;
    };
    pfi::Layout* first = layoutNow();
    assert(walk(*first) == std::vector<std::int32_t>{2});
    assert(index.Matching(list, 4, &provinces) == first);
    // Refilled in place: province 8 (with the flag) now sits at position 1, province 2 at position 3.
    elems = {5, 8, 6, 2};
    // Without the invalidation the stale layout still matches and its bitset sends the walk to position 1 only.
    assert(index.Matching(list, 4, &provinces) == first && walk(*first) == std::vector<std::int32_t>{8});
    // With it, the next walk drops the layout and rebuilds it from the list as it is now.
    index.Invalidate();
    const std::uint64_t drops = index.drops_;
    assert(index.Matching(list, 4, &provinces) == nullptr && index.drops_ == drops + 1 && index.Current() == nullptr);
    pfi::Layout* second = layoutNow();
    assert(second != first && second->pidAt == elems);
    assert(walk(*second) == (std::vector<std::int32_t>{8, 2}));
    assert(index.Matching(list, 4, &provinces) == second);  // one invalidation drops once
    // An invalidation from a save loaded or left works the same; a changed count or address never matches.
    index.Invalidate();
    index.Invalidate();
    assert(index.Matching(list, 4, &provinces) == nullptr);
    pfi::Layout* third = layoutNow();
    assert(index.Matching(list, 4, &provinces) == third && index.Matching(list, 3, &provinces) == nullptr &&
           index.Matching(list + 1, 4, &provinces) == nullptr && index.Matching(list, 4, nullptr) == nullptr);
}

World RandomWorld(std::mt19937& rng) {
    auto pick = [&](int n) { return static_cast<int>(rng() % static_cast<unsigned>(n)); };
    const std::int16_t pool[] = {3, 7, 12, 0, 5, 9, 32767, 100, -2, -1};
    World w;
    w.any = pick(4) == 0;
    w.list = !w.any && pick(3) == 0;
    w.flag = pool[pick(10)];
    const int n = 1 + pick(60);
    const int pHas = pick(5);  // 0, 25, 50, 75, 100 % of the provinces hold the flag
    for (int pid = 1; pid <= n; ++pid) {
        Province p;
        p.b228 = pick(10) ? 8 : static_cast<unsigned>(pick(2) ? 0 : 0xF7);
        p.b229 = pick(10) ? 0 : 8;
        for (int k = 0, m = pick(4); k < m; ++k) {
            const std::int16_t f = pool[pick(9)];
            if (f != w.flag && std::find(p.v[0].begin(), p.v[0].end(), f) == p.v[0].end()) p.v[0].push_back(f);
        }
        if (pick(4) < pHas) {
            auto& v = p.v[pick(5) ? 0 : 1];
            v.insert(v.begin() + pick(static_cast<int>(v.size()) + 1), w.flag);
        }
        w.prov[pid] = p;
        w.order.push_back(pid);
    }
    if (pick(6) == 0) std::shuffle(w.order.begin(), w.order.end(), rng);
    if (pick(8) == 0) {  // an entry without a province (id 0): always visited
        w.prov[0] = Province{};
        w.order.insert(w.order.begin(), 0);
    }
    w.hasSecond = pick(2) == 0;
    for (int pid : w.order) w.second[pid] = pick(5) < 3;
    w.effects = w.any || w.list ? 0 : 1 + pick(2);
    if (!w.any && !w.list) {
        for (int k = 0, m = pick(8); k < m; ++k) {
            const int pid = 1 + pick(n);
            const std::int16_t f = pick(6) ? w.flag : pool[pick(10)];
            w.mutations[pick(n + 1)].push_back(Mutation{pick(2) ? 's' : 'c', pid, pick(5) ? 0 : 1, f});
        }
    }
    return w;
}

void TestRandom() {
    std::mt19937 rng(20261130);
    std::uint64_t positions = 0, visited = 0;
    for (int i = 0; i < 20000; ++i) {
        const World w = RandomWorld(rng);
        const Result full = Full(w);
        const Result fast = Indexed(w, false);
        const Result checked = Indexed(w, true);
        std::mt19937 stale(i);
        const Result superset = Indexed(w, false, &stale);
        assert(fast.log == full.log && fast.final == full.final && fast.any == full.any);
        assert(checked.log == full.log && checked.final == full.final && checked.any == full.any && checked.count.missed == 0);
        assert(superset.log == full.log && superset.final == full.final && superset.any == full.any);
        positions += fast.count.positions;
        visited += fast.count.visited;
    }
    std::printf("random: 20000 walks, %llu positions, %llu visited by the index\n",
                static_cast<unsigned long long>(positions), static_cast<unsigned long long>(visited));
}

// A lost writer: a flag added without telling the index is what the checked walk counts.
void TestMissedWriter() {
    World w;
    w.flag = 7;
    for (int pid = 1; pid <= 5; ++pid) {
        w.prov[pid] = Province{};
        w.order.push_back(pid);
    }
    w.prov[4].v[0] = {7};
    pfi::Index index;
    Run r{w};
    std::vector<std::int32_t> pids(w.order.begin(), w.order.end());
    pfi::Layout* layout = index.Rebuild(nullptr, 5, nullptr, pids, 5);
    auto has = [&](std::size_t pos) { return Has(r.w.prov.at(layout->pidAt[pos]), w.flag); };
    pfi::Bits* bits = index.Ensure(*layout, 7, has);
    r.w.prov[2].v[1] = {7};  // not noted
    pfi::WalkCount count;
    pfi::WalkChecked(*layout, *bits, has, [&](std::size_t pos) { return pfi::VisitEvery(r, pos); }, count);
    assert(count.missed == 1 && count.visited == 5);
}

// ---- the game's corpus ----

std::vector<std::string> Split(const std::string& s, char sep) {
    std::vector<std::string> out;
    std::string cur;
    std::istringstream in(s);
    while (std::getline(in, cur, sep))
        if (!cur.empty()) out.push_back(cur);
    return out;
}

std::vector<std::int16_t> Ids(const std::string& s) {
    std::vector<std::int16_t> out;
    if (s == "-") return out;
    for (const auto& t : Split(s, ',')) out.push_back(static_cast<std::int16_t>(std::stoi(t)));
    return out;
}

void TestCorpus(const char* path) {
    std::ifstream in(path);
    assert(in && "corpus not readable");
    std::string line;
    World w;
    std::string expectLog, expectFinal;
    int expectAny = -1;
    std::uint64_t cases = 0, positions = 0, visited = 0, differences = 0;
    while (std::getline(in, line)) {
        if (line.empty() || line[0] == '#') continue;
        std::istringstream ls(line);
        std::string tag;
        ls >> tag;
        if (tag == "case") {
            w = World{};
            expectAny = -1;
            std::string id, kind, flag, effects;
            ls >> id >> kind >> flag >> effects;
            w.any = kind == "any";
            w.list = kind == "list";
            w.flag = static_cast<std::int16_t>(std::stoi(flag.substr(5)));
            w.effects = std::stoi(effects.substr(8));
        } else if (tag == "P") {
            int pid = 0;
            unsigned b228 = 0, b229 = 0;
            std::string f, p;
            ls >> pid >> b228 >> b229 >> f >> p;
            Province pr;
            pr.b228 = b228;
            pr.b229 = b229;
            pr.v[0] = Ids(f);
            pr.v[1] = Ids(p);
            w.prov[pid] = pr;
        } else if (tag == "L") {
            std::string l;
            ls >> l;
            for (const auto& t : Split(l, ',')) w.order.push_back(std::stoi(t));
        } else if (tag == "H") {
            std::string h;
            ls >> h;
            w.hasSecond = true;
            for (const auto& t : Split(h, ',')) w.second[std::stoi(t.substr(0, t.find(':')))] = t.back() == '1';
        } else if (tag == "M") {
            int at = 0;
            ls >> at;
            std::string m;
            while (ls >> m) {
                const auto parts = Split(m.substr(1), '.');
                w.mutations[at].push_back(Mutation{m[0], std::stoi(parts[0]), std::stoi(parts[1]),
                                                   static_cast<std::int16_t>(std::stoi(parts[2]))});
            }
        } else if (tag == "E") {
            expectLog = line.substr(2);
        } else if (tag == "R") {
            ls >> expectAny;
        } else if (tag == "F") {
            expectFinal = line.substr(2);
        } else if (tag == "end") {
            ++cases;
            const Result full = Full(w);
            const Result fast = Indexed(w, false);
            const Result checked = Indexed(w, true);
            const bool ok = full.log == expectLog && full.final == expectFinal && full.any == expectAny &&
                            fast.log == expectLog && fast.final == expectFinal && fast.any == expectAny &&
                            checked.log == expectLog && checked.count.missed == 0;
            if (!ok) {
                ++differences;
                if (differences <= 5)
                    std::printf("corpus case %llu differs:\n  game %s\n  full %s\n  idx  %s\n",
                                static_cast<unsigned long long>(cases), expectLog.c_str(), full.log.c_str(), fast.log.c_str());
            }
            positions += fast.count.positions;
            visited += fast.count.visited;
        }
    }
    std::printf("game corpus: %llu cases, %llu differences; the index visited %llu of %llu positions\n",
                static_cast<unsigned long long>(cases), static_cast<unsigned long long>(differences),
                static_cast<unsigned long long>(visited), static_cast<unsigned long long>(positions));
    assert(cases > 0 && differences == 0);
}

}  // namespace

int main() {
    TestBits();
    TestIndex();
    TestFlagTest();
    TestRefillInPlace();
    TestMissedWriter();
    TestRandom();
    if (const char* corpus = std::getenv("SB_PROVINCE_WALK_CORPUS"); corpus != nullptr && *corpus != '\0') {
        TestCorpus(corpus);
    } else {
        std::printf("game corpus: skipped (SB_PROVINCE_WALK_CORPUS not set)\n");
    }
    std::puts("province_flag_index ok");
    return 0;
}
