#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "cairn/input.hpp"
#include "cairn/runtime.hpp"

namespace cairn {

inline constexpr int kFramebufferWidth = 640;
inline constexpr int kFramebufferHeight = 480;

// Software 640x480 32-bit framebuffer (0xAARRGGBB pixels, Android ARGB_8888
// order). Every drawing operation is clipped to the surface so guest or host
// coordinates can never write outside the buffer.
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

private:
    int width_ = kFramebufferWidth;
    int height_ = kFramebufferHeight;
    std::size_t stride_ = kFramebufferWidth;
    std::vector<std::uint32_t> pixels_;
};

// Live values needed to draw the phase-3 diagnostic frame without depending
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
};

// Renders the light 640x480 status screen: engine state (running/exit reason,
// steps, EIP/EAX) plus a schematic Xbox controller that highlights pressed
// buttons, trigger levels, and left-stick position in real time. When the real
// emulated framebuffer becomes available it can replace the contents of the
// same Framebuffer object and be blitted the same way.
void renderStatusFrame(Framebuffer& framebuffer,
                       const StatusFrameInfo& info,
                       const XboxGamepadState& gamepad);

// Convenience overload that fills StatusFrameInfo from a RuntimeResult.
void renderStatusFrame(Framebuffer& framebuffer,
                       const RunResult& result,
                       const XboxGamepadState& gamepad,
                       std::uint64_t frameIndex,
                       bool running = false);

}  // namespace cairn
