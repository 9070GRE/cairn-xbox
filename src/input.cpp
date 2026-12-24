#include "cairn/input.hpp"

#include <algorithm>
#include <cstdio>
#include <string>

namespace cairn {

namespace {

std::int32_t clampInt(std::int32_t value, std::int32_t low, std::int32_t high) {
    if (value < low) {
        return low;
    }
    if (value > high) {
        return high;
    }
    return value;
}

struct ButtonName {
    std::uint32_t mask;
    const char* name;
};

constexpr ButtonName kButtonNames[] = {
    {kPadUp, "UP"},
    {kPadDown, "DOWN"},
    {kPadLeft, "LEFT"},
    {kPadRight, "RIGHT"},
    {kPadA, "A"},
    {kPadB, "B"},
    {kPadX, "X"},
    {kPadY, "Y"},
    {kPadStart, "START"},
    {kPadBack, "BACK"},
    {kPadBlack, "BLACK"},
    {kPadWhite, "WHITE"},
    {kPadLeftStick, "LSTICK"},
    {kPadRightStick, "RSTICK"},
};

void appendInt(std::string& out, int value) {
    char buffer[16] = {};
    std::snprintf(buffer, sizeof(buffer), "%d", value);
    out += buffer;
}

}  // namespace

void XboxGamepadState::normalize() {
    buttons &= kXboxButtonAll;
    lt = clampInt(lt, 0, kTriggerMax);
    rt = clampInt(rt, 0, kTriggerMax);
    lx = clampInt(lx, kStickMin, kStickMax);
    ly = clampInt(ly, kStickMin, kStickMax);
    rx = clampInt(rx, kStickMin, kStickMax);
    ry = clampInt(ry, kStickMin, kStickMax);
}

bool XboxGamepadState::empty() const {
    return buttons == 0 && lt == 0 && rt == 0 && lx == 0 && ly == 0 && rx == 0 && ry == 0;
}

bool operator==(const XboxGamepadState& a, const XboxGamepadState& b) {
    return a.buttons == b.buttons && a.lt == b.lt && a.rt == b.rt && a.lx == b.lx &&
           a.ly == b.ly && a.rx == b.rx && a.ry == b.ry;
}

bool operator!=(const XboxGamepadState& a, const XboxGamepadState& b) {
    return !(a == b);
}

std::string gamepadSummary(const XboxGamepadState& rawState) {
    XboxGamepadState state = rawState;
    state.normalize();
    if (state.empty()) {
        return "none";
    }

    std::string out;
    bool first = true;
    auto separate = [&out, &first]() {
        if (!first) {
            out.push_back(' ');
        }
        first = false;
    };
    for (const ButtonName& entry : kButtonNames) {
        if (state.hasButton(entry.mask)) {
            separate();
            out += entry.name;
        }
    }
    auto appendPair = [&out, &separate](const char* name, int value) {
        if (value == 0) {
            return;
        }
        separate();
        out += name;
        out.push_back('=');
        appendInt(out, value);
    };
    appendPair("LT", state.lt);
    appendPair("RT", state.rt);
    if (state.lx != 0 || state.ly != 0) {
        separate();
        out += "L=(";
        appendInt(out, state.lx);
        out.push_back(',');
        appendInt(out, state.ly);
        out.push_back(')');
    }
    if (state.rx != 0 || state.ry != 0) {
        separate();
        out += "R=(";
        appendInt(out, state.rx);
        out.push_back(',');
        appendInt(out, state.ry);
        out.push_back(')');
    }
    if (out.empty()) {
        return "none";
    }
    return out;
}

void InputState::setState(const XboxGamepadState& state) {
    XboxGamepadState normalized = state;
    normalized.normalize();
    std::lock_guard<std::mutex> lock(mutex_);
    state_ = normalized;
}

XboxGamepadState InputState::getState() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return state_;
}

void InputState::reset() {
    std::lock_guard<std::mutex> lock(mutex_);
    state_ = XboxGamepadState{};
}

std::string InputState::summary() const {
    return gamepadSummary(getState());
}

}  // namespace cairn
