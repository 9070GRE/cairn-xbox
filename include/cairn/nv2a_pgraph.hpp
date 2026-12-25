#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cmath>
#include <cstdint>
#include <span>
#include <vector>

#include "cairn/guest_memory.hpp"

namespace cairn {

class Framebuffer;
class GuestMemory;

// ---------------------------------------------------------------------------
// Phase 7 — NV2A PGRAPH 3D first step: PFIFO pushbuffer decoder + basic NV097
// (Kelvin / NV20-class 3D engine) state + a lightweight software rasteriser.
//
// Method numbers below are the public NV097 3D method numbers as documented in
// the NV2A register definitions (cross-checked against xemu's
// hw/xbox/nv2a/nv2a_regs.h). Only the small fixed-function subset that this
// phase actually understands is listed; every other method is accepted and
// ignored, just like unimplemented hardware registers on the real chip.
//
// Honest limits of this phase (see docs/architecture.md):
//   - no vertex shader (VP) program execution: vertices are supplied in
//     screen-space pixels through the inline vertex attribute array;
//   - no register combiner (RC) program compiler: fragments are the
//     interpolated diffuse vertex colour, optionally multiplied by texture 0;
//   - no hardware draw calls: triangles are rasterised on the CPU into a
//     640x480 ARGB surface and presented through Framebuffer::presentGuestBuffer,
//     so the existing VideoSettings upscale/filter/interpolation path applies;
//   - guest-RAM surface offsets/pitch/swizzle and blending/stencil are recorded
//     but not rendered into guest memory yet.
// ---------------------------------------------------------------------------

// NV097 (Kelvin) 3D methods used by this phase.
inline constexpr std::uint32_t kNv097SetObject = 0x0000U;
inline constexpr std::uint32_t kNv097NoOperation = 0x0100U;
inline constexpr std::uint32_t kNv097WaitForIdle = 0x0110U;
inline constexpr std::uint32_t kNv097SetSurfaceClipHorizontal = 0x0200U;  // X | (WIDTH << 16)
inline constexpr std::uint32_t kNv097SetSurfaceClipVertical = 0x0204U;    // Y | (HEIGHT << 16)
inline constexpr std::uint32_t kNv097SetSurfaceFormat = 0x0208U;
inline constexpr std::uint32_t kNv097SetSurfacePitch = 0x020CU;
inline constexpr std::uint32_t kNv097SetSurfaceColorOffset = 0x0210U;
inline constexpr std::uint32_t kNv097SetSurfaceZetaOffset = 0x0214U;
inline constexpr std::uint32_t kNv097SetControl0 = 0x0290U;
inline constexpr std::uint32_t kNv097SetDepthTestEnable = 0x030CU;
inline constexpr std::uint32_t kNv097SetDepthFunc = 0x0354U;
inline constexpr std::uint32_t kNv097SetColorMask = 0x0358U;
inline constexpr std::uint32_t kNv097SetDepthMask = 0x035CU;
inline constexpr std::uint32_t kNv097SetShadeMode = 0x037CU;
inline constexpr std::uint32_t kNv097SetTexCoord0_2F = 0x1590U;    // 2 slots: s, t
inline constexpr std::uint32_t kNv097SetTexCoord0_4F = 0x15A0U;    // 4 slots: s, t, r, q
inline constexpr std::uint32_t kNv097SetBeginEnd = 0x17FCU;
inline constexpr std::uint32_t kNv097SetVertexData2F_M = 0x1880U;  // 32 slots (attr * 2 + part)
inline constexpr std::uint32_t kNv097SetVertexData4F_M = 0x1A00U;  // 64 slots (attr * 4 + part)
inline constexpr std::uint32_t kNv097SetTextureOffset = 0x1B00U;   // texture slot stride 0x40
inline constexpr std::uint32_t kNv097SetTextureFormat = 0x1B04U;
inline constexpr std::uint32_t kNv097SetTextureAddress = 0x1B08U;
inline constexpr std::uint32_t kNv097SetTextureControl0 = 0x1B0CU;
inline constexpr std::uint32_t kNv097SetTextureControl1 = 0x1B10U;
inline constexpr std::uint32_t kNv097SetTextureFilter = 0x1B14U;
inline constexpr std::uint32_t kNv097SetTextureImageRect = 0x1B1CU;
inline constexpr std::uint32_t kNv097SetZStencilClearValue = 0x1D8CU;
inline constexpr std::uint32_t kNv097SetColorClearValue = 0x1D90U;
inline constexpr std::uint32_t kNv097ClearSurface = 0x1D94U;
inline constexpr std::uint32_t kNv097SetClearRectHorizontal = 0x1D98U;  // XMIN | (XMAX << 16)
inline constexpr std::uint32_t kNv097SetClearRectVertical = 0x1D9CU;    // YMIN | (YMAX << 16)

// Phase-14 NV097 methods used by real nxdk / pbkit pushbuffers.
inline constexpr std::uint32_t kNv097SetFlipRead = 0x0120U;
inline constexpr std::uint32_t kNv097SetFlipWrite = 0x0124U;
inline constexpr std::uint32_t kNv097SetFlipModulo = 0x0128U;
inline constexpr std::uint32_t kNv097FlipIncrementWrite = 0x012CU;
inline constexpr std::uint32_t kNv097FlipStall = 0x0130U;
inline constexpr std::uint32_t kNv097SetCullFaceEnable = 0x0308U;
// Phase 20: alpha blending (public NV2A NV097 method numbers and GL-style
// factor values, cross-checked against xemu hw/xbox/nv2a/nv2a_regs.h).
inline constexpr std::uint32_t kNv097SetBlendEnable = 0x0304U;
inline constexpr std::uint32_t kNv097SetBlendFuncSFactor = 0x0344U;
inline constexpr std::uint32_t kNv097SetBlendFuncDFactor = 0x0348U;
inline constexpr std::uint32_t kNv097BlendZero = 0x0000U;              // GL_ZERO
inline constexpr std::uint32_t kNv097BlendOne = 0x0001U;               // GL_ONE
inline constexpr std::uint32_t kNv097BlendSrcColor = 0x0300U;          // GL_SRC_COLOR
inline constexpr std::uint32_t kNv097BlendOneMinusSrcColor = 0x0301U;  // GL_ONE_MINUS_SRC_COLOR
inline constexpr std::uint32_t kNv097BlendSrcAlpha = 0x0302U;          // GL_SRC_ALPHA
inline constexpr std::uint32_t kNv097BlendOneMinusSrcAlpha = 0x0303U;  // GL_ONE_MINUS_SRC_ALPHA
inline constexpr std::uint32_t kNv097BlendDstAlpha = 0x0304U;          // GL_DST_ALPHA (factor value)
inline constexpr std::uint32_t kNv097BlendOneMinusDstAlpha = 0x0305U;  // GL_ONE_MINUS_DST_ALPHA
inline constexpr std::uint32_t kNv097BlendDstColor = 0x0306U;          // GL_DST_COLOR
inline constexpr std::uint32_t kNv097BlendOneMinusDstColor = 0x0307U;  // GL_ONE_MINUS_DST_COLOR
inline constexpr std::uint32_t kNv097BlendSrcAlphaSaturate = 0x0308U;  // GL_SRC_ALPHA_SATURATE
inline constexpr std::uint32_t kNv097SetStencilEnable = 0x032CU;
inline constexpr std::uint32_t kNv097SetDepthRangeNear = 0x0394U;
inline constexpr std::uint32_t kNv097SetDepthRangeFar = 0x0398U;
inline constexpr std::uint32_t kNv097SetCullFace = 0x039CU;
inline constexpr std::uint32_t kNv097SetFrontFace = 0x03A0U;
inline constexpr std::uint32_t kNv097SetTransformProgram = 0x0B00U;          // 4 words / instruction
inline constexpr std::uint32_t kNv097SetTransformConstant = 0x0B80U;         // 4 words / constant
inline constexpr std::uint32_t kNv097SetVertexDataArrayOffset = 0x1720U;     // 16 slots, stride 4
inline constexpr std::uint32_t kNv097SetVertexDataArrayFormat = 0x1760U;     // 16 slots, stride 4
inline constexpr std::uint32_t kNv097DrawArrays = 0x1810U;
inline constexpr std::uint32_t kNv097InlineArray = 0x1818U;
inline constexpr std::uint32_t kNv097LaunchTransformProgram = 0x1E90U;
inline constexpr std::uint32_t kNv097SetTransformExecutionMode = 0x1E94U;
inline constexpr std::uint32_t kNv097SetTransformProgramCxtWriteEn = 0x1E98U;
inline constexpr std::uint32_t kNv097SetTransformProgramLoad = 0x1E9CU;
inline constexpr std::uint32_t kNv097SetTransformProgramStart = 0x1EA0U;
inline constexpr std::uint32_t kNv097SetTransformConstantLoad = 0x1EA4U;

// Phase-15 NV097 register-combiner methods (numbers/bit layouts from
// nxdk lib/pbkit/nv_regs.h and xemu hw/xbox/nv2a; see psh_regs.h there for the
// NV_register_combiners source/mapping/output enumerations).
inline constexpr std::uint32_t kNv097SetCombinerAlphaIcw = 0x0260U;          // 8 stages, stride 4
inline constexpr std::uint32_t kNv097SetCombinerSpecularFogCw0 = 0x0288U;     // final combiner inputs A..D
inline constexpr std::uint32_t kNv097SetCombinerSpecularFogCw1 = 0x028CU;     // final E,F,G + settings
inline constexpr std::uint32_t kNv097SetCombinerFactor0 = 0x0A60U;           // 8 ARGB constants (C0)
inline constexpr std::uint32_t kNv097SetCombinerFactor1 = 0x0A80U;           // 8 ARGB constants (C1)
inline constexpr std::uint32_t kNv097SetCombinerAlphaOcw = 0x0AA0U;          // 8 stages, stride 4
inline constexpr std::uint32_t kNv097SetCombinerColorIcw = 0x0AC0U;          // 8 stages, stride 4
inline constexpr std::uint32_t kNv097SetCombinerColorOcw = 0x1E40U;          // 8 stages, stride 4
inline constexpr std::uint32_t kNv097SetCombinerControl = 0x1E60U;
inline constexpr std::uint32_t kNv097SetShaderStageProgram = 0x1E70U;
inline constexpr std::uint32_t kNv097SetShaderOtherStageInput = 0x1E78U;
inline constexpr std::uint32_t kNv097SetSpecularFogFactor = 0x1E20U;         // 2 ARGB constants (final C0/C1)
inline constexpr std::uint32_t kNv2aCombinerStageCount = 8U;
// SET_COMBINER_CONTROL fields (nxdk nv_regs.h).
inline constexpr std::uint32_t kNv097CombinerControlIterationMask = 0x000000FFU;
inline constexpr std::uint32_t kNv097CombinerControlMuxSelect = 0x00000F00U;  // bit0 LSB, bit1 MSB
inline constexpr std::uint32_t kNv097CombinerControlFactor0 = 0x0000F000U;    // 1 = each stage
inline constexpr std::uint32_t kNv097CombinerControlFactor1 = 0xFFFF0000U;    // 1 = each stage
// Final-combiner settings in SET_COMBINER_SPECULAR_FOG_CW1 low byte.
inline constexpr std::uint32_t kNv097FinalCombinerClampSum = 0x80U;
inline constexpr std::uint32_t kNv097FinalCombinerComplementV1 = 0x40U;
inline constexpr std::uint32_t kNv097FinalCombinerComplementR0 = 0x20U;

// PGRAPH interrupt enable mask (bits defined in nv2a.hpp).
inline constexpr std::uint32_t kNv2aPgraphIntrMask = 0x011137D1U;

inline constexpr std::uint32_t kNv097VertexArrayFormatTypeMask = 0x0000000FU;
inline constexpr std::uint32_t kNv097VertexArrayFormatTypeF = 0x2U;
inline constexpr std::uint32_t kNv097VertexArrayFormatTypeS32K = 0x5U;
inline constexpr std::uint32_t kNv097VertexArrayFormatSizeShift = 4U;
inline constexpr std::uint32_t kNv097VertexArrayFormatSizeMask = 0x000000F0U;
inline constexpr std::uint32_t kNv097VertexArrayFormatStrideShift = 8U;
inline constexpr std::uint32_t kNv097TransformExecModeProgram = 2U;  // MODE field value for VP programs
inline constexpr std::uint32_t kNv2aMaxTransformProgramLength = 136U;
inline constexpr std::uint32_t kNv2aVshConstantCount = 192U;
inline constexpr std::uint32_t kNv2aVshInputCount = 16U;
inline constexpr std::uint32_t kNv2aVshOutputCount = 13U;

// Field masks / values for the methods above.
inline constexpr std::uint32_t kNv097SurfaceFormatColorMask = 0x0000000FU;   // 8 = A8R8G8B8
inline constexpr std::uint32_t kNv097SurfaceFormatZetaMask = 0x000000F0U;    // 1 = Z16, 2 = Z24S8
inline constexpr std::uint32_t kNv097SurfaceFormatTypeMask = 0x00000F00U;    // 1 = PITCH, 2 = SWIZZLE
inline constexpr std::uint32_t kNv097SurfaceFormatWidthMask = 0x00FF0000U;   // log2 width
inline constexpr std::uint32_t kNv097SurfaceFormatHeightMask = 0xFF000000U;  // log2 height
inline constexpr std::uint32_t kNv097SurfaceFormatColorA8R8G8B8 = 0x08U;
inline constexpr std::uint32_t kNv097SurfaceFormatZetaZ16 = 0x01U;
inline constexpr std::uint32_t kNv097SurfaceFormatZetaZ24S8 = 0x02U;
inline constexpr std::uint32_t kNv097Control0ZFormat = 1U << 12;  // float Z (32-bit depth)
inline constexpr std::uint32_t kNv097ColorMaskBlue = 1U << 0;
inline constexpr std::uint32_t kNv097ColorMaskGreen = 1U << 8;
inline constexpr std::uint32_t kNv097ColorMaskRed = 1U << 16;
inline constexpr std::uint32_t kNv097ColorMaskAlpha = 1U << 24;
inline constexpr std::uint32_t kNv097ColorMaskAll = 0x01010101U;
inline constexpr std::uint32_t kNv097ClearSurfaceZ = 1U << 0;
inline constexpr std::uint32_t kNv097ClearSurfaceStencil = 1U << 1;
inline constexpr std::uint32_t kNv097ClearSurfaceR = 1U << 4;
inline constexpr std::uint32_t kNv097ClearSurfaceG = 1U << 5;
inline constexpr std::uint32_t kNv097ClearSurfaceB = 1U << 6;
inline constexpr std::uint32_t kNv097ClearSurfaceA = 1U << 7;
inline constexpr std::uint32_t kNv097TextureControl0Enable = 1U << 30;
inline constexpr std::uint32_t kNv097TextureFormatColorMask = 0x0000FF00U;
inline constexpr std::uint32_t kNv097TextureColorSzR5G6B5 = 0x05U;         // Z-order swizzled RGB565
inline constexpr std::uint32_t kNv097TextureColorSzA8R8G8B8 = 0x06U;       // Z-order swizzled ARGB8888
inline constexpr std::uint32_t kNv097TextureColorLuImageR5G6B5 = 0x11U;    // linear RGB565
inline constexpr std::uint32_t kNv097TextureColorLuImageA8R8G8B8 = 0x12U;  // linear ARGB8888
inline constexpr std::uint32_t kNv097TextureFilterLinearNibble = 0x1U;     // LINEAR = 0x2601, NEAREST = 0x2600

// Inline vertex attribute slots (NV2A attribute order: 0 position, 1 weight,
// 2 normal, 3 diffuse, 4 specular, 5 fog, 6 point size, 7 back diffuse,
// 8 back specular, 9 texture 0, ...). Attribute 0's last component completes
// a vertex, exactly like the NV2A inline-vertex behaviour.
inline constexpr std::uint32_t kNv2aVertexAttrPosition = 0U;
inline constexpr std::uint32_t kNv2aVertexAttrDiffuse = 3U;
inline constexpr std::uint32_t kNv2aVertexAttrTexture0 = 9U;
inline constexpr std::uint32_t kNv2aVertexAttrCount = 16U;

// PFIFO pushbuffer command header (NV2A DMA method 0):
//   bits  0..12  method offset (4-byte aligned, mask 0x1FFC)
//   bits 13..15  subchannel (0..7)
//   bits 18..28  count field (11 bits, mask 0x7FF)
//   bit  30      0x40000000 = NON-INCREASING methods flag
// Increasing methods (bit 30 clear): count field + 1 data words; the method
//   advances by +4 for every data word.
// Non-increasing methods (bit 30 set): count field data words; every data word
//   targets the same method offset.
// Any other header form (PFIFO jump/call/return, reserved patterns) is rejected,
// and a non-increasing header with count 0 is treated as a malformed length.
inline constexpr std::uint32_t kPfifoNonIncreasingFlag = 0x40000000U;
inline constexpr std::uint32_t kPfifoMethodMask = 0x1FFCU;
inline constexpr std::uint32_t kPfifoSubchannelMask = 0x0000E000U;
inline constexpr std::uint32_t kPfifoCountMask = 0x1FFC0000U;
inline constexpr std::uint32_t kPfifoHeaderFormMask = 0xE0030003U;
inline constexpr std::uint32_t kPfifoMaxCountField = 0x7FFU;

// Safety limits for the CAIRNX pushbuffer submission path.
inline constexpr std::uint32_t kNv2aPushBufferMaxWords = 16384U;  // 64 KiB per submission
inline constexpr std::size_t kNv2aMaxPendingPushBuffers = 8U;
inline constexpr std::uint32_t kNv2aPushBufferMaxCommands = 65536U;
inline constexpr std::uint32_t kNv2aPgraphMaxTextureSize = 1024U;

// Fixed software render target of the phase-7 PGRAPH path (matches the 640x480
// display framebuffer, so presenting is a direct scoped copy).
inline constexpr std::uint32_t kNv2aPgraphWidth = 640U;
inline constexpr std::uint32_t kNv2aPgraphHeight = 480U;

struct PfifoCommand {
    std::uint32_t header = 0;
    std::uint32_t method = 0;         // method offset (mask 0x1FFC)
    std::uint32_t subchannel = 0;     // 0..7
    std::uint32_t count = 0;          // data word count (1..2048)
    bool nonIncreasing = false;
    std::uint32_t wordsConsumed = 0;  // 1 header word + count data words
};

// One assembled vertex handed to the rasteriser (screen-space pixels, top-left
// origin, y down; z in 0..1 where smaller is nearer; w for perspective-correct
// attribute interpolation; diffuse rgba 0..1; normalized texture coordinates).
struct PgraphVertex {
    float x = 0.0F;
    float y = 0.0F;
    float z = 0.0F;
    float w = 1.0F;
    float r = 1.0F;
    float g = 1.0F;
    float b = 1.0F;
    float a = 1.0F;
    float u = 0.0F;
    float v = 0.0F;
};

// ---------------------------------------------------------------------------
// Phase 17 — GLES 3.0 GPU 3D draw-call offload: a lightweight, frame-scoped
// drawlist recorded by Nv2aPgraph while GPU capture is enabled.
//
// The CPU rasteriser stays the authoritative reference path and the fallback:
// with capture disabled (the default) recording costs nothing and every pixel
// and hash is unchanged. With capture enabled each CLEAR_SURFACE (full-surface
// or sub-rectangle, e.g. the nxdk debug text runs) and each diffuse/legacy
// TRIANGLE is appended to the list with the state the CPU rasteriser would
// have used (depth test/func/mask, colour channel mask, clip rect, texture
// snapshot). When "offload" is also enabled the CPU rasterisation of those
// recorded commands is skipped so the Android GLES 3.0 renderer can execute
// the list on the GPU; unsupported draws (non-passthrough register combiners,
// points/lines, un-snapshottable textures) mark the frame as failed so the
// caller falls back to the CPU path.
//
// Phase 19 hotfix: a render pull can legitimately span more than one guest
// frame (the nxdk triangle sample records ~410-650 commands per frame), so the
// cap was raised from 1024 to 4096 — two or more frames fit, and the remaining
// overflow case is a transient failure reported as "overflow" that keeps the
// GPU offload armed instead of killing it for the session.
// ---------------------------------------------------------------------------
inline constexpr std::uint32_t kNv2aGpuDrawMaxCommands = 4096U;
inline constexpr std::uint32_t kNv2aGpuDrawMaxTextures = 4U;
inline constexpr std::uint32_t kNv2aGpuDrawMaxTextureDimension = 512U;
inline constexpr std::uint32_t kNv2aGpuDrawMaxTextureBytes = 2U * 1024U * 1024U;
inline constexpr std::uint32_t kNv2aGpuDrawMagic = 0x31444743U;   // little-endian "CGD1"
inline constexpr std::uint32_t kNv2aGpuDrawVersion = 1U;

// Worst-case serialised CGD1 byte count: 20-byte header, 8-byte texture
// headers + the texture byte budget, and 124 bytes per triangle command
// (the largest command). The Android direct ByteBuffer is grown up to this
// size only when a frame actually needs it (3 MiB cap in PlayerActivity).
[[nodiscard]] constexpr std::size_t nv2aGpuDrawWorstCaseSerializedBytes() noexcept {
    return 20U + static_cast<std::size_t>(kNv2aGpuDrawMaxCommands) * 124U +
           static_cast<std::size_t>(kNv2aGpuDrawMaxTextures) * 8U +
           static_cast<std::size_t>(kNv2aGpuDrawMaxTextureBytes);
}

// Phase 19 hotfix — why a GPU drawlist frame failed. The single [GPU3D]
// fallback log line prints the matching name (overflow / readback / combiner /
// texture / prim / blend). Overflow is transient (the offload stays armed);
// every other reason is fatal for the session's GPU 3D path.
enum class GpuDrawFailReason : std::uint8_t {
    None = 0,
    Overflow = 1,   // > kNv2aGpuDrawMaxCommands recorded in one render pull
    Readback = 2,   // guest read the colour surface (guest RAM readback)
    Combiner = 3,   // register-combiner program outside the GPU fast paths
    Texture = 4,    // texture stage / bind / snapshot not executable on the GPU
    Primitive = 5,  // line / point draw (only clears + triangles are offloaded)
    Blend = 6,      // Phase 20: blend factor / combiner alpha not executable on the GPU
};

[[nodiscard]] constexpr const char* nv2aGpuDrawFailReasonName(GpuDrawFailReason reason) noexcept {
    switch (reason) {
        case GpuDrawFailReason::Overflow: return "overflow";
        case GpuDrawFailReason::Readback: return "readback";
        case GpuDrawFailReason::Combiner: return "combiner";
        case GpuDrawFailReason::Texture: return "texture";
        case GpuDrawFailReason::Primitive: return "prim";
        case GpuDrawFailReason::Blend: return "blend";
        case GpuDrawFailReason::None: break;
    }
    return "none";
}

// Phase 19 hotfix — negative return codes of RuntimeSession::renderGpuDrawList()
// and NativeBridge.nativeRenderGpuDrawList() (PlayerActivity mirrors them):
//   > 0  serialised CGD1 bytes written, a completed frame ready for the GPU
//        renderer (Phase 20: only flip/present-complete frames are ever
//        returned — never a mid-frame partial list)
//   0    no new completed frame in this pull (Phase 20: keep presenting the
//        last completed frame; before the first completed frame: CPU path)
//   -2   overflow   (transient) list exceeded the command cap; the partial list
//                   is dropped and the offload stays armed for the next pull
//   -3   bufsize    (transient) caller buffer too small; the frame list is kept
//                   so the caller can grow its buffer and retry
//   -4   readback   (fatal) guest framebuffer readback detected
//   -5   combiner   (fatal) unsupported register-combiner program
//   -6   texture    (fatal) unsupported texture stage / snapshot
//   -7   prim       (fatal) line / point primitive
//   -8   blend      (fatal) unsupported blend factor / combiner alpha
//   -1   off        (fatal) offload not armed / invalid arguments
enum class GpuDrawPullResult : int {
    Unavailable = -1,
    Overflow = -2,
    BufferTooSmall = -3,
    Readback = -4,
    Combiner = -5,
    Texture = -6,
    Primitive = -7,
    Blend = -8,
};

[[nodiscard]] constexpr const char* nv2aGpuDrawPullReason(int result) noexcept {
    switch (result) {
        case static_cast<int>(GpuDrawPullResult::Overflow): return "overflow";
        case static_cast<int>(GpuDrawPullResult::BufferTooSmall): return "bufsize";
        case static_cast<int>(GpuDrawPullResult::Readback): return "readback";
        case static_cast<int>(GpuDrawPullResult::Combiner): return "combiner";
        case static_cast<int>(GpuDrawPullResult::Texture): return "texture";
        case static_cast<int>(GpuDrawPullResult::Primitive): return "prim";
        case static_cast<int>(GpuDrawPullResult::Blend): return "blend";
        default: break;
    }
    return "off";
}

[[nodiscard]] constexpr bool nv2aGpuDrawPullTransient(int result) noexcept {
    return result == static_cast<int>(GpuDrawPullResult::Overflow) ||
           result == static_cast<int>(GpuDrawPullResult::BufferTooSmall);
}

[[nodiscard]] constexpr int nv2aGpuDrawPullResultFor(GpuDrawFailReason reason) noexcept {
    switch (reason) {
        case GpuDrawFailReason::Overflow: return static_cast<int>(GpuDrawPullResult::Overflow);
        case GpuDrawFailReason::Readback: return static_cast<int>(GpuDrawPullResult::Readback);
        case GpuDrawFailReason::Combiner: return static_cast<int>(GpuDrawPullResult::Combiner);
        case GpuDrawFailReason::Texture: return static_cast<int>(GpuDrawPullResult::Texture);
        case GpuDrawFailReason::Primitive: return static_cast<int>(GpuDrawPullResult::Primitive);
        case GpuDrawFailReason::Blend: return static_cast<int>(GpuDrawPullResult::Blend);
        case GpuDrawFailReason::None: break;
    }
    return static_cast<int>(GpuDrawPullResult::Unavailable);
}

// Phase 20 — blend factor codes carried in the CGD1 triangle command. The
// four-bit code lives in the low nibble of the previously reserved u16 field
// at triangle offset +14 (source factor) and the high nibble (destination
// factor); triangle flag bit 5 marks a blended triangle. Code values 0..10
// map 1:1 to the GL / GLES blend-factor enum values the NV2A copied:
//   0 = ZERO (0x0000), 1 = ONE (0x0001), 2..10 = 0x0300..0x0308
// (SRC_COLOR ... SRC_ALPHA_SATURATE). 15 = unsupported (constant-colour
// factors are not modelled; the GPU path fails with "blend" and the CPU
// rasteriser ignores blending for them).
enum class PgraphBlendFactor : std::uint8_t {
    Zero = 0,
    One = 1,
    SrcColor = 2,
    OneMinusSrcColor = 3,
    SrcAlpha = 4,
    OneMinusSrcAlpha = 5,
    DstAlpha = 6,
    OneMinusDstAlpha = 7,
    DstColor = 8,
    OneMinusDstColor = 9,
    SrcAlphaSaturate = 10,
    Unsupported = 15,
};

[[nodiscard]] constexpr PgraphBlendFactor nv2aBlendFactorFromNv097(std::uint32_t value) noexcept {
    switch (value) {
        case kNv097BlendZero: return PgraphBlendFactor::Zero;
        case kNv097BlendOne: return PgraphBlendFactor::One;
        case kNv097BlendSrcColor: return PgraphBlendFactor::SrcColor;
        case kNv097BlendOneMinusSrcColor: return PgraphBlendFactor::OneMinusSrcColor;
        case kNv097BlendSrcAlpha: return PgraphBlendFactor::SrcAlpha;
        case kNv097BlendOneMinusSrcAlpha: return PgraphBlendFactor::OneMinusSrcAlpha;
        case kNv097BlendDstAlpha: return PgraphBlendFactor::DstAlpha;
        case kNv097BlendOneMinusDstAlpha: return PgraphBlendFactor::OneMinusDstAlpha;
        case kNv097BlendDstColor: return PgraphBlendFactor::DstColor;
        case kNv097BlendOneMinusDstColor: return PgraphBlendFactor::OneMinusDstColor;
        case kNv097BlendSrcAlphaSaturate: return PgraphBlendFactor::SrcAlphaSaturate;
        default: break;
    }
    return PgraphBlendFactor::Unsupported;
}

// The GL / GLES enum value matching a factor code (codes 0..10).
[[nodiscard]] constexpr std::uint32_t nv2aBlendFactorToGl(PgraphBlendFactor factor) noexcept {
    const std::uint32_t code = static_cast<std::uint32_t>(factor);
    if (code > static_cast<std::uint32_t>(PgraphBlendFactor::SrcAlphaSaturate)) {
        return 0U;
    }
    return code <= 1U ? code : (0x0300U + (code - 2U));
}

// Phase 20 — evaluates one blend channel for a fragment. `src`, `dst` and
// `out` are 0..1 floats (callers clamp the result to 0..1 and quantise to
// 8 bits at the framebuffer write), `srcAlpha` is the fragment alpha (0..1);
// the destination surface is always opaque (dstAlpha = 1). Shared by the CPU
// rasteriser paths and mirrored by the GLES 3.0 renderer (glBlendFunc).
[[nodiscard]] inline float nv2aBlendFactorValue(PgraphBlendFactor factor, float src, float dst,
                                                float srcAlpha, float dstAlpha) noexcept {
    switch (factor) {
        case PgraphBlendFactor::Zero: return 0.0F;
        case PgraphBlendFactor::One: return 1.0F;
        case PgraphBlendFactor::SrcColor: return src;
        case PgraphBlendFactor::OneMinusSrcColor: return 1.0F - src;
        case PgraphBlendFactor::SrcAlpha: return srcAlpha;
        case PgraphBlendFactor::OneMinusSrcAlpha: return 1.0F - srcAlpha;
        case PgraphBlendFactor::DstAlpha: return dstAlpha;
        case PgraphBlendFactor::OneMinusDstAlpha: return 1.0F - dstAlpha;
        case PgraphBlendFactor::DstColor: return dst;
        case PgraphBlendFactor::OneMinusDstColor: return 1.0F - dst;
        case PgraphBlendFactor::SrcAlphaSaturate:
            return srcAlpha < dstAlpha ? srcAlpha : dstAlpha;
        case PgraphBlendFactor::Unsupported:
        default: return 1.0F;
    }
}

[[nodiscard]] inline float nv2aBlendChannel(PgraphBlendFactor srcFactor, PgraphBlendFactor dstFactor,
                                            float src, float dst, float srcAlpha) noexcept {
    const float result = src * nv2aBlendFactorValue(srcFactor, src, dst, srcAlpha, 1.0F) +
                         dst * nv2aBlendFactorValue(dstFactor, src, dst, srcAlpha, 1.0F);
    return result < 0.0F ? 0.0F : (result > 1.0F ? 1.0F : result);
}

[[nodiscard]] constexpr bool nv2aBlendFactorSupported(PgraphBlendFactor factor) noexcept {
    return static_cast<std::uint8_t>(factor) <=
           static_cast<std::uint8_t>(PgraphBlendFactor::SrcAlphaSaturate);
}
// Phase 19 — GPU 3D orientation contract. Guest (Xbox) pixels and texels are
// top-left origin, y down, and the GPU renderer keeps that layout end to end:
//   * vertex position: guest pixel y -> NDC y = y / height * 2 - 1, so guest
//     row 0 lands on FBO row 0 (= GL window y 0 = texture v 0);
//   * clip rectangle: guest rows clipY0..clipY1 map 1:1 to FBO rows, so the GL
//     scissor box is (clipX0, clipY0, clipX1 - clipX0, clipY1 - clipY0) — no
//     HEIGHT - clipY1 flip;
//   * texture snapshots: guest row 0 is stored/serialised first and uploaded
//     with glTexImage2D row 0 first, so guest v = 0 samples texture v = 0;
//   * GlesPresenter samples the frame texture with v = 0 at the top of the
//     screen, which is also where the CPU-uploaded frame (row 0 = guest top)
//     sits. CPU and GPU frames therefore have the identical orientation.
// These helpers encode the mapping so tests can pin it; GlesPgraphRenderer.java
// mirrors the same formulas.
[[nodiscard]] constexpr float nv2aGpuVertexNdcY(float guestY, float height) noexcept {
    return guestY / height * 2.0F - 1.0F;
}

struct Nv2aGpuScissorRect {
    std::uint32_t x = 0;
    std::uint32_t y = 0;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
};

[[nodiscard]] constexpr Nv2aGpuScissorRect nv2aGpuScissorRect(std::uint32_t clipX0,
                                                             std::uint32_t clipY0,
                                                             std::uint32_t clipX1,
                                                             std::uint32_t clipY1) noexcept {
    const std::uint32_t x0 = clipX0 < kNv2aPgraphWidth ? clipX0 : kNv2aPgraphWidth;
    const std::uint32_t x1 = clipX1 < kNv2aPgraphWidth ? clipX1 : kNv2aPgraphWidth;
    const std::uint32_t y0 = clipY0 < kNv2aPgraphHeight ? clipY0 : kNv2aPgraphHeight;
    const std::uint32_t y1 = clipY1 < kNv2aPgraphHeight ? clipY1 : kNv2aPgraphHeight;
    return Nv2aGpuScissorRect{x0, y0, x1 > x0 ? x1 - x0 : 0U, y1 > y0 ? y1 - y0 : 0U};
}

// One vertex in the recorded GPU drawlist: screen-space pixels (top-left
// origin, y down), depth 0..1 (smaller = nearer), clamped diffuse RGBA 0..1 and
// normalised texture coordinates.
struct PgraphGpuVertex {
    float x = 0.0F;
    float y = 0.0F;
    float z = 0.0F;
    float r = 1.0F;
    float g = 1.0F;
    float b = 1.0F;
    float a = 1.0F;
    float u = 0.0F;
    float v = 0.0F;
};

struct PgraphDrawCommand {
    enum class Type : std::uint8_t { Clear = 1, Triangle = 2 };
    Type type = Type::Clear;

    // --- Clear fields (pixel coordinates inclusive) ---
    std::uint16_t x0 = 0;
    std::uint16_t y0 = 0;
    std::uint16_t x1 = 0;
    std::uint16_t y1 = 0;
    std::uint32_t color = 0xFF000000U;  // opaque ARGB (alpha always 0xFF)
    float depth = 1.0F;                 // quantised depth clear value
    std::uint8_t clearFlags = 0;        // bit0 = colour, bit1 = depth
    std::uint8_t channelMask = 0;       // bit0 = R, bit1 = G, bit2 = B cleared

    // --- Triangle fields ---
    PgraphGpuVertex v[3];
    std::uint16_t clipX0 = 0;
    std::uint16_t clipY0 = 0;
    std::uint16_t clipX1 = static_cast<std::uint16_t>(kNv2aPgraphWidth);   // exclusive
    std::uint16_t clipY1 = static_cast<std::uint16_t>(kNv2aPgraphHeight);  // exclusive
    std::uint8_t depthTest = 0;
    std::uint8_t depthFunc = 3;  // 0..7 = GL_NEVER .. GL_ALWAYS (0x200 + value)
    std::uint8_t depthMask = 1;
    std::uint8_t colorMask = 7;  // bit0 = R, bit1 = G, bit2 = B
    std::uint16_t textureIndex = 0xFFFFU;  // 0xFFFF = untextured
    std::uint8_t textureBilinear = 0;
    // Phase 19: 0 = diffuse x texture0 (modulate), 1 = texture0 replaces the
    // vertex colour (register-combiner texture replace). Only meaningful when
    // textureIndex != 0xFFFF.
    std::uint8_t textureReplace = 0;
    // Phase 20: alpha blending (SET_BLEND_ENABLE / FUNC_SFACTOR / FUNC_DFACTOR).
    // When blendEnable is true the fragment colour = clamp(src*srcFactor +
    // dst*dstFactor) per channel (ADD), with the fragment alpha as the blend
    // alpha and an opaque destination (dst alpha = 1). The destination is the
    // pixel already in the target (the FBO / guest surface).
    std::uint8_t blendEnable = 0;
    PgraphBlendFactor blendSrcFactor = PgraphBlendFactor::One;
    PgraphBlendFactor blendDstFactor = PgraphBlendFactor::Zero;
};

// Snapshot of texture slot 0 decoded to RGBA8888 bytes (R, G, B, A per texel)
// so the GPU renderer can sample it without decoding NV2A layouts itself.
struct PgraphGpuTexture {
    std::uint16_t width = 0;
    std::uint16_t height = 0;
    std::uint32_t sourceOffset = 0;
    std::uint32_t sourceFormat = 0;
    std::uint8_t bilinear = 0;
    std::vector<std::uint8_t> rgba;
};

// ---------------------------------------------------------------------------
// Phase 18 — drawlist batch plan.
//
// Phase 17 issued one GL call per drawlist command: the nxdk debug text is
// drawn by the guest as ~190-640 partial white CLEAR_SURFACE rectangles per
// frame, i.e. hundreds of scissored glClear calls per frame. On a tile-based
// GPU (Galaxy A15: Mali-G57 MC2) a partial clear cannot use the fast-clear
// path: the driver has to load and store the affected tiles and split the
// render pass around every single clear, which dropped the live frame rate
// from ~20-30 FPS to ~3.5 FPS. The batch plan below merges adjacent commands
// that share identical state so the GPU renderer executes them as one draw:
//
//   * FullClear   — one CLEAR covering the whole 640x480 surface whose result a
//                   single fast full-surface glClear reproduces exactly (all
//                   three RGB channels selected, or depth only). Never merged.
//   * ClearQuads  — one or more adjacent CLEAR commands with identical
//                   (clearFlags, channelMask, colour, depth) state. Executed
//                   as one vertex-buffer draw with 6 vertices (two triangles,
//                   an exact pixel rectangle x0..x1 / y0..y1) per command,
//                   honouring the same colour mask / depth mask / depth value.
//   * Triangles   — one or more adjacent TRIANGLE commands with identical
//                   render state (clip rectangle, depth test/func/mask, colour
//                   mask, texture index and filter). Executed as one
//                   vertex-buffer draw with 3 vertices per command.
//
// No-op commands (a CLEAR without colour or depth bits, an empty rectangle, a
// TRIANGLE with an empty clip rectangle) are skipped and do not break a run.
// Batches never reorder commands: a batch only ever merges adjacent commands
// with the same state, so the rendered result is identical to executing every
// command in stream order.
// ---------------------------------------------------------------------------
enum class PgraphGpuBatchKind : std::uint8_t { FullClear = 0, ClearQuads = 1, Triangles = 2 };

struct PgraphGpuBatch {
    PgraphGpuBatchKind kind = PgraphGpuBatchKind::FullClear;
    // Index of the first merged command in the drawlist and how many merged
    // commands it contains (skipped no-op commands between them are not
    // counted).
    std::uint32_t firstCommand = 0;
    std::uint32_t commandCount = 0;

    // --- CLEAR state (FullClear / ClearQuads) ---
    std::uint8_t clearFlags = 0;   // bit0 = colour, bit1 = depth
    std::uint8_t channelMask = 0;  // bit0 = R, bit1 = G, bit2 = B, bit3 = alpha
    std::uint32_t clearColor = 0xFF000000U;
    float clearDepth = 1.0F;

    // --- TRIANGLE state (Triangles) ---
    std::uint8_t depthTest = 0;
    std::uint8_t depthFunc = 3;
    std::uint8_t depthMask = 1;
    std::uint8_t colorMask = 7;
    std::uint8_t textureBilinear = 0;
    std::uint8_t textureReplace = 0;
    // Phase 20: alpha blending state (part of the triangle batch key).
    std::uint8_t blendEnable = 0;
    std::uint8_t blendSrcFactor = 1;  // PgraphBlendFactor::One
    std::uint8_t blendDstFactor = 0;  // PgraphBlendFactor::Zero
    std::uint16_t textureIndex = 0xFFFFU;
    std::uint16_t clipX0 = 0;
    std::uint16_t clipY0 = 0;
    std::uint16_t clipX1 = static_cast<std::uint16_t>(kNv2aPgraphWidth);
    std::uint16_t clipY1 = static_cast<std::uint16_t>(kNv2aPgraphHeight);
};

// Plans the GPU draw batches for one frame drawlist (Phase 18).
[[nodiscard]] std::vector<PgraphGpuBatch> planGpuDrawBatches(
    const std::vector<PgraphDrawCommand>& commands);

// Phase 19 — register-combiner fast-path classification for the GPU 3D
// offload. Only these simple, exact configurations are executed on the GPU;
// every other combiner program (multi-stage chains, C0/C1 factors, dot
// products, mux, output mappings, ...) returns None and makes the frame fall
// back to the CPU rasteriser.
//
//   DiffusePassthrough — final combiner passes V0 straight through (no texture).
//   TextureReplace     — final combiner D = T0.rgb (A = B = C = ZERO); no stage
//                        writes T0's colour -> pixel = texel.
//   TextureModulate    — pixel = V0.rgb * T0.rgb, either as the final combiner
//                        A = T0, B = V0 (C = D = ZERO) or as one general stage
//                        ab = T0 * V0 -> R0 with final D = R0 (A = B = C = ZERO).
// Alpha is always forced opaque (0xFF) by both rasterisers, so only the colour
// word and colour inputs matter to the classification.
enum class PgraphCombinerFastPath : std::uint8_t {
    None = 0,
    DiffusePassthrough = 1,
    TextureReplace = 2,
    TextureModulate = 3,
};

// NV097_SET_DEPTH_FUNC values (GL-style 0x200..0x207, as the NV2A expects).
enum class PgraphDepthFunc : std::uint32_t {
    Never = 0x200U,
    Less = 0x201U,
    Equal = 0x202U,
    Lequal = 0x203U,
    Greater = 0x204U,
    Notequal = 0x205U,
    Gequal = 0x206U,
    Always = 0x207U,
};

// NV097_SET_BEGIN_END primitive operation values.
enum class PgraphPrimitive : std::uint32_t {
    End = 0x00U,
    Points = 0x01U,
    Lines = 0x02U,
    LineLoop = 0x03U,
    LineStrip = 0x04U,
    Triangles = 0x05U,
    TriangleStrip = 0x06U,
    TriangleFan = 0x07U,
    Quads = 0x08U,
    QuadStrip = 0x09U,
    Polygon = 0x0AU,
};

enum class PgraphZetaFormat : std::uint32_t {
    None = 0,
    Z16 = 1,       // 16-bit fixed point
    Z24S8 = 2,     // 24-bit fixed point (+8-bit stencil, stencil unused)
    Z32Float = 3,  // Z24S8 selected together with SET_CONTROL0.Z_FORMAT (bit 12)
};

// Phase-15 free-function depth helpers (inline in the header so both the
// legacy rasteriser TU and the register-combiner TU can use them without a
// per-pixel call). Nv2aPgraph::quantizeDepth()/depthCompare() delegate here.
inline float nv2aQuantizeDepthFor(PgraphZetaFormat format, float z) noexcept {
    if (!(z == z)) {  // NaN
        return 0.0F;
    }
    if (z < 0.0F) {
        z = 0.0F;
    } else if (z > 1.0F) {
        z = 1.0F;
    }
    switch (format) {
        case PgraphZetaFormat::Z16: {
            const double quantized = std::floor(static_cast<double>(z) * 65535.0 + 0.5) / 65535.0;
            const float result = static_cast<float>(quantized);
            return result > 1.0F ? 1.0F : result;
        }
        case PgraphZetaFormat::Z24S8: {
            const double quantized = std::floor(static_cast<double>(z) * 16777215.0 + 0.5) / 16777215.0;
            const float result = static_cast<float>(quantized);
            return result > 1.0F ? 1.0F : result;
        }
        case PgraphZetaFormat::Z32Float:
            return z;
        case PgraphZetaFormat::None:
        default:
            return z;  // internal float depth when no zeta format is configured
    }
}

inline bool nv2aDepthCompareFor(PgraphDepthFunc func, float incoming, float existing) noexcept {
    switch (func) {
        case PgraphDepthFunc::Never:
            return false;
        case PgraphDepthFunc::Less:
            return incoming < existing;
        case PgraphDepthFunc::Equal:
            return incoming == existing;
        case PgraphDepthFunc::Lequal:
            return incoming <= existing;
        case PgraphDepthFunc::Greater:
            return incoming > existing;
        case PgraphDepthFunc::Notequal:
            return incoming != existing;
        case PgraphDepthFunc::Gequal:
            return incoming >= existing;
        case PgraphDepthFunc::Always:
            return true;
        default:
            return false;
    }
}

struct PgraphStats {
    std::uint64_t pushBuffersSubmitted = 0;
    std::uint64_t pushBuffersRejected = 0;
    std::uint64_t pushBuffersExecuted = 0;
    std::uint64_t commandsExecuted = 0;
    std::uint64_t malformedCommands = 0;
    std::uint64_t clearCalls = 0;
    std::uint64_t triangles = 0;
    std::uint64_t lines = 0;
    std::uint64_t points = 0;
    std::uint64_t shadedPixels = 0;
    std::uint64_t framesPresented = 0;
    // Phase 14: real VP / array-draw / interrupt counters.
    std::uint64_t drawArraysCalls = 0;
    std::uint64_t vertexFetches = 0;
    std::uint64_t vshExecutions = 0;
    std::uint64_t vshInstructions = 0;
    std::uint64_t fireInterrupts = 0;
    std::uint64_t guestPixelsWritten = 0;
    std::uint64_t guestClears = 0;
    // Phase 20: WAIT_FOR_IDLE method count and alpha-blended pixel count.
    std::uint64_t waitForIdleCalls = 0;
    std::uint64_t blendedPixels = 0;
};

// Phase-7 NV2A PGRAPH device. It accepts guest-RAM pushbuffer submissions
// (queued through Nv2a2D's CAIRNX kick register), decodes PFIFO method headers,
// updates the NV097 state subset, and rasterises triangles/quads/points/lines
// into a host-side 640x480 colour + depth surface. Rendering happens only when
// RuntimeSession::syncFramebuffer() runs at render rate, never per guest step.

class Nv2aPgraph final {
public:
    explicit Nv2aPgraph(std::size_t guestRamSize = 64U * 1024U * 1024U) noexcept;

    // --- PFIFO pushbuffer decoding ---
    // Decodes one method-0 pushbuffer header word. Returns false for PFIFO
    // jump/call/return/reserved forms and for a non-increasing header with a
    // zero data-word count.
    [[nodiscard]] static bool decodeCommandHeader(std::uint32_t word, PfifoCommand& out) noexcept;

    // Queues a guest-RAM pushbuffer (4-byte aligned address, word count
    // 1..kNv2aPushBufferMaxWords, fully inside guest RAM) for render-time
    // execution. Returns false when the range is invalid or the queue is full.
    bool submitPushBuffer(std::uint32_t guestAddress, std::uint32_t wordCount) noexcept;

    // Executes every queued pushbuffer in submission order against guest RAM.
    // Returns true when at least one buffer ran.
    bool executePending(const GuestMemory& memory);

    // Decodes and executes a flat pushbuffer at `guestAddress` (wordCount
    // 32-bit words). Returns false on a malformed header, truncated data or a
    // safety-limit overflow (malformedCommands is incremented).
    bool executePushBufferRange(const GuestMemory& memory,
                                std::uint32_t guestAddress,
                                std::uint32_t wordCount);

    [[nodiscard]] std::size_t pendingPushBuffers() const noexcept { return pendingCount_; }

    // --- Direct NV097 method execution ---
    void processMethod(std::uint32_t method, std::uint32_t parameter, const GuestMemory& memory);

    // --- PGRAPH state accessors ---
    [[nodiscard]] std::uint32_t surfaceFormat() const noexcept { return surfaceFormat_; }
    [[nodiscard]] std::uint32_t surfacePitch() const noexcept { return surfacePitch_; }
    [[nodiscard]] std::uint32_t surfaceColorOffset() const noexcept { return surfaceColorOffset_; }
    [[nodiscard]] std::uint32_t surfaceZetaOffset() const noexcept { return surfaceZetaOffset_; }
    [[nodiscard]] std::uint32_t surfaceClipHorizontal() const noexcept { return surfaceClipH_; }
    [[nodiscard]] std::uint32_t surfaceClipVertical() const noexcept { return surfaceClipV_; }
    [[nodiscard]] std::uint32_t control0() const noexcept { return control0_; }
    [[nodiscard]] std::uint32_t colorMask() const noexcept { return colorMask_; }
    [[nodiscard]] std::uint32_t colorClearValue() const noexcept { return colorClearValue_; }
    [[nodiscard]] std::uint32_t zstencilClearValue() const noexcept { return zstencilClearValue_; }
    [[nodiscard]] std::uint32_t clearRectHorizontal() const noexcept { return clearRectH_; }
    [[nodiscard]] std::uint32_t clearRectVertical() const noexcept { return clearRectV_; }
    [[nodiscard]] std::uint32_t shadeMode() const noexcept { return shadeMode_; }
    [[nodiscard]] bool depthTestEnabled() const noexcept { return depthTestEnable_; }
    [[nodiscard]] PgraphDepthFunc depthFunc() const noexcept { return depthFunc_; }
    [[nodiscard]] bool depthMask() const noexcept { return depthMask_; }
    // Phase 20: alpha blending state (SET_BLEND_ENABLE / FUNC_SFACTOR / FUNC_DFACTOR).
    [[nodiscard]] bool blendEnabled() const noexcept { return blendEnable_; }
    [[nodiscard]] std::uint32_t blendSrcFactorNv097() const noexcept { return blendSrcFactor_; }
    [[nodiscard]] std::uint32_t blendDstFactorNv097() const noexcept { return blendDstFactor_; }
    [[nodiscard]] PgraphBlendFactor blendSrcFactor() const noexcept {
        return nv2aBlendFactorFromNv097(blendSrcFactor_);
    }
    [[nodiscard]] PgraphBlendFactor blendDstFactor() const noexcept {
        return nv2aBlendFactorFromNv097(blendDstFactor_);
    }
    // True when blending is disabled or both factors are modelled
    // (constant-colour factors are not).
    [[nodiscard]] bool blendSupported() const noexcept {
        return !blendEnable_ ||
               (nv2aBlendFactorSupported(blendSrcFactor()) &&
                nv2aBlendFactorSupported(blendDstFactor()));
    }
    [[nodiscard]] PgraphZetaFormat zetaFormat() const noexcept;
    [[nodiscard]] PgraphPrimitive primitive() const noexcept { return primitive_; }

    // Texture slot 0 state (slots 1..3 are accepted and ignored in phase 7).
    [[nodiscard]] bool textureEnabled() const noexcept { return textureEnabled_; }
    [[nodiscard]] std::uint32_t textureOffset() const noexcept { return textureOffset_; }
    [[nodiscard]] std::uint32_t textureFormat() const noexcept { return textureFormat_; }
    [[nodiscard]] std::uint32_t textureAddress() const noexcept { return textureAddress_; }
    [[nodiscard]] std::uint32_t textureControl0() const noexcept { return textureControl0_; }
    [[nodiscard]] std::uint32_t textureControl1() const noexcept { return textureControl1_; }
    [[nodiscard]] std::uint32_t textureFilter() const noexcept { return textureFilter_; }
    [[nodiscard]] std::uint32_t textureWidth() const noexcept { return textureWidth_; }
    [[nodiscard]] std::uint32_t textureHeight() const noexcept { return textureHeight_; }
    [[nodiscard]] bool textureBilinear() const noexcept;

    // --- Render target (host-side 640x480 ARGB + float depth) ---
    [[nodiscard]] bool hasFrame() const noexcept { return hasFrame_; }
    [[nodiscard]] bool dirty() const noexcept { return dirty_; }
    [[nodiscard]] std::uint32_t width() const noexcept { return kNv2aPgraphWidth; }
    [[nodiscard]] std::uint32_t height() const noexcept { return kNv2aPgraphHeight; }
    [[nodiscard]] std::uint32_t colorPixel(std::uint32_t x, std::uint32_t y) const noexcept;
    [[nodiscard]] float depthPixel(std::uint32_t x, std::uint32_t y) const noexcept;
    [[nodiscard]] std::uint32_t clipX0() const noexcept { return clipX0_; }
    [[nodiscard]] std::uint32_t clipX1() const noexcept { return clipX1_; }
    [[nodiscard]] std::uint32_t clipY0() const noexcept { return clipY0_; }
    [[nodiscard]] std::uint32_t clipY1() const noexcept { return clipY1_; }

    // --- Software rasteriser ---
    // NV097_CLEAR_SURFACE: bits 4..7 (R|G|B|A) clear colour inside the clear
    // rect, bit 0 clears depth (using ZSTENCIL_CLEAR_VALUE). Colour is stored
    // opaque (alpha forced to 0xFF) because CAIRNX has no destination alpha yet.
    void clear(std::uint32_t mask);

    // Rasterises one triangle: edge functions, optional perspective-correct
    // colour/texture interpolation (w != 1), screen-space linear Z, depth test
    // + depth write, optional texture-0 multiply.
    void drawTriangle(const PgraphVertex& a,
                      const PgraphVertex& b,
                      const PgraphVertex& c,
                      const GuestMemory* memory = nullptr);
    void drawLine(const PgraphVertex& a, const PgraphVertex& b, const GuestMemory* memory = nullptr);
    void drawPoint(const PgraphVertex& vertex, const GuestMemory* memory = nullptr);

    // --- Phase-15 register combiner state (public for tests) -------------
    [[nodiscard]] std::uint32_t combinerColorIcw(std::uint32_t stage) const noexcept {
        return stage < kNv2aCombinerStageCount ? combinerColorIcw_[stage] : 0U;
    }
    [[nodiscard]] std::uint32_t combinerAlphaIcw(std::uint32_t stage) const noexcept {
        return stage < kNv2aCombinerStageCount ? combinerAlphaIcw_[stage] : 0U;
    }
    [[nodiscard]] std::uint32_t combinerColorOcw(std::uint32_t stage) const noexcept {
        return stage < kNv2aCombinerStageCount ? combinerColorOcw_[stage] : 0U;
    }
    [[nodiscard]] std::uint32_t combinerAlphaOcw(std::uint32_t stage) const noexcept {
        return stage < kNv2aCombinerStageCount ? combinerAlphaOcw_[stage] : 0U;
    }
    [[nodiscard]] std::uint32_t combinerFactor0(std::uint32_t stage) const noexcept {
        return stage < kNv2aCombinerStageCount ? combinerFactor0_[stage] : 0U;
    }
    [[nodiscard]] std::uint32_t combinerFactor1(std::uint32_t stage) const noexcept {
        return stage < kNv2aCombinerStageCount ? combinerFactor1_[stage] : 0U;
    }
    [[nodiscard]] std::uint32_t combinerControl() const noexcept { return combinerControl_; }
    [[nodiscard]] std::uint32_t finalCombinerColor() const noexcept { return finalCombinerColor_; }
    [[nodiscard]] std::uint32_t finalCombinerAlpha() const noexcept { return finalCombinerAlpha_; }
    [[nodiscard]] std::uint32_t specularFogFactor(std::uint32_t index) const noexcept {
        return index < 2U ? specFogFactor_[index] : 0U;
    }
    [[nodiscard]] std::uint32_t shaderStageProgram() const noexcept { return shaderStageProgram_; }
    [[nodiscard]] std::uint32_t shaderOtherStageInput() const noexcept { return shaderOtherStageInput_; }
    // True once the guest programmed the final combiner words or any general
    // combiner stage. When false the rasteriser keeps the phase-7/14 diffuse
    // (x) texture path untouched.
    [[nodiscard]] bool registerCombinerEnabled() const noexcept;
    // Evaluates the programmed register-combiner chain (general stages +
    // final combiner) for one pixel. `diffuse` is the primary vertex colour
    // (v0, RGBA floats), `texel` the sampled texture-0 colour (t0 when
    // hasTexel). Returns false when no combiner state is programmed. Output
    // floats are not clamped (hardware clamps at the framebuffer write).
    bool runRegisterCombiner(const float diffuse[4], bool hasTexel, const float texel[4],
                             float outRgba[4]) const noexcept;
    // Fast-path classification: true when the programmed combiner chain is the
    // classic pbkit default "final combiner passes V0 straight through"
    // (A = B = C = ZERO, D = V0.rgb, G = V0.a with identity mapping, and no
    // general stage writes V0). The rasteriser then skips the generic
    // per-pixel combiner evaluation because the result is exactly the diffuse
    // vertex colour. Real nxdk pbkit samples program exactly this state.
    //
    // Phase 16: both registerCombinerEnabled() and this classification are
    // cached and only rebuilt when a combiner register changes in
    // processMethod()/reset() (previously all 8 stages were re-scanned on
    // every single triangle).
    [[nodiscard]] bool registerCombinerIsDiffusePassthrough() const noexcept;
    // Phase 19: the cached fast-path classification used by the GPU drawlist
    // recorder (DiffusePassthrough / TextureReplace / TextureModulate) or None.
    [[nodiscard]] PgraphCombinerFastPath registerCombinerFastPath() const noexcept;
    // Number of times the cached combiner state was rebuilt (public so tests
    // can verify that per-triangle use does not re-scan the registers).
    [[nodiscard]] std::uint64_t combinerCacheRebuilds() const noexcept {
        return combinerCacheRebuilds_;
    }
    // Phase 20: true when the programmed register combiner's alpha output is
    // the vertex diffuse alpha (final combiner G = V0.a and no general stage
    // overwrites V0's alpha). The GPU drawlist fastener uses vertex alpha for
    // blending, so blending on the GPU is only exact when this holds.
    [[nodiscard]] bool registerCombinerAlphaIsVertexAlpha() const noexcept {
        refreshCombinerCache();
        return combinerAlphaVertexCached_;
    }

    // Presents the current 3D surface into a host Framebuffer through
    // Framebuffer::presentGuestBuffer() (guestActive becomes true, so the
    // existing VideoSettings filter/scale/interpolation path applies).
    bool presentToFramebuffer(Framebuffer& framebuffer);

    [[nodiscard]] const PgraphStats& stats() const noexcept { return stats_; }

    // --- Phase-14 PGRAPH MMIO / context / IRQ state ------------------------
    // Returns true when `offset` (relative to 0xFD000000) is a PGRAPH-owned
    // register (interrupt/trap/FIFO/parameter) whose value comes from here.
    [[nodiscard]] bool mmioRead(std::uint32_t offset, std::uint32_t& value) const noexcept;
    [[nodiscard]] bool mmioWrite(std::uint32_t offset, std::uint32_t value) noexcept;
    void setContextInstance(std::uint32_t instance, std::uint32_t engine) noexcept {
        contextInstance_ = instance;
        contextEngine_ = engine;
    }
    // SET_CONTEXT_DMA_COLOR / SET_CONTEXT_DMA_ZETA resolve a RAMHT handle to a
    // PRAMIN DMA context instance; the base address inside that instance is
    // updated by the guest (PB_SETOUTER) and pushed in here by the NV2A.
    // DMA context Address fields carry two low flag bits (pbkit writes
    // buffer|3 for linear pitch surfaces); the GPU ignores bits 1:0.
    void setColorDmaContext(std::uint32_t instance, std::uint32_t base) noexcept {
        colorDmaInstance_ = instance;
        colorDmaBase_ = base & 0x03FFFFFCU;
    }
    void setZetaDmaContext(std::uint32_t instance, std::uint32_t base) noexcept {
        zetaDmaInstance_ = instance;
        zetaDmaBase_ = base & 0x03FFFFFCU;
    }
    void setColorDmaBase(std::uint32_t base) noexcept { colorDmaBase_ = base & 0x03FFFFFCU; }
    void setZetaDmaBase(std::uint32_t base) noexcept { zetaDmaBase_ = base & 0x03FFFFFCU; }
    [[nodiscard]] std::uint32_t colorDmaBase() const noexcept { return colorDmaBase_; }
    [[nodiscard]] std::uint32_t zetaDmaBase() const noexcept { return zetaDmaBase_; }
    [[nodiscard]] std::uint32_t guestColorSurfaceOffset() const noexcept {
        return (colorDmaBase_ + surfaceColorOffset_) & 0x03FFFFFCU;
    }
    [[nodiscard]] std::uint32_t contextInstance() const noexcept { return contextInstance_; }
    // True while the pfifo pusher must stall: FIFO access disabled or the
    // PGRAPH is waiting for the CPU/DPC to service a FIRE_INTERRUPT trap.
    [[nodiscard]] bool dmaBlocked() const noexcept;
    [[nodiscard]] bool waitingForNop() const noexcept { return waitingForNop_; }
    // PGRAPH interrupt pending bits that are enabled for the PMC line.
    [[nodiscard]] bool pmcInterruptPending() const noexcept {
        return (pgraphIntr_ & pgraphIntrEn_ & kNv2aPgraphIntrMask) != 0U;
    }
    [[nodiscard]] std::uint32_t pgraphIntr() const noexcept { return pgraphIntr_; }
    [[nodiscard]] std::uint32_t pgraphIntrEn() const noexcept { return pgraphIntrEn_; }
    [[nodiscard]] std::uint32_t trappedAddress() const noexcept { return trappedAddress_; }
    [[nodiscard]] std::uint32_t trappedDataLow() const noexcept { return trappedDataLow_; }
    [[nodiscard]] std::uint32_t parameterA() const noexcept { return parameterA_; }
    [[nodiscard]] std::uint32_t parameterB() const noexcept { return parameterB_; }
    [[nodiscard]] std::uint32_t pgraphFifo() const noexcept { return pgraphFifo_; }
    // True once a triangle/clear has been written into the guest surface
    // selected by SET_SURFACE_COLOR_OFFSET / SET_SURFACE_PITCH.
    [[nodiscard]] bool guestSurfaceActive() const noexcept { return guestSurfaceActive_; }
    [[nodiscard]] std::uint32_t colorPitch() const noexcept { return colorPitch_; }
    [[nodiscard]] std::uint32_t zetaPitch() const noexcept { return zetaPitch_; }
    [[nodiscard]] std::uint32_t programStart() const noexcept { return programStart_; }
    [[nodiscard]] std::uint32_t transformExecutionMode() const noexcept { return transformExecMode_; }
    [[nodiscard]] std::uint32_t transformProgramLength() const noexcept { return programLength_; }

    // Direct VP execution entry point (public for tests): executes the
    // uploaded transform program on one vertex input and returns outputs.
    [[nodiscard]] bool runTransformProgram(const float input[16][4], float output[13][4]) noexcept;
    [[nodiscard]] const std::array<std::array<std::uint32_t, 4>, kNv2aMaxTransformProgramLength>&
    transformProgram() const noexcept { return program_; }
    [[nodiscard]] const std::array<std::array<std::uint32_t, 4>, kNv2aVshConstantCount>&
    transformConstants() const noexcept { return constants_; }
    [[nodiscard]] std::uint32_t vertexArrayFormat(std::uint32_t slot) const noexcept {
        return slot < kNv2aVshInputCount ? vertexArrays_[slot].format : 0U;
    }
    [[nodiscard]] std::uint32_t vertexArrayOffset(std::uint32_t slot) const noexcept {
        return slot < kNv2aVshInputCount ? vertexArrays_[slot].offset : 0U;
    }
    // Fetches one vertex from the configured vertex data arrays.
    bool fetchVertexArray(std::uint32_t vertexIndex, const GuestMemory& memory,
                          float input[16][4]) const noexcept;

    // --- Phase-17 GPU 3D drawlist capture / offload -------------------------
    // Capture records supported CLEAR_SURFACE commands and diffuse/legacy
    // triangles into a frame-scoped drawlist. Recording alone (offload off)
    // still runs the CPU rasteriser, so tests can compare the drawlist with
    // the CPU reference output bit-for-bit. Offload (implies capture) skips
    // CPU rasterisation of recorded commands so a GPU can execute them.
    void setGpuDrawCapture(bool enabled) noexcept;
    [[nodiscard]] bool gpuDrawCapture() const noexcept { return gpuDrawCapture_; }
    void setGpuDrawOffload(bool enabled) noexcept;
    [[nodiscard]] bool gpuDrawOffload() const noexcept { return gpuDrawOffload_; }
    void clearGpuDrawList() noexcept;
    [[nodiscard]] const std::vector<PgraphDrawCommand>& gpuDrawList() const noexcept {
        return gpuDrawList_;
    }
    [[nodiscard]] const std::vector<PgraphGpuTexture>& gpuDrawTextures() const noexcept {
        return gpuDrawTextures_;
    }
    [[nodiscard]] bool gpuDrawListFailed() const noexcept { return drawListFailed_; }
    [[nodiscard]] bool gpuDrawListOverflowed() const noexcept { return drawListOverflow_; }
    // Phase 19 hotfix: the reason of the most recent failure (first reason wins
    // until the next setGpuDrawOffload(true)); "none" when nothing failed.
    [[nodiscard]] GpuDrawFailReason gpuDrawFailReason() const noexcept { return failReason_; }
    [[nodiscard]] const char* gpuDrawFailReasonName() const noexcept {
        return nv2aGpuDrawFailReasonName(failReason_);
    }
    // True once any command (or failure) was captured since the last clear.
    [[nodiscard]] bool gpuFrameCaptured() const noexcept { return gpuFrameActive_; }
    // Set when the guest code reads the colour surface while offload skipped
    // the CPU rasterisation (guest RAM framebuffer readback is required).
    [[nodiscard]] bool gpuReadbackRequested() const noexcept {
        return gpuReadbackFlag_.load(std::memory_order_relaxed);
    }
    void clearGpuReadbackFlag() const noexcept {
        gpuReadbackFlag_.store(false, std::memory_order_relaxed);
    }
    // Serialises the frame drawlist for the GLES 3.0 renderer (little-endian):
    // header (magic, version, commandCount, textureCount, flags), texture
    // snapshots, then commands. Returns bytes written, or 0 when capacity is
    // too small.
    [[nodiscard]] std::size_t gpuDrawListSerializedSize() const noexcept;
    std::size_t serializeGpuDrawList(std::byte* out, std::size_t capacity) const noexcept;

    // --- Phase 20: completed-frame gating -----------------------------------
    // While the GPU drawlist offload is armed, recorded commands accumulate
    // in the staging list (gpuDrawList()/gpuDrawTextures(), as before). The
    // render thread only ever receives a *completed* frame: a frame-boundary
    // event promotes the staging list into the ready frame
    // (gpuReadyFramePending()), and renderGpuDrawList() serialises that ready
    // frame instead of the staging list. This is what removes the 60 Hz
    // flicker / black frames: a pull that lands in the middle of a guest
    // frame returns 0 ("keep presenting the last completed frame") instead of
    // a partial drawlist (e.g. clear-only -> black, or text without the 3D
    // scene).
    //
    // Frame-boundary events:
    //   * scanout flip — any write to PCRTC_START while the offload is armed
    //     (Nv2a2D calls notifyFrameBoundary(); nxdk pbkit / D3D swap cycles
    //     the scanout surface this way — nxdk triangle.xbe flips 3 surfaces);
    //   * PGRAPH flip methods (FLIP_INCREMENT_WRITE / FLIP_STALL);
    //   * an explicit CairnFramePresent / guest halt (non-flipping demos);
    //   * NV097_WAIT_FOR_IDLE while no flip has been seen yet (single-buffer
    //     homebrew that draws a frame then idles without ever flipping).
    // A boundary with nothing staged is an idle frame: no new ready frame is
    // produced and the render thread keeps the previous frame on screen.
    void notifyFrameBoundary() noexcept;
    void notifyWaitForIdle() noexcept;
    void commitGpuFrame() noexcept;
    // Drops the staging list and clears the ready frame (fresh offload).
    void resetGpuFrameGating() noexcept;
    // Transient overflow recovery: drops the partial staging list, re-arms
    // the offload and marks the staging tail of the dropped frame to be
    // discarded at the next frame boundary (never presented as a frame).
    void rearmGpuDrawOffloadAfterOverflow() noexcept;
    [[nodiscard]] bool gpuReadyFramePending() const noexcept { return gpuFrameReady_; }
    [[nodiscard]] bool gpuFlipGatingActive() const noexcept { return gpuFlipGating_; }
    [[nodiscard]] std::uint64_t gpuCompletedFrames() const noexcept { return gpuCompletedFrames_; }
    [[nodiscard]] std::uint64_t gpuFrameBoundaries() const noexcept { return gpuFrameBoundaries_; }
    [[nodiscard]] std::uint64_t gpuOverwrittenReadyFrames() const noexcept {
        return gpuOverwrittenReadyFrames_;
    }
    [[nodiscard]] std::uint64_t gpuDroppedPartialFrames() const noexcept {
        return gpuDroppedPartialFrames_;
    }
    [[nodiscard]] std::size_t gpuReadyFrameSerializedSize() const noexcept;
    std::size_t serializeGpuReadyFrame(std::byte* out, std::size_t capacity) const noexcept;
    void clearGpuReadyFrame() noexcept;

    // Restores power-on defaults and clears the render target.
    void reset() noexcept;

    // --- Morton / Z-order helpers (public for tests) ---
    // Maps (x, y) to the Z-order (Morton) pixel index for a power-of-two
    // texture of `width` x `height` pixels (x's bits go to the lower of each
    // pair of interleaved positions, matching the NV2A swizzled layout).
    [[nodiscard]] static std::uint32_t mortonIndex2D(std::uint32_t x,
                                                     std::uint32_t y,
                                                     std::uint32_t width,
                                                     std::uint32_t height) noexcept;

private:
    struct PendingPushBuffer {
        std::uint32_t address = 0;
        std::uint32_t words = 0;
    };

    void ensureSurface();
    void updateClip() noexcept;
    [[nodiscard]] float quantizeDepth(float z) const noexcept;
    [[nodiscard]] float depthClearValue() const noexcept;
    [[nodiscard]] bool depthCompare(float incoming, float existing) const noexcept;
    void writeShadedPixel(int x, int y, std::uint32_t argb, float z) noexcept;
    // Phase-15: drawTriangle() (defined in nv2a_combiner.cpp) dispatches to
    // the register-combiner rasteriser when the guest programmed combiners,
    // otherwise to the legacy diffuse rasteriser in nv2a_pgraph.cpp.
    void drawTriangleLegacy(const PgraphVertex& a, const PgraphVertex& b,
                            const PgraphVertex& c, const GuestMemory* memory);
    void rasterizeCombinedTriangle(const PgraphVertex& a, const PgraphVertex& b,
                                   const PgraphVertex& c, const GuestMemory* memory);

    // Phase-17 GPU drawlist recording helpers (nv2a_gpu_drawlist.cpp).
    enum class GpuRecordResult : std::uint8_t { Skipped, Recorded, Unsupported };
    void recordGpuClearCommand(std::uint32_t mask, std::uint32_t xmin, std::uint32_t xmax,
                               std::uint32_t ymin, std::uint32_t ymax, bool clearColor,
                               bool clearDepth) noexcept;
    [[nodiscard]] GpuRecordResult recordGpuTriangle(const PgraphVertex& a, const PgraphVertex& b,
                                                    const PgraphVertex& c,
                                                    const GuestMemory* memory);
    [[nodiscard]] std::uint16_t snapshotGpuTexture(const GuestMemory& memory) noexcept;
    void armGpuReadWatch() noexcept;
    void failGpuDrawList(GpuDrawFailReason reason = GpuDrawFailReason::None) noexcept;
    // Phase 20: clears only the staging list (in-progress frame).
    void resetGpuStaging() noexcept;

    void beginEnd(std::uint32_t op);
    void finishInlineVertex(const GuestMemory* memory);
    void appendVertex(const PgraphVertex& vertex, const GuestMemory* memory);
    [[nodiscard]] PgraphVertex currentInlineVertex() const noexcept;
    void drawArrays(std::uint32_t parameter, const GuestMemory& memory);
    [[nodiscard]] bool guestSurfaceEnabled() const noexcept;
    // Phase-15: resolves the guest colour surface once per clear/draw call to
    // a direct host RAM pointer so the inner pixel loop no longer calls
    // guestSurfaceEnabled() + GuestMemory::write() (checks + block-cache
    // invalidation) for every pixel. pixels == nullptr when no guest surface
    // is active.
    struct GuestSurfaceTarget {
        std::uint8_t* pixels = nullptr;
        std::uint32_t base = 0;
        std::uint32_t pitch = 0;
    };
    [[nodiscard]] GuestSurfaceTarget resolveGuestSurface() const noexcept;
    void writeGuestPixel(int x, int y, std::uint32_t argb) noexcept;
    void clearGuestColor(std::uint32_t xmin, std::uint32_t xmax, std::uint32_t ymin,
                         std::uint32_t ymax, std::uint32_t argb) noexcept;

    // Phase-15: always_inline keeps the legacy rasteriser's inner loop free of
    // a per-pixel sampleTexture() call (the out-of-line call + spill reloads
    // cost about half of the triangle step time in the x86-64 host benchmark).
    [[nodiscard]] bool sampleTexture(const GuestMemory& memory,
                                                               float u,
                                                               float v,
                                                               std::uint32_t& outArgb) const;

    // Phase 16: combiner register cache (dirty flag invalidated by every
    // combiner register write and by reset()).
    [[nodiscard]] bool computeRegisterCombinerEnabled() const noexcept;
    [[nodiscard]] PgraphCombinerFastPath computeRegisterCombinerFastPath() const noexcept;
    // Phase 20: final combiner alpha output is the vertex diffuse alpha.
    [[nodiscard]] bool computeRegisterCombinerAlphaIsVertexAlpha() const noexcept;
    void refreshCombinerCache() const noexcept;
    void invalidateCombinerCache() noexcept { combinerCacheValid_ = false; }

    std::size_t ramSize_;
    std::vector<std::uint32_t> color_;
    std::vector<float> depth_;
    std::vector<PgraphVertex> pendingVertices_;

    // Surface / PGRAPH registers.
    std::uint32_t surfaceFormat_ =
        kNv097SurfaceFormatColorA8R8G8B8 |
        (kNv097SurfaceFormatZetaZ24S8 << 4) |
        (0x1U << 8);  // PITCH
    std::uint32_t surfacePitch_ = 0;
    std::uint32_t surfaceColorOffset_ = 0;
    std::uint32_t surfaceZetaOffset_ = 0;
    std::uint32_t surfaceClipH_ = kNv2aPgraphWidth << 16;
    std::uint32_t surfaceClipV_ = kNv2aPgraphHeight << 16;
    std::uint32_t control0_ = 0;
    std::uint32_t colorMask_ = kNv097ColorMaskAll;
    std::uint32_t colorClearValue_ = 0;
    std::uint32_t zstencilClearValue_ = 0xFFFFFF00U;  // depth 1.0, stencil 0
    std::uint32_t clearRectH_ = (kNv2aPgraphWidth - 1U) << 16;
    std::uint32_t clearRectV_ = (kNv2aPgraphHeight - 1U) << 16;
    std::uint32_t shadeMode_ = 0x1D01U;  // SMOOTH
    bool depthTestEnable_ = false;
    PgraphDepthFunc depthFunc_ = PgraphDepthFunc::Lequal;
    bool depthMask_ = true;
    // Phase 20: alpha blending state (SET_BLEND_ENABLE / FUNC_SFACTOR / FUNC_DFACTOR).
    bool blendEnable_ = false;
    std::uint32_t blendSrcFactor_ = kNv097BlendOne;
    std::uint32_t blendDstFactor_ = kNv097BlendZero;

    // Phase-15 register combiner registers (NV097 SET_COMBINER_*).
    std::array<std::uint32_t, kNv2aCombinerStageCount> combinerColorIcw_{};
    std::array<std::uint32_t, kNv2aCombinerStageCount> combinerAlphaIcw_{};
    std::array<std::uint32_t, kNv2aCombinerStageCount> combinerColorOcw_{};
    std::array<std::uint32_t, kNv2aCombinerStageCount> combinerAlphaOcw_{};
    std::array<std::uint32_t, kNv2aCombinerStageCount> combinerFactor0_{};
    std::array<std::uint32_t, kNv2aCombinerStageCount> combinerFactor1_{};
    std::uint32_t combinerControl_ = 0;
    std::uint32_t finalCombinerColor_ = 0;  // SET_COMBINER_SPECULAR_FOG_CW0
    std::uint32_t finalCombinerAlpha_ = 0;  // SET_COMBINER_SPECULAR_FOG_CW1
    std::array<std::uint32_t, 2> specFogFactor_{};
    std::uint32_t shaderStageProgram_ = 0;
    std::uint32_t shaderOtherStageInput_ = 0;
    // Phase 16: cached registerCombinerEnabled()/registerCombinerIsDiffusePassthrough().
    mutable bool combinerCacheValid_ = false;
    mutable bool combinerEnabledCached_ = false;
    mutable PgraphCombinerFastPath combinerFastPathCached_ = PgraphCombinerFastPath::None;
    mutable std::uint64_t combinerCacheRebuilds_ = 0;
    mutable bool combinerAlphaVertexCached_ = false;

    // Texture slot 0.
    std::uint32_t textureOffset_ = 0;
    std::uint32_t textureFormat_ = 0;
    std::uint32_t textureAddress_ = 0;
    std::uint32_t textureControl0_ = 0;
    std::uint32_t textureControl1_ = 0;
    std::uint32_t textureFilter_ = 0;
    std::uint32_t textureWidth_ = 0;
    std::uint32_t textureHeight_ = 0;
    bool textureEnabled_ = false;

    // Inline vertex attributes and primitive assembly.
    float inlineAttributes_[kNv2aVertexAttrCount][4] = {};
    PgraphPrimitive primitive_ = PgraphPrimitive::End;

    // Effective clip rectangle (exclusive upper bounds) in surface pixels.
    std::uint32_t clipX0_ = 0;
    std::uint32_t clipY0_ = 0;
    std::uint32_t clipX1_ = kNv2aPgraphWidth;
    std::uint32_t clipY1_ = kNv2aPgraphHeight;

    bool hasFrame_ = false;
    bool dirty_ = false;

    PendingPushBuffer pending_[kNv2aMaxPendingPushBuffers] = {};
    std::size_t pendingCount_ = 0;

    // --- Phase-14 state -----------------------------------------------------
    struct VertexArrayFormat {
        std::uint32_t format = 0;  // TYPE | SIZE<<4 | STRIDE<<8
        std::uint32_t offset = 0;
        bool dmaSelect = false;
    };
    std::array<VertexArrayFormat, kNv2aVshInputCount> vertexArrays_{};
    std::array<std::array<std::uint32_t, 4>, kNv2aMaxTransformProgramLength> program_{};
    std::array<std::array<std::uint32_t, 4>, kNv2aVshConstantCount> constants_{};
    std::uint32_t programLoad_ = 0;
    std::uint32_t programStart_ = 0;
    std::uint32_t programLength_ = 0;
    std::uint32_t constantLoad_ = 0;
    std::uint32_t transformExecMode_ = 0;
    std::uint32_t transformRangeMode_ = 0;
    std::uint32_t programCxtWriteEn_ = 0;

    std::uint32_t colorPitch_ = 0;
    std::uint32_t zetaPitch_ = 0;
    std::uint32_t colorDmaInstance_ = 0;
    std::uint32_t zetaDmaInstance_ = 0;
    std::uint32_t colorDmaBase_ = 0;
    std::uint32_t zetaDmaBase_ = 0;
    bool guestSurfaceActive_ = false;
    bool cullFaceEnable_ = false;
    std::uint32_t cullFace_ = 0x0405U;   // GL_BACK
    std::uint32_t frontFace_ = 0x0900U;  // GL_CW
    bool flipStall_ = false;

    std::uint32_t contextInstance_ = 0;
    std::uint32_t contextEngine_ = 0;
    std::uint32_t pgraphIntr_ = 0;
    std::uint32_t pgraphIntrEn_ = 0;
    std::uint32_t nsource_ = 0;
    std::uint32_t trappedAddress_ = 0;
    std::uint32_t trappedDataLow_ = 0;
    std::uint32_t parameterA_ = 0;
    std::uint32_t parameterB_ = 0;
    std::uint32_t pgraphFifo_ = 0;
    bool waitingForNop_ = false;
    GuestMemory* activeMemory_ = nullptr;

    // Phase-17 GPU 3D drawlist state (frame-scoped; cleared by clearGpuDrawList).
    bool gpuDrawCapture_ = false;
    bool gpuDrawOffload_ = false;
    bool gpuFrameActive_ = false;
    bool drawListFailed_ = false;
    bool drawListOverflow_ = false;
    GpuDrawFailReason failReason_ = GpuDrawFailReason::None;
    bool gpuWatchSuppressed_ = false;
    std::vector<PgraphDrawCommand> gpuDrawList_;
    std::vector<PgraphGpuTexture> gpuDrawTextures_;
    std::uint32_t gpuDrawTextureBytes_ = 0;
    mutable std::atomic<bool> gpuReadbackFlag_{false};

    // Phase 20: completed-frame gating. The staging list above is promoted to
    // the ready frame only at a frame boundary; the render thread pulls the
    // ready frame (never the staging list).
    std::vector<PgraphDrawCommand> gpuReadyList_;
    std::vector<PgraphGpuTexture> gpuReadyTextures_;
    bool gpuFrameReady_ = false;
    bool gpuFlipGating_ = false;          // a flip boundary has completed a frame
    bool gpuSkipStagingUntilFlip_ = false;  // overflow recovery: drop staging tail
    std::uint64_t gpuCompletedFrames_ = 0;
    std::uint64_t gpuFrameBoundaries_ = 0;
    std::uint64_t gpuOverwrittenReadyFrames_ = 0;
    std::uint64_t gpuDroppedPartialFrames_ = 0;

    PgraphStats stats_;
};

inline bool Nv2aPgraph::sampleTexture(const GuestMemory& memory,
                                      float u,
                               float v,
                               std::uint32_t& outArgb) const {
    if (!textureEnabled_) {
        return false;
    }
    const std::uint32_t colorFormat = (textureFormat_ & kNv097TextureFormatColorMask) >> 8;
    std::uint32_t bytesPerPixel = 0U;
    bool swizzled = false;
    switch (colorFormat) {
        case kNv097TextureColorLuImageA8R8G8B8:
            bytesPerPixel = 4U;
            break;
        case kNv097TextureColorLuImageR5G6B5:
            bytesPerPixel = 2U;
            break;
        case kNv097TextureColorSzA8R8G8B8:
            bytesPerPixel = 4U;
            swizzled = true;
            break;
        case kNv097TextureColorSzR5G6B5:
            bytesPerPixel = 2U;
            swizzled = true;
            break;
        default:
            return false;  // unsupported texture format (DXT, paletted, YUV...): fall back to vertex colour
    }
    const std::uint32_t texWidth = textureWidth_;
    const std::uint32_t texHeight = textureHeight_;
    if (texWidth == 0U || texHeight == 0U || texWidth > kNv2aPgraphMaxTextureSize ||
        texHeight > kNv2aPgraphMaxTextureSize) {
        return false;
    }
    if (swizzled && (((texWidth & (texWidth - 1U)) != 0U) || ((texHeight & (texHeight - 1U)) != 0U))) {
        return false;  // Z-order swizzled textures require power-of-two dimensions
    }
    const std::uint64_t textureBytes =
        static_cast<std::uint64_t>(texWidth) * static_cast<std::uint64_t>(texHeight) * bytesPerPixel;
    const std::uint64_t base = static_cast<std::uint64_t>(textureOffset_);
    if (textureBytes > static_cast<std::uint64_t>(ramSize_) ||
        base + textureBytes < base || base + textureBytes > static_cast<std::uint64_t>(ramSize_) ||
        base + textureBytes > static_cast<std::uint64_t>(memory.size())) {
        return false;
    }

    auto fetchTexel = [&](std::uint32_t x, std::uint32_t y, std::uint32_t& pixel) -> bool {
        const std::uint32_t cx = std::min(x, texWidth - 1U);
        const std::uint32_t cy = std::min(y, texHeight - 1U);
        const std::uint32_t index =
            swizzled ? mortonIndex2D(cx, cy, texWidth, texHeight) : (cy * texWidth + cx);
        const std::uint32_t address =
            static_cast<std::uint32_t>(base + static_cast<std::uint64_t>(index) * bytesPerPixel);
        if (bytesPerPixel == 4U) {
            std::array<std::byte, 4> raw{};
            if (!memory.read(address, std::span<std::byte>(raw.data(), raw.size()))) {
                return false;
            }
            const std::uint32_t word =
                static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(raw[0])) |
                (static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(raw[1])) << 8) |
                (static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(raw[2])) << 16) |
                (static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(raw[3])) << 24);
            pixel = 0xFF000000U | (word & 0x00FFFFFFU);
            return true;
        }
        std::array<std::byte, 2> raw{};
        if (!memory.read(address, std::span<std::byte>(raw.data(), raw.size()))) {
            return false;
        }
        const std::uint32_t word16 = static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(raw[0])) |
                                     (static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(raw[1])) << 8);
        const std::uint32_t r5 = (word16 >> 11) & 0x1FU;
        const std::uint32_t g6 = (word16 >> 5) & 0x3FU;
        const std::uint32_t b5 = word16 & 0x1FU;
        const std::uint32_t r8 = (r5 << 3) | (r5 >> 2);
        const std::uint32_t g8 = (g6 << 2) | (g6 >> 4);
        const std::uint32_t b8 = (b5 << 3) | (b5 >> 2);
        pixel = 0xFF000000U | (r8 << 16) | (g8 << 8) | b8;
        return true;
    };

    if (!textureBilinear()) {
        const float cu = std::clamp(u, 0.0F, 0.999999F);
        const float cv = std::clamp(v, 0.0F, 0.999999F);
        const std::uint32_t tx = std::min<std::uint32_t>(static_cast<std::uint32_t>(cu * static_cast<float>(texWidth)), texWidth - 1U);
        const std::uint32_t ty = std::min<std::uint32_t>(static_cast<std::uint32_t>(cv * static_cast<float>(texHeight)), texHeight - 1U);
        return fetchTexel(tx, ty, outArgb);
    }

    // Bilinear: 4 clamped taps with 8-bit fixed-point weights.
    const float cu = std::clamp(u, 0.0F, 0.999999F);
    const float cv = std::clamp(v, 0.0F, 0.999999F);
    const float fx = cu * static_cast<float>(texWidth) - 0.5F;
    const float fy = cv * static_cast<float>(texHeight) - 0.5F;
    const int x0 = static_cast<int>(std::floor(fx));
    const int y0 = static_cast<int>(std::floor(fy));
    const float fracX = fx - static_cast<float>(x0);
    const float fracY = fy - static_cast<float>(y0);
    const std::uint32_t w00 = static_cast<std::uint32_t>((1.0F - fracX) * (1.0F - fracY) * 256.0F + 0.5F);
    const std::uint32_t w10 = static_cast<std::uint32_t>(fracX * (1.0F - fracY) * 256.0F + 0.5F);
    const std::uint32_t w01 = static_cast<std::uint32_t>((1.0F - fracX) * fracY * 256.0F + 0.5F);
    const std::uint32_t w11 = static_cast<std::uint32_t>(fracX * fracY * 256.0F + 0.5F);
    auto clampCoord = [](int value, int maxIndex) -> std::uint32_t {
        if (value < 0) {
            return 0U;
        }
        if (value > maxIndex) {
            return static_cast<std::uint32_t>(maxIndex);
        }
        return static_cast<std::uint32_t>(value);
    };
    const std::uint32_t tx0 = clampCoord(x0, static_cast<int>(texWidth) - 1);
    const std::uint32_t tx1 = clampCoord(x0 + 1, static_cast<int>(texWidth) - 1);
    const std::uint32_t ty0 = clampCoord(y0, static_cast<int>(texHeight) - 1);
    const std::uint32_t ty1 = clampCoord(y0 + 1, static_cast<int>(texHeight) - 1);
    std::uint32_t t00 = 0U;
    std::uint32_t t10 = 0U;
    std::uint32_t t01 = 0U;
    std::uint32_t t11 = 0U;
    if (!fetchTexel(tx0, ty0, t00) || !fetchTexel(tx1, ty0, t10) ||
        !fetchTexel(tx0, ty1, t01) || !fetchTexel(tx1, ty1, t11)) {
        return false;
    }
    const std::uint32_t weightSum = w00 + w10 + w01 + w11;
    if (weightSum == 0U) {
        outArgb = t00;
        return true;
    }
    auto blendChannel = [&](int shift) -> std::uint32_t {
        const std::uint32_t c00 = (t00 >> shift) & 0xFFU;
        const std::uint32_t c10 = (t10 >> shift) & 0xFFU;
        const std::uint32_t c01 = (t01 >> shift) & 0xFFU;
        const std::uint32_t c11 = (t11 >> shift) & 0xFFU;
        const std::uint32_t sum = c00 * w00 + c10 * w10 + c01 * w01 + c11 * w11;
        return std::min<std::uint32_t>(255U, (sum + weightSum / 2U) / weightSum);
    };
    outArgb = 0xFF000000U | (blendChannel(16) << 16) | (blendChannel(8) << 8) | blendChannel(0);
    return true;
}


}  // namespace cairn
