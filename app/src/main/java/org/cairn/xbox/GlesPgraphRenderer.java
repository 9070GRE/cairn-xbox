package org.cairn.xbox;

import android.opengl.GLES30;
import android.util.Log;

import java.nio.Buffer;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.FloatBuffer;

/**
 * Phase-17 OpenGL ES 3.0 GPU 3D draw-call renderer.
 *
 * <p>Executes the frame-scoped NV2A PGRAPH drawlist recorded by the native
 * core (Nv2aPgraph GPU capture, serialised as the little-endian "CGD1" stream
 * by NativeBridge.nativeRenderGpuDrawList) directly on the GPU:
 * <ul>
 *   <li>CLEAR commands: scissored glClear of the full surface or a
 *       sub-rectangle (the nxdk debug text is drawn by the guest as white
 *       CLEAR_SURFACE rectangles, so recording every clear keeps the
 *       "TRIANGLE DEMO / FRAMES:" text without any CPU overlay or readback),</li>
 *   <li>TRIANGLE commands: screen-space vertices + RGBA vertex colours + UV,
 *       depth test / depth func / depth mask, RGB colour mask, clip-rect
 *       scissor and optional texture-0 sampling, drawn with GLSL ES 3.00
 *       shaders into an offscreen FBO (640x480 RGBA8 + depth renderbuffer)
 *       whose colour texture is one of the GlesPresenter's frame textures, so
 *       the existing Phase-16 presenter shader (Nearest/Bilinear/Sharpen,
 *       4:3/16:9, 50:50 frame interpolation) presents it unchanged.</li>
 * </ul>
 *
 * <p>This class is only used inside the EGL/GLES 3.0 context owned by
 * {@link GlesPresenter} on the {@code cairn-render} thread. Every failure
 * (FBO incomplete, GL error, malformed stream) returns false instead of
 * throwing so PlayerActivity can disable the GPU 3D path and fall back to the
 * CPU rasteriser / Phase-16 software-frame presenter.
 */
final class GlesPgraphRenderer {
    private static final String TAG = "CAIRNX";

    static final int WIDTH = 640;
    static final int HEIGHT = 480;
    static final int MAX_TEXTURES = 4;
    private static final int MAX_COMMANDS = 4096;

    private static final int CMD_CLEAR = 1;
    private static final int CMD_TRIANGLE = 2;

    // Screen-space pixels (top-left origin, y down) -> clip space. z is 0..1
    // (smaller = nearer), mapped to NDC -1..1 so the default depth range puts
    // it back to 0..1 in the depth buffer, matching the CPU rasteriser.
    private static final String VERTEX_SHADER =
            "#version 300 es\n" +
            "layout(location = 0) in vec3 aPos;\n" +
            "layout(location = 1) in vec4 aColor;\n" +
            "layout(location = 2) in vec2 aUv;\n" +
            "uniform vec2 uViewport;\n" +
            "out vec4 vColor;\n" +
            "out vec2 vUv;\n" +
            "void main() {\n" +
            "  vColor = aColor;\n" +
            "  vUv = aUv;\n" +
            "  gl_Position = vec4(aPos.x / uViewport.x * 2.0 - 1.0,\n" +
            "                     1.0 - aPos.y / uViewport.y * 2.0,\n" +
            "                     aPos.z * 2.0 - 1.0, 1.0);\n" +
            "}\n";

    private static final String FRAGMENT_SHADER =
            "#version 300 es\n" +
            "precision highp float;\n" +
            "uniform sampler2D uTexture;\n" +
            "uniform int uHasTexture;\n" +
            "in vec4 vColor;\n" +
            "in vec2 vUv;\n" +
            "out vec4 oColor;\n" +
            "void main() {\n" +
            "  vec3 rgb = vColor.rgb;\n" +
            "  if (uHasTexture != 0) {\n" +
            "    vec4 t = texture(uTexture, vUv);\n" +
            "    rgb *= t.rgb;\n" +
            "  }\n" +
            "  oColor = vec4(clamp(rgb, 0.0, 1.0), 1.0);\n" +
            "}\n";

    private int program = 0;
    private int uViewportLoc = -1;
    private int uTextureLoc = -1;
    private int uHasTextureLoc = -1;
    private int fbo = 0;
    private int depthRbo = 0;
    private int vbo = 0;
    private int vao = 0;
    private final int[] textures = new int[MAX_TEXTURES];
    private int textureCount = 0;
    private final FloatBuffer vertexScratch =
            ByteBuffer.allocateDirect(27 * 4).order(ByteOrder.nativeOrder()).asFloatBuffer();
    private int attachedColorTexture = 0;
    private boolean ready = false;

    /** GL id of the offscreen FBO used as the 3D render target. */
    int framebufferId() {
        return fbo;
    }

    /**
     * Attaches {@code colorTexture} to the FBO and initialises it to opaque
     * black with depth 1.0, matching Nv2aPgraph's power-on host surface.
     */
    boolean initializeTarget(int colorTexture) {
        if (!ready || colorTexture == 0) {
            return false;
        }
        try {
            GLES30.glBindFramebuffer(GLES30.GL_FRAMEBUFFER, fbo);
            GLES30.glFramebufferTexture2D(GLES30.GL_FRAMEBUFFER, GLES30.GL_COLOR_ATTACHMENT0,
                    GLES30.GL_TEXTURE_2D, colorTexture, 0);
            attachedColorTexture = colorTexture;
            if (GLES30.glCheckFramebufferStatus(GLES30.GL_FRAMEBUFFER) !=
                    GLES30.GL_FRAMEBUFFER_COMPLETE) {
                GLES30.glBindFramebuffer(GLES30.GL_FRAMEBUFFER, 0);
                return false;
            }
            GLES30.glViewport(0, 0, WIDTH, HEIGHT);
            GLES30.glDisable(GLES30.GL_SCISSOR_TEST);
            GLES30.glDisable(GLES30.GL_DEPTH_TEST);
            GLES30.glColorMask(true, true, true, true);
            GLES30.glDepthMask(true);
            GLES30.glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
            GLES30.glClearDepthf(1.0f);
            GLES30.glClear(GLES30.GL_COLOR_BUFFER_BIT | GLES30.GL_DEPTH_BUFFER_BIT);
            GLES30.glBindFramebuffer(GLES30.GL_FRAMEBUFFER, 0);
            return GLES30.glGetError() == GLES30.GL_NO_ERROR;
        } catch (Throwable error) {
            Log.w(TAG, "GLES pgraph: target init failed", error);
            try {
                GLES30.glBindFramebuffer(GLES30.GL_FRAMEBUFFER, 0);
            } catch (Throwable ignored) {
            }
            return false;
        }
    }

    /** Creates the program, VBO/VAO, depth renderbuffer and FBO (never throws). */
    boolean initialize() {
        try {
            program = createProgram();
            if (program == 0) {
                return false;
            }
            uViewportLoc = GLES30.glGetUniformLocation(program, "uViewport");
            uTextureLoc = GLES30.glGetUniformLocation(program, "uTexture");
            uHasTextureLoc = GLES30.glGetUniformLocation(program, "uHasTexture");
            if (uViewportLoc < 0 || uTextureLoc < 0 || uHasTextureLoc < 0) {
                Log.w(TAG, "GLES pgraph renderer: missing shader uniform");
                release();
                return false;
            }
            final int[] buffers = new int[1];
            GLES30.glGenBuffers(1, buffers, 0);
            vbo = buffers[0];
            final int[] framebuffers = new int[1];
            GLES30.glGenFramebuffers(1, framebuffers, 0);
            fbo = framebuffers[0];
            if (vbo == 0 || fbo == 0) {
                release();
                return false;
            }
            final int[] arrays = new int[1];
            GLES30.glGenVertexArrays(1, arrays, 0);
            vao = arrays[0];
            if (vao == 0) {
                release();
                return false;
            }
            GLES30.glBindVertexArray(vao);
            GLES30.glBindBuffer(GLES30.GL_ARRAY_BUFFER, vbo);
            GLES30.glBufferData(GLES30.GL_ARRAY_BUFFER, 3 * 9 * 4, null, GLES30.GL_DYNAMIC_DRAW);
            GLES30.glEnableVertexAttribArray(0);
            GLES30.glVertexAttribPointer(0, 3, GLES30.GL_FLOAT, false, 36, 0);
            GLES30.glEnableVertexAttribArray(1);
            GLES30.glVertexAttribPointer(1, 4, GLES30.GL_FLOAT, false, 36, 12);
            GLES30.glEnableVertexAttribArray(2);
            GLES30.glVertexAttribPointer(2, 2, GLES30.GL_FLOAT, false, 36, 28);
            GLES30.glBindVertexArray(0);
            GLES30.glBindBuffer(GLES30.GL_ARRAY_BUFFER, 0);

            final int[] renderbuffers = new int[1];
            GLES30.glGenRenderbuffers(1, renderbuffers, 0);
            depthRbo = renderbuffers[0];
            if (depthRbo == 0) {
                release();
                return false;
            }
            GLES30.glBindRenderbuffer(GLES30.GL_RENDERBUFFER, depthRbo);
            GLES30.glRenderbufferStorage(GLES30.GL_RENDERBUFFER, GLES30.GL_DEPTH_COMPONENT24,
                    WIDTH, HEIGHT);
            GLES30.glBindRenderbuffer(GLES30.GL_RENDERBUFFER, 0);
            GLES30.glBindFramebuffer(GLES30.GL_FRAMEBUFFER, fbo);
            GLES30.glFramebufferRenderbuffer(GLES30.GL_FRAMEBUFFER,
                    GLES30.GL_DEPTH_ATTACHMENT, GLES30.GL_RENDERBUFFER, depthRbo);
            GLES30.glBindFramebuffer(GLES30.GL_FRAMEBUFFER, 0);

            if (textures[0] == 0) {
                GLES30.glGenTextures(MAX_TEXTURES, textures, 0);
            }
            attachedColorTexture = 0;
            ready = true;
            return true;
        } catch (Throwable error) {
            Log.w(TAG, "GLES pgraph renderer init failed", error);
            release();
            return false;
        }
    }

    boolean isReady() {
        return ready;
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
            Log.w(TAG, "GLES pgraph shader compile failed: " +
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
            Log.w(TAG, "GLES pgraph program link failed: " +
                    GLES30.glGetProgramInfoLog(prog));
            GLES30.glDeleteProgram(prog);
            return 0;
        }
        return prog;
    }

    /**
     * Renders the serialised drawlist in {@code drawList} into the offscreen
     * FBO whose colour attachment is {@code colorTexture} (a 640x480 RGBA8
     * texture owned by GlesPresenter). On success the default framebuffer 0
     * is bound again, scissor/depth test are disabled and the colour mask is
     * fully enabled, ready for the presenter shader. Returns false on any GL
     * error or malformed stream.
     */
    boolean render(ByteBuffer drawList, int byteCount, int colorTexture) {
        if (!ready || drawList == null || colorTexture == 0 || byteCount < 20) {
            return false;
        }
        try {
            final int magic = drawList.getInt(0);
            final int version = drawList.getInt(4);
            final int commandCount = drawList.getInt(8);
            final int textureCount = drawList.getInt(12);
            if (magic != 0x31444743 || version != 1 || commandCount < 0 ||
                    commandCount > MAX_COMMANDS || textureCount < 0 || textureCount > MAX_TEXTURES) {
                Log.w(TAG, "GLES pgraph: bad drawlist header");
                return false;
            }
            // Drain any stale error (bounded) so the check below reflects
            // this frame.
            for (int drain = 0; drain < 8; ++drain) {
                if (GLES30.glGetError() == GLES30.GL_NO_ERROR) {
                    break;
                }
            }
            int cursor = 20;
            // --- texture snapshots (RGBA8888) ---
            for (int i = 0; i < textureCount; ++i) {
                if (cursor + 8 > byteCount) {
                    return false;
                }
                final int w = drawList.getShort(cursor) & 0xFFFF;
                final int h = drawList.getShort(cursor + 2) & 0xFFFF;
                cursor += 8;
                final int bytes = w * h * 4;
                if (w <= 0 || h <= 0 || w > 512 || h > 512 || cursor + bytes > byteCount) {
                    return false;
                }
                final ByteBuffer slice = drawList.duplicate();
                slice.order(ByteOrder.LITTLE_ENDIAN);
                slice.position(cursor);
                slice.limit(cursor + bytes);
                GLES30.glActiveTexture(GLES30.GL_TEXTURE0);
                GLES30.glBindTexture(GLES30.GL_TEXTURE_2D, textures[i]);
                GLES30.glTexParameteri(GLES30.GL_TEXTURE_2D, GLES30.GL_TEXTURE_WRAP_S,
                        GLES30.GL_CLAMP_TO_EDGE);
                GLES30.glTexParameteri(GLES30.GL_TEXTURE_2D, GLES30.GL_TEXTURE_WRAP_T,
                        GLES30.GL_CLAMP_TO_EDGE);
                GLES30.glTexImage2D(GLES30.GL_TEXTURE_2D, 0, GLES30.GL_RGBA8, w, h, 0,
                        GLES30.GL_RGBA, GLES30.GL_UNSIGNED_BYTE, slice);
                cursor += bytes;
            }
            this.textureCount = textureCount;
            GLES30.glActiveTexture(GLES30.GL_TEXTURE0);
            GLES30.glBindTexture(GLES30.GL_TEXTURE_2D, 0);

            // --- attach the presenter's frame texture as the FBO colour target ---
            GLES30.glBindFramebuffer(GLES30.GL_FRAMEBUFFER, fbo);
            if (attachedColorTexture != colorTexture) {
                GLES30.glFramebufferTexture2D(GLES30.GL_FRAMEBUFFER, GLES30.GL_COLOR_ATTACHMENT0,
                        GLES30.GL_TEXTURE_2D, colorTexture, 0);
                attachedColorTexture = colorTexture;
            }
            if (GLES30.glCheckFramebufferStatus(GLES30.GL_FRAMEBUFFER) !=
                    GLES30.GL_FRAMEBUFFER_COMPLETE) {
                Log.w(TAG, "GLES pgraph: FBO incomplete");
                return false;
            }
            GLES30.glViewport(0, 0, WIDTH, HEIGHT);
            GLES30.glDisable(GLES30.GL_BLEND);
            GLES30.glDisable(GLES30.GL_CULL_FACE);
            GLES30.glDisable(GLES30.GL_SCISSOR_TEST);
            GLES30.glDisable(GLES30.GL_DEPTH_TEST);
            GLES30.glColorMask(true, true, true, true);
            GLES30.glDepthMask(true);
            GLES30.glUseProgram(program);
            GLES30.glUniform2f(uViewportLoc, (float) WIDTH, (float) HEIGHT);
            GLES30.glActiveTexture(GLES30.GL_TEXTURE0);
            GLES30.glUniform1i(uTextureLoc, 0);

            for (int commandIndex = 0; commandIndex < commandCount; ++commandIndex) {
                if (cursor + 4 > byteCount) {
                    return false;
                }
                final int type = drawList.get(cursor) & 0xFF;
                final int flags = drawList.get(cursor + 1) & 0xFF;
                final int colorMask = drawList.get(cursor + 2) & 0xFF;
                final int depthFuncValue = drawList.get(cursor + 3) & 0xFF;
                if (type == CMD_CLEAR) {
                    if (cursor + 20 > byteCount) {
                        return false;
                    }
                    final int x0 = drawList.getShort(cursor + 4) & 0xFFFF;
                    final int y0 = drawList.getShort(cursor + 6) & 0xFFFF;
                    final int x1 = drawList.getShort(cursor + 8) & 0xFFFF;
                    final int y1 = drawList.getShort(cursor + 10) & 0xFFFF;
                    final int color = drawList.getInt(cursor + 12);
                    final float depth = drawList.getFloat(cursor + 16);
                    cursor += 20;
                    final boolean clearColor = (flags & 1) != 0;
                    final boolean clearDepth = (flags & 2) != 0;
                    if (!clearColor && !clearDepth) {
                        continue;
                    }
                    final int scissorW = x1 - x0 + 1;
                    final int scissorH = y1 - y0 + 1;
                    if (scissorW <= 0 || scissorH <= 0) {
                        continue;
                    }
                    GLES30.glEnable(GLES30.GL_SCISSOR_TEST);
                    // GL scissor origin is bottom-left; the drawlist rect is
                    // top-left inclusive.
                    GLES30.glScissor(x0, HEIGHT - 1 - y1, scissorW, scissorH);
                    GLES30.glDisable(GLES30.GL_DEPTH_TEST);
                    final float r = ((color >> 16) & 0xFF) / 255.0f;
                    final float g = ((color >> 8) & 0xFF) / 255.0f;
                    final float b = (color & 0xFF) / 255.0f;
                    GLES30.glClearColor(r, g, b, 1.0f);
                    int clearBits = 0;
                    if (clearColor) {
                        final boolean mr = (colorMask & 1) != 0;
                        final boolean mg = (colorMask & 2) != 0;
                        final boolean mb = (colorMask & 4) != 0;
                        GLES30.glColorMask(mr, mg, mb, true);
                        clearBits |= GLES30.GL_COLOR_BUFFER_BIT;
                    }
                    if (clearDepth) {
                        GLES30.glDepthMask(true);
                        GLES30.glClearDepthf(depth);
                        clearBits |= GLES30.GL_DEPTH_BUFFER_BIT;
                    }
                    GLES30.glClear(clearBits);
                } else if (type == CMD_TRIANGLE) {
                    if (cursor + 124 > byteCount) {
                        return false;
                    }
                    final int clipX0 = drawList.getShort(cursor + 4) & 0xFFFF;
                    final int clipY0 = drawList.getShort(cursor + 6) & 0xFFFF;
                    final int clipX1 = drawList.getShort(cursor + 8) & 0xFFFF;
                    final int clipY1 = drawList.getShort(cursor + 10) & 0xFFFF;
                    final int textureIndex = drawList.getShort(cursor + 12) & 0xFFFF;
                    final int vertexBase = cursor + 16;
                    cursor += 124;
                    final int scissorW = clipX1 - clipX0;
                    final int scissorH = clipY1 - clipY0;
                    if (scissorW <= 0 || scissorH <= 0) {
                        continue;
                    }
                    GLES30.glEnable(GLES30.GL_SCISSOR_TEST);
                    GLES30.glScissor(clipX0, HEIGHT - clipY1, scissorW, scissorH);
                    final boolean depthTest = (flags & 1) != 0;
                    final boolean depthWrite = (flags & 2) != 0;
                    final boolean bilinear = (flags & 4) != 0;
                    final boolean hasTexture = (flags & 8) != 0 && textureIndex < textureCount;
                    if ((flags & 8) != 0 && textureIndex >= textureCount) {
                        return false;
                    }
                    if (depthTest) {
                        GLES30.glEnable(GLES30.GL_DEPTH_TEST);
                        GLES30.glDepthFunc(0x0200 + depthFuncValue);
                    } else {
                        GLES30.glDisable(GLES30.GL_DEPTH_TEST);
                    }
                    GLES30.glDepthMask(depthWrite);
                    GLES30.glColorMask((colorMask & 1) != 0, (colorMask & 2) != 0,
                            (colorMask & 4) != 0, true);
                    if (hasTexture) {
                        GLES30.glActiveTexture(GLES30.GL_TEXTURE0);
                        GLES30.glBindTexture(GLES30.GL_TEXTURE_2D, textures[textureIndex]);
                        final int glFilter = bilinear ? GLES30.GL_LINEAR : GLES30.GL_NEAREST;
                        GLES30.glTexParameteri(GLES30.GL_TEXTURE_2D, GLES30.GL_TEXTURE_MIN_FILTER,
                                glFilter);
                        GLES30.glTexParameteri(GLES30.GL_TEXTURE_2D, GLES30.GL_TEXTURE_MAG_FILTER,
                                glFilter);
                    }
                    GLES30.glUniform1i(uHasTextureLoc, hasTexture ? 1 : 0);

                    vertexScratch.position(0);
                    for (int k = 0; k < 27; ++k) {
                        vertexScratch.put(drawList.getFloat(vertexBase + k * 4));
                    }
                    vertexScratch.position(0);
                    GLES30.glBindVertexArray(vao);
                    GLES30.glBindBuffer(GLES30.GL_ARRAY_BUFFER, vbo);
                    GLES30.glBufferSubData(GLES30.GL_ARRAY_BUFFER, 0, 3 * 9 * 4, vertexScratch);
                    GLES30.glDrawArrays(GLES30.GL_TRIANGLES, 0, 3);
                } else {
                    Log.w(TAG, "GLES pgraph: unknown command type " + type);
                    return false;
                }
            }

            GLES30.glBindVertexArray(0);
            GLES30.glBindBuffer(GLES30.GL_ARRAY_BUFFER, 0);
            GLES30.glDisable(GLES30.GL_SCISSOR_TEST);
            GLES30.glDisable(GLES30.GL_DEPTH_TEST);
            GLES30.glColorMask(true, true, true, true);
            GLES30.glDepthMask(true);
            GLES30.glBindFramebuffer(GLES30.GL_FRAMEBUFFER, 0);
            final int error = GLES30.glGetError();
            if (error != GLES30.GL_NO_ERROR) {
                Log.w(TAG, "GLES pgraph: GL error 0x" + Integer.toHexString(error));
                return false;
            }
            // Keep the FBO attached (and bound) only when the caller asked to
            // copy the rendered frame; callers needing the default framebuffer
            // re-bind it in GlesPresenter.
            return true;
        } catch (Throwable error) {
            Log.w(TAG, "GLES pgraph: render failed", error);
            return false;
        }
    }

    /** Releases every GL object (safe to call more than once). */
    void release() {
        ready = false;
        try {
            if (textures[0] != 0 || textures[1] != 0 || textures[2] != 0 || textures[3] != 0) {
                try {
                    GLES30.glDeleteTextures(MAX_TEXTURES, textures, 0);
                } catch (Throwable ignored) {
                    // Context may already be gone.
                }
            }
            for (int i = 0; i < MAX_TEXTURES; ++i) {
                textures[i] = 0;
            }
            if (vbo != 0) {
                try {
                    GLES30.glDeleteBuffers(1, new int[]{vbo}, 0);
                } catch (Throwable ignored) {
                    // Context may already be gone.
                }
                vbo = 0;
            }
            if (fbo != 0) {
                try {
                    GLES30.glDeleteFramebuffers(1, new int[]{fbo}, 0);
                } catch (Throwable ignored) {
                    // Context may already be gone.
                }
                fbo = 0;
            }
            if (vao != 0) {
                try {
                    GLES30.glDeleteVertexArrays(1, new int[]{vao}, 0);
                } catch (Throwable ignored) {
                    // Context may already be gone.
                }
                vao = 0;
            }
            if (depthRbo != 0) {
                try {
                    GLES30.glDeleteRenderbuffers(1, new int[]{depthRbo}, 0);
                } catch (Throwable ignored) {
                    // Context may already be gone.
                }
                depthRbo = 0;
            }
            if (program != 0) {
                try {
                    GLES30.glDeleteProgram(program);
                } catch (Throwable ignored) {
                    // Context may already be gone.
                }
                program = 0;
            }
        } catch (Throwable ignored) {
            // Never let teardown crash the player.
        } finally {
            attachedColorTexture = 0;
            textureCount = 0;
            ready = false;
        }
    }
}
