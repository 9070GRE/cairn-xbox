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
}
