// knowledge_index (prototype, off by default): the four per-pair bits of a country's daily knowledge refresh
// from indexes, and the pair's body skipped where all of its branches are shut.
//
// The refresh 0x93FE30 of a country S runs a block for every other living country C (the list at root +
// 0x1D08). The block's body (0x94152D..0x941DC7) tests C against about twenty lists and fields of S, C and the
// relation row S->C; then a walk over every province C owns (0x941DC7..0x941FD7) sets four bits of the row's
// +0x45: some province of C has a culture of S's primary culture's group (0x10), a core of S (0x08), a claim
// of S (0x04), or passes the colony-claim test (0x40: C's top overlord is not S, the province is far from
// C's capital unless C's tag is of kind 1, far from S's capital, and either S holds the papal grant of its
// colonial region or a neighbour belongs to S or to a subject of S). A refresh walks every owned province of
// the map, for every country, so a month's refreshes walk it a few hundred times.
//
// The module gives the bits from:
// - core and claim: S's own lists of the provinces it has a core and a claim on (+0x1378, +0x1390), which the
//   game appends to with every add and rebuilds from the provinces after a tag switch (0x2CE550). The lists
//   can hold a province the province itself does not confirm (the add_claim command appends before 0xA069C0,
//   which returns early on a cored province, and the lists are saved apart from the provinces), so each entry
//   is checked against the province's cores (+0x490..+0x498) or claims (+0x4C0) as the walk reads them; the
//   owner of each confirmed province gets the bit. Each index rebuild also counts, per country index, the owned
//   provinces that hold it; a refresh whose lists confirm fewer is the game's (a list that misses one).
// - culture group: the provinces of each culture group, rebuilt each day, after a culture change (0xA15C60,
//   the only setter outside construction and the save reader), after an owner change, after a save is read
//   (0x74B8A0) and around the game data setup (0x81AB20, which refreshes every country before the first
//   frame); the owner of each province of S's group gets the bit. The same rebuild checks that every owner
//   of a province is on the living-country list the subjects are taken from; a day where one is not leaves
//   its refreshes' bits to the game.
// - colony claim: the provinces that list a province of S or of a country whose overlord is S among their
//   neighbours (a superset of where 0xA1D330 can be true), from a reverse neighbour index built in each
//   session; for each, the module runs the game's own tests (0x3D7C00, 0x9FABE0, 0xA1D330) for its owner.
//   A refresh where S holds any papal colonial grant is the game's.
// "The owner of a province" stands for "a country whose list of owned provinces holds it": the check below
// compares them for every pair.
//
// A refresh is the game's while a save loads or the game data is set up, while a province changes owner or
// culture or a tag switch runs (they call the refresh themselves), when S has no capital or culture or has
// the country index 0 (0xA1D330 compares owner indexes without the tag's set byte, so an unowned province
// counts as such an S's), and for a refresh inside a refresh. A pair is the game's when C has no capital and
// its tag is not of kind 1. An allocation that fails leaves the rest of the refresh to the game.
//
// The pair's body: knowledge_index_core.hpp's BodyIsTrivial reads what each of the body's branches tests;
// when every one is shut, the body only zeroes the row's +0x1C and clears bits 5 and 7 of +0x45 (the truce
// update finds nothing to do), and the module does that and goes on with the walk.
//
// The loop: in "on" one site at the loop's head (0x941480) runs the elements in a row: a C the head's filter
// skips gets only what 0x94205A does for it (0x35A470 and the bit of S + 0x1B50), and a pair with a trivial
// body and known bits gets the body, the write of +0x45 and the call of 0x38B340 that 0x941FD7 makes when
// the claim bit changes, then the same. At the first element that is neither, the site stores the element
// in rsi and the loop's slot (rsp + 0x60) and the game runs it from the head, with the pair and walk sites
// as above; after the last, the site leaves at 0x9420B1 (r12 = 0, as 0x9420AE).
//
// "verify" lets the game run every element, body and walk and compares: whether the head's filter sent the
// element to a pair body as the module's filter would; when the game is done with an element, what the loop
// site would have left (the row's +0x1C, +0x1D and +0x45, the call of 0x38B340 and its arguments, and the
// friend bitset's word changed in C's bit only); after each walk, the row's four bits with the
// module's; at each trivial body's end, the row with the module's, C's row toward S, and every 8th time S
// and C whole. "on" does that for every 256th refresh and leaves the bits (or the bodies, or the loop) to
// the game for good after a difference. A background thread writes the counters every 5 s to knowledge_index.tsv in the
// data directory.
#include "modules.hpp"
#include "knowledge_index_core.hpp"
#include "../file_write.hpp"

#include <memory>
#include <sstream>
#include <string>
#include <vector>

extern "C" {
// requests = refreshes, hits = pairs whose walk the module answered, misses = pairs walked by the game in a
// refresh the module answered, skips = refreshes left to the game, verifications = pairs checked,
// mismatches = checked pairs with a difference (bits or body), duplicateKeys = bodies skipped,
// cacheDisabled = 1 after a difference in "on", mode = 1 on / 2 verify.
__declspec(dllexport) sb::Stats EU4SB_KnowledgeIndexStats = SB_STATS_INIT;
}

namespace {

namespace ki = sb::knowledge_index;
using ki::Load;

using TopOverlordFn = sym::Types::knowledge_top_overlord::Pointer;
using OverseasFn = sym::Types::knowledge_overseas::Pointer;
using AdjacentFn = sym::Types::knowledge_adjacent::Pointer;
using PapacyDataFn = sym::Types::knowledge_papacy_data::Pointer;

anvil::FunctionHook<void(void*, const char*)> g_refreshHook;
anvil::FunctionHook<void(void*, const void*, bool, bool)> g_cultureHook;
anvil::FunctionHook<void(void*, const void*)> g_ownerHook;
anvil::FunctionHook<void(void*, void*, void*)> g_tagsHook;
anvil::FunctionHook<bool(void*, void*)> g_loadHook;
anvil::FunctionHook<void(void*)> g_initHook;
anvil::FunctionHook<void(void*, std::uint64_t, unsigned char)> g_opinionHook;
anvil::Change g_pairSite, g_walkSite, g_doneSite, g_loopSite;
void (*g_refresh)(void*, const char*) = nullptr;
void (*g_setCulture)(void*, const void*, bool, bool) = nullptr;
void (*g_setOwner)(void*, const void*) = nullptr;
void (*g_changeTags)(void*, void*, void*) = nullptr;
bool (*g_loadState)(void*, void*) = nullptr;
void (*g_initGame)(void*) = nullptr;
TopOverlordFn g_topOverlord = nullptr;
OverseasFn g_overseas = nullptr;
AdjacentFn g_adjacent = nullptr;
PapacyDataFn g_papacyData = nullptr;
std::uintptr_t g_walkStart = 0, g_walkEnd = 0, g_pairsDone = 0;
using FriendFn = bool (*)(void*, void*, std::uint64_t, void*);
using OpinionFn = void (*)(void*, std::uint64_t, unsigned char);
FriendFn g_friend = nullptr;
OpinionFn g_opinion = nullptr;
const int* g_rebelIndex = nullptr;
const int* g_pirateIndex = nullptr;
const int* g_nativesIndex = nullptr;
const unsigned char* const* g_opinionDb = nullptr;
constexpr std::size_t kLoopSlot = 0x60;  // rsp + 0x60: the loop's element, reloaded after each pair's walk

const unsigned char* const* g_root = nullptr;       // the game root
const unsigned char* const* g_countryDb = nullptr;  // the country database
const unsigned char* const* g_map = nullptr;        // the map

// Offsets, from symbols.toml.
struct Offsets {
    std::size_t religion, papacy, activeList, activeCount, rows, rowsEnd, capital, rowFlags, atWar, warSet;
    std::size_t subsidyList, subsidyCount, list1590, list1590Count, allyList, allyCount, list17a0, list17a0Count;
    std::size_t list1668, list1668Count, coalitionTarget, marriageList, marriageCount, league, leagueSlot;
    std::size_t set1720, set1738, rowBits, owned, ownedCount, provinceSize, provinces, primaryCulture;
    std::size_t cultureGroup, provinceCulture, coresBegin, coresEnd, tag, claims, colonialRegion, grants;
    std::size_t countryCount, staticData, adjacencyBegin, adjacencyEnd, owner, countryList, overlord;
    std::size_t mapProvinces, coreList, claimList, listNext, provincePtrsBegin, provincePtrsEnd, loader, today;
    std::size_t start, rowSelf, rowOther, opinionList, friendBits;
} o{};

// The pinned functions' own offsets (their bytes are in symbols.toml).
constexpr std::size_t kSetData = 8, kSetCount = 0x14;                // 0x28D950
constexpr std::size_t kCoalitionSize = 0x1920;                        // 0x2C6370: the target's +0x1920 > 0
constexpr std::size_t kParent1a0 = 0x1A0, kParent1b8 = 0x1B8, kParent128 = 0x128, kParentCount = 0xC;
constexpr std::size_t kRegionIndex1 = 0x10, kRegionIndex2 = 0x10;  // 0x941F66: region + 0x10 -> + 0x10
constexpr std::size_t kLinkSize = 0x24;                               // 0xA1D330's links
constexpr std::size_t kCountrySize = 0x9B78;  // a country object, for the whole-object check
constexpr LONG64 kCheckEvery = 256;
constexpr LONG64 kWholeEvery = 8;
constexpr DWORD kWriteEveryMs = 5000;

bool g_verifyOnly = false;
volatile LONG g_bitsOff = 0;    // after a difference of the bits, in "on"
volatile LONG g_bodyOff = 0;    // after a difference of a body, in "on"
volatile LONG g_loopOff = 0;    // after a difference of the loop's filter, in "on"
volatile LONG g_session = 1;    // session events
volatile LONG g_mutating = 0;   // threads inside an owner or culture change, a tag switch, a load or the setup
volatile LONG g_cultureDirty = 1;  // the culture groups and the owner check are to be rebuilt
std::wstring* g_dir = nullptr;

// Counters.
volatile LONG64 g_calls = 0, g_callsIndex = 0, g_callsBody = 0, g_checkedCalls = 0;
volatile LONG64 g_nativeLoading = 0, g_nativeMutating = 0, g_nativeNested = 0, g_nativeGrant = 0,
                g_nativeMissing = 0, g_nativeIndex = 0, g_nativeOff = 0, g_nativeOwners = 0, g_nativeZero = 0,
                g_nativeAlloc = 0;
volatile LONG64 g_loadCalls = 0, g_initCalls = 0, g_listUnconfirmed = 0, g_nativeLists = 0;
volatile LONG64 g_loopRuns = 0, g_loopPairs = 0, g_loopFiltered = 0, g_loopHanded = 0, g_loopOpinion = 0,
                g_loopChecks = 0, g_diffFilter = 0, g_loopCompared = 0, g_diffLoop = 0;
volatile LONG64 g_pairs = 0, g_pairsNative = 0, g_diffCulture = 0, g_diffCore = 0, g_diffClaim = 0,
                g_diffColony = 0;
volatile LONG64 g_bodyTrivial = 0, g_bodyChecks = 0, g_bodyWhole = 0, g_bodyDiffs = 0;
volatile LONG64 g_ownerCalls = 0, g_cultureCalls = 0, g_tagCalls = 0;
volatile LONG64 g_candidates = 0, g_evaluations = 0, g_rebuildDays = 0, g_rebuildSessions = 0;
volatile LONG64 g_ticksRefresh = 0, g_ticksRefreshNative = 0, g_ticksBits = 0, g_ticksBuild = 0;
volatile LONG g_logged = 0;
constexpr LONG kMaxLogs = 40;

// The shared index: the culture groups and the reverse neighbours.
SRWLOCK g_lock = SRWLOCK_INIT;
struct Index {
    LONG session = 0;
    std::int32_t day = INT32_MIN;
    std::size_t provinces = 0;
    const void* base = nullptr;   // the province array the reverse index was built from
    const void* probe = nullptr;  // province 1's static data then
    bool reverseOk = false;
    bool groupsOk = false;
    bool ownersOk = false;  // every province owner is on the living-country list
    bool talliesOk = false;
    ki::Tally cores, claims;  // per country index, the provinces holding it
    ki::Groups groups;
    ki::Reverse reverse;
};
Index* g_index = nullptr;

// One refresh in progress on this thread.
struct Call {
    unsigned char* s = nullptr;
    const unsigned char* root = nullptr;
    int sIndex = -1;
    std::uint64_t sTag = 0;
    bool bits = false;   // the module answers the walks
    bool body = false;   // the module may skip bodies
    bool check = false;  // the game runs everything; the module compares
    bool built = false;
    std::size_t countries = 0;
    // The previous pair's prediction, compared at the next pair or at the end.
    unsigned char* pendingRow = nullptr;
    std::uint8_t pendingBits = 0;
    int pendingIndex = -1;
    // A trivial body under check, compared at the walk.
    bool bodyPending = false;
    unsigned char* bodyRow = nullptr;
    unsigned char* bodyReverse = nullptr;
    unsigned char* bodyTarget = nullptr;
    bool bodyWhole = false;
    // Per refresh facts of the body test.
    bool coalition = false;
    int coalitionTarget = -1;
    bool leagueActive = false;
    std::int32_t today = 0, start = 0;
    // Papal grants: the region count, or -1 without a papacy.
    std::int64_t grants = -1;
    // Under check: the loop's element seen last, and whether the module's filter lets it to a pair body.
    const unsigned char* expectC = nullptr;
    bool expectPair = false;
    // Under check: what the loop site would leave for that element, compared when the game is done with it.
    struct LoopExpect {
        bool active = false;
        bool row = false;            // a pair the site would run: its row bytes and its call of 0x38B340
        unsigned char* rowAt = nullptr;
        std::uint8_t b1c = 0, b1d = 0, b45 = 0;
        bool opinion = false;
        const void* self = nullptr;
        std::uint64_t tag = 0;
        unsigned char colony = 0;
        std::uint32_t* word = nullptr;  // the friend bitset's word of C's index, and its other bits before
        std::uint32_t before = 0, bit = 0;
        // The game's calls of 0x38B340 since.
        int calls = 0;
        const void* callSelf = nullptr;
        std::uint64_t callTag = 0;
        unsigned char callColony = 0;
    } loop;
};

struct Work {
    ki::Stamped<std::uint8_t> bits;    // by country index: the four bits
    ki::Stamped<std::uint8_t> native;  // by country index: the walk is the game's
    ki::Stamped<std::uint8_t> top;     // by country index: 1 top overlord is S, 2 not
    ki::Stamped<std::uint8_t> seen;    // by province: a candidate already tried
    ki::Stamped<std::uint8_t> listed;  // by province: an entry of S's core (1) or claim (2) list already seen
    unsigned char row[ki::kRowSize] = {};
    unsigned char reverse[ki::kRowSize] = {};
    std::vector<unsigned char> s, c;
};

thread_local Call* t_call = nullptr;
thread_local int t_depth = 0;
thread_local Work* t_work = nullptr;

Work& WorkOf() {
    if (t_work == nullptr) t_work = new Work();
    return *t_work;
}

bool Logging() noexcept { return InterlockedIncrement(&g_logged) <= kMaxLogs; }

const unsigned char* Root() noexcept { return g_root != nullptr ? *g_root : nullptr; }

unsigned char* CountryAt(int index) noexcept {
    const unsigned char* db = g_countryDb != nullptr ? *g_countryDb : nullptr;
    if (db == nullptr || index < 0 || index >= Load<std::int32_t>(db, o.countryCount)) return nullptr;
    auto* const* list = Load<unsigned char* const*>(db, o.countryList);
    return list != nullptr ? list[index] : nullptr;
}

std::size_t ProvinceCount(const unsigned char* root) noexcept {
    const auto b = Load<std::uintptr_t>(root, o.provincePtrsBegin);
    const auto e = Load<std::uintptr_t>(root, o.provincePtrsEnd);
    return e > b ? static_cast<std::size_t>((e - b) / 8) : 0;
}

unsigned char* Province(const unsigned char* root, int id) noexcept {
    return Load<unsigned char*>(root, o.provinces) + static_cast<std::size_t>(id) * o.provinceSize;
}

// The owner's country index of a province, or -1.
int OwnerOf(const unsigned char* province) noexcept {
    const auto tag = Load<std::uint64_t>(province, o.owner);
    return ki::TagSet(tag) ? ki::TagIndex(tag) : -1;
}

// --- the shared index ----------------------------------------------------------------------------------------

void RebuildGroups(const unsigned char* root, std::size_t count) {
    Index& x = *g_index;
    x.groups.Clear();
    for (std::size_t i = 0; i < count; ++i) {
        const unsigned char* p = Province(root, static_cast<int>(i));
        const auto* culture = Load<const unsigned char*>(p, o.provinceCulture);
        if (culture == nullptr) continue;
        x.groups.Add(Load<const void*>(culture, o.cultureGroup), static_cast<int>(i));
    }
    x.groupsOk = true;
}

// The owned provinces that hold each country index among their cores (+0x490..+0x498) and claims (+0x4C0),
// as the walk reads them: S's lists must hold all of them (an unowned province gives no country a bit).
void RebuildTallies(const unsigned char* root, std::size_t count) {
    Index& x = *g_index;
    x.talliesOk = false;
    const unsigned char* db = *g_countryDb;
    const auto countries = static_cast<std::size_t>(std::max(0, Load<std::int32_t>(db, o.countryCount)));
    x.cores.Begin(countries);
    x.claims.Begin(countries);
    std::vector<int> ids;
    for (std::size_t i = 0; i < count; ++i) {
        const unsigned char* p = Province(root, static_cast<int>(i));
        if (OwnerOf(p) < 0) continue;
        ids.clear();
        const auto* b = Load<const std::uint64_t*>(p, o.coresBegin);
        const auto* e = Load<const std::uint64_t*>(p, o.coresEnd);
        for (const std::uint64_t* tag = b; b != nullptr && tag < e; ++tag) ids.push_back(ki::TagIndex(*tag));
        x.cores.AddProvince(ids.data(), ids.data() + ids.size());
        ids.clear();
        int guard = 0;
        for (const unsigned char* node = Load<const unsigned char*>(p, o.claims); node != nullptr && guard < (1 << 20);
             node = Load<const unsigned char*>(node, o.listNext), ++guard) {
            ids.push_back(ki::TagIndex(Load<std::uint64_t>(node, 0)));
        }
        x.claims.AddProvince(ids.data(), ids.data() + ids.size());
    }
    x.talliesOk = true;
}

// Whether every province's owner is on the living-country list, which BuildBits takes S's subjects from
// (0xA1D330 reads a neighbour's owner's overlord whatever list it is on).
void CheckOwners(const unsigned char* root, std::size_t count) {
    Index& x = *g_index;
    x.ownersOk = false;
    const unsigned char* db = g_countryDb != nullptr ? *g_countryDb : nullptr;
    if (db == nullptr) return;
    const auto n = static_cast<std::size_t>(std::max(0, Load<std::int32_t>(db, o.countryCount)));
    std::vector<std::uint8_t> living(n, 0);
    const auto* active = Load<unsigned char* const*>(root, o.activeList);
    const std::int32_t activeCount = Load<std::int32_t>(root, o.activeCount);
    for (std::int32_t i = 0; active != nullptr && i < activeCount; ++i) {
        if (active[i] == nullptr) continue;
        const int k = ki::TagIndex(Load<std::uint64_t>(active[i], o.tag));
        if (k >= 0 && static_cast<std::size_t>(k) < n) living[static_cast<std::size_t>(k)] = 1;
    }
    for (std::size_t i = 0; i < count; ++i) {
        const int owner = OwnerOf(Province(root, static_cast<int>(i)));
        if (owner < 0) continue;
        if (static_cast<std::size_t>(owner) >= n || living[static_cast<std::size_t>(owner)] == 0) return;
    }
    x.ownersOk = true;
}

void RebuildReverse(const unsigned char* root, std::size_t count) {
    Index& x = *g_index;
    std::vector<std::pair<int, int>> links;
    links.reserve(count * 7);
    for (std::size_t i = 0; i < count; ++i) {
        const unsigned char* p = Province(root, static_cast<int>(i));
        const auto* data = Load<const unsigned char*>(p, o.staticData);
        if (data == nullptr) continue;
        const auto* b = Load<const unsigned char*>(data, o.adjacencyBegin);
        const auto* e = Load<const unsigned char*>(data, o.adjacencyEnd);
        for (const unsigned char* l = b; l != nullptr && l + kLinkSize <= e; l += kLinkSize) {
            links.emplace_back(static_cast<int>(i), Load<std::int32_t>(l, 0));
        }
    }
    x.reverse.Build(count, links);
    x.reverseOk = true;
}

// Brings the index up to date for today; false when it cannot be used.
bool EnsureIndex(const unsigned char* root) {
    const std::int32_t today = Load<std::int32_t>(root, o.today);
    const LONG session = g_session;
    const std::size_t count = ProvinceCount(root);
    const void* base = Load<const void*>(root, o.provinces);
    const void* probe = count > 1 ? Load<const void*>(Province(root, 1), o.staticData) : nullptr;
    AcquireSRWLockShared(&g_lock);
    const Index& x = *g_index;
    const ki::IndexKey built{x.session, x.day, x.provinces, x.base, x.probe};
    const ki::IndexKey now{session, today, count, base, probe};
    const bool fresh = ki::IndexFresh(built, now, g_cultureDirty != 0) && x.groupsOk && x.reverseOk && x.talliesOk;
    ReleaseSRWLockShared(&g_lock);
    if (fresh) return true;
    const sb::ScopedTicks t(&g_ticksBuild);
    AcquireSRWLockExclusive(&g_lock);
    Index& w = *g_index;
    const unsigned char* map = g_map != nullptr ? *g_map : nullptr;
    bool ok = count > 1 && map != nullptr && Load<const void*>(map, o.mapProvinces) == base;
    bool failed = false;
    if (!ok) {
        w.groupsOk = w.reverseOk = w.ownersOk = w.talliesOk = false;
    } else {
        try {
            if (w.session != session || w.provinces != count || w.base != base || w.probe != probe || !w.reverseOk) {
                w.reverseOk = false;
                RebuildReverse(root, count);
                InterlockedIncrement64(&g_rebuildSessions);
                w.base = base;
                w.probe = probe;
            }
            // Cleared before the rebuild: a change during it marks the index again.
            InterlockedExchange(&g_cultureDirty, 0);
            w.groupsOk = false;
            RebuildGroups(root, count);
            CheckOwners(root, count);
            RebuildTallies(root, count);
            InterlockedIncrement64(&g_rebuildDays);
            w.session = session;
            w.day = today;
            w.provinces = count;
        } catch (...) {
            w.groupsOk = w.reverseOk = w.ownersOk = w.talliesOk = false;
            w.groups.Clear();
            InterlockedExchange(&g_cultureDirty, 1);
            ok = false;
            failed = true;
        }
    }
    ReleaseSRWLockExclusive(&g_lock);
    if (!ok && Logging()) {
        sb::Log(ANVIL_LOG_WARNING, failed ? "knowledge_index: the index could not be built; refreshes are the game's"
                                          : "knowledge_index: the province arrays do not match; refreshes are the game's");
    }
    return ok;
}

// Whether the day's owner check passed (EnsureIndex ran first).
bool OwnersOk() noexcept {
    AcquireSRWLockShared(&g_lock);
    const bool ok = g_index->ownersOk;
    ReleaseSRWLockShared(&g_lock);
    return ok;
}

// --- the bits of one refresh -----------------------------------------------------------------------------

// The province's own record of a core of S, as the walk reads it (0x941E5A).
bool ProvinceHasCore(const unsigned char* p, int sIndex) noexcept {
    return ki::TagsHold(Load<const std::uint64_t*>(p, o.coresBegin), Load<const std::uint64_t*>(p, o.coresEnd), sIndex);
}

// The province's own record of a claim of S, as the walk reads it (0x941EA8: a list of tags, next at +0x10).
bool ProvinceHasClaim(const unsigned char* p, int sIndex) noexcept {
    int guard = 0;
    for (const unsigned char* node = Load<const unsigned char*>(p, o.claims); node != nullptr && guard < (1 << 20);
         node = Load<const unsigned char*>(node, o.listNext), ++guard) {
        if (static_cast<std::int16_t>(Load<std::uint64_t>(node, 0) >> 32) == static_cast<std::int16_t>(sIndex)) return true;
    }
    return false;
}

// S's core or claim list: the owner of each owned province that confirms the entry gets the bit. Returns the
// confirmed provinces, each once.
std::int32_t MarkList(const unsigned char* root, const unsigned char* s, int sIndex, std::size_t listOffset,
                      std::uint8_t bit, std::size_t provinces, Work& w) {
    const bool core = bit == ki::kCoreBit;
    std::int64_t unconfirmed = 0;
    const auto each = [&](auto fn) {
        int guard = 0;
        for (const unsigned char* node = Load<const unsigned char*>(s, listOffset); node != nullptr && guard < (1 << 22);
             node = Load<const unsigned char*>(node, o.listNext), ++guard) {
            fn(Load<std::int32_t>(node, 0));
        }
    };
    const auto confirms = [&](int id) {
        const unsigned char* p = Province(root, id);
        return OwnerOf(p) >= 0 && (core ? ProvinceHasCore(p, sIndex) : ProvinceHasClaim(p, sIndex));
    };
    const auto mark = [&](int id) {
        if (std::uint8_t* b = w.bits.At(OwnerOf(Province(root, id)))) *b |= bit;
    };
    const std::int32_t n = ki::MarkConfirmed(each, provinces, w.listed, core ? 1 : 2, confirms, mark, unconfirmed);
    if (unconfirmed != 0) InterlockedAdd64(&g_listUnconfirmed, unconfirmed);
    return n;
}

void AddOwned(const unsigned char* country, std::vector<int>& out) {
    const auto* ids = Load<const std::int32_t*>(country, o.owned);
    const std::int32_t n = Load<std::int32_t>(country, o.ownedCount);
    if (ids == nullptr) return;
    for (std::int32_t i = 0; i < n; ++i) out.push_back(ids[i]);
}

// The colony-claim test of a province for its owner C, as the walk runs it.
bool ColonyClaim(Call& c, Work& w, const unsigned char* province, unsigned char* country, int cIndex) {
    std::uint8_t* top = w.top.At(cIndex);
    if (top == nullptr) return false;
    if (*top == 0) {
        std::uint64_t buffer = 0;
        const auto* t = static_cast<const std::uint64_t*>(g_topOverlord(country, &buffer, true));
        *top = (t != nullptr && ki::TagIndex(*t) == c.sIndex) ? 1 : 2;
    }
    if (*top == 1) return false;
    const auto tag = Load<std::uint64_t>(country, o.tag);
    const auto* capital = Load<const void*>(country, o.capital);
    InterlockedIncrement64(&g_evaluations);
    if (ki::TagKind(tag) != 1 && !g_overseas(const_cast<unsigned char*>(province), capital, true)) return false;
    if (!g_overseas(const_cast<unsigned char*>(province), Load<const void*>(c.s, o.capital), true)) return false;
    // No grant is S's (the refresh is the game's otherwise); the game reads the grant of the region.
    return g_adjacent(const_cast<unsigned char*>(province), c.sTag);
}

bool BuildBitsLocked(Call& c, Work& w, const Index& x, std::size_t provinces, std::size_t n);

// The four bits toward every country, for the refresh `c`; false when they are the game's. May throw before
// it takes the lock (the sites catch it).
bool BuildBits(Call& c) {
    const sb::ScopedTicks t(&g_ticksBits);
    Work& w = WorkOf();
    const unsigned char* root = c.root;
    const unsigned char* s = c.s;
    const std::size_t rows = (Load<std::uintptr_t>(s, o.rowsEnd) - Load<std::uintptr_t>(s, o.rows)) / ki::kRowSize;
    const unsigned char* db = *g_countryDb;
    std::size_t n = static_cast<std::size_t>(std::max(0, Load<std::int32_t>(db, o.countryCount)));
    if (rows < n) n = rows;
    c.countries = n;
    w.bits.Begin(n);
    w.native.Begin(n);
    w.top.Begin(n);
    AcquireSRWLockShared(&g_lock);
    const Index& x = *g_index;
    const std::size_t provinces = x.provinces;
    if (!x.groupsOk || !x.reverseOk || provinces != ProvinceCount(root)) {
        ReleaseSRWLockShared(&g_lock);
        return false;
    }
    bool covered = false;
    try {
        covered = BuildBitsLocked(c, w, x, provinces, n);
    } catch (...) {
        ReleaseSRWLockShared(&g_lock);
        InterlockedIncrement64(&g_nativeAlloc);
        return false;
    }
    ReleaseSRWLockShared(&g_lock);
    if (!covered) {
        InterlockedIncrement64(&g_nativeLists);
        return false;
    }
    c.built = true;
    return true;
}

// The bits under the index's shared lock; BuildBits catches what it throws. False when S's lists miss a
// province that holds S's core or claim (the walks are then the game's).
bool BuildBitsLocked(Call& c, Work& w, const Index& x, std::size_t provinces, std::size_t n) {
    const unsigned char* root = c.root;
    const unsigned char* s = c.s;
    w.seen.Begin(provinces);
    w.listed.Begin(provinces);
    if (MarkList(root, s, c.sIndex, o.coreList, ki::kCoreBit, provinces, w) != x.cores.Count(c.sIndex) ||
        MarkList(root, s, c.sIndex, o.claimList, ki::kClaimBit, provinces, w) != x.claims.Count(c.sIndex)) {
        return false;
    }
    const auto* culture = Load<const unsigned char*>(s, o.primaryCulture);
    if (const std::vector<int>* group = x.groups.Find(Load<const void*>(culture, o.cultureGroup))) {
        for (const int id : *group) {
            if (std::uint8_t* b = w.bits.At(OwnerOf(Province(root, id)))) *b |= ki::kCultureBit;
        }
    }
    // The colony claim: provinces next to S's and its subjects'.
    std::vector<int> base;
    AddOwned(s, base);
    const auto* active = Load<unsigned char* const*>(root, o.activeList);
    const std::int32_t activeCount = Load<std::int32_t>(root, o.activeCount);
    for (std::int32_t i = 0; active != nullptr && i < activeCount; ++i) {
        const unsigned char* country = active[i];
        if (country == nullptr || country == s) continue;
        const auto lord = Load<std::uint64_t>(country, o.overlord);
        if (ki::TagSet(lord) && ki::TagIndex(lord) == c.sIndex) AddOwned(country, base);
    }
    for (const int q : base) {
        x.reverse.Each(q, [&](int p) {
            std::uint8_t* seen = w.seen.At(p);
            if (seen == nullptr || *seen != 0) return;
            *seen = 1;
            InterlockedIncrement64(&g_candidates);
            const unsigned char* province = Province(root, p);
            const int owner = OwnerOf(province);
            if (owner < 0 || owner == c.sIndex || static_cast<std::size_t>(owner) >= n) return;
            std::uint8_t* bits = w.bits.At(owner);
            if (bits == nullptr || (*bits & ki::kColonyBit) != 0 || w.native.Get(owner) != 0) return;
            unsigned char* country = CountryAt(owner);
            if (country == nullptr) {
                *w.native.At(owner) = 1;
                return;
            }
            const auto tag = Load<std::uint64_t>(country, o.tag);
            if (ki::TagKind(tag) != 1 && Load<const void*>(country, o.capital) == nullptr) {
                *w.native.At(owner) = 1;  // the game would compare with no capital
                return;
            }
            if (c.grants >= 0) {
                if (const auto* region = Load<const unsigned char*>(province, o.colonialRegion)) {
                    const auto* inner = Load<const unsigned char*>(region, kRegionIndex1);
                    const std::uint32_t r = inner != nullptr ? Load<std::uint32_t>(inner, kRegionIndex2) : UINT32_MAX;
                    if (inner == nullptr || static_cast<std::int64_t>(r) >= c.grants) {
                        *w.native.At(owner) = 1;  // a grant the module cannot read as the game does
                        return;
                    }
                }
            }
            if (ColonyClaim(c, w, province, country, owner)) *bits |= ki::kColonyBit;
        });
    }
    return true;
}

// --- the body test -----------------------------------------------------------------------------------------

bool Holds(const unsigned char* base, std::size_t data, std::size_t count, int index) noexcept {
    return ki::HoldsIndex(Load<const unsigned char*>(base, data), Load<std::int32_t>(base, count), index);
}

bool BodyTrivial(const Call& c, const unsigned char* row, const unsigned char* country, int cIndex,
                 unsigned char** reverseOut) {
    const unsigned char* s = c.s;
    const auto* rowsC = Load<unsigned char*>(country, o.rows);
    const std::size_t countC =
        (Load<std::uintptr_t>(country, o.rowsEnd) - reinterpret_cast<std::uintptr_t>(rowsC)) / ki::kRowSize;
    if (rowsC == nullptr || c.sIndex < 0 || static_cast<std::size_t>(c.sIndex) >= countC) return false;
    unsigned char* reverse = const_cast<unsigned char*>(rowsC) + static_cast<std::size_t>(c.sIndex) * ki::kRowSize;
    const auto* parent = Load<const unsigned char*>(row, ki::kRowParent);
    if (parent == nullptr) return false;
    ki::PairFacts f;
    f.rowFlags = row[o.rowFlags];
    f.reverseFlags = reverse[o.rowFlags];
    f.rowBits = row[o.rowBits];
    f.rowAttitude = row[ki::kRowAttitude];
    f.rowSpy = Load<std::int16_t>(row, ki::kRowSpy);
    f.reverseSpy = Load<std::int16_t>(reverse, ki::kRowSpy);
    f.rowSurrender = Load<std::int32_t>(row, ki::kRowSurrender);
    f.rowLastWar = Load<std::int32_t>(row, ki::kRowLastWar);
    f.today = c.today;
    f.start = c.start;
    f.atWarInSet = country[o.atWar] != 0 && Holds(s, o.warSet + kSetData, o.warSet + kSetCount, cIndex);
    f.inLists = Holds(s, o.subsidyList, o.subsidyCount, cIndex) || Holds(s, o.list1590, o.list1590Count, cIndex) ||
                Holds(s, o.allyList, o.allyCount, cIndex) || Holds(s, o.list17a0, o.list17a0Count, cIndex) ||
                Holds(country, o.list17a0, o.list17a0Count, c.sIndex) ||
                Holds(s, o.list1668, o.list1668Count, cIndex) || Holds(s, o.marriageList, o.marriageCount, cIndex) ||
                Holds(s, o.set1720 + kSetData, o.set1720 + kSetCount, cIndex) ||
                Holds(s, o.set1738 + kSetData, o.set1738 + kSetCount, cIndex);
    f.coalition = c.coalition && ki::TagIndex(Load<std::uint64_t>(country, o.coalitionTarget)) == c.coalitionTarget;
    f.parentHolds = Holds(parent, kParent1a0, kParent1a0 + kParentCount, cIndex) ||
                    Holds(parent, kParent1b8, kParent1b8 + kParentCount, cIndex) ||
                    Holds(parent, kParent128, kParent128 + kParentCount, cIndex);
    f.league = c.leagueActive && Load<const void*>(s, o.league) == Load<const void*>(country, o.league);
    if (!ki::BodyIsTrivial(f)) return false;
    *reverseOut = reverse;
    return true;
}

// --- checks --------------------------------------------------------------------------------------------------

void DisableBits(const char* what) {
    if (g_verifyOnly) return;
    if (InterlockedExchange(&g_bitsOff, 1) == 0) {
        InterlockedExchange(&EU4SB_KnowledgeIndexStats.cacheDisabled, 1);
        sb::Log(ANVIL_LOG_WARNING, "knowledge_index: %s; every walk is the game's from now on", what);
    }
}

void DisableBody(const char* what) {
    if (g_verifyOnly) return;
    if (InterlockedExchange(&g_bodyOff, 1) == 0) {
        InterlockedExchange(&EU4SB_KnowledgeIndexStats.cacheDisabled, 1);
        sb::Log(ANVIL_LOG_WARNING, "knowledge_index: %s; every pair body is the game's from now on", what);
    }
}

void FinishPending(Call& c) {
    if (c.pendingRow == nullptr) return;
    const std::uint8_t game = static_cast<std::uint8_t>(c.pendingRow[o.rowBits] & ki::kWalkBits);
    const std::uint8_t mine = c.pendingBits;
    c.pendingRow = nullptr;
    InterlockedIncrement64(&EU4SB_KnowledgeIndexStats.verifications);
    if (game == mine) return;
    InterlockedIncrement64(&EU4SB_KnowledgeIndexStats.mismatches);
    const std::uint8_t d = static_cast<std::uint8_t>(game ^ mine);
    if (d & ki::kCultureBit) InterlockedIncrement64(&g_diffCulture);
    if (d & ki::kCoreBit) InterlockedIncrement64(&g_diffCore);
    if (d & ki::kClaimBit) InterlockedIncrement64(&g_diffClaim);
    if (d & ki::kColonyBit) InterlockedIncrement64(&g_diffColony);
    if (Logging()) {
        sb::Log(ANVIL_LOG_WARNING, "knowledge_index: country %d toward %d on %d: the game's bits 0x%02X, the module's 0x%02X",
                c.sIndex, c.pendingIndex, c.today, game, mine);
    }
    DisableBits("the bits of a pair differed");
}

void CheckBody(Call& c, const unsigned char* row) {
    c.bodyPending = false;
    if (row != c.bodyRow) return;
    Work& w = WorkOf();
    InterlockedIncrement64(&g_bodyChecks);
    ki::ApplyTrivialBody(w.row);
    std::ptrdiff_t at = ki::FirstDifference(w.row, row, ki::kRowSize);
    const char* where = "row";
    if (at < 0) {
        at = ki::FirstDifference(w.reverse, c.bodyReverse, ki::kRowSize);
        where = "reverse row";
    }
    if (at < 0 && c.bodyWhole) {
        InterlockedIncrement64(&g_bodyWhole);
        at = ki::FirstDifference(w.s.data(), c.s, kCountrySize);
        where = "country";
        if (at < 0) {
            at = ki::FirstDifference(w.c.data(), c.bodyTarget, kCountrySize);
            where = "target";
        }
    }
    if (at < 0) return;
    InterlockedIncrement64(&g_bodyDiffs);
    InterlockedIncrement64(&EU4SB_KnowledgeIndexStats.mismatches);
    if (Logging()) {
        sb::Log(ANVIL_LOG_WARNING, "knowledge_index: country %d on %d: a trivial body changed the %s at +0x%zX", c.sIndex,
                c.today, where, static_cast<std::size_t>(at));
    }
    DisableBody("a pair body the module would skip changed something");
}

// --- the sites -----------------------------------------------------------------------------------------------

Call* Current(const anvil::Cpu& cpu) noexcept {
    Call* c = t_call;
    if (c == nullptr || t_depth != 1 || reinterpret_cast<unsigned char*>(cpu.rdi) != c->s) return nullptr;
    return c;
}

// After a failed allocation at a site: the rest of the refresh is the game's (nothing of the game's state
// was changed yet at that site).
void LeaveToGame(Call& c) noexcept {
    c.bits = false;
    c.body = false;
    c.bodyPending = false;
    c.pendingRow = nullptr;
    InterlockedIncrement64(&g_nativeAlloc);
}

void AtPairImpl(anvil::Cpu& cpu, Call* c) {
    FinishPending(*c);
    c->bodyPending = false;
    if (!c->body || g_bodyOff != 0) return;
    auto* row = reinterpret_cast<unsigned char*>(cpu.r13);
    auto* country = reinterpret_cast<unsigned char*>(cpu.r12);
    const int cIndex = ki::TagIndex(Load<std::uint64_t>(country, o.tag));
    unsigned char* reverse = nullptr;
    if (!BodyTrivial(*c, row, country, cIndex, &reverse)) return;
    InterlockedIncrement64(&g_bodyTrivial);
    if (c->check) {
        Work& w = WorkOf();
        std::memcpy(w.row, row, ki::kRowSize);
        std::memcpy(w.reverse, reverse, ki::kRowSize);
        c->bodyWhole = g_bodyTrivial % kWholeEvery == 0;
        if (c->bodyWhole) {
            w.s.assign(c->s, c->s + kCountrySize);
            w.c.assign(country, country + kCountrySize);
        }
        c->bodyPending = true;
        c->bodyRow = row;
        c->bodyReverse = reverse;
        c->bodyTarget = country;
        return;
    }
    ki::ApplyTrivialBody(row);
    InterlockedIncrement64(&EU4SB_KnowledgeIndexStats.duplicateKeys);
    cpu.rip = g_walkStart;
}

void DisableLoop(const char* what) {
    if (g_verifyOnly) return;
    if (InterlockedExchange(&g_loopOff, 1) == 0) {
        InterlockedExchange(&EU4SB_KnowledgeIndexStats.cacheDisabled, 1);
        sb::Log(ANVIL_LOG_WARNING, "knowledge_index: %s; the loop is the game's from now on", what);
    }
}

// Under check: the loop's element `seen` reached a pair body (or the loop went on without one).
void FilterDifference(Call& c, bool pair) {
    InterlockedIncrement64(&g_diffFilter);
    InterlockedIncrement64(&EU4SB_KnowledgeIndexStats.mismatches);
    if (Logging()) {
        sb::Log(ANVIL_LOG_WARNING, "knowledge_index: country %d on %d: the game %s a pair body the module's filter %s",
                c.sIndex, c.today, pair ? "ran" : "skipped", pair ? "skips" : "runs");
    }
    DisableLoop("the loop's filter differed");
}

void AtPair(anvil::Cpu& cpu) {
    Call* c = Current(cpu);
    if (c == nullptr) return;
    if (c->check && c->expectC != nullptr) {
        if (!c->expectPair || reinterpret_cast<unsigned char*>(cpu.r12) != c->expectC) FilterDifference(*c, true);
        c->expectC = nullptr;
    }
    try {
        AtPairImpl(cpu, c);
    } catch (...) {
        LeaveToGame(*c);
    }
}

void AtWalkImpl(anvil::Cpu& cpu, Call* c) {
    auto* row = reinterpret_cast<unsigned char*>(cpu.r13);
    if (c->bodyPending) CheckBody(*c, row);
    if (!c->bits || g_bitsOff != 0) return;
    if (!c->built && !BuildBits(*c)) {
        c->bits = false;
        return;
    }
    InterlockedIncrement64(&g_pairs);
    auto* country = reinterpret_cast<unsigned char*>(cpu.r12);
    const int cIndex = ki::TagIndex(Load<std::uint64_t>(country, o.tag));
    Work& w = WorkOf();
    if (cIndex < 0 || static_cast<std::size_t>(cIndex) >= c->countries || w.native.Get(cIndex) != 0) {
        InterlockedIncrement64(&EU4SB_KnowledgeIndexStats.misses);
        return;
    }
    const std::uint8_t bits = w.bits.Get(cIndex);
    if (c->check) {
        c->pendingRow = row;
        c->pendingBits = bits;
        c->pendingIndex = cIndex;
        return;
    }
    const ki::WalkRegisters r = ki::Registers(bits);
    cpu.r15 = r.r15;
    cpu.rcx = r.rcx;
    cpu.r8 = r.r8;
    cpu.r9 = r.r9;
    cpu.rip = g_walkEnd;
    InterlockedIncrement64(&EU4SB_KnowledgeIndexStats.hits);
}

void AtWalk(anvil::Cpu& cpu) {
    Call* c = Current(cpu);
    if (c == nullptr) return;
    try {
        AtWalkImpl(cpu, c);
    } catch (...) {
        LeaveToGame(*c);
    }
}

void FinishLoopCheck(Call& c);

void AtPairsDone(anvil::Cpu& cpu) {
    Call* c = Current(cpu);
    if (c == nullptr) return;
    FinishPending(*c);
    c->bodyPending = false;
    if (c->check && c->expectC != nullptr) {
        if (c->expectPair) FilterDifference(*c, false);
        c->expectC = nullptr;
    }
    if (c->check) FinishLoopCheck(*c);
}

// --- the loop ----------------------------------------------------------------------------------------------

// One element of the loop in "on": what 0x941480..0x9420A8 does for a filtered C or a pair with a trivial body
// and known bits. False, before any write, when the element is the game's.
bool LoopElement(Call& c, Work& w, unsigned char* country, LONG64& pairs, LONG64& filtered, LONG64& opinions) {
    unsigned char* s = c.s;
    const auto cTag = Load<std::uint64_t>(country, o.tag);
    const int cIndex = ki::TagIndex(cTag);
    if (cIndex < 0) return false;
    auto* const friendBits = Load<std::uint32_t*>(s, o.friendBits);
    if (friendBits == nullptr) return false;
    if (ki::LoopSkipsPair(Load<std::uint64_t>(s, o.tag), cTag, *g_rebelIndex, *g_pirateIndex, *g_nativesIndex)) {
        ++filtered;
    } else {
        if (static_cast<std::size_t>(cIndex) >= c.countries || w.native.Get(cIndex) != 0) return false;
        unsigned char* row = Load<unsigned char*>(s, o.rows) + static_cast<std::size_t>(cIndex) * ki::kRowSize;
        unsigned char* reverse = nullptr;
        if (!BodyTrivial(c, row, country, cIndex, &reverse)) return false;
        const ki::WalkRegisters r = ki::Registers(w.bits.Get(cIndex));
        const auto old = static_cast<std::uint8_t>(row[o.rowBits] & 0x5F);  // after the body
        const bool opinion = ki::ClaimChanged(old, r);
        unsigned char* self = nullptr;
        if (opinion) {
            // 0x942020: the country of the row's own tag, from the country list without a bound.
            const unsigned char* db = *g_opinionDb;
            const int selfIndex = ki::TagIndex(Load<std::uint64_t>(row, o.rowSelf));
            if (db == nullptr || selfIndex < 0 || selfIndex >= Load<std::int32_t>(db, o.countryCount)) return false;
            self = Load<unsigned char* const*>(db, o.opinionList)[selfIndex];
            if (self == nullptr) return false;
        }
        ki::ApplyTrivialBody(row);
        row[o.rowBits] = ki::WriteBits(old, r);
        if (opinion) {
            g_opinion(self, Load<std::uint64_t>(row, o.rowOther), ki::ColonyArgument(r));
            ++opinions;
        }
        ++pairs;
    }
    ki::SetFriendBit(friendBits, cIndex, g_friend(s, country, cTag, nullptr));
    return true;
}

// Under check: the game is done with the element the prediction is for.
void FinishLoopCheck(Call& c) {
    Call::LoopExpect& e = c.loop;
    if (!e.active) return;
    e.active = false;
    InterlockedIncrement64(&g_loopCompared);
    const char* what = nullptr;
    if (e.word != nullptr && ((*e.word ^ e.before) & ~e.bit) != 0) {
        what = "the friend bitset outside C's bit";
    } else if (e.row && (e.rowAt[0x1C] != e.b1c || e.rowAt[0x1D] != e.b1d || e.rowAt[o.rowBits] != e.b45)) {
        what = "the row";
    } else if (e.row && e.opinion != (e.calls != 0)) {
        what = e.opinion ? "a call of 0x38B340 the game did not make" : "a call of 0x38B340 the module would not make";
    } else if (e.row && e.opinion &&
               (e.calls != 1 || e.callSelf != e.self || e.callTag != e.tag || e.callColony != e.colony)) {
        what = "the arguments of 0x38B340";
    }
    if (what == nullptr) return;
    InterlockedIncrement64(&g_diffLoop);
    InterlockedIncrement64(&EU4SB_KnowledgeIndexStats.mismatches);
    if (Logging()) sb::Log(ANVIL_LOG_WARNING, "knowledge_index: country %d on %d: the loop site differs in %s", c.sIndex, c.today, what);
    DisableLoop("the loop site differed from the game");
}

// Under check, at the head: what LoopElement would leave for `country`, without writing anything.
void PredictLoop(Call& c, Work& w, unsigned char* country, bool pair) {
    Call::LoopExpect& e = c.loop;
    e = Call::LoopExpect{};
    unsigned char* s = c.s;
    const auto cTag = Load<std::uint64_t>(country, o.tag);
    const int cIndex = ki::TagIndex(cTag);
    auto* const friendBits = Load<std::uint32_t*>(s, o.friendBits);
    if (cIndex < 0 || friendBits == nullptr) return;
    e.word = friendBits + (static_cast<unsigned>(cIndex) >> 5);
    e.before = *e.word;
    e.bit = 1u << (static_cast<unsigned>(cIndex) & 31u);
    // Only an element the site would run: a filtered C, or a pair with a trivial body and known bits.
    if (!pair) {
        e.active = true;
        return;
    }
    if (!c.body || !c.bits || static_cast<std::size_t>(cIndex) >= c.countries || w.native.Get(cIndex) != 0) return;
    unsigned char* row = Load<unsigned char*>(s, o.rows) + static_cast<std::size_t>(cIndex) * ki::kRowSize;
    unsigned char* reverse = nullptr;
    if (!BodyTrivial(c, row, country, cIndex, &reverse)) return;
    unsigned char copy[ki::kRowSize];
    std::memcpy(copy, row, ki::kRowSize);
    ki::ApplyTrivialBody(copy);
    const ki::WalkRegisters r = ki::Registers(w.bits.Get(cIndex));
    const auto old = copy[o.rowBits];
    e.opinion = ki::ClaimChanged(old, r);
    if (e.opinion) {
        const unsigned char* db = *g_opinionDb;
        const int selfIndex = ki::TagIndex(Load<std::uint64_t>(row, o.rowSelf));
        if (db == nullptr || selfIndex < 0 || selfIndex >= Load<std::int32_t>(db, o.countryCount)) return;
        e.self = Load<unsigned char* const*>(db, o.opinionList)[selfIndex];
        e.tag = Load<std::uint64_t>(row, o.rowOther);
        e.colony = ki::ColonyArgument(r);
    }
    e.active = true;
    e.row = true;
    e.rowAt = row;
    e.b1c = copy[0x1C];
    e.b1d = copy[0x1D];
    e.b45 = ki::WriteBits(old, r);
}

void OpinionDetour(void* country, std::uint64_t tag, unsigned char colony) {
    Call* c = t_call;
    if (c != nullptr && t_depth == 1 && c->check && c->loop.active) {
        Call::LoopExpect& e = c->loop;
        if (e.calls++ == 0) {
            e.callSelf = country;
            e.callTag = tag;
            e.callColony = colony;
        }
    }
    g_opinionHook.next_pointer()(country, tag, colony);
}

void AtLoopImpl(anvil::Cpu& cpu, Call* c) {
    Work& w = WorkOf();
    auto** it = reinterpret_cast<unsigned char**>(cpu.rsi);
    auto** const end = reinterpret_cast<unsigned char**>(cpu.r14);
    if (c->check) {
        // The game runs the element; its pair hook says whether it ran a body.
        if (c->expectC != nullptr && c->expectPair) FilterDifference(*c, false);
        FinishLoopCheck(*c);
        unsigned char* country = *it;
        c->expectC = country;
        c->expectPair = !ki::LoopSkipsPair(Load<std::uint64_t>(c->s, o.tag), Load<std::uint64_t>(country, o.tag),
                                           *g_rebelIndex, *g_pirateIndex, *g_nativesIndex);
        InterlockedIncrement64(&g_loopChecks);
        if (c->bits && g_bitsOff == 0 && !c->built && !BuildBits(*c)) c->bits = false;
        PredictLoop(*c, w, country, c->expectPair);
        return;
    }
    if (!c->bits || !c->body || g_bitsOff != 0 || g_bodyOff != 0 || g_loopOff != 0) return;
    if (!c->built && !BuildBits(*c)) {
        c->bits = false;
        return;
    }
    LONG64 pairs = 0, filtered = 0, opinions = 0;
    unsigned char** at = it;
    try {
        while (at != end && LoopElement(*c, w, *at, pairs, filtered, opinions)) ++at;
    } catch (...) {
        // The game runs `at` and the rest. A throw before the row write leaves `at` unwritten; one from the
        // game's calls after it leaves a trivial row the game's own run of `at` writes again to the same bytes
        // (and the claim bit no longer changes, so 0x38B340 is not called twice).
        LeaveToGame(*c);
    }
    InterlockedIncrement64(&g_loopRuns);
    if (pairs != 0) {
        InterlockedAdd64(&g_loopPairs, pairs);
        InterlockedAdd64(&g_pairs, pairs);
        InterlockedAdd64(&g_bodyTrivial, pairs);
        InterlockedAdd64(&EU4SB_KnowledgeIndexStats.hits, pairs);
        InterlockedAdd64(&EU4SB_KnowledgeIndexStats.duplicateKeys, pairs);
    }
    if (filtered != 0) InterlockedAdd64(&g_loopFiltered, filtered);
    if (opinions != 0) InterlockedAdd64(&g_loopOpinion, opinions);
    if (at == it) return;  // the first element is the game's
    // The slot the loop reloads its element from after a pair's walk, and the register the head reads.
    *reinterpret_cast<unsigned char***>(cpu.rsp + kLoopSlot) = at;
    cpu.rsi = reinterpret_cast<std::uintptr_t>(at);
    if (at != end) {
        InterlockedIncrement64(&g_loopHanded);
        return;  // the game runs this element from the head
    }
    cpu.r12 = 0;  // 0x9420AE
    cpu.rip = g_pairsDone;
}

void AtLoop(anvil::Cpu& cpu) {
    Call* c = Current(cpu);
    if (c == nullptr) return;
    try {
        AtLoopImpl(cpu, c);
    } catch (...) {
        LeaveToGame(*c);
    }
}

// --- the refresh -----------------------------------------------------------------------------------------

// Whether S holds a papal grant; the region count of the grants in `regions`, or -1 without a papacy.
bool HoldsGrant(const unsigned char* s, int sIndex, std::int64_t* regions) {
    *regions = -1;
    const auto* religion = Load<const unsigned char*>(s, o.religion);
    if (religion == nullptr) return true;
    const void* papacy = Load<const void*>(religion, o.papacy);
    if (papacy == nullptr) return false;
    const auto* data = static_cast<const unsigned char*>(g_papacyData(papacy));
    if (data == nullptr) return true;
    const auto* b = Load<const std::uint64_t*>(data, o.grants);
    const auto* e = Load<const std::uint64_t*>(data, o.grants + 8);
    if (b == nullptr || e < b) return true;
    *regions = e - b;
    for (const std::uint64_t* t = b; t != e; ++t) {
        if (ki::TagIndex(*t) == sIndex) return true;
    }
    return false;
}

struct Depth {
    Depth() noexcept { ++t_depth; }
    ~Depth() { --t_depth; }
    Depth(const Depth&) = delete;
    Depth& operator=(const Depth&) = delete;
};

struct Current_ {
    explicit Current_(Call* c) noexcept { t_call = c; }
    ~Current_() { t_call = nullptr; }
    Current_(const Current_&) = delete;
    Current_& operator=(const Current_&) = delete;
};

void RefreshDetour(void* country, const char* source) {
    sb::Stats& st = EU4SB_KnowledgeIndexStats;
    InterlockedIncrement64(&st.requests);
    InterlockedIncrement64(&g_calls);
    if (t_depth != 0) {
        InterlockedIncrement64(&st.skips);
        InterlockedIncrement64(&g_nativeNested);
        const Depth d;
        g_refresh(country, source);
        return;
    }
    auto* s = static_cast<unsigned char*>(country);
    const unsigned char* root = Root();
    Call call;
    call.s = s;
    call.root = root;
    volatile LONG64* reason = nullptr;
    if (g_bitsOff != 0 && g_bodyOff != 0) {
        reason = &g_nativeOff;
    } else if (root == nullptr || Load<const void*>(root, o.loader) != nullptr) {
        reason = &g_nativeLoading;
    } else if (g_mutating != 0) {
        reason = &g_nativeMutating;
    }
    if (reason == nullptr) {
        call.sTag = Load<std::uint64_t>(s, o.tag);
        call.sIndex = ki::TagIndex(call.sTag);
        call.today = Load<std::int32_t>(root, o.today);
        call.start = Load<std::int32_t>(root, o.start);
        const void* league = Load<const void*>(s, o.league);
        if (g_bodyOff == 0 && league != nullptr) {
            // The body's league test calls this slot of S's league for every pair.
            using Slot = bool (*)(const void*);
            const Slot* vtable = *static_cast<const Slot* const*>(league);
            call.leagueActive = vtable[o.leagueSlot / sizeof(void*)](league);
            const auto target = Load<std::uint64_t>(s, o.coalitionTarget);
            call.coalitionTarget = ki::TagIndex(target);
            if (ki::TagSet(target)) {
                const unsigned char* t = CountryAt(call.coalitionTarget);
                call.coalition = t == nullptr || Load<std::int32_t>(t, kCoalitionSize) > 0;
            }
            call.body = true;
        }
        if (g_bitsOff == 0) {
            volatile LONG64* why = nullptr;
            if (Load<const void*>(s, o.primaryCulture) == nullptr || Load<const void*>(s, o.capital) == nullptr) {
                why = &g_nativeMissing;
            } else if (call.sIndex <= 0) {
                why = &g_nativeZero;
            } else if (HoldsGrant(s, call.sIndex, &call.grants)) {
                why = &g_nativeGrant;
            } else if (!EnsureIndex(root)) {
                why = &g_nativeIndex;
            } else if (!OwnersOk()) {
                why = &g_nativeOwners;
            } else {
                call.bits = true;
            }
            if (why != nullptr) InterlockedIncrement64(why);
        }
        if (call.bits || call.body) {
            call.check = g_verifyOnly || InterlockedIncrement64(&g_checkedCalls) % kCheckEvery == 0;
        }
    }
    if (!call.bits && !call.body) {
        InterlockedIncrement64(&st.skips);
        if (reason != nullptr) InterlockedIncrement64(reason);
        const Depth d;
        const sb::ScopedTicks t(&g_ticksRefreshNative);
        g_refresh(country, source);
        return;
    }
    if (call.bits) InterlockedIncrement64(&g_callsIndex);
    if (call.body) InterlockedIncrement64(&g_callsBody);
    {
        const Depth d;
        const Current_ current(&call);
        const sb::ScopedTicks t(&g_ticksRefresh);
        g_refresh(country, source);
        FinishPending(call);
    }
}

void CultureDetour(void* province, const void* culture, bool a, bool b) {
    InterlockedIncrement64(&g_cultureCalls);
    InterlockedIncrement(&g_mutating);
    g_setCulture(province, culture, a, b);
    InterlockedExchange(&g_cultureDirty, 1);
    InterlockedDecrement(&g_mutating);
}

void OwnerDetour(void* province, const void* params) {
    InterlockedIncrement64(&g_ownerCalls);
    InterlockedIncrement(&g_mutating);
    g_setOwner(province, params);
    InterlockedExchange(&g_cultureDirty, 1);  // the owner check is to be redone
    InterlockedDecrement(&g_mutating);
}

// A save read and the game data setup: their refreshes are the game's, and the index is rebuilt after them
// (the save reader writes cultures without 0xA15C60, and anvil-game's session event comes only with the
// first frame, after the setup has refreshed every country).
struct Replacing {
    Replacing() noexcept {
        InterlockedIncrement(&g_session);
        InterlockedExchange(&g_cultureDirty, 1);
        InterlockedIncrement(&g_mutating);
    }
    ~Replacing() {
        InterlockedIncrement(&g_session);
        InterlockedExchange(&g_cultureDirty, 1);
        InterlockedDecrement(&g_mutating);
    }
    Replacing(const Replacing&) = delete;
    Replacing& operator=(const Replacing&) = delete;
};

bool LoadDetour(void* state, void* loader) {
    InterlockedIncrement64(&g_loadCalls);
    const Replacing r;
    return g_loadState(state, loader);
}

void InitDetour(void* idler) {
    InterlockedIncrement64(&g_initCalls);
    const Replacing r;
    g_initGame(idler);
}

void TagsDetour(void* state, void* first, void* second) {
    InterlockedIncrement64(&g_tagCalls);
    InterlockedIncrement(&g_mutating);
    g_changeTags(state, first, second);
    InterlockedExchange(&g_cultureDirty, 1);
    InterlockedDecrement(&g_mutating);
}

// --- the counters' file ------------------------------------------------------------------------------------

void WriteFile() {
    const sb::Stats& s = EU4SB_KnowledgeIndexStats;
    try {
        const double ms = sb::TicksToMs(1);
        std::ostringstream out;
        out << "mode\trefreshes\trefreshes_bits\trefreshes_body\tto_game\tto_game_loading\tto_game_mutating"
               "\tto_game_nested\tto_game_grant\tto_game_missing\tto_game_index\tto_game_off\tpairs\tpairs_answered"
               "\tpairs_walked\tchecked\tmismatches\tdiff_culture\tdiff_core\tdiff_claim\tdiff_colony\tbits_disabled"
               "\tbodies_trivial\tbodies_skipped\tbodies_checked\tbodies_whole\tbody_diffs\tbody_disabled\tcandidates"
               "\tevaluations\tday_rebuilds\tsession_rebuilds\trefresh_ms\trefresh_game_ms\tbits_ms\tbuild_ms"
               "\towner_changes\tculture_changes\ttag_switches\tto_game_owners\tto_game_index0\tto_game_alloc"
               "\tsave_reads\tgame_setups\tlist_unconfirmed\tloop_runs\tloop_pairs\tloop_filtered\tloop_handed"
               "\tloop_opinion_calls\tloop_checks\tdiff_filter\tloop_disabled\tto_game_lists\tloop_compared\tdiff_loop\n"
            << (g_verifyOnly ? "verify" : "on") << "\t" << s.requests << "\t" << g_callsIndex << "\t" << g_callsBody
            << "\t" << s.skips << "\t" << g_nativeLoading << "\t" << g_nativeMutating << "\t" << g_nativeNested << "\t"
            << g_nativeGrant << "\t" << g_nativeMissing << "\t" << g_nativeIndex << "\t" << g_nativeOff << "\t" << g_pairs
            << "\t" << s.hits << "\t" << s.misses << "\t" << s.verifications << "\t" << s.mismatches << "\t"
            << g_diffCulture << "\t" << g_diffCore << "\t" << g_diffClaim << "\t" << g_diffColony << "\t" << g_bitsOff
            << "\t" << g_bodyTrivial << "\t" << s.duplicateKeys << "\t" << g_bodyChecks << "\t" << g_bodyWhole << "\t"
            << g_bodyDiffs << "\t" << g_bodyOff << "\t" << g_candidates << "\t" << g_evaluations << "\t"
            << g_rebuildDays << "\t" << g_rebuildSessions << "\t" << g_ticksRefresh * ms << "\t"
            << g_ticksRefreshNative * ms << "\t" << g_ticksBits * ms << "\t" << g_ticksBuild * ms << "\t" << g_ownerCalls
            << "\t" << g_cultureCalls << "\t" << g_tagCalls << "\t" << g_nativeOwners << "\t" << g_nativeZero << "\t"
            << g_nativeAlloc << "\t" << g_loadCalls << "\t" << g_initCalls << "\t" << g_listUnconfirmed << "\t" << g_loopRuns << "\t" << g_loopPairs << "\t" << g_loopFiltered << "\t"
            << g_loopHanded << "\t" << g_loopOpinion << "\t" << g_loopChecks << "\t" << g_diffFilter << "\t" << g_loopOff
            << "\t" << g_nativeLists << "\t" << g_loopCompared << "\t"
            << g_diffLoop << "\n";
        sb::ReplaceFileWith(*g_dir + L"\\knowledge_index.tsv", out.str());
    } catch (...) {
    }
}

DWORD WINAPI WriterThread(void*) {
    LONG64 written = -1;
    for (;;) {
        Sleep(kWriteEveryMs);
        if (EU4SB_KnowledgeIndexStats.requests != written) {
            written = EU4SB_KnowledgeIndexStats.requests;
            WriteFile();
        }
    }
}

}  // namespace

namespace sb {

void NoteKnowledgeIndexSession() noexcept {
    InterlockedIncrement(&g_session);
    InterlockedExchange(&g_cultureDirty, 1);
}

bool InstallKnowledgeIndex(anvil::Host& host, Mode mode) {
    if (mode == Mode::Off) return false;
    g_verifyOnly = mode == Mode::Verify;
    try {
        g_dir = new std::wstring(host.data_dir().wstring());
        g_index = new Index();
    } catch (...) {
        return false;
    }
    const auto V = [&host](const char* name) {
        return static_cast<std::size_t>(host.value(sym::knowledge_refresh, name));
    };
    o.religion = V("religion_offset");
    o.papacy = V("papacy_offset");
    o.activeList = V("active_list_offset");
    o.activeCount = V("active_count_offset");
    o.rows = V("rows_offset");
    o.capital = V("capital_offset");
    o.rowFlags = V("row_flags_offset");
    o.atWar = V("at_war_offset");
    o.warSet = V("war_set_offset");
    o.subsidyList = V("subsidy_list_offset");
    o.subsidyCount = V("subsidy_count_offset");
    o.list1590 = V("list_1590");
    o.list1590Count = V("list_1590_count");
    o.allyList = V("ally_list_offset");
    o.allyCount = V("ally_count_offset");
    o.list17a0 = V("list_17a0");
    o.list17a0Count = V("list_17a0_count");
    o.list1668 = V("list_1668");
    o.list1668Count = V("list_1668_count");
    o.coalitionTarget = V("coalition_target_offset");
    o.marriageList = V("marriage_list_offset");
    o.marriageCount = V("marriage_count_offset");
    o.league = V("league_offset");
    o.leagueSlot = V("league_active_slot");
    o.set1720 = V("set_1720_offset");
    o.set1738 = V("set_1738_offset");
    o.rowBits = V("row_bits_offset");
    o.owned = V("owned_offset");
    o.ownedCount = V("owned_count_offset");
    o.provinceSize = V("province_size");
    o.provinces = V("provinces_offset");
    o.primaryCulture = V("primary_culture_offset");
    o.cultureGroup = V("culture_group_offset");
    o.provinceCulture = V("province_culture_offset");
    o.coresBegin = V("cores_begin_offset");
    o.coresEnd = V("cores_end_offset");
    o.tag = V("tag_offset");
    o.claims = V("claims_offset");
    o.colonialRegion = V("colonial_region_offset");
    o.grants = V("grants_offset");
    o.countryCount = V("country_count_offset");
    o.staticData = static_cast<std::size_t>(host.value(sym::knowledge_adjacent, "static_offset"));
    o.adjacencyBegin = static_cast<std::size_t>(host.value(sym::knowledge_adjacent, "adjacency_begin_offset"));
    o.adjacencyEnd = static_cast<std::size_t>(host.value(sym::knowledge_adjacent, "adjacency_end_offset"));
    o.owner = static_cast<std::size_t>(host.value(sym::knowledge_adjacent, "owner_offset"));
    o.countryList = static_cast<std::size_t>(host.value(sym::knowledge_adjacent, "country_list_offset"));
    o.overlord = static_cast<std::size_t>(host.value(sym::knowledge_adjacent, "overlord_offset"));
    o.mapProvinces = static_cast<std::size_t>(host.value(sym::knowledge_map_province, "map_provinces_offset"));
    o.coreList = static_cast<std::size_t>(host.value(sym::knowledge_core_lists, "core_list_offset"));
    o.claimList = static_cast<std::size_t>(host.value(sym::knowledge_core_lists, "claim_list_offset"));
    o.listNext = static_cast<std::size_t>(host.value(sym::knowledge_core_lists, "list_next_offset"));
    o.provincePtrsBegin = static_cast<std::size_t>(host.value(sym::knowledge_core_lists, "province_ptrs_begin_offset"));
    o.provincePtrsEnd = static_cast<std::size_t>(host.value(sym::knowledge_core_lists, "province_ptrs_end_offset"));
    o.rowsEnd = static_cast<std::size_t>(host.value(sym::diplo_scan, "rows_end_offset"));
    o.loader = static_cast<std::size_t>(host.value(sym::diplo_scan, "loader_offset"));
    o.today = static_cast<std::size_t>(host.value(sym::knowledge_truce, "today_offset"));
    o.start = static_cast<std::size_t>(host.value(sym::knowledge_truce, "start_offset"));
    o.rowSelf = V("row_self_tag_offset");
    o.rowOther = V("row_other_tag_offset");
    o.opinionList = V("opinion_list_offset");
    o.friendBits = V("friend_bits_offset");
    g_rebelIndex = host.data(sym::knowledge_rebel_index);
    g_pirateIndex = host.data(sym::knowledge_pirate_index);
    g_nativesIndex = host.data(sym::knowledge_natives_index);
    g_opinionDb = host.data(sym::knowledge_opinion_db);
    g_friend = host.function(sym::knowledge_friend);
    g_pairsDone = reinterpret_cast<std::uintptr_t>(host.address(sym::knowledge_pairs_done));
    g_root = host.data(sym::game_root);
    g_countryDb = host.data(sym::knowledge_country_db);
    g_map = host.data(sym::knowledge_map);
    g_topOverlord = host.function(sym::knowledge_top_overlord);
    g_overseas = host.function(sym::knowledge_overseas);
    g_adjacent = host.function(sym::knowledge_adjacent);
    g_papacyData = host.function(sym::knowledge_papacy_data);
    g_walkStart = reinterpret_cast<std::uintptr_t>(host.address(sym::knowledge_walk));
    g_walkEnd = reinterpret_cast<std::uintptr_t>(host.address(sym::knowledge_walk_end));
    Undo undo;
    host.hook(g_cultureHook, sym::knowledge_set_culture, &CultureDetour);
    undo.add(g_cultureHook);
    g_setCulture = g_cultureHook.next_pointer();
    host.hook(g_ownerHook, sym::knowledge_set_owner, &OwnerDetour);
    undo.add(g_ownerHook);
    g_setOwner = g_ownerHook.next_pointer();
    host.hook(g_tagsHook, sym::knowledge_change_tags, &TagsDetour);
    undo.add(g_tagsHook);
    g_changeTags = g_tagsHook.next_pointer();
    host.hook(g_loadHook, sym::knowledge_load_state, &LoadDetour);
    undo.add(g_loadHook);
    g_loadState = g_loadHook.next_pointer();
    host.hook(g_initHook, sym::knowledge_init_game, &InitDetour);
    undo.add(g_initHook);
    g_initGame = g_initHook.next_pointer();
    g_pairSite = host.mid_hook(sym::knowledge_pair, &AtPair);
    undo.add(g_pairSite);
    g_walkSite = host.mid_hook(sym::knowledge_walk, &AtWalk);
    undo.add(g_walkSite);
    g_doneSite = host.mid_hook(sym::knowledge_pairs_done, &AtPairsDone);
    undo.add(g_doneSite);
    host.hook(g_opinionHook, sym::knowledge_opinion, &OpinionDetour);
    undo.add(g_opinionHook);
    g_opinion = g_opinionHook.next_pointer();
    g_loopSite = host.mid_hook(sym::knowledge_loop, &AtLoop);
    undo.add(g_loopSite);
    host.hook(g_refreshHook, sym::knowledge_refresh, &RefreshDetour);
    undo.add(g_refreshHook);
    g_refresh = g_refreshHook.next_pointer();
    undo.keep();
    InterlockedExchange(&EU4SB_KnowledgeIndexStats.mode, g_verifyOnly ? 2 : 1);
    InterlockedExchange(&EU4SB_KnowledgeIndexStats.initialized, 1);
    HANDLE thread = CreateThread(nullptr, 0, WriterThread, nullptr, 0, nullptr);
    if (thread != nullptr) {
        SetThreadDescription(thread, L"bellows knowledge_index writer");
        CloseHandle(thread);
    }
    Log(ANVIL_LOG_INFO, "knowledge_index: %s the knowledge refresh's walk and trivial pair bodies",
        g_verifyOnly ? "checking" : "skipping");
    return true;
}

}  // namespace sb
