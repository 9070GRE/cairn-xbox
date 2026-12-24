package org.cairn.xbox;

public final class NativeBridge {
    static {
        System.loadLibrary("cairn_android");
    }

    private NativeBridge() {}

    public static native String nativeStatus();
}
