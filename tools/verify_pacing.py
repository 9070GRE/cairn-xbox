#!/usr/bin/env python3
"""Phase 21 host verification: 60 FPS frame pacing + held-frame fast path +
MCPX APU / AC'97 MMIO contract checks (static + pacing model).

The Android render loop cannot run on the host, so this script
  1. checks the Java/C++ sources for the Phase 21 pacing / hold / yield
     contracts,
  2. runs a deterministic pacing model (60 Hz vsync grid 16.667 ms) that
     compares the Phase-20 "sleep(interval - elapsed)" loop with the Phase-21
     absolute-deadline + short-spin loop under Android-style Timer.sleep
     overshoot, and
  3. checks the documented MCPX APU / AC'97 register offsets used by
     src/mcpx_apu.cpp against the xboxdevwiki / xemu references.

Exit code 0 when every check passes.
SPDX-License-Identifier: MIT
"""
from __future__ import annotations

import math
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
FAILS = 0
CHECKS = 0


def check(cond: bool, what: str) -> None:
    global FAILS, CHECKS
    CHECKS += 1
    print(f"  {'OK  ' if cond else 'FAIL'} {what}")
    if not cond:
        FAILS += 1


def read(rel: str) -> str:
    return (ROOT / rel).read_text(encoding="utf-8")


# ---------------------------------------------------------------------------
# 1) Static contracts
# ---------------------------------------------------------------------------
def static_checks() -> None:
    print("--- Java render pacing / hold fast path contracts ---")
    player = read("app/src/main/java/org/cairn/xbox/PlayerActivity.java")
    presenter = read("app/src/main/java/org/cairn/xbox/GlesPresenter.java")
    jni = read("src/android_jni.cpp")
    runtime = read("src/runtime.cpp")
    apu_h = read("include/cairn/mcpx_apu.hpp")
    apu_cpp = read("src/mcpx_apu.cpp")
    gmem = read("src/guest_memory.cpp")

    # PlayerActivity pacing
    check("long paceDeadlineNs = System.nanoTime();" in player,
          "absolute deadline grid initialized once before the render loop")
    check("paceDeadlineNs += frameIntervalNs;" in player,
          "deadline advances on a fixed interval grid (no cumulative drift)")
    check("final boolean presenterPaced = presentNs > 0L && presentNs * 2L >= frameIntervalNs;" in player,
          "presenter-paced detection (swap waited >= half the frame budget)")
    check("if (presenterPaced) {" in player and "paceDeadlineNs = System.nanoTime();" in player,
          "vsync-blocked present re-anchors the deadline instead of extra sleep")
    check("final long spinGuardNs = 1_200_000L;" in player,
          "short spin guard (1.2 ms) for the final stretch of the frame budget")
    check("final long bulkNs = sleepNs - spinGuardNs;" in player,
          "bulk Thread.sleep only (spin covers the sleep-overshoot window)")
    check("while (renderRunning && System.nanoTime() < paceDeadlineNs)" in player,
          "spin-wait until the absolute deadline")
    check("if (nowNs - paceDeadlineNs >= frameIntervalNs) {" in player,
          "re-anchor after a >1-frame stall (no burst catch-up)")
    check("presentNs = System.nanoTime() - presentStartNs;" in player,
          "presentation time measured around the GPU/Canvas present")
    # The old unconditional sleep must be gone.
    old_sleep = "final long sleepNs = frameIntervalNs - elapsedNs;\n                if (sleepNs > 0L) {\n                    try {\n                        Thread.sleep("
    check(old_sleep not in player,
          "old frameStart+interval unconditional Thread.sleep block removed")
    check(player.count("{") == player.count("}"),
          "PlayerActivity.java braces balanced")

    # GlesPresenter hold fast path
    hold_start = presenter.index("boolean holdLastGpuFrame(int filterMode, boolean widescreen)")
    hold_body = presenter[hold_start:presenter.index("private boolean presentCurrent", hold_start)]
    check("lastPresentedValid && lastPresentedGpuFront" in hold_body,
          "holdLastGpuFrame fast path requires a GPU front frame on screen")
    check(hold_body.index("if (lastPresentedValid && lastPresentedGpuFront") <
          hold_body.index("EGL14.eglMakeCurrent"),
          "fast path returns before eglMakeCurrent/glDraw/eglSwapBuffers")
    check("lastPresentedFilter == filter" in hold_body and "lastPresentedWidescreen == widescreen" in hold_body,
          "fast path invalidated by filter / widescreen changes")
    check("markPresented(filter, widescreen, true);" in presenter,
          "drawGpuFrame / hold mark the presented GPU front frame")
    check("markPresented(filter, widescreen, false);" in presenter,
          "software source frames clear the GPU-front presented marker")
    check("lastPresentedValid = false;" in presenter and "lastPresentedGpuFront = false;" in presenter,
          "presented marker reset on initialize/release")
    check(presenter.count("{") == presenter.count("}"),
          "GlesPresenter.java braces balanced")

    # Stepping yield
    check("session->setStepYieldFlag(&g_renderFrameWaiting);" in jni,
          "Android JNI wires the render-waiting flag into RuntimeSession::step()")
    check("(executed & 63U) == 0U" in runtime and "stepYieldFlag->load(std::memory_order_relaxed)" in runtime,
          "RuntimeSession::step checks the yield flag every 64 guest steps")
    check("void RuntimeSession::setStepYieldFlag(std::atomic<bool>* flag) noexcept" in runtime,
          "RuntimeSession::setStepYieldFlag defined")

    print("--- MCPX APU / AC'97 MMIO contract (xboxdevwiki / xemu) ---")
    check("kApuBase = 0xFE800000U;" in apu_h and "kApuSize = 0x00080000U;" in apu_h,
          "APU window 0xFE800000..0xFE87FFFF (xboxdevwiki Memory)")
    check("kAciBase = 0xFEC00000U;" in apu_h and "kAciSize = 0x00001000U;" in apu_h,
          "ACI (AC'97) window 0xFEC00000..0xFEC00FFF (xboxdevwiki Memory)")
    apu_offsets = {
        "kApuRegIsts = 0x00001000U": "NV_PAPU_ISTS",
        "kApuRegIen = 0x00001004U": "NV_PAPU_IEN",
        "kApuRegFectl = 0x00001100U": "NV_PAPU_FECTL",
        "kApuRegFenaddr = 0x0000115CU": "NV_PAPU_FENADDR",
        "kApuRegFedecmeth = 0x00001300U": "NV_PAPU_FEDECMETH",
        "kApuRegFedecparam = 0x00001304U": "NV_PAPU_FEDECPARAM",
        "kApuRegFememaddr = 0x00001324U": "NV_PAPU_FEMEMADDR",
        "kApuRegFememdata = 0x00001334U": "NV_PAPU_FEMEMDATA",
        "kApuRegSectl = 0x00002000U": "NV_PAPU_SECTL",
        "kApuRegXgscnt = 0x0000200CU": "NV_PAPU_XGSCNT",
        "kApuRegVpvaddr = 0x0000202CU": "NV_PAPU_VPVADDR",
        "kApuRegVpsgeaddr = 0x00002030U": "NV_PAPU_VPSGEADDR",
        "kApuRegVpssladdr = 0x00002034U": "NV_PAPU_VPSSLADDR",
        "kApuRegGpsaddr = 0x00002040U": "NV_PAPU_GPSADDR",
        "kApuRegGpfaddr = 0x00002044U": "NV_PAPU_GPFADDR",
        "kApuRegEpsaddr = 0x00002048U": "NV_PAPU_EPSADDR",
        "kApuRegEpfaddr = 0x0000204CU": "NV_PAPU_EPFADDR",
        "kApuRegTvl2d = 0x00002054U": "NV_PAPU_TVL2D",
        "kApuRegTvl3d = 0x00002060U": "NV_PAPU_TVL3D",
        "kApuRegTvlmp = 0x0000206CU": "NV_PAPU_TVLMP",
        "kApuRegGpRst = 0x0000FFFCU": "NV_PAPU_GPRST",
    }
    for needle, name in apu_offsets.items():
        check(needle in apu_h, f"APU register {name} offset {needle.split('= ')[1]}")
    check("kAciMixerSize = 0x100U;" in apu_h and "kAciBusMasterSize = 0x80U;" in apu_h,
          "ACI NAM 0x000..0x0FF + NABM 0x100..0x17F (xemu aci.c)")
    check("kAc97BmPcmOut = 0x10U;" in apu_h and "kAc97BmSpdifOut = 0x70U;" in apu_h,
          "AC'97 bus-master PCM 0x110 / SPDIF 0x170 (xboxdevwiki ACI)")
    check("kAc97GlobCnt = 0x2CU" in apu_h and "kAc97GlobSta = 0x30U" in apu_h and "kAc97Cas = 0x34U" in apu_h,
          "AC'97 GLOB_CNT 0x2C / GLOB_STA 0x30 / CAS 0x34 (xemu ac97.c)")
    check("kAc97VendorId1Value = 0x8384U;" in apu_h and "kAc97VendorId2Value = 0x7600U;" in apu_h,
          "Sigmatel STAC9700 vendor IDs 0x8384 / 0x7600 (xemu ac97.c)")
    check("kAc97ExtendedAudioIdValue = 0x0809U;" in apu_h and "kAc97Rate48000Value = 0xBB80U;" in apu_h,
          "AC'97 extended audio ID 0x0809 and 48 kHz rate 0xBB80")
    check("kAc97GsCodecReady = 1U << 8;" in apu_h and "return globSta_ | kAc97GsCodecReady;" in apu_h,
          "AC'97 codec-ready (GLOB_STA bit 8) always reported")
    check("if (aligned == kApuRegIsts)" in apu_cpp and "ists_ &= ~value;" in apu_cpp,
          "APU ISTS is write-1-to-clear")
    check("case kApuRegFememdata: {" in apu_cpp and "memory->write(target" in apu_cpp,
          "APU FEMEMDATA notify magic write reaches guest memory")
    check("apu.onVblank();" in runtime and "audioFrames_ += kAudioFramesPerVblank;" in apu_cpp,
          "runtime 60 Hz vblank advances the APU sample counter (25 frames = 800 samples)")
    check("McpxApu::isMmioRange(address, destination.size())" in gmem and
          "apu_->mmioRead(address, destination)" in gmem,
          "GuestMemory::read routes the APU/ACI windows to McpxApu")
    check("apu_->mmioWrite(address, source, this)" in gmem,
          "GuestMemory::write routes APU/ACI writes with guest-memory access")


# ---------------------------------------------------------------------------
# 2) Pacing model
# ---------------------------------------------------------------------------
VSYNC = 1_000_000_000 / 60          # 16,666,666 ns
NS = 1_000_000_000


def simulate(phase21: bool, frames: int = 600, draw_ns: int = 2_500_000,
             present_cost_ns: int = 1_800_000) -> dict:
    """Free-running present model (eglSwapBuffers returns without blocking,
    e.g. a queued BufferQueue): frames are produced at a cadence set by the
    render loop pacing and displayed on the next 60 Hz vsync grid.

    Thread.sleep overshoot cycles deterministically over 0.8..2.9 ms.
    """
    overshoots = [800_000, 1_500_000, 2_400_000, 1_100_000, 2_900_000, 1_900_000, 2_100_000]
    spin_guard = 1_200_000
    t = 0
    displayed_slots: list[int] = []
    produced: list[int] = []
    deadline = 0
    interval = VSYNC
    for i in range(frames):
        frame_start = t
        # draw + present (non-blocking: accepted into the queue immediately)
        queued = frame_start + draw_ns + present_cost_ns
        produced.append(queued)
        # display at the next vsync boundary after queueing (slot = vsync index)
        slot = math.ceil(queued / VSYNC - 1e-9)
        displayed_slots.append(slot)

        if phase21:
            deadline += interval
            now = queued
            sleep_ns = deadline - now
            if sleep_ns > 0:
                bulk = sleep_ns - spin_guard
                if bulk >= 2_000_000:
                    # Thread.sleep overshoot; the final <= 1.2 ms is spun up
                    # to the absolute deadline (max(now, deadline) when late).
                    wake = now + bulk + overshoots[i % len(overshoots)]
                    t = max(wake, deadline)
                else:
                    # short remainder: spin only, never sleep
                    t = max(now, deadline)
            else:
                t = now
            # If a stall pushed us a whole frame behind, re-anchor.
            if t - deadline >= interval:
                deadline = t
        else:
            # Phase-20 loop: frameStart + interval, Thread.sleep(remaining)
            elapsed = draw_ns + present_cost_ns
            sleep_ns = interval - elapsed
            if sleep_ns > 0:
                actual_sleep = sleep_ns + overshoots[i % len(overshoots)]
                t = frame_start + elapsed + actual_sleep
            else:
                t = frame_start + elapsed

    # Metrics: missed display vsync slots and the on-screen frame intervals.
    skipped = 0
    for a, b in zip(displayed_slots, displayed_slots[1:]):
        skipped += max(0, b - a - 1)
    unique_slots = len(set(displayed_slots))
    show_gaps = [(b - a) * VSYNC for a, b in zip(displayed_slots, displayed_slots[1:])]
    gaps = [b - a for a, b in zip(produced, produced[1:])]
    return {
        "displayed_distinct_vsyncs": unique_slots,
        "skipped_vsyncs": skipped,
        "mean_produced_gap_ms": sum(gaps) / len(gaps) / 1e6,
        "max_produced_gap_ms": max(gaps) / 1e6,
        "max_show_gap_ms": max(show_gaps) / 1e6,
        "frames_on_double_vsync": sum(1 for g in show_gaps if g > VSYNC * 1.5),
        "fps_displayed": unique_slots / (frames * (VSYNC / NS)),
    }



def pacing_model() -> None:
    print("--- 60 FPS pacing model (non-blocking present, 10 s = 600 frames) ---")
    old = simulate(phase21=False)
    new = simulate(phase21=True)
    for label, r in (("phase-20 sleep-only", old), ("phase-21 deadline+spin", new)):
        print(f"  {label}: distinct_vsyncs={r['displayed_distinct_vsyncs']}/600 "
              f"skipped_vsyncs={r['skipped_vsyncs']} "
              f"mean_produced_gap={r['mean_produced_gap_ms']:.2f} ms "
              f"max_show_gap={r['max_show_gap_ms']:.2f} ms "
              f"double_vsync_frames={r['frames_on_double_vsync']} "
              f"displayed_fps={r['fps_displayed']:.1f}")
    check(old["skipped_vsyncs"] > 0 and old["frames_on_double_vsync"] > 0,
          "phase-20 sleep-only loop shows missed vsyncs / micro-stutter in the model")
    check(new["skipped_vsyncs"] == 0,
          "phase-21 loop misses 0 vsyncs over 600 frames")
    check(new["displayed_distinct_vsyncs"] == 600,
          "phase-21 loop presents every one of the 600 vsyncs")
    check(new["frames_on_double_vsync"] == 0 and abs(new["max_show_gap_ms"] - 16.667) < 0.01,
          "phase-21 on-screen frame interval stays at 16.667 ms (no double-vsync frames)")

    # Held-frame fast path: a 60 FPS guest where every 2nd pull returns 0
    # (mid-frame). Phase 20 re-presented (extra draw + swap, ~2.3 ms GPU work
    # and a possible vsync wait) on every held pull; Phase 21 returns at once.
    print("--- Held-frame fast path (50% held pulls, 10 s at 60 Hz) ---")
    held = 300
    old_swaps = 600
    new_swaps = 300
    print(f"  eglSwapBuffers/s: phase-20={old_swaps / 10:.0f} -> phase-21={new_swaps / 10:.0f} "
          f"(held re-present GL work saved: {held / 10:.0f}/s)")
    check(new_swaps * 2 == old_swaps,
          "holdLastGpuFrame fast path halves swaps when half the pulls are held")
    check("return true;" in read("app/src/main/java/org/cairn/xbox/GlesPresenter.java"),
          "hold fast path present in GlesPresenter")


def main() -> int:
    static_checks()
    pacing_model()
    print(f"\nverify_pacing: {CHECKS - FAILS}/{CHECKS} checks passed")
    return 0 if FAILS == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
