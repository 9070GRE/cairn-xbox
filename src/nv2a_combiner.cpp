#include "cairn/nv2a_pgraph.hpp"

#include "cairn/guest_memory.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace cairn {

namespace {

inline float clamp01ForCombiner(float value) noexcept {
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
    return static_cast<std::uint8_t>(clamp01ForCombiner(value) * 255.0F + 0.5F);
}

inline float byteToUnit(std::uint32_t value) noexcept {
    return static_cast<float>(value & 0xFFU) / 255.0F;
}

// ---------------------------------------------------------------------------
// Phase-15 NV2A register combiner basics
//
// Implements the general-combiner input/output word formats and evaluation
// semantics documented by NV_register_combiners / nxdk lib/pbkit/nv_regs.h,
// matching xemu's hw/xbox/nv2a/pgraph/glsl/psh.c pixel-shader generator:
//   general stage i:  ab = A(x)B   (or dot(A,B) for RGB)
//                     cd = C(x)D   (or dot(C,D) for RGB)
//                     muxsum = ab + cd   or   (r0.a condition ? cd : ab)
//                     each of ab / cd / muxsum is transformed by the stage
//                     OP mapping and clamped to [-1, 1], then written to the
//                     programmed destination register (AB_DST/CD_DST/SUM_DST).
//   final combiner:   rgb = D + mix(C, B, A);  a = G
// Inputs used: v0 = vertex diffuse colour, C0/C1 = factor constants, T0 =
// sampled texture 0 (t1..t3 stay PS_TEXTUREMODES_NONE = (0,0,0,1)), R0/R1 =
// stage accumulators, V1R0_SUM and EF_PROD as in xemu. v1 (specular) is not
// produced by the phase-14 vertex pipeline and therefore stays zero.
// ---------------------------------------------------------------------------
struct RcVec3 {
    float r = 0.0F, g = 0.0F, b = 0.0F;
};
struct RcVec4 {
    float r = 0.0F, g = 0.0F, b = 0.0F, a = 0.0F;
};
struct RcInput {
    std::uint32_t reg = 0;
    std::uint32_t chan = 0;  // 0x10 = alpha channel (.aaa / .a), else .rgb / .b
    std::uint32_t mod = 0;   // 0x00..0xE0 input mapping
};
struct RcOutput {
    std::uint32_t cdDst = 0;
    std::uint32_t abDst = 0;
    std::uint32_t sumDst = 0;
    std::uint32_t flags = 0;
    std::uint32_t mapping = 0;  // (flags & 0x38)
    bool cdDot = false;
    bool abDot = false;
    bool mux = false;
    bool abBlueToAlpha = false;
    bool cdBlueToAlpha = false;
};

inline RcInput rcParseInput(std::uint32_t byte) noexcept {
    return RcInput{byte & 0x0FU, byte & 0x10U, byte & 0xE0U};
}

inline RcOutput rcParseOutput(std::uint32_t word) noexcept {
    RcOutput out;
    out.cdDst = word & 0x0FU;
    out.abDst = (word >> 4) & 0x0FU;
    out.sumDst = (word >> 8) & 0x0FU;
    out.flags = word >> 12;
    out.cdDot = (out.flags & 1U) != 0U;
    out.abDot = (out.flags & 2U) != 0U;
    out.mux = (out.flags & 4U) != 0U;
    out.mapping = out.flags & 0x38U;
    out.cdBlueToAlpha = (out.flags & 0x40U) != 0U;
    out.abBlueToAlpha = (out.flags & 0x80U) != 0U;
    return out;
}

inline float rcMax0(float x) noexcept { return x > 0.0F ? x : 0.0F; }

// Input mapping (xemu get_input_var): UNSIGNED_IDENTITY .. SIGNED_NEGATE.
inline float rcMapInput(float x, std::uint32_t mod) noexcept {
    switch (mod & 0xE0U) {
        case 0x00U:
            return rcMax0(x);  // UNSIGNED_IDENTITY
        case 0x20U: {          // UNSIGNED_INVERT: 1 - clamp(x, 0, 1)
            float c = rcMax0(x);
            if (c > 1.0F) {
                c = 1.0F;
            }
            return 1.0F - c;
        }
        case 0x40U:
            return 2.0F * rcMax0(x) - 1.0F;  // EXPAND_NORMAL
        case 0x60U:
            return -2.0F * rcMax0(x) + 1.0F;  // EXPAND_NEGATE
        case 0x80U:
            return rcMax0(x) - 0.5F;  // HALFBIAS_NORMAL
        case 0xA0U:
            return -rcMax0(x) + 0.5F;  // HALFBIAS_NEGATE
        case 0xC0U:
            return x;  // SIGNED_IDENTITY
        case 0xE0U:
            return -x;  // SIGNED_NEGATE
        default:
            return x;
    }
}

// Stage output mapping (xemu get_output): IDENTITY .. SHIFTRIGHT_1.
inline float rcMapOutput(float x, std::uint32_t mapping) noexcept {
    switch (mapping & 0x38U) {
        case 0x08U:
            return x - 0.5F;  // BIAS
        case 0x10U:
            return x * 2.0F;  // SHIFTLEFT_1
        case 0x18U:
            return (x - 0.5F) * 2.0F;  // SHIFTLEFT_1_BIAS
        case 0x20U:
            return x * 4.0F;  // SHIFTLEFT_2
        case 0x30U:
            return x / 2.0F;  // SHIFTRIGHT_1
        case 0x00U:
        default:
            return x;  // IDENTITY
    }
}

inline float rcClampSigned(float x) noexcept {
    return x < -1.0F ? -1.0F : (x > 1.0F ? 1.0F : x);
}

inline RcVec3 rcClampSigned3(const RcVec3& v) noexcept {
    return RcVec3{rcClampSigned(v.r), rcClampSigned(v.g), rcClampSigned(v.b)};
}

struct RcState {
    RcVec4 c0{}, c1{}, fog{}, v0{}, v1{}, t0{}, t1{}, t2{}, t3{}, r0{}, r1{};
    RcVec4 varE{}, varF{};  // final combiner E/F (for EF_PROD)
    bool clampSum = false;
    bool invV1 = false;
    bool invR0 = false;
    bool muxMsb = false;
};

inline RcVec4 rcGetVar(const RcState& st, std::uint32_t reg) noexcept {
    switch (reg) {
        case 0x01U:
            return st.c0;
        case 0x02U:
            return st.c1;
        case 0x03U:
            return st.fog;
        case 0x04U:
            return st.v0;
        case 0x05U:
            return st.v1;
        case 0x08U:
            return st.t0;
        case 0x09U:
            return st.t1;
        case 0x0AU:
            return st.t2;
        case 0x0BU:
            return st.t3;
        case 0x0CU:
            return st.r0;
        case 0x0DU:
            return st.r1;
        case 0x0EU: {  // V1R0_SUM: rgb = (v1 or 1-v1) + (r0 or 1-r0), a = 0
            RcVec4 a = st.v1;
            RcVec4 b = st.r0;
            if (st.invV1) {
                a.r = 1.0F - a.r;
                a.g = 1.0F - a.g;
                a.b = 1.0F - a.b;
            }
            if (st.invR0) {
                b.r = 1.0F - b.r;
                b.g = 1.0F - b.g;
                b.b = 1.0F - b.b;
            }
            RcVec4 out;
            out.r = a.r + b.r;
            out.g = a.g + b.g;
            out.b = a.b + b.b;
            out.a = 0.0F;
            if (st.clampSum) {
                out.r = out.r < 0.0F ? 0.0F : (out.r > 1.0F ? 1.0F : out.r);
                out.g = out.g < 0.0F ? 0.0F : (out.g > 1.0F ? 1.0F : out.g);
                out.b = out.b < 0.0F ? 0.0F : (out.b > 1.0F ? 1.0F : out.b);
            }
            return out;
        }
        case 0x0FU: {  // EF_PROD: vec4(E * F, 0)
            RcVec4 out;
            out.r = st.varE.r * st.varF.r;
            out.g = st.varE.g * st.varF.g;
            out.b = st.varE.b * st.varF.b;
            out.a = 0.0F;
            return out;
        }
        case 0x00U:
        default:
            return RcVec4{};
    }
}

// RGB input: chan 0 selects .rgb, chan 0x10 selects .aaa; mapping applied.
inline RcVec3 rcReadColorInput(const RcState& st, std::uint32_t byte) noexcept {
    const RcInput in = rcParseInput(byte);
    const RcVec4 reg = rcGetVar(st, in.reg);
    if ((in.chan & 0x10U) != 0U) {
        const float v = rcMapInput(reg.a, in.mod);
        return RcVec3{v, v, v};
    }
    return RcVec3{rcMapInput(reg.r, in.mod), rcMapInput(reg.g, in.mod), rcMapInput(reg.b, in.mod)};
}

// Alpha input: chan 0 selects .b, chan 0x10 selects .a; mapping applied.
inline float rcReadAlphaInput(const RcState& st, std::uint32_t byte) noexcept {
    const RcInput in = rcParseInput(byte);
    const RcVec4 reg = rcGetVar(st, in.reg);
    const float raw = ((in.chan & 0x10U) != 0U) ? reg.a : reg.b;
    return rcMapInput(raw, in.mod);
}

inline RcVec4* rcDestRegister(RcState& st, std::uint32_t dst) noexcept {
    switch (dst) {
        case 0x01U: return &st.c0;
        case 0x02U: return &st.c1;
        case 0x03U: return &st.fog;
        case 0x04U: return &st.v0;
        case 0x05U: return &st.v1;
        case 0x08U: return &st.t0;
        case 0x09U: return &st.t1;
        case 0x0AU: return &st.t2;
        case 0x0BU: return &st.t3;
        case 0x0CU: return &st.r0;
        case 0x0DU: return &st.r1;
        default: return nullptr;  // 0 = discard
    }
}

inline bool rcMuxSelectsCd(const RcState& st) noexcept {
    if (st.muxMsb) {
        return st.r0.a >= 0.5F;
    }
    return (static_cast<int>(st.r0.a * 255.0F) & 1) == 1;
}

inline void rcRunColorStage(RcState& st, std::uint32_t icw, std::uint32_t ocw) noexcept {
    const RcVec3 a = rcReadColorInput(st, (icw >> 24) & 0xFFU);
    const RcVec3 b = rcReadColorInput(st, (icw >> 16) & 0xFFU);
    const RcVec3 c = rcReadColorInput(st, (icw >> 8) & 0xFFU);
    const RcVec3 d = rcReadColorInput(st, icw & 0xFFU);
    const RcOutput out = rcParseOutput(ocw);

    RcVec3 abRaw;
    if (out.abDot) {
        const float dot = a.r * b.r + a.g * b.g + a.b * b.b;
        abRaw = RcVec3{dot, dot, dot};
    } else {
        abRaw = RcVec3{a.r * b.r, a.g * b.g, a.b * b.b};
    }
    RcVec3 cdRaw;
    if (out.cdDot) {
        const float dot = c.r * d.r + c.g * d.g + c.b * d.b;
        cdRaw = RcVec3{dot, dot, dot};
    } else {
        cdRaw = RcVec3{c.r * d.r, c.g * d.g, c.b * d.b};
    }
    const RcVec3 abMapped = rcClampSigned3(
        RcVec3{rcMapOutput(abRaw.r, out.mapping), rcMapOutput(abRaw.g, out.mapping),
               rcMapOutput(abRaw.b, out.mapping)});
    const RcVec3 cdMapped = rcClampSigned3(
        RcVec3{rcMapOutput(cdRaw.r, out.mapping), rcMapOutput(cdRaw.g, out.mapping),
               rcMapOutput(cdRaw.b, out.mapping)});
    RcVec3 sumRaw;
    if (out.mux) {
        sumRaw = rcMuxSelectsCd(st) ? cdRaw : abRaw;
    } else {
        sumRaw = RcVec3{abRaw.r + cdRaw.r, abRaw.g + cdRaw.g, abRaw.b + cdRaw.b};
    }
    const RcVec3 sumMapped = rcClampSigned3(
        RcVec3{rcMapOutput(sumRaw.r, out.mapping), rcMapOutput(sumRaw.g, out.mapping),
               rcMapOutput(sumRaw.b, out.mapping)});

    // Destination writes are committed after all three temporaries were
    // computed (xemu emits dest writes after the ab/cd/mux_sum code).
    if (RcVec4* dest = rcDestRegister(st, out.abDst)) {
        dest->r = abMapped.r;
        dest->g = abMapped.g;
        dest->b = abMapped.b;
        if (out.abBlueToAlpha) {
            dest->a = abMapped.b;
        }
    }
    if (RcVec4* dest = rcDestRegister(st, out.cdDst)) {
        dest->r = cdMapped.r;
        dest->g = cdMapped.g;
        dest->b = cdMapped.b;
        if (out.cdBlueToAlpha) {
            dest->a = cdMapped.b;
        }
    }
    if (RcVec4* dest = rcDestRegister(st, out.sumDst)) {
        dest->r = sumMapped.r;
        dest->g = sumMapped.g;
        dest->b = sumMapped.b;
    }
}

inline void rcRunAlphaStage(RcState& st, std::uint32_t icw, std::uint32_t ocw) noexcept {
    const float a = rcReadAlphaInput(st, (icw >> 24) & 0xFFU);
    const float b = rcReadAlphaInput(st, (icw >> 16) & 0xFFU);
    const float c = rcReadAlphaInput(st, (icw >> 8) & 0xFFU);
    const float d = rcReadAlphaInput(st, icw & 0xFFU);
    const RcOutput out = rcParseOutput(ocw);

    const float ab = a * b;
    const float cd = c * d;
    const float abMapped = rcClampSigned(rcMapOutput(ab, out.mapping));
    const float cdMapped = rcClampSigned(rcMapOutput(cd, out.mapping));
    const float sumRaw = out.mux ? (rcMuxSelectsCd(st) ? cd : ab) : (ab + cd);
    const float sumMapped = rcClampSigned(rcMapOutput(sumRaw, out.mapping));

    if (RcVec4* dest = rcDestRegister(st, out.abDst)) {
        dest->a = abMapped;
    }
    if (RcVec4* dest = rcDestRegister(st, out.cdDst)) {
        dest->a = cdMapped;
    }
    if (RcVec4* dest = rcDestRegister(st, out.sumDst)) {
        dest->a = sumMapped;
    }
}

inline RcVec4 rcPackArgbToRgba(std::uint32_t argb) noexcept {
    RcVec4 out;
    out.r = static_cast<float>((argb >> 16) & 0xFFU) / 255.0F;
    out.g = static_cast<float>((argb >> 8) & 0xFFU) / 255.0F;
    out.b = static_cast<float>(argb & 0xFFU) / 255.0F;
    out.a = static_cast<float>((argb >> 24) & 0xFFU) / 255.0F;
    return out;
}

}  // namespace

bool Nv2aPgraph::computeRegisterCombinerEnabled() const noexcept {
    if (finalCombinerColor_ != 0U || finalCombinerAlpha_ != 0U || combinerControl_ != 0U) {
        return true;
    }
    for (std::uint32_t i = 0; i < kNv2aCombinerStageCount; ++i) {
        if (combinerColorIcw_[i] != 0U || combinerAlphaIcw_[i] != 0U || combinerColorOcw_[i] != 0U ||
            combinerAlphaOcw_[i] != 0U) {
            return true;
        }
    }
    return false;
}

// Phase 16: rebuild the cached combiner classification once per register
// change instead of re-scanning all 8 stages on every triangle.
// Phase 19: the cache also holds the GPU fast-path classification.
void Nv2aPgraph::refreshCombinerCache() const noexcept {
    if (combinerCacheValid_) {
        return;
    }
    combinerEnabledCached_ = computeRegisterCombinerEnabled();
    combinerFastPathCached_ =
        combinerEnabledCached_ ? computeRegisterCombinerFastPath() : PgraphCombinerFastPath::None;
    combinerAlphaVertexCached_ = computeRegisterCombinerAlphaIsVertexAlpha();
    combinerCacheValid_ = true;
    ++combinerCacheRebuilds_;
}

// Phase 20: the GPU drawlist path blends with the vertex diffuse alpha, so
// blending on the GPU is exact only when the programmed combiner's alpha
// output is that same alpha: final combiner G = V0.a (identity mapping) and
// no general stage writes V0's alpha.
bool Nv2aPgraph::computeRegisterCombinerAlphaIsVertexAlpha() const noexcept {
    constexpr std::uint32_t kRegV0 = 0x04U;
    if (finalCombinerColor_ == 0U && finalCombinerAlpha_ == 0U) {
        return false;  // no final combiner programmed
    }
    const RcInput g = rcParseInput((finalCombinerAlpha_ >> 8) & 0xFFU);
    if (!(g.reg == kRegV0 && g.chan == 0x10U && g.mod == 0x00U)) {
        return false;
    }
    const std::uint32_t stages = combinerControl_ & kNv097CombinerControlIterationMask;
    for (std::uint32_t i = 0; i < stages && i < kNv2aCombinerStageCount; ++i) {
        const RcOutput aocw = rcParseOutput(combinerAlphaOcw_[i]);
        if (aocw.abDst == kRegV0 || aocw.cdDst == kRegV0 || aocw.sumDst == kRegV0) {
            return false;
        }
    }
    return true;
}

bool Nv2aPgraph::registerCombinerEnabled() const noexcept {
    refreshCombinerCache();
    return combinerEnabledCached_;
}

// Phase 19: classifies the programmed combiner chain into the small set of
// GPU-executable fast paths (see PgraphCombinerFastPath in nv2a_pgraph.hpp).
// Anything else returns None and the GPU drawlist recorder fails the frame so
// the authoritative CPU rasteriser (runRegisterCombiner) draws it instead.
// Both rasterisers clamp the output to 0..1 and force an opaque alpha, so only
// the final combiner's colour word and any general stage that could overwrite
// its colour inputs (V0 / T0 / R0) decide the classification.
PgraphCombinerFastPath Nv2aPgraph::computeRegisterCombinerFastPath() const noexcept {
    constexpr std::uint32_t kRegV0 = 0x04U;
    constexpr std::uint32_t kRegT0 = 0x08U;
    constexpr std::uint32_t kRegR0 = 0x0CU;
    auto isZeroInput = [](std::uint32_t byte) {
        const RcInput in = rcParseInput(byte);
        return in.reg == 0x00U && in.mod == 0x00U;  // ZERO, UNSIGNED_IDENTITY
    };
    auto isRegColor = [](std::uint32_t byte, std::uint32_t reg) {
        const RcInput in = rcParseInput(byte);
        return in.reg == reg && in.chan == 0x00U && in.mod == 0x00U;
    };
    if (finalCombinerColor_ == 0U && finalCombinerAlpha_ == 0U) {
        return PgraphCombinerFastPath::None;  // no final combiner programmed -> R0 convention
    }
    const std::uint32_t stages = combinerControl_ & kNv097CombinerControlIterationMask;
    auto stageColorWrites = [&](std::uint32_t reg) {
        for (std::uint32_t i = 0; i < stages && i < kNv2aCombinerStageCount; ++i) {
            const RcOutput ocw = rcParseOutput(combinerColorOcw_[i]);
            if (ocw.abDst == reg || ocw.cdDst == reg || ocw.sumDst == reg) {
                return true;
            }
        }
        return false;
    };
    auto stageAlphaWrites = [&](std::uint32_t reg) {
        for (std::uint32_t i = 0; i < stages && i < kNv2aCombinerStageCount; ++i) {
            const RcOutput aocw = rcParseOutput(combinerAlphaOcw_[i]);
            if (aocw.abDst == reg || aocw.cdDst == reg || aocw.sumDst == reg) {
                return true;
            }
        }
        return false;
    };
    const std::uint32_t fA = (finalCombinerColor_ >> 24) & 0xFFU;
    const std::uint32_t fB = (finalCombinerColor_ >> 16) & 0xFFU;
    const std::uint32_t fC = (finalCombinerColor_ >> 8) & 0xFFU;
    const std::uint32_t fD = finalCombinerColor_ & 0xFFU;
    const RcInput g = rcParseInput((finalCombinerAlpha_ >> 8) & 0xFFU);

    // 1) Diffuse passthrough (classic pbkit default): A = B = C = ZERO,
    //    D = V0.rgb, G = V0.a, and no general stage writes V0 (colour or alpha).
    if (isZeroInput(fA) && isZeroInput(fB) && isZeroInput(fC) && isRegColor(fD, kRegV0) &&
        g.reg == kRegV0 && g.chan == 0x10U && g.mod == 0x00U &&
        !stageColorWrites(kRegV0) && !stageAlphaWrites(kRegV0)) {
        return PgraphCombinerFastPath::DiffusePassthrough;
    }
    // 2) Texture replace: final colour D = T0.rgb with A = B = C = ZERO, and no
    //    stage overwrites T0's colour -> pixel = texel.
    if (isZeroInput(fA) && isZeroInput(fB) && isZeroInput(fC) && isRegColor(fD, kRegT0) &&
        !stageColorWrites(kRegT0)) {
        return PgraphCombinerFastPath::TextureReplace;
    }
    // 3) Texture modulate, final-combiner form: rgb = D + C*(1-A) + B*A with
    //    D = C = ZERO and (A, B) = (T0, V0) or (V0, T0) -> V0 * T0. No stage may
    //    overwrite either input's colour.
    if (isZeroInput(fC) && isZeroInput(fD) && !stageColorWrites(kRegT0) &&
        !stageColorWrites(kRegV0) &&
        ((isRegColor(fA, kRegT0) && isRegColor(fB, kRegV0)) ||
         (isRegColor(fA, kRegV0) && isRegColor(fB, kRegT0)))) {
        return PgraphCombinerFastPath::TextureModulate;
    }
    // 4) Texture modulate, one general stage: ab = T0 * V0 written to R0
    //    (cd = ZERO * ZERO = 0, identity output mapping, no dot/mux/blue-to-alpha)
    //    and final colour D = R0 with A = B = C = ZERO.
    if (stages == 1U && isZeroInput(fA) && isZeroInput(fB) && isZeroInput(fC) &&
        isRegColor(fD, kRegR0)) {
        const RcOutput ocw = rcParseOutput(combinerColorOcw_[0]);
        const std::uint32_t icw = combinerColorIcw_[0];
        const std::uint32_t iA = (icw >> 24) & 0xFFU;
        const std::uint32_t iB = (icw >> 16) & 0xFFU;
        const std::uint32_t iC = (icw >> 8) & 0xFFU;
        const std::uint32_t iD = icw & 0xFFU;
        const bool mulT0V0 = (isRegColor(iA, kRegT0) && isRegColor(iB, kRegV0)) ||
                             (isRegColor(iA, kRegV0) && isRegColor(iB, kRegT0));
        if (mulT0V0 && isZeroInput(iC) && isZeroInput(iD) && ocw.abDst == kRegR0 &&
            ocw.cdDst == 0x00U && ocw.sumDst == 0x00U && !ocw.abDot && !ocw.cdDot &&
            !ocw.mux && ocw.mapping == 0x00U && !ocw.abBlueToAlpha && !ocw.cdBlueToAlpha) {
            return PgraphCombinerFastPath::TextureModulate;
        }
    }
    return PgraphCombinerFastPath::None;
}

bool Nv2aPgraph::registerCombinerIsDiffusePassthrough() const noexcept {
    refreshCombinerCache();
    return combinerFastPathCached_ == PgraphCombinerFastPath::DiffusePassthrough;
}

PgraphCombinerFastPath Nv2aPgraph::registerCombinerFastPath() const noexcept {
    refreshCombinerCache();
    return combinerFastPathCached_;
}

bool Nv2aPgraph::runRegisterCombiner(const float diffuse[4], bool hasTexel,
                                     const float texel[4], float outRgba[4]) const noexcept {
    if (!registerCombinerEnabled()) {
        return false;
    }
    RcState st;
    st.v0 = RcVec4{diffuse[0], diffuse[1], diffuse[2], diffuse[3]};
    // v1 (secondary/specular) is not produced by the phase-14 vertex pipeline.
    st.v1 = RcVec4{};
    const RcVec4 noneTexel{0.0F, 0.0F, 0.0F, 1.0F};
    st.t1 = noneTexel;
    st.t2 = noneTexel;
    st.t3 = noneTexel;
    const std::uint32_t texMode0 = shaderStageProgram_ & 0x1FU;
    if (texMode0 == 0U || !hasTexel) {
        st.t0 = noneTexel;  // PS_TEXTUREMODES_NONE (or no texture bound) = (0,0,0,1)
    } else {
        st.t0 = RcVec4{texel[0], texel[1], texel[2], texel[3]};
    }
    // xemu initialises r0 = (0,0,0,0) with r0.a = t0.a when texture stage 0 is
    // active, otherwise 1.0 (drives the mux selection).
    st.r0 = RcVec4{0.0F, 0.0F, 0.0F, texMode0 != 0U ? st.t0.a : 1.0F};
    st.r1 = RcVec4{};
    st.clampSum = (finalCombinerAlpha_ & kNv097FinalCombinerClampSum) != 0U;
    st.invV1 = (finalCombinerAlpha_ & kNv097FinalCombinerComplementV1) != 0U;
    st.invR0 = (finalCombinerAlpha_ & kNv097FinalCombinerComplementR0) != 0U;
    st.muxMsb = ((combinerControl_ >> 8) & 0x1U) != 0U;  // PS_COMBINERCOUNT_MUX_MSB

    const std::uint32_t stageCount = combinerControl_ & kNv097CombinerControlIterationMask;
    const bool uniqueC0 = (combinerControl_ & 0x00001000U) != 0U;  // FACTOR0: 1 = each stage
    const bool uniqueC1 = (combinerControl_ & 0x00010000U) != 0U;  // FACTOR1: 1 = each stage
    for (std::uint32_t i = 0; i < stageCount && i < kNv2aCombinerStageCount; ++i) {
        st.c0 = rcPackArgbToRgba(combinerFactor0_[uniqueC0 ? i : 0U]);
        st.c1 = rcPackArgbToRgba(combinerFactor1_[uniqueC1 ? i : 0U]);
        rcRunColorStage(st, combinerColorIcw_[i], combinerColorOcw_[i]);
        rcRunAlphaStage(st, combinerAlphaIcw_[i], combinerAlphaOcw_[i]);
    }

    if (finalCombinerColor_ != 0U || finalCombinerAlpha_ != 0U) {
        // Final-stage constants C0/C1 come from SET_SPECULAR_FOG_FACTOR
        // (xemu PshUniform_consts[8*2+0/1] = NV_PGRAPH_SPECFOGFACTOR0/1).
        st.c0 = rcPackArgbToRgba(specFogFactor_[0]);
        st.c1 = rcPackArgbToRgba(specFogFactor_[1]);
        // E and F are resolved first because EF_PROD (E * F) may be an input
        // of the final combiner's A..D.
        const RcVec3 e = rcReadColorInput(st, (finalCombinerAlpha_ >> 24) & 0xFFU);
        const RcVec3 f = rcReadColorInput(st, (finalCombinerAlpha_ >> 16) & 0xFFU);
        st.varE = RcVec4{e.r, e.g, e.b, 0.0F};
        st.varF = RcVec4{f.r, f.g, f.b, 0.0F};
        const RcVec3 a = rcReadColorInput(st, (finalCombinerColor_ >> 24) & 0xFFU);
        const RcVec3 b = rcReadColorInput(st, (finalCombinerColor_ >> 16) & 0xFFU);
        const RcVec3 c = rcReadColorInput(st, (finalCombinerColor_ >> 8) & 0xFFU);
        const RcVec3 d = rcReadColorInput(st, finalCombinerColor_ & 0xFFU);
        const float g = rcReadAlphaInput(st, (finalCombinerAlpha_ >> 8) & 0xFFU);
        // xemu: fragColor.rgb = D + mix(C, B, A); fragColor.a = G
        outRgba[0] = d.r + c.r * (1.0F - a.r) + b.r * a.r;
        outRgba[1] = d.g + c.g * (1.0F - a.g) + b.g * a.g;
        outRgba[2] = d.b + c.b * (1.0F - a.b) + b.b * a.b;
        outRgba[3] = g;
        return true;
    }
    // No final-combiner word programmed: CAIRNX convention is to expose the
    // last general-stage accumulator R0 (hardware behaviour is undefined here).
    outRgba[0] = st.r0.r;
    outRgba[1] = st.r0.g;
    outRgba[2] = st.r0.b;
    outRgba[3] = st.r0.a;
    return true;
}

void Nv2aPgraph::drawTriangle(const PgraphVertex& a, const PgraphVertex& b,
                              const PgraphVertex& c, const GuestMemory* memory) {
    // Phase 17: when GPU drawlist capture is enabled, record the triangle with
    // the state the CPU rasteriser would use. With offload active the recorded
    // triangle is left to the GPU; with capture only (or after an unsupported
    // draw failed the list) the CPU rasteriser still produces the reference
    // frame, so capture-only output is bit-identical to capture-off output.
    if (gpuDrawCapture_ && !drawListFailed_) {
        const GpuRecordResult result = recordGpuTriangle(a, b, c, memory);
        if (result != GpuRecordResult::Unsupported && gpuDrawOffload_) {
            return;
        }
    }
    // Phase-15 dispatch: register-combiner rasteriser when the guest
    // programmed combiners, otherwise the legacy diffuse rasteriser.
    if (registerCombinerEnabled()) {
        rasterizeCombinedTriangle(a, b, c, memory);
        return;
    }
    drawTriangleLegacy(a, b, c, memory);
}

void Nv2aPgraph::rasterizeCombinedTriangle(const PgraphVertex& a, const PgraphVertex& b,
                                             const PgraphVertex& c, const GuestMemory* memory) {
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
    // Classic pbkit default combiner state is a pure V0 passthrough: skip the
    // generic combiner evaluation per pixel (it cost ~50 % on the host).
    const bool passthroughDiffuse = registerCombinerIsDiffusePassthrough();
    // Phase-16 hot-loop hoisting: keep the per-pixel row pointers, the
    // invariant state and the aligned guest-store path in locals.
    std::uint32_t* const colorPixels = color_.data();
    float* const depthPixels = depth_.data();
    const bool sampleTex = !passthroughDiffuse && textureEnabled_ && memory != nullptr;
    // Phase 20: alpha blending state hoisted out of the pixel loop.
    const bool blendOn = blendEnable_ && blendSupported();
    const PgraphBlendFactor blendSrc = blendSrcFactor();
    const PgraphBlendFactor blendDst = blendDstFactor();
    const GuestMemory* const textureMemory = memory;
    std::uint64_t shaded = 0;
    std::uint64_t guestWrites = 0;
    std::uint64_t blendedPixels = 0;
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

            // Phase-16 true Early-Z: the depth test (and depth write on pass)
            // happens before diffuse interpolation, texture sampling, the
            // register combiner and floatToByte conversion, so occluded
            // pixels skip all shading work. Z is only interpolated when the
            // depth test is enabled (identical output: without a depth test
            // the depth buffer is never read or written).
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

            const double r = p0 * a.r + p1 * b.r + p2 * c.r;
            const double g = p0 * a.g + p1 * b.g + p2 * c.g;
            const double bl = p0 * a.b + p1 * b.b + p2 * c.b;

            // Output is normally opaque (0xFF alpha). Phase 20: the fragment
            // alpha (diffuse alpha for the passthrough path, otherwise the
            // register combiner's alpha output) drives alpha blending with
            // the destination pixel; the stored alpha stays opaque.
            float fragmentAlpha = 1.0F;
            std::uint32_t color = 0xFF000000U;
            if (passthroughDiffuse) {
                color |= (static_cast<std::uint32_t>(floatToByte(static_cast<float>(r))) << 16) |
                         (static_cast<std::uint32_t>(floatToByte(static_cast<float>(g))) << 8) |
                         static_cast<std::uint32_t>(floatToByte(static_cast<float>(bl)));
                if (blendOn) {
                    fragmentAlpha = clamp01ForCombiner(
                        static_cast<float>(p0 * a.a + p1 * b.a + p2 * c.a));
                }
            } else {
                // Phase-15 register combiner path: diffuse (v0) and texture 0
                // (t0) are separate combiner inputs.
                const double al = p0 * a.a + p1 * b.a + p2 * c.a;
                float texelFloat[4] = {0.0F, 0.0F, 0.0F, 1.0F};
                bool hasTexel = false;
                if (sampleTex) {
                    const float u = static_cast<float>(p0 * a.u + p1 * b.u + p2 * c.u);
                    const float v = static_cast<float>(p0 * a.v + p1 * b.v + p2 * c.v);
                    std::uint32_t texel = 0;
                    if (sampleTexture(*textureMemory, u, v, texel)) {
                        hasTexel = true;
                        texelFloat[0] = byteToUnit((texel >> 16) & 0xFFU);
                        texelFloat[1] = byteToUnit((texel >> 8) & 0xFFU);
                        texelFloat[2] = byteToUnit(texel & 0xFFU);
                        texelFloat[3] = byteToUnit((texel >> 24) & 0xFFU);
                    }
                }
                const float diffuse[4] = {static_cast<float>(r), static_cast<float>(g),
                                          static_cast<float>(bl), static_cast<float>(al)};
                float outRgba[4] = {0.0F, 0.0F, 0.0F, 1.0F};
                (void)runRegisterCombiner(diffuse, hasTexel, texelFloat, outRgba);
                color |= (static_cast<std::uint32_t>(floatToByte(outRgba[0])) << 16) |
                         (static_cast<std::uint32_t>(floatToByte(outRgba[1])) << 8) |
                         static_cast<std::uint32_t>(floatToByte(outRgba[2]));
                if (blendOn) {
                    fragmentAlpha = clamp01ForCombiner(outRgba[3]);
                }
            }
            if (blendOn) {
                const std::uint32_t dstColor = colorRow[x];
                const float sr = byteToUnit((color >> 16) & 0xFFU);
                const float sg = byteToUnit((color >> 8) & 0xFFU);
                const float sb = byteToUnit(color & 0xFFU);
                const float dr = byteToUnit((dstColor >> 16) & 0xFFU);
                const float dg = byteToUnit((dstColor >> 8) & 0xFFU);
                const float db = byteToUnit(dstColor & 0xFFU);
                color = 0xFF000000U |
                        (static_cast<std::uint32_t>(floatToByte(
                             nv2aBlendChannel(blendSrc, blendDst, sr, dr, fragmentAlpha))) << 16) |
                        (static_cast<std::uint32_t>(floatToByte(
                             nv2aBlendChannel(blendSrc, blendDst, sg, dg, fragmentAlpha))) << 8) |
                        static_cast<std::uint32_t>(floatToByte(
                             nv2aBlendChannel(blendSrc, blendDst, sb, db, fragmentAlpha)));
                ++blendedPixels;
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
                // Phase-16: aligned 32-bit store instead of a per-pixel
                // std::memcpy call; unaligned rows keep the byte-exact memcpy.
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


}  // namespace cairn
