// rebel_pick_memo: the rebel tree walk, the loop body proof, the witness and the memo (rebel_pick_memo_core.hpp) on
// objects laid out as the game lays them out (offsets of Layout's defaults), with stand-in vtables.
#include "modules/rebel_pick_memo_core.hpp"

#include <cassert>
#include <cstdio>
#include <cstring>
#include <deque>
#include <string>
#include <vector>

namespace rp = sb::rebel_pick;

namespace {

const rp::Layout L;

// Distinct stand-in function addresses.
enum : std::uintptr_t {
    kAnd = 0x1000, kOr, kNot, kVar, kVarEq, kMod, kOwner, kOtherLeaf,
    kBlock = 0x2000, kIf, kAdd, kRemove, kExport, kSet, kChange, kSub, kMul, kDiv, kLoop, kUnknown,
};

rp::Functions Funcs() {
    rp::Functions f;
    f.andTest = kAnd;
    f.orTest = kOr;
    f.notTest = kNot;
    f.variableTest = kVar;
    f.variableEqualTest = kVarEq;
    f.modifierTest = kMod;
    f.blockExecute = kBlock;
    f.ifExecute = kIf;
    f.addModifier = kAdd;
    f.removeModifier = kRemove;
    f.exportVariable = kExport;
    f.variableWrite[0] = kSet;
    f.variableWrite[1] = kChange;
    f.variableWrite[2] = kSub;
    f.variableWrite[3] = kMul;
    f.variableWrite[4] = kDiv;
    f.loops[0] = kLoop;
    f.audited = {kOwner};  // kOtherLeaf stays off the list
    return f;
}

// Objects and vtables that live as long as the test.
std::deque<std::vector<unsigned char>> g_objects;
std::deque<std::vector<std::uintptr_t>> g_vtables;
std::deque<std::vector<void*>> g_arrays;

template <class T>
void Put(void* base, std::size_t offset, T value) {
    std::memcpy(static_cast<unsigned char*>(base) + offset, &value, sizeof value);
}

void* Object(std::uintptr_t fn, std::size_t slot, std::size_t size = 0x200) {
    auto& vt = g_vtables.emplace_back(0x20, 0);
    vt[slot / sizeof(std::uintptr_t)] = fn;
    auto& o = g_objects.emplace_back(size, 0);
    Put(o.data(), 0, vt.data());
    return o.data();
}

void PutString(void* base, std::size_t offset, const std::string& s) {
    assert(s.size() < 16);
    auto* field = static_cast<unsigned char*>(base) + offset;
    std::memset(field, 0, 0x20);
    std::memcpy(field, s.data(), s.size());
    Put<std::size_t>(field, 0x10, s.size());
    Put<std::size_t>(field, 0x18, 15);
}

// A trigger: no scope bits, the empty tag, no saved target.
void* Trigger(std::uintptr_t eval, std::vector<void*> children = {}) {
    void* t = Object(eval, L.evaluateSlot);
    const unsigned char tag[8] = {'-', '-', '-', 0, 0, 0, 0, 0};
    std::memcpy(static_cast<unsigned char*>(t) + L.tag, tag, sizeof tag);
    Put<std::int16_t>(t, L.savedTarget, -1);
    auto& arr = g_arrays.emplace_back(std::move(children));
    Put(t, L.children, arr.data());
    Put<std::int32_t>(t, L.childCount, static_cast<std::int32_t>(arr.size()));
    return t;
}

void* VarTest(const std::string& key, const std::string& key2 = {}) {
    void* t = Trigger(kVar);
    PutString(t, L.varKey, key);
    PutString(t, L.varKey2, key2);
    Put<std::size_t>(t, L.varKey2Size, key2.size());
    return t;
}

void* ModTest(const void* modifier) {
    void* t = Trigger(kMod);
    Put(t, L.modModifier, modifier);
    return t;
}

// A rebel type database of types, each with modifier blocks of trigger lists.
void* Types(const std::vector<std::vector<std::vector<void*>>>& types) {
    auto& list = g_arrays.emplace_back();
    for (const auto& blocks : types) {
        auto& b = g_objects.emplace_back(L.modStride * blocks.size() + 8, 0);
        for (std::size_t i = 0; i < blocks.size(); ++i) {
            auto& arr = g_arrays.emplace_back(blocks[i]);
            Put(b.data() + i * L.modStride, L.modTriggers, arr.data());
            Put<std::int32_t>(b.data() + i * L.modStride, L.modTriggerCount, static_cast<std::int32_t>(arr.size()));
        }
        auto& type = g_objects.emplace_back(0x100, 0);
        Put(type.data(), L.modsBegin, b.data());
        Put(type.data(), L.modsEnd, b.data() + L.modStride * blocks.size());
        list.push_back(type.data());
    }
    auto& db = g_objects.emplace_back(0x40, 0);
    Put(db.data(), L.typesBegin, list.data());
    Put(db.data(), L.typesEnd, list.data() + list.size());
    return db.data();
}

void* Effect(std::uintptr_t execute, std::vector<void*> children = {}) {
    void* e = Object(execute, L.executeSlot);
    auto& arr = g_arrays.emplace_back(std::move(children));
    Put(e, L.effChildren, arr.data());
    Put(e, L.effChildrenEnd, arr.data() + arr.size());
    return e;
}

// An if effect: its children, an else_if (or none) and the else block the game embeds at +ifElse.
void* If(std::vector<void*> children, std::vector<void*> elseChildren = {}, void* elseIf = nullptr) {
    void* e = Effect(kIf, std::move(children));
    auto* inner = static_cast<unsigned char*>(e) + L.ifElse;
    auto& vt = g_vtables.emplace_back(0x20, 0);
    vt[L.executeSlot / sizeof(std::uintptr_t)] = kBlock;
    Put(inner, 0, vt.data());
    auto& arr = g_arrays.emplace_back(std::move(elseChildren));
    Put(inner, L.effChildren, arr.data());
    Put(inner, L.effChildrenEnd, arr.data() + arr.size());
    Put(e, L.ifElseIf, elseIf);
    return e;
}

void* Write(std::uintptr_t execute, const std::string& key) {
    void* e = Effect(execute);
    PutString(e, execute == kExport ? L.exportKey : L.writeKey, key);
    return e;
}

void* AddMod(const void* modifier, bool remove = false) {
    void* e = Effect(remove ? kRemove : kAdd);
    Put(e, remove ? L.removeModifier : L.addModifier, modifier);
    return e;
}

}  // namespace

int main() {
    const rp::Functions F = Funcs();
    static int m1, m2, m3;  // stand-in modifiers

    // The trees: what is read on the province, and what elsewhere.
    void* scoped = VarTest("bbb");
    Put<std::uint32_t>(scoped, L.scopeBits, 1u << 2);  // PREV
    void* tagged = ModTest(&m2);
    const unsigned char fra[8] = {'F', 'R', 'A', 0, 0, 0, 0, 0};
    std::memcpy(static_cast<unsigned char*>(tagged) + L.tag, fra, sizeof fra);
    void* db = Types({
        {{Trigger(kAnd, {VarTest("aso"), Trigger(kNot, {ModTest(&m1)})})}, {VarTest("aso", "ast")}},
        {{scoped, tagged}, {Trigger(kOwner, {VarTest("ccc"), ModTest(&m3)}), Trigger(kOtherLeaf)}},
    });
    rp::Trees trees;
    rp::TreeWalk(L, F, trees).Run(db);
    assert(trees.ok && trees.types == 2);
    assert((trees.witnessVarNames == std::vector<std::string>{"aso", "ast"}));
    assert(trees.witnessMods.size() == 1 && rp::Field<const void*>(trees.witnessMods[0], L.modModifier) == &m1);
    assert(trees.varsElsewhere.size() == 2 && trees.varsElsewhere.contains("bbb") && trees.varsElsewhere.contains("ccc"));
    assert(trees.modsElsewhere.size() == 2 && trees.modsElsewhere.contains(&m2) && trees.modsElsewhere.contains(&m3));
    // Fail closed: a kind off the audited list leaves the trees unaudited.
    assert(trees.otherTests.size() == 1 && trees.otherTests.at(kOwner) == 1);
    assert(trees.unaudited.size() == 1 && trees.unaudited.at(kOtherLeaf) == 1 && !trees.audited);
    {
        void* body = Effect(kLoop, {Write(kSet, "aso"), AddMod(&m1)});
        const rp::Verdict on = rp::BodyProof(L, F, trees).Run(body);
        assert(!on.proven && on.refusal == rp::Refusal::Unaudited);
        const rp::Verdict verify = rp::BodyProof(L, F, trees, false).Run(body);
        assert(verify.proven && verify.refusal == rp::Refusal::None);
    }
    // With both kinds audited the same trees are audited, and the rest of the test uses them.
    rp::Functions all = F;
    all.audited = {kOwner, kOtherLeaf};
    rp::TreeWalk(L, all, trees).Run(db);
    assert(trees.ok && trees.audited && trees.unaudited.empty() && trees.otherTests.size() == 2);

    // A saved event target sends a test elsewhere; more witness entries than the memo keeps leave no trees.
    {
        void* saved = VarTest("ddd");
        Put<std::int16_t>(saved, L.savedTarget, 3);
        rp::Trees t;
        rp::TreeWalk(L, all, t).Run(Types({{{saved}}}));
        assert(t.ok && t.varsElsewhere.contains("ddd") && t.witnessVars.empty());
        std::vector<void*> many;
        for (std::size_t i = 0; i <= rp::kMaxWitnessVars; ++i) many.push_back(VarTest("v" + std::to_string(i)));
        rp::TreeWalk(L, all, t).Run(Types({{many}}));
        assert(!t.ok && !t.audited);
        const rp::Verdict v = rp::BodyProof(L, all, t).Run(Effect(kLoop));
        assert(!v.proven && v.refusal == rp::Refusal::NoTrees);
    }

    // The bodies.
    {
        void* iff = If({Write(kSet, "aso"), AddMod(&m1)}, {Write(kChange, "xyz"), AddMod(&m1, true)},
                       If({Write(kExport, "atd")}));
        void* loop = Effect(kLoop, {iff, Effect(kBlock, {Write(kMul, "ast"), Effect(kLoop, {Write(kDiv, "q")})})});
        const rp::Verdict v = rp::BodyProof(L, all, trees).Run(loop);
        assert(v.proven && v.refusal == rp::Refusal::None && v.adds == 2);
    }
    {
        const rp::Verdict v = rp::BodyProof(L, F, trees).Run(Effect(kLoop, {Write(kSub, "bbb")}));
        assert(!v.proven && v.refusal == rp::Refusal::WritesElsewhere);
    }
    {
        const rp::Verdict v = rp::BodyProof(L, F, trees).Run(Effect(kLoop, {If({}, {AddMod(&m3)})}));
        assert(!v.proven && v.refusal == rp::Refusal::ModifierElsewhere);
    }
    {
        const rp::Verdict v = rp::BodyProof(L, F, trees).Run(Effect(kLoop, {Write(kSet, "aso"), Effect(kUnknown)}));
        assert(!v.proven && v.refusal == rp::Refusal::UnknownEffect && v.refusedExecute == kUnknown);
    }
    {
        rp::Trees none;
        const rp::Verdict v = rp::BodyProof(L, F, none).Run(Effect(kLoop));
        assert(!v.proven && v.refusal == rp::Refusal::NoTrees);
    }

    // The witness: the variables (present, value) and the modifiers of one province.
    int province = 0;
    std::int32_t aso = 5;
    bool hasAst = false, holdsM1 = true;
    auto readVar = [&](void* p, const void* field, std::int32_t* value) {
        assert(p == &province);
        const std::string name = rp::StringAt(field);
        if (name == "aso") {
            *value = aso;
            return true;
        }
        if (name == "ast" && hasAst) {
            *value = 7;
            return true;
        }
        return false;
    };
    auto testMod = [&](const void* trigger, void*) {
        return rp::Field<const void*>(trigger, L.modModifier) == &m1 && holdsM1;
    };
    rp::Witness a, b;
    rp::TakeWitness(trees, &province, readVar, testMod, a);
    assert(a.present == 1 && a.values[0] == 5 && a.mods == 1);
    rp::TakeWitness(trees, &province, readVar, testMod, b);
    assert(a == b);
    aso = 6;
    rp::TakeWitness(trees, &province, readVar, testMod, b);
    assert(!(a == b));
    aso = 5;
    hasAst = true;
    rp::TakeWitness(trees, &province, readVar, testMod, b);
    assert(!(a == b) && b.present == 3);
    hasAst = false;
    holdsM1 = false;
    rp::TakeWitness(trees, &province, readVar, testMod, b);
    assert(!(a == b) && b.mods == 0);

    // Spans: a new one at each entry and exit; the memo answers only in the span it was taken in.
    rp::Spans spans;
    assert(!spans.Inside());
    spans.Enter(true);
    assert(spans.Inside() && spans.Proven());
    const auto s1 = spans.Span();
    rp::Memo memo;
    int type1 = 0, type2 = 0, other = 0;
    memo.Store(&province, s1, &type1, a);
    assert(memo.Find(&province, s1) != nullptr && memo.Find(&province, s1)->type == &type1);
    assert(memo.Find(&other, s1) == nullptr);
    spans.Enter(false);
    assert(spans.Inside() && !spans.Proven() && spans.Span() != s1);
    assert(memo.Find(&province, spans.Span()) == nullptr);
    spans.Leave();
    assert(spans.Proven() && spans.Span() != s1);
    assert(memo.Find(&province, spans.Span()) == nullptr);
    memo.Store(&province, spans.Span(), &type2, a);
    assert(memo.Find(&province, spans.Span())->type == &type2);
    spans.Leave();
    assert(!spans.Inside());
    assert(memo.Find(&province, 0) == nullptr);

    // A loop left by an exception still closes its span; a session change closes every span and every answer.
    try {
        const rp::SpanGuard outer(spans, true);
        const rp::SpanGuard inner(spans, true);
        throw 1;
    } catch (int) {
    }
    assert(!spans.Inside());
    spans.Enter(true);
    spans.Enter(true);
    memo.Store(&province, spans.Span(), &type1, a);
    const auto before = spans.Span();
    spans.Reset();
    assert(!spans.Inside() && spans.Span() != before && memo.Find(&province, spans.Span()) == nullptr);

    std::printf("rebel_pick_memo: trees, bodies, witness and memo ok\n");
    return 0;
}
