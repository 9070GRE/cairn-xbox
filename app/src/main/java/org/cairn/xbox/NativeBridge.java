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
}
