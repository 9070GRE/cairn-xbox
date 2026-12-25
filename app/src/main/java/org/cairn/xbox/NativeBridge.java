package org.cairn.xbox;

public final class NativeBridge {
    static {
        System.loadLibrary("cairn_android");
    }

    private NativeBridge() {}

    public static native String nativeStatus();

    // Reads metadata from a caller-owned file descriptor using pread() and
    // returns a JSON object describing the inspected game file.
    public static native String nativeInspectFd(int fd, long fileSize, String displayName);

    // Loads and runs a caller-owned game file descriptor through the x86
    // interpreter and HLE kernel; returns a JSON run result (exit reason,
    // steps, EIP/EAX, DbgPrint/[HLE] logs, and error message).
    public static native String nativeRunFd(int fd, long fileSize, String displayName, int maxSteps);

    // Shared phase-3 controller input backend. Both the virtual touch pad and
    // physical USB/Bluetooth pads write the same normalized gamepad state here.
    public static native void nativeSetGamepadState(int buttons, int lt, int rt, int lx, int ly, int rx, int ry);

    public static native void nativeResetInput();

    public static native String nativeGetGamepadSummary();

    // Renders the 640x480 phase-3 status frame into a caller-reused ARGB array.
    public static native void nativeRenderTestFrame(int[] outArgb, int width, int height, int frameIndex,
                                                    boolean running, int steps, int eip, int eax);

    // Fills a preallocated long[4] with {running ? 1 : 0, steps, eip, eax}.
    public static native void nativeGetRunProgress(long[] out);

    // --- Phase 4: live RuntimeSession, XID input HLE, guest framebuffer ---

    // Loads an .xbe or .xiso/.iso game file into a live RuntimeSession
    // (XID input HLE + guest framebuffer attached). Returns true if loaded.
    public static native boolean nativeStartSessionFd(int fd, long fileSize, String displayName);

    // Advances the live session by up to maxSteps guest steps. Returns true
    // while still running. outProgress receives {running, steps, eip, eax,
    // kernelCalls} when it has at least 4 (or 5) elements.
    public static native boolean nativeStepSession(int maxSteps, long[] outProgress);

    // Safely stops the live session.
    public static native void nativeStopSession();

    // Accumulated DbgPrint/[HLE]/[XID]/[FB]/[SESSION] console text.
    public static native String nativeGetSessionLog();

    // Phase 18: appends one diagnostic line from Java (periodic GPU 3D batch
    // summary, GPU->CPU fallback notice) to the in-app session log.
    public static native void nativeAppendLog(String line);

    // Applies video/quality settings: scalePreset 0..3 (0.5x..2.25x),
    // renderer 0..2 (GLES3/Vulkan/GLES2), frameSkip 0..3 (Off/Auto/1/2),
    // frameInterp, filterMode 0..2 (Nearest/Bilinear/Sharpen), widescreen.
    public static native void nativeApplyVideoSettings(int scalePreset, int renderer, int frameSkip,
                                                       boolean frameInterp, int filterMode, boolean widescreen);

    // Renders one display frame into a caller-reused ARGB array (width x height):
    // guest framebuffer when active, otherwise the live status screen, with
    // frame interpolation and the selected output filter applied.
    public static native void nativeRenderFrame(int[] outArgb, int width, int height, long frameIndex);

    // Phase 16: pulls the raw 640x480 source frame (guest framebuffer when
    // active, otherwise the live status screen) into a caller-owned direct
    // ByteBuffer (ARGB_8888 words, native byte order, capacity >= 640*480*4)
    // for the OpenGL ES 3.0 presenter. No scaling, filtering or interpolation
    // happens here: the GLES 3.0 shader does that on the GPU. Returns 1 when
    // the frame is the guest framebuffer, 0 for the status screen, -1 on
    // invalid arguments or failure.
    public static native int nativeRenderSourceFrame(java.nio.ByteBuffer outRgba, int width, int height, long frameIndex);

    // --- Phase 17: OpenGL ES 3.0 GPU 3D draw-call offload ---

    // Enables/disables GPU drawlist capture + CPU-rasteriser skip in the
    // NV2A PGRAPH for the live session (and remembers the request for the
    // next session). Disabling restores the CPU reference rasteriser path.
    public static native void nativeSetGpuDrawOffload(boolean enabled);

    // Executes the queued PGRAPH pushbuffers into the frame drawlist (no CPU
    // rasterisation while offload is enabled), serialises the newest COMPLETED
    // frame into the direct ByteBuffer as the little-endian "CGD1" stream and
    // clears the ready frame. Phase 20 (completed-frame gating): only frames
    // finished by a scanout flip (PCRTC_START), PGRAPH flip method, explicit
    // CairnFramePresent or guest halt are ever returned — a pull that lands in
    // the middle of a guest frame returns 0 so the caller keeps presenting the
    // last completed frame (never a black/partial mid-frame drawlist).
    // Returns bytes written (> 0), 0 when there is no new completed frame
    // (keep the last completed GPU frame on screen; before the first completed
    // frame show the software/2D source), or a negative GpuDrawPullResult code
    // (mirrors include/cairn/nv2a_pgraph.hpp):
    //   -2 overflow (transient: partial list dropped, offload stays armed),
    //   -3 bufsize  (transient: ready frame kept; grow the buffer and retry),
    //   -4 readback, -5 combiner, -6 texture, -7 prim, -8 blend (fatal:
    //   offload disabled), -1 off (offload not armed / invalid arguments).
    public static native int nativeRenderGpuDrawList(java.nio.ByteBuffer outDrawList, int capacityBytes);

    // Phase 19 hotfix / Phase 20: GPU drawlist pull result codes + their short
    // log reason names (overflow / bufsize / readback / combiner / texture /
    // prim / blend / off). Must match GpuDrawPullResult in nv2a_pgraph.hpp.
    public static final int GPU_DRAW_PULL_OVERFLOW = -2;
    public static final int GPU_DRAW_PULL_BUFSIZE = -3;
    public static final int GPU_DRAW_PULL_READBACK = -4;
    public static final int GPU_DRAW_PULL_COMBINER = -5;
    public static final int GPU_DRAW_PULL_TEXTURE = -6;
    public static final int GPU_DRAW_PULL_PRIM = -7;
    public static final int GPU_DRAW_PULL_BLEND = -8;

    public static String gpuDrawPullReason(int code) {
        switch (code) {
            case GPU_DRAW_PULL_OVERFLOW: return "overflow";
            case GPU_DRAW_PULL_BUFSIZE: return "bufsize";
            case GPU_DRAW_PULL_READBACK: return "readback";
            case GPU_DRAW_PULL_COMBINER: return "combiner";
            case GPU_DRAW_PULL_TEXTURE: return "texture";
            case GPU_DRAW_PULL_PRIM: return "prim";
            case GPU_DRAW_PULL_BLEND: return "blend";
            default: return "off";
        }
    }

    public static boolean isGpuDrawPullTransient(int code) {
        return code == GPU_DRAW_PULL_OVERFLOW || code == GPU_DRAW_PULL_BUFSIZE;
    }

    // --- Phase 8: audio output pipeline (48 kHz stereo 16-bit PCM) ---

    // Reads up to `frames` interleaved stereo frames into a caller-reused
    // short[] (length >= frames * 2). Shortfalls are filled with silence and
    // counted as an underrun. Returns the number of real buffered frames read.
    public static native int nativeReadAudio(short[] outInterleavedStereo, int frames);

    // Mute flag and volume percent 0..100 applied immediately to the output.
    public static native void nativeSetAudioSettings(boolean muted, int volumePercent);

    // Clears the audio ring buffer and statistics (mute/volume settings stay).
    public static native void nativeResetAudio();

    // --- Phase 9: performance profile + x86 basic-block decode cache ---

    // Copies {stepsPerSec, cacheHits, cacheMisses, hitRatePermille,
    // invalidations, audioUnderruns} into a caller-reused preallocated long[6].
    // Lock-free / allocation-free so the 30 fps render loop can poll it for the HUD.
    public static native void nativeGetPerfStats(long[] out);

    // Turns the x86 basic-block decode cache ON/OFF for the running session
    // (and remembers it for the next session).
    public static native void nativeSetBlockCacheEnabled(boolean enabled);

    // --- Phase 10: persistent T:/U: saves and save states (CRNS v1) ---

    // Host directory for persistent saves (getFilesDir()/saves). The next
    // nativeStartSessionFd creates <root>/<TitleID>/T and U, imports persisted
    // files into the VFS and attaches the atomic HostSaveStore save hook.
    public static native void nativeSetSaveRoot(String path);

    // Saves the complete live session state to filePath (atomic temp+rename).
    // Returns true only when the state file was written.
    public static native boolean nativeSaveState(String filePath);

    // Loads a save state file into the live session. Corrupt/foreign files are
    // rejected without changing the session. Returns true when restored.
    public static native boolean nativeLoadState(String filePath);
}
