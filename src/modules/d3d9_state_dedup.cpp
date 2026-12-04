// d3d9_state_dedup (prototype, off by default): skips the renderer's D3D9 state calls that set what the device
// already holds (d3d9_state_dedup_core.hpp has the argument).
//
// Hooks (the entries of the renderer's D3D9 wrappers, all with a pinned hash):
//   0x16D70D0 index buffer: SetIndices, then the context's index field (+0x104) from the buffer (+0x8);
//   0x16D6890 vertex buffers: SetStreamSource per non-null buffer, the stride from the strides array or the buffer
//     (+0x8), and for slot 0 the context's vertex field (+0x100) from the buffer (+0xC);
//   0x16D71B0 shader constants: SetPixelShaderConstantF (stage bit 1) and SetVertexShaderConstantF (stage bit 2);
//   0x16D8560 textures: pixel stages SetTexture and the sRGB sampler state, or the game's texture-and-sampler path
//     (0x16D8360) when a stage's sampler changes; vertex stages SetTexture, sRGB and seven sampler states;
//   0x16D4DB0 Present and 0x16D4A40 Reset: the shadow is cleared before each, so it never spans two frames.
//
// "on" skips a wrapper call when every device call it would make is already in the shadow, and still writes the
// wrapper's own context fields. A call it does not skip runs the game's wrapper and the shadow takes what it set. Every
// 256th skip is checked against the device's own state (Get*); a difference puts every call back to the game for the
// rest of the session. "verify" (Check: D3D9 state dedup) skips nothing: it runs every call, checks every call "on"
// would skip against the device before it runs, and counts.
//
// The device is the context's (+0x8); it is created without D3DCREATE_PUREDEVICE (0x16D8ED0 passes 0x44), so its
// Get* calls answer. The shadow follows one thread: the last one to call Present or Reset (the loading screen renders
// on another thread than the game). A call from any other thread goes to the game, and the owner clears the shadow
// before its next call. The game does not set state from two threads at once (each would undo the other's state before
// its draw), so a call of the owner never runs while another thread's changes the device.
#include "modules.hpp"
#include "../file_write.hpp"
#include "d3d9_state_dedup_core.hpp"

#include <d3d9.h>

#include <sstream>
#include <string>

extern "C" {
// requests = wrapper calls, hits = calls skipped ("on"), misses = calls the shadow covered that ran anyway ("verify",
// or a check that disagreed),
// verifications = skips checked against the device, mismatches = checks where the device held another state,
// skips = calls left to the game (module stopped, another thread, a state it cannot follow), cacheDisabled = 1 once
// stopped, mode = 1 on / 2 verify.
__declspec(dllexport) sb::Stats EU4SB_D3d9StateDedupStats = SB_STATS_INIT;
}

namespace {

namespace dd = sb::d3d9_dedup;

anvil::HookOf<sym::d3d9_set_index_buffer> g_ibHook;
anvil::HookOf<sym::d3d9_set_vertex_buffers> g_vbHook;
anvil::HookOf<sym::d3d9_set_constant_buffer> g_cbHook;
anvil::HookOf<sym::d3d9_set_textures> g_texHook;
anvil::HookOf<sym::d3d9_present> g_presentHook;
anvil::HookOf<sym::d3d9_reset> g_resetHook;
decltype(g_ibHook.next_pointer()) g_ib = nullptr;
decltype(g_vbHook.next_pointer()) g_vb = nullptr;
decltype(g_cbHook.next_pointer()) g_cb = nullptr;
decltype(g_texHook.next_pointer()) g_tex = nullptr;
decltype(g_presentHook.next_pointer()) g_present = nullptr;
decltype(g_resetHook.next_pointer()) g_reset = nullptr;

// Offsets in the game's objects, pinned by the wrappers' hashes (symbols.toml names each).
constexpr std::size_t kDevice = 0x8;           // master context: IDirect3DDevice9*
constexpr std::size_t kIndexField = 0x104;     // master context: written from the index buffer's +0x8
constexpr std::size_t kVertexField = 0x100;    // master context: written from slot 0's buffer +0xC
constexpr std::size_t kDefaultTexture = 0xF8;  // master context: the texture used for a null entry
constexpr std::size_t kSamplerCache = 0x140;   // master context: the pixel stages' last sampler, 8 bytes a stage
constexpr std::size_t kIbIndexValue = 0x8, kVbStride = 0x8, kVbVertexValue = 0xC;
constexpr std::size_t kTexSrgb = 0x8;          // texture object: the sRGB byte
constexpr std::size_t kSamplerStage = 0x8;     // sampler object: its stage

enum Wrapper { kIb, kVb, kCb, kTex, kWrappers };
const char* const kNames[kWrappers] = {"index_buffer", "vertex_buffers", "constants", "textures"};
struct PerWrapper {
    volatile LONG64 calls = 0, skippable = 0, skipped = 0, checked = 0, mismatches = 0, deviceCalls = 0,
                    redundantDeviceCalls = 0;
};
PerWrapper g_per[kWrappers];
volatile LONG64 g_frames = 0, g_resets = 0, g_otherThread = 0;

dd::Shadow* g_shadow = nullptr;
IDirect3DDevice9* g_device = nullptr;  // the device the shadow describes
volatile LONG g_thread = 0;   // the thread whose calls the shadow follows: the last one to call Present or Reset
volatile LONG g_foreign = 0;  // another thread's call changed the device: the owner clears the shadow first
volatile LONG64 g_handovers = 0;
bool g_verifyOnly = false;
LONG g_sample = 0;
constexpr LONG kCheckEvery = 256;
std::wstring* g_dir = nullptr;
constexpr DWORD kWriteEveryMs = 5000;

// The per-call counters are written by the owning thread only (another thread's calls return before them), so a
// plain add is enough; the writer thread's 64-bit reads may lag. An interlocked add per call would cost more than a skip saves.
inline void Bump(volatile LONG64* value, LONG64 by = 1) noexcept { *value = *value + by; }

template <class T>
inline T At(const void* base, std::size_t offset) noexcept {
    return *reinterpret_cast<const T*>(static_cast<const unsigned char*>(base) + offset);
}
template <class T>
inline void Put(void* base, std::size_t offset, T value) noexcept {
    *reinterpret_cast<T*>(static_cast<unsigned char*>(base) + offset) = value;
}

// The master context and its device for a wrapper call, or null when the module leaves the call to the game.
unsigned char* Master(void* context) noexcept {
    sb::Stats& st = EU4SB_D3d9StateDedupStats;
    if (st.cacheDisabled != 0 || context == nullptr) return nullptr;
    auto* master = *static_cast<unsigned char**>(context);
    if (master == nullptr) return nullptr;
    const LONG self = static_cast<LONG>(GetCurrentThreadId());
    const LONG owner = InterlockedCompareExchange(&g_thread, self, 0);
    if (owner != 0 && owner != self) {
        // Another thread's call goes to the game; the owner forgets the whole shadow before its next call.
        sb::Increment(&g_otherThread);
        InterlockedExchange(&g_foreign, 1);
        return nullptr;
    }
    if (g_foreign != 0 && InterlockedExchange(&g_foreign, 0) != 0) g_shadow->Clear();
    auto* device = At<IDirect3DDevice9*>(master, kDevice);
    if (device == nullptr) return nullptr;
    if (device != g_device) {
        g_device = device;
        g_shadow->Clear();
    }
    return master;
}

// Whether this skip is checked against the device: every one in "verify", every 256th in "on".
bool CheckThis() noexcept { return g_verifyOnly || ++g_sample % kCheckEvery == 0; }

// A check found the device holding another state than the shadow.
void Mismatch(Wrapper w) noexcept {
    Bump(&g_per[w].mismatches);
    Bump(&EU4SB_D3d9StateDedupStats.mismatches);
    if (!g_verifyOnly && InterlockedExchange(&EU4SB_D3d9StateDedupStats.cacheDisabled, 1) == 0)
        sb::Log(ANVIL_LOG_WARNING, "d3d9_state_dedup: the device held another %s state than the module's; back to the game's code",
                kNames[w]);
}

// Counts a call the shadow fully covers and says whether to skip it ("on" and the check, when made, agreed).
bool Skippable(Wrapper w, bool checked, bool agreed) noexcept {
    Bump(&g_per[w].skippable);
    if (checked) {
        Bump(&g_per[w].checked);
        Bump(&EU4SB_D3d9StateDedupStats.verifications);
        if (!agreed) Mismatch(w);
    }
    if (g_verifyOnly || !agreed || EU4SB_D3d9StateDedupStats.cacheDisabled != 0) {
        Bump(&EU4SB_D3d9StateDedupStats.misses);
        return false;
    }
    Bump(&g_per[w].skipped);
    Bump(&EU4SB_D3d9StateDedupStats.hits);
    return true;
}

void Counted(Wrapper w, unsigned deviceCalls, unsigned redundant) noexcept {
    Bump(&g_per[w].calls);
    Bump(&EU4SB_D3d9StateDedupStats.requests);
    Bump(&g_per[w].deviceCalls, deviceCalls);
    Bump(&g_per[w].redundantDeviceCalls, redundant);
}

// --- index buffer ---------------------------------------------------------------------------------------------

void IndexDetour(void* context, void* buffer) {
    unsigned char* master = buffer != nullptr ? Master(context) : nullptr;
    if (master == nullptr) {
        if (buffer != nullptr) Bump(&EU4SB_D3d9StateDedupStats.skips);
        g_ib(context, buffer);
        return;
    }
    auto* native = At<IDirect3DIndexBuffer9*>(buffer, 0);
    const bool same = g_shadow->IndicesSame(native);
    Counted(kIb, 1, same ? 1 : 0);
    if (same) {
        bool agreed = true;
        const bool checked = CheckThis();
        if (checked) {
            IDirect3DIndexBuffer9* now = nullptr;
            if (FAILED(g_device->GetIndices(&now))) now = nullptr;
            agreed = now == native;
            if (now != nullptr) now->Release();
        }
        if (Skippable(kIb, checked, agreed)) {
            Put<std::uint32_t>(master, kIndexField, At<std::uint32_t>(buffer, kIbIndexValue));
            return;
        }
    }
    g_ib(context, buffer);
    g_shadow->SetIndices(native);
}

// --- vertex buffers -------------------------------------------------------------------------------------------

void VertexDetour(void* context, unsigned int count, void** buffers, unsigned int firstSlot, const unsigned int* offsets,
                  const unsigned int* strides) {
    unsigned char* master = count != 0 ? Master(context) : nullptr;
    if (master == nullptr || buffers == nullptr) {
        if (count != 0) Bump(&EU4SB_D3d9StateDedupStats.skips);
        g_vb(context, count, buffers, firstSlot, offsets, strides);
        return;
    }
    unsigned calls = 0, redundant = 0;
    for (unsigned i = 0; i < count; ++i) {
        const void* vb = buffers[i];
        if (vb == nullptr || At<const void*>(vb, 0) == nullptr) continue;
        ++calls;
        const std::uint32_t offset = offsets != nullptr ? offsets[i] : 0;
        const std::uint32_t stride = strides != nullptr ? strides[i] : At<std::uint32_t>(vb, kVbStride);
        if (g_shadow->StreamSame(firstSlot + i, At<const void*>(vb, 0), offset, stride)) ++redundant;
    }
    Counted(kVb, calls, redundant);
    if (calls != 0 && redundant == calls) {
        bool agreed = true;
        const bool checked = CheckThis();
        if (checked) {
            for (unsigned i = 0; i < count && agreed; ++i) {
                const void* vb = buffers[i];
                if (vb == nullptr || At<const void*>(vb, 0) == nullptr) continue;
                IDirect3DVertexBuffer9* now = nullptr;
                UINT offset = 0, stride = 0;
                if (FAILED(g_device->GetStreamSource(firstSlot + i, &now, &offset, &stride))) now = nullptr;
                agreed = now == At<const void*>(vb, 0) && offset == (offsets != nullptr ? offsets[i] : 0) &&
                         stride == (strides != nullptr ? strides[i] : At<std::uint32_t>(vb, kVbStride));
                if (now != nullptr) now->Release();
            }
        }
        if (Skippable(kVb, checked, agreed)) {
            // The wrapper's only write besides the device: slot 0's field, when the call sets slot 0.
            if (firstSlot == 0 && buffers[0] != nullptr && At<const void*>(buffers[0], 0) != nullptr)
                Put<std::uint32_t>(master, kVertexField, At<std::uint32_t>(buffers[0], kVbVertexValue));
            return;
        }
    }
    g_vb(context, count, buffers, firstSlot, offsets, strides);
    for (unsigned i = 0; i < count; ++i) {
        const void* vb = buffers[i];
        if (vb == nullptr || At<const void*>(vb, 0) == nullptr) continue;
        g_shadow->SetStream(firstSlot + i, At<const void*>(vb, 0), offsets != nullptr ? offsets[i] : 0,
                            strides != nullptr ? strides[i] : At<std::uint32_t>(vb, kVbStride));
    }
}

// --- shader constants -----------------------------------------------------------------------------------------

void ConstantDetour(void* context, void* buffer, int stages, unsigned int unused, unsigned int firstRegister, int count) {
    unsigned char* master = buffer != nullptr ? Master(context) : nullptr;
    const int n = buffer != nullptr ? dd::ConstRegisters(count, At<std::uint32_t>(buffer, 0)) : 0;
    const auto* data = buffer != nullptr ? At<const float*>(buffer, 8) : nullptr;
    const bool ps = (stages & 1) != 0, vs = (stages & 2) != 0;
    if (master == nullptr || n <= 0 || data == nullptr || (!ps && !vs)) {
        if (buffer != nullptr) Bump(&EU4SB_D3d9StateDedupStats.skips);
        g_cb(context, buffer, stages, unused, firstRegister, count);
        if (master != nullptr) {
            // Not followed: forget what the call may have set.
            if (ps) g_shadow->pixel.Forget(firstRegister);
            if (vs) g_shadow->vertex.Forget(firstRegister);
        }
        return;
    }
    const auto un = static_cast<unsigned>(n);
    const bool psSame = !ps || g_shadow->pixel.Same(firstRegister, un, data);
    const bool vsSame = !vs || g_shadow->vertex.Same(firstRegister, un, data);
    Counted(kCb, (ps ? 1 : 0) + (vs ? 1 : 0), (ps && psSame ? 1 : 0) + (vs && vsSame ? 1 : 0));
    if (psSame && vsSame) {
        bool agreed = true;
        const bool checked = CheckThis();
        if (checked) {
            alignas(16) float now[dd::kConstRegs][4];
            if (ps) agreed = SUCCEEDED(g_device->GetPixelShaderConstantF(firstRegister, now[0], un)) &&
                             std::memcmp(now, data, std::size_t{un} * 16) == 0;
            if (vs && agreed) agreed = SUCCEEDED(g_device->GetVertexShaderConstantF(firstRegister, now[0], un)) &&
                                       std::memcmp(now, data, std::size_t{un} * 16) == 0;
        }
        if (Skippable(kCb, checked, agreed)) return;
    }
    g_cb(context, buffer, stages, unused, firstRegister, count);
    if (ps) g_shadow->pixel.Store(firstRegister, un, data);
    if (vs) g_shadow->vertex.Store(firstRegister, un, data);
}

// --- textures -------------------------------------------------------------------------------------------------

struct TexCall {
    unsigned stage;
    const void* texture;  // the native texture, possibly null
    std::uint32_t srgb;
    const void* sampler;  // vertex path: the sampler whose seven states it sets, or null
};

// The texture wrapper's device calls for one stage entry, as the game makes them. Returns false when the entry takes
// the game's texture-and-sampler path (a pixel stage whose sampler changes), which the module does not follow.
bool Entry(unsigned char* master, void** textures, void** samplers, unsigned i, unsigned firstStage, bool vertex,
           TexCall& out) noexcept {
    const void* sampler = samplers != nullptr ? samplers[i] : nullptr;
    unsigned stage = firstStage + i;
    if (sampler != nullptr) stage = At<std::uint32_t>(sampler, kSamplerStage);
    const void* tex = textures[i];
    if (tex == nullptr) tex = At<const void*>(master, kDefaultTexture);
    if (!vertex && sampler != nullptr && sampler != At<const void*>(master, kSamplerCache + 8 * std::size_t{stage}))
        return false;
    out.stage = vertex ? stage + dd::kVertexStage0 : stage;
    out.texture = tex != nullptr ? At<const void*>(tex, 0) : nullptr;
    out.srgb = tex != nullptr && At<std::uint8_t>(tex, kTexSrgb) != 0 ? 1u : 0u;
    out.sampler = vertex ? sampler : nullptr;
    return true;
}

unsigned Redundant(const TexCall& c, unsigned& calls) noexcept {
    unsigned same = 0;
    calls += 2;
    same += g_shadow->TextureSame(c.stage, c.texture) ? 1 : 0;
    same += g_shadow->SamplerSame(c.stage, dd::kSrgbType, c.srgb) ? 1 : 0;
    if (c.sampler != nullptr) {
        for (const auto& f : dd::kVertexSamplerFields) {
            ++calls;
            same += g_shadow->SamplerSame(c.stage, f.type, At<std::uint32_t>(c.sampler, f.offset)) ? 1 : 0;
        }
    }
    return same;
}

bool DeviceHolds(const TexCall& c) noexcept {
    IDirect3DBaseTexture9* now = nullptr;
    if (FAILED(g_device->GetTexture(c.stage, &now))) return false;
    const bool texOk = now == c.texture;
    if (now != nullptr) now->Release();
    if (!texOk) return false;
    DWORD v = 0;
    if (FAILED(g_device->GetSamplerState(c.stage, static_cast<D3DSAMPLERSTATETYPE>(dd::kSrgbType), &v)) || v != c.srgb) return false;
    if (c.sampler != nullptr) {
        for (const auto& f : dd::kVertexSamplerFields) {
            if (FAILED(g_device->GetSamplerState(c.stage, static_cast<D3DSAMPLERSTATETYPE>(f.type), &v)) ||
                v != At<std::uint32_t>(c.sampler, f.offset))
                return false;
        }
    }
    return true;
}

void Store(const TexCall& c) noexcept {
    g_shadow->SetTexture(c.stage, c.texture);
    g_shadow->SetSampler(c.stage, dd::kSrgbType, c.srgb);
    if (c.sampler != nullptr) {
        for (const auto& f : dd::kVertexSamplerFields) g_shadow->SetSampler(c.stage, f.type, At<std::uint32_t>(c.sampler, f.offset));
    }
}

constexpr unsigned kMaxEntries = 32;

void TextureDetour(void* context, unsigned int count, void** textures, int stages, unsigned int firstStage, void** samplers) {
    unsigned char* master = count != 0 ? Master(context) : nullptr;
    const bool ps = (stages & 1) != 0, vs = (stages & 2) != 0;
    if (master == nullptr || textures == nullptr || count > kMaxEntries || (!ps && !vs)) {
        if (count != 0) Bump(&EU4SB_D3d9StateDedupStats.skips);
        g_tex(context, count, textures, stages, firstStage, samplers);
        if (master != nullptr) g_shadow->Clear();  // not followed: forget every stage
        return;
    }
    TexCall entries[2 * kMaxEntries];
    unsigned n = 0, calls = 0, redundant = 0;
    bool followed = true;
    for (int pass = 0; pass < 2 && followed; ++pass) {
        const bool vertex = pass == 1;
        if (vertex ? !vs : !ps) continue;
        for (unsigned i = 0; i < count; ++i) {
            if (!Entry(master, textures, samplers, i, firstStage, vertex, entries[n])) {
                followed = false;
                break;
            }
            redundant += Redundant(entries[n], calls);
            ++n;
        }
    }
    if (!followed) {
        // A pixel stage's sampler changes: the game's own path sets texture and sampler states the module does not
        // follow, so the call runs as it is and every stage it names is forgotten.
        Counted(kTex, 0, 0);
        Bump(&EU4SB_D3d9StateDedupStats.skips);
        g_tex(context, count, textures, stages, firstStage, samplers);
        for (unsigned i = 0; i < count; ++i) {
            const void* sampler = samplers != nullptr ? samplers[i] : nullptr;
            const unsigned stage = sampler != nullptr ? At<std::uint32_t>(sampler, kSamplerStage) : firstStage + i;
            if (ps) g_shadow->ForgetStage(stage);
            if (vs) g_shadow->ForgetStage(stage + dd::kVertexStage0);
        }
        return;
    }
    Counted(kTex, calls, redundant);
    if (calls != 0 && redundant == calls) {
        bool agreed = true;
        const bool checked = CheckThis();
        if (checked) {
            for (unsigned k = 0; k < n && agreed; ++k) agreed = DeviceHolds(entries[k]);
        }
        if (Skippable(kTex, checked, agreed)) return;  // a covered call writes nothing of the game's
    }
    g_tex(context, count, textures, stages, firstStage, samplers);
    for (unsigned k = 0; k < n; ++k) Store(entries[k]);
}

// --- frame boundaries -----------------------------------------------------------------------------------------

// A frame boundary: the calling thread owns the shadow from here on (the loading screen renders on another thread
// than the game), and the shadow starts empty.
void FrameBoundary() noexcept {
    if (g_shadow == nullptr) return;
    const LONG self = static_cast<LONG>(GetCurrentThreadId());
    if (InterlockedExchange(&g_thread, self) != self) sb::Increment(&g_handovers);
    InterlockedExchange(&g_foreign, 0);
    g_shadow->Clear();
}

bool PresentDetour(void* master) {
    sb::Increment(&g_frames);
    FrameBoundary();
    return g_present(master);
}

bool ResetDetour(void* master) {
    sb::Increment(&g_resets);
    FrameBoundary();
    const bool ok = g_reset(master);
    FrameBoundary();
    return ok;
}

void WriteFile() {
    try {
        std::ostringstream out;
        out << "wrapper\tcalls\tcovered\tskipped\tchecked\tmismatches\tdevice_calls\tredundant_device_calls\n";
        for (int w = 0; w < kWrappers; ++w) {
            const PerWrapper& p = g_per[w];
            out << kNames[w] << "\t" << p.calls << "\t" << p.skippable << "\t" << p.skipped << "\t" << p.checked << "\t"
                << p.mismatches << "\t" << p.deviceCalls << "\t" << p.redundantDeviceCalls << "\n";
        }
        const sb::Stats& s = EU4SB_D3d9StateDedupStats;
        out << "# frames\t" << g_frames << "\tresets\t" << g_resets << "\tleft_to_game\t" << s.skips << "\tother_thread\t"
            << g_otherThread << "\thandovers\t" << g_handovers << "\tstopped\t" << s.cacheDisabled << "\tmode\t" << (g_verifyOnly ? "verify" : "on") << "\n";
        sb::ReplaceFileWith(*g_dir + L"\\d3d9_state_dedup.tsv", out.str());
    } catch (...) {
    }
}

DWORD WINAPI WriterThread(void*) {
    LONG64 written = -1;
    for (;;) {
        Sleep(kWriteEveryMs);
        const LONG64 now = EU4SB_D3d9StateDedupStats.requests + g_frames;
        if (now != written) {
            written = now;
            WriteFile();
        }
    }
}

}  // namespace

namespace sb {

bool InstallD3d9StateDedup(anvil::Host& host, Mode mode) {
    if (mode == Mode::Off) return false;
    g_verifyOnly = mode == Mode::Verify;
    try {
        g_dir = new std::wstring(host.data_dir().wstring());
        g_shadow = new dd::Shadow();
    } catch (...) {
        return false;
    }
    Undo undo;
    host.hook(g_presentHook, sym::d3d9_present, &PresentDetour);
    undo.add(g_presentHook);
    g_present = g_presentHook.next_pointer();
    host.hook(g_resetHook, sym::d3d9_reset, &ResetDetour);
    undo.add(g_resetHook);
    g_reset = g_resetHook.next_pointer();
    host.hook(g_ibHook, sym::d3d9_set_index_buffer, &IndexDetour);
    undo.add(g_ibHook);
    g_ib = g_ibHook.next_pointer();
    host.hook(g_vbHook, sym::d3d9_set_vertex_buffers, &VertexDetour);
    undo.add(g_vbHook);
    g_vb = g_vbHook.next_pointer();
    host.hook(g_cbHook, sym::d3d9_set_constant_buffer, &ConstantDetour);
    undo.add(g_cbHook);
    g_cb = g_cbHook.next_pointer();
    host.hook(g_texHook, sym::d3d9_set_textures, &TextureDetour);
    undo.add(g_texHook);
    g_tex = g_texHook.next_pointer();
    undo.keep();
    InterlockedExchange(&EU4SB_D3d9StateDedupStats.mode, g_verifyOnly ? 2 : 1);
    InterlockedExchange(&EU4SB_D3d9StateDedupStats.initialized, 1);
    HANDLE thread = CreateThread(nullptr, 0, WriterThread, nullptr, 0, nullptr);
    if (thread != nullptr) {
        SetThreadDescription(thread, L"bellows d3d9_state_dedup writer");
        CloseHandle(thread);
    }
    Log(ANVIL_LOG_INFO, "d3d9_state_dedup: %s the renderer's repeated D3D9 state calls",
        g_verifyOnly ? "checking (nothing skipped)" : "skipping");
    return true;
}

void ReportD3d9StateDedup() {
    if (g_dir != nullptr && EU4SB_D3d9StateDedupStats.initialized != 0) WriteFile();
}

}  // namespace sb
