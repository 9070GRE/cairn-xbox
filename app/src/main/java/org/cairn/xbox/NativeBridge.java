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

    // Loads and runs a caller-owned game file descriptor through the phase-2
    // x86 interpreter and HLE kernel; returns a JSON run result (exit reason,
    // steps, EIP/EAX, DbgPrint/[HLE] logs, and error message).
    public static native String nativeRunFd(int fd, long fileSize, String displayName, int maxSteps);
}
