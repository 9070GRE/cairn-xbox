#pragma once

#include <cstdint>
#include <string>

namespace cairn {

// Phase-4 video/quality settings shared by cairn_core, JNI, and the Android UI.
// The integers match the Java constants in PlayerActivity (scale preset,
// renderer backend, frame-skip mode, filter mode) so JNI can pass them as-is.

// Internal render scale: 0.5x (240p), 1x (480p), 1.5x (720p), 2.25x (1080p).
enum class ResolutionScale : int {
    Half = 0,
    Native = 1,
    Hd = 2,
    FullHd = 3,
};

// Renderer backend preference. Phase 16: selecting Gles3 enables the real
// OpenGL ES 3.0 GPU presenter on Android (GlesPresenter: texture upload,
// scaling, 4:3/16:9 aspect, Nearest/Bilinear/Sharpen filtering and optional
// frame interpolation in a GLSL ES 3.00 shader). Vulkan and Gles2Fallback keep
// the software SurfaceView/Canvas presenter, as does any device where EGL /
// GLES 3.0 initialisation fails. CPU emulation and the NV2A PGRAPH software
// rasteriser still run on the CPU in every mode.
enum class RendererBackend : int {
    Gles3 = 0,
    Vulkan = 1,
    Gles2Fallback = 2,
};

// Frame skipping: Off renders every frame; Auto skips only when the render
// loop misses its frame budget; One/Two skip 1 or 2 of every 3 render slots.
enum class FrameSkipMode : int {
    Off = 0,
    Auto = 1,
    One = 2,
    Two = 3,
};

// Output filter applied while scaling the software framebuffer to the surface.
enum class FilterMode : int {
    Nearest = 0,
    Bilinear = 1,
    Sharpen = 2,
};

struct VideoSize {
    int width = 0;
    int height = 0;
    [[nodiscard]] bool valid() const noexcept { return width > 0 && height > 0; }
    [[nodiscard]] std::uint64_t bytes32() const noexcept {
        return static_cast<std::uint64_t>(width) * static_cast<std::uint64_t>(height) * 4ULL;
    }
    friend bool operator==(const VideoSize& a, const VideoSize& b) noexcept {
        return a.width == b.width && a.height == b.height;
    }
    friend bool operator!=(const VideoSize& a, const VideoSize& b) noexcept { return !(a == b); }
};

// Hard caps: the 4:3 internal buffer never exceeds 1440x1080 (5.93 MiB) and
// the presented output never exceeds 1920x1080 (7.91 MiB). Keeping the two
// sizes separate prevents a 16:9 preset from inflating the internal buffer.
inline constexpr int kMaxInternalWidth = 1440;
inline constexpr int kMaxInternalHeight = 1080;
inline constexpr int kMaxOutputWidth = 1920;
inline constexpr int kMaxOutputHeight = 1080;

struct VideoSettings {
    ResolutionScale scale = ResolutionScale::Native;   // 1x (480p)
    RendererBackend renderer = RendererBackend::Gles3;  // default recommended
    FrameSkipMode frameSkip = FrameSkipMode::Off;
    bool frameInterp = false;                           // off by default (input latency)
    FilterMode filter = FilterMode::Nearest;
    bool widescreen = false;                            // 16:9 output width expansion

    // Clamps every field into its legal range; invalid enum values fall back
    // to the defaults above.
    void normalize();

    // Internal (guest-facing 4:3) render target for the scale preset:
    // 320x240, 640x480, 960x720, or 1440x1080. Independent of widescreen.
    [[nodiscard]] VideoSize internalSize() const noexcept;

    // Output size presented to the Android surface. With widescreen off this
    // equals internalSize(); with widescreen on the width extends to 16:9:
    // 426x240, 854x480, 1280x720, or 1920x1080.
    [[nodiscard]] VideoSize targetSize() const noexcept;

    [[nodiscard]] std::uint64_t internalBytes() const noexcept { return internalSize().bytes32(); }
    [[nodiscard]] std::uint64_t targetBytes() const noexcept { return targetSize().bytes32(); }

    // One-line ASCII summary, e.g.
    // "2.25x 1080p | GLES3 | SKIP OFF | INTERP OFF | NEAREST | 4:3".
    [[nodiscard]] std::string summary() const;

    friend bool operator==(const VideoSettings& a, const VideoSettings& b) noexcept {
        return a.scale == b.scale && a.renderer == b.renderer && a.frameSkip == b.frameSkip &&
               a.frameInterp == b.frameInterp && a.filter == b.filter &&
               a.widescreen == b.widescreen;
    }
    friend bool operator!=(const VideoSettings& a, const VideoSettings& b) noexcept {
        return !(a == b);
    }
};

// Builds a normalized VideoSettings from the raw integers sent over JNI.
// Out-of-range integers are clamped to the defaults instead of throwing.
[[nodiscard]] VideoSettings videoSettingsFromInts(int scalePreset,
                                                  int renderer,
                                                  int frameSkip,
                                                  bool frameInterp,
                                                  int filterMode,
                                                  bool widescreen);

// Short tokens used by the status screen, JNI and tests (always uppercase).
[[nodiscard]] const char* resolutionScaleToken(ResolutionScale scale) noexcept;  // "1x 480p"
[[nodiscard]] const char* rendererToken(RendererBackend renderer) noexcept;      // "GLES3"
[[nodiscard]] const char* frameSkipToken(FrameSkipMode mode) noexcept;           // "OFF"
[[nodiscard]] const char* filterToken(FilterMode filter) noexcept;               // "NEAREST"

}  // namespace cairn
