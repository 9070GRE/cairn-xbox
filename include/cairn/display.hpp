#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "cairn/input.hpp"
#include "cairn/runtime.hpp"
#include "cairn/video_settings.hpp"

namespace cairn {

inline constexpr int kFramebufferWidth = 640;
inline constexpr int kFramebufferHeight = 480;

// Software 640x480 32-bit framebuffer (0xAARRGGBB pixels, Android ARGB_8888
// order). Every drawing operation is clipped to the surface so guest or host
// coordinates can never write outside the buffer.
//
// Phase 4 adds the guest-output path: presentGuestBuffer() copies a guest
// pixel buffer (any size) into the framebuffer and marks guest output active,
// blendWithPrevious() keeps one earlier frame for optional 50:50 frame
// interpolation, and copyScaledToFiltered() blits to the surface using the
// Nearest / Bilinear / Sharpen filter chain without per-frame allocation.
class Framebuffer {
public:
    explicit Framebuffer(int width = kFramebufferWidth,
                         int height = kFramebufferHeight);

    [[nodiscard]] int width() const { return width_; }
    [[nodiscard]] int height() const { return height_; }
    [[nodiscard]] std::size_t stridePixels() const { return stride_; }
    [[nodiscard]] std::size_t pitchBytes() const { return stride_ * sizeof(std::uint32_t); }
    [[nodiscard]] std::size_t pixelCount() const { return pixels_.size(); }

    [[nodiscard]] std::uint32_t* data() { return pixels_.data(); }
    [[nodiscard]] const std::uint32_t* data() const { return pixels_.data(); }

    void clear(std::uint32_t argb);
    void setPixel(int x, int y, std::uint32_t argb);
    [[nodiscard]] std::uint32_t getPixel(int x, int y) const;

    void fillRect(int x, int y, int w, int h, std::uint32_t argb);
    void drawRect(int x, int y, int w, int h, std::uint32_t argb);
    void drawLine(int x0, int y0, int x1, int y1, std::uint32_t argb);
    void drawCircle(int cx, int cy, int radius, std::uint32_t argb, bool filled = true);
    void drawText(int x, int y, const std::string& text, std::uint32_t argb, int scale = 1);

    // Nearest-neighbour blit into a caller-owned ARGB buffer of any size.
    // No allocation happens here, so the JNI layer can reuse one Java array.
    void copyScaledTo(std::uint32_t* dst, int dstWidth, int dstHeight) const;

    // Filtered blit into a caller-owned ARGB buffer. Nearest delegates to
    // copyScaledTo, Bilinear samples 4 neighbours with fixed-point weights,
    // and Sharpen runs the bilinear result through a 3x3 sharpen pass using a
    // preallocated internal scratch buffer (reused across frames).
    void copyScaledToFiltered(std::uint32_t* dst, int dstWidth, int dstHeight,
                              FilterMode filter) const;

    // Guest framebuffer output path.
    void setGuestActive(bool active) { guestActive_ = active; }
    [[nodiscard]] bool guestActive() const { return guestActive_; }
    // Copies a guest-supplied pixel buffer (w x h ARGB) into this framebuffer
    // with nearest scaling, marks guest output active, and (when frame
    // interpolation is enabled) blends it with the previous frame.
    void presentGuestBuffer(const std::uint32_t* pixels, std::uint32_t w, std::uint32_t h);

    // Lightweight frame interpolation: keeps one previous frame and blends
    // 50:50 with the current frame using carry-free integer bit operations.
    // Does nothing unless setFrameInterpolation(true) is enabled.
    void setFrameInterpolation(bool enabled);
    [[nodiscard]] bool frameInterpolation() const { return frameInterpolation_; }
    void blendWithPrevious();

private:
    int width_ = kFramebufferWidth;
    int height_ = kFramebufferHeight;
    std::size_t stride_ = kFramebufferWidth;
    std::vector<std::uint32_t> pixels_;
    bool guestActive_ = false;
    bool frameInterpolation_ = false;
    bool hasPrevious_ = false;
    std::vector<std::uint32_t> previousPixels_;
    mutable std::vector<std::uint32_t> sharpenScratch_;
};

// Live values needed to draw the phase-4 diagnostic frame without depending
// on a finished RuntimeResult.
struct StatusFrameInfo {
    bool running = false;
    std::uint64_t steps = 0;
    std::uint32_t eip = 0;
    std::uint32_t eax = 0;
    std::uint32_t kernelCalls = 0;
    std::string title;
    std::string exitReason;
    std::uint64_t frameIndex = 0;
    VideoSettings video;
};

// Renders the light 640x480 status screen: engine state (running/exit reason,
// steps, EIP/EAX) plus a schematic Xbox controller that highlights pressed
// buttons, trigger levels, and left-stick position in real time. The current
// VideoSettings summary (resolution preset, renderer, frame skip, frame
// interpolation, filter, aspect) is drawn in the header and footer. When the
// guest framebuffer is active it replaces the contents of the same Framebuffer
// object and is blitted the same way.
void renderStatusFrame(Framebuffer& framebuffer,
                       const StatusFrameInfo& info,
                       const XboxGamepadState& gamepad);

// Convenience overloads.
void renderStatusFrame(Framebuffer& framebuffer,
                       const StatusFrameInfo& info,
                       const XboxGamepadState& gamepad,
                       const VideoSettings& video);
void renderStatusFrame(Framebuffer& framebuffer,
                       const RunResult& result,
                       const XboxGamepadState& gamepad,
                       std::uint64_t frameIndex,
                       bool running = false);
void renderStatusFrame(Framebuffer& framebuffer,
                       const RunResult& result,
                       const XboxGamepadState& gamepad,
                       std::uint64_t frameIndex,
                       bool running,
                       const VideoSettings& video);

}  // namespace cairn
