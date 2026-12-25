#!/usr/bin/env python3
"""Validates the CAIRNX Phase-18 GPU drawlist batching semantics.

The Galaxy A15 run of Phase 17 rendered nxdk `triangle.xbe` correctly on the
Mali-G57 MC2 but at ~3.5 FPS: the guest draws its debug text as ~190-640
partial white CLEAR_SURFACE rectangles per frame, and Phase 17 issued one
scissored glClear (and one draw call per triangle) for every one of them.

Phase 18 merges adjacent same-state commands (`planGpuDrawBatches()` in
src/nv2a_gpu_drawlist.cpp, mirrored by GlesPgraphRenderer.java):

  * FullClear  - a whole-surface CLEAR whose colour is the full opaque colour
                 (or depth only) stays one fast full-surface glClear;
  * ClearQuads - adjacent CLEARs with identical (clearFlags, channelMask,
                 colour, depth) state become one vertex draw, six vertices
                 (two triangles -> the exact pixel rectangle x0..x1/y0..y1)
                 per merged clear, with the same colour mask / depth mask /
                 depth value and no scissor test;
  * Triangles  - adjacent TRIANGLEs with identical render state become one
                 vertex draw with three vertices per triangle.

This script simulates both executions in numpy on the fixed 640x480 target:

  * reference: one scissored clear per CLEAR command, one draw per TRIANGLE;
  * batched:   the Phase-18 batch plan executed as the GPU renderer does.

and asserts the colour and depth buffers are identical, so batching never
changes the picture or the command order. Synthetic drawlists cover the edge
cases; an optional CGD1 frame file (e.g. dumped from the native core's
Nv2aPgraph::serializeGpuDrawList) is replayed the same way. Texture sampling
is NEAREST in this simulation (batching never changes the sampling state,
which is part of the compared triangle state).

Usage:  python3 tools/verify_gpu_batch.py [frame.cgd1 ...]
Exit code 0 means every check passed.
"""

import struct
import sys

import numpy as np

WIDTH = 640
HEIGHT = 480

CMD_CLEAR = 1
CMD_TRIANGLE = 2

BATCH_FULL_CLEAR = "FullClear"
BATCH_CLEAR_QUADS = "ClearQuads"
BATCH_TRIANGLES = "Triangles"

EXTERNAL_TEXTURE = 0xFFFF


class Command:
    """One CGD1 drawlist command."""

    def __init__(self, kind, **fields):
        self.kind = kind
        self.__dict__.update(fields)

    def __repr__(self):
        return "Command(%s, %r)" % (self.kind, self.__dict__)


def parse_cgd1(data):
    """Parses one little-endian CGD1 frame; returns (textures, commands)."""
    if len(data) < 20:
        raise ValueError("stream shorter than the 20-byte header")
    magic, version, command_count, texture_count, _flags = struct.unpack_from("<IIIII", data, 0)
    if magic != 0x31444743 or version != 1:
        raise ValueError("bad CGD1 header (magic 0x%08X, version %d)" % (magic, version))
    if texture_count > 4:
        raise ValueError("texture count %d > 4" % texture_count)
    offset = 20
    textures = []
    for _ in range(texture_count):
        w, h = struct.unpack_from("<HH", data, offset)
        offset += 8
        size = w * h * 4
        if w == 0 or h == 0 or w > 512 or h > 512 or offset + size > len(data):
            raise ValueError("malformed texture snapshot")
        rgba = np.frombuffer(data, dtype=np.uint8, count=size, offset=offset).reshape(h, w, 4).astype(np.uint8).copy()
        textures.append((w, h, rgba))
        offset += size
    commands = []
    for _ in range(command_count):
        if offset + 4 > len(data):
            raise ValueError("truncated command header")
        kind, flags, color_mask, depth_func = struct.unpack_from("<BBBB", data, offset)
        if kind == CMD_CLEAR:
            if offset + 20 > len(data):
                raise ValueError("truncated CLEAR command")
            x0, y0, x1, y1 = struct.unpack_from("<HHHH", data, offset + 4)
            color, depth = struct.unpack_from("<If", data, offset + 12)
            offset += 20
            commands.append(Command(
                CMD_CLEAR, flags=flags, channel_mask=color_mask, x0=x0, y0=y0, x1=x1, y1=y1,
                color=color, depth=depth))
        elif kind == CMD_TRIANGLE:
            if offset + 124 > len(data):
                raise ValueError("truncated TRIANGLE command")
            clip_x0, clip_y0, clip_x1, clip_y1, texture_index, _pad = struct.unpack_from(
                "<HHHHHH", data, offset + 4)
            values = struct.unpack_from("<27f", data, offset + 16)
            offset += 124
            vertices = [values[i * 9:(i + 1) * 9] for i in range(3)]
            commands.append(Command(
                CMD_TRIANGLE, flags=flags, color_mask=color_mask, depth_func=depth_func,
                clip_x0=clip_x0, clip_y0=clip_y0, clip_x1=clip_x1, clip_y1=clip_y1,
                texture_index=texture_index, vertices=vertices))
        else:
            raise ValueError("unknown command type %d" % kind)
    return textures, commands


def make_clear(x0, y0, x1, y1, color=0xFFFFFFFF, depth=1.0, flags=1, channel_mask=0x0F):
    return Command(CMD_CLEAR, flags=flags, channel_mask=channel_mask, x0=x0, y0=y0, x1=x1,
                   y1=y1, color=color, depth=depth)


def make_triangle(offset_x, offset_y, z, color=(1.0, 0.5, 0.25), clip=(0, 0, WIDTH, HEIGHT),
                  flags=1, color_mask=7, depth_func=3, texture_index=EXTERNAL_TEXTURE,
                  uv=((0.0, 0.0), (1.0, 0.0), (0.0, 1.0)), size=100.0):
    vertices = []
    corners = ((0.0, 0.0), (size, 0.0), (0.0, size))
    for (dx, dy), (u, v) in zip(corners, uv):
        vertices.append((offset_x + dx, offset_y + dy, z, color[0], color[1], color[2], 1.0, u, v))
    return Command(CMD_TRIANGLE, flags=flags, color_mask=color_mask, depth_func=depth_func,
                   clip_x0=clip[0], clip_y0=clip[1], clip_x1=clip[2], clip_y1=clip[3],
                   texture_index=texture_index, vertices=vertices)


def is_noop(command):
    if command.kind == CMD_CLEAR:
        color = (command.flags & 1) != 0
        depth = (command.flags & 2) != 0
        return (not color and not depth) or command.x1 < command.x0 or command.y1 < command.y0
    return command.clip_x1 <= command.clip_x0 or command.clip_y1 <= command.clip_y0


def plan_batches(commands):
    """Mirror of planGpuDrawBatches() / GlesPgraphRenderer batching rules."""
    batches = []
    for command in commands:
        if is_noop(command):
            continue
        if command.kind == CMD_CLEAR:
            clear_color = (command.flags & 1) != 0
            full_surface = command.x0 == 0 and command.y0 == 0 and \
                command.x1 >= WIDTH - 1 and command.y1 >= HEIGHT - 1
            if full_surface and (not clear_color or (command.channel_mask & 7) == 7):
                batches.append({"kind": BATCH_FULL_CLEAR, "commands": [command]})
                continue
            if batches and batches[-1]["kind"] == BATCH_CLEAR_QUADS:
                first = batches[-1]["commands"][0]
                if (first.flags == command.flags and first.channel_mask == command.channel_mask
                        and first.color == command.color
                        and struct.pack("<f", first.depth) == struct.pack("<f", command.depth)):
                    batches[-1]["commands"].append(command)
                    continue
            batches.append({"kind": BATCH_CLEAR_QUADS, "commands": [command]})
        else:
            if batches and batches[-1]["kind"] == BATCH_TRIANGLES:
                first = batches[-1]["commands"][0]
                if (first.flags == command.flags and first.color_mask == command.color_mask
                        and first.depth_func == command.depth_func
                        and first.clip_x0 == command.clip_x0 and first.clip_y0 == command.clip_y0
                        and first.clip_x1 == command.clip_x1 and first.clip_y1 == command.clip_y1
                        and first.texture_index == command.texture_index):
                    batches[-1]["commands"].append(command)
                    continue
            batches.append({"kind": BATCH_TRIANGLES, "commands": [command]})
    return batches


def clear_channels(color, channel_mask, target):
    """Writes the selected RGB channels of an ARGB clear colour into target[..., :3]."""
    for channel in range(3):
        if channel_mask & (1 << channel):
            value = (color >> (16 - 8 * channel)) & 0xFF
            target[..., channel] = value


def draw_triangle(color, depth, command, textures):
    """Rasterises one screen-space triangle (top-left origin, pixel centres)."""
    v = command.vertices
    ax, ay = v[0][0], v[0][1]
    bx, by = v[1][0], v[1][1]
    cx, cy = v[2][0], v[2][1]
    area = (bx - ax) * (cy - ay) - (by - ay) * (cx - ax)
    if abs(area) < 1e-9:
        return
    min_x = max(command.clip_x0, int(np.floor(min(ax, bx, cx))))
    max_x = min(command.clip_x1 - 1, int(np.ceil(max(ax, bx, cx))) - 1)
    min_y = max(command.clip_y0, int(np.floor(min(ay, by, cy))))
    max_y = min(command.clip_y1 - 1, int(np.ceil(max(ay, by, cy))) - 1)
    if min_x > max_x or min_y > max_y:
        return
    px, py = np.meshgrid(np.arange(min_x, max_x + 1) + 0.5, np.arange(min_y, max_y + 1) + 0.5)
    w0 = (cx - bx) * (py - by) - (cy - by) * (px - bx)
    w1 = (ax - cx) * (py - cy) - (ay - cy) * (px - cx)
    w2 = (bx - ax) * (py - ay) - (by - ay) * (px - ax)
    if area > 0:
        covered = (w0 >= 0) & (w1 >= 0) & (w2 >= 0)
    else:
        covered = (w0 <= 0) & (w1 <= 0) & (w2 <= 0)
    if not covered.any():
        return
    l0 = w0 / area
    l1 = w1 / area
    l2 = w2 / area
    r = l0 * v[0][3] + l1 * v[1][3] + l2 * v[2][3]
    g = l0 * v[0][4] + l1 * v[1][4] + l2 * v[2][4]
    b = l0 * v[0][5] + l1 * v[1][5] + l2 * v[2][5]
    has_texture = (command.flags & 8) != 0 and command.texture_index < len(textures)
    if has_texture:
        tw, th, texels = textures[command.texture_index]
        u = l0 * v[0][7] + l1 * v[1][7] + l2 * v[2][7]
        tv = l0 * v[0][8] + l1 * v[1][8] + l2 * v[2][8]
        tx = np.clip((np.clip(u, 0.0, 0.999999) * tw).astype(int), 0, tw - 1)
        ty = np.clip((np.clip(tv, 0.0, 0.999999) * th).astype(int), 0, th - 1)
        texel = texels[ty, tx].astype(np.float64) / 255.0
        r = r * texel[..., 0]
        g = g * texel[..., 1]
        b = b * texel[..., 2]
    z = l0 * v[0][2] + l1 * v[1][2] + l2 * v[2][2]
    passed = covered.copy()
    depth_test = (command.flags & 1) != 0
    depth_write = (command.flags & 2) != 0
    if depth_test:
        sub_depth = depth[min_y:max_y + 1, min_x:max_x + 1]
        func = command.depth_func & 7
        compare = {
            0: np.zeros_like(z, dtype=bool),
            1: z < sub_depth,
            2: z == sub_depth,
            3: z <= sub_depth,
            4: z > sub_depth,
            5: z != sub_depth,
            6: z >= sub_depth,
            7: np.ones_like(z, dtype=bool),
        }[func]
        passed = passed & compare
        if depth_write:
            sub_depth[passed] = z[passed].astype(np.float32)
    rgb = np.stack([np.clip(r, 0.0, 1.0), np.clip(g, 0.0, 1.0), np.clip(b, 0.0, 1.0)], axis=-1)
    rgb_u8 = np.rint(rgb * 255.0).astype(np.uint8)
    sub_color = color[min_y:max_y + 1, min_x:max_x + 1]
    for channel in range(3):
        if command.color_mask & (1 << channel):
            sub_color[..., channel][passed] = rgb_u8[..., channel][passed]


def execute_reference(commands, textures):
    """Phase-17 execution: one scissored clear + one draw per command."""
    color = np.zeros((HEIGHT, WIDTH, 3), dtype=np.uint8)
    depth = np.ones((HEIGHT, WIDTH), dtype=np.float32)
    for command in commands:
        if is_noop(command):
            continue
        if command.kind == CMD_CLEAR:
            region_color = color[command.y0:command.y1 + 1, command.x0:command.x1 + 1]
            region_depth = depth[command.y0:command.y1 + 1, command.x0:command.x1 + 1]
            if command.flags & 1:
                clear_channels(command.color, command.channel_mask, region_color)
            if command.flags & 2:
                region_depth[:] = np.float32(command.depth)
        else:
            draw_triangle(color, depth, command, textures)
    return color, depth


def execute_batched(batches, textures):
    """Phase-18 execution: FullClear glClear, ClearQuads quads, Triangles draws."""
    color = np.zeros((HEIGHT, WIDTH, 3), dtype=np.uint8)
    depth = np.ones((HEIGHT, WIDTH), dtype=np.float32)
    for batch in batches:
        if batch["kind"] == BATCH_FULL_CLEAR:
            command = batch["commands"][0]
            if command.flags & 1:
                clear_channels(command.color, command.channel_mask, color)
            if command.flags & 2:
                depth[:] = np.float32(command.depth)
        elif batch["kind"] == BATCH_CLEAR_QUADS:
            first = batch["commands"][0]
            clear_color = (first.flags & 1) != 0
            clear_depth = (first.flags & 2) != 0
            for command in batch["commands"]:
                # The quad covers pixel centres x0..x1 / y0..y1 exactly.
                x0 = max(0, command.x0)
                x1 = min(WIDTH - 1, command.x1) + 1
                y0 = max(0, command.y0)
                y1 = min(HEIGHT - 1, command.y1) + 1
                if x1 <= x0 or y1 <= y0:
                    continue
                if clear_color:
                    clear_channels(first.color, first.channel_mask, color[y0:y1, x0:x1])
                if clear_depth:
                    # Depth test GL_ALWAYS + depth mask: unconditional depth write.
                    depth[y0:y1, x0:x1] = np.float32(first.depth)
        else:
            for command in batch["commands"]:
                draw_triangle(color, depth, command, textures)
    return color, depth


def run_case(name, commands, textures=()):
    """Compares reference vs batched execution for one drawlist."""
    reference_color, reference_depth = execute_reference(commands, textures)
    batches = plan_batches(commands)
    batched_color, batched_depth = execute_batched(batches, textures)
    color_equal = np.array_equal(reference_color, batched_color)
    depth_equal = np.array_equal(reference_depth.view(np.uint32), batched_depth.view(np.uint32))
    draw_calls = len(batches)
    print("  %-34s cmds=%4d batches=%3d (FullClear=%d ClearQuads=%d Triangles=%d) %s" % (
        name, len(commands), draw_calls,
        sum(1 for b in batches if b["kind"] == BATCH_FULL_CLEAR),
        sum(1 for b in batches if b["kind"] == BATCH_CLEAR_QUADS),
        sum(1 for b in batches if b["kind"] == BATCH_TRIANGLES),
        "OK" if color_equal and depth_equal else "MISMATCH"))
    return color_equal and depth_equal, reference_color, reference_depth, batches


def synthetic_cases():
    """Yield (name, commands, textures, expected_batch_count_or_None)."""
    white = 0xFFFFFFFF
    # 1) nxdk-style glyph run: many white partial clears -> one quad batch.
    glyphs = [make_clear(8 + (i % 20) * 12, 8 + (i // 20) * 14,
                         13 + (i % 20) * 12, 17 + (i // 20) * 14) for i in range(40)]
    yield "glyph run (40 white clears)", glyphs, (), 1

    # 2) state changes split clear runs.
    split = [
        make_clear(0, 0, 9, 9, white), make_clear(0, 10, 9, 19, white),
        make_clear(0, 20, 9, 29, 0xFF00FF00),
        make_clear(0, 30, 9, 39, 0xFF00FF00, channel_mask=0x07),
        make_clear(0, 40, 9, 49, 0xFF00FF00, flags=3, channel_mask=0x07),
        make_clear(0, 50, 9, 59, 0xFF00FF00, depth=0.5, flags=3, channel_mask=0x07),
        make_clear(0, 60, 9, 69, 0xFF00FF00, depth=0.5, flags=3, channel_mask=0x07),
        make_clear(0, 70, 9, 79, 0xFF00FF00, depth=0.5, flags=2, channel_mask=0x07),
    ]
    yield "clear state splits", split, (), 6

    # 3) full-surface fast clear + quads + partial channel mask quad.
    mixed = [
        make_clear(0, 0, 639, 479, 0xFF102030, depth=1.0, flags=3),
        make_clear(10, 10, 20, 20, white), make_clear(30, 10, 40, 20, white),
        make_clear(0, 0, 639, 479, 0xFF000000, depth=0.0, flags=1),
        make_clear(0, 0, 639, 479, 0xFF000000, depth=0.25, flags=2, channel_mask=0x00),
        make_clear(0, 0, 639, 479, 0xFF445566, channel_mask=0x01),
        make_clear(100, 100, 199, 199, 0x00FF0000, channel_mask=0x01),
    ]
    yield "full clear fast path + masks", mixed, (), 6

    # 4) clear -> triangle -> clear order: the later clear must cover the triangle.
    order = [
        make_clear(0, 0, 639, 479, 0xFF000000, flags=3),
        make_clear(10, 10, 19, 19, white), make_clear(30, 10, 39, 19, white),
        make_triangle(0.0, 0.0, 0.5, color=(1.0, 0.0, 0.0), flags=0, color_mask=7),
        make_clear(50, 50, 99, 99, white),
        make_clear(110, 50, 159, 99, white),
        make_triangle(200.0, 0.0, 0.5, color=(0.0, 0.0, 1.0), flags=0, color_mask=7),
        make_triangle(300.0, 0.0, 0.5, color=(0.0, 1.0, 0.0), flags=0, color_mask=7),
    ]
    yield "clear/triangle order", order, (), 5

    # 5) depth test across batched depth clears and triangles.
    depth_case = [
        make_clear(0, 0, 639, 479, 0xFF000000, depth=1.0, flags=3),
        make_clear(0, 0, 639, 479, 0xFF000000, depth=0.5, flags=2, channel_mask=0x00),
        make_triangle(0.0, 0.0, 0.75, color=(1.0, 0.0, 0.0), flags=3, depth_func=3),
        make_triangle(100.0, 0.0, 0.25, color=(0.0, 1.0, 0.0), flags=3, depth_func=3),
        make_clear(0, 0, 639, 479, 0xFF000000, depth=1.0, flags=2, channel_mask=0x00),
        make_triangle(200.0, 0.0, 0.75, color=(0.0, 0.0, 1.0), flags=3, depth_func=3),
        make_triangle(300.0, 0.0, 0.75, color=(1.0, 1.0, 0.0), flags=3, depth_func=3),
    ]
    yield "depth test + batched depth clears", depth_case, (), 5

    # 6) textured triangles (one 4x4 RGBA texture, two triangles = one quad).
    texture_pixels = np.arange(4 * 4 * 4, dtype=np.uint8).reshape(4, 4, 4) * 3
    textures = ((4, 4, texture_pixels.copy()),)
    uv = ((0.0, 0.0), (1.0, 0.0), (0.0, 1.0))
    textured = [
        make_clear(0, 0, 639, 479, 0xFF202020, flags=3),
        make_triangle(20.0, 20.0, 0.5, color=(1.0, 1.0, 1.0), flags=1 | 8, color_mask=7,
                      texture_index=0, uv=uv),
        make_triangle(20.0, 20.0, 0.5, color=(1.0, 1.0, 1.0), flags=1 | 8, color_mask=7,
                      texture_index=0, uv=uv),
        make_triangle(200.0, 20.0, 0.5, color=(1.0, 1.0, 1.0), flags=1 | 8, color_mask=7,
                      texture_index=0, uv=uv),
    ]
    yield "textured triangle batch", textured, textures, 2

    # 7) no-op commands are transparent and do not break a run.
    noops = [
        make_clear(10, 10, 19, 19, white),
        make_clear(10, 20, 19, 29, 0xFF000000, flags=0),
        make_clear(20, 10, 14, 10, white),
        make_clear(30, 10, 39, 19, white),
        make_triangle(0.0, 0.0, 0.5, flags=0),
        make_triangle(100.0, 0.0, 0.5, flags=0, clip=(640, 0, 640, 480)),
        make_triangle(200.0, 0.0, 0.5, flags=0),
    ]
    yield "no-op commands", noops, (), 2


def main(argv):
    ok = True
    print("CGD1 batched vs reference execution check (640x480 colour + depth):")
    order_color = None
    for name, commands, textures, expected_batches in synthetic_cases():
        passed, reference_color, _, batches = run_case(name, commands, textures)
        ok = ok and passed
        if name == "clear/triangle order":
            order_color = reference_color
        if expected_batches is not None and len(batches) != expected_batches:
            print("    FAIL: expected %d batches, got %d" % (expected_batches, len(batches)))
            ok = False

    # Order spot checks: the triangle drawn after the glyph clears covers them,
    # the clear drawn after the triangle covers it again, and the merged
    # triangle batch keeps blue/green triangles in stream order.
    if order_color is None or not (
            tuple(order_color[16, 16]) == (255, 0, 0)
            and tuple(order_color[60, 60]) == (255, 255, 255)
            and tuple(order_color[60, 130]) == (255, 255, 255)
            and tuple(order_color[20, 230]) == (0, 0, 255)
            and tuple(order_color[20, 330]) == (0, 255, 0)):
        print("    FAIL: order spot check (later clear/triangle must overwrite earlier ones)")
        ok = False

    for path in argv[1:]:
        with open(path, "rb") as handle:
            data = handle.read()
        textures, commands = parse_cgd1(data)
        print("CGD1 frame %s: %d bytes, %d textures, %d commands" % (
            path, len(data), len(textures), len(commands)))
        passed, _, _, batches = run_case("frame replay", commands, textures)
        ok = ok and passed
        if batches:
            merged = sum(len(b["commands"]) for b in batches if b["kind"] != BATCH_FULL_CLEAR)
            print("    collapsed %d non-fullscreen commands into %d batched draws" % (
                merged, sum(1 for b in batches if b["kind"] != BATCH_FULL_CLEAR)))

    print("verify_gpu_batch: %s" % ("all checks passed" if ok else "FAILED"))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv))
