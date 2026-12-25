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

}  // namespace

Nv2aPgraph::Nv2aPgraph(std::size_t guestRamSize) noexcept : ramSize_(guestRamSize) {
    reset();
}

void Nv2aPgraph::reset() noexcept {
    color_.clear();
    depth_.clear();
    pendingVertices_.clear();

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
    switch (method) {
        case kNv097SetSurfaceFormat:
            surfaceFormat_ = parameter;
            return;
        case kNv097SetSurfacePitch:
            surfacePitch_ = parameter;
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
            return;
        case kNv097SetZStencilClearValue:
            zstencilClearValue_ = parameter;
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
        case kNv097NoOperation:
        case kNv097WaitForIdle:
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
    // Every other NV097 method is accepted and ignored (not implemented in phase 7).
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
    if (!(z == z)) {  // NaN
        return 0.0F;
    }
    if (z < 0.0F) {
        z = 0.0F;
    } else if (z > 1.0F) {
        z = 1.0F;
    }
    switch (zetaFormat()) {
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
    switch (depthFunc_) {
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
    if (xmax >= xmin && ymax >= ymin) {
        const std::uint32_t clearColorValue = 0xFF000000U | (colorClearValue_ & 0x00FFFFFFU);
        const float depthValue = depthClearValue();
        for (std::uint32_t y = ymin; y <= ymax; ++y) {
            const std::size_t row = static_cast<std::size_t>(y) * kNv2aPgraphWidth;
            for (std::uint32_t x = xmin; x <= xmax; ++x) {
                const std::size_t index = row + x;
                if (clearColor) {
                    std::uint32_t& dst = color_[index];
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
                if (clearDepth) {
                    depth_[index] = depthValue;
                }
            }
        }
    }
    hasFrame_ = true;
    dirty_ = true;
    ++stats_.clearCalls;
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
    const std::uint32_t color = 0xFF000000U | (argb & 0x00FFFFFFU);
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

void Nv2aPgraph::drawTriangle(const PgraphVertex& a,
                              const PgraphVertex& b,
                              const PgraphVertex& c,
                              const GuestMemory* memory) {
    ensureSurface();
    hasFrame_ = true;
    dirty_ = true;
    ++stats_.triangles;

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

    for (int y = minY; y <= maxY; ++y) {
        const double py = static_cast<double>(y) + 0.5;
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

            // Z is interpolated linearly in screen space (vertices supply NDC z).
            const double z = l0 * static_cast<double>(a.z) + l1 * static_cast<double>(b.z) +
                             l2 * static_cast<double>(c.z);
            double r = p0 * a.r + p1 * b.r + p2 * c.r;
            double g = p0 * a.g + p1 * b.g + p2 * c.g;
            double bl = p0 * a.b + p1 * b.b + p2 * c.b;
            double al = p0 * a.a + p1 * b.a + p2 * c.a;

            if (textureEnabled_ && memory != nullptr) {
                const float u = static_cast<float>(p0 * a.u + p1 * b.u + p2 * c.u);
                const float v = static_cast<float>(p0 * a.v + p1 * b.v + p2 * c.v);
                std::uint32_t texel = 0;
                if (sampleTexture(*memory, u, v, texel)) {
                    r *= byteToUnit((texel >> 16) & 0xFFU);
                    g *= byteToUnit((texel >> 8) & 0xFFU);
                    bl *= byteToUnit(texel & 0xFFU);
                    al *= byteToUnit((texel >> 24) & 0xFFU);
                }
            }

            const std::uint32_t argb = (static_cast<std::uint32_t>(floatToByte(static_cast<float>(al))) << 24) |
                                       (static_cast<std::uint32_t>(floatToByte(static_cast<float>(r))) << 16) |
                                       (static_cast<std::uint32_t>(floatToByte(static_cast<float>(g))) << 8) |
                                       static_cast<std::uint32_t>(floatToByte(static_cast<float>(bl)));
            writeShadedPixel(x, y, argb, static_cast<float>(z));
        }
    }
}

void Nv2aPgraph::drawLine(const PgraphVertex& a, const PgraphVertex& b, const GuestMemory* memory) {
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

bool Nv2aPgraph::sampleTexture(const GuestMemory& memory,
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
