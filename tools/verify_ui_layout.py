#!/usr/bin/env python3
"""Validates the CAIRNX player UI hitboxes against the phase-5 layout rules.

Mirrors VirtualControllerView.layoutControls()/hitTest() and the PlayerActivity
HUD/logo sizing, then checks on 2340x1080 (Galaxy A15, 20:9, 420 dpi) and
1280x720 (16:9) landscape screens that:

  * no two hit areas overlap (HUD, logo, LT, RT, D-Pad, L-Stick, A/B/X/Y,
    BLACK, WHITE, BACK, START);
  * every hit area stays out of the central 4:3 key zone
    (x 22%..78%, y 12%..82%);
  * every hit area stays inside the screen.

The phase-9 HUD has a 4th perf line (steps/s · cache hit rate); PlayerActivity
caps its font size by both width (left 21%) and height (top 11.8%) so the HUD
still clears the central key zone on every screen size checked here.

Exit code 0 means all checks passed.
"""

import math
import sys

DPAD_HIT_SCALE = 1.8
STICK_HIT_SCALE = 1.3
FACE_HIT_SCALE = 1.44
HUD_WIDEST_LINE_CHARS = 29
HUD_MAX_WIDTH_FRACTION = 0.21
HUD_MARGIN_DP = 4
HUD_LINE_COUNT = 4          # phase 9: stats / regs / video+input / perf line
HUD_MAX_HEIGHT_FRACTION = 0.118  # keep the 4-line HUD above the key zone (y 12%)
HUD_LINE_HEIGHT_EM = 1.20
LOGO_SIZE_DP = 44
LOGO_TOP_MARGIN_DP = 4
KEY_ZONE = (0.22, 0.12, 0.78, 0.82)  # x0, y0, x1, y1 (fractions of screen)


class Rect:
    def __init__(self, name, x0, y0, x1, y1):
        self.name = name
        self.x0, self.y0, self.x1, self.y1 = x0, y0, x1, y1

    def bounds(self):
        return (self.x0, self.y0, self.x1, self.y1)

    def contains_point(self, x, y):
        return self.x0 <= x <= self.x1 and self.y0 <= y <= self.y1


class Circle:
    def __init__(self, name, cx, cy, r):
        self.name = name
        self.cx, self.cy, self.r = cx, cy, r

    def bounds(self):
        return (self.cx - self.r, self.cy - self.r, self.cx + self.r, self.cy + self.r)


def rect_rect_overlap(a, b):
    return a.x0 < b.x1 and b.x0 < a.x1 and a.y0 < b.y1 and b.y0 < a.y1


def circle_circle_overlap(a, b):
    dx = a.cx - b.cx
    dy = a.cy - b.cy
    return dx * dx + dy * dy < (a.r + b.r) ** 2


def circle_rect_overlap(c, r):
    nx = min(max(c.cx, r.x0), r.x1)
    ny = min(max(c.cy, r.y0), r.y1)
    dx = c.cx - nx
    dy = c.cy - ny
    return dx * dx + dy * dy < c.r * c.r


def overlaps(a, b):
    if isinstance(a, Rect) and isinstance(b, Rect):
        return rect_rect_overlap(a, b)
    if isinstance(a, Circle) and isinstance(b, Circle):
        return circle_circle_overlap(a, b)
    if isinstance(a, Circle):
        return circle_rect_overlap(a, b)
    return circle_rect_overlap(b, a)


def build_shapes(width, height, density, font_scale=1.0):
    w = float(width)
    h = float(height)
    dp = lambda v: v * density
    shapes = []

    # --- VirtualControllerView.layoutControls(w, h) -----------------------
    left = h * 0.025
    right = w - h * 0.025

    trigger_w = h * 0.30
    trigger_h = h * 0.085
    trigger_top = h * 0.345
    shapes.append(("LT", Rect("LT", left, trigger_top, left + trigger_w, trigger_top + trigger_h)))
    shapes.append(("RT", Rect("RT", right - trigger_w, trigger_top, right, trigger_top + trigger_h)))

    stick_r = h * 0.080
    stick_cx = left + h * 0.098
    stick_cy = h * 0.565
    shapes.append(("L-STICK", Circle("L-STICK", stick_cx, stick_cy, stick_r * STICK_HIT_SCALE)))

    dpad_cell = h * 0.064
    dpad_cx = left + h * 0.098
    dpad_cy = h * 0.795
    shapes.append(("D-PAD", Circle("D-PAD", dpad_cx, dpad_cy, dpad_cell * DPAD_HIT_SCALE)))

    face_r = h * 0.050
    face_off = h * 0.110
    face_cx = right - h * 0.1725
    face_cy = h * 0.760
    hit_r = face_r * FACE_HIT_SCALE
    shapes.append(("Y", Circle("Y", face_cx, face_cy - face_off, hit_r)))
    shapes.append(("X", Circle("X", face_cx - face_off, face_cy, hit_r)))
    shapes.append(("B", Circle("B", face_cx + face_off, face_cy, hit_r)))
    shapes.append(("A", Circle("A", face_cx, face_cy + face_off, hit_r)))

    chip_w = h * 0.20
    chip_h = h * 0.062
    chip_left = right - chip_w
    shapes.append(("BLACK", Rect("BLACK", chip_left, h * 0.442, right, h * 0.442 + chip_h)))
    shapes.append(("WHITE", Rect("WHITE", chip_left, h * 0.512, right, h * 0.512 + chip_h)))

    menu_w = h * 0.16
    menu_h = h * 0.062
    menu_top = h * 0.900
    gap = h * 0.020
    shapes.append(("BACK", Rect("BACK", w * 0.5 - gap * 0.5 - menu_w, menu_top,
                                w * 0.5 - gap * 0.5, menu_top + menu_h)))
    shapes.append(("START", Rect("START", w * 0.5 + gap * 0.5, menu_top,
                                 w * 0.5 + gap * 0.5 + menu_w, menu_top + menu_h)))

    # --- PlayerActivity HUD (compact 4-line, 10sp capped to 21% width and
    #     to the top 11.8% height band) ---------------------------------------
    ten_sp_px = 10.0 * density * font_scale
    width_capped_px = (w * HUD_MAX_WIDTH_FRACTION - 3 * dp(HUD_MARGIN_DP)) / (HUD_WIDEST_LINE_CHARS * 0.60)
    height_capped_px = (h * HUD_MAX_HEIGHT_FRACTION - dp(HUD_MARGIN_DP) - 2 * dp(3)) / (HUD_LINE_COUNT * HUD_LINE_HEIGHT_EM)
    text_px = max(1.0, min(ten_sp_px, width_capped_px, height_capped_px))
    # Monospace glyph advance = 0.6 em; TextView line height ~1.2 em here.
    hud_x0 = dp(HUD_MARGIN_DP)
    hud_y0 = dp(HUD_MARGIN_DP)
    hud_x1 = hud_x0 + HUD_WIDEST_LINE_CHARS * 0.60 * text_px + 2 * dp(HUD_MARGIN_DP)
    hud_y1 = hud_y0 + HUD_LINE_COUNT * (HUD_LINE_HEIGHT_EM * text_px) + 2 * dp(3)
    shapes.append(("HUD", Rect("HUD", hud_x0, hud_y0, hud_x1, hud_y1)))

    # --- PlayerActivity CAIRNX quick-menu logo (top centre, green ring) ----
    logo_px = round(min(dp(LOGO_SIZE_DP), max(h * 0.105, dp(30))))
    logo_top = dp(LOGO_TOP_MARGIN_DP)
    logo_left = (w - logo_px) * 0.5
    shapes.append(("LOGO", Rect("LOGO", logo_left, logo_top, logo_left + logo_px, logo_top + logo_px)))
    return shapes


def verify_case(label, width, height, density):
    shapes = build_shapes(width, height, density)
    key = Rect("KEY", KEY_ZONE[0] * width, KEY_ZONE[1] * height,
               KEY_ZONE[2] * width, KEY_ZONE[3] * height)
    failures = []

    print(f"\n=== {label}: {width}x{height}, density {density:.3f} ===")
    print(f"{'control':8s} {'x0..x1 (%)':>17s} {'y0..y1 (%)':>17s}   kind")
    for name, shape in shapes:
        x0, y0, x1, y1 = shape.bounds()
        kind = "rect" if isinstance(shape, Rect) else f"circle r={shape.r:.1f}px"
        print(f"{name:8s} {x0 / width * 100:7.2f}..{x1 / width * 100:6.2f} "
              f"{y0 / height * 100:7.2f}..{y1 / height * 100:6.2f}   {kind}")
        if x0 < 0 or y0 < 0 or x1 > width or y1 > height:
            failures.append(f"{name} leaves the screen: ({x0:.1f},{y0:.1f})-({x1:.1f},{y1:.1f})")
        if overlaps(shape, key):
            failures.append(f"{name} intrudes the central 4:3 key zone x22-78%/y12-82%")

    for i in range(len(shapes)):
        for j in range(i + 1, len(shapes)):
            a_name, a = shapes[i]
            b_name, b = shapes[j]
            if overlaps(a, b):
                failures.append(f"{a_name} overlaps {b_name}")

    if failures:
        print("FAIL:")
        for line in failures:
            print("  -", line)
        return False
    print(f"OK: {len(shapes)} hitboxes, {len(shapes) * (len(shapes) - 1) // 2} pairs, "
          f"key-zone clear, inside screen")
    return True


def main():
    cases = [
        ("Galaxy A15 landscape (20:9)", 2340, 1080, 2.625),
        ("720p landscape (16:9, 320dpi)", 1280, 720, 2.0),
        ("720p landscape (16:9, 240dpi)", 1280, 720, 1.5),
    ]
    ok = True
    for label, width, height, density in cases:
        if not verify_case(label, width, height, density):
            ok = False
    print("\nRESULT:", "ALL LAYOUT CHECKS PASSED" if ok else "LAYOUT CHECK FAILED")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
