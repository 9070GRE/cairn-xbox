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
  * batched:   the Phase-18/19 batch plan executed as the GPU renderer does.

and asserts the colour and depth buffers are identical, so batching never
changes the picture or the command order. Synthetic drawlists cover the edge
cases; an optional CGD1 frame file (e.g. dumped from the native core's
Nv2aPgraph::serializeGpuDrawList) is replayed the same way. Texture sampling
is NEAREST in this simulation (batching never changes the sampling state,
which is part of the compared triangle state).

Phase 19 adds two more checks:

  * triangle flag bit 4 (0x10) = texture replace (register-combiner replace):
    texture 0 replaces the vertex colour instead of multiplying it, while
    triangles that differ only in that bit stay in separate batches;
  * orientation: the exact FBO texture row order produced by the
    GlesPgraphRenderer vertex shader (`aPos.y / uViewport.y * 2.0 - 1.0` ->
    guest row y == FBO row y == texture row y) and the GlesPresenter UV
    sampling (screen top -> v = 0) are modelled, asserting that the top-left
    pixel stays top-left for both an nxdk triangle.xbe-like draw and a
    CAIRNX-3D-Demo.xbe-like textured quad, and that the Java shader source in
    this repository still carries those formulas.

Usage:  python3 tools/verify_gpu_batch.py [frame.cgd1 ...]
Exit code 0 means every check passed.
"""

import math
import os
import re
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
            clip_x0, clip_y0, clip_x1, clip_y1, texture_index, blend_factors = struct.unpack_from(
                "<HHHHHH", data, offset + 4)
            values = struct.unpack_from("<27f", data, offset + 16)
            offset += 124
            vertices = [values[i * 9:(i + 1) * 9] for i in range(3)]
            # Phase 20: flag bit5 = alpha blending; the reserved u16 at +14
            # carries the source (low nibble) and destination (high nibble)
            # blend factor codes.
            commands.append(Command(
                CMD_TRIANGLE, flags=flags, color_mask=color_mask, depth_func=depth_func,
                clip_x0=clip_x0, clip_y0=clip_y0, clip_x1=clip_x1, clip_y1=clip_y1,
                texture_index=texture_index,
                blend_src_factor=(blend_factors & 0xF) if (flags & 32) else 1,
                blend_dst_factor=((blend_factors >> 4) & 0xF) if (flags & 32) else 0,
                vertices=vertices))
        else:
            raise ValueError("unknown command type %d" % kind)
    return textures, commands


def make_clear(x0, y0, x1, y1, color=0xFFFFFFFF, depth=1.0, flags=1, channel_mask=0x0F):
    return Command(CMD_CLEAR, flags=flags, channel_mask=channel_mask, x0=x0, y0=y0, x1=x1,
                   y1=y1, color=color, depth=depth)


def make_triangle(offset_x, offset_y, z, color=(1.0, 0.5, 0.25), clip=(0, 0, WIDTH, HEIGHT),
                  flags=1, color_mask=7, depth_func=3, texture_index=EXTERNAL_TEXTURE,
                  uv=((0.0, 0.0), (1.0, 0.0), (0.0, 1.0)), size=100.0,
                  alpha=1.0, blend_src_factor=None, blend_dst_factor=None):
    vertices = []
    corners = ((0.0, 0.0), (size, 0.0), (0.0, size))
    for (dx, dy), (u, v) in zip(corners, uv):
        vertices.append((offset_x + dx, offset_y + dy, z, color[0], color[1], color[2], alpha, u, v))
    command = Command(CMD_TRIANGLE, flags=flags, color_mask=color_mask, depth_func=depth_func,
                      clip_x0=clip[0], clip_y0=clip[1], clip_x1=clip[2], clip_y1=clip[3],
                      texture_index=texture_index, vertices=vertices)
    # Phase 20: alpha blending (flag bit5 + factor codes 0..10).
    command.blend_src_factor = 1
    command.blend_dst_factor = 0
    if blend_src_factor is not None or blend_dst_factor is not None:
        command.flags = flags | 32
        command.blend_src_factor = 4 if blend_src_factor is None else blend_src_factor
        command.blend_dst_factor = 5 if blend_dst_factor is None else blend_dst_factor
    return command


def blend_factor(code, src, dst, sa, da):
    """Phase 20 blend factor code (mirrors nv2aBlendFactorValue / glBlendFunc)."""
    if code == 0:
        return 0.0
    if code == 1:
        return 1.0
    if code == 2:
        return src
    if code == 3:
        return 1.0 - src
    if code == 4:
        return sa
    if code == 5:
        return 1.0 - sa
    if code == 6:
        return da
    if code == 7:
        return 1.0 - da
    if code == 8:
        return dst
    if code == 9:
        return 1.0 - dst
    if code == 10:
        return np.minimum(sa, da)
    raise ValueError("unsupported blend factor code %d" % code)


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
                        and first.texture_index == command.texture_index
                        and getattr(first, "blend_src_factor", 1) == getattr(command, "blend_src_factor", 1)
                        and getattr(first, "blend_dst_factor", 0) == getattr(command, "blend_dst_factor", 0)):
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
        if command.flags & 16:
            # Phase 19 bit4: register-combiner texture replace -> texel only.
            r = texel[..., 0].copy()
            g = texel[..., 1].copy()
            b = texel[..., 2].copy()
        else:
            # Legacy / register-combiner modulate -> vertex colour x texel.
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
    # Phase 20: alpha blending (flag bit5). src alpha = interpolated vertex
    # alpha (vColor.a), dst alpha = 1.0 (opaque destination), ADD equation:
    # result = clamp(src * srcFactor + dst * dstFactor), same as
    # nv2aBlendChannel() in the CPU rasteriser and glBlendFunc in GLES.
    if command.flags & 32:
        al = l0 * v[0][6] + l1 * v[1][6] + l2 * v[2][6]
        sa = np.clip(al, 0.0, 1.0)
        dst_region = color[min_y:max_y + 1, min_x:max_x + 1].astype(np.float64) / 255.0
        src_rgb = np.stack([np.clip(r, 0.0, 1.0), np.clip(g, 0.0, 1.0), np.clip(b, 0.0, 1.0)], axis=-1)
        src_factor = getattr(command, "blend_src_factor", 1)
        dst_factor = getattr(command, "blend_dst_factor", 0)
        blended = np.empty_like(src_rgb)
        for channel in range(3):
            s = src_rgb[..., channel]
            d = dst_region[..., channel]
            sf = blend_factor(src_factor, s, d, sa, 1.0)
            df = blend_factor(dst_factor, s, d, sa, 1.0)
            blended[..., channel] = np.clip(s * sf + d * df, 0.0, 1.0)
        rgb = blended
    else:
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

    # 8) Phase 19: texture replace (flag bit4) splits batches and draws texel only.
    texture_pixels = np.arange(4 * 4 * 4, dtype=np.uint8).reshape(4, 4, 4) * 3
    textures = ((4, 4, texture_pixels.copy()),)
    uv = ((0.0, 0.0), (1.0, 0.0), (0.0, 1.0))
    modulate_flags = 1 | 8
    replace_flags = 1 | 8 | 16
    replace_case = [
        make_clear(0, 0, 639, 479, 0xFF202020, flags=3),
        # Two modulate triangles (same state -> 1 batch), then two replace
        # triangles (same state -> 1 batch), then one modulate again (1 batch).
        make_triangle(20.0, 20.0, 0.5, color=(1.0, 1.0, 1.0), flags=modulate_flags,
                      texture_index=0, uv=uv),
        make_triangle(120.0, 20.0, 0.5, color=(1.0, 1.0, 1.0), flags=modulate_flags,
                      texture_index=0, uv=uv),
        make_triangle(20.0, 120.0, 0.5, color=(1.0, 0.5, 0.25), flags=replace_flags,
                      texture_index=0, uv=uv),
        make_triangle(120.0, 120.0, 0.5, color=(1.0, 0.5, 0.25), flags=replace_flags,
                      texture_index=0, uv=uv),
        make_triangle(220.0, 20.0, 0.5, color=(1.0, 1.0, 1.0), flags=modulate_flags,
                      texture_index=0, uv=uv),
    ]
    yield "texture replace bit splits batches", replace_case, textures, 4

    # 9) Phase 20: alpha blending (flag bit5 + factor nibbles in the reserved
    #    u16). A 50% red triangle over a blue clear gives (128, 0, 128); a
    #    blended triangle is not merged with an unblended one because the blend
    #    state is part of the triangle batch key.
    blend_case = [
        make_clear(0, 0, 639, 479, 0xFF0000FF, flags=3),
        make_triangle(0.0, 0.0, 0.5, color=(1.0, 0.0, 0.0), flags=0, alpha=0.5,
                      blend_src_factor=4, blend_dst_factor=5),
        make_triangle(200.0, 0.0, 0.5, color=(1.0, 0.0, 0.0), flags=0, alpha=0.5,
                      blend_src_factor=4, blend_dst_factor=5),
        make_triangle(400.0, 0.0, 0.5, color=(1.0, 0.0, 0.0), flags=0, alpha=0.5),
    ]
    yield "alpha blend (SRC_ALPHA / ONE_MINUS_SRC_ALPHA)", blend_case, (), 3


def guest_y_to_ndc(guest_y):
    """GlesPgraphRenderer VERTEX_SHADER (Phase 19):
    gl_Position.y = aPos.y / uViewport.y * 2.0 - 1.0 (no `1.0 -` flip)."""
    return guest_y / float(HEIGHT) * 2.0 - 1.0


def ndc_y_to_fbo_row(ndc_y):
    """GL viewport transform: window_y = (ndc_y + 1) * height / 2.
    GL / FBO / texture row 0 is window y 0 (texture v = 0)."""
    return int(math.floor((ndc_y + 1.0) * 0.5 * HEIGHT))


def guest_frame_to_fbo(guest_rows):
    """Moves every guest pixel centre (x+0.5, y+0.5) through the Phase-19
    vertex shader into the FBO: guest row y -> NDC y -> GL row (== texture row,
    texture v = (row + 0.5) / HEIGHT)."""
    fbo = np.zeros_like(guest_rows)
    for gy in range(HEIGHT):
        row = ndc_y_to_fbo_row(guest_y_to_ndc(gy + 0.5))
        if 0 <= row < HEIGHT:
            fbo[row] = guest_rows[gy]
    return fbo


def present_fbo_texture(fbo_rows):
    """GlesPresenter: the quad's top vertices (NDC y = +1) use UV v = 0 and the
    bottom vertices v = 1; NEAREST sampling of texture row r = floor(v * H).
    Returns the screen rows, screen row 0 = top."""
    screen = np.zeros_like(fbo_rows)
    for s in range(HEIGHT):
        v = (s + 0.5) / HEIGHT
        row = min(HEIGHT - 1, int(v * HEIGHT))
        screen[s] = fbo_rows[row]
    return screen


def present_cpu_frame(cpu_rows):
    """CPU path: the native frame buffer row 0 (guest top row) is uploaded with
    glTexSubImage2D row 0 first -> texture row 0, sampled with the same UVs."""
    return present_fbo_texture(cpu_rows)


def check_orientation():
    """Phase 19: top-left stays top-left through FBO + presenter for both the
    nxdk triangle.xbe-like draw and the CAIRNX-3D-Demo.xbe-like textured quad."""
    ok = True
    # The mapping itself is the identity: guest row y -> FBO row y.
    mapping_identity = all(ndc_y_to_fbo_row(guest_y_to_ndc(y + 0.5)) == y for y in range(HEIGHT))
    print("  guest row -> FBO row identity: %s (y=0 -> row %d, y=479 -> row %d)" % (
        "OK" if mapping_identity else "FAIL",
        ndc_y_to_fbo_row(guest_y_to_ndc(0.5)), ndc_y_to_fbo_row(guest_y_to_ndc(479.5))))
    ok = ok and mapping_identity

    # Case A: nxdk sample-triangle style - RGB gradient triangle, apex at top.
    triangle_draw = [
        make_clear(0, 0, 639, 479, 0xFF10203F, depth=1.0, flags=3),
        Command(CMD_TRIANGLE, flags=1, color_mask=7, depth_func=3,
                clip_x0=0, clip_y0=0, clip_x1=WIDTH, clip_y1=HEIGHT,
                texture_index=EXTERNAL_TEXTURE,
                vertices=[
                    (320.0, 80.0, 0.5, 0.0, 1.0, 0.0, 1.0, 0.0, 0.0),   # top: green
                    (80.0, 400.0, 0.5, 1.0, 0.0, 0.0, 1.0, 0.0, 0.0),   # bottom-left: red
                    (560.0, 400.0, 0.5, 0.0, 0.0, 1.0, 1.0, 0.0, 0.0),  # bottom-right: blue
                ]),
    ]
    guest_color, _ = execute_reference(triangle_draw, ())
    batched_color, _ = execute_batched(plan_batches(triangle_draw), ())
    fbo = guest_frame_to_fbo(batched_color)
    screen = present_fbo_texture(fbo)
    cpu_screen = present_cpu_frame(guest_color)
    apex = screen[110, 320]      # just below the top vertex
    lower_left = screen[390, 110]
    lower_right = screen[390, 540]
    sample_ok = (np.array_equal(screen, cpu_screen)
                 and int(apex[1]) > 200 and int(apex[0]) < 80 and int(apex[2]) < 80
                 and int(lower_left[0]) > 200 and int(lower_left[1]) < 80 and int(lower_left[2]) < 80
                 and int(lower_right[2]) > 200 and int(lower_right[0]) < 80 and int(lower_right[1]) < 80)
    # A vertically flipped presenter (the Phase-18 bug) must fail these checks.
    flipped = present_fbo_texture(fbo[::-1])
    flipped_would_fail = int(flipped[110, 320][1]) <= 200
    print("  triangle.xbe-style orientation: apex@g=OK(110,320)=%s, lower-left r=%s, lower-right b=%s, screen==CPU: %s -> %s" % (
        tuple(int(v) for v in apex), tuple(int(v) for v in lower_left),
        tuple(int(v) for v in lower_right), np.array_equal(screen, cpu_screen),
        "OK" if (sample_ok and flipped_would_fail) else "FAIL"))
    ok = ok and sample_ok and flipped_would_fail

    # Case B: CAIRNX-3D-Demo.xbe textured QUADS quad 440..600 x 40..200,
    # uv (0,0) at the top-left vertex, (1,1) at the bottom-right vertex.
    texture_pixels = np.zeros((4, 4, 4), dtype=np.uint8)
    texture_pixels[:, :, 3] = 255
    texture_pixels[0, :, :3] = (255, 0, 0)   # texture row 0 (v = 0) is red
    texture_pixels[1, :, :3] = (0, 255, 0)
    texture_pixels[2, :, :3] = (0, 0, 255)
    texture_pixels[3, :, :3] = (255, 255, 255)  # texture row 3 (v = 1) is white
    textures = ((4, 4, texture_pixels.copy()),)
    quad = [
        make_clear(0, 0, 639, 479, 0xFF10203F, depth=1.0, flags=3),
        make_triangle(440.0, 40.0, 0.5, color=(1.0, 1.0, 1.0), flags=1 | 8,
                      texture_index=0, uv=((0.0, 0.0), (1.0, 0.0), (0.0, 1.0)), size=160.0),
        make_triangle(440.0, 40.0, 0.5, color=(1.0, 1.0, 1.0), flags=1 | 8,
                      texture_index=0, uv=((1.0, 0.0), (1.0, 1.0), (0.0, 1.0)), size=160.0),
    ]
    # Build the second triangle explicitly: vertices (600,40) uv(1,0), (600,200)
    # uv(1,1), (440,200) uv(0,1).
    quad[2] = Command(CMD_TRIANGLE, flags=1 | 8, color_mask=7, depth_func=3,
                      clip_x0=0, clip_y0=0, clip_x1=WIDTH, clip_y1=HEIGHT,
                      texture_index=0,
                      vertices=[
                          (600.0, 40.0, 0.5, 1.0, 1.0, 1.0, 1.0, 1.0, 0.0),
                          (600.0, 200.0, 0.5, 1.0, 1.0, 1.0, 1.0, 1.0, 1.0),
                          (440.0, 200.0, 0.5, 1.0, 1.0, 1.0, 1.0, 0.0, 1.0),
                      ])
    guest_color, _ = execute_reference(quad, textures)
    batched_color, _ = execute_batched(plan_batches(quad), textures)
    screen = present_fbo_texture(guest_frame_to_fbo(batched_color))
    cpu_screen = present_cpu_frame(guest_color)
    top_left = screen[45, 445]       # top-left of the quad -> texture row 0 (red)
    bottom_right = screen[195, 595]  # bottom-right -> texture row 3 (white)
    quad_ok = (np.array_equal(screen, cpu_screen)
               and int(top_left[0]) > 240 and int(top_left[1]) < 20 and int(top_left[2]) < 20
               and int(bottom_right[0]) > 240 and int(bottom_right[1]) > 240 and int(bottom_right[2]) > 240)
    flipped = present_fbo_texture(guest_frame_to_fbo(batched_color)[::-1])
    # A flipped presenter would show background/white at the quad's top-left,
    # never the red texture row 0.
    flipped_would_fail = int(flipped[45, 445][0]) < 200
    print("  3D-Demo textured quad orientation: top-left=%s (expect red), bottom-right=%s (expect white), screen==CPU: %s -> %s" % (
        tuple(int(v) for v in top_left), tuple(int(v) for v in bottom_right),
        np.array_equal(screen, cpu_screen), "OK" if (quad_ok and flipped_would_fail) else "FAIL"))
    ok = ok and quad_ok and flipped_would_fail

    # Static source check: the Java shaders must keep the exact formulas.
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    renderer_path = os.path.join(root, "app", "src", "main", "java", "org", "cairn", "xbox", "GlesPgraphRenderer.java")
    presenter_path = os.path.join(root, "app", "src", "main", "java", "org", "cairn", "xbox", "GlesPresenter.java")
    renderer_src = open(renderer_path, encoding="utf-8").read()
    presenter_src = open(presenter_path, encoding="utf-8").read()
    source_checks = [
        ("renderer vertex shader y -> NDC", "aPos.y / uViewport.y * 2.0 - 1.0" in renderer_src),
        ("renderer has no flipped y", "1.0 - aPos.y" not in renderer_src),
        ("renderer scissor uses clipY0", "glScissor(batchClipX0, batchClipY0," in renderer_src),
        ("renderer has no HEIGHT - clipY1", "HEIGHT - batchClipY1" not in renderer_src),
        ("renderer fragment has replace mode", "if (uTexMode == 2)" in renderer_src),
        ("presenter top row samples v=0", "vec2(0.0, 0.0), vec2(1.0, 0.0)" in presenter_src),
    ]
    for label, passed in source_checks:
        print("  source check %-34s %s" % (label, "OK" if passed else "FAIL"))
        ok = ok and passed
    return ok


def check_hotfix_contract():
    """Phase 19 hotfix static contract: 4096-command cap, bounded Java VBO with
    split batches, transient overflow/bufsize recovery and fallback reasons."""
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    java_dir = os.path.join(root, "app", "src", "main", "java", "org", "cairn", "xbox")
    renderer_src = open(os.path.join(java_dir, "GlesPgraphRenderer.java"), encoding="utf-8").read()
    player_src = open(os.path.join(java_dir, "PlayerActivity.java"), encoding="utf-8").read()
    bridge_src = open(os.path.join(java_dir, "NativeBridge.java"), encoding="utf-8").read()
    header_src = open(os.path.join(root, "include", "cairn", "nv2a_pgraph.hpp"), encoding="utf-8").read()
    runtime_src = open(os.path.join(root, "src", "runtime.cpp"), encoding="utf-8").read()
    worst_case = 20 + 4096 * 124 + 4 * 8 + 2 * 1024 * 1024  # nv2aGpuDrawWorstCaseSerializedBytes()
    max_buffer = 3 * 1024 * 1024
    # Java MAX_BATCH_VERTICES (6144 = 1024 clear quads) splits a long
    # same-state run into consecutive draws instead of sizing the VBO for
    # 4096 quads; every split draw keeps <= 6144 vertices and the total count.
    run_clears = 4096
    quads_per_draw = 6144 // 6
    split_draws = (run_clears + quads_per_draw - 1) // quads_per_draw
    split_ok = split_draws == 4 and split_draws * quads_per_draw >= run_clears and 6144 * 36 == 221184
    checks = [
        ("native cap 4096", "kNv2aGpuDrawMaxCommands = 4096U" in header_src),
        ("native worst-case fits 3 MiB", worst_case <= max_buffer and worst_case == 2605108),
        ("native pull codes -2..-7", all(code in header_src for code in (
            "Overflow = -2", "BufferTooSmall = -3", "Readback = -4", "Combiner = -5",
            "Texture = -6", "Primitive = -7"))),
        ("reason names", all(name in header_src for name in (
            '"overflow"', '"bufsize"', '"readback"', '"combiner"', '"texture"', '"prim"', '"off"'))),
        ("runtime checks failure before offload gate",
         runtime_src.index("if (impl_->pgraph.gpuDrawListFailed()) {")
         < runtime_src.index("if (!impl_->pgraph.gpuDrawOffload()) {")),
        ("runtime bufsize keeps list", ("gpuDrawListSerializedSize() > capacity" in runtime_src
                                         or "gpuReadyFrameSerializedSize() > capacity" in runtime_src)
         and "GpuDrawPullResult::BufferTooSmall" in runtime_src),
        ("java MAX_COMMANDS 4096", "private static final int MAX_COMMANDS = 4096;" in renderer_src),
        ("java VBO stays 6144 verts", "private static final int MAX_BATCH_VERTICES = 6144;" in renderer_src
         and "MAX_COMMANDS * 6" not in renderer_src),
        ("java split clear batch", re.search(r"flushBatch\(\);\s*beginBatch\(BATCH_CLEAR_QUADS\);", renderer_src) is not None),
        ("java split triangle batch", re.search(r"flushBatch\(\);\s*beginBatch\(BATCH_TRIANGLES\);", renderer_src) is not None),
        ("java no batch overflow returns", "clear batch overflow" not in renderer_src
         and "triangle batch overflow" not in renderer_src),
        ("java buffer 256K..3M", "GPU_DRAW_LIST_INITIAL_BYTES = 256 * 1024;" in player_src
         and "GPU_DRAW_LIST_MAX_BYTES = 3 * 1024 * 1024;" in player_src),
        ("java bufsize grow retry", "while (drawBytes == NativeBridge.GPU_DRAW_PULL_BUFSIZE" in player_src),
        ("java fallback reason log", "GPU drawlist fallback (\" + reason" in player_src),
        ("java transient stays armed", "if (NativeBridge.isGpuDrawPullTransient(drawBytes))" in player_src
         and "gpuPgraphFailed = true;" in player_src),
        ("bridge reason map", all(tok in bridge_src for tok in (
            "GPU_DRAW_PULL_OVERFLOW = -2", "GPU_DRAW_PULL_BUFSIZE = -3",
            "GPU_DRAW_PULL_READBACK = -4", "GPU_DRAW_PULL_COMBINER = -5",
            "GPU_DRAW_PULL_TEXTURE = -6", "GPU_DRAW_PULL_PRIM = -7",
            'return "overflow";', 'return "bufsize";', 'return "readback";',
            'return "combiner";', 'return "texture";', 'return "prim";'))),
    ]
    print("\nPhase 19 hotfix contract (4096 cap, split VBO, transient recovery, reasons):")
    ok = split_ok
    print("  split VBO simulation: %d same-state clears -> %d draws of <=%d verts (max %d) -> %s" % (
        run_clears, split_draws, 6144, 6144 * 36, "OK" if split_ok else "FAIL"))
    for label, passed in checks:
        print("  check %-38s %s" % (label, "OK" if passed else "FAIL"))
        ok = ok and passed
    return ok


def check_captured_orientation(commands, textures):
    """Replays one captured CGD1 frame through the Phase-19 orientation chain:
    batched guest frame -> FBO rows -> GlesPresenter screen rows, and checks
    every textured triangle puts its smallest v (texture top row) on its
    smallest-y (top) vertices."""
    guest_color, _ = execute_batched(plan_batches(commands), textures)
    screen = present_fbo_texture(guest_frame_to_fbo(guest_color))
    cpu_screen = present_cpu_frame(guest_color)
    screen_ok = np.array_equal(screen, cpu_screen)
    textured = 0
    uv_ok = True
    for command in commands:
        if command.kind != CMD_TRIANGLE or not (command.flags & 8):
            continue
        if command.texture_index >= len(textures):
            continue
        textured += 1
        verts = command.vertices
        min_y = min(v[1] for v in verts)
        min_v = min(v[8] for v in verts)
        for v in verts:
            if abs(v[1] - min_y) < 1e-6 and abs(v[8] - min_v) > 1e-6:
                uv_ok = False
    return screen_ok and uv_ok, textured


def check_phase20_contract():
    """Phase 20 static contract: completed-frame gating (staging -> ready only
    at a frame boundary) and alpha blending (NV097 0x0304/0x0344/0x0348, CGD1
    flag bit5 + factor nibbles, GLES glBlendFunc + alpha output, hold-last GPUs
    frame path)."""
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    java_dir = os.path.join(root, "app", "src", "main", "java", "org", "cairn", "xbox")
    renderer_src = open(os.path.join(java_dir, "GlesPgraphRenderer.java"), encoding="utf-8").read()
    presenter_src = open(os.path.join(java_dir, "GlesPresenter.java"), encoding="utf-8").read()
    player_src = open(os.path.join(java_dir, "PlayerActivity.java"), encoding="utf-8").read()
    bridge_src = open(os.path.join(java_dir, "NativeBridge.java"), encoding="utf-8").read()
    header_src = open(os.path.join(root, "include", "cairn", "nv2a_pgraph.hpp"), encoding="utf-8").read()
    pgraph_src = open(os.path.join(root, "src", "nv2a_gpu_drawlist.cpp"), encoding="utf-8").read()
    method_src = open(os.path.join(root, "src", "nv2a_pgraph.cpp"), encoding="utf-8").read()
    nv2a_src = open(os.path.join(root, "src", "nv2a.cpp"), encoding="utf-8").read()
    runtime_src = open(os.path.join(root, "src", "runtime.cpp"), encoding="utf-8").read()

    checks = [
        ("native blend methods 0x0304/0x0344/0x0348",
         all(tok in header_src for tok in (
             "kNv097SetBlendEnable = 0x0304U", "kNv097SetBlendFuncSFactor = 0x0344U",
             "kNv097SetBlendFuncDFactor = 0x0348U", "kNv097BlendSrcAlpha = 0x0302U",
             "kNv097BlendOneMinusSrcAlpha = 0x0303U"))),
        ("native blend fail reason + pull code",
         "Blend = 6" in header_src and "Blend = -8" in header_src and '"blend"' in header_src),
        ("native pull transients",
         "return result == static_cast<int>(GpuDrawPullResult::Overflow) ||" in header_src and
         "static_cast<int>(GpuDrawPullResult::Blend) == -8" not in header_src),
        ("native gating API",
         all(tok in header_src for tok in (
             "void notifyFrameBoundary() noexcept;", "void notifyWaitForIdle() noexcept;",
             "gpuReadyFramePending() const noexcept", "gpuFlipGatingActive() const noexcept",
             "serializeGpuReadyFrame", "rearmGpuDrawOffloadAfterOverflow",
             "gpuSkipStagingUntilFlip_", "gpuDroppedPartialFrames_"))),
        ("native commit only when staging complete",
         "gpuDrawList_.empty() ||\n        gpuSkipStagingUntilFlip_" in pgraph_src and
         "gpuReadyList_.swap(gpuDrawList_)" in pgraph_src),
        ("native overflow keeps flip gate",
         "void Nv2aPgraph::rearmGpuDrawOffloadAfterOverflow()" in pgraph_src and
         "gpuSkipStagingUntilFlip_ = true;" in pgraph_src),
        ("native pgraph flip methods are boundaries",
         "case kNv097FlipIncrementWrite:\n        case kNv097FlipStall:" in method_src and
         "notifyFrameBoundary();" in method_src),
        ("native WAIT_FOR_IDLE non-flip commit", "notifyWaitForIdle();" in method_src and
         "stats_.waitForIdleCalls" in method_src),
        ("native PCRTC_START write is a flip",
         "pgraph_->notifyFrameBoundary();" in nv2a_src and
         "pgraph_->executePending(*memory);" in nv2a_src),
        ("runtime pull returns completed frame only",
         "impl_->pgraph.gpuReadyFramePending()" in runtime_src and
         "impl_->pgraph.serializeGpuReadyFrame(out, capacity)" in runtime_src and
         "impl_->pgraph.commitGpuFrame();" in runtime_src),
        ("runtime CairnFramePresent boundary",
         "impl_->pgraph.notifyFrameBoundary();" in runtime_src and
         "impl_->lastFramePresents = presents;" in runtime_src),
        ("java pull=0 holds last GPU frame",
         "else if (drawBytes == 0) {" in player_src and
         "presenter.holdLastGpuFrame(videoFilter, widescreen)" in player_src and
         "boolean holdLastGpuFrame(int filterMode, boolean widescreen)" in presenter_src and
         "presentCurrent(lastIdx, lastIdx, filter, glFilter, 0.0f," in presenter_src and
         "boolean advance" in presenter_src),
        ("java blend parsing (flag bit5 + nibbles)",
         all(tok in renderer_src for tok in (
             "FLAG_BLEND = 32", "drawList.getShort(cursor + 14) & 0xFFFF",
             "glBlendFunc(glBlendFactor(batchBlendSrcFactor)",
             "GLES30.glEnable(GLES30.GL_BLEND);",
             "clamp(vColor.a, 0.0, 1.0)", "GL_SRC_ALPHA_SATURATE"))),
        ("java blend masks FBO alpha opaque",
         renderer_src.count("(batchTriColorMask & 4) != 0, false)") == 1 and
         "(batchChannelMask & 4) != 0, false)" in renderer_src),
        ("bridge blend reason", "GPU_DRAW_PULL_BLEND = -8" in bridge_src and
         'case GPU_DRAW_PULL_BLEND: return "blend";' in bridge_src),
    ]
    print("\nPhase 20 contract (completed-frame gating + alpha blending):")
    ok = True
    for label, passed in checks:
        print("  check %-42s %s" % (label, "OK" if passed else "FAIL"))
        ok = ok and passed

    # Gate simulation: 30 guest frames of 15 commands each, completed by a
    # scanout flip; poll after every single command (120+ Hz) and after the
    # flip. Every returned drawlist must be the complete 15-command frame.
    frames = 30
    presented = 0
    partial = 0
    holds = 0
    ready = None
    staging = []
    for _frame in range(frames):
        for _cmd in range(15):
            staging.append(1)
            if ready is not None:  # pull
                if len(ready) == 15:
                    presented += 1
                else:
                    partial += 1
                ready = None
            else:
                holds += 1
        ready = staging  # flip commits the completed frame
        staging = []
        if ready is not None:
            if len(ready) == 15:
                presented += 1
            else:
                partial += 1
            ready = None
    gate_ok = presented == frames and partial == 0 and holds == frames * 15
    print("  gate simulation: %d complete frames presented, %d partial/black, %d holds -> %s" % (
        presented, partial, holds, "OK" if gate_ok else "FAIL"))
    ok = ok and gate_ok
    return ok


def main(argv):
    ok = True
    print("CGD1 batched vs reference execution check (640x480 colour + depth):")
    order_color = None
    replace_color = None
    blend_color = None
    for name, commands, textures, expected_batches in synthetic_cases():
        passed, reference_color, _, batches = run_case(name, commands, textures)
        ok = ok and passed
        if name == "clear/triangle order":
            order_color = reference_color
        if name == "texture replace bit splits batches":
            replace_color = reference_color
        if name.startswith("alpha blend"):
            blend_color = reference_color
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

    # Phase 19: texture replace draws the texel only. At (x=100, y=125) inside
    # the replace triangle the texel is (36, 39, 42); modulate by the diffuse
    # (1.0, 0.5, 0.25) would have produced about (36, 20, 10) instead.
    if replace_color is None or tuple(int(v) for v in replace_color[125, 100]) != (36, 39, 42):
        print("    FAIL: texture replace spot check (texel must not be multiplied by diffuse)")
        ok = False

    # Phase 20: blended 50% red over blue -> (128, 0, 128) at the covered pixel.
    if blend_color is None or not (
            abs(int(blend_color[25, 25][0]) - 128) <= 1
            and int(blend_color[25, 25][1]) == 0
            and abs(int(blend_color[25, 25][2]) - 128) <= 1
            and tuple(int(v) for v in blend_color[30, 420]) == (255, 0, 0)):
        print("    FAIL: alpha blend spot check (SRC_ALPHA / ONE_MINUS_SRC_ALPHA)")
        ok = False

    print("\nOrientation check (FBO row order + GlesPresenter UV sampling):")
    ok = check_orientation() and ok

    ok = check_hotfix_contract() and ok
    ok = check_phase20_contract() and ok

    for path in argv[1:]:
        with open(path, "rb") as handle:
            data = handle.read()
        textures, commands = parse_cgd1(data)
        print("CGD1 frame %s: %d bytes, %d textures, %d commands" % (
            path, len(data), len(textures), len(commands)))
        passed, _, _, batches = run_case("frame replay", commands, textures)
        ok = ok and passed
        orient_ok, textured = check_captured_orientation(commands, textures)
        print("    orientation: screen==CPU and v=0 on top vertices (%d textured tri): %s" % (
            textured, "OK" if orient_ok else "FAIL"))
        ok = ok and orient_ok
        if batches:
            merged = sum(len(b["commands"]) for b in batches if b["kind"] != BATCH_FULL_CLEAR)
            print("    collapsed %d non-fullscreen commands into %d batched draws" % (
                merged, sum(1 for b in batches if b["kind"] != BATCH_FULL_CLEAR)))

    print("verify_gpu_batch: %s" % ("all checks passed" if ok else "FAILED"))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv))
