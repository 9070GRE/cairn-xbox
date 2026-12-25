#include "cairn/display.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>

namespace cairn {

namespace {

struct Glyph {
    char ch;
    std::uint8_t rows[7];
};

// Compact 5x7 bitmap font (bit 4 = leftmost column), uppercase and digits plus
// the punctuation used by the status screen. Lowercase input is folded up.
constexpr Glyph kGlyphs[] = {
    {' ', {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}},
    {'0', {0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E}},
    {'1', {0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E}},
    {'2', {0x0E, 0x11, 0x01, 0x06, 0x08, 0x10, 0x1F}},
    {'3', {0x1E, 0x01, 0x01, 0x0E, 0x01, 0x01, 0x1E}},
    {'4', {0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02}},
    {'5', {0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E}},
    {'6', {0x06, 0x08, 0x10, 0x1E, 0x11, 0x11, 0x0E}},
    {'7', {0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08}},
    {'8', {0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E}},
    {'9', {0x0E, 0x11, 0x11, 0x0F, 0x01, 0x02, 0x0C}},
    {'A', {0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11}},
    {'B', {0x1E, 0x11, 0x11, 0x1E, 0x11, 0x11, 0x1E}},
    {'C', {0x0E, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0E}},
    {'D', {0x1E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x1E}},
    {'E', {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F}},
    {'F', {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x10}},
    {'G', {0x0E, 0x11, 0x10, 0x17, 0x11, 0x11, 0x0F}},
    {'H', {0x11, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11}},
    {'I', {0x0E, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0E}},
    {'J', {0x07, 0x02, 0x02, 0x02, 0x02, 0x12, 0x0C}},
    {'K', {0x11, 0x12, 0x14, 0x18, 0x14, 0x12, 0x11}},
    {'L', {0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1F}},
    {'M', {0x11, 0x1B, 0x15, 0x15, 0x11, 0x11, 0x11}},
    {'N', {0x11, 0x19, 0x15, 0x13, 0x11, 0x11, 0x11}},
    {'O', {0x0E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E}},
    {'P', {0x1E, 0x11, 0x11, 0x1E, 0x10, 0x10, 0x10}},
    {'Q', {0x0E, 0x11, 0x11, 0x11, 0x15, 0x12, 0x0D}},
    {'R', {0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11}},
    {'S', {0x0F, 0x10, 0x10, 0x0E, 0x01, 0x01, 0x1E}},
    {'T', {0x1F, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04}},
    {'U', {0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E}},
    {'V', {0x11, 0x11, 0x11, 0x11, 0x11, 0x0A, 0x04}},
    {'W', {0x11, 0x11, 0x11, 0x15, 0x15, 0x15, 0x0A}},
    {'X', {0x11, 0x11, 0x0A, 0x04, 0x0A, 0x11, 0x11}},
    {'Y', {0x11, 0x11, 0x0A, 0x04, 0x04, 0x04, 0x04}},
    {'Z', {0x1F, 0x01, 0x02, 0x04, 0x08, 0x10, 0x1F}},
    {':', {0x00, 0x04, 0x04, 0x00, 0x04, 0x04, 0x00}},
    {'.', {0x00, 0x00, 0x00, 0x00, 0x00, 0x06, 0x06}},
    {',', {0x00, 0x00, 0x00, 0x00, 0x06, 0x04, 0x08}},
    {'-', {0x00, 0x00, 0x00, 0x1F, 0x00, 0x00, 0x00}},
    {'+', {0x00, 0x04, 0x04, 0x1F, 0x04, 0x04, 0x00}},
    {'/', {0x01, 0x02, 0x02, 0x04, 0x08, 0x08, 0x10}},
    {'=', {0x00, 0x00, 0x1F, 0x00, 0x1F, 0x00, 0x00}},
    {'(', {0x02, 0x04, 0x08, 0x08, 0x08, 0x04, 0x02}},
    {')', {0x08, 0x04, 0x02, 0x02, 0x02, 0x04, 0x08}},
    {'#', {0x0A, 0x0A, 0x1F, 0x0A, 0x1F, 0x0A, 0x0A}},
    {'_', {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1F}},
    {'%', {0x19, 0x1A, 0x02, 0x04, 0x08, 0x0B, 0x13}},
    {'[', {0x0E, 0x08, 0x08, 0x08, 0x08, 0x08, 0x0E}},
    {']', {0x0E, 0x02, 0x02, 0x02, 0x02, 0x02, 0x0E}},
    {'!', {0x04, 0x04, 0x04, 0x04, 0x04, 0x00, 0x04}},
    {'?', {0x0E, 0x11, 0x01, 0x02, 0x04, 0x00, 0x04}},
    {'^', {0x04, 0x0A, 0x11, 0x00, 0x00, 0x00, 0x00}},
    {'*', {0x00, 0x15, 0x0E, 0x1F, 0x0E, 0x15, 0x00}},
    {'>', {0x10, 0x08, 0x04, 0x02, 0x04, 0x08, 0x10}},
    {'<', {0x01, 0x02, 0x04, 0x08, 0x04, 0x02, 0x01}},
    {'|', {0x04, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04}},
};

const Glyph* findGlyph(char ch) {
    if (ch >= 'a' && ch <= 'z') {
        ch = static_cast<char>(ch - 'a' + 'A');
    }
    for (const Glyph& glyph : kGlyphs) {
        if (glyph.ch == ch) {
            return &glyph;
        }
    }
    return nullptr;
}

int textWidthPixels(const std::string& text, int scale) {
    if (text.empty()) {
        return 0;
    }
    return static_cast<int>(text.size()) * 6 * scale - scale;
}

constexpr std::uint32_t kColBackground = 0xFF0B0F1A;
constexpr std::uint32_t kColHeader = 0xFF111A2C;
constexpr std::uint32_t kColPanel = 0xFF131B2A;
constexpr std::uint32_t kColTrack = 0xFF0E1522;
constexpr std::uint32_t kColBorder = 0xFF2F3D5C;
constexpr std::uint32_t kColText = 0xFFF5F7FF;
constexpr std::uint32_t kColMuted = 0xFFA7B2C6;
constexpr std::uint32_t kColAccent = 0xFF7060FF;
constexpr std::uint32_t kColGreen = 0xFF3DDC97;
constexpr std::uint32_t kColYellow = 0xFFF2A93B;
constexpr std::uint32_t kColPadIdle = 0xFF26324A;
constexpr std::uint32_t kColBlackButton = 0xFF4A5164;
constexpr std::uint32_t kColWhiteButton = 0xFFDCE2F0;
constexpr std::uint32_t kColFaceA = 0xFF3DDC97;
constexpr std::uint32_t kColFaceB = 0xFFFF5A5A;
constexpr std::uint32_t kColFaceX = 0xFF4A9BFF;
constexpr std::uint32_t kColFaceY = 0xFFFFD43B;

std::uint32_t mixColor(std::uint32_t a, std::uint32_t b, double amountOfB) {
    const double t = std::clamp(amountOfB, 0.0, 1.0);
    auto channel = [t](std::uint32_t x, std::uint32_t y, int shift) -> std::uint32_t {
        const double cx = static_cast<double>((x >> shift) & 0xFFu);
        const double cy = static_cast<double>((y >> shift) & 0xFFu);
        return static_cast<std::uint32_t>(std::lround(cx + (cy - cx) * t)) & 0xFFu;
    };
    return (0xFFu << 24) | (channel(a, b, 16) << 16) | (channel(a, b, 8) << 8) |
           channel(a, b, 0);
}

std::string formatHex32(std::uint32_t value) {
    char buffer[16] = {};
    std::snprintf(buffer, sizeof(buffer), "0x%08X", static_cast<unsigned int>(value));
    return std::string(buffer);
}

std::string formatUnsigned(std::uint64_t value) {
    char buffer[32] = {};
    std::snprintf(buffer, sizeof(buffer), "%llu", static_cast<unsigned long long>(value));
    return std::string(buffer);
}

std::string formatFrameIndex(std::uint64_t value) {
    char buffer[32] = {};
    std::snprintf(buffer, sizeof(buffer), "FRAME %06llu",
                  static_cast<unsigned long long>(value % 1000000ULL));
    return std::string(buffer);
}

std::string upperCopy(std::string value) {
    for (char& ch : value) {
        if (ch >= 'a' && ch <= 'z') {
            ch = static_cast<char>(ch - 'a' + 'A');
        }
    }
    return value;
}

std::string truncate(const std::string& value, std::size_t limit) {
    if (value.size() <= limit) {
        return value;
    }
    if (limit == 0) {
        return {};
    }
    return value.substr(0, limit - 1) + "~";
}

void drawChip(Framebuffer& fb, int x, int y, int w, int h, bool pressed,
              std::uint32_t color, const std::string& label, int scale) {
    const std::uint32_t fill = pressed ? color : mixColor(color, kColPanel, 0.68);
    fb.fillRect(x, y, w, h, fill);
    fb.drawRect(x, y, w, h, pressed ? kColText : kColBorder);
    const int tw = textWidthPixels(label, scale);
    const int th = 7 * scale;
    const std::uint32_t textColor =
        pressed ? mixColor(kColBackground, color, 0.15) : kColText;
    fb.drawText(x + (w - tw) / 2, y + (h - th) / 2, label, textColor, scale);
}

// 50:50 blend of two ARGB pixels without carry between channels:
// ((a ^ b) & 0xFEFEFEFE) >> 1 + (a & b) is the exact floor average per byte.
inline std::uint32_t blendHalf(std::uint32_t a, std::uint32_t b) noexcept {
    return (((a ^ b) & 0xFEFEFEFEu) >> 1) + (a & b);
}

// Linear interpolation of two packed ARGB pixels with an 8-bit weight (0..256).
// Each 16-bit lane pair holds two channels and never overflows because the
// weights sum to 256 and every channel is at most 255 (255 * 256 = 65280).
inline std::uint32_t lerpPacked(std::uint32_t a, std::uint32_t b, int weight) noexcept {
    const std::uint32_t w = static_cast<std::uint32_t>(std::clamp(weight, 0, 256));
    const std::uint32_t inv = 256u - w;
    const std::uint32_t lowA = a & 0x00FF00FFu;
    const std::uint32_t highA = (a >> 8) & 0x00FF00FFu;
    const std::uint32_t lowB = b & 0x00FF00FFu;
    const std::uint32_t highB = (b >> 8) & 0x00FF00FFu;
    const std::uint32_t low = ((lowA * inv + lowB * w + 0x00800080u) >> 8) & 0x00FF00FFu;
    const std::uint32_t high = ((highA * inv + highB * w + 0x00800080u) >> 8) & 0x00FF00FFu;
    return low | (high << 8);
}

inline std::uint32_t sharpenChannel(int center, int left, int right, int up, int down) noexcept {
    const int value = center * 5 - left - right - up - down;
    return static_cast<std::uint32_t>(std::clamp(value, 0, 255));
}

void drawTrigger(Framebuffer& fb, int x, int y, int trackWidth, const char* label,
                 int value) {
    const int clamped = std::clamp(value, 0, kTriggerMax);
    const bool active = clamped > 0;
    fb.drawText(x, y + 2, label, active ? kColText : kColMuted, 2);
    const int trackX = x + 32;
    fb.fillRect(trackX, y, trackWidth, 18, kColTrack);
    const int fillWidth =
        static_cast<int>((static_cast<long long>(trackWidth) * clamped) / kTriggerMax);
    if (fillWidth > 0) {
        fb.fillRect(trackX, y, fillWidth, 18, active ? kColAccent : kColTrack);
    }
    fb.drawRect(trackX, y, trackWidth, 18, kColBorder);
    char valueBuffer[8] = {};
    std::snprintf(valueBuffer, sizeof(valueBuffer), "%3d", clamped);
    fb.drawText(trackX + trackWidth + 8, y + 2, valueBuffer,
                active ? kColText : kColMuted, 2);
}

}  // namespace

Framebuffer::Framebuffer(int width, int height)
    : width_(width > 0 ? width : kFramebufferWidth),
      height_(height > 0 ? height : kFramebufferHeight),
      stride_(static_cast<std::size_t>(width_ > 0 ? width : kFramebufferWidth)),
      pixels_(static_cast<std::size_t>(width_) * static_cast<std::size_t>(height_), 0) {}

void Framebuffer::clear(std::uint32_t argb) {
    std::fill(pixels_.begin(), pixels_.end(), argb);
}

void Framebuffer::setPixel(int x, int y, std::uint32_t argb) {
    if (x < 0 || y < 0 || x >= width_ || y >= height_) {
        return;
    }
    pixels_[static_cast<std::size_t>(y) * stride_ + static_cast<std::size_t>(x)] = argb;
}

std::uint32_t Framebuffer::getPixel(int x, int y) const {
    if (x < 0 || y < 0 || x >= width_ || y >= height_) {
        return 0;
    }
    return pixels_[static_cast<std::size_t>(y) * stride_ + static_cast<std::size_t>(x)];
}

void Framebuffer::fillRect(int x, int y, int w, int h, std::uint32_t argb) {
    if (w <= 0 || h <= 0) {
        return;
    }
    long long x0 = x;
    long long y0 = y;
    long long x1 = static_cast<long long>(x) + w;
    long long y1 = static_cast<long long>(y) + h;
    x0 = std::max<long long>(x0, 0);
    y0 = std::max<long long>(y0, 0);
    x1 = std::min<long long>(x1, width_);
    y1 = std::min<long long>(y1, height_);
    if (x0 >= x1 || y0 >= y1) {
        return;
    }
    for (int row = static_cast<int>(y0); row < static_cast<int>(y1); ++row) {
        std::uint32_t* line = pixels_.data() + static_cast<std::size_t>(row) * stride_;
        for (int col = static_cast<int>(x0); col < static_cast<int>(x1); ++col) {
            line[col] = argb;
        }
    }
}

void Framebuffer::drawRect(int x, int y, int w, int h, std::uint32_t argb) {
    if (w <= 0 || h <= 0) {
        return;
    }
    fillRect(x, y, w, 1, argb);
    fillRect(x, y + h - 1, w, 1, argb);
    fillRect(x, y, 1, h, argb);
    fillRect(x + w - 1, y, 1, h, argb);
}

void Framebuffer::drawLine(int x0, int y0, int x1, int y1, std::uint32_t argb) {
    if (width_ <= 0 || height_ <= 0) {
        return;
    }
    double ax = x0;
    double ay = y0;
    double dx = static_cast<double>(x1) - ax;
    double dy = static_cast<double>(y1) - ay;
    double t0 = 0.0;
    double t1 = 1.0;
    auto clip = [&t0, &t1](double p, double q) -> bool {
        if (p == 0.0) {
            return q >= 0.0;
        }
        const double r = q / p;
        if (p < 0.0) {
            if (r > t1) {
                return false;
            }
            if (r > t0) {
                t0 = r;
            }
        } else {
            if (r < t0) {
                return false;
            }
            if (r < t1) {
                t1 = r;
            }
        }
        return true;
    };
    const double xMax = static_cast<double>(width_ - 1);
    const double yMax = static_cast<double>(height_ - 1);
    if (!clip(-dx, ax) || !clip(dx, xMax - ax) || !clip(-dy, ay) || !clip(dy, yMax - ay)) {
        return;
    }
    int sx = static_cast<int>(std::lround(ax + t0 * dx));
    int sy = static_cast<int>(std::lround(ay + t0 * dy));
    const int ex = static_cast<int>(std::lround(ax + t1 * dx));
    const int ey = static_cast<int>(std::lround(ay + t1 * dy));
    const int stepX = sx < ex ? 1 : -1;
    const int stepY = sy < ey ? 1 : -1;
    const int deltaX = std::abs(ex - sx);
    const int deltaY = -std::abs(ey - sy);
    int error = deltaX + deltaY;
    while (true) {
        setPixel(sx, sy, argb);
        if (sx == ex && sy == ey) {
            break;
        }
        const int doubled = 2 * error;
        if (doubled >= deltaY) {
            error += deltaY;
            sx += stepX;
        }
        if (doubled <= deltaX) {
            error += deltaX;
            sy += stepY;
        }
    }
}

void Framebuffer::drawCircle(int cx, int cy, int radius, std::uint32_t argb, bool filled) {
    if (radius < 0) {
        return;
    }
    const long long r2 = static_cast<long long>(radius) * radius;
    const long long innerRadius = radius > 1 ? radius - 1 : 0;
    const long long inner2 = innerRadius * innerRadius;
    const int minX = std::max(0, cx - radius);
    const int maxX = std::min(width_ - 1, cx + radius);
    const int minY = std::max(0, cy - radius);
    const int maxY = std::min(height_ - 1, cy + radius);
    for (int y = minY; y <= maxY; ++y) {
        const long long dy = static_cast<long long>(y) - cy;
        for (int x = minX; x <= maxX; ++x) {
            const long long dx = static_cast<long long>(x) - cx;
            const long long d2 = dx * dx + dy * dy;
            if (d2 > r2) {
                continue;
            }
            if (!filled && d2 < inner2) {
                continue;
            }
            setPixel(x, y, argb);
        }
    }
}

void Framebuffer::drawText(int x, int y, const std::string& text, std::uint32_t argb,
                           int scale) {
    if (scale <= 0) {
        return;
    }
    int cursorX = x;
    int cursorY = y;
    for (const char ch : text) {
        if (ch == '\n') {
            cursorX = x;
            cursorY += 8 * scale;
            continue;
        }
        const Glyph* glyph = findGlyph(ch);
        if (glyph != nullptr) {
            for (int row = 0; row < 7; ++row) {
                const std::uint8_t bits = glyph->rows[row];
                for (int col = 0; col < 5; ++col) {
                    if ((bits & (1u << (4 - col))) != 0) {
                        fillRect(cursorX + col * scale, cursorY + row * scale, scale,
                                 scale, argb);
                    }
                }
            }
        }
        cursorX += 6 * scale;
    }
}

void Framebuffer::copyScaledTo(std::uint32_t* dst, int dstWidth, int dstHeight) const {
    if (dst == nullptr || dstWidth <= 0 || dstHeight <= 0 || width_ <= 0 || height_ <= 0) {
        return;
    }
    if (dstWidth == width_ && dstHeight == height_) {
        // Phase 16: 1:1 output (e.g. 640x480 "1x 480p 4:3"): the integer
        // mapping (x * width) / dstWidth is the identity, so one row copy per
        // row replaces the per-pixel divisions.
        for (int y = 0; y < dstHeight; ++y) {
            std::memcpy(dst + static_cast<std::size_t>(y) * static_cast<std::size_t>(dstWidth),
                        pixels_.data() + static_cast<std::size_t>(y) * stride_,
                        static_cast<std::size_t>(width_) * sizeof(std::uint32_t));
        }
        return;
    }
    // Phase 16: precompute the source column per destination column once per
    // call instead of a 64-bit division per pixel (exact same integer mapping).
    std::array<std::uint32_t, kMaxOutputWidth> srcXTable{};
    const bool useTable = dstWidth <= kMaxOutputWidth;
    if (useTable) {
        for (int x = 0; x < dstWidth; ++x) {
            srcXTable[static_cast<std::size_t>(x)] = static_cast<std::uint32_t>(
                (static_cast<long long>(x) * width_) / dstWidth);
        }
    }
    for (int y = 0; y < dstHeight; ++y) {
        const int srcY = static_cast<int>(
            (static_cast<long long>(y) * height_) / dstHeight);
        const std::uint32_t* sourceRow =
            pixels_.data() + static_cast<std::size_t>(srcY) * stride_;
        std::uint32_t* destRow = dst + static_cast<std::size_t>(y) * dstWidth;
        if (useTable) {
            for (int x = 0; x < dstWidth; ++x) {
                destRow[x] = sourceRow[srcXTable[static_cast<std::size_t>(x)]];
            }
        } else {
            for (int x = 0; x < dstWidth; ++x) {
                const int srcX = static_cast<int>(
                    (static_cast<long long>(x) * width_) / dstWidth);
                destRow[x] = sourceRow[srcX];
            }
        }
    }
}

void Framebuffer::presentGuestBuffer(const std::uint32_t* pixels, std::uint32_t w,
                                     std::uint32_t h) {
    if (pixels == nullptr || w == 0 || h == 0 || width_ <= 0 || height_ <= 0) {
        return;
    }
    guestActive_ = true;
    if (static_cast<int>(w) == width_ && static_cast<int>(h) == height_) {
        // Phase 16: 640x480 guest frame -> 640x480 framebuffer is an identity
        // map; copy each row instead of dividing per pixel (the old loop ran
        // two 64-bit divisions for every one of the 307,200 pixels).
        for (int y = 0; y < height_; ++y) {
            std::memcpy(pixels_.data() + static_cast<std::size_t>(y) * stride_,
                        pixels + static_cast<std::size_t>(y) * w,
                        static_cast<std::size_t>(width_) * sizeof(std::uint32_t));
        }
    } else {
        // Phase 16: precompute the source column table once (same integer
        // formula as before: srcX = x * w / width_).
        std::array<std::uint32_t, kMaxOutputWidth> srcXTable{};
        const bool useTable = width_ <= kMaxOutputWidth;
        if (useTable) {
            for (int x = 0; x < width_; ++x) {
                srcXTable[static_cast<std::size_t>(x)] = static_cast<std::uint32_t>(
                    (static_cast<std::uint64_t>(x) * static_cast<std::uint64_t>(w)) /
                    static_cast<std::uint64_t>(width_));
            }
        }
        for (int y = 0; y < height_; ++y) {
            const std::uint32_t srcY = static_cast<std::uint32_t>(
                (static_cast<std::uint64_t>(y) * static_cast<std::uint64_t>(h)) /
                static_cast<std::uint64_t>(height_));
            const std::uint32_t* sourceRow = pixels + static_cast<std::size_t>(srcY) * w;
            std::uint32_t* destRow = pixels_.data() + static_cast<std::size_t>(y) * stride_;
            if (useTable) {
                for (int x = 0; x < width_; ++x) {
                    destRow[x] = sourceRow[srcXTable[static_cast<std::size_t>(x)]];
                }
            } else {
                for (int x = 0; x < width_; ++x) {
                    const std::uint32_t srcX = static_cast<std::uint32_t>(
                        (static_cast<std::uint64_t>(x) * static_cast<std::uint64_t>(w)) /
                        static_cast<std::uint64_t>(width_));
                    destRow[x] = sourceRow[srcX];
                }
            }
        }
    }
    if (frameInterpolation_) {
        blendWithPrevious();
    }
}

void Framebuffer::setFrameInterpolation(bool enabled) {
    frameInterpolation_ = enabled;
    if (!enabled) {
        hasPrevious_ = false;
    }
}

void Framebuffer::blendWithPrevious() {
    if (!frameInterpolation_ || width_ <= 0 || height_ <= 0) {
        return;
    }
    if (!hasPrevious_ || previousPixels_.size() != pixels_.size()) {
        previousPixels_ = pixels_;
        hasPrevious_ = true;
        return;
    }
    for (std::size_t i = 0; i < pixels_.size(); ++i) {
        const std::uint32_t current = pixels_[i];
        pixels_[i] = blendHalf(previousPixels_[i], current);
        previousPixels_[i] = current;
    }
}

void Framebuffer::copyScaledToFiltered(std::uint32_t* dst, int dstWidth, int dstHeight,
                                       FilterMode filter) const {
    if (dst == nullptr || dstWidth <= 0 || dstHeight <= 0 || width_ <= 0 || height_ <= 0) {
        return;
    }
    if (filter == FilterMode::Nearest) {
        copyScaledTo(dst, dstWidth, dstHeight);
        return;
    }
    const std::size_t needed = static_cast<std::size_t>(dstWidth) * static_cast<std::size_t>(dstHeight);
    std::uint32_t* scaleTarget = dst;
    if (filter == FilterMode::Sharpen) {
        if (sharpenScratch_.size() != needed) {
            sharpenScratch_.resize(needed);
        }
        scaleTarget = sharpenScratch_.data();
    }
    // Bilinear (also the base pass for Sharpen): fixed-point centre-sampling.
    // Phase 16: the source column for every destination column depends only
    // on x, so precompute (x0, x1, fx) once per call instead of two 64-bit
    // divisions per pixel on every row (exact same integer arithmetic).
    std::array<int, kMaxOutputWidth> x0Table{};
    std::array<int, kMaxOutputWidth> x1Table{};
    std::array<int, kMaxOutputWidth> fxTable{};
    const bool useTable = dstWidth <= kMaxOutputWidth;
    if (useTable) {
        const long long maxXf = static_cast<long long>(width_ - 1) * 256;
        for (int x = 0; x < dstWidth; ++x) {
            long long srcXf = (static_cast<long long>(2 * x + 1) * width_ * 128) / dstWidth - 128;
            if (srcXf < 0) {
                srcXf = 0;
            }
            if (srcXf > maxXf) {
                srcXf = maxXf;
            }
            const int x0 = static_cast<int>(srcXf >> 8);
            x0Table[static_cast<std::size_t>(x)] = x0;
            fxTable[static_cast<std::size_t>(x)] = static_cast<int>(srcXf & 0xFF);
            x1Table[static_cast<std::size_t>(x)] = std::min(x0 + 1, width_ - 1);
        }
    }
    for (int y = 0; y < dstHeight; ++y) {
        long long srcYf = (static_cast<long long>(2 * y + 1) * height_ * 128) / dstHeight - 128;
        if (srcYf < 0) {
            srcYf = 0;
        }
        const long long maxYf = static_cast<long long>(height_ - 1) * 256;
        if (srcYf > maxYf) {
            srcYf = maxYf;
        }
        const int y0 = static_cast<int>(srcYf >> 8);
        const int fy = static_cast<int>(srcYf & 0xFF);
        const int y1 = std::min(y0 + 1, height_ - 1);
        const std::uint32_t* row0 = pixels_.data() + static_cast<std::size_t>(y0) * stride_;
        const std::uint32_t* row1 = pixels_.data() + static_cast<std::size_t>(y1) * stride_;
        std::uint32_t* destRow = scaleTarget + static_cast<std::size_t>(y) * dstWidth;
        if (useTable) {
            for (int x = 0; x < dstWidth; ++x) {
                const std::size_t xi = static_cast<std::size_t>(x);
                const int x0 = x0Table[xi];
                const int x1 = x1Table[xi];
                const int fx = fxTable[xi];
                const std::uint32_t top = lerpPacked(row0[x0], row0[x1], fx);
                const std::uint32_t bottom = lerpPacked(row1[x0], row1[x1], fx);
                destRow[x] = lerpPacked(top, bottom, fy);
            }
        } else {
            for (int x = 0; x < dstWidth; ++x) {
                long long srcXf = (static_cast<long long>(2 * x + 1) * width_ * 128) / dstWidth - 128;
                if (srcXf < 0) {
                    srcXf = 0;
                }
                const long long maxXf = static_cast<long long>(width_ - 1) * 256;
                if (srcXf > maxXf) {
                    srcXf = maxXf;
                }
                const int x0 = static_cast<int>(srcXf >> 8);
                const int fx = static_cast<int>(srcXf & 0xFF);
                const int x1 = std::min(x0 + 1, width_ - 1);
                const std::uint32_t top = lerpPacked(row0[x0], row0[x1], fx);
                const std::uint32_t bottom = lerpPacked(row1[x0], row1[x1], fx);
                destRow[x] = lerpPacked(top, bottom, fy);
            }
        }
    }
    if (filter != FilterMode::Sharpen) {
        return;
    }
    // Sharpen pass: 3x3 kernel [0 -1 0; -1 5 -1; 0 -1 0] with edge clamping.
    // Alpha stays opaque (0xFF) so the output is always a solid frame.
    const std::uint32_t* src = sharpenScratch_.data();
    for (int y = 0; y < dstHeight; ++y) {
        const int up = std::max(y - 1, 0);
        const int down = std::min(y + 1, dstHeight - 1);
        const std::uint32_t* rowUp = src + static_cast<std::size_t>(up) * dstWidth;
        const std::uint32_t* rowMid = src + static_cast<std::size_t>(y) * dstWidth;
        const std::uint32_t* rowDown = src + static_cast<std::size_t>(down) * dstWidth;
        std::uint32_t* destRow = dst + static_cast<std::size_t>(y) * dstWidth;
        for (int x = 0; x < dstWidth; ++x) {
            const int left = std::max(x - 1, 0);
            const int right = std::min(x + 1, dstWidth - 1);
            const std::uint32_t center = rowMid[x];
            const std::uint32_t l = rowMid[left];
            const std::uint32_t r = rowMid[right];
            const std::uint32_t u = rowUp[x];
            const std::uint32_t d = rowDown[x];
            const std::uint32_t red = sharpenChannel((center >> 16) & 0xFF, (l >> 16) & 0xFF,
                                                     (r >> 16) & 0xFF, (u >> 16) & 0xFF,
                                                     (d >> 16) & 0xFF);
            const std::uint32_t green = sharpenChannel((center >> 8) & 0xFF, (l >> 8) & 0xFF,
                                                       (r >> 8) & 0xFF, (u >> 8) & 0xFF,
                                                       (d >> 8) & 0xFF);
            const std::uint32_t blue = sharpenChannel(center & 0xFF, l & 0xFF, r & 0xFF, u & 0xFF,
                                                      d & 0xFF);
            destRow[x] = 0xFF000000u | (red << 16) | (green << 8) | blue;
        }
    }
}

void renderStatusFrame(Framebuffer& fb, const StatusFrameInfo& info,
                       const XboxGamepadState& rawGamepad) {
    XboxGamepadState pad = rawGamepad;
    pad.normalize();

    fb.clear(kColBackground);

    // Header bar.
    fb.fillRect(0, 0, kFramebufferWidth, 42, kColHeader);
    fb.fillRect(0, 42, kFramebufferWidth, 2, kColAccent);
    fb.drawText(16, 10, "CAIRNX", kColGreen, 3);
    fb.drawText(136, 16, "PHASE 4 / LIVE", kColMuted, 2);
    fb.drawText(316, 16, upperCopy(resolutionScaleToken(info.video.scale)), kColGreen, 2);
    const std::string frameLabel = formatFrameIndex(info.frameIndex);
    fb.drawText(kFramebufferWidth - 16 - textWidthPixels(frameLabel, 2), 16, frameLabel,
                kColText, 2);

    // Engine status panel.
    fb.fillRect(20, 56, 600, 142, kColPanel);
    fb.drawRect(20, 56, 600, 142, kColBorder);

    std::string stateLabel;
    std::uint32_t stateColor = kColMuted;
    if (info.running) {
        stateLabel = "RUNNING";
        stateColor = kColGreen;
    } else if (!info.exitReason.empty()) {
        stateLabel = upperCopy(info.exitReason);
        stateColor = (info.exitReason == "halted" || info.exitReason == "returned_from_entry")
                         ? kColGreen
                         : kColYellow;
    } else {
        stateLabel = "IDLE";
    }
    fb.drawText(36, 70, "STATE", kColMuted, 2);
    fb.drawText(128, 70, stateLabel, stateColor, 2);

    fb.drawText(36, 94, "STEPS", kColMuted, 2);
    fb.drawText(128, 94, formatUnsigned(info.steps), kColText, 2);

    fb.drawText(36, 118, "EIP", kColMuted, 2);
    fb.drawText(128, 118, formatHex32(info.eip), kColText, 2);
    fb.drawText(340, 118, "EAX", kColMuted, 2);
    fb.drawText(404, 118, formatHex32(info.eax), kColText, 2);

    fb.drawText(36, 142, "KERNEL CALLS " + formatUnsigned(info.kernelCalls), kColMuted, 2);

    const std::string titleText = info.title.empty() ? std::string("XBOX EXECUTABLE")
                                                     : upperCopy(info.title);
    fb.drawText(36, 166, "TITLE " + truncate(titleText, 42), kColText, 2);

    // Controller schematic panel.
    fb.fillRect(20, 206, 600, 216, kColPanel);
    fb.drawRect(20, 206, 600, 216, kColBorder);

    drawTrigger(fb, 36, 218, 150, "LT", pad.lt);
    drawTrigger(fb, 340, 218, 150, "RT", pad.rt);

    // D-Pad cross on the left.
    const int dpadCx = 110;
    const int dpadCy = 336;
    const int cell = 38;
    const int half = cell / 2;
    struct DpadCell {
        int x;
        int y;
        std::uint32_t mask;
    };
    const DpadCell dpadCells[] = {
        {dpadCx - half, dpadCy - half - cell, kPadUp},
        {dpadCx - half, dpadCy + half, kPadDown},
        {dpadCx - half - cell, dpadCy - half, kPadLeft},
        {dpadCx + half, dpadCy - half, kPadRight},
    };
    fb.drawText(dpadCx - textWidthPixels("D-PAD", 1) / 2, 262, "D-PAD", kColMuted, 1);
    for (const DpadCell& top : dpadCells) {
        const bool pressed = pad.hasButton(top.mask);
        fb.fillRect(top.x, top.y, cell, cell, pressed ? kColGreen : kColPadIdle);
        fb.drawRect(top.x, top.y, cell, cell, pressed ? kColText : kColBorder);
    }
    fb.fillRect(dpadCx - half, dpadCy - half, cell, cell, kColPadIdle);
    fb.drawRect(dpadCx - half, dpadCy - half, cell, cell, kColBorder);

    // Left analog stick.
    const int stickCx = 240;
    const int stickCy = 336;
    const int stickRadius = 44;
    const bool stickActive = pad.lx != 0 || pad.ly != 0 || pad.hasButton(kPadLeftStick);
    fb.drawText(stickCx - textWidthPixels("L-STICK", 1) / 2, 262, "L-STICK",
                pad.hasButton(kPadLeftStick) ? kColGreen : kColMuted, 1);
    fb.drawCircle(stickCx, stickCy, stickRadius, stickActive ? kColAccent : kColBorder,
                  false);
    fb.drawCircle(stickCx, stickCy, stickRadius - 2, kColTrack, true);
    const double normX = static_cast<double>(pad.lx) / kStickMax;
    const double normY = static_cast<double>(pad.ly) / kStickMax;
    const int reach = stickRadius - 14;
    const int thumbX = stickCx + static_cast<int>(std::lround(normX * reach));
    const int thumbY = stickCy - static_cast<int>(std::lround(normY * reach));
    fb.drawCircle(thumbX, thumbY, 12, stickActive ? kColGreen : kColMuted, true);

    // Back / Start chips between the sticks.
    drawChip(fb, 300, 270, 56, 26, pad.hasButton(kPadBack), kColPadIdle, "BACK", 1);
    drawChip(fb, 364, 270, 56, 26, pad.hasButton(kPadStart), kColPadIdle, "START", 1);

    // Black / White buttons between the left stick and face buttons.
    drawChip(fb, 304, 336, 48, 24, pad.hasButton(kPadBlack), kColBlackButton, "BLACK", 1);
    drawChip(fb, 304, 366, 48, 24, pad.hasButton(kPadWhite), kColWhiteButton, "WHITE", 1);

    // Face buttons diamond on the right.
    const int faceCx = 500;
    const int faceCy = 336;
    const int offset = 56;
    const int buttonRadius = 24;
    struct FaceButton {
        int x;
        int y;
        std::uint32_t mask;
        std::uint32_t color;
        const char* label;
    };
    const FaceButton faceButtons[] = {
        {faceCx, faceCy - offset, kPadY, kColFaceY, "Y"},
        {faceCx - offset, faceCy, kPadX, kColFaceX, "X"},
        {faceCx + offset, faceCy, kPadB, kColFaceB, "B"},
        {faceCx, faceCy + offset, kPadA, kColFaceA, "A"},
    };
    for (const FaceButton& button : faceButtons) {
        const bool pressed = pad.hasButton(button.mask);
        if (pressed) {
            fb.drawCircle(button.x, button.y, buttonRadius + 3, kColText, false);
            fb.drawCircle(button.x, button.y, buttonRadius + 2, kColText, false);
        }
        const std::uint32_t fill =
            pressed ? button.color : mixColor(button.color, kColPanel, 0.58);
        fb.drawCircle(button.x, button.y, buttonRadius, fill, true);
        fb.drawText(button.x - textWidthPixels(button.label, 2) / 2, button.y - 7,
                    button.label, pressed ? kColBackground : kColText, 2);
    }

    // Right-stick click indicator (no virtual control, physical pads only).
    if (pad.hasButton(kPadRightStick)) {
        fb.drawText(556, 396, "R3", kColGreen, 1);
    }

    // Input summary footer.
    const std::string summary = gamepadSummary(pad);
    fb.drawText(24, 438, "INPUT: " + truncate(summary, 95),
                pad.empty() ? kColMuted : kColText, 1);

    // Video settings footer (resolution preset, renderer, skip, interpolation,
    // filter, aspect) driven by the phase-4 VideoSettings.
    VideoSettings normalizedVideo = info.video;
    normalizedVideo.normalize();
    fb.drawText(24, 456, "VIDEO " + truncate(normalizedVideo.summary(), 98),
                kColMuted, 1);
}

void renderStatusFrame(Framebuffer& framebuffer, const StatusFrameInfo& info,
                       const XboxGamepadState& gamepad, const VideoSettings& video) {
    StatusFrameInfo withVideo = info;
    withVideo.video = video;
    renderStatusFrame(framebuffer, withVideo, gamepad);
}

void renderStatusFrame(Framebuffer& framebuffer, const RunResult& result,
                       const XboxGamepadState& gamepad, std::uint64_t frameIndex,
                       bool running, const VideoSettings& video) {
    StatusFrameInfo info;
    info.running = running;
    info.steps = result.steps;
    info.eip = result.eip;
    info.eax = result.eax;
    info.kernelCalls = result.kernelCalls;
    info.title = result.title.empty() ? result.displayName : result.title;
    info.exitReason = result.exitReason;
    info.frameIndex = frameIndex;
    info.video = video;
    renderStatusFrame(framebuffer, info, gamepad);
}

void renderStatusFrame(Framebuffer& framebuffer, const RunResult& result,
                       const XboxGamepadState& gamepad, std::uint64_t frameIndex,
                       bool running) {
    StatusFrameInfo info;
    info.running = running;
    info.steps = result.steps;
    info.eip = result.eip;
    info.eax = result.eax;
    info.kernelCalls = result.kernelCalls;
    info.title = result.title.empty() ? result.displayName : result.title;
    info.exitReason = result.exitReason;
    info.frameIndex = frameIndex;
    renderStatusFrame(framebuffer, info, gamepad);
}

}  // namespace cairn
