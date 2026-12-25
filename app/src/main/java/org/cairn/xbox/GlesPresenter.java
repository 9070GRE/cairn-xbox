package org.cairn.xbox;

import android.opengl.EGL14;
import android.opengl.EGLConfig;
import android.opengl.EGLContext;
import android.opengl.EGLDisplay;
import android.opengl.EGLSurface;
import android.opengl.GLES30;
import android.util.Log;
import android.view.Surface;

import java.nio.ByteBuffer;

/**
 * Phase-16 OpenGL ES 3.0 GPU presenter for the live player screen.
 *
 * <p>The native core (x86 interpreter + NV2A PGRAPH software rasteriser) still
 * produces the 640x480 ARGB frame on the CPU. This presenter takes that raw
 * frame as a direct ByteBuffer (filled by NativeBridge.nativeRenderSourceFrame),
 * uploads it to a GL_RGBA8 texture with glTexSubImage2D and draws a
 * letter-boxed quad through a GLSL ES 3.00 shader that performs, on the GPU:
 * <ul>
 *   <li>scaling to the surface and 4:3 / 16:9 aspect fit,</li>
 *   <li>Nearest / Bilinear / Sharpen (3x3 cross kernel) filtering,</li>
 *   <li>optional 50:50 previous/current frame interpolation.</li>
 * </ul>
 *
 * <p>Everything is created on the render thread that owns the EGL context.
 * Any EGL / GLES 3.0 failure is reported by returning false instead of
 * throwing, so PlayerActivity can release the presenter and fall back to the
 * existing software SurfaceView / Canvas path. No guest 3D draw call is sent
 * to GLES here.
 */
final class GlesPresenter {
    private static final String TAG = "CAIRNX";

    static final int SRC_WIDTH = 640;
    static final int SRC_HEIGHT = 480;
    static final int FRAME_BYTES = SRC_WIDTH * SRC_HEIGHT * 4;

    // EGL_OPENGL_ES3_BIT_KHR (EGL 1.5 EGL_OPENGL_ES3_BIT has the same value).
    private static final int EGL_OPENGL_ES3_BIT = 0x0040;

    // Full-screen quad from gl_VertexID (no vertex buffer needed). Top of the
    // screen (NDC y = +1) maps to v = 0, the first row uploaded.
    private static final String VERTEX_SHADER =
            "#version 300 es\n" +
            "const vec2 POS[4] = vec2[4](vec2(-1.0, -1.0), vec2(1.0, -1.0), " +
            "vec2(-1.0, 1.0), vec2(1.0, 1.0));\n" +
            "const vec2 UV[4] = vec2[4](vec2(0.0, 1.0), vec2(1.0, 1.0), " +
            "vec2(0.0, 0.0), vec2(1.0, 0.0));\n" +
            "out vec2 vUv;\n" +
            "void main() {\n" +
            "  int i = gl_VertexID;\n" +
            "  vUv = UV[i];\n" +
            "  gl_Position = vec4(POS[i], 0.0, 1.0);\n" +
            "}\n";

    // The frame bytes of an Android ARGB_8888 int are B, G, R, A in memory, so
    // a GL_RGBA upload reads them as (B, G, R, A): swap red and blue.
    private static final String FRAGMENT_SHADER =
            "#version 300 es\n" +
            "precision highp float;\n" +
            "uniform sampler2D uCurrent;\n" +
            "uniform sampler2D uPrevious;\n" +
            "uniform int uFilter;\n" +
            "uniform float uMixPrev;\n" +
            "uniform vec2 uOutSize;\n" +
            "in vec2 vUv;\n" +
            "out vec4 oColor;\n" +
            "vec3 curRgb(vec2 uv) {\n" +
            "  vec4 t = texture(uCurrent, uv);\n" +
            "  return vec3(t.b, t.g, t.r);\n" +
            "}\n" +
            "vec3 prevRgb(vec2 uv) {\n" +
            "  vec4 t = texture(uPrevious, uv);\n" +
            "  return vec3(t.b, t.g, t.r);\n" +
            "}\n" +
            "vec3 sampleCurrent(vec2 uv) {\n" +
            "  vec2 c = clamp(uv, vec2(0.0), vec2(1.0));\n" +
            "  vec3 center = curRgb(c);\n" +
            "  if (uFilter != 2) {\n" +
            "    return center;\n" +
            "  }\n" +
            "  vec2 stepUv = 1.0 / max(uOutSize, vec2(1.0));\n" +
            "  vec3 left = curRgb(clamp(uv - vec2(stepUv.x, 0.0), vec2(0.0), vec2(1.0)));\n" +
            "  vec3 right = curRgb(clamp(uv + vec2(stepUv.x, 0.0), vec2(0.0), vec2(1.0)));\n" +
            "  vec3 up = curRgb(clamp(uv - vec2(0.0, stepUv.y), vec2(0.0), vec2(1.0)));\n" +
            "  vec3 down = curRgb(clamp(uv + vec2(0.0, stepUv.y), vec2(0.0), vec2(1.0)));\n" +
            "  return clamp(center * 5.0 - left - right - up - down, vec3(0.0), vec3(1.0));\n" +
            "}\n" +
            "vec3 samplePrevious(vec2 uv) {\n" +
            "  vec2 c = clamp(uv, vec2(0.0), vec2(1.0));\n" +
            "  vec3 center = prevRgb(c);\n" +
            "  if (uFilter != 2) {\n" +
            "    return center;\n" +
            "  }\n" +
            "  vec2 stepUv = 1.0 / max(uOutSize, vec2(1.0));\n" +
            "  vec3 left = prevRgb(clamp(uv - vec2(stepUv.x, 0.0), vec2(0.0), vec2(1.0)));\n" +
            "  vec3 right = prevRgb(clamp(uv + vec2(stepUv.x, 0.0), vec2(0.0), vec2(1.0)));\n" +
            "  vec3 up = prevRgb(clamp(uv - vec2(0.0, stepUv.y), vec2(0.0), vec2(1.0)));\n" +
            "  vec3 down = prevRgb(clamp(uv + vec2(0.0, stepUv.y), vec2(0.0), vec2(1.0)));\n" +
            "  return clamp(center * 5.0 - left - right - up - down, vec3(0.0), vec3(1.0));\n" +
            "}\n" +
            "void main() {\n" +
            "  vec3 cur = sampleCurrent(vUv);\n" +
            "  vec3 rgb = cur;\n" +
            "  if (uMixPrev > 0.0) {\n" +
            "    rgb = mix(samplePrevious(vUv), cur, 0.5);\n" +
            "  }\n" +
            "  oColor = vec4(clamp(rgb, vec3(0.0), vec3(1.0)), 1.0);\n" +
            "}\n";

    private EGLDisplay eglDisplay = EGL14.EGL_NO_DISPLAY;
    private EGLConfig eglConfig = null;
    private EGLContext eglContext = EGL14.EGL_NO_CONTEXT;
    private EGLSurface eglSurface = EGL14.EGL_NO_SURFACE;

    private int program = 0;
    private int uCurrentLoc = -1;
    private int uPreviousLoc = -1;
    private int uFilterLoc = -1;
    private int uMixPrevLoc = -1;
    private int uOutSizeLoc = -1;
    private final int[] textures = new int[2];
    private int vao = 0;
    // Phase 17: optional GLES 3.0 GPU 3D draw-call renderer sharing this EGL
    // context. Null when its shaders/FBO failed: the Phase-16 presenter still
    // works and the CPU rasteriser keeps rendering 3D frames.
    private GlesPgraphRenderer pgraphRenderer = null;

    private final int[] queryScratch = new int[1];
    private boolean ready = false;
    private boolean attempted = false;
    private boolean hasPrevious = false;
    // Phase 20: true once a completed GPU 3D frame has been presented. While
    // true, a pull with no new completed frame re-presents that last frame
    // (holdLastGpuFrame) instead of falling back to the CPU source frame.
    private boolean hasGpuFrontFrame = false;
    private int currentTextureIndex = 0;
    // Phase 21: what is currently on the EGL surface. When a held frame is
    // requested with the same filter / aspect and the GPU front frame is
    // already displayed, holdLastGpuFrame() returns without another
    // eglMakeCurrent + draw + eglSwapBuffers (no redundant vsync wait).
    private boolean lastPresentedValid = false;
    private boolean lastPresentedGpuFront = false;
    private int lastPresentedFilter = -1;
    private boolean lastPresentedWidescreen = false;

    /**
     * Creates the EGL window surface/context for {@code surface} and compiles
     * the GLES 3.0 program. Returns false (never throws) if EGL or GLES 3.0 is
     * unavailable; the caller then keeps using the software presenter.
     */
    boolean initialize(Surface surface) {
        if (attempted) {
            return ready;
        }
        attempted = true;
        boolean ok = false;
        try {
            ok = initializeInternal(surface);
        } catch (Throwable error) {
            Log.w(TAG, "GLES 3.0 presenter init failed", error);
            ok = false;
        }
        if (!ok) {
            release();
            return false;
        }
        hasPrevious = false;
        hasGpuFrontFrame = false;
        currentTextureIndex = 0;
        lastPresentedValid = false;
        lastPresentedGpuFront = false;
        lastPresentedFilter = -1;
        lastPresentedWidescreen = false;
        ready = true;
        return true;
    }

    boolean isReady() {
        return ready;
    }

    private boolean initializeInternal(Surface surface) {
        if (surface == null || !surface.isValid()) {
            return false;
        }
        eglDisplay = EGL14.eglGetDisplay(EGL14.EGL_DEFAULT_DISPLAY);
        if (eglDisplay == null || eglDisplay == EGL14.EGL_NO_DISPLAY) {
            eglDisplay = EGL14.EGL_NO_DISPLAY;
            return false;
        }
        final int[] version = new int[2];
        if (!EGL14.eglInitialize(eglDisplay, version, 0, version, 1)) {
            EGL14.eglTerminate(eglDisplay);
            eglDisplay = EGL14.EGL_NO_DISPLAY;
            return false;
        }
        final int[] configAttribs = {
                EGL14.EGL_RED_SIZE, 8,
                EGL14.EGL_GREEN_SIZE, 8,
                EGL14.EGL_BLUE_SIZE, 8,
                EGL14.EGL_ALPHA_SIZE, 8,
                EGL14.EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
                EGL14.EGL_SURFACE_TYPE, EGL14.EGL_WINDOW_BIT,
                EGL14.EGL_NONE
        };
        final EGLConfig[] configs = new EGLConfig[1];
        final int[] numConfigs = new int[1];
        if (!EGL14.eglChooseConfig(eglDisplay, configAttribs, 0, configs, 0, 1,
                numConfigs, 0) || numConfigs[0] <= 0) {
            return false;
        }
        eglConfig = configs[0];
        final int[] contextAttribs = {
                EGL14.EGL_CONTEXT_CLIENT_VERSION, 3,
                EGL14.EGL_NONE
        };
        eglContext = EGL14.eglCreateContext(eglDisplay, eglConfig,
                EGL14.EGL_NO_CONTEXT, contextAttribs, 0);
        if (eglContext == null || eglContext == EGL14.EGL_NO_CONTEXT) {
            eglContext = EGL14.EGL_NO_CONTEXT;
            return false;
        }
        final int[] surfaceAttribs = {EGL14.EGL_NONE};
        eglSurface = EGL14.eglCreateWindowSurface(eglDisplay, eglConfig, surface,
                surfaceAttribs, 0);
        if (eglSurface == null || eglSurface == EGL14.EGL_NO_SURFACE) {
            eglSurface = EGL14.EGL_NO_SURFACE;
            return false;
        }
        if (!EGL14.eglMakeCurrent(eglDisplay, eglSurface, eglSurface, eglContext)) {
            return false;
        }
        final String glVersion = GLES30.glGetString(GLES30.GL_VERSION);
        if (glVersion == null || !glVersion.startsWith("OpenGL ES 3")) {
            Log.w(TAG, "GLES presenter: unexpected GL_VERSION " + glVersion);
            return false;
        }
        program = createProgram();
        if (program == 0) {
            return false;
        }
        uCurrentLoc = GLES30.glGetUniformLocation(program, "uCurrent");
        uPreviousLoc = GLES30.glGetUniformLocation(program, "uPrevious");
        uFilterLoc = GLES30.glGetUniformLocation(program, "uFilter");
        uMixPrevLoc = GLES30.glGetUniformLocation(program, "uMixPrev");
        uOutSizeLoc = GLES30.glGetUniformLocation(program, "uOutSize");
        if (uCurrentLoc < 0 || uPreviousLoc < 0 || uFilterLoc < 0 ||
                uMixPrevLoc < 0 || uOutSizeLoc < 0) {
            Log.w(TAG, "GLES presenter: missing shader uniform");
            return false;
        }
        GLES30.glGenTextures(2, textures, 0);
        if (textures[0] == 0 || textures[1] == 0) {
            return false;
        }
        for (int i = 0; i < 2; ++i) {
            GLES30.glBindTexture(GLES30.GL_TEXTURE_2D, textures[i]);
            GLES30.glTexParameteri(GLES30.GL_TEXTURE_2D, GLES30.GL_TEXTURE_MIN_FILTER,
                    GLES30.GL_NEAREST);
            GLES30.glTexParameteri(GLES30.GL_TEXTURE_2D, GLES30.GL_TEXTURE_MAG_FILTER,
                    GLES30.GL_NEAREST);
            GLES30.glTexParameteri(GLES30.GL_TEXTURE_2D, GLES30.GL_TEXTURE_WRAP_S,
                    GLES30.GL_CLAMP_TO_EDGE);
            GLES30.glTexParameteri(GLES30.GL_TEXTURE_2D, GLES30.GL_TEXTURE_WRAP_T,
                    GLES30.GL_CLAMP_TO_EDGE);
            GLES30.glTexImage2D(GLES30.GL_TEXTURE_2D, 0, GLES30.GL_RGBA8,
                    SRC_WIDTH, SRC_HEIGHT, 0, GLES30.GL_RGBA, GLES30.GL_UNSIGNED_BYTE,
                    (java.nio.Buffer) null);
        }
        GLES30.glBindTexture(GLES30.GL_TEXTURE_2D, 0);
        final int[] vaos = new int[1];
        GLES30.glGenVertexArrays(1, vaos, 0);
        vao = vaos[0];
        if (vao == 0) {
            return false;
        }
        GLES30.glDisable(GLES30.GL_DEPTH_TEST);
        GLES30.glDisable(GLES30.GL_BLEND);
        GLES30.glDisable(GLES30.GL_CULL_FACE);
        GLES30.glDisable(GLES30.GL_SCISSOR_TEST);
        // Phase 17: optional GPU 3D drawlist renderer. Failure here only
        // disables the 3D offload; the presenter itself stays functional.
        try {
            final GlesPgraphRenderer candidate = new GlesPgraphRenderer();
            if (candidate.initialize() && candidate.initializeTarget(textures[0]) &&
                    candidate.initializeTarget(textures[1])) {
                pgraphRenderer = candidate;
            } else {
                candidate.release();
                pgraphRenderer = null;
                Log.w(TAG, "GLES 3.0 pgraph GPU renderer unavailable; using CPU 3D rasteriser");
            }
        } catch (Throwable error) {
            Log.w(TAG, "GLES 3.0 pgraph GPU renderer init failed", error);
            pgraphRenderer = null;
        }
        return true;
    }

    /** True when the Phase-17 GPU 3D draw-call renderer is available. */
    boolean supportsPgraph() {
        return ready && pgraphRenderer != null;
    }

    /**
     * Phase 18: compact diagnostic summary of the GPU 3D frames rendered
     * since the previous call (draw calls vs raw drawlist commands, average
     * GPU-side frame time), or null when the GPU 3D renderer is inactive or
     * has not rendered since the last call.
     */
    String consumePgraphStatsSummary() {
        final GlesPgraphRenderer renderer = pgraphRenderer;
        if (!ready || renderer == null) {
            return null;
        }
        return renderer.consumeStatsSummary();
    }

    /** Permanently disables the GPU 3D drawlist path for this presenter (fallback). */
    void disablePgraph() {
        final GlesPgraphRenderer renderer = pgraphRenderer;
        pgraphRenderer = null;
        if (renderer != null) {
            try {
                renderer.release();
            } catch (Throwable ignored) {
                // Context may be gone; the CPU path still works.
            }
        }
    }

    private static int compileShader(int type, String source) {
        final int shader = GLES30.glCreateShader(type);
        if (shader == 0) {
            return 0;
        }
        GLES30.glShaderSource(shader, source);
        GLES30.glCompileShader(shader);
        final int[] status = new int[1];
        GLES30.glGetShaderiv(shader, GLES30.GL_COMPILE_STATUS, status, 0);
        if (status[0] != GLES30.GL_TRUE) {
            Log.w(TAG, "GLES presenter shader compile failed: " +
                    GLES30.glGetShaderInfoLog(shader));
            GLES30.glDeleteShader(shader);
            return 0;
        }
        return shader;
    }

    private static int createProgram() {
        final int vertexShader = compileShader(GLES30.GL_VERTEX_SHADER, VERTEX_SHADER);
        if (vertexShader == 0) {
            return 0;
        }
        final int fragmentShader = compileShader(GLES30.GL_FRAGMENT_SHADER, FRAGMENT_SHADER);
        if (fragmentShader == 0) {
            GLES30.glDeleteShader(vertexShader);
            return 0;
        }
        final int prog = GLES30.glCreateProgram();
        if (prog == 0) {
            GLES30.glDeleteShader(vertexShader);
            GLES30.glDeleteShader(fragmentShader);
            return 0;
        }
        GLES30.glAttachShader(prog, vertexShader);
        GLES30.glAttachShader(prog, fragmentShader);
        GLES30.glLinkProgram(prog);
        final int[] status = new int[1];
        GLES30.glGetProgramiv(prog, GLES30.GL_LINK_STATUS, status, 0);
        GLES30.glDeleteShader(vertexShader);
        GLES30.glDeleteShader(fragmentShader);
        if (status[0] != GLES30.GL_TRUE) {
            Log.w(TAG, "GLES presenter program link failed: " +
                    GLES30.glGetProgramInfoLog(prog));
            GLES30.glDeleteProgram(prog);
            return 0;
        }
        return prog;
    }

    private int querySurfaceWidth() {
        queryScratch[0] = 0;
        EGL14.eglQuerySurface(eglDisplay, eglSurface, EGL14.EGL_WIDTH, queryScratch, 0);
        return queryScratch[0];
    }

    private int querySurfaceHeight() {
        queryScratch[0] = 0;
        EGL14.eglQuerySurface(eglDisplay, eglSurface, EGL14.EGL_HEIGHT, queryScratch, 0);
        return queryScratch[0];
    }

    /**
     * Uploads the raw 640x480 ARGB frame from {@code frameRgba} (direct
     * ByteBuffer, capacity >= FRAME_BYTES) and draws it to the surface on the
     * GPU with the selected filter / aspect / interpolation. Returns false on
     * failure so the caller can fall back to the software presenter.
     */
    boolean drawFrame(ByteBuffer frameRgba, int filterMode, boolean interpolate,
                      boolean widescreen) {
        if (!ready || frameRgba == null || eglDisplay == null ||
                eglSurface == null || eglContext == null) {
            return false;
        }
        try {
            if (!EGL14.eglMakeCurrent(eglDisplay, eglSurface, eglSurface, eglContext)) {
                return false;
            }
            final int outW = querySurfaceWidth();
            final int outH = querySurfaceHeight();
            if (outW <= 0 || outH <= 0) {
                return false;
            }
            final int filter = Math.max(0, Math.min(2, filterMode));
            final int glFilter = (filter == 0) ? GLES30.GL_NEAREST : GLES30.GL_LINEAR;

            final int curIdx = currentTextureIndex;
            final int prevIdx = 1 - curIdx;

            frameRgba.position(0);
            GLES30.glActiveTexture(GLES30.GL_TEXTURE0);
            GLES30.glBindTexture(GLES30.GL_TEXTURE_2D, textures[curIdx]);
            GLES30.glTexParameteri(GLES30.GL_TEXTURE_2D, GLES30.GL_TEXTURE_MIN_FILTER, glFilter);
            GLES30.glTexParameteri(GLES30.GL_TEXTURE_2D, GLES30.GL_TEXTURE_MAG_FILTER, glFilter);
            GLES30.glTexSubImage2D(GLES30.GL_TEXTURE_2D, 0, 0, 0, SRC_WIDTH, SRC_HEIGHT,
                    GLES30.GL_RGBA, GLES30.GL_UNSIGNED_BYTE, frameRgba);

            if (interpolate && !hasPrevious) {
                // First interpolated frame: previous = current so the mix has
                // no ghosting from an unwritten texture.
                GLES30.glActiveTexture(GLES30.GL_TEXTURE1);
                GLES30.glBindTexture(GLES30.GL_TEXTURE_2D, textures[prevIdx]);
                GLES30.glTexParameteri(GLES30.GL_TEXTURE_2D, GLES30.GL_TEXTURE_MIN_FILTER,
                        glFilter);
                GLES30.glTexParameteri(GLES30.GL_TEXTURE_2D, GLES30.GL_TEXTURE_MAG_FILTER,
                        glFilter);
                GLES30.glTexSubImage2D(GLES30.GL_TEXTURE_2D, 0, 0, 0, SRC_WIDTH, SRC_HEIGHT,
                        GLES30.GL_RGBA, GLES30.GL_UNSIGNED_BYTE, frameRgba);
            }

            final boolean presented = presentCurrent(curIdx, prevIdx, filter, glFilter,
                    (interpolate && hasPrevious) ? 0.5f : 0.0f, outW, outH, widescreen, true);
            if (presented) {
                markPresented(filter, widescreen, false);
            }
            return presented;
        } catch (Throwable error) {
            Log.w(TAG, "GLES presenter draw failed", error);
            return false;
        }
    }

    /**
     * Phase 21: remembers the presentation that just reached the surface so
     * holdLastGpuFrame() can skip a redundant swap when nothing changed.
     */
    private void markPresented(int filter, boolean widescreen, boolean gpuFront) {
        lastPresentedValid = true;
        lastPresentedGpuFront = gpuFront;
        lastPresentedFilter = filter;
        lastPresentedWidescreen = widescreen;
    }

    /**
     * Phase 17: renders a captured NV2A PGRAPH drawlist on the GPU into the
     * offscreen FBO (colours land in the current frame texture) and then
     * presents it through the same Phase-16 shader (scaling, 4:3/16:9,
     * Nearest/Bilinear/Sharpen, optional 50:50 frame interpolation).
     *
     * <p>Returns false on any GL / FBO / drawlist failure so PlayerActivity
     * disables the GPU 3D offload and falls back to the CPU rasteriser and
     * software-frame presenter.
     */
    boolean drawGpuFrame(ByteBuffer drawList, int byteCount, int filterMode,
                         boolean interpolate, boolean widescreen) {
        if (!ready || pgraphRenderer == null || drawList == null || byteCount < 20) {
            return false;
        }
        try {
            if (!EGL14.eglMakeCurrent(eglDisplay, eglSurface, eglSurface, eglContext)) {
                return false;
            }
            final int outW = querySurfaceWidth();
            final int outH = querySurfaceHeight();
            if (outW <= 0 || outH <= 0) {
                return false;
            }
            final int filter = Math.max(0, Math.min(2, filterMode));
            final int glFilter = (filter == 0) ? GLES30.GL_NEAREST : GLES30.GL_LINEAR;
            final int curIdx = currentTextureIndex;
            final int prevIdx = 1 - curIdx;

            // Do not keep the render target texture bound to a unit while the
            // FBO renders into it (avoids a feedback loop on strict drivers).
            GLES30.glActiveTexture(GLES30.GL_TEXTURE0);
            GLES30.glBindTexture(GLES30.GL_TEXTURE_2D, 0);
            if (!pgraphRenderer.render(drawList, byteCount, textures[curIdx])) {
                try {
                    GLES30.glBindFramebuffer(GLES30.GL_FRAMEBUFFER, 0);
                } catch (Throwable ignored) {
                }
                return false;
            }
            if (interpolate && !hasPrevious) {
                // First interpolated frame: previous = just rendered frame.
                GLES30.glBindFramebuffer(GLES30.GL_FRAMEBUFFER, pgraphRenderer.framebufferId());
                GLES30.glActiveTexture(GLES30.GL_TEXTURE0);
                GLES30.glBindTexture(GLES30.GL_TEXTURE_2D, textures[prevIdx]);
                GLES30.glTexParameteri(GLES30.GL_TEXTURE_2D, GLES30.GL_TEXTURE_MIN_FILTER, glFilter);
                GLES30.glTexParameteri(GLES30.GL_TEXTURE_2D, GLES30.GL_TEXTURE_MAG_FILTER, glFilter);
                GLES30.glCopyTexSubImage2D(GLES30.GL_TEXTURE_2D, 0, 0, 0, 0, 0,
                        SRC_WIDTH, SRC_HEIGHT);
                GLES30.glBindFramebuffer(GLES30.GL_FRAMEBUFFER, 0);
            }
            final boolean presented = presentCurrent(curIdx, prevIdx, filter, glFilter,
                    (interpolate && hasPrevious) ? 0.5f : 0.0f, outW, outH, widescreen, true);
            if (presented) {
                hasGpuFrontFrame = true;
                markPresented(filter, widescreen, true);
            }
            return presented;
        } catch (Throwable error) {
            Log.w(TAG, "GLES presenter GPU frame failed", error);
            try {
                GLES30.glBindFramebuffer(GLES30.GL_FRAMEBUFFER, 0);
            } catch (Throwable ignored) {
            }
            return false;
        }
    }

    /**
     * Phase 20: re-presents the last completed GPU frame without drawing a new
     * one. Called when the native completed-frame gate has no new completed
     * frame ready (the guest is mid-frame on its 60 Hz scanout cadence): the
     * previous completed frame stays on screen instead of a black/partial
     * mid-frame drawlist. The next drawGpuFrame() still renders into the other
     * frame texture and mixes against this last frame. Returns false when no
     * GPU frame has been presented yet (boot / 2D-only title) or the swap
     * fails; the caller then uses the software-frame path.
     */
    boolean holdLastGpuFrame(int filterMode, boolean widescreen) {
        if (!ready || !hasGpuFrontFrame || eglDisplay == null ||
                eglDisplay == EGL14.EGL_NO_DISPLAY || eglSurface == null ||
                eglSurface == EGL14.EGL_NO_SURFACE || eglContext == null ||
                eglContext == EGL14.EGL_NO_CONTEXT) {
            return false;
        }
        final int filter = Math.max(0, Math.min(2, filterMode));
        // Phase 21: the completed GPU front frame is already on screen and the
        // filter / aspect did not change — the BufferQueue still holds it, so
        // skip eglMakeCurrent + glDraw + eglSwapBuffers entirely. This removes
        // a redundant vsync block / swap on every held pull (60 FPS stutter).
        if (lastPresentedValid && lastPresentedGpuFront &&
                lastPresentedFilter == filter &&
                lastPresentedWidescreen == widescreen) {
            return true;
        }
        try {
            if (!EGL14.eglMakeCurrent(eglDisplay, eglSurface, eglSurface, eglContext)) {
                return false;
            }
            final int outW = querySurfaceWidth();
            final int outH = querySurfaceHeight();
            if (outW <= 0 || outH <= 0) {
                return false;
            }
            final int glFilter = (filter == 0) ? GLES30.GL_NEAREST : GLES30.GL_LINEAR;
            // presentCurrent() advances currentTextureIndex to the next render
            // target, so the texture presented last is the other one.
            final int lastIdx = 1 - currentTextureIndex;
            // Same texture as current and previous with mixPrev = 0: the
            // interpolation filter is a no-op and the image is exact. No
            // rotation: the next completed frame still renders into the other
            // texture and mixes against this last frame.
            final boolean presented = presentCurrent(lastIdx, lastIdx, filter, glFilter, 0.0f,
                    outW, outH, widescreen, false);
            if (presented) {
                markPresented(filter, widescreen, true);
            }
            return presented;
        } catch (Throwable error) {
            Log.w(TAG, "GLES presenter hold failed", error);
            return false;
        }
    }

    /** Presents textures[curIdx] (with textures[prevIdx] when mixing) on the EGL surface. */
    private boolean presentCurrent(int curIdx, int prevIdx, int filter, int glFilter,
                                   float mixPrev, int outW, int outH, boolean widescreen,
                                   boolean advance) {
        // Letter-boxed destination rectangle: 4:3 (native 640x480) or the
        // 16:9 widescreen stretch, centred on the surface.
        final float aspect = widescreen ? (16.0f / 9.0f) : (4.0f / 3.0f);
        int drawW = outW;
        int drawH = Math.round(outW / aspect);
        if (drawH > outH) {
            drawH = outH;
            drawW = Math.round(outH * aspect);
        }
        if (drawW < 1) {
            drawW = 1;
        }
        if (drawH < 1) {
            drawH = 1;
        }
        final int left = (outW - drawW) / 2;
        final int top = (outH - drawH) / 2;

        GLES30.glBindFramebuffer(GLES30.GL_FRAMEBUFFER, 0);
        GLES30.glDisable(GLES30.GL_DEPTH_TEST);
        GLES30.glDisable(GLES30.GL_SCISSOR_TEST);
        GLES30.glDisable(GLES30.GL_CULL_FACE);
        GLES30.glDisable(GLES30.GL_BLEND);
        GLES30.glColorMask(true, true, true, true);
        GLES30.glDepthMask(true);
        GLES30.glViewport(0, 0, outW, outH);
        GLES30.glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
        GLES30.glClear(GLES30.GL_COLOR_BUFFER_BIT);
        GLES30.glViewport(left, top, drawW, drawH);

        GLES30.glUseProgram(program);
        GLES30.glActiveTexture(GLES30.GL_TEXTURE0);
        GLES30.glBindTexture(GLES30.GL_TEXTURE_2D, textures[curIdx]);
        GLES30.glTexParameteri(GLES30.GL_TEXTURE_2D, GLES30.GL_TEXTURE_MIN_FILTER, glFilter);
        GLES30.glTexParameteri(GLES30.GL_TEXTURE_2D, GLES30.GL_TEXTURE_MAG_FILTER, glFilter);
        GLES30.glUniform1i(uCurrentLoc, 0);
        GLES30.glActiveTexture(GLES30.GL_TEXTURE1);
        GLES30.glBindTexture(GLES30.GL_TEXTURE_2D, textures[prevIdx]);
        GLES30.glTexParameteri(GLES30.GL_TEXTURE_2D, GLES30.GL_TEXTURE_MIN_FILTER, glFilter);
        GLES30.glTexParameteri(GLES30.GL_TEXTURE_2D, GLES30.GL_TEXTURE_MAG_FILTER, glFilter);
        GLES30.glUniform1i(uPreviousLoc, 1);
        GLES30.glUniform1i(uFilterLoc, filter);
        GLES30.glUniform1f(uMixPrevLoc, mixPrev);
        GLES30.glUniform2f(uOutSizeLoc, (float) drawW, (float) drawH);
        GLES30.glBindVertexArray(vao);
        GLES30.glDrawArrays(GLES30.GL_TRIANGLE_STRIP, 0, 4);
        GLES30.glBindVertexArray(0);
        GLES30.glActiveTexture(GLES30.GL_TEXTURE0);

        if (!EGL14.eglSwapBuffers(eglDisplay, eglSurface)) {
            Log.w(TAG, "eglSwapBuffers failed: 0x" +
                    Integer.toHexString(EGL14.eglGetError()));
            return false;
        }
        if (advance) {
            // The frame just drawn becomes the previous frame for interpolation.
            currentTextureIndex = prevIdx;
            hasPrevious = true;
        }
        return true;
    }

    /** Releases every EGL / GLES object (safe to call more than once). */
    void release() {
        ready = false;
        hasPrevious = false;
        hasGpuFrontFrame = false;
        lastPresentedValid = false;
        lastPresentedGpuFront = false;
        lastPresentedFilter = -1;
        lastPresentedWidescreen = false;
        try {
            if (eglDisplay != null && eglDisplay != EGL14.EGL_NO_DISPLAY) {
                try {
                    EGL14.eglMakeCurrent(eglDisplay, EGL14.EGL_NO_SURFACE,
                            EGL14.EGL_NO_SURFACE, EGL14.EGL_NO_CONTEXT);
                } catch (Throwable ignored) {
                    // Context may already be gone.
                }
                if (pgraphRenderer != null) {
                    try {
                        pgraphRenderer.release();
                    } catch (Throwable ignored) {
                        // Ignore GL errors while tearing down.
                    }
                    pgraphRenderer = null;
                }
                if (program != 0) {
                    try {
                        GLES30.glDeleteProgram(program);
                    } catch (Throwable ignored) {
                        // Ignore GL errors while tearing down.
                    }
                    program = 0;
                }
                if (textures[0] != 0 || textures[1] != 0) {
                    try {
                        GLES30.glDeleteTextures(2, textures, 0);
                    } catch (Throwable ignored) {
                        // Ignore GL errors while tearing down.
                    }
                    textures[0] = 0;
                    textures[1] = 0;
                }
                if (vao != 0) {
                    try {
                        GLES30.glDeleteVertexArrays(1, new int[]{vao}, 0);
                    } catch (Throwable ignored) {
                        // Ignore GL errors while tearing down.
                    }
                    vao = 0;
                }
                if (eglSurface != null && eglSurface != EGL14.EGL_NO_SURFACE) {
                    try {
                        EGL14.eglDestroySurface(eglDisplay, eglSurface);
                    } catch (Throwable ignored) {
                        // Surface may already be gone.
                    }
                }
                eglSurface = EGL14.EGL_NO_SURFACE;
                if (eglContext != null && eglContext != EGL14.EGL_NO_CONTEXT) {
                    try {
                        EGL14.eglDestroyContext(eglDisplay, eglContext);
                    } catch (Throwable ignored) {
                        // Context may already be gone.
                    }
                }
                eglContext = EGL14.EGL_NO_CONTEXT;
                try {
                    EGL14.eglTerminate(eglDisplay);
                } catch (Throwable ignored) {
                    // Display may already be gone.
                }
            }
        } catch (Throwable ignored) {
            // Never let presenter teardown crash the player.
        } finally {
            eglDisplay = EGL14.EGL_NO_DISPLAY;
            eglConfig = null;
            eglSurface = EGL14.EGL_NO_SURFACE;
            eglContext = EGL14.EGL_NO_CONTEXT;
            program = 0;
            vao = 0;
            textures[0] = 0;
            textures[1] = 0;
            pgraphRenderer = null;
            ready = false;
        }
    }
}
