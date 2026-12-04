// trigger_switch_cache: the kept objects choose the case the game's walk chooses, case k's object gets cases 0..k in
// order (so an assignment that keeps part of an earlier case behaves as on the game's shared object), the game's
// walk uses its four slots in its order on the shared object, a case's effect runs with the scope and flags, a moved
// array makes the objects stale, and a factory that gives nothing keeps nothing.
#include "../src/modules/trigger_switch_cache_core.hpp"

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using namespace sb::trigger_switch_cache;

namespace {

const Layout kLayout;  // the game's offsets and slots, as symbols.toml pins them
std::vector<std::string>* g_log = nullptr;
int g_deleted = 0;

// A case token: 0x208 bytes, the text from +4 as the game's tokens hold it.
struct Token {
    std::int32_t lexer = 0;
    char text[0x200] = {};
    std::uint8_t pad[4] = {};
};
static_assert(sizeof(Token) == 0x208);

// A trigger with the game's shape: a vtable pointer first; assign (+0x38), validate (+0x68), evaluate (+0x30),
// deleting destructor (slot 0). It answers true when the scope's text equals its assigned text; `sticky` keeps the
// first assigned text in `first` (an assignment that leaves part of an earlier case), and answers by `first` + text.
struct FakeTrigger {
    const void* const* vtable;
    int id;
    std::string text;
    std::string first;
    bool sticky = false;
    bool validated = false;
};

void* Delete(void* self, std::uint32_t flags) {
    assert(flags == 1);
    ++g_deleted;
    delete static_cast<FakeTrigger*>(self);
    return self;
}
bool Assign(void* self, const void* token) {
    auto* t = static_cast<FakeTrigger*>(self);
    const auto* k = static_cast<const Token*>(token);
    t->text = k->text;
    if (t->sticky && t->first.empty()) t->first = k->text;
    t->validated = false;
    g_log->push_back("assign " + std::to_string(t->id) + " " + t->text);
    return true;
}
bool Validate(void* self) {
    auto* t = static_cast<FakeTrigger*>(self);
    t->validated = true;
    g_log->push_back("validate " + std::to_string(t->id));
    return true;
}
bool EvaluateTrigger(void* self, void* scope) {
    auto* t = static_cast<FakeTrigger*>(self);
    assert(t->validated);
    g_log->push_back("evaluate " + std::to_string(t->id) + " " + t->text);
    const std::string want = t->sticky ? t->first + "+" + t->text : t->text;
    return want == *static_cast<const std::string*>(scope);
}

const void* kTriggerVtable[0x70 / 8] = {};

// A case effect: slot +0x78 records its run.
struct FakeEffect {
    const void* const* vtable;
    int id;
};
void Execute(void* self, void* scope, std::int32_t flags) {
    g_log->push_back("execute " + std::to_string(static_cast<FakeEffect*>(self)->id) + " " +
                     *static_cast<const std::string*>(scope) + " " + std::to_string(flags));
}
const void* kEffectVtable[0x80 / 8] = {};

// The switch effect: the shared trigger at +0x38, the case tokens +0x40..+0x48, the case effects at +0x58.
struct Switch {
    std::vector<std::uint8_t> bytes = std::vector<std::uint8_t>(0x70, 0);
    std::vector<Token> cases;
    std::vector<FakeEffect> effects;
    std::vector<void*> effectPtrs;
    FakeTrigger shared{kTriggerVtable, 0};
    void Set() {
        void* t = &shared;
        auto begin = reinterpret_cast<std::uintptr_t>(cases.data());
        auto end = begin + cases.size() * sizeof(Token);
        effectPtrs.clear();
        for (auto& e : effects) effectPtrs.push_back(&e);
        void* fx = effectPtrs.data();
        std::memcpy(bytes.data() + 0x38, &t, 8);
        std::memcpy(bytes.data() + 0x40, &begin, 8);
        std::memcpy(bytes.data() + 0x48, &end, 8);
        std::memcpy(bytes.data() + 0x58, &fx, 8);
    }
    void* get() { return bytes.data(); }
    void Add(const char* text, int id) {
        Token k;
        std::snprintf(k.text, sizeof(k.text), "%s", text);
        cases.push_back(k);
        effects.push_back(FakeEffect{kEffectVtable, id});
    }
};

int g_nextId = 100;
bool g_sticky = false;
void* Make() {
    auto* t = new FakeTrigger{kTriggerVtable, g_nextId++};
    t->sticky = g_sticky;
    return t;
}

}  // namespace

int main() {
    kTriggerVtable[0] = reinterpret_cast<const void*>(&Delete);
    kTriggerVtable[kLayout.assignSlot / 8] = reinterpret_cast<const void*>(&Assign);
    kTriggerVtable[kLayout.validateSlot / 8] = reinterpret_cast<const void*>(&Validate);
    kTriggerVtable[kLayout.evaluateSlot / 8] = reinterpret_cast<const void*>(&EvaluateTrigger);
    kEffectVtable[kLayout.executeSlot / 8] = reinterpret_cast<const void*>(&Execute);
    std::vector<std::string> log;
    g_log = &log;

    Switch sw;
    sw.Add("a", 1);
    sw.Add("b", 2);
    sw.Add("c", 3);
    sw.Set();
    assert(CaseCount(sw.get(), kLayout) == 3);

    // The game's walk: assign, validate, evaluate per case on the shared object, up to the first true.
    std::string scope = "b";
    assert(GameChoice(sw.get(), &scope, kLayout) == 1);
    assert((log == std::vector<std::string>{"assign 0 a", "validate 0", "evaluate 0 a", "assign 0 b", "validate 0",
                                            "evaluate 0 b"}));

    // The kept objects: case k's object got cases 0..k parsed in order.
    Entry e;
    log.clear();
    assert(Build(e, sw.get(), kLayout, Make));
    assert(e.built && !e.failed && e.triggers.size() == 3);
    assert((log == std::vector<std::string>{"assign 100 a", "validate 100", "assign 101 a", "validate 101",
                                            "assign 101 b", "validate 101", "assign 102 a", "validate 102",
                                            "assign 102 b", "validate 102", "assign 102 c", "validate 102"}));
    assert(Current(e, sw.get(), kLayout));

    // The choice from them evaluates only, in order, and equals the game's for every scope.
    for (const char* s : {"a", "b", "c", "x"}) {
        scope = s;
        log.clear();
        const std::int32_t mine = CachedChoice(e, &scope, kLayout);
        for (const std::string& line : log) assert(line.rfind("evaluate ", 0) == 0);
        assert(mine == GameChoice(sw.get(), &scope, kLayout));
    }
    scope = "x";
    assert(CachedChoice(e, &scope, kLayout) == -1);

    // The case's effect runs with the scope and flags.
    log.clear();
    scope = "c";
    RunCase(sw.get(), CachedChoice(e, &scope, kLayout), &scope, 7, kLayout);
    assert(log.back() == "execute 3 c 7");

    // An assignment that keeps part of an earlier case: replaying 0..k gives what the game's object holds at case k
    // in one execution (its first case "a" stays), where a fresh object parsed with case k alone would not.
    {
        Switch st;
        st.Add("a", 1);
        st.Add("b", 2);
        st.Set();
        st.shared.sticky = true;
        g_sticky = true;
        Entry s;
        assert(Build(s, st.get(), kLayout, Make));
        g_sticky = false;
        std::string sc = "a+b";
        assert(GameChoice(st.get(), &sc, kLayout) == 1);
        assert(CachedChoice(s, &sc, kLayout) == 1);
        Release(s);
    }

    // A moved array, another shared object or other effects make the objects stale.
    sw.Add("d", 4);
    sw.Set();  // the vectors may have moved; the end moved for sure
    assert(!Current(e, sw.get(), kLayout));
    const int before = g_deleted;
    assert(Build(e, sw.get(), kLayout, Make));
    assert(g_deleted == before + 3);  // the old objects went through the game's deleting destructor
    assert(e.triggers.size() == 4 && Current(e, sw.get(), kLayout));
    scope = "d";
    assert(CachedChoice(e, &scope, kLayout) == 3 && GameChoice(sw.get(), &scope, kLayout) == 3);

    // No cases: built, nothing kept, no choice.
    {
        Switch none;
        none.Set();
        Entry n;
        assert(Build(n, none.get(), kLayout, Make) && n.built && n.triggers.empty());
        assert(CachedChoice(n, &scope, kLayout) == -1 && GameChoice(none.get(), &scope, kLayout) == -1);
    }

    // A factory that gives nothing: nothing kept, the entry says so (the effect stays the game's).
    {
        int made = 0;
        Entry f;
        const int del = g_deleted;
        assert(!Build(f, sw.get(), kLayout, [&]() -> void* { return made++ < 2 ? Make() : nullptr; }));
        assert(f.built && f.failed && f.triggers.empty() && g_deleted == del + 2);
        assert(Current(f, sw.get(), kLayout));
    }

    Release(e);
    assert(e.triggers.empty());
    std::printf("trigger_switch_cache ok\n");
    return 0;
}
