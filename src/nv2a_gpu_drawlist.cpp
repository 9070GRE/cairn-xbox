// Phase 17 — GLES 3.0 GPU 3D draw-call offload: drawlist recording and
// serialisation for Nv2aPgraph.
//
// The drawlist is a small, frame-scoped vector of CLEAR and TRIANGLE commands
// plus optional texture-0 snapshots. Recording only happens while
// gpuDrawCapture_ is true, so the default CPU reference path is untouched.
#include "cairn/nv2a_pgraph.hpp"

#include "cairn/guest_memory.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace cairn {

namespace {

inline void putU16(std::byte* out, std::uint16_t value) noexcept {
    out[0] = static_cast<std::byte>(value & 0xFFU);
    out[1] = static_cast<std::byte>((value >> 8) & 0xFFU);
}

inline void putU32(std::byte* out, std::uint32_t value) noexcept {
    out[0] = static_cast<std::byte>(value & 0xFFU);
    out[1] = static_cast<std::byte>((value >> 8) & 0xFFU);
    out[2] = static_cast<std::byte>((value >> 16) & 0xFFU);
    out[3] = static_cast<std::byte>((value >> 24) & 0xFFU);
}

inline void putF32(std::byte* out, float value) noexcept {
    std::uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    putU32(out, bits);
}

inline void putVertex(std::byte* out, const PgraphGpuVertex& v) noexcept {
    putF32(out + 0, v.x);
    putF32(out + 4, v.y);
    putF32(out + 8, v.z);
    putF32(out + 12, v.r);
    putF32(out + 16, v.g);
    putF32(out + 20, v.b);
    putF32(out + 24, v.a);
    putF32(out + 28, v.u);
    putF32(out + 32, v.v);
}

// Phase 20: shared serialisation for both the staging list and the ready
// (completed) frame.
std::size_t serializedSizeFor(const std::vector<PgraphDrawCommand>& commands,
                              const std::vector<PgraphGpuTexture>& textures) noexcept {
    std::size_t total = 20U;  // header
    for (const PgraphGpuTexture& texture : textures) {
        total += 8U + texture.rgba.size();
    }
    for (const PgraphDrawCommand& command : commands) {
        total += command.type == PgraphDrawCommand::Type::Clear ? 20U : 124U;
    }
    return total;
}

std::size_t serializeFor(const std::vector<PgraphDrawCommand>& commands,
                         const std::vector<PgraphGpuTexture>& textures,
                         std::byte* out, std::size_t capacity) noexcept {
    if (out == nullptr) {
        return 0U;
    }
    const std::size_t needed = serializedSizeFor(commands, textures);
    if (capacity < needed) {
        return 0U;
    }
    std::byte* cursor = out;
    putU32(cursor, kNv2aGpuDrawMagic);
    putU32(cursor + 4, kNv2aGpuDrawVersion);
    putU32(cursor + 8, static_cast<std::uint32_t>(commands.size()));
    putU32(cursor + 12, static_cast<std::uint32_t>(textures.size()));
    putU32(cursor + 16, 0U);  // flags (reserved)
    cursor += 20;
    for (const PgraphGpuTexture& texture : textures) {
        putU16(cursor, texture.width);
        putU16(cursor + 2, texture.height);
        cursor[4] = std::byte{0};  // RGBA8888
        cursor[5] = std::byte{0};
        cursor[6] = std::byte{0};
        cursor[7] = std::byte{0};
        cursor += 8;
        if (!texture.rgba.empty()) {
            std::memcpy(cursor, texture.rgba.data(), texture.rgba.size());
            cursor += texture.rgba.size();
        }
    }
    for (const PgraphDrawCommand& command : commands) {
        if (command.type == PgraphDrawCommand::Type::Clear) {
            cursor[0] = std::byte{1};
            cursor[1] = static_cast<std::byte>(command.clearFlags);
            cursor[2] = static_cast<std::byte>(command.channelMask);
            cursor[3] = std::byte{0};
            putU16(cursor + 4, command.x0);
            putU16(cursor + 6, command.y0);
            putU16(cursor + 8, command.x1);
            putU16(cursor + 10, command.y1);
            putU32(cursor + 12, command.color);
            putF32(cursor + 16, command.depth);
            cursor += 20;
        } else {
            cursor[0] = std::byte{2};
            const bool hasTexture = command.textureIndex != 0xFFFFU;
            const std::uint8_t flags = static_cast<std::uint8_t>(
                (command.depthTest ? 1U : 0U) | (command.depthMask ? 2U : 0U) |
                (command.textureBilinear ? 4U : 0U) | (hasTexture ? 8U : 0U) |
                (hasTexture && command.textureReplace != 0U ? 16U : 0U) |  // bit4: replace
                (command.blendEnable != 0U ? 32U : 0U));                    // bit5: blend (Phase 20)
            cursor[1] = static_cast<std::byte>(flags);
            cursor[2] = static_cast<std::byte>(command.colorMask);
            cursor[3] = static_cast<std::byte>(command.depthFunc);
            putU16(cursor + 4, command.clipX0);
            putU16(cursor + 6, command.clipY0);
            putU16(cursor + 8, command.clipX1);
            putU16(cursor + 10, command.clipY1);
            putU16(cursor + 12, command.textureIndex);
            // Phase 20: blend factor codes in the previously reserved u16:
            // low nibble = source factor, high nibble = destination factor.
            const std::uint16_t blendFactors = command.blendEnable != 0U
                ? static_cast<std::uint16_t>(
                      (static_cast<std::uint16_t>(command.blendSrcFactor) & 0x0FU) |
                      ((static_cast<std::uint16_t>(command.blendDstFactor) & 0x0FU) << 4))
                : static_cast<std::uint16_t>(0U);
            putU16(cursor + 14, blendFactors);
            putVertex(cursor + 16, command.v[0]);
            putVertex(cursor + 52, command.v[1]);
            putVertex(cursor + 88, command.v[2]);
            cursor += 124;
        }
    }
    return static_cast<std::size_t>(cursor - out);
}

}  // namespace

void Nv2aPgraph::setGpuDrawCapture(bool enabled) noexcept {
    gpuDrawCapture_ = enabled;
    if (!enabled) {
        gpuDrawOffload_ = false;
        gpuFlipGating_ = false;
        gpuSkipStagingUntilFlip_ = false;
    }
}

void Nv2aPgraph::setGpuDrawOffload(bool enabled) noexcept {
    if (enabled) {
        clearGpuDrawList();
        gpuDrawCapture_ = true;
        gpuDrawOffload_ = true;
    } else {
        gpuDrawCapture_ = false;
        gpuDrawOffload_ = false;
        gpuFlipGating_ = false;
        gpuSkipStagingUntilFlip_ = false;
        clearGpuDrawList();
    }
    failReason_ = GpuDrawFailReason::None;
    if (activeMemory_ != nullptr) {
        activeMemory_->clearReadWatch();
    }
    clearGpuReadbackFlag();
}

void Nv2aPgraph::resetGpuStaging() noexcept {
    gpuDrawList_.clear();
    gpuDrawTextures_.clear();
    gpuDrawTextureBytes_ = 0;
    gpuFrameActive_ = false;
    drawListFailed_ = false;
    drawListOverflow_ = false;
    failReason_ = GpuDrawFailReason::None;
}

void Nv2aPgraph::clearGpuReadyFrame() noexcept {
    gpuReadyList_.clear();
    gpuReadyTextures_.clear();
    gpuFrameReady_ = false;
}

void Nv2aPgraph::clearGpuDrawList() noexcept {
    resetGpuStaging();
    clearGpuReadyFrame();
}

void Nv2aPgraph::resetGpuFrameGating() noexcept {
    clearGpuDrawList();
    gpuFlipGating_ = false;
    gpuSkipStagingUntilFlip_ = false;
    gpuCompletedFrames_ = 0;
    gpuFrameBoundaries_ = 0;
    gpuOverwrittenReadyFrames_ = 0;
    gpuDroppedPartialFrames_ = 0;
}

void Nv2aPgraph::commitGpuFrame() noexcept {
    // Only a frame captured while the offload is armed, with at least one
    // command and no failed command, becomes a completed frame. An un-pulled
    // older ready frame is replaced: the newest complete frame wins (a
    // dropped stale frame is still a complete frame, never a partial one).
    if (!gpuDrawOffload_ || drawListFailed_ || !gpuFrameActive_ || gpuDrawList_.empty() ||
        gpuSkipStagingUntilFlip_) {
        return;
    }
    if (gpuFrameReady_) {
        ++gpuOverwrittenReadyFrames_;
    }
    gpuReadyList_.swap(gpuDrawList_);
    gpuDrawList_.clear();
    gpuReadyTextures_.swap(gpuDrawTextures_);
    gpuDrawTextures_.clear();
    gpuDrawTextureBytes_ = 0;
    gpuFrameReady_ = true;
    gpuFrameActive_ = false;
    ++gpuCompletedFrames_;
}

void Nv2aPgraph::notifyFrameBoundary() noexcept {
    // Phase 20 completed-frame gate: a scanout flip (PCRTC_START write),
    // PGRAPH flip method or explicit CairnFramePresent marks the end of a
    // guest frame. Only a flip-armed drawlist offload is gated; capture-only
    // reference recording keeps accumulating in the staging list as before.
    if (!gpuDrawOffload_) {
        return;
    }
    ++gpuFrameBoundaries_;
    if (gpuSkipStagingUntilFlip_) {
        // Overflow recovery: the staging list holds the tail of a dropped
        // frame — discard it and resume normal capture with the next frame.
        // The last completed frame stays on screen.
        resetGpuStaging();
        gpuSkipStagingUntilFlip_ = false;
        gpuFlipGating_ = true;
        ++gpuDroppedPartialFrames_;
        return;
    }
    if (!gpuFrameActive_ || gpuDrawList_.empty()) {
        // Idle flip (mode set at boot, or a frame with no 3D commands):
        // nothing new to present, keep the previous completed frame.
        return;
    }
    commitGpuFrame();
    if (gpuFrameReady_) {
        gpuFlipGating_ = true;
    }
}

void Nv2aPgraph::notifyWaitForIdle() noexcept {
    if (!gpuDrawOffload_ || gpuFlipGating_) {
        return;
    }
    if (gpuSkipStagingUntilFlip_) {
        // Non-flipping guest after an overflow recovery: the frame end
        // discards the dropped frame's tail; the next frame commits normally.
        resetGpuStaging();
        gpuSkipStagingUntilFlip_ = false;
        ++gpuDroppedPartialFrames_;
        return;
    }
    if (!gpuFrameActive_ || gpuDrawList_.empty()) {
        return;
    }
    commitGpuFrame();
}

void Nv2aPgraph::rearmGpuDrawOffloadAfterOverflow() noexcept {
    resetGpuStaging();
    gpuDrawCapture_ = true;
    gpuDrawOffload_ = true;
    gpuSkipStagingUntilFlip_ = true;
    if (activeMemory_ != nullptr) {
        activeMemory_->clearReadWatch();
    }
    clearGpuReadbackFlag();
}

void Nv2aPgraph::failGpuDrawList(GpuDrawFailReason reason) noexcept {
    if (failReason_ == GpuDrawFailReason::None) {
        failReason_ = reason;  // the first failure explains the frame
    }
    drawListFailed_ = true;
    gpuFrameActive_ = true;
    // Stop skipping CPU work: the remaining commands of this frame are
    // rasterised on the CPU, and the caller falls back on the next frame.
    gpuDrawOffload_ = false;
}

void Nv2aPgraph::armGpuReadWatch() noexcept {
    if (gpuWatchSuppressed_ || activeMemory_ == nullptr || !guestSurfaceEnabled()) {
        return;
    }
    const std::uint32_t base = guestColorSurfaceOffset();
    const std::uint64_t end64 = static_cast<std::uint64_t>(base) +
                                static_cast<std::uint64_t>(kNv2aPgraphHeight) * colorPitch_;
    if (end64 <= base || end64 > 0xFFFFFFFFULL) {
        return;
    }
    activeMemory_->watchReads(base, static_cast<std::uint32_t>(end64), &gpuReadbackFlag_);
}

void Nv2aPgraph::recordGpuClearCommand(std::uint32_t mask, std::uint32_t xmin, std::uint32_t xmax,
                                       std::uint32_t ymin, std::uint32_t ymax, bool clearColor,
                                       bool clearDepth) noexcept {
    if (!gpuDrawCapture_ || drawListFailed_) {
        return;
    }
    gpuFrameActive_ = true;
    if (!clearColor && !clearDepth) {
        return;  // no colour or depth bits: nothing to draw
    }
    if (xmax < xmin || ymax < ymin) {
        return;
    }
    if (gpuDrawList_.size() >= kNv2aGpuDrawMaxCommands) {
        drawListOverflow_ = true;
        failGpuDrawList(GpuDrawFailReason::Overflow);
        return;
    }
    PgraphDrawCommand command;
    command.type = PgraphDrawCommand::Type::Clear;
    command.x0 = static_cast<std::uint16_t>(std::min<std::uint32_t>(xmin, kNv2aPgraphWidth - 1U));
    command.y0 = static_cast<std::uint16_t>(std::min<std::uint32_t>(ymin, kNv2aPgraphHeight - 1U));
    command.x1 = static_cast<std::uint16_t>(std::min<std::uint32_t>(xmax, kNv2aPgraphWidth - 1U));
    command.y1 = static_cast<std::uint16_t>(std::min<std::uint32_t>(ymax, kNv2aPgraphHeight - 1U));
    command.color = 0xFF000000U | (colorClearValue_ & 0x00FFFFFFU);
    command.depth = depthClearValue();
    command.clearFlags = static_cast<std::uint8_t>((clearColor ? 1U : 0U) | (clearDepth ? 2U : 0U));
    command.channelMask = 0U;
    if ((mask & kNv097ClearSurfaceR) != 0U) {
        command.channelMask |= 1U;
    }
    if ((mask & kNv097ClearSurfaceG) != 0U) {
        command.channelMask |= 2U;
    }
    if ((mask & kNv097ClearSurfaceB) != 0U) {
        command.channelMask |= 4U;
    }
    // Like the CPU clear(), any colour clear forces an opaque alpha channel.
    if (clearColor) {
        command.channelMask |= 8U;
    }
    gpuDrawList_.push_back(command);
    if (gpuDrawOffload_ && clearColor && guestSurfaceEnabled()) {
        guestSurfaceActive_ = true;
        armGpuReadWatch();
    }
}

std::uint16_t Nv2aPgraph::snapshotGpuTexture(const GuestMemory& memory) noexcept {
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
            return 0xFFFFU;
    }
    const std::uint32_t texWidth = textureWidth_;
    const std::uint32_t texHeight = textureHeight_;
    if (texWidth == 0U || texHeight == 0U || texWidth > kNv2aGpuDrawMaxTextureDimension ||
        texHeight > kNv2aGpuDrawMaxTextureDimension) {
        return 0xFFFFU;
    }
    if (swizzled && (((texWidth & (texWidth - 1U)) != 0U) || ((texHeight & (texHeight - 1U)) != 0U))) {
        return 0xFFFFU;
    }
    const std::uint64_t texels = static_cast<std::uint64_t>(texWidth) * texHeight;
    const std::uint64_t rgbaBytes = texels * 4ULL;
    const std::uint64_t sourceBytes = texels * bytesPerPixel;
    const std::uint64_t base = static_cast<std::uint64_t>(textureOffset_);
    if (sourceBytes > static_cast<std::uint64_t>(memory.size()) || base + sourceBytes < base ||
        base + sourceBytes > static_cast<std::uint64_t>(memory.size())) {
        return 0xFFFFU;
    }
    // Deduplicate identical texture state within the frame.
    for (std::size_t i = 0; i < gpuDrawTextures_.size(); ++i) {
        const PgraphGpuTexture& existing = gpuDrawTextures_[i];
        if (existing.sourceOffset == textureOffset_ && existing.sourceFormat == textureFormat_ &&
            existing.width == texWidth && existing.height == texHeight &&
            existing.bilinear == (textureBilinear() ? 1U : 0U)) {
            return static_cast<std::uint16_t>(i);
        }
    }
    if (gpuDrawTextures_.size() >= kNv2aGpuDrawMaxTextures ||
        gpuDrawTextureBytes_ + rgbaBytes > kNv2aGpuDrawMaxTextureBytes) {
        return 0xFFFFU;
    }
    PgraphGpuTexture snapshot;
    snapshot.width = static_cast<std::uint16_t>(texWidth);
    snapshot.height = static_cast<std::uint16_t>(texHeight);
    snapshot.sourceOffset = textureOffset_;
    snapshot.sourceFormat = textureFormat_;
    snapshot.bilinear = textureBilinear() ? 1U : 0U;
    snapshot.rgba.resize(static_cast<std::size_t>(rgbaBytes));
    const std::uint8_t* texelsRaw = nullptr;
    const std::byte* pointer = memory.ramReadPointer(static_cast<std::uint32_t>(base),
                                                    static_cast<std::size_t>(sourceBytes));
    texelsRaw = reinterpret_cast<const std::uint8_t*>(pointer);
    for (std::uint32_t y = 0; y < texHeight; ++y) {
        for (std::uint32_t x = 0; x < texWidth; ++x) {
            const std::uint32_t index =
                swizzled ? mortonIndex2D(x, y, texWidth, texHeight) : (y * texWidth + x);
            std::uint8_t r = 0, g = 0, b = 0, a = 255;
            if (texelsRaw != nullptr) {
                const std::uint8_t* source = texelsRaw + static_cast<std::size_t>(index) * bytesPerPixel;
                if (bytesPerPixel == 4U) {
                    // Little-endian ARGB word: B, G, R, A in memory.
                    b = source[0];
                    g = source[1];
                    r = source[2];
                    a = 255;  // CPU fetchTexel forces opaque alpha
                } else {
                    const std::uint32_t word16 =
                        static_cast<std::uint32_t>(source[0]) | (static_cast<std::uint32_t>(source[1]) << 8);
                    const std::uint32_t r5 = (word16 >> 11) & 0x1FU;
                    const std::uint32_t g6 = (word16 >> 5) & 0x3FU;
                    const std::uint32_t b5 = word16 & 0x1FU;
                    r = static_cast<std::uint8_t>((r5 << 3) | (r5 >> 2));
                    g = static_cast<std::uint8_t>((g6 << 2) | (g6 >> 4));
                    b = static_cast<std::uint8_t>((b5 << 3) | (b5 >> 2));
                    a = 255;
                }
            } else {
                std::array<std::byte, 4> raw{};
                const std::uint32_t address =
                    static_cast<std::uint32_t>(base + static_cast<std::uint64_t>(index) * bytesPerPixel);
                if (!memory.read(address, std::span<std::byte>(raw.data(), bytesPerPixel))) {
                    return 0xFFFFU;
                }
                if (bytesPerPixel == 4U) {
                    b = std::to_integer<std::uint8_t>(raw[0]);
                    g = std::to_integer<std::uint8_t>(raw[1]);
                    r = std::to_integer<std::uint8_t>(raw[2]);
                    a = 255;
                } else {
                    const std::uint32_t word16 = static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(raw[0])) |
                                                 (static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(raw[1])) << 8);
                    const std::uint32_t r5 = (word16 >> 11) & 0x1FU;
                    const std::uint32_t g6 = (word16 >> 5) & 0x3FU;
                    const std::uint32_t b5 = word16 & 0x1FU;
                    r = static_cast<std::uint8_t>((r5 << 3) | (r5 >> 2));
                    g = static_cast<std::uint8_t>((g6 << 2) | (g6 >> 4));
                    b = static_cast<std::uint8_t>((b5 << 3) | (b5 >> 2));
                    a = 255;
                }
            }
            std::uint8_t* destination = snapshot.rgba.data() +
                                        (static_cast<std::size_t>(y) * texWidth + x) * 4U;
            destination[0] = r;
            destination[1] = g;
            destination[2] = b;
            destination[3] = a;
        }
    }
    gpuDrawTextureBytes_ += static_cast<std::uint32_t>(rgbaBytes);
    gpuDrawTextures_.push_back(std::move(snapshot));
    return static_cast<std::uint16_t>(gpuDrawTextures_.size() - 1U);
}

Nv2aPgraph::GpuRecordResult Nv2aPgraph::recordGpuTriangle(const PgraphVertex& a,
                                                          const PgraphVertex& b,
                                                          const PgraphVertex& c,
                                                          const GuestMemory* memory) {
    if (!gpuDrawCapture_ || drawListFailed_) {
        return GpuRecordResult::Unsupported;
    }
    gpuFrameActive_ = true;
    // Same degenerate / backface culling test as the CPU rasterisers: culled
    // triangles record nothing and never reach the GPU.
    const double ax = static_cast<double>(a.x);
    const double ay = static_cast<double>(a.y);
    const double bx = static_cast<double>(b.x);
    const double by = static_cast<double>(b.y);
    const double cx = static_cast<double>(c.x);
    const double cy = static_cast<double>(c.y);
    const double area = (bx - ax) * (cy - ay) - (by - ay) * (cx - ax);
    if (std::fabs(area) < 1e-9) {
        return GpuRecordResult::Skipped;
    }
    if (cullFaceEnable_) {
        const bool ccw = area < 0.0;
        const bool frontIsCw = frontFace_ == 0x0900U;
        const bool frontFacing = (ccw != frontIsCw);
        const std::uint32_t mode = cullFace_ & 0x0FFFU;
        const bool cullFront = (mode == 0x404U) || (mode == 0x408U);
        const bool cullBack = (mode == 0x405U) || (mode == 0x408U);
        if ((!frontFacing && cullBack) || (frontFacing && cullFront)) {
            return GpuRecordResult::Skipped;
        }
    }
    const bool combinerEnabled = registerCombinerEnabled();
    const PgraphCombinerFastPath fastPath =
        combinerEnabled ? registerCombinerFastPath() : PgraphCombinerFastPath::None;
    if (combinerEnabled && fastPath == PgraphCombinerFastPath::None) {
        // Full register-combiner chains are not compiled into a GPU shader:
        // fall back to the CPU rasteriser.
        failGpuDrawList(GpuDrawFailReason::Combiner);
        return GpuRecordResult::Unsupported;
    }
    // Phase 20: alpha blending on the GPU uses the vertex diffuse alpha
    // (vColor.a) as the fragment alpha. That is exact only when both factors
    // are modelled and, with a register combiner, the combiner's alpha output
    // is the vertex diffuse alpha (the CPU reference path blends with the
    // real combiner alpha). Anything else falls back to the CPU rasteriser.
    const bool blend = blendEnable_;
    if (blend && (!blendSupported() ||
                  (combinerEnabled && !registerCombinerAlphaIsVertexAlpha()))) {
        failGpuDrawList(GpuDrawFailReason::Blend);
        return GpuRecordResult::Unsupported;
    }
    // Texture sampling per path:
    //   legacy (no combiner)            -> texture 0 multiplies the diffuse colour;
    //   DiffusePassthrough combiner     -> no texture sampled (matches
    //                                      rasterizeCombinedTriangle);
    //   TextureModulate / TextureReplace -> texture 0 is sampled (t0); the CPU
    //                                      combiner reads t0 = (0,0,0,1) -> black
    //                                      or does not sample when texture stage 0
    //                                      is NONE / disabled / fails, so those
    //                                      cases stay on the CPU path.
    bool useTexture = !combinerEnabled && textureEnabled_ && memory != nullptr;
    bool textureReplace = false;
    if (fastPath == PgraphCombinerFastPath::TextureModulate ||
        fastPath == PgraphCombinerFastPath::TextureReplace) {
        if ((shaderStageProgram_ & 0x1FU) == 0U || !textureEnabled_ || memory == nullptr) {
            failGpuDrawList(GpuDrawFailReason::Texture);
            return GpuRecordResult::Unsupported;
        }
        useTexture = true;
        textureReplace = fastPath == PgraphCombinerFastPath::TextureReplace;
    }
    std::uint16_t textureIndex = 0xFFFFU;
    std::uint8_t bilinear = 0;
    if (useTexture) {
        textureIndex = snapshotGpuTexture(*memory);
        if (textureIndex == 0xFFFFU) {
            failGpuDrawList(GpuDrawFailReason::Texture);
            return GpuRecordResult::Unsupported;
        }
        bilinear = textureBilinear() ? 1U : 0U;
    }
    if (gpuDrawList_.size() >= kNv2aGpuDrawMaxCommands) {
        drawListOverflow_ = true;
        failGpuDrawList(GpuDrawFailReason::Overflow);
        return GpuRecordResult::Unsupported;
    }
    PgraphDrawCommand command;
    command.type = PgraphDrawCommand::Type::Triangle;
    auto fillVertex = [](PgraphGpuVertex& dst, const PgraphVertex& src) {
        dst.x = src.x;
        dst.y = src.y;
        dst.z = src.z;
        dst.r = src.r;
        dst.g = src.g;
        dst.b = src.b;
        dst.a = src.a;
        dst.u = src.u;
        dst.v = src.v;
    };
    fillVertex(command.v[0], a);
    fillVertex(command.v[1], b);
    fillVertex(command.v[2], c);
    command.clipX0 = static_cast<std::uint16_t>(clipX0_);
    command.clipY0 = static_cast<std::uint16_t>(clipY0_);
    command.clipX1 = static_cast<std::uint16_t>(clipX1_);
    command.clipY1 = static_cast<std::uint16_t>(clipY1_);
    command.depthTest = depthTestEnable_ ? 1U : 0U;
    command.depthFunc = static_cast<std::uint8_t>(static_cast<std::uint32_t>(depthFunc_) - 0x200U);
    command.depthMask = depthMask_ ? 1U : 0U;
    command.colorMask = 0U;
    if ((colorMask_ & kNv097ColorMaskRed) != 0U) {
        command.colorMask |= 1U;
    }
    if ((colorMask_ & kNv097ColorMaskGreen) != 0U) {
        command.colorMask |= 2U;
    }
    if ((colorMask_ & kNv097ColorMaskBlue) != 0U) {
        command.colorMask |= 4U;
    }
    command.textureIndex = textureIndex;
    command.textureBilinear = bilinear;
    command.textureReplace = textureReplace ? 1U : 0U;
    command.blendEnable = blend ? 1U : 0U;
    command.blendSrcFactor = blend ? blendSrcFactor() : PgraphBlendFactor::One;
    command.blendDstFactor = blend ? blendDstFactor() : PgraphBlendFactor::Zero;
    gpuDrawList_.push_back(command);
    if (gpuDrawOffload_) {
        ++stats_.triangles;  // CPU rasteriser is skipped for this triangle
    }
    if (gpuDrawOffload_ && guestSurfaceEnabled()) {
        guestSurfaceActive_ = true;
        armGpuReadWatch();
    }
    return GpuRecordResult::Recorded;
}

std::size_t Nv2aPgraph::gpuDrawListSerializedSize() const noexcept {
    return serializedSizeFor(gpuDrawList_, gpuDrawTextures_);
}

std::size_t Nv2aPgraph::serializeGpuDrawList(std::byte* out, std::size_t capacity) const noexcept {
    return serializeFor(gpuDrawList_, gpuDrawTextures_, out, capacity);
}

// --- Phase 20: ready (completed) frame --------------------------------------

std::size_t Nv2aPgraph::gpuReadyFrameSerializedSize() const noexcept {
    return gpuFrameReady_ ? serializedSizeFor(gpuReadyList_, gpuReadyTextures_) : 0U;
}

std::size_t Nv2aPgraph::serializeGpuReadyFrame(std::byte* out, std::size_t capacity) const noexcept {
    if (!gpuFrameReady_) {
        return 0U;
    }
    return serializeFor(gpuReadyList_, gpuReadyTextures_, out, capacity);
}

// --- Phase 18: drawlist batch plan -----------------------------------------

namespace {

constexpr std::uint32_t kFullWidth = kNv2aPgraphWidth;
constexpr std::uint32_t kFullHeight = kNv2aPgraphHeight;

bool isFullSurfaceRect(const PgraphDrawCommand& c) noexcept {
    return c.x0 == 0U && c.y0 == 0U && c.x1 >= kFullWidth - 1U && c.y1 >= kFullHeight - 1U;
}

bool sameClearState(const PgraphGpuBatch& batch, const PgraphDrawCommand& c) noexcept {
    if (batch.clearFlags != c.clearFlags || batch.channelMask != c.channelMask ||
        batch.clearColor != c.color) {
        return false;
    }
    // Bit-exact depth comparison: the clear depth is a quantised 0..1 value.
    std::uint32_t a = 0;
    std::uint32_t b = 0;
    std::memcpy(&a, &batch.clearDepth, sizeof(a));
    std::memcpy(&b, &c.depth, sizeof(b));
    return a == b;
}

bool sameTriangleState(const PgraphGpuBatch& batch, const PgraphDrawCommand& c) noexcept {
    return batch.clipX0 == c.clipX0 && batch.clipY0 == c.clipY0 && batch.clipX1 == c.clipX1 &&
           batch.clipY1 == c.clipY1 && batch.depthTest == c.depthTest &&
           batch.depthFunc == c.depthFunc && batch.depthMask == c.depthMask &&
           batch.colorMask == c.colorMask && batch.textureIndex == c.textureIndex &&
           batch.textureBilinear == c.textureBilinear && batch.textureReplace == c.textureReplace &&
           batch.blendEnable == c.blendEnable &&
           batch.blendSrcFactor == static_cast<std::uint8_t>(c.blendSrcFactor) &&
           batch.blendDstFactor == static_cast<std::uint8_t>(c.blendDstFactor);
}

}  // namespace

std::vector<PgraphGpuBatch> planGpuDrawBatches(const std::vector<PgraphDrawCommand>& commands) {
    std::vector<PgraphGpuBatch> batches;
    batches.reserve(commands.size());
    for (std::uint32_t index = 0; index < commands.size(); ++index) {
        const PgraphDrawCommand& command = commands[index];
        if (command.type == PgraphDrawCommand::Type::Clear) {
            const bool clearColor = (command.clearFlags & 1U) != 0U;
            const bool clearDepth = (command.clearFlags & 2U) != 0U;
            if ((!clearColor && !clearDepth) || command.x1 < command.x0 || command.y1 < command.y0) {
                continue;  // no-op clear: skipped, does not break a run
            }
            // A full-surface clear whose colour result is the whole opaque
            // colour (or depth only) is exactly one fast glClear.
            if (isFullSurfaceRect(command) && (!clearColor || (command.channelMask & 7U) == 7U)) {
                PgraphGpuBatch batch;
                batch.kind = PgraphGpuBatchKind::FullClear;
                batch.firstCommand = index;
                batch.commandCount = 1U;
                batch.clearFlags = command.clearFlags;
                batch.channelMask = command.channelMask;
                batch.clearColor = command.color;
                batch.clearDepth = command.depth;
                batches.push_back(batch);
                continue;
            }
            if (!batches.empty() && batches.back().kind == PgraphGpuBatchKind::ClearQuads &&
                sameClearState(batches.back(), command)) {
                ++batches.back().commandCount;
                continue;
            }
            PgraphGpuBatch batch;
            batch.kind = PgraphGpuBatchKind::ClearQuads;
            batch.firstCommand = index;
            batch.commandCount = 1U;
            batch.clearFlags = command.clearFlags;
            batch.channelMask = command.channelMask;
            batch.clearColor = command.color;
            batch.clearDepth = command.depth;
            batches.push_back(batch);
        } else if (command.type == PgraphDrawCommand::Type::Triangle) {
            if (command.clipX1 <= command.clipX0 || command.clipY1 <= command.clipY0) {
                continue;  // empty scissor: no pixels, does not break a run
            }
            if (!batches.empty() && batches.back().kind == PgraphGpuBatchKind::Triangles &&
                sameTriangleState(batches.back(), command)) {
                ++batches.back().commandCount;
                continue;
            }
            PgraphGpuBatch batch;
            batch.kind = PgraphGpuBatchKind::Triangles;
            batch.firstCommand = index;
            batch.commandCount = 1U;
            batch.clipX0 = command.clipX0;
            batch.clipY0 = command.clipY0;
            batch.clipX1 = command.clipX1;
            batch.clipY1 = command.clipY1;
            batch.depthTest = command.depthTest;
            batch.depthFunc = command.depthFunc;
            batch.depthMask = command.depthMask;
            batch.colorMask = command.colorMask;
            batch.textureIndex = command.textureIndex;
            batch.textureBilinear = command.textureBilinear;
            batch.textureReplace =
                (command.textureIndex != 0xFFFFU) ? command.textureReplace : 0U;
            // Phase 20: blend state is part of the triangle batch key so a
            // batch only merges triangles that the GPU executes identically.
            batch.blendEnable = command.blendEnable;
            batch.blendSrcFactor = static_cast<std::uint8_t>(command.blendSrcFactor);
            batch.blendDstFactor = static_cast<std::uint8_t>(command.blendDstFactor);
            batches.push_back(batch);
        }
        // Unknown command types are ignored here; the GPU renderer rejects
        // the stream when it encounters one.
    }
    return batches;
}

}  // namespace cairn
