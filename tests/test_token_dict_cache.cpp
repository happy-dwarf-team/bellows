// token_dict_cache against a ternary search tree in the game's layout and a lookup
// with the game's semantics (0x6E4880/0x6E4800: tolower(key char) vs node char).
// Module source included directly so its internals are visible to the test.
#include "../src/modules/token_dict_cache.cpp"
#include <cassert>
#include <cctype>
#include <cstdio>
#include <deque>
#include <random>
#include <string>

namespace {

struct alignas(8) TNode {
    void* value;
    char ch;
    TNode* lo;
    TNode* hi;
    TNode* eq;
};
static_assert(offsetof(TNode, lo) == 0x10 && offsetof(TNode, eq) == 0x20, "game node layout");

std::deque<TNode> g_nodes;
std::deque<int> g_values;
alignas(8) unsigned char g_dictObj[0x18] = {};
uintptr_t g_vector[3] = {};  // begin, end, capacity of the run-time token vector
unsigned char g_initialisedFlag = 1;  // the static tokens are in the tree
std::vector<void*> g_records;
int g_originalCalls = 0;

TNode*& Root() { return *reinterpret_cast<TNode**>(g_dictObj + kDictRoot); }

void Insert(const std::string& word, void* value) {
    TNode** link = &Root();
    std::size_t i = 0;
    for (;;) {
        const char c = static_cast<char>(std::tolower(static_cast<unsigned char>(word[i])));
        if (*link == nullptr) {
            g_nodes.push_back(TNode{nullptr, c, nullptr, nullptr, nullptr});
            *link = &g_nodes.back();
        }
        TNode* n = *link;
        if (c < n->ch) {
            link = &n->lo;
        } else if (c > n->ch) {
            link = &n->hi;
        } else if (i + 1 < word.size()) {
            ++i;
            link = &n->eq;
        } else {
            n->value = value;
            return;
        }
    }
}

// The game's lookup semantics (tolower on the key, node chars as stored).
void* TreeLookup(const char* key) {
    const TNode* n = Root();
    if (n == nullptr) return nullptr;
    for (;;) {
        const int d = std::tolower(static_cast<signed char>(*key)) - n->ch;
        const TNode* next;
        if (d == 0) {
            ++key;
            if (*key == 0) return n->value;
            next = n->eq;
        } else {
            next = d > 0 ? n->hi : n->lo;
        }
        if (next == nullptr) return nullptr;
        n = next;
    }
}

void* MockOriginal(void* dict, const char* key) {
    assert(dict == g_dictObj);
    ++g_originalCalls;
    return TreeLookup(key);
}

void* AddWord(const std::string& word, bool appendToVector = true) {
    g_values.push_back(static_cast<int>(g_values.size()) + 1);
    Insert(word, &g_values.back());
    if (appendToVector) {
        g_records.push_back(&g_values.back());
        g_vector[0] = reinterpret_cast<uintptr_t>(g_records.data());
        g_vector[1] = g_vector[0] + g_records.size() * sizeof(void*);
    }
    return &g_values.back();
}

// 0x170D410 as the module sees it: the word into the tree, then appended to the run-time vector, in one call.
int MockAdd(const void* word, bool) {
    const auto& s = *static_cast<const std::string*>(word);
    if (TreeLookup(s.c_str()) != nullptr) return 0;  // the game's first step: a word in the tree is not added again
    AddWord(s.c_str());
    return static_cast<int>(g_values.size());
}
int Add(const std::string& word) { return SB_TokenDictAdd(&word, false); }

std::uint64_t Sum(std::uint64_t Cache::*field) {
    std::uint64_t total = 0;
    for (const Cache* c : *g_caches) total += c->*field;
    return total;
}

void* Cached(const std::string& key) { return SB_TokenDictCache(g_dictObj, key.c_str()); }

}  // namespace

int main() {
    g_lookup = &MockOriginal;
    g_dict = g_dictObj;
    g_dynamicBegin = &g_vector[0];
    g_dynamicEnd = &g_vector[1];
    g_initialised = &g_initialisedFlag;
    g_caches = new std::vector<Cache*>();
    g_added = new std::vector<Added>();
    g_add = &MockAdd;
    volatile LONG& ready = sb::g_gameReady;  // set by the anvil-game ready event in the plugin
    ready = 0;

    // Static words (empty word = a node with char 0, as in the game's tree).
    const char* words[] = {"not", "yes", "no", "has_country_flag", "clr_country_flag", "key", "type", "estate", "size",
                           "if", "limit", "and", "or", "a", "ab", "abc", "zz", "y\xE9s"};
    for (const char* w : words) AddWord(w, false);
    AddWord(std::string(1, '\0'), false);

    // Random keys: words, case variants, prefixes, extensions, non-ASCII, empty, long.
    std::mt19937 rng(7);
    std::vector<std::string> keys;
    for (const char* w : words) {
        std::string s = w;
        keys.push_back(s);
        std::string upper = s;
        for (auto& ch : upper) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
        keys.push_back(upper);
        if (s.size() > 1) keys.push_back(s.substr(0, s.size() - 1));
        keys.push_back(s + "x");
    }
    keys.push_back("");
    keys.push_back("Y\xC9S");  // non-ASCII: the cache keeps 0xC9 and 0xE9 apart
    keys.push_back(std::string(300, 'a'));
    keys.push_back(std::string(255, 'b'));
    keys.push_back("batch");

    // Verify mode over many random calls: every cache answer compared with the tree.
    g_verifyOnly = true;
    for (int i = 0; i < 20000; ++i) {
        const std::string& k = keys[rng() % keys.size()];
        assert(Cached(k) == TreeLookup(k.c_str()));
    }
    assert(Sum(&Cache::mismatches) == 0);
    assert(Sum(&Cache::hits) > 15000);
    assert(Sum(&Cache::skips) > 0);  // the 300-byte key

    // A cached miss is refreshed after its word is added (0x170D410, the only way a word is added at run time).
    g_verifyOnly = false;
    assert(Cached("batch") == nullptr);
    Add("batch");
    void* batch = TreeLookup("batch");
    assert(Cached("batch") == batch && Cached("BATCH") == batch);
    // A cached hit stays valid while words are added.
    void* yes = TreeLookup("yes");
    Add("spawn_rebels");
    assert(Cached("Yes") == yes);
    // Before the ready marker nothing is logged (start-up time): a miss is kept by the run-time token count alone.
    assert(g_added->empty() && g_loggedCount == 0);
    assert(Cached("before_ready") == nullptr);
    int callsBeforeReady = g_originalCalls;
    assert(Cached("before_ready") == nullptr && g_originalCalls == callsBeforeReady);  // same count: kept
    Add("unrelated");
    assert(Cached("before_ready") == nullptr && g_originalCalls == callsBeforeReady + 1);  // count grew: asked again
    assert(g_added->empty());

    // Race window (word in the tree, vector not yet appended): only verify mode can see it.
    assert(Cached("as_if_faction") == nullptr);
    void* late = AddWord("as_if_faction", false);
    g_verifyOnly = true;
    const std::uint64_t before = Sum(&Cache::mismatches);
    assert(Cached("as_if_faction") == late);  // verify returns the original's answer
    assert(Sum(&Cache::mismatches) == before + 1);
    g_verifyOnly = false;

    // Tree rebuilt (new root, run-time tokens reset): the cache is flushed.
    const std::uint64_t flushesBefore = Sum(&Cache::flushes);
    Root() = nullptr;
    g_records.clear();
    g_vector[0] = g_vector[1] = 0;
    void* fresh = AddWord("yes", false);
    assert(Cached("yes") == fresh);
    assert(Sum(&Cache::flushes) == flushesBefore + 1);

    // On mode: a corrupted cache entry is caught by the sampled check and disables the module.
    for (Cache* c : *g_caches) {
        for (auto& s : c->slots) {
            if (s.hash != 0 && s.value == fresh) s.value = &g_values.front();
        }
        c->requests = 0;  // next call is sampled
    }
    assert(Cached("yes") == fresh);
    assert(g_disabled == 1);
    const int callsBefore = g_originalCalls;
    assert(Cached("yes") == fresh && g_originalCalls == callsBefore + 1);  // disabled: original only

    // After the ready marker the cache keeps answering (save reads use the same tokenizer).
    g_disabled = 0;
    ready = 1;
    const std::uint64_t hitsBefore = Sum(&Cache::hits);
    assert(Cached("no") == TreeLookup("no") && Cached("no") == TreeLookup("no"));
    assert(g_disabled == 0 && Sum(&Cache::hits) > hitsBefore);

    // A cached miss is kept while the words added since are not its key: no tree lookup.
    assert(Cached("ghost") == nullptr && Cached("phantom") == nullptr);
    Add("other_word");
    Add("ghostly");
    Add("ghos");
    int calls = g_originalCalls;
    const std::uint64_t keptBefore = Sum(&Cache::kept);
    assert(Cached("ghost") == nullptr && Cached("GHOST") == nullptr);
    assert(g_originalCalls == calls && Sum(&Cache::kept) == keptBefore + 1);
    // The key itself added (another case): the tree is asked and answers.
    Add("PHANTOM");
    void* phantom = TreeLookup("phantom");
    assert(phantom != nullptr && Cached("Phantom") == phantom && g_originalCalls == calls + 1);
    // A word with a byte >= 0x80 may be any key: the tree is asked.
    Add("ghost\xE9");
    calls = g_originalCalls;
    assert(Cached("ghost") == nullptr && g_originalCalls == calls + 1);
    // A call in flight (word in the tree, not logged yet): the tree is asked.
    Add("x1");
    InterlockedIncrement(&g_addsInFlight);
    calls = g_originalCalls;
    assert(Cached("ghost") == nullptr && g_originalCalls == calls + 1);
    InterlockedDecrement(&g_addsInFlight);
    // A miss looked up while a call was in flight has no mark: the next lookup asks the tree again.
    calls = g_originalCalls;
    assert(Cached("ghost") == nullptr && g_originalCalls == calls + 1);
    // A run-time token count read across a reallocation (old begin, new end: a count too high) plays no part in
    // a miss: the key added while the real count grows to that value is found.
    const uintptr_t realEnd = g_vector[1];
    const std::uint32_t torn = DynamicCount() + 3;
    g_vector[1] = g_vector[0] + torn * sizeof(void*);
    assert(Cached("torn_key") == nullptr);
    g_vector[1] = realEnd;
    Add("t1");
    Add("torn_key");
    Add("t2");
    assert(DynamicCount() == torn);
    void* tornValue = TreeLookup("torn_key");
    calls = g_originalCalls;
    assert(tornValue != nullptr && Cached("torn_key") == tornValue && g_originalCalls == calls + 1);
    // ... and a miss is kept again after a logged add.
    Add("x2");
    calls = g_originalCalls;
    assert(Cached("ghost") == nullptr && g_originalCalls == calls);
    // Verify mode compares a kept miss with the tree too.
    Add("x3");
    g_verifyOnly = true;
    const std::uint64_t mismatchesBefore = Sum(&Cache::mismatches);
    assert(Cached("ghost") == nullptr);
    assert(Sum(&Cache::mismatches) == mismatchesBefore);
    g_verifyOnly = false;

    // Random adds and lookups, each answer compared with the tree.
    std::vector<std::string> pool;
    for (int i = 0; i < 400; ++i) pool.push_back("w" + std::to_string(i));
    for (int i = 0; i < 40000; ++i) {
        const std::string& k = pool[rng() % pool.size()];
        if (rng() % 16 == 0) {
            Add(k);
        } else {
            std::string q = k;
            if (rng() % 2) q[0] = 'W';
            assert(Cached(q) == TreeLookup(q.c_str()));
        }
    }
    assert(Sum(&Cache::kept) > keptBefore + 1000);

    // Threads: each gets its own cache.
    ready = 0;
    g_disabled = 0;
    std::size_t cachesBefore = g_caches->size();
    HANDLE thread = CreateThread(nullptr, 0, [](void*) -> DWORD {
        for (int i = 0; i < 1000; ++i) assert(SB_TokenDictCache(g_dictObj, "estate") == TreeLookup("estate"));
        return 0;
    }, nullptr, 0, nullptr);
    WaitForSingleObject(thread, INFINITE);
    CloseHandle(thread);
    assert(g_caches->size() == cachesBefore + 1);

    // The token teardown (0x170D910): the caches start again, the module stays on.
    g_disabled = 0;
    static int destroyed = 0;
    // A teardown that leaves the tree as it was: the new generation alone empties the cache.
    g_destroy = [] { ++destroyed; };
    void* no = TreeLookup("no");
    assert(Cached("no") == no);
    std::uint64_t flushes = Sum(&Cache::flushes);
    SB_TokenDictDestroy();
    calls = g_originalCalls;
    assert(destroyed == 1 && g_generation == 1 && g_teardownsInFlight == 0 && g_disabled == 0);
    assert(Cached("no") == no && g_originalCalls == calls + 1 && Sum(&Cache::flushes) == flushes + 1);
    assert(Cached("no") == no && g_originalCalls == calls + 1);  // cached again
    // The game's teardown: tokens deleted, tree emptied, flag cleared. A call during it goes to the tree and stores
    // nothing.
    static void* duringTeardown = nullptr;
    g_destroy = [] {
        ++destroyed;
        duringTeardown = SB_TokenDictCache(g_dictObj, "no");
        Root() = nullptr;
        g_records.clear();
        g_vector[0] = g_vector[1] = 0;
        g_initialisedFlag = 0;
    };
    const std::uint64_t skips = Sum(&Cache::skips);
    SB_TokenDictDestroy();
    assert(destroyed == 2 && g_generation == 2 && g_teardownsInFlight == 0 && g_disabled == 0);
    assert(duringTeardown == no && Sum(&Cache::skips) == skips + 1);
    // The next lexer inserts the static tokens again outside 0x170D410 and sets the flag after them. A miss looked
    // up before the flag is set has no mark (no word of that insertion is logged): it is asked again.
    AddWord("a", false);  // the tree's root from now on
    calls = g_originalCalls;
    assert(Cached("no") == nullptr && g_originalCalls == calls + 1);
    void* noAgain = AddWord("no", false);
    g_initialisedFlag = 1;
    assert(Cached("no") == noAgain && g_originalCalls == calls + 2);
    // From then on (after the ready marker) misses are kept again across logged adds.
    ready = 1;
    assert(Cached("ghost") == nullptr);
    Add("after_teardown");
    calls = g_originalCalls;
    assert(Cached("ghost") == nullptr && Cached("no") == noAgain && g_originalCalls == calls);
    assert(Cached("after_teardown") == TreeLookup("after_teardown"));

    std::printf("token dict cache ok: %zu caches, %llu hits, %llu misses, %llu misses kept, %zu words logged\n",
                g_caches->size(), static_cast<unsigned long long>(Sum(&Cache::hits)),
                static_cast<unsigned long long>(Sum(&Cache::misses)), static_cast<unsigned long long>(Sum(&Cache::kept)),
                g_added->size());
    return 0;
}
