#include "cairn/nv2a_pgraph.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <span>

#include "cairn/display.hpp"
#include "cairn/guest_memory.hpp"

namespace cairn {

namespace {

constexpr std::size_t kSurfacePixels =
    static_cast<std::size_t>(kNv2aPgraphWidth) * static_cast<std::size_t>(kNv2aPgraphHeight);

inline float bitsToFloat(std::uint32_t bits) noexcept {
    float value = 0.0F;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

inline float clamp01(float value) noexcept {
    if (!(value == value)) {  // NaN
        return 0.0F;
    }
    if (value < 0.0F) {
        return 0.0F;
    }
    if (value > 1.0F) {
        return 1.0F;
    }
    return value;
}

inline std::uint8_t floatToByte(float value) noexcept {
    return static_cast<std::uint8_t>(clamp01(value) * 255.0F + 0.5F);
}

inline float byteToUnit(std::uint32_t value) noexcept {
    return static_cast<float>(value & 0xFFU) / 255.0F;
}


// ---------------------------------------------------------------------------
// Phase-14 NV2A vertex program (transform program) interpreter.
// Instruction encoding and opcode semantics follow the public NV2A transform
// program format (nv2a_vsh_cpu / xemu, public domain + MIT Mesa-derived
// layout). Only the 4-word token decoder and the scalar/vector ops needed by
// real game/sample shaders are implemented here.
// ---------------------------------------------------------------------------
enum VshOpcode {
    kVshNop = 0, kVshMov, kVshMul, kVshAdd, kVshMad, kVshDp3, kVshDph, kVshDp4, kVshDst,
    kVshMin, kVshMax, kVshSlt, kVshSge, kVshArl, kVshRcp, kVshRcc, kVshRsq, kVshExp,
    kVshLog, kVshLit
};

enum VshRegType { kVshRegNone = 0, kVshRegTemp, kVshRegInput, kVshRegOutput, kVshRegContext, kVshRegAddress };

struct VshInput {
    int type = kVshRegNone;
    int index = 0;
    std::uint8_t swizzle[4] = {0, 1, 2, 3};
    bool negate = false;
    bool relative = false;
};

struct VshOutput {
    int type = kVshRegNone;
    int index = 0;
    std::uint32_t writemask = 0;
};

struct VshOperation {
    int opcode = kVshNop;
    VshOutput outputs[2];
    VshInput inputs[3];
};

inline std::uint32_t vshField(const std::uint32_t* t, int word, int start, int size) noexcept {
    return (t[word] >> start) & ((size >= 32) ? 0xFFFFFFFFU : ((1U << size) - 1U));
}

void vshParseStep(const std::uint32_t* t, VshOperation& mac, VshOperation& ilu, bool& isFinal) noexcept {
    static const int kMacMap[16] = {kVshNop, kVshMov, kVshMul, kVshAdd, kVshMad, kVshDp3, kVshDph,
                                    kVshDp4, kVshDst, kVshMin, kVshMax, kVshSlt, kVshSge, kVshArl,
                                    kVshNop, kVshNop};
    static const int kIluMap[8] = {kVshNop, kVshMov, kVshRcp, kVshRcc, kVshRsq, kVshExp, kVshLog,
                                   kVshLit};
    mac = VshOperation{};
    ilu = VshOperation{};
    mac.opcode = kMacMap[vshField(t, 1, 21, 4)];
    ilu.opcode = kIluMap[vshField(t, 1, 25, 3)];
    isFinal = (t[3] & 1U) != 0U;
    if (mac.opcode == kVshNop && ilu.opcode == kVshNop) {
        return;
    }
    const std::uint32_t outTemp = vshField(t, 3, 20, 4);
    const std::uint32_t iluMask = vshField(t, 3, 16, 4);
    const std::uint32_t macMask = vshField(t, 3, 24, 4);
    const std::uint32_t outMask = vshField(t, 3, 12, 4);
    if (macMask != 0U) {
        mac.outputs[0] = VshOutput{kVshRegTemp, static_cast<int>(outTemp), macMask};
    }
    if (iluMask != 0U) {
        ilu.outputs[0] = VshOutput{kVshRegTemp, (mac.opcode != kVshNop) ? 1 : static_cast<int>(outTemp),
                                   iluMask};
    }
    if (outMask != 0U) {
        const bool isIlu = vshField(t, 3, 2, 1) != 0U;
        VshOperation& op = isIlu ? ilu : mac;
        int slot = (op.outputs[0].type != kVshRegNone) ? 1 : 0;
        op.outputs[slot].type = (vshField(t, 3, 11, 1) != 0U) ? kVshRegOutput : kVshRegContext;
        op.outputs[slot].index = static_cast<int>(vshField(t, 3, 3, 8));
        op.outputs[slot].writemask = outMask;
    }
    if (mac.opcode == kVshArl) {
        if (mac.outputs[0].type == kVshRegNone) {
            mac.outputs[0] = VshOutput{kVshRegAddress, 0, 0};
        }
    }
    // Inputs: A (token 1/2), B (token 2), C (token 3/2).
    const int types[3] = {static_cast<int>(vshField(t, 2, 26, 2)),
                          static_cast<int>(vshField(t, 2, 11, 2)),
                          static_cast<int>(vshField(t, 3, 28, 2))};
    const std::uint32_t tempRegs[3] = {vshField(t, 2, 28, 4), vshField(t, 2, 13, 4),
                                       ((vshField(t, 2, 0, 2) << 2) | vshField(t, 3, 30, 2))};
    const std::uint32_t negates[3] = {vshField(t, 1, 8, 1), vshField(t, 2, 25, 1),
                                      vshField(t, 2, 10, 1)};
    const std::uint8_t swz[3][4] = {
        {static_cast<std::uint8_t>(vshField(t, 1, 6, 2)), static_cast<std::uint8_t>(vshField(t, 1, 4, 2)),
         static_cast<std::uint8_t>(vshField(t, 1, 2, 2)), static_cast<std::uint8_t>(vshField(t, 1, 0, 2))},
        {static_cast<std::uint8_t>(vshField(t, 2, 23, 2)), static_cast<std::uint8_t>(vshField(t, 2, 21, 2)),
         static_cast<std::uint8_t>(vshField(t, 2, 19, 2)), static_cast<std::uint8_t>(vshField(t, 2, 17, 2))},
        {static_cast<std::uint8_t>(vshField(t, 2, 8, 2)), static_cast<std::uint8_t>(vshField(t, 2, 6, 2)),
         static_cast<std::uint8_t>(vshField(t, 2, 4, 2)), static_cast<std::uint8_t>(vshField(t, 2, 2, 2))}};
    VshInput inputs[3];
    for (int i = 0; i < 3; ++i) {
        VshInput in;
        switch (types[i]) {
            case 1: in.type = kVshRegTemp; in.index = static_cast<int>(tempRegs[i]); break;
            case 2: in.type = kVshRegInput; in.index = static_cast<int>(vshField(t, 1, 9, 4)); break;
            case 3:
                in.type = kVshRegContext;
                in.index = static_cast<int>(vshField(t, 1, 13, 8));
                in.relative = (t[3] & 2U) != 0U;
                break;
            default: in.type = kVshRegNone; break;
        }
        in.negate = negates[i] != 0U;
        for (int c = 0; c < 4; ++c) {
            in.swizzle[c] = swz[i][c];
        }
        inputs[i] = in;
    }
    // Operand routing (NV2A transform program): MOV/ARL use A, MUL/DP3/DPH/
    // DP4/DST/MIN/MAX/SLT/SGE use A+B, MAD uses A+B+C, ADD uses A+C and the
    // ILU (RCP/RCC/RSQ/EXP/LOG/LIT/MOV paired) reads C.
    mac.inputs[0] = inputs[0];
    switch (mac.opcode) {
        case kVshMov:
        case kVshArl:
        case kVshNop:
            break;
        case kVshMul:
        case kVshDp3:
        case kVshDph:
        case kVshDp4:
        case kVshDst:
        case kVshMin:
        case kVshMax:
        case kVshSlt:
        case kVshSge:
            mac.inputs[1] = inputs[1];
            break;
        case kVshMad:
            mac.inputs[1] = inputs[1];
            mac.inputs[2] = inputs[2];
            break;
        case kVshAdd:
            mac.inputs[1] = inputs[2];
            break;
        default:
            break;
    }
    ilu.inputs[0] = inputs[2];
    // Scalar ILU ops replicate the C swizzle's x component to all lanes.
    if (ilu.opcode >= kVshRcp && ilu.opcode <= kVshLog) {
        ilu.inputs[0].swizzle[1] = ilu.inputs[0].swizzle[0];
        ilu.inputs[0].swizzle[2] = ilu.inputs[0].swizzle[0];
        ilu.inputs[0].swizzle[3] = ilu.inputs[0].swizzle[0];
    }
    if (ilu.opcode == kVshNop) {
        ilu.inputs[0].type = kVshRegNone;
    }
}

inline float vshFixInf(float value) noexcept {
    if (!std::isinf(value)) {
        return value;
    }
    std::uint32_t bits = 0;
    std::memcpy(&bits, &value, 4);
    bits = (bits & 0xFF000000U) + 0x7FFFFFU;
    std::memcpy(&value, &bits, 4);
    return value;
}

void vshMacOp(int op, const float in[3][4], float out[4], float* address) noexcept {
    auto fixMul = [](float a, float b) noexcept { return vshFixInf(a * b); };
    switch (op) {
        case kVshMov:
            for (int c = 0; c < 4; ++c) out[c] = in[0][c];
            return;
        case kVshMul:
            for (int c = 0; c < 4; ++c) out[c] = fixMul(in[0][c], in[1][c]);
            return;
        case kVshAdd:
            for (int c = 0; c < 4; ++c) out[c] = in[0][c] + in[1][c];
            return;
        case kVshMad:
            for (int c = 0; c < 4; ++c) out[c] = fixMul(in[0][c], in[1][c]) + in[2][c];
            return;
        case kVshDp3:
        case kVshDph:
        case kVshDp4: {
            float r = fixMul(in[0][0], in[1][0]) + fixMul(in[0][1], in[1][1]) +
                      fixMul(in[0][2], in[1][2]);
            if (op == kVshDp4) r += fixMul(in[0][3], in[1][3]);
            if (op == kVshDph) r += in[1][3];
            r = vshFixInf(r);
            for (int c = 0; c < 4; ++c) out[c] = r;
            return;
        }
        case kVshDst:
            out[0] = 1.0F;
            out[1] = fixMul(in[0][1], in[1][1]);
            out[2] = in[0][2];
            out[3] = in[1][3];
            return;
        case kVshMin:
            for (int c = 0; c < 4; ++c) out[c] = std::min(in[0][c], in[1][c]);
            return;
        case kVshMax:
            for (int c = 0; c < 4; ++c) out[c] = std::max(in[0][c], in[1][c]);
            return;
        case kVshSlt:
            for (int c = 0; c < 4; ++c) out[c] = (in[0][c] < in[1][c]) ? 1.0F : 0.0F;
            return;
        case kVshSge:
            for (int c = 0; c < 4; ++c) out[c] = (in[0][c] < in[1][c]) ? 0.0F : 1.0F;
            return;
        case kVshArl: {
            const float v = std::floor(in[0][0] + 0.001F);
            if (address != nullptr) {
                address[0] = v;
                address[1] = v;
                address[2] = v;
                address[3] = v;
            }
            out[0] = v; out[1] = v; out[2] = v; out[3] = v;
            return;
        }
        default:
            for (int c = 0; c < 4; ++c) out[c] = 0.0F;
            return;
    }
}

void vshIluOp(int op, const float in[4], float out[4]) noexcept {
    const float x = in[0];
    switch (op) {
        case kVshMov:
            for (int c = 0; c < 4; ++c) out[c] = in[c];
            return;
        case kVshRcp:
            for (int c = 0; c < 4; ++c) out[c] = (x == 0.0F) ? std::copysign(INFINITY, x) : 1.0F / x;
            return;
        case kVshRcc: {
            float r = (x == 1.0F) ? 1.0F : 1.0F / x;
            if (r > 0.0F) {
                r = std::max(r, 5.42101e-020F);
                r = std::min(r, 1.884467e+019F);
            } else if (r < 0.0F) {
                r = std::min(r, -5.42101e-020F);
                r = std::max(r, -1.884467e+019F);
            }
            for (int c = 0; c < 4; ++c) out[c] = r;
            return;
        }
        case kVshRsq: {
            const float a = std::fabs(x);
            const float r = (a == 0.0F) ? INFINITY : 1.0F / std::sqrt(a);
            for (int c = 0; c < 4; ++c) out[c] = r;
            return;
        }
        case kVshExp: {
            const float fl = std::floor(x);
            out[0] = std::pow(2.0F, fl);
            out[1] = x - fl;
            out[2] = std::pow(2.0F, x);
            out[3] = 1.0F;
            return;
        }
        case kVshLog: {
            const float a = std::fabs(x);
            out[0] = std::floor(std::log2(a == 0.0F ? 1e-30F : a));
            out[1] = a > 0.0F ? (a / std::pow(2.0F, std::floor(std::log2(a)))) : 0.0F;
            out[2] = std::log2(a == 0.0F ? 1e-30F : a);
            out[3] = 1.0F;
            return;
        }
        case kVshLit: {
            const float x2 = in[0];
            const float y2 = in[1];
            const float z2 = in[2];
            const float w2 = in[3];
            const float eps = 1e-5F;
            out[0] = 1.0F;
            out[1] = std::max(0.0F, x2);
            out[2] = (x2 > 0.0F) ? std::pow(std::max(0.0F, y2), std::max(eps, w2)) : 0.0F;
            out[3] = 1.0F;
            (void)z2;
            return;
        }
        default:
            for (int c = 0; c < 4; ++c) out[c] = 0.0F;
            return;
    }
}

bool vshFetchInput(const VshInput& in, const float input[16][4], const float temp[12][4],
                   const float output[13][4], const float context[192][4],
                   const float* address, float out[4]) noexcept {
    const float* src = nullptr;
    switch (in.type) {
        case kVshRegTemp:
            if (in.index == 12) {
                src = output[0];
            } else if (in.index >= 0 && in.index < 12) {
                src = temp[in.index];
            }
            break;
        case kVshRegInput:
            if (in.index >= 0 && in.index < 16) src = input[in.index];
            break;
        case kVshRegContext: {
            int offset = in.index;
            if (in.relative && address != nullptr) {
                offset += static_cast<int>(address[0]);
            }
            if (offset >= 0 && offset < 192) src = context[offset];
            break;
        }
        default:
            break;
    }
    if (src == nullptr) {
        for (int c = 0; c < 4; ++c) out[c] = 0.0F;
        out[3] = 1.0F;
        return false;
    }
    for (int c = 0; c < 4; ++c) {
        const float v = src[in.swizzle[c] & 3];
        out[c] = in.negate ? -v : v;
    }
    return true;
}

void vshWriteOutputs(const VshOutput outRegs[2], const float result[4], float temp[12][4],
                     float output[13][4], float context[192][4], float* address) noexcept {
    for (int i = 0; i < 2; ++i) {
        const VshOutput& o = outRegs[i];
        if (o.type == kVshRegNone) continue;
        float* dst = nullptr;
        switch (o.type) {
            case kVshRegOutput: if (o.index >= 0 && o.index < 13) dst = output[o.index]; break;
            case kVshRegTemp: if (o.index >= 0 && o.index < 12) dst = temp[o.index]; break;
            case kVshRegContext: if (o.index >= 0 && o.index < 192) dst = context[o.index]; break;
            case kVshRegAddress: dst = address; break;
            default: break;
        }
        if (dst == nullptr) continue;
        if ((o.writemask & 8U) != 0U) dst[0] = result[0];
        if ((o.writemask & 4U) != 0U) dst[1] = result[1];
        if ((o.writemask & 2U) != 0U) dst[2] = result[2];
        if ((o.writemask & 1U) != 0U) dst[3] = result[3];
    }
}

}  // namespace

Nv2aPgraph::Nv2aPgraph(std::size_t guestRamSize) noexcept : ramSize_(guestRamSize) {
    reset();
}

void Nv2aPgraph::reset() noexcept {
    color_.clear();
    depth_.clear();
    pendingVertices_.clear();
    // Phase 17: drop any captured GPU drawlist/frame state (capture/offload
    // configuration flags are session settings and stay as configured).
    clearGpuDrawList();
    gpuReadbackFlag_.store(false, std::memory_order_relaxed);
    if (activeMemory_ != nullptr) {
        activeMemory_->clearReadWatch();
    }
    activeMemory_ = nullptr;

    surfaceFormat_ = kNv097SurfaceFormatColorA8R8G8B8 |
                     (kNv097SurfaceFormatZetaZ24S8 << 4) |
                     (0x1U << 8);
    surfacePitch_ = 0;
    surfaceColorOffset_ = 0;
    surfaceZetaOffset_ = 0;
    surfaceClipH_ = kNv2aPgraphWidth << 16;
    surfaceClipV_ = kNv2aPgraphHeight << 16;
    control0_ = 0;
    colorMask_ = kNv097ColorMaskAll;
    colorClearValue_ = 0;
    zstencilClearValue_ = 0xFFFFFF00U;
    clearRectH_ = (kNv2aPgraphWidth - 1U) << 16;
    clearRectV_ = (kNv2aPgraphHeight - 1U) << 16;
    shadeMode_ = 0x1D01U;
    depthTestEnable_ = false;
    depthFunc_ = PgraphDepthFunc::Lequal;
    depthMask_ = true;

    textureOffset_ = 0;
    textureFormat_ = 0;
    textureAddress_ = 0;
    textureControl0_ = 0;
    textureControl1_ = 0;
    textureFilter_ = 0;
    textureWidth_ = 0;
    textureHeight_ = 0;
    textureEnabled_ = false;

    // Phase-15: register combiner state powers on cleared (no combiners).
    combinerColorIcw_.fill(0U);
    combinerAlphaIcw_.fill(0U);
    combinerColorOcw_.fill(0U);
    combinerAlphaOcw_.fill(0U);
    combinerFactor0_.fill(0U);
    combinerFactor1_.fill(0U);
    combinerControl_ = 0U;
    finalCombinerColor_ = 0U;
    finalCombinerAlpha_ = 0U;
    specFogFactor_.fill(0U);
    shaderStageProgram_ = 0U;
    shaderOtherStageInput_ = 0U;
    combinerCacheValid_ = false;
    combinerEnabledCached_ = false;
    combinerFastPathCached_ = PgraphCombinerFastPath::None;
    combinerAlphaVertexCached_ = false;
    // Phase 20: blending powers on disabled (ONE / ZERO = copy).
    blendEnable_ = false;
    blendSrcFactor_ = kNv097BlendOne;
    blendDstFactor_ = kNv097BlendZero;
    // Phase 20: completed-frame gating state.
    gpuFlipGating_ = false;
    gpuSkipStagingUntilFlip_ = false;
    gpuCompletedFrames_ = 0;
    gpuFrameBoundaries_ = 0;
    gpuOverwrittenReadyFrames_ = 0;
    gpuDroppedPartialFrames_ = 0;

    std::memset(inlineAttributes_, 0, sizeof(inlineAttributes_));
    inlineAttributes_[kNv2aVertexAttrPosition][0] = 0.0F;
    inlineAttributes_[kNv2aVertexAttrPosition][1] = 0.0F;
    inlineAttributes_[kNv2aVertexAttrPosition][2] = 0.0F;
    inlineAttributes_[kNv2aVertexAttrPosition][3] = 1.0F;
    inlineAttributes_[kNv2aVertexAttrDiffuse][0] = 1.0F;
    inlineAttributes_[kNv2aVertexAttrDiffuse][1] = 1.0F;
    inlineAttributes_[kNv2aVertexAttrDiffuse][2] = 1.0F;
    inlineAttributes_[kNv2aVertexAttrDiffuse][3] = 1.0F;
    inlineAttributes_[kNv2aVertexAttrTexture0][3] = 1.0F;
    primitive_ = PgraphPrimitive::End;

    updateClip();
    hasFrame_ = false;
    dirty_ = false;
    pendingCount_ = 0;

    for (auto& array : vertexArrays_) {
        array = VertexArrayFormat{};
    }
    for (auto& instruction : program_) {
        instruction = {0U, 0U, 0U, 0U};
    }
    for (auto& constant : constants_) {
        constant = {0U, 0U, 0U, 0U};
    }
    programLoad_ = 0;
    programStart_ = 0;
    programLength_ = 0;
    constantLoad_ = 0;
    transformExecMode_ = 0;
    transformRangeMode_ = 0;
    programCxtWriteEn_ = 0;
    colorPitch_ = 0;
    zetaPitch_ = 0;
    colorDmaInstance_ = 0;
    zetaDmaInstance_ = 0;
    colorDmaBase_ = 0;
    zetaDmaBase_ = 0;
    guestSurfaceActive_ = false;
    cullFaceEnable_ = false;
    cullFace_ = 0x0405U;
    frontFace_ = 0x0900U;
    flipStall_ = false;
    contextInstance_ = 0;
    contextEngine_ = 0;
    pgraphIntr_ = 0;
    pgraphIntrEn_ = 0;
    nsource_ = 0;
    trappedAddress_ = 0;
    trappedDataLow_ = 0;
    parameterA_ = 0;
    parameterB_ = 0;
    pgraphFifo_ = 0;
    waitingForNop_ = false;

    stats_ = PgraphStats{};
}

// --- PFIFO pushbuffer -------------------------------------------------------

bool Nv2aPgraph::decodeCommandHeader(std::uint32_t word, PfifoCommand& out) noexcept {
    const std::uint32_t form = word & kPfifoHeaderFormMask;
    if (form != 0x00000000U && form != kPfifoNonIncreasingFlag) {
        return false;
    }
    PfifoCommand command;
    command.header = word;
    command.method = word & kPfifoMethodMask;
    command.subchannel = (word >> 13) & 0x7U;
    command.nonIncreasing = (word & kPfifoNonIncreasingFlag) != 0U;
    const std::uint32_t field = (word >> 18) & kPfifoMaxCountField;
    command.count = command.nonIncreasing ? field : (field + 1U);
    if (command.count == 0U) {
        return false;  // non-increasing header with no data words: malformed
    }
    command.wordsConsumed = 1U + command.count;
    out = command;
    return true;
}

bool Nv2aPgraph::submitPushBuffer(std::uint32_t guestAddress, std::uint32_t wordCount) noexcept {
    if (wordCount == 0U || wordCount > kNv2aPushBufferMaxWords || (guestAddress & 3U) != 0U) {
        ++stats_.pushBuffersRejected;
        return false;
    }
    const std::uint64_t bytes = static_cast<std::uint64_t>(wordCount) * 4ULL;
    const std::uint64_t end = static_cast<std::uint64_t>(guestAddress) + bytes;
    if (end < static_cast<std::uint64_t>(guestAddress) ||
        end > static_cast<std::uint64_t>(ramSize_)) {
        ++stats_.pushBuffersRejected;
        return false;
    }
    if (pendingCount_ >= kNv2aMaxPendingPushBuffers) {
        ++stats_.pushBuffersRejected;
        return false;
    }
    pending_[pendingCount_].address = guestAddress;
    pending_[pendingCount_].words = wordCount;
    ++pendingCount_;
    ++stats_.pushBuffersSubmitted;
    return true;
}

bool Nv2aPgraph::executePending(const GuestMemory& memory) {
    if (pendingCount_ == 0U) {
        return false;
    }
    const std::size_t count = pendingCount_;
    PendingPushBuffer buffers[kNv2aMaxPendingPushBuffers] = {};
    for (std::size_t i = 0; i < count; ++i) {
        buffers[i] = pending_[i];
    }
    pendingCount_ = 0;
    bool anyExecuted = false;
    for (std::size_t i = 0; i < count; ++i) {
        if (executePushBufferRange(memory, buffers[i].address, buffers[i].words)) {
            ++stats_.pushBuffersExecuted;
            anyExecuted = true;
        }
    }
    return anyExecuted;
}

bool Nv2aPgraph::executePushBufferRange(const GuestMemory& memory,
                                        std::uint32_t guestAddress,
                                        std::uint32_t wordCount) {
    if (wordCount == 0U || wordCount > kNv2aPushBufferMaxWords || (guestAddress & 3U) != 0U) {
        ++stats_.malformedCommands;
        return false;
    }
    const std::uint64_t bytes = static_cast<std::uint64_t>(wordCount) * 4ULL;
    const std::uint64_t end = static_cast<std::uint64_t>(guestAddress) + bytes;
    if (end < static_cast<std::uint64_t>(guestAddress) ||
        end > static_cast<std::uint64_t>(memory.size())) {
        ++stats_.malformedCommands;
        return false;
    }

    // Phase 17: pushbuffer words may live inside the guest colour surface
    // range (e.g. the synthetic 3D demo); native method-word reads must not
    // look like guest framebuffer readback. Suspend the read watch while the
    // pushbuffer executes and re-arm it afterwards when offload is active.
    struct GpuReadWatchGuard {
        Nv2aPgraph* self;
        bool previous;
        explicit GpuReadWatchGuard(Nv2aPgraph* p) noexcept : self(p), previous(p->gpuWatchSuppressed_) {
            self->gpuWatchSuppressed_ = true;
            if (self->activeMemory_ != nullptr) {
                self->activeMemory_->clearReadWatch();
            }
        }
        ~GpuReadWatchGuard() {
            self->gpuWatchSuppressed_ = previous;
            if (!previous && self->gpuDrawOffload_ && self->guestSurfaceActive_) {
                self->armGpuReadWatch();
            }
        }
    } watchGuard(this);

    auto readWord = [&memory](std::uint32_t address, std::uint32_t& out) noexcept -> bool {
        std::array<std::byte, 4> raw{};
        if (!memory.read(address, std::span<std::byte>(raw.data(), raw.size()))) {
            return false;
        }
        out = static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(raw[0])) |
              (static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(raw[1])) << 8) |
              (static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(raw[2])) << 16) |
              (static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(raw[3])) << 24);
        return true;
    };

    std::uint32_t index = 0;
    std::uint32_t commandCount = 0;
    while (index < wordCount) {
        if (++commandCount > kNv2aPushBufferMaxCommands) {
            ++stats_.malformedCommands;
            return false;
        }
        std::uint32_t header = 0;
        if (!readWord(guestAddress + index * 4U, header)) {
            ++stats_.malformedCommands;
            return false;
        }
        PfifoCommand command;
        if (!decodeCommandHeader(header, command) || command.wordsConsumed > wordCount - index) {
            ++stats_.malformedCommands;
            return false;
        }
        for (std::uint32_t i = 0; i < command.count; ++i) {
            std::uint32_t parameter = 0;
            if (!readWord(guestAddress + (index + 1U + i) * 4U, parameter)) {
                ++stats_.malformedCommands;
                return false;
            }
            const std::uint32_t targetMethod =
                command.nonIncreasing ? command.method : (command.method + i * 4U);
            processMethod(targetMethod, parameter, memory);
            ++stats_.commandsExecuted;
        }
        index += command.wordsConsumed;
    }
    return true;
}

// --- NV097 state ------------------------------------------------------------

PgraphZetaFormat Nv2aPgraph::zetaFormat() const noexcept {
    const std::uint32_t raw = (surfaceFormat_ & kNv097SurfaceFormatZetaMask) >> 4;
    if (raw == kNv097SurfaceFormatZetaZ16) {
        return PgraphZetaFormat::Z16;
    }
    if (raw == kNv097SurfaceFormatZetaZ24S8) {
        return (control0_ & kNv097Control0ZFormat) != 0U ? PgraphZetaFormat::Z32Float
                                                        : PgraphZetaFormat::Z24S8;
    }
    return PgraphZetaFormat::None;
}

bool Nv2aPgraph::textureBilinear() const noexcept {
    // MAG filter lives in bits 24..27 (LINEAR = 0x2601 -> nibble 1, NEAREST = 0x2600 -> 0).
    return ((textureFilter_ >> 24) & 0x0FU) == kNv097TextureFilterLinearNibble;
}

void Nv2aPgraph::updateClip() noexcept {
    const std::uint32_t x = surfaceClipH_ & 0xFFFFU;
    const std::uint32_t width = (surfaceClipH_ >> 16) & 0xFFFFU;
    const std::uint32_t y = surfaceClipV_ & 0xFFFFU;
    const std::uint32_t height = (surfaceClipV_ >> 16) & 0xFFFFU;
    const std::uint32_t effectiveWidth = (width == 0U) ? kNv2aPgraphWidth : width;
    const std::uint32_t effectiveHeight = (height == 0U) ? kNv2aPgraphHeight : height;
    const std::uint32_t x0 = std::min<std::uint32_t>(x, kNv2aPgraphWidth);
    const std::uint32_t y0 = std::min<std::uint32_t>(y, kNv2aPgraphHeight);
    clipX0_ = x0;
    clipY0_ = y0;
    clipX1_ = std::min<std::uint32_t>(x0 + effectiveWidth, kNv2aPgraphWidth);
    clipY1_ = std::min<std::uint32_t>(y0 + effectiveHeight, kNv2aPgraphHeight);
}

void Nv2aPgraph::processMethod(std::uint32_t method,
                               std::uint32_t parameter,
                               const GuestMemory& memory) {
    activeMemory_ = const_cast<GuestMemory*>(&memory);
    switch (method) {
        case kNv097SetSurfaceFormat:
            surfaceFormat_ = parameter;
            return;
        case kNv097SetSurfacePitch:
            surfacePitch_ = parameter;
            colorPitch_ = parameter & 0xFFFFU;
            zetaPitch_ = (parameter >> 16) & 0xFFFFU;
            return;
        case kNv097SetSurfaceColorOffset:
            surfaceColorOffset_ = parameter & 0x0FFFFFFFU;
            return;
        case kNv097SetSurfaceZetaOffset:
            surfaceZetaOffset_ = parameter & 0x0FFFFFFFU;
            return;
        case kNv097SetSurfaceClipHorizontal:
            surfaceClipH_ = parameter;
            updateClip();
            return;
        case kNv097SetSurfaceClipVertical:
            surfaceClipV_ = parameter;
            updateClip();
            return;
        case kNv097SetControl0:
            control0_ = parameter;
            return;
        case kNv097SetColorMask:
            colorMask_ = parameter;
            return;
        case kNv097SetDepthTestEnable:
            depthTestEnable_ = parameter != 0U;
            return;
        case kNv097SetDepthFunc:
            if (parameter >= 0x200U && parameter <= 0x207U) {
                depthFunc_ = static_cast<PgraphDepthFunc>(parameter);
            }
            return;
        case kNv097SetDepthMask:
            depthMask_ = parameter != 0U;
            return;
        case kNv097SetShadeMode:
            shadeMode_ = parameter;
            return;
        case kNv097SetColorClearValue:
            colorClearValue_ = parameter;
            parameterB_ = parameter;  // pbkit also uses 0x1D90 as PARAMETER_B
            return;
        case kNv097SetZStencilClearValue:
            zstencilClearValue_ = parameter;
            parameterA_ = parameter;  // pbkit also uses 0x1D8C as PARAMETER_A
            return;
        case kNv097SetClearRectHorizontal:
            clearRectH_ = parameter;
            return;
        case kNv097SetClearRectVertical:
            clearRectV_ = parameter;
            return;
        case kNv097ClearSurface:
            clear(parameter);
            return;
        case kNv097SetBeginEnd:
            beginEnd(parameter);
            return;
        case kNv097SetObject:
            return;
        case kNv097WaitForIdle:
            // Phase 20: pbkit's pb_wait() / single-buffer homebrew draw a frame
            // then idle. While no scanout flip has been seen yet this is the
            // frame-end flush for non-flipping demos (flip-gated guests only
            // commit at their flip so a mid-frame pb_wait can never present a
            // partial frame).
            ++stats_.waitForIdleCalls;
            notifyWaitForIdle();
            return;
        case kNv097SetBlendEnable:
            blendEnable_ = parameter != 0U;
            return;
        case kNv097SetBlendFuncSFactor:
            blendSrcFactor_ = parameter;
            return;
        case kNv097SetBlendFuncDFactor:
            blendDstFactor_ = parameter;
            return;
        case kNv097NoOperation:  // 0x0100 NO_OPERATION / FIRE_INTERRUPT
            if (parameter != 0U) {
                // A non-zero parameter is a software method call: trap the
                // method so the guest's PGRAPH DPC (pb_gr_handler) runs the
                // registered subprogram (PB_SETOUTER / PB_FINISHED / ...).
                ++stats_.fireInterrupts;
                trappedAddress_ = 0x0100U;
                trappedDataLow_ = parameter;
                nsource_ = kNv2aPgraphNsourceNotification;
                pgraphIntr_ |= kNv2aPgraphIntrError;
                waitingForNop_ = true;
            }
            return;
        case kNv097SetFlipRead:
        case kNv097SetFlipWrite:
        case kNv097SetFlipModulo:
            return;
        case kNv097FlipIncrementWrite:
        case kNv097FlipStall:
            // Phase 20: PGRAPH flip methods are frame-boundary events for the
            // completed-frame gate (same role as a PCRTC_START scanout flip).
            notifyFrameBoundary();
            return;
        case kNv097SetCullFaceEnable:
            cullFaceEnable_ = parameter != 0U;
            return;
        case kNv097SetCullFace:
            cullFace_ = parameter;
            return;
        case kNv097SetFrontFace:
            frontFace_ = parameter;
            return;
        case kNv097SetTransformExecutionMode:
            transformExecMode_ = parameter & 0x3U;
            transformRangeMode_ = parameter & 0xFFFFFFFCU;
            return;
        case kNv097SetTransformProgramCxtWriteEn:
            programCxtWriteEn_ = parameter;
            return;
        case kNv097SetTransformProgramLoad:
            if (parameter < kNv2aMaxTransformProgramLength) {
                programLoad_ = parameter;
            }
            return;
        case kNv097SetTransformProgramStart:
            if (parameter < kNv2aMaxTransformProgramLength) {
                programStart_ = parameter;
                programLength_ = 0;
            }
            return;
        case kNv097SetTransformConstantLoad:
            if (parameter < kNv2aVshConstantCount) {
                constantLoad_ = parameter;
            }
            return;
        case kNv097LaunchTransformProgram:
            ++stats_.vshExecutions;  // vertex state shader launch: counted, not executed
            return;
        case kNv097DrawArrays:
            drawArrays(parameter, memory);
            return;
        case kNv097InlineArray:
            return;

        // Texture slot 0 (slots 1..3 at +0x40.. are parsed and ignored).
        case kNv097SetTextureOffset:
            textureOffset_ = parameter & 0x03FFFFC0U;  // 64-byte aligned guest RAM offset
            return;
        case kNv097SetTextureFormat:
            textureFormat_ = parameter;
            return;
        case kNv097SetTextureAddress:
            textureAddress_ = parameter;
            return;
        case kNv097SetTextureControl0:
            textureControl0_ = parameter;
            textureEnabled_ = (parameter & kNv097TextureControl0Enable) != 0U;
            return;
        case kNv097SetTextureControl1:
            textureControl1_ = parameter;
            return;
        case kNv097SetTextureFilter:
            textureFilter_ = parameter;
            return;
        case kNv097SetTextureImageRect:
            textureWidth_ = (parameter >> 16) & 0xFFFFU;
            textureHeight_ = parameter & 0xFFFFU;
            return;

        default:
            break;
    }

    // Phase-15 register combiner state (NV097 SET_COMBINER_*; 8 general stages).
    // Phase 16: every write invalidates the cached combiner classification.
    if (method >= kNv097SetCombinerAlphaIcw &&
        method < kNv097SetCombinerAlphaIcw + kNv2aCombinerStageCount * 4U) {
        combinerAlphaIcw_[(method - kNv097SetCombinerAlphaIcw) / 4U] = parameter;
        invalidateCombinerCache();
        return;
    }
    if (method == kNv097SetCombinerSpecularFogCw0) {
        finalCombinerColor_ = parameter;
        invalidateCombinerCache();
        return;
    }
    if (method == kNv097SetCombinerSpecularFogCw1) {
        finalCombinerAlpha_ = parameter;
        invalidateCombinerCache();
        return;
    }
    if (method >= kNv097SetCombinerFactor0 &&
        method < kNv097SetCombinerFactor0 + kNv2aCombinerStageCount * 4U) {
        combinerFactor0_[(method - kNv097SetCombinerFactor0) / 4U] = parameter;
        invalidateCombinerCache();
        return;
    }
    if (method >= kNv097SetCombinerFactor1 &&
        method < kNv097SetCombinerFactor1 + kNv2aCombinerStageCount * 4U) {
        combinerFactor1_[(method - kNv097SetCombinerFactor1) / 4U] = parameter;
        invalidateCombinerCache();
        return;
    }
    if (method >= kNv097SetCombinerAlphaOcw &&
        method < kNv097SetCombinerAlphaOcw + kNv2aCombinerStageCount * 4U) {
        combinerAlphaOcw_[(method - kNv097SetCombinerAlphaOcw) / 4U] = parameter;
        invalidateCombinerCache();
        return;
    }
    if (method >= kNv097SetCombinerColorIcw &&
        method < kNv097SetCombinerColorIcw + kNv2aCombinerStageCount * 4U) {
        combinerColorIcw_[(method - kNv097SetCombinerColorIcw) / 4U] = parameter;
        invalidateCombinerCache();
        return;
    }
    if (method >= kNv097SetCombinerColorOcw &&
        method < kNv097SetCombinerColorOcw + kNv2aCombinerStageCount * 4U) {
        combinerColorOcw_[(method - kNv097SetCombinerColorOcw) / 4U] = parameter;
        invalidateCombinerCache();
        return;
    }
    if (method == kNv097SetCombinerControl) {
        combinerControl_ = parameter;
        invalidateCombinerCache();
        return;
    }
    if (method == kNv097SetShaderStageProgram) {
        shaderStageProgram_ = parameter;
        invalidateCombinerCache();
        return;
    }
    if (method == kNv097SetShaderOtherStageInput) {
        shaderOtherStageInput_ = parameter;
        invalidateCombinerCache();
        return;
    }
    if (method >= kNv097SetSpecularFogFactor && method < kNv097SetSpecularFogFactor + 8U) {
        specFogFactor_[(method - kNv097SetSpecularFogFactor) / 4U] = parameter;
        invalidateCombinerCache();
        return;
    }

    // Inline vertex array: SET_VERTEX_DATA4F_M covers 64 increasing method
    // slots (16 attributes x 4 components), SET_VERTEX_DATA2F_M covers 32 slots.
    if (method >= kNv097SetVertexData4F_M && method < kNv097SetVertexData4F_M + 0x100U) {
        const std::uint32_t slot = (method - kNv097SetVertexData4F_M) / 4U;
        const std::uint32_t attribute = slot / 4U;
        const std::uint32_t part = slot % 4U;
        if (attribute < kNv2aVertexAttrCount) {
            inlineAttributes_[attribute][part] = bitsToFloat(parameter);
            if (attribute == kNv2aVertexAttrPosition && part == 3U) {
                finishInlineVertex(&memory);
            }
        }
        return;
    }
    if (method >= kNv097SetVertexData2F_M && method < kNv097SetVertexData2F_M + 0x80U) {
        const std::uint32_t slot = (method - kNv097SetVertexData2F_M) / 4U;
        const std::uint32_t attribute = slot / 2U;
        const std::uint32_t part = slot % 2U;
        if (attribute < kNv2aVertexAttrCount) {
            inlineAttributes_[attribute][part] = bitsToFloat(parameter);
            inlineAttributes_[attribute][2] = 0.0F;
            inlineAttributes_[attribute][3] = 1.0F;
            if (attribute == kNv2aVertexAttrPosition && part == 1U) {
                finishInlineVertex(&memory);
            }
        }
        return;
    }
    // SET_TEXCOORD0_2F / SET_TEXCOORD0_4F fill texture attribute 0 (attribute 9).
    if (method == kNv097SetTexCoord0_2F || method == kNv097SetTexCoord0_2F + 4U) {
        const std::uint32_t part = (method - kNv097SetTexCoord0_2F) / 4U;
        inlineAttributes_[kNv2aVertexAttrTexture0][part] = bitsToFloat(parameter);
        inlineAttributes_[kNv2aVertexAttrTexture0][2] = 0.0F;
        inlineAttributes_[kNv2aVertexAttrTexture0][3] = 1.0F;
        return;
    }
    if (method >= kNv097SetTexCoord0_4F && method < kNv097SetTexCoord0_4F + 0x10U) {
        const std::uint32_t part = (method - kNv097SetTexCoord0_4F) / 4U;
        inlineAttributes_[kNv2aVertexAttrTexture0][part] = bitsToFloat(parameter);
        return;
    }
    // Phase 14: vertex data array format/offset slots (16 each, 4-byte stride).
    if (method >= kNv097SetVertexDataArrayFormat &&
        method < kNv097SetVertexDataArrayFormat + kNv2aVshInputCount * 4U &&
        ((method - kNv097SetVertexDataArrayFormat) % 4U) == 0U) {
        const std::uint32_t slot = (method - kNv097SetVertexDataArrayFormat) / 4U;
        if (slot < kNv2aVshInputCount) {
            vertexArrays_[slot].format = parameter;
        }
        return;
    }
    if (method >= kNv097SetVertexDataArrayOffset &&
        method < kNv097SetVertexDataArrayOffset + kNv2aVshInputCount * 4U &&
        ((method - kNv097SetVertexDataArrayOffset) % 4U) == 0U) {
        const std::uint32_t slot = (method - kNv097SetVertexDataArrayOffset) / 4U;
        if (slot < kNv2aVshInputCount) {
            vertexArrays_[slot].dmaSelect = (parameter & 0x80000000U) != 0U;
            vertexArrays_[slot].offset = parameter & 0x7FFFFFFFU;
        }
        return;
    }
    // Transform program upload: four consecutive method words per instruction
    // (0xB00..0xB7F: 32 instruction slots; constants start at 0xB80).
    if (method >= kNv097SetTransformProgram && method < kNv097SetTransformConstant) {
        const std::uint32_t slot = (method - kNv097SetTransformProgram) / 4U;
        if (programLoad_ < kNv2aMaxTransformProgramLength) {
            program_[programLoad_][slot % 4U] = parameter;
            if (slot % 4U == 3U) {
                programLoad_++;
                if (programLoad_ - programStart_ > programLength_ && programLoad_ > programStart_) {
                    programLength_ = programLoad_ - programStart_;
                }
            }
        }
        return;
    }
    // Transform constants: a constant is four consecutive method words and a
    // single SET_TRANSFORM_CONSTANT packet may upload many constants at once
    // (64 method slots = 16 constants; the sample uploads its 4x4 matrix).
    if (method >= kNv097SetTransformConstant && method < kNv097SetTransformConstant + 0x80U) {
        const std::uint32_t slot = (method - kNv097SetTransformConstant) / 4U;
        if (constantLoad_ < kNv2aVshConstantCount) {
            constants_[constantLoad_][slot % 4U] = parameter;
            if (slot % 4U == 3U) {
                constantLoad_++;
            }
        }
        return;
    }
    // Every other NV097 method is accepted and ignored (unknown hardware methods).
}

// --- Primitive assembly -----------------------------------------------------

void Nv2aPgraph::beginEnd(std::uint32_t op) {
    if (op == 0U) {
        primitive_ = PgraphPrimitive::End;
        pendingVertices_.clear();
        return;
    }
    if (op <= static_cast<std::uint32_t>(PgraphPrimitive::Polygon)) {
        primitive_ = static_cast<PgraphPrimitive>(op);
        pendingVertices_.clear();
    }
}

PgraphVertex Nv2aPgraph::currentInlineVertex() const noexcept {
    PgraphVertex vertex;
    vertex.x = inlineAttributes_[kNv2aVertexAttrPosition][0];
    vertex.y = inlineAttributes_[kNv2aVertexAttrPosition][1];
    vertex.z = inlineAttributes_[kNv2aVertexAttrPosition][2];
    const float w = inlineAttributes_[kNv2aVertexAttrPosition][3];
    vertex.w = (w > 0.0F) ? w : 1.0F;
    vertex.r = clamp01(inlineAttributes_[kNv2aVertexAttrDiffuse][0]);
    vertex.g = clamp01(inlineAttributes_[kNv2aVertexAttrDiffuse][1]);
    vertex.b = clamp01(inlineAttributes_[kNv2aVertexAttrDiffuse][2]);
    vertex.a = clamp01(inlineAttributes_[kNv2aVertexAttrDiffuse][3]);
    vertex.u = inlineAttributes_[kNv2aVertexAttrTexture0][0];
    vertex.v = inlineAttributes_[kNv2aVertexAttrTexture0][1];
    return vertex;
}

void Nv2aPgraph::finishInlineVertex(const GuestMemory* memory) {
    if (primitive_ == PgraphPrimitive::End) {
        return;  // vertices outside a SET_BEGIN_END block are ignored
    }
    appendVertex(currentInlineVertex(), memory);
}

void Nv2aPgraph::appendVertex(const PgraphVertex& vertex, const GuestMemory* memory) {
    switch (primitive_) {
        case PgraphPrimitive::Points:
            drawPoint(vertex, memory);
            return;
        case PgraphPrimitive::Lines:
            pendingVertices_.push_back(vertex);
            if (pendingVertices_.size() == 2U) {
                drawLine(pendingVertices_[0], pendingVertices_[1], memory);
                pendingVertices_.clear();
            }
            return;
        case PgraphPrimitive::LineStrip:
        case PgraphPrimitive::LineLoop:
            if (!pendingVertices_.empty()) {
                drawLine(pendingVertices_.back(), vertex, memory);
            }
            pendingVertices_.push_back(vertex);
            return;
        case PgraphPrimitive::Triangles:
            pendingVertices_.push_back(vertex);
            if (pendingVertices_.size() == 3U) {
                drawTriangle(pendingVertices_[0], pendingVertices_[1], pendingVertices_[2], memory);
                pendingVertices_.clear();
            }
            return;
        case PgraphPrimitive::TriangleStrip:
            pendingVertices_.push_back(vertex);
            if (pendingVertices_.size() == 3U) {
                drawTriangle(pendingVertices_[0], pendingVertices_[1], pendingVertices_[2], memory);
                pendingVertices_.erase(pendingVertices_.begin());
            }
            return;
        case PgraphPrimitive::TriangleFan:
            if (pendingVertices_.empty()) {
                pendingVertices_.push_back(vertex);
            } else if (pendingVertices_.size() == 1U) {
                pendingVertices_.push_back(vertex);
            } else {
                drawTriangle(pendingVertices_[0], pendingVertices_[1], vertex, memory);
                pendingVertices_[1] = vertex;
            }
            return;
        case PgraphPrimitive::Quads:
            pendingVertices_.push_back(vertex);
            if (pendingVertices_.size() == 4U) {
                // GL_QUADS order: triangles (v0, v1, v2) and (v0, v2, v3).
                drawTriangle(pendingVertices_[0], pendingVertices_[1], pendingVertices_[2], memory);
                drawTriangle(pendingVertices_[0], pendingVertices_[2], pendingVertices_[3], memory);
                pendingVertices_.clear();
            }
            return;
        case PgraphPrimitive::QuadStrip:
            pendingVertices_.push_back(vertex);
            if (pendingVertices_.size() == 4U) {
                drawTriangle(pendingVertices_[0], pendingVertices_[1], pendingVertices_[3], memory);
                drawTriangle(pendingVertices_[0], pendingVertices_[3], pendingVertices_[2], memory);
                pendingVertices_.erase(pendingVertices_.begin(), pendingVertices_.begin() + 2);
            }
            return;
        case PgraphPrimitive::Polygon:
            if (pendingVertices_.empty()) {
                pendingVertices_.push_back(vertex);
            } else if (pendingVertices_.size() == 1U) {
                pendingVertices_.push_back(vertex);
            } else {
                drawTriangle(pendingVertices_[0], pendingVertices_[1], vertex, memory);
                pendingVertices_[1] = vertex;
            }
            return;
        case PgraphPrimitive::End:
        default:
            return;
    }
}

// --- Render target / rasteriser ---------------------------------------------

void Nv2aPgraph::ensureSurface() {
    if (color_.size() != kSurfacePixels) {
        color_.assign(kSurfacePixels, 0xFF000000U);
    }
    if (depth_.size() != kSurfacePixels) {
        depth_.assign(kSurfacePixels, 1.0F);
    }
}

float Nv2aPgraph::quantizeDepth(float z) const noexcept {
    return nv2aQuantizeDepthFor(zetaFormat(), z);
}

float Nv2aPgraph::depthClearValue() const noexcept {
    float z = 1.0F;
    switch (zetaFormat()) {
        case PgraphZetaFormat::Z16:
            z = static_cast<float>(zstencilClearValue_ & 0xFFFFU) / 65535.0F;
            break;
        case PgraphZetaFormat::Z24S8:
            z = static_cast<float>((zstencilClearValue_ >> 8) & 0xFFFFFFU) / 16777215.0F;
            break;
        case PgraphZetaFormat::Z32Float:
            z = bitsToFloat(zstencilClearValue_);
            break;
        case PgraphZetaFormat::None:
        default:
            z = 1.0F;
            break;
    }
    return quantizeDepth(z);
}

bool Nv2aPgraph::depthCompare(float incoming, float existing) const noexcept {
    return nv2aDepthCompareFor(depthFunc_, incoming, existing);
}

void Nv2aPgraph::clear(std::uint32_t mask) {
    ensureSurface();
    const std::uint32_t xmin =
        std::min<std::uint32_t>(clearRectH_ & 0x0FFFU, kNv2aPgraphWidth - 1U);
    const std::uint32_t xmax =
        std::min<std::uint32_t>((clearRectH_ >> 16) & 0x0FFFU, kNv2aPgraphWidth - 1U);
    const std::uint32_t ymin =
        std::min<std::uint32_t>(clearRectV_ & 0x0FFFU, kNv2aPgraphHeight - 1U);
    const std::uint32_t ymax =
        std::min<std::uint32_t>((clearRectV_ >> 16) & 0x0FFFU, kNv2aPgraphHeight - 1U);

    const bool clearColor = (mask & (kNv097ClearSurfaceR | kNv097ClearSurfaceG |
                                     kNv097ClearSurfaceB | kNv097ClearSurfaceA)) != 0U;
    const bool clearDepth = (mask & kNv097ClearSurfaceZ) != 0U;
    // Phase 17: record the clear (full surface or a sub-rectangle, e.g. the
    // nxdk debug-text runs) for the GPU drawlist; when offload is active the
    // CPU-side fill is skipped and the GPU renderer owns this command.
    if (gpuDrawCapture_) {
        recordGpuClearCommand(mask, xmin, xmax, ymin, ymax, clearColor, clearDepth);
        if (gpuDrawOffload_) {
            hasFrame_ = true;
            dirty_ = true;
            ++stats_.clearCalls;
            return;
        }
    }
    if (xmax >= xmin && ymax >= ymin) {
        const std::uint32_t clearColorValue = 0xFF000000U | (colorClearValue_ & 0x00FFFFFFU);
        const float depthValue = depthClearValue();
        // Phase-15: when every RGB channel is cleared (the common CLEAR_SURFACE
        // case) the result is the flat opaque colour for the whole rectangle,
        // so each row is a single fill instead of per-pixel channel tests.
        // Partial-channel masks keep the original per-channel path.
        const bool fullRgbClear = (mask & (kNv097ClearSurfaceR | kNv097ClearSurfaceG |
                                           kNv097ClearSurfaceB)) ==
                                  (kNv097ClearSurfaceR | kNv097ClearSurfaceG | kNv097ClearSurfaceB);
        const std::size_t span = static_cast<std::size_t>(xmax - xmin) + 1U;
        for (std::uint32_t y = ymin; y <= ymax; ++y) {
            const std::size_t row = static_cast<std::size_t>(y) * kNv2aPgraphWidth;
            if (clearColor) {
                if (fullRgbClear) {
                    std::fill_n(color_.data() + row + xmin, span, clearColorValue);
                } else {
                    for (std::uint32_t x = xmin; x <= xmax; ++x) {
                        std::uint32_t& dst = color_[row + x];
                        if ((mask & kNv097ClearSurfaceR) != 0U) {
                            dst = (dst & ~0x00FF0000U) | (clearColorValue & 0x00FF0000U);
                        }
                        if ((mask & kNv097ClearSurfaceG) != 0U) {
                            dst = (dst & ~0x0000FF00U) | (clearColorValue & 0x0000FF00U);
                        }
                        if ((mask & kNv097ClearSurfaceB) != 0U) {
                            dst = (dst & ~0x000000FFU) | (clearColorValue & 0x000000FFU);
                        }
                        dst |= 0xFF000000U;  // CAIRNX output is opaque (no destination alpha yet)
                    }
                }
            }
            if (clearDepth) {
                std::fill_n(depth_.data() + row + xmin, span, depthValue);
            }
        }
    }
    if (clearColor && guestSurfaceEnabled()) {
        clearGuestColor(xmin, xmax, ymin, ymax, 0xFF000000U | (colorClearValue_ & 0x00FFFFFFU));
    }
    hasFrame_ = true;
    dirty_ = true;
    ++stats_.clearCalls;
}

bool Nv2aPgraph::guestSurfaceEnabled() const noexcept {
    const std::uint32_t base = guestColorSurfaceOffset();
    if (base == 0U || colorPitch_ < 4U || colorPitch_ > 8192U) {
        return false;
    }
    if ((surfaceFormat_ & kNv097SurfaceFormatTypeMask) != (0x1U << 8)) {
        return false;  // only linear PITCH surfaces are rendered into guest RAM
    }
    const std::uint64_t end = static_cast<std::uint64_t>(base) +
                              static_cast<std::uint64_t>(kNv2aPgraphHeight) * colorPitch_;
    if (end > static_cast<std::uint64_t>(ramSize_)) {
        return false;
    }
    if (activeMemory_ != nullptr && end > static_cast<std::uint64_t>(activeMemory_->size())) {
        return false;
    }
    return true;
}

Nv2aPgraph::GuestSurfaceTarget Nv2aPgraph::resolveGuestSurface() const noexcept {
    GuestSurfaceTarget target{};
    if (activeMemory_ == nullptr || !guestSurfaceEnabled()) {
        return target;
    }
    const std::uint32_t base = guestColorSurfaceOffset();
    const std::size_t bytes = static_cast<std::size_t>(kNv2aPgraphHeight) * colorPitch_;
    std::byte* pointer = activeMemory_->ramWritePointer(base, bytes);
    if (pointer == nullptr) {
        return target;
    }
    target.pixels = reinterpret_cast<std::uint8_t*>(pointer);
    target.base = base;
    target.pitch = colorPitch_;
    return target;
}

void Nv2aPgraph::writeGuestPixel(int x, int y, std::uint32_t argb) noexcept {
    const GuestSurfaceTarget guest = resolveGuestSurface();
    if (guest.pixels == nullptr) {
        return;
    }
    if (x < 0 || y < 0 || x >= static_cast<int>(kNv2aPgraphWidth) ||
        y >= static_cast<int>(kNv2aPgraphHeight)) {
        return;
    }
    const std::uint32_t address = guest.base + static_cast<std::uint32_t>(y) * guest.pitch +
                                  static_cast<std::uint32_t>(x) * 4U;
    // Guest pixels are little-endian ARGB words (same as the original byte
    // stores raw[0]=B .. raw[3]=A).
    std::memcpy(guest.pixels + (address - guest.base), &argb, sizeof(argb));
    activeMemory_->notifyRamWrite(address, 4U);
    guestSurfaceActive_ = true;
    ++stats_.guestPixelsWritten;
}

void Nv2aPgraph::clearGuestColor(std::uint32_t xmin, std::uint32_t xmax, std::uint32_t ymin,
                                 std::uint32_t ymax, std::uint32_t argb) noexcept {
    const GuestSurfaceTarget guest = resolveGuestSurface();
    if (guest.pixels == nullptr) {
        return;
    }
    // Phase-15: one reusable row buffer + direct pointer stores (was one
    // std::vector allocation and one GuestMemory::write() per row).
    const std::size_t pixelsPerRow = static_cast<std::size_t>(xmax - xmin) + 1U;
    const std::size_t lineBytes = pixelsPerRow * 4U;
    std::vector<std::uint32_t> line(pixelsPerRow, argb);
    for (std::uint32_t y = ymin; y <= ymax; ++y) {
        const std::uint32_t row = guest.base + y * guest.pitch;
        const std::uint32_t address = row + xmin * 4U;
        std::memcpy(guest.pixels + (row - guest.base) + static_cast<std::size_t>(xmin) * 4U,
                    line.data(), lineBytes);
        activeMemory_->notifyRamWrite(address, lineBytes);
        ++stats_.guestPixelsWritten;
    }
    guestSurfaceActive_ = true;
    ++stats_.guestClears;
}

void Nv2aPgraph::writeShadedPixel(int x, int y, std::uint32_t argb, float z) noexcept {
    if (x < static_cast<int>(clipX0_) || y < static_cast<int>(clipY0_) ||
        x >= static_cast<int>(clipX1_) || y >= static_cast<int>(clipY1_) ||
        x >= static_cast<int>(kNv2aPgraphWidth) || y >= static_cast<int>(kNv2aPgraphHeight)) {
        return;
    }
    const std::size_t index =
        static_cast<std::size_t>(y) * kNv2aPgraphWidth + static_cast<std::size_t>(x);
    const float depth = quantizeDepth(z);
    if (depthTestEnable_) {
        if (!depthCompare(depth, depth_[index])) {
            return;
        }
        if (depthMask_) {
            depth_[index] = depth;
        }
    }
    std::uint32_t& dst = color_[index];
    std::uint32_t color = 0xFF000000U | (argb & 0x00FFFFFFU);
    if (blendEnable_) {
        // Phase 20: alpha blending for the un-inlined paths (lines, points,
        // writeShadedPixel callers). Unsupported constant-colour factors
        // leave the fragment unblended (opaque).
        const PgraphBlendFactor blendSrc = blendSrcFactor();
        const PgraphBlendFactor blendDst = blendDstFactor();
        if (nv2aBlendFactorSupported(blendSrc) && nv2aBlendFactorSupported(blendDst)) {
            const float sr = static_cast<float>((color >> 16) & 0xFFU) / 255.0F;
            const float sg = static_cast<float>((color >> 8) & 0xFFU) / 255.0F;
            const float sb = static_cast<float>(color & 0xFFU) / 255.0F;
            const float sa = static_cast<float>((argb >> 24) & 0xFFU) / 255.0F;
            const float dr = static_cast<float>((dst >> 16) & 0xFFU) / 255.0F;
            const float dg = static_cast<float>((dst >> 8) & 0xFFU) / 255.0F;
            const float db = static_cast<float>(dst & 0xFFU) / 255.0F;
            color = 0xFF000000U |
                    (static_cast<std::uint32_t>(floatToByte(
                         nv2aBlendChannel(blendSrc, blendDst, sr, dr, sa))) << 16) |
                    (static_cast<std::uint32_t>(floatToByte(
                         nv2aBlendChannel(blendSrc, blendDst, sg, dg, sa))) << 8) |
                    static_cast<std::uint32_t>(floatToByte(
                         nv2aBlendChannel(blendSrc, blendDst, sb, db, sa)));
            ++stats_.blendedPixels;
        }
    }
    if ((colorMask_ & kNv097ColorMaskRed) != 0U) {
        dst = (dst & ~0x00FF0000U) | (color & 0x00FF0000U);
    }
    if ((colorMask_ & kNv097ColorMaskGreen) != 0U) {
        dst = (dst & ~0x0000FF00U) | (color & 0x0000FF00U);
    }
    if ((colorMask_ & kNv097ColorMaskBlue) != 0U) {
        dst = (dst & ~0x000000FFU) | (color & 0x000000FFU);
    }
    dst |= 0xFF000000U;
    ++stats_.shadedPixels;
    if (guestSurfaceEnabled()) {
        writeGuestPixel(x, y, color);
    }
}

std::uint32_t Nv2aPgraph::colorPixel(std::uint32_t x, std::uint32_t y) const noexcept {
    if (x >= kNv2aPgraphWidth || y >= kNv2aPgraphHeight ||
        color_.size() != kSurfacePixels) {
        return 0U;
    }
    return color_[static_cast<std::size_t>(y) * kNv2aPgraphWidth + x];
}

float Nv2aPgraph::depthPixel(std::uint32_t x, std::uint32_t y) const noexcept {
    if (x >= kNv2aPgraphWidth || y >= kNv2aPgraphHeight ||
        depth_.size() != kSurfacePixels) {
        return 1.0F;
    }
    return depth_[static_cast<std::size_t>(y) * kNv2aPgraphWidth + x];
}

void Nv2aPgraph::drawTriangleLegacy(const PgraphVertex& a,
                                     const PgraphVertex& b,
                                     const PgraphVertex& c,
                                     const GuestMemory* memory) {
    ensureSurface();
    hasFrame_ = true;
    dirty_ = true;

    const double ax = static_cast<double>(a.x);
    const double ay = static_cast<double>(a.y);
    const double bx = static_cast<double>(b.x);
    const double by = static_cast<double>(b.y);
    const double cx = static_cast<double>(c.x);
    const double cy = static_cast<double>(c.y);
    const double area = (bx - ax) * (cy - ay) - (by - ay) * (cx - ax);
    if (std::fabs(area) < 1e-9) {
        return;  // degenerate
    }
    if (cullFaceEnable_) {
        // In y-down screen space a clockwise clip-space triangle has area > 0.
        const bool ccw = area < 0.0;
        const bool frontIsCw = frontFace_ == 0x0900U;
        const bool frontFacing = (ccw != frontIsCw);
        const std::uint32_t mode = cullFace_ & 0x0FFFU;
        const bool cullFront = (mode == 0x404U) || (mode == 0x408U);  // GL_FRONT / FRONT_AND_BACK
        const bool cullBack = (mode == 0x405U) || (mode == 0x408U);   // GL_BACK  / FRONT_AND_BACK
        if ((!frontFacing && cullBack) || (frontFacing && cullFront)) {
            return;
        }
    }
    ++stats_.triangles;

    const double minXd = std::min(ax, std::min(bx, cx));
    const double maxXd = std::max(ax, std::max(bx, cx));
    const double minYd = std::min(ay, std::min(by, cy));
    const double maxYd = std::max(ay, std::max(by, cy));
    if (maxXd <= static_cast<double>(clipX0_) || minXd >= static_cast<double>(clipX1_) ||
        maxYd <= static_cast<double>(clipY0_) || minYd >= static_cast<double>(clipY1_)) {
        return;
    }
    const int minX = std::max(static_cast<int>(clipX0_),
                              static_cast<int>(std::floor(std::max(minXd, static_cast<double>(clipX0_)))));
    const int maxX = std::min(static_cast<int>(clipX1_) - 1,
                              static_cast<int>(std::ceil(std::min(maxXd, static_cast<double>(clipX1_)))) - 1);
    const int minY = std::max(static_cast<int>(clipY0_),
                              static_cast<int>(std::floor(std::max(minYd, static_cast<double>(clipY0_)))));
    const int maxY = std::min(static_cast<int>(clipY1_) - 1,
                              static_cast<int>(std::ceil(std::min(maxYd, static_cast<double>(clipY1_)))) - 1);
    if (minX > maxX || minY > maxY) {
        return;
    }

    const bool perspective = (a.w != 1.0F || b.w != 1.0F || c.w != 1.0F);

    const double invWa = 1.0 / static_cast<double>((a.w > 1e-6F) ? a.w : 1.0F);
    const double invWb = 1.0 / static_cast<double>((b.w > 1e-6F) ? b.w : 1.0F);
    const double invWc = 1.0 / static_cast<double>((c.w > 1e-6F) ? c.w : 1.0F);
    // Phase-15 hot-loop hoisting: resolve the guest surface pointer once,
    // cache the depth/colour-mask state, and inline writeShadedPixel()'s work
    // (the loop bounds are already clipped to the surface, so the per-pixel
    // clip/bounds checks and the guestSurfaceEnabled() + GuestMemory::write()
    // round trip per pixel are no longer needed).
    const GuestSurfaceTarget guest = resolveGuestSurface();
    std::uint8_t* const guestPixels = guest.pixels;
    const std::uint32_t guestPitch = guest.pitch;
    const std::uint32_t colorMask = colorMask_;
    const bool fullColorMask = (colorMask & (kNv097ColorMaskRed | kNv097ColorMaskGreen |
                                              kNv097ColorMaskBlue)) ==
                               (kNv097ColorMaskRed | kNv097ColorMaskGreen | kNv097ColorMaskBlue);
    const bool depthTest = depthTestEnable_;
    const bool depthWrite = depthMask_;
    const PgraphDepthFunc depthFunc = depthFunc_;
    const PgraphZetaFormat depthFormat = zetaFormat();
    // Phase-16 hot-loop hoisting: keep the per-pixel row pointers, the
    // invariant state and the aligned guest-store path in locals.
    std::uint32_t* const colorPixels = color_.data();
    float* const depthPixels = depth_.data();
    const bool sampleTex = textureEnabled_ && memory != nullptr;
    // Phase 20: alpha blending state hoisted out of the pixel loop.
    const bool blendOn = blendEnable_ && blendSupported();
    const PgraphBlendFactor blendSrc = blendSrcFactor();
    const PgraphBlendFactor blendDst = blendDstFactor();
    std::uint64_t shaded = 0;
    std::uint64_t blendedPixels = 0;
    std::uint64_t guestWrites = 0;
    for (int y = minY; y <= maxY; ++y) {
        const double py = static_cast<double>(y) + 0.5;
        const std::size_t rowBase = static_cast<std::size_t>(y) * kNv2aPgraphWidth;
        std::uint32_t* const colorRow = colorPixels + rowBase;
        float* const depthRow = depthPixels + rowBase;
        std::uint8_t* const guestRow = guestPixels != nullptr
                                           ? guestPixels + static_cast<std::size_t>(y) * guestPitch
                                           : nullptr;
        const bool guestRowAligned =
            guestRow != nullptr && ((reinterpret_cast<std::uintptr_t>(guestRow) & 3U) == 0U);
        std::uint32_t* const guestRow32 =
            guestRowAligned ? reinterpret_cast<std::uint32_t*>(guestRow) : nullptr;
        for (int x = minX; x <= maxX; ++x) {
            const double px = static_cast<double>(x) + 0.5;
            // Edge functions: w0 for vertex a (edge b->c), w1 for b (c->a), w2 for c (a->b).
            const double w0 = (cx - bx) * (py - by) - (cy - by) * (px - bx);
            const double w1 = (ax - cx) * (py - cy) - (ay - cy) * (px - cx);
            const double w2 = (bx - ax) * (py - ay) - (by - ay) * (px - ax);
            // Both windings are accepted (no face culling in phase 7).
            if (area > 0.0) {
                if (w0 < 0.0 || w1 < 0.0 || w2 < 0.0) {
                    continue;
                }
            } else if (w0 > 0.0 || w1 > 0.0 || w2 > 0.0) {
                continue;
            }
            const double l0 = w0 / area;
            const double l1 = w1 / area;
            const double l2 = w2 / area;

            double p0 = l0;
            double p1 = l1;
            double p2 = l2;
            if (perspective) {
                p0 = l0 * invWa;
                p1 = l1 * invWb;
                p2 = l2 * invWc;
                const double sum = p0 + p1 + p2;
                if (!(sum > 1e-12)) {
                    continue;
                }
                p0 /= sum;
                p1 /= sum;
                p2 /= sum;
            }

            // Phase-16 true Early-Z: depth test (and depth write on pass)
            // before colour/texture shading. Z is only interpolated when the
            // depth test is enabled (identical output otherwise).
            if (depthTest) {
                const double z = l0 * static_cast<double>(a.z) + l1 * static_cast<double>(b.z) +
                                 l2 * static_cast<double>(c.z);
                const float depth = nv2aQuantizeDepthFor(depthFormat, static_cast<float>(z));
                if (!nv2aDepthCompareFor(depthFunc, depth, depthRow[x])) {
                    continue;
                }
                if (depthWrite) {
                    depthRow[x] = depth;
                }
            }

            double r = p0 * a.r + p1 * b.r + p2 * c.r;
            double g = p0 * a.g + p1 * b.g + p2 * c.g;
            double bl = p0 * a.b + p1 * b.b + p2 * c.b;
            if (sampleTex) {
                const float u = static_cast<float>(p0 * a.u + p1 * b.u + p2 * c.u);
                const float v = static_cast<float>(p0 * a.v + p1 * b.v + p2 * c.v);
                std::uint32_t texel = 0;
                if (sampleTexture(*memory, u, v, texel)) {
                    r *= byteToUnit((texel >> 16) & 0xFFU);
                    g *= byteToUnit((texel >> 8) & 0xFFU);
                    bl *= byteToUnit(texel & 0xFFU);
                }
            }
            // Output is normally opaque (0xFF alpha). Phase 20: with alpha
            // blending enabled, the fragment colour is blended with the
            // destination pixel using the fragment alpha (interpolated
            // diffuse alpha) and the programmed SET_BLEND factors; the
            // stored alpha stays opaque.
            std::uint32_t color;
            if (blendOn) {
                const double al = p0 * a.a + p1 * b.a + p2 * c.a;
                const float sr = clamp01(static_cast<float>(r));
                const float sg = clamp01(static_cast<float>(g));
                const float sb = clamp01(static_cast<float>(bl));
                const float sa = clamp01(static_cast<float>(al));
                const std::uint32_t dstColor = colorRow[x];
                const float dr = static_cast<float>((dstColor >> 16) & 0xFFU) / 255.0F;
                const float dg = static_cast<float>((dstColor >> 8) & 0xFFU) / 255.0F;
                const float db = static_cast<float>(dstColor & 0xFFU) / 255.0F;
                color = 0xFF000000U |
                        (static_cast<std::uint32_t>(floatToByte(
                             nv2aBlendChannel(blendSrc, blendDst, sr, dr, sa))) << 16) |
                        (static_cast<std::uint32_t>(floatToByte(
                             nv2aBlendChannel(blendSrc, blendDst, sg, dg, sa))) << 8) |
                        static_cast<std::uint32_t>(floatToByte(
                             nv2aBlendChannel(blendSrc, blendDst, sb, db, sa)));
                ++blendedPixels;
            } else {
                color = 0xFF000000U |
                       (static_cast<std::uint32_t>(floatToByte(static_cast<float>(r))) << 16) |
                       (static_cast<std::uint32_t>(floatToByte(static_cast<float>(g))) << 8) |
                       static_cast<std::uint32_t>(floatToByte(static_cast<float>(bl)));
            }

            if (fullColorMask) {
                colorRow[x] = color;
            } else {
                std::uint32_t& dst = colorRow[x];
                if ((colorMask & kNv097ColorMaskRed) != 0U) {
                    dst = (dst & ~0x00FF0000U) | (color & 0x00FF0000U);
                }
                if ((colorMask & kNv097ColorMaskGreen) != 0U) {
                    dst = (dst & ~0x0000FF00U) | (color & 0x0000FF00U);
                }
                if ((colorMask & kNv097ColorMaskBlue) != 0U) {
                    dst = (dst & ~0x000000FFU) | (color & 0x000000FFU);
                }
                dst |= 0xFF000000U;
            }
            ++shaded;
            if (guestRow != nullptr) {
                if (guestRowAligned) {
                    guestRow32[x] = color;
                } else {
                    std::memcpy(guestRow + static_cast<std::size_t>(x) * 4U, &color, sizeof(color));
                }
                ++guestWrites;
            }
        }
    }
    if (shaded > 0U) {
        stats_.shadedPixels += shaded;
    }
    if (blendedPixels > 0U) {
        stats_.blendedPixels += blendedPixels;
    }
    if (guestWrites > 0U && guestPixels != nullptr && activeMemory_ != nullptr) {
        guestSurfaceActive_ = true;
        stats_.guestPixelsWritten += guestWrites;
        // One block-cache notification for the drawn bounding-box rows
        // (the old per-pixel path notified the cache for each written pixel;
        // framebuffer pages never hold code, so this is equivalent).
        const std::uint32_t firstAddress = guest.base +
                                           static_cast<std::uint32_t>(minY) * guestPitch +
                                           static_cast<std::uint32_t>(minX) * 4U;
        const std::uint32_t endAddress = guest.base +
                                         static_cast<std::uint32_t>(maxY) * guestPitch +
                                         (static_cast<std::uint32_t>(maxX) + 1U) * 4U;
        activeMemory_->notifyRamWrite(firstAddress, static_cast<std::size_t>(endAddress - firstAddress));
    }
}

void Nv2aPgraph::drawLine(const PgraphVertex& a, const PgraphVertex& b, const GuestMemory* memory) {
    if (gpuDrawCapture_ && !drawListFailed_) {
        // Lines are not offloaded in phase 17: mark the frame failed so the
        // caller falls back to the CPU path, and rasterise this line on CPU.
        failGpuDrawList(GpuDrawFailReason::Primitive);
    }
    ensureSurface();
    hasFrame_ = true;
    dirty_ = true;
    ++stats_.lines;

    const double dx = static_cast<double>(b.x) - static_cast<double>(a.x);
    const double dy = static_cast<double>(b.y) - static_cast<double>(a.y);
    const double maxDelta = std::max(std::fabs(dx), std::fabs(dy));
    const int steps = static_cast<int>(std::min(2048.0, std::max(1.0, std::ceil(maxDelta))));
    for (int i = 0; i <= steps; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(steps);
        const int px = static_cast<int>(std::floor((static_cast<double>(a.x) + dx * t)));
        const int py = static_cast<int>(std::floor((static_cast<double>(a.y) + dy * t)));
        if (px < static_cast<int>(clipX0_) || px >= static_cast<int>(clipX1_) ||
            py < static_cast<int>(clipY0_) || py >= static_cast<int>(clipY1_)) {
            continue;
        }
        PgraphVertex vertex;
        vertex.r = a.r + (b.r - a.r) * t;
        vertex.g = a.g + (b.g - a.g) * t;
        vertex.b = a.b + (b.b - a.b) * t;
        vertex.a = a.a + (b.a - a.a) * t;
        vertex.u = a.u + (b.u - a.u) * t;
        vertex.v = a.v + (b.v - a.v) * t;
        std::uint32_t texel = 0;
        if (textureEnabled_ && memory != nullptr && sampleTexture(*memory, vertex.u, vertex.v, texel)) {
            vertex.r *= byteToUnit((texel >> 16) & 0xFFU);
            vertex.g *= byteToUnit((texel >> 8) & 0xFFU);
            vertex.b *= byteToUnit(texel & 0xFFU);
            vertex.a *= byteToUnit((texel >> 24) & 0xFFU);
        }
        const std::uint32_t argb = (static_cast<std::uint32_t>(floatToByte(vertex.a)) << 24) |
                                   (static_cast<std::uint32_t>(floatToByte(vertex.r)) << 16) |
                                   (static_cast<std::uint32_t>(floatToByte(vertex.g)) << 8) |
                                   static_cast<std::uint32_t>(floatToByte(vertex.b));
        const float z = a.z + (b.z - a.z) * t;
        writeShadedPixel(px, py, argb, z);
    }
}

void Nv2aPgraph::drawPoint(const PgraphVertex& vertex, const GuestMemory* memory) {
    if (gpuDrawCapture_ && !drawListFailed_) {
        failGpuDrawList(GpuDrawFailReason::Primitive);
    }
    ensureSurface();
    hasFrame_ = true;
    dirty_ = true;
    ++stats_.points;

    PgraphVertex shaded = vertex;
    std::uint32_t texel = 0;
    if (textureEnabled_ && memory != nullptr && sampleTexture(*memory, vertex.u, vertex.v, texel)) {
        shaded.r *= byteToUnit((texel >> 16) & 0xFFU);
        shaded.g *= byteToUnit((texel >> 8) & 0xFFU);
        shaded.b *= byteToUnit(texel & 0xFFU);
        shaded.a *= byteToUnit((texel >> 24) & 0xFFU);
    }
    const std::uint32_t argb = (static_cast<std::uint32_t>(floatToByte(shaded.a)) << 24) |
                               (static_cast<std::uint32_t>(floatToByte(shaded.r)) << 16) |
                               (static_cast<std::uint32_t>(floatToByte(shaded.g)) << 8) |
                               static_cast<std::uint32_t>(floatToByte(shaded.b));
    const int px = static_cast<int>(std::floor(static_cast<double>(vertex.x)));
    const int py = static_cast<int>(std::floor(static_cast<double>(vertex.y)));
    writeShadedPixel(px, py, argb, vertex.z);
}

// --- Texture sampling -------------------------------------------------------

std::uint32_t Nv2aPgraph::mortonIndex2D(std::uint32_t x,
                                        std::uint32_t y,
                                        std::uint32_t width,
                                        std::uint32_t height) noexcept {
    // Build bit masks that interleave x and y bit positions (x gets the lower
    // position of every pair while both dimensions still have bits left),
    // matching the NV2A Z-order layout for non-square power-of-two textures.
    std::uint32_t maskX = 0U;
    std::uint32_t maskY = 0U;
    std::uint32_t bit = 1U;
    std::uint32_t maskBit = 1U;
    for (;;) {
        bool done = true;
        if (bit < width) {
            maskX |= maskBit;
            maskBit <<= 1;
            done = false;
        }
        if (bit < height) {
            maskY |= maskBit;
            maskBit <<= 1;
            done = false;
        }
        if (done) {
            break;
        }
        bit <<= 1;
    }
    auto deposit = [](std::uint32_t value, std::uint32_t mask) noexcept -> std::uint32_t {
        std::uint32_t result = 0U;
        std::uint32_t sourceBit = 1U;
        for (std::uint32_t targetBit = 1U; targetBit != 0U; targetBit <<= 1) {
            if ((mask & targetBit) != 0U) {
                if ((value & sourceBit) != 0U) {
                    result |= targetBit;
                }
                sourceBit <<= 1;
            }
        }
        return result;
    };
    return deposit(x, maskX) | deposit(y, maskY);
}

// --- Phase 14: PGRAPH MMIO, array draws, vertex program ---------------------

bool Nv2aPgraph::dmaBlocked() const noexcept {
    return (pgraphFifo_ & kNv2aPgraphFifoAccess) == 0U || waitingForNop_;
}

bool Nv2aPgraph::mmioRead(std::uint32_t offset, std::uint32_t& value) const noexcept {
    switch (offset) {
        case kNv2aOffPgraphIntr: value = pgraphIntr_; return true;
        case kNv2aOffPgraphIntrEn: value = pgraphIntrEn_; return true;
        case kNv2aOffPgraphNsource: value = nsource_; return true;
        case kNv2aOffPgraphStatus: value = 0U; return true;
        case kNv2aOffPgraphTrappedAddr: value = trappedAddress_; return true;
        case kNv2aOffPgraphTrappedDataLow: value = trappedDataLow_; return true;
        case kNv2aOffPgraphFifo: value = pgraphFifo_; return true;
        case kNv2aOffPgraphParameterA: value = parameterA_; return true;
        case kNv2aOffPgraphParameterB: value = parameterB_; return true;
        default: return false;
    }
}

bool Nv2aPgraph::mmioWrite(std::uint32_t offset, std::uint32_t value) noexcept {
    switch (offset) {
        case kNv2aOffPgraphIntr:
            pgraphIntr_ &= ~value;
            if ((pgraphIntr_ & kNv2aPgraphIntrError) == 0U) {
                waitingForNop_ = false;
            }
            return true;
        case kNv2aOffPgraphIntrEn:
            pgraphIntrEn_ = value;
            return true;
        case kNv2aOffPgraphFifo:
            pgraphFifo_ = value;
            return true;
        case kNv2aOffPgraphParameterA:
            parameterA_ = value;
            return true;
        case kNv2aOffPgraphParameterB:
            parameterB_ = value;
            return true;
        case kNv2aOffPgraphStatus:
        case kNv2aOffPgraphNsource:
        case kNv2aOffPgraphTrappedAddr:
        case kNv2aOffPgraphTrappedDataLow:
            return true;  // read-only / read-mostly status registers
        default:
            return false;
    }
}

bool Nv2aPgraph::fetchVertexArray(std::uint32_t vertexIndex,
                                  const GuestMemory& memory,
                                  float input[16][4]) const noexcept {
    for (std::uint32_t attr = 0; attr < kNv2aVshInputCount; ++attr) {
        input[attr][0] = 0.0F;
        input[attr][1] = 0.0F;
        input[attr][2] = 0.0F;
        input[attr][3] = 1.0F;
    }
    ++const_cast<Nv2aPgraph*>(this)->stats_.vertexFetches;
    for (std::uint32_t attr = 0; attr < kNv2aVshInputCount; ++attr) {
        const VertexArrayFormat& array = vertexArrays_[attr];
        const std::uint32_t type = array.format & kNv097VertexArrayFormatTypeMask;
        const std::uint32_t size = (array.format & kNv097VertexArrayFormatSizeMask) >>
                                   kNv097VertexArrayFormatSizeShift;
        const std::uint32_t stride = array.format >> kNv097VertexArrayFormatStrideShift;
        if (size == 0U) {
            continue;  // attribute not supplied by an array
        }
        std::uint32_t elementSize = 4U;
        if (type == kNv097VertexArrayFormatTypeS32K) {
            elementSize = 2U;
        } else if (type != kNv097VertexArrayFormatTypeF && type != 1U) {
            continue;  // unsupported packed format: keep default value
        }
        const std::uint32_t address = array.offset + vertexIndex * stride;
        for (std::uint32_t c = 0; c < size && c < 4U; ++c) {
            const std::uint32_t componentAddress = address + c * elementSize;
            if (elementSize == 4U) {
                std::array<std::byte, 4> raw{};
                if (!memory.read(componentAddress, std::span<std::byte>(raw.data(), raw.size()))) {
                    return false;
                }
                const std::uint32_t bits =
                    static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(raw[0])) |
                    (static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(raw[1])) << 8) |
                    (static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(raw[2])) << 16) |
                    (static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(raw[3])) << 24);
                if (type == kNv097VertexArrayFormatTypeF) {
                    input[attr][c] = bitsToFloat(bits);
                } else if (type == 1U) {  // S1 (signed 16-bit fixed point <= 1, little pair)
                    const std::int16_t low = static_cast<std::int16_t>(bits & 0xFFFFU);
                    input[attr][c] = std::max(-1.0F, static_cast<float>(low) / 32767.0F);
                }
            } else {
                std::array<std::byte, 2> raw{};
                if (!memory.read(componentAddress, std::span<std::byte>(raw.data(), raw.size()))) {
                    return false;
                }
                const std::int16_t value = static_cast<std::int16_t>(
                    static_cast<std::uint16_t>(std::to_integer<std::uint8_t>(raw[0])) |
                    (static_cast<std::uint16_t>(std::to_integer<std::uint8_t>(raw[1])) << 8));
                input[attr][c] = static_cast<float>(value);
            }
        }
        // Missing components keep the NV2A default (0, 0, 0, 1); only the
        // last supplied component is promoted to 1.0 when size < 4 and the
        // attribute is colour/diffuse style? The hardware pads with the
        // defaults above (w = 1).
    }
    return true;
}

bool Nv2aPgraph::runTransformProgram(const float input[16][4], float output[13][4]) noexcept {
    if (programStart_ >= kNv2aMaxTransformProgramLength) {
        return false;
    }
    float temp[12][4] = {};
    float context[192][4] = {};
    for (std::uint32_t i = 0; i < kNv2aVshConstantCount; ++i) {
        for (int c = 0; c < 4; ++c) {
            context[i][c] = bitsToFloat(constants_[i][static_cast<std::size_t>(c)]);
        }
    }
    for (std::uint32_t i = 0; i < kNv2aVshOutputCount; ++i) {
        output[i][0] = 0.0F;
        output[i][1] = 0.0F;
        output[i][2] = 0.0F;
        output[i][3] = 1.0F;
    }
    float address[4] = {0.0F, 0.0F, 0.0F, 0.0F};
    bool finished = false;
    std::uint32_t instructions = 0;
    for (std::uint32_t slot = programStart_; slot < kNv2aMaxTransformProgramLength; ++slot) {
        VshOperation mac, ilu;
        bool isFinal = false;
        vshParseStep(program_[slot].data(), mac, ilu, isFinal);
        if (mac.opcode != kVshNop || ilu.opcode != kVshNop) {
            float macInputs[3][4] = {};
            float iluInput[4] = {};
            for (int i = 0; i < 3; ++i) {
                vshFetchInput(mac.inputs[i], input, temp, output, context, address, macInputs[i]);
            }
            vshFetchInput(ilu.inputs[0], input, temp, output, context, address, iluInput);
            if (mac.opcode != kVshNop) {
                float result[4] = {};
                vshMacOp(mac.opcode, macInputs, result, address);
                vshWriteOutputs(mac.outputs, result, temp, output, context, address);
            }
            if (ilu.opcode != kVshNop) {
                float result[4] = {};
                vshIluOp(ilu.opcode, iluInput, result);
                vshWriteOutputs(ilu.outputs, result, temp, output, context, address);
            }
            ++instructions;
        }
        if (isFinal) {
            finished = true;
            break;
        }
    }
    ++stats_.vshExecutions;
    stats_.vshInstructions += instructions;
    // Note: context writes to program constants are kept local to this vertex.
    return finished;
}

void Nv2aPgraph::drawArrays(std::uint32_t parameter, const GuestMemory& memory) {
    ++stats_.drawArraysCalls;
    const std::uint32_t count = ((parameter >> 24) & 0xFFU) + 1U;
    const std::uint32_t start = parameter & 0x00FFFFFFU;
    if (primitive_ == PgraphPrimitive::End) {
        return;
    }
    if (count > 256U) {
        return;  // safety bound for malformed DRAW_ARRAYS
    }
    activeMemory_ = const_cast<GuestMemory*>(&memory);
    for (std::uint32_t i = 0; i < count; ++i) {
        float input[16][4];
        if (!fetchVertexArray(start + i, memory, input)) {
            return;
        }
        PgraphVertex vertex;
        float out[13][4];
        if (transformExecMode_ == kNv097TransformExecModeProgram && runTransformProgram(input, out)) {
            vertex.x = out[0][0];
            vertex.y = out[0][1];
            // NV2A vertex programs emit screen-space xy and depth scaled to the
            // 24-bit zeta range (clipRange.y = 0xFFFFFF for Z24S8).
            vertex.z = out[0][2] / 16777215.0F;
            vertex.w = 1.0F;
            vertex.r = clamp01(out[3][0]);
            vertex.g = clamp01(out[3][1]);
            vertex.b = clamp01(out[3][2]);
            vertex.a = clamp01(out[3][3]);
            vertex.u = out[9][0];
            vertex.v = out[9][1];
        } else {
            vertex.x = input[0][0];
            vertex.y = input[0][1];
            vertex.z = input[0][2];
            vertex.w = (input[0][3] > 0.0F) ? input[0][3] : 1.0F;
            vertex.r = clamp01(input[3][0]);
            vertex.g = clamp01(input[3][1]);
            vertex.b = clamp01(input[3][2]);
            vertex.a = clamp01(input[3][3]);
            vertex.u = input[9][0];
            vertex.v = input[9][1];
        }
        appendVertex(vertex, &memory);
    }
}

// --- Presentation -----------------------------------------------------------

bool Nv2aPgraph::presentToFramebuffer(Framebuffer& framebuffer) {
    if (!hasFrame_ || color_.size() != kSurfacePixels) {
        return false;
    }
    framebuffer.presentGuestBuffer(color_.data(), kNv2aPgraphWidth, kNv2aPgraphHeight);
    dirty_ = false;
    ++stats_.framesPresented;
    return true;
}

}  // namespace cairn
