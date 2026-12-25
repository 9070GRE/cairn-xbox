#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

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

    // Presents the current 3D surface into a host Framebuffer through
    // Framebuffer::presentGuestBuffer() (guestActive becomes true, so the
    // existing VideoSettings filter/scale/interpolation path applies).
    bool presentToFramebuffer(Framebuffer& framebuffer);

    [[nodiscard]] const PgraphStats& stats() const noexcept { return stats_; }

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

    void beginEnd(std::uint32_t op);
    void finishInlineVertex(const GuestMemory* memory);
    void appendVertex(const PgraphVertex& vertex, const GuestMemory* memory);
    [[nodiscard]] PgraphVertex currentInlineVertex() const noexcept;

    [[nodiscard]] bool sampleTexture(const GuestMemory& memory,
                                     float u,
                                     float v,
                                     std::uint32_t& outArgb) const;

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

    PgraphStats stats_;
};

}  // namespace cairn
