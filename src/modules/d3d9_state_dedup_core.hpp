#pragma once

// d3d9_state_dedup: the parts that do not touch the game or a device, so that tests/test_d3d9_state_dedup.cpp can
// run them.
//
// The game sets the D3D9 device's state through a few wrappers of its renderer (index buffer 0x16D70D0, vertex
// buffers 0x16D6890, shader constants 0x16D71B0, textures 0x16D8560). Each call issues its device calls whether the
// device already holds that state or not. The module keeps a shadow of what these wrappers applied since the last
// Present or Reset, and skips a wrapper call when every device call it would make sets a value the shadow already
// holds. A call it does not skip runs the game's wrapper, and the shadow then takes the values that call applied.
//
// The shadow holds only values the device itself holds a reference to (a bound buffer or texture cannot be freed,
// so its address cannot be reused while it is in the shadow) and copies of constants (compared by content, never by
// pointer).

#include <array>
#include <cstdint>
#include <cstring>

namespace sb::d3d9_dedup {

constexpr unsigned kStreams = 16;      // D3D9 vertex streams
constexpr unsigned kPixelStages = 16;  // D3D9 pixel samplers 0..15
constexpr unsigned kVertexStage0 = 257;  // D3DVERTEXTEXTURESAMPLER0
constexpr unsigned kVertexStages = 4;    // 257..260
constexpr unsigned kStages = kPixelStages + kVertexStages;
constexpr unsigned kConstRegs = 256;   // vertex shader float constants (pixel shaders use up to 224)
constexpr unsigned kSamplerTypes = 14; // D3DSAMPLERSTATETYPE 1..13 (index = type)

// The shadow slot of a D3D9 sampler stage, or -1 for a stage the shadow does not track.
inline int StageSlot(unsigned stage) noexcept {
    if (stage < kPixelStages) return static_cast<int>(stage);
    if (stage >= kVertexStage0 && stage < kVertexStage0 + kVertexStages) return static_cast<int>(kPixelStages + stage - kVertexStage0);
    return -1;
}

struct Stream {
    bool valid = false;
    const void* buffer = nullptr;
    std::uint32_t offset = 0, stride = 0;
};

struct Stage {
    bool textureValid = false;
    const void* texture = nullptr;
    std::uint32_t samplerValid = 0;  // bit t: samplers[t] is known
    std::array<std::uint32_t, kSamplerTypes> samplers{};
};

// One bank of float4 shader constants (vertex or pixel).
struct ConstBank {
    std::array<std::uint64_t, kConstRegs / 64> valid{};
    alignas(16) float regs[kConstRegs][4]{};

    // True when registers [start, start + count) are all known and equal `data` (count float4).
    bool Same(unsigned start, unsigned count, const float* data) const noexcept {
        if (count == 0 || start >= kConstRegs || count > kConstRegs - start) return false;
        for (unsigned r = start; r < start + count; ++r) {
            if (((valid[r / 64] >> (r % 64)) & 1) == 0) return false;
        }
        return std::memcmp(regs[start], data, std::size_t{count} * 16) == 0;
    }
    // After a call that set the registers: the shadow takes them, or forgets them when out of range.
    void Store(unsigned start, unsigned count, const float* data) noexcept {
        if (start >= kConstRegs) return;
        if (count > kConstRegs - start) {
            Forget(start);  // the device was given registers past the shadow
            return;
        }
        std::memcpy(regs[start], data, std::size_t{count} * 16);
        for (unsigned r = start; r < start + count; ++r) valid[r / 64] |= std::uint64_t{1} << (r % 64);
    }
    // A call the module did not follow: registers from start on are unknown.
    void Forget(unsigned start) noexcept {
        for (unsigned r = start; r < kConstRegs; ++r) valid[r / 64] &= ~(std::uint64_t{1} << (r % 64));
    }
    void Clear() noexcept { valid.fill(0); }
};

struct Shadow {
    bool indicesValid = false;
    const void* indices = nullptr;
    std::array<Stream, kStreams> streams{};
    std::array<Stage, kStages> stages{};
    ConstBank vertex, pixel;

    void Clear() noexcept {
        indicesValid = false;
        for (Stream& s : streams) s.valid = false;
        for (Stage& s : stages) {
            s.textureValid = false;
            s.samplerValid = 0;
        }
        vertex.Clear();
        pixel.Clear();
    }

    bool IndicesSame(const void* ib) const noexcept { return indicesValid && indices == ib; }
    void SetIndices(const void* ib) noexcept {
        indicesValid = true;
        indices = ib;
    }

    bool StreamSame(unsigned slot, const void* vb, std::uint32_t offset, std::uint32_t stride) const noexcept {
        if (slot >= kStreams) return false;
        const Stream& s = streams[slot];
        return s.valid && s.buffer == vb && s.offset == offset && s.stride == stride;
    }
    void SetStream(unsigned slot, const void* vb, std::uint32_t offset, std::uint32_t stride) noexcept {
        if (slot >= kStreams) return;
        streams[slot] = {true, vb, offset, stride};
    }

    bool TextureSame(unsigned stage, const void* tex) const noexcept {
        const int i = StageSlot(stage);
        return i >= 0 && stages[i].textureValid && stages[i].texture == tex;
    }
    void SetTexture(unsigned stage, const void* tex) noexcept {
        const int i = StageSlot(stage);
        if (i < 0) return;
        stages[i].textureValid = true;
        stages[i].texture = tex;
    }
    bool SamplerSame(unsigned stage, unsigned type, std::uint32_t value) const noexcept {
        const int i = StageSlot(stage);
        if (i < 0 || type >= kSamplerTypes) return false;
        return ((stages[i].samplerValid >> type) & 1) != 0 && stages[i].samplers[type] == value;
    }
    void SetSampler(unsigned stage, unsigned type, std::uint32_t value) noexcept {
        const int i = StageSlot(stage);
        if (i < 0 || type >= kSamplerTypes) return;
        stages[i].samplerValid |= 1u << type;
        stages[i].samplers[type] = value;
    }
    // A call the module cannot follow (the game's own texture-and-sampler path): the stage is unknown again.
    void ForgetStage(unsigned stage) noexcept {
        const int i = StageSlot(stage);
        if (i < 0) return;
        stages[i].textureValid = false;
        stages[i].samplerValid = 0;
    }
};

// The number of float4 registers the constant-buffer wrapper passes: (size + 3) / 4 of the buffer's float count when
// the count argument is -1, else (count + 3) / 4 with the game's signed division (rounds toward zero).
inline int ConstRegisters(std::int32_t countArg, std::uint32_t bufferFloats) noexcept {
    if (countArg == -1) return static_cast<int>((bufferFloats + 3u) >> 2);
    const std::int32_t a = countArg + 3;
    return a / 4;
}

// The sampler state types the vertex-texture path sets from a sampler, in the game's order, with the byte offset
// of each value in the game's sampler object (the wrapper's disassembly).
struct SamplerField {
    unsigned type;
    unsigned offset;
};
constexpr std::array<SamplerField, 7> kVertexSamplerFields = {{
    {1, 0x14},   // D3DSAMP_ADDRESSU
    {2, 0x18},   // D3DSAMP_ADDRESSV
    {5, 0x20},   // D3DSAMP_MAGFILTER
    {7, 0x1C},   // D3DSAMP_MIPFILTER
    {6, 0x24},   // D3DSAMP_MINFILTER
    {8, 0x0C},   // D3DSAMP_MIPMAPLODBIAS
    {10, 0x10},  // D3DSAMP_MAXANISOTROPY
}};
constexpr unsigned kSrgbType = 11;  // D3DSAMP_SRGBTEXTURE

}  // namespace sb::d3d9_dedup
