#include "cairn/video_settings.hpp"

#include <array>

namespace cairn {

namespace {

constexpr int scaleIndex(ResolutionScale scale) noexcept {
    const int value = static_cast<int>(scale);
    return (value >= 0 && value <= 3) ? value : static_cast<int>(ResolutionScale::Native);
}

// 4:3 internal render sizes and 16:9 widescreen output sizes per preset.
// The widescreen widths match the values documented in video_settings.hpp:
// 426x240, 854x480, 1280x720, 1920x1080.
constexpr std::array<VideoSize, 4> kInternalSizes = {{
    {320, 240},
    {640, 480},
    {960, 720},
    {1440, 1080},
}};
constexpr std::array<VideoSize, 4> kWideSizes = {{
    {426, 240},
    {854, 480},
    {1280, 720},
    {1920, 1080},
}};

}  // namespace

void VideoSettings::normalize() {
    const int scaleValue = static_cast<int>(scale);
    if (scaleValue < 0 || scaleValue > 3) {
        scale = ResolutionScale::Native;
    }
    const int rendererValue = static_cast<int>(renderer);
    if (rendererValue < 0 || rendererValue > 2) {
        renderer = RendererBackend::Gles3;
    }
    const int skipValue = static_cast<int>(frameSkip);
    if (skipValue < 0 || skipValue > 3) {
        frameSkip = FrameSkipMode::Off;
    }
    const int filterValue = static_cast<int>(filter);
    if (filterValue < 0 || filterValue > 2) {
        filter = FilterMode::Nearest;
    }
}

VideoSize VideoSettings::internalSize() const noexcept {
    return kInternalSizes[static_cast<std::size_t>(scaleIndex(scale))];
}

VideoSize VideoSettings::targetSize() const noexcept {
    const std::size_t index = static_cast<std::size_t>(scaleIndex(scale));
    if (widescreen) {
        return kWideSizes[index];
    }
    return kInternalSizes[index];
}

std::string VideoSettings::summary() const {
    std::string out;
    out += resolutionScaleToken(scale);
    out += " | ";
    out += rendererToken(renderer);
    out += " | SKIP ";
    out += frameSkipToken(frameSkip);
    out += " | INTERP ";
    out += frameInterp ? "ON" : "OFF";
    out += " | ";
    out += filterToken(filter);
    out += widescreen ? " | 16:9" : " | 4:3";
    return out;
}

VideoSettings videoSettingsFromInts(int scalePreset,
                                    int renderer,
                                    int frameSkip,
                                    bool frameInterp,
                                    int filterMode,
                                    bool widescreen) {
    VideoSettings settings;
    if (scalePreset >= 0 && scalePreset <= 3) {
        settings.scale = static_cast<ResolutionScale>(scalePreset);
    }
    if (renderer >= 0 && renderer <= 2) {
        settings.renderer = static_cast<RendererBackend>(renderer);
    }
    if (frameSkip >= 0 && frameSkip <= 3) {
        settings.frameSkip = static_cast<FrameSkipMode>(frameSkip);
    }
    settings.frameInterp = frameInterp;
    if (filterMode >= 0 && filterMode <= 2) {
        settings.filter = static_cast<FilterMode>(filterMode);
    }
    settings.widescreen = widescreen;
    settings.normalize();
    return settings;
}

const char* resolutionScaleToken(ResolutionScale scale) noexcept {
    switch (scale) {
        case ResolutionScale::Half: return "0.5x 240p";
        case ResolutionScale::Native: return "1x 480p";
        case ResolutionScale::Hd: return "1.5x 720p";
        case ResolutionScale::FullHd: return "2.25x 1080p";
    }
    return "1x 480p";
}

const char* rendererToken(RendererBackend renderer) noexcept {
    switch (renderer) {
        case RendererBackend::Gles3: return "GLES3";
        case RendererBackend::Vulkan: return "VULKAN";
        case RendererBackend::Gles2Fallback: return "GLES2";
    }
    return "GLES3";
}

const char* frameSkipToken(FrameSkipMode mode) noexcept {
    switch (mode) {
        case FrameSkipMode::Off: return "OFF";
        case FrameSkipMode::Auto: return "AUTO";
        case FrameSkipMode::One: return "1";
        case FrameSkipMode::Two: return "2";
    }
    return "OFF";
}

const char* filterToken(FilterMode filter) noexcept {
    switch (filter) {
        case FilterMode::Nearest: return "NEAREST";
        case FilterMode::Bilinear: return "BILINEAR";
        case FilterMode::Sharpen: return "SHARPEN";
    }
    return "NEAREST";
}

}  // namespace cairn
