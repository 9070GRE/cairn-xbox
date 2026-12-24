#pragma once

#include <cstdint>
#include <mutex>
#include <string>

namespace cairn {

// Digital button bits shared by cairn_core, JNI, and the Android UI.
// The layout matches the classic Xbox controller layout: D-Pad, face buttons,
// menu buttons, black/white buttons, and stick clicks.
enum XboxButtonMask : std::uint32_t {
    kPadUp = 1u << 0,
    kPadDown = 1u << 1,
    kPadLeft = 1u << 2,
    kPadRight = 1u << 3,
    kPadA = 1u << 4,
    kPadB = 1u << 5,
    kPadX = 1u << 6,
    kPadY = 1u << 7,
    kPadStart = 1u << 8,
    kPadBack = 1u << 9,
    kPadBlack = 1u << 10,
    kPadWhite = 1u << 11,
    kPadLeftStick = 1u << 12,
    kPadRightStick = 1u << 13,
};

inline constexpr std::uint32_t kXboxButtonAll = 0x3FFFu;
inline constexpr std::int32_t kTriggerMax = 255;
inline constexpr std::int32_t kStickMax = 32767;
inline constexpr std::int32_t kStickMin = -32768;

// One normalized snapshot of an Xbox controller. Both the virtual touch pad
// and physical USB/Bluetooth pads are mapped into this common state before it
// reaches the emulator core.
struct XboxGamepadState {
    std::uint32_t buttons = 0;  // bitmask of XboxButtonMask
    std::int32_t lt = 0;        // left trigger  0..255
    std::int32_t rt = 0;        // right trigger 0..255
    std::int32_t lx = 0;        // left stick X  -32768..32767
    std::int32_t ly = 0;        // left stick Y  -32768..32767 (up = positive)
    std::int32_t rx = 0;        // right stick X -32768..32767
    std::int32_t ry = 0;        // right stick Y -32768..32767 (up = positive)

    [[nodiscard]] bool hasButton(std::uint32_t mask) const {
        return (buttons & mask) != 0;
    }

    // Clamps every field into its legal range and strips unknown button bits.
    void normalize();

    [[nodiscard]] bool empty() const;
};

[[nodiscard]] bool operator==(const XboxGamepadState& a, const XboxGamepadState& b);
[[nodiscard]] bool operator!=(const XboxGamepadState& a, const XboxGamepadState& b);

// Compact text summary of a state, e.g. "A UP LT=120 | LX=0 LY=-1200".
// Returns "none" when no input is active.
[[nodiscard]] std::string gamepadSummary(const XboxGamepadState& state);

// Thread-safe holder for the current controller state. The Android input
// thread writes it, while the render/JNI layer reads it at any time.
class InputState {
public:
    InputState() = default;

    void setState(const XboxGamepadState& state);
    [[nodiscard]] XboxGamepadState getState() const;
    void reset();
    [[nodiscard]] std::string summary() const;

private:
    mutable std::mutex mutex_;
    XboxGamepadState state_{};
};

}  // namespace cairn
