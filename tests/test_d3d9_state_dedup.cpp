// d3d9_state_dedup: the shadow against a model of the device. Random streams of the renderer's state calls (index
// buffer, vertex streams, shader constants, textures and sampler states, frame boundaries) run twice: once as the
// game makes them, once with every call the shadow covers skipped. After every call both devices must hold the same
// state, and every skipped call must have been one that set only values the device already held.
#include "modules/d3d9_state_dedup_core.hpp"

#include <array>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <random>
#include <utility>

namespace {

namespace dd = sb::d3d9_dedup;

struct Device {
    const void* indices = nullptr;
    std::array<dd::Stream, dd::kStreams> streams{};
    std::map<unsigned, const void*> textures;
    std::map<std::pair<unsigned, unsigned>, std::uint32_t> samplers;
    float vs[dd::kConstRegs][4]{}, ps[dd::kConstRegs][4]{};

    bool operator==(const Device& o) const {
        if (indices != o.indices || textures != o.textures || samplers != o.samplers) return false;
        for (unsigned s = 0; s < dd::kStreams; ++s) {
            if (streams[s].buffer != o.streams[s].buffer || streams[s].offset != o.streams[s].offset ||
                streams[s].stride != o.streams[s].stride)
                return false;
        }
        return std::memcmp(vs, o.vs, sizeof vs) == 0 && std::memcmp(ps, o.ps, sizeof ps) == 0;
    }
};

const void* Ptr(std::uint32_t k) { return reinterpret_cast<const void*>(std::uintptr_t{0x1000} + k * 0x40); }

void Basics() {
    dd::Shadow s;
    assert(!s.IndicesSame(nullptr) && !s.IndicesSame(Ptr(1)));
    s.SetIndices(Ptr(1));
    assert(s.IndicesSame(Ptr(1)) && !s.IndicesSame(Ptr(2)));
    s.SetStream(3, Ptr(4), 16, 32);
    assert(s.StreamSame(3, Ptr(4), 16, 32) && !s.StreamSame(3, Ptr(4), 0, 32) && !s.StreamSame(2, Ptr(4), 16, 32));
    assert(!s.StreamSame(16, Ptr(4), 16, 32));  // out of range: never covered
    // Stages: 0..15 and 257..260 are tracked, others never covered.
    assert(dd::StageSlot(0) == 0 && dd::StageSlot(15) == 15 && dd::StageSlot(16) == -1);
    assert(dd::StageSlot(257) == 16 && dd::StageSlot(260) == 19 && dd::StageSlot(261) == -1 && dd::StageSlot(256) == -1);
    s.SetTexture(16, Ptr(5));
    assert(!s.TextureSame(16, Ptr(5)));
    s.SetTexture(258, Ptr(5));
    s.SetSampler(258, 11, 1);
    assert(s.TextureSame(258, Ptr(5)) && s.SamplerSame(258, 11, 1) && !s.SamplerSame(258, 11, 0) && !s.SamplerSame(258, 1, 1));
    s.ForgetStage(258);
    assert(!s.TextureSame(258, Ptr(5)) && !s.SamplerSame(258, 11, 1));
    // Constants: by content, never by pointer; a range past 256 forgets from its start.
    float a[4][4] = {{1, 2, 3, 4}, {5, 6, 7, 8}, {9, 10, 11, 12}, {13, 14, 15, 16}};
    s.vertex.Store(10, 4, a[0]);
    float b[4][4];
    std::memcpy(b, a, sizeof a);
    assert(s.vertex.Same(10, 4, b[0]) && s.vertex.Same(11, 2, b[1]) && !s.vertex.Same(9, 2, b[0]));
    b[3][3] = -0.0f;
    assert(!s.vertex.Same(10, 4, b[0]));
    assert(!s.vertex.Same(10, 0, a[0]));
    s.vertex.Store(250, 10, a[0]);  // past the end
    assert(s.vertex.Same(10, 4, a[0]));  // registers before 250 stay
    s.vertex.Store(12, 1, a[0]);
    s.vertex.Forget(11);
    assert(s.vertex.Same(10, 1, a[0]) && !s.vertex.Same(11, 1, a[1]));
    s.Clear();
    assert(!s.IndicesSame(Ptr(1)) && !s.StreamSame(3, Ptr(4), 16, 32) && !s.vertex.Same(10, 1, a[0]));
    // The constant wrapper's register count.
    assert(dd::ConstRegisters(-1, 0) == 0 && dd::ConstRegisters(-1, 1) == 1 && dd::ConstRegisters(-1, 16) == 4 &&
           dd::ConstRegisters(-1, 17) == 5);
    assert(dd::ConstRegisters(0, 99) == 0 && dd::ConstRegisters(1, 99) == 1 && dd::ConstRegisters(4, 99) == 1 &&
           dd::ConstRegisters(5, 99) == 2 && dd::ConstRegisters(-2, 99) == 0 && dd::ConstRegisters(-7, 99) == -1);
}

void Random(std::uint32_t seed) {
    std::mt19937 rng(seed);
    auto pick = [&](unsigned n) { return static_cast<unsigned>(rng() % n); };
    Device game, mod;
    dd::Shadow shadow;
    float pool[8][dd::kConstRegs][4];
    for (auto& block : pool)
        for (auto& r : block)
            for (float& f : r) f = static_cast<float>(pick(3));
    long skipped = 0, calls = 0;
    for (int step = 0; step < 200000; ++step) {
        const unsigned kind = pick(2000) == 0 ? 0 : 1 + pick(9);
        ++calls;
        if (kind == 0) {  // a device reset
            shadow.Clear();
        } else if (kind == 1) {  // index buffer
            const void* ib = pick(4) == 0 ? nullptr : Ptr(pick(4));
            game.indices = ib;
            if (shadow.IndicesSame(ib)) {
                ++skipped;
                assert(mod.indices == ib);
            } else {
                mod.indices = ib;
                shadow.SetIndices(ib);
            }
        } else if (kind <= 3) {  // vertex streams: a call of 1..3 slots, covered only when all are
            const unsigned first = pick(2) == 0 ? pick(15) : pick(3), n = 1 + pick(3);
            dd::Stream set[3];
            bool covered = true;
            for (unsigned i = 0; i < n; ++i) {
                set[i] = {true, Ptr(pick(2)), pick(4) == 0 ? 16u : 0u, pick(4) == 0 ? 36u : 32u};
                if (first + i < dd::kStreams) {
                    game.streams[first + i] = set[i];
                    covered = covered && shadow.StreamSame(first + i, set[i].buffer, set[i].offset, set[i].stride);
                }
            }
            if (covered) {
                ++skipped;
            } else {
                for (unsigned i = 0; i < n; ++i) {
                    if (first + i >= dd::kStreams) continue;
                    mod.streams[first + i] = set[i];
                    shadow.SetStream(first + i, set[i].buffer, set[i].offset, set[i].stride);
                }
            }
        } else if (kind <= 6) {  // constants, vertex and/or pixel
            const unsigned which = 1 + pick(3), n = 1 + pick(20);
            // Mostly a few fixed register ranges from two pools (a shader's constants), sometimes anything.
            const bool fixed = pick(4) != 0;
            const unsigned start = fixed ? 16 * pick(4) : pick(260);
            const float* data = fixed ? pool[pick(2)][start] : pool[pick(8)][pick(dd::kConstRegs - 20)];
            auto apply = [&](float (*bank)[4]) {
                for (unsigned r = 0; r < n && start + r < dd::kConstRegs; ++r) std::memcpy(bank[start + r], data + 4 * r, 16);
            };
            if (which & 1) apply(game.ps);
            if (which & 2) apply(game.vs);
            const bool covered = (!(which & 1) || shadow.pixel.Same(start, n, data)) && (!(which & 2) || shadow.vertex.Same(start, n, data));
            if (covered) {
                ++skipped;
            } else {
                if (which & 1) {
                    apply(mod.ps);
                    shadow.pixel.Store(start, n, data);
                }
                if (which & 2) {
                    apply(mod.vs);
                    shadow.vertex.Store(start, n, data);
                }
            }
        } else if (kind <= 8) {  // a texture with sRGB and maybe sampler states, on a pixel or vertex stage
            const unsigned stage = pick(4) == 0 ? (pick(2) == 0 ? pick(17) : 257 + pick(5)) : (pick(2) == 0 ? pick(3) : 257);
            const void* tex = pick(5) == 0 ? nullptr : Ptr(pick(3));
            const std::uint32_t srgb = pick(2);
            const bool withSampler = pick(2) == 0;
            std::uint32_t values[7];
            for (auto& v : values) v = pick(8) == 0 ? 1u : 0u;
            game.textures[stage] = tex;
            game.samplers[{stage, dd::kSrgbType}] = srgb;
            bool covered = shadow.TextureSame(stage, tex) && shadow.SamplerSame(stage, dd::kSrgbType, srgb);
            for (unsigned f = 0; withSampler && f < 7; ++f) {
                game.samplers[{stage, dd::kVertexSamplerFields[f].type}] = values[f];
                covered = covered && shadow.SamplerSame(stage, dd::kVertexSamplerFields[f].type, values[f]);
            }
            if (covered) {
                ++skipped;
            } else {
                mod.textures[stage] = tex;
                mod.samplers[{stage, dd::kSrgbType}] = srgb;
                shadow.SetTexture(stage, tex);
                shadow.SetSampler(stage, dd::kSrgbType, srgb);
                for (unsigned f = 0; withSampler && f < 7; ++f) {
                    mod.samplers[{stage, dd::kVertexSamplerFields[f].type}] = values[f];
                    shadow.SetSampler(stage, dd::kVertexSamplerFields[f].type, values[f]);
                }
            }
        } else if (pick(8) == 0) {  // the game's texture-and-sampler path: unknown states set, the stage forgotten
            const unsigned stage = pick(16);
            const void* tex = Ptr(pick(3));
            const unsigned type = 1 + pick(13);
            const std::uint32_t v = pick(3);
            game.textures[stage] = mod.textures[stage] = tex;
            game.samplers[{stage, type}] = mod.samplers[{stage, type}] = v;
            shadow.ForgetStage(stage);
        } else {
            const void* ib = Ptr(pick(2));
            game.indices = ib;
            if (shadow.IndicesSame(ib)) {
                ++skipped;
            } else {
                mod.indices = ib;
                shadow.SetIndices(ib);
            }
        }
        assert(game == mod);
    }
    std::printf("seed %u: %ld calls, %ld skipped (%.1f %%)\n", seed, calls, skipped, 100.0 * skipped / calls);
    std::fflush(stdout);
    assert(skipped > calls / 10);  // the model skips often enough for the skips to be tested
}

}  // namespace

int main() {
    Basics();
    for (std::uint32_t seed : {1u, 2u, 3u, 0xC0FFEEu}) Random(seed);
    std::puts("d3d9_state_dedup: ok");
    return 0;
}
