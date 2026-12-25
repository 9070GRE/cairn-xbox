package org.cairn.xbox;

import android.opengl.GLES30;
import android.util.Log;

import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.FloatBuffer;
import java.util.Locale;

/**
 * OpenGL ES 3.0 GPU 3D draw-call renderer (Phase 17, batched in Phase 18).
 *
 * <p>Executes the frame-scoped NV2A PGRAPH drawlist recorded by the native
 * core (Nv2aPgraph GPU capture, serialised as the little-endian "CGD1" stream
 * by NativeBridge.nativeRenderGpuDrawList) directly on the GPU:
 * <ul>
 *   <li>CLEAR commands: the nxdk debug text is drawn by the guest as
 *       ~190-640 partial white CLEAR_SURFACE rectangles per frame. Calling a
 *       scissored glClear for each one forced a tile load/store and render
 *       pass split per clear on the Galaxy A15's tile-based Mali-G57 MC2 and
 *       dropped the live frame rate to ~3.5 FPS. Phase 18 batches them exactly
 *       like the native {@code planGpuDrawBatches()} plan (see
 *       nv2a_gpu_drawlist.cpp):
 *       <ul>
 *         <li>a CLEAR covering the whole 640x480 surface whose result a single
 *             fast full-surface glClear reproduces exactly (all three RGB
 *             channels, or depth only) is still one glClear;</li>
 *         <li>consecutive CLEARs with identical (clearFlags, channelMask,
 *             colour, depth) state become one vertex-buffer draw of 6 vertices
 *             (two triangles, the exact pixel rectangle x0..x1 / y0..y1) per
 *             command, honouring the same colour mask / depth mask / depth
 *             value, with no scissor test and no per-clear state changes.</li>
 *       </ul></li>
 *   <li>TRIANGLE commands: consecutive triangles sharing the same render state
 *       (clip rectangle, depth test/func/mask, colour mask, texture index and
 *       filter) become one vertex-buffer draw of 3 vertices per command.</li>
 * </ul>
 * Batches never reorder commands: a batch only merges adjacent same-state
 * commands, so the result is identical to executing every command in stream
 * order. The colour attachment of the offscreen FBO is one of the
 * GlesPresenter's frame textures, so the existing Phase-16 presenter shader
 * (Nearest/Bilinear/Sharpen, 4:3/16:9, 50:50 frame interpolation) presents it
 * unchanged.
 *
 * <p>Orientation (Phase 19): guest pixels are top-left origin, y down. The
 * vertex shader maps guest y to NDC {@code y / HEIGHT * 2 - 1}, so guest row 0
 * lands on FBO row 0 (= GL window y 0 = texture v 0), the scissor rectangle uses
 * guest rows directly ({@code clipY0}, not {@code HEIGHT - clipY1}), and the
 * presenter samples v = 0 at the top of the screen — exactly where the
 * CPU-uploaded frame's row 0 (guest top row) sits. CPU frames and GPU FBO
 * frames therefore share the identical "y = 0 at top-left" layout. Face culling
 * stays disabled (GL_CULL_FACE), so flipping the vertex Y never drops a
 * triangle. Texture snapshots are uploaded row 0 first, so guest v = 0 samples
 * texture v = 0.
 *
 * <p>Combiner modes (Phase 19): the generated fragment shader takes a per-batch
 * {@code uTexMode}: 0 = vertex colour only, 1 = vertex colour x texture 0
 * (legacy / register-combiner modulate), 2 = texture 0 replaces the vertex
 * colour (register-combiner replace). The mode arrives in triangle flag bit 4.
 *
 * <p>Alpha blending (Phase 20): triangle flag bit 5 marks a blended triangle;
 * the previously reserved u16 field at command offset +14 carries the blend
 * factor codes (low nibble = source factor, high nibble = destination factor;
 * 0 = ZERO, 1 = ONE, 2..10 = GL SRC_COLOR..SRC_ALPHA_SATURATE). The fragment
 * alpha is the vertex diffuse alpha (vColor.a) and the destination alpha is
 * kept opaque, matching the CPU reference rasteriser's nv2aBlendChannel().
 * An unsupported factor code makes render() fail so PlayerActivity falls back
 * to the CPU rasteriser (same as the native "blend" reason).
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
    // Must match kNv2aGpuDrawMaxCommands in include/cairn/nv2a_pgraph.hpp.
    // Phase 19 hotfix: raised from 1024 to 4096 because one render pull can
    // span two or more nxdk guest frames (~410-650 commands each).
    private static final int MAX_COMMANDS = 4096;

    private static final int CMD_CLEAR = 1;
    private static final int CMD_TRIANGLE = 2;
    // Phase 20: triangle flag bit 5 = alpha blending enabled.
    private static final int FLAG_BLEND = 32;
    private static final int BLEND_FACTOR_MAX = 10;  // PgraphBlendFactor::SrcAlphaSaturate

    private static final int VERTEX_FLOATS = 9;  // x, y, z, r, g, b, a, u, v
    private static final int VERTEX_BYTES = VERTEX_FLOATS * 4;
    // Phase 19 hotfix: one vertex batch stays at 1024 clear quads (6144
    // vertices, 216 KiB VBO + FloatBuffer) regardless of the 4096 command
    // cap; a longer same-state run is split into consecutive draws instead of
    // sizing the VBO for 4096 quads (864 KiB) that no frame ever uses.
    private static final int MAX_BATCH_VERTICES = 6144;
    private static final int VBO_BYTES = MAX_BATCH_VERTICES * VERTEX_BYTES;

    private static final int BATCH_NONE = 0;
    private static final int BATCH_CLEAR_QUADS = 1;
    private static final int BATCH_TRIANGLES = 2;

    // Screen-space pixels (top-left origin, y down) -> clip space. z is 0..1
    // (smaller = nearer), mapped to NDC -1..1 so the default depth range puts
    // it back to 0..1 in the depth buffer, matching the CPU rasteriser.
    // Phase 19: y uses (y / height * 2 - 1) so guest row 0 lands on FBO row 0
    // (= texture v 0), which GlesPresenter samples at the top of the screen —
    // the same layout as a CPU-uploaded frame (row 0 = guest top). Culling is
    // disabled, so the winding change is irrelevant.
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
            "                     aPos.y / uViewport.y * 2.0 - 1.0,\n" +
            "                     aPos.z * 2.0 - 1.0, 1.0);\n" +
            "}\n";

    // uTexMode: 0 = vertex colour only, 1 = vertex colour x texture 0,
    // 2 = texture 0 replaces the vertex colour. Phase 20: the fragment alpha
    // is the vertex diffuse alpha (vColor.a) for alpha blending; the FBO's
    // alpha channel is masked off so the destination alpha stays opaque.
    private static final String FRAGMENT_SHADER =
            "#version 300 es\n" +
            "precision highp float;\n" +
            "uniform sampler2D uTexture;\n" +
            "uniform int uTexMode;\n" +
            "in vec4 vColor;\n" +
            "in vec2 vUv;\n" +
            "out vec4 oColor;\n" +
            "void main() {\n" +
            "  vec3 rgb = vColor.rgb;\n" +
            "  if (uTexMode != 0) {\n" +
            "    vec4 t = texture(uTexture, vUv);\n" +
            "    if (uTexMode == 2) {\n" +
            "      rgb = t.rgb;\n" +
            "    } else {\n" +
            "      rgb *= t.rgb;\n" +
            "    }\n" +
            "  }\n" +
            "  oColor = vec4(clamp(rgb, 0.0, 1.0), clamp(vColor.a, 0.0, 1.0));\n" +
            "}\n";

    private int program = 0;
    private int uViewportLoc = -1;
    private int uTextureLoc = -1;
    private int uTexModeLoc = -1;
    private int fbo = 0;
    private int depthRbo = 0;
    private int vbo = 0;
    private int vao = 0;
    private final int[] textures = new int[MAX_TEXTURES];
    private int textureCount = 0;
    // One reusable batch vertex buffer (float x, y, z, r, g, b, a, u, v):
    // up to MAX_BATCH_VERTICES/6 clear quads or MAX_BATCH_VERTICES/3
    // triangles fit in one batch; longer runs are split into several draws.
    private final FloatBuffer vertexScratch =
            ByteBuffer.allocateDirect(VBO_BYTES).order(ByteOrder.nativeOrder()).asFloatBuffer();
    private int attachedColorTexture = 0;
    private boolean ready = false;

    // --- current batch state (render thread only) ---
    private int batchKind = BATCH_NONE;
    private int batchVertexCount = 0;
    private int batchItemCount = 0;
    private int batchClearFlags = 0;
    private int batchChannelMask = 0;
    private int batchClearColor = 0;
    private int batchClearDepthBits = 0;
    private int batchTriFlags = 0;
    private int batchTriColorMask = 0;
    private int batchTriDepthFunc = 0;
    private int batchBlendEnable = 0;
    private int batchBlendSrcFactor = 1;
    private int batchBlendDstFactor = 0;
    private int batchClipX0 = 0;
    private int batchClipY0 = 0;
    private int batchClipX1 = 0;
    private int batchClipY1 = 0;
    private int batchTextureIndex = -1;

    // --- per-frame and per-window diagnostics (render thread only) ---
    private int frameCommands = 0;
    private int frameClears = 0;
    private int frameFullClears = 0;
    private int frameQuadBatches = 0;
    private int frameQuads = 0;
    private int frameTriangles = 0;
    private int frameTriBatches = 0;
    private int frameDrawCalls = 0;
    private long windowFrames = 0;
    private long windowRenderNs = 0;
    private long windowCommands = 0;
    private long windowClears = 0;
    private long windowFullClears = 0;
    private long windowQuadBatches = 0;
    private long windowQuads = 0;
    private long windowTriangles = 0;
    private long windowTriBatches = 0;
    private long windowDrawCalls = 0;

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
            uTexModeLoc = GLES30.glGetUniformLocation(program, "uTexMode");
            if (uViewportLoc < 0 || uTextureLoc < 0 || uTexModeLoc < 0) {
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
            GLES30.glBufferData(GLES30.GL_ARRAY_BUFFER, VBO_BYTES, null, GLES30.GL_DYNAMIC_DRAW);
            GLES30.glEnableVertexAttribArray(0);
            GLES30.glVertexAttribPointer(0, 3, GLES30.GL_FLOAT, false, VERTEX_BYTES, 0);
            GLES30.glEnableVertexAttribArray(1);
            GLES30.glVertexAttribPointer(1, 4, GLES30.GL_FLOAT, false, VERTEX_BYTES, 12);
            GLES30.glEnableVertexAttribArray(2);
            GLES30.glVertexAttribPointer(2, 2, GLES30.GL_FLOAT, false, VERTEX_BYTES, 28);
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
            batchKind = BATCH_NONE;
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

    // --- batching (mirrors planGpuDrawBatches() in src/nv2a_gpu_drawlist.cpp) ---

    private void beginBatch(int kind) {
        batchKind = kind;
        batchVertexCount = 0;
        batchItemCount = 0;
        vertexScratch.clear();
    }

    private boolean sameClearState(int clearFlags, int channelMask, int color, float depth) {
        return batchClearFlags == clearFlags && batchChannelMask == channelMask &&
                batchClearColor == color &&
                batchClearDepthBits == Float.floatToRawIntBits(depth);
    }

    private boolean sameTriangleState(int flags, int colorMask, int depthFuncValue,
                                      int blendEnable, int blendSrcFactor, int blendDstFactor,
                                      int clipX0, int clipY0, int clipX1, int clipY1,
                                      int textureIndex) {
        return batchTriFlags == flags && batchTriColorMask == colorMask &&
                batchTriDepthFunc == depthFuncValue && batchBlendEnable == blendEnable &&
                batchBlendSrcFactor == blendSrcFactor && batchBlendDstFactor == blendDstFactor &&
                batchClipX0 == clipX0 &&
                batchClipY0 == clipY0 && batchClipX1 == clipX1 && batchClipY1 == clipY1 &&
                batchTextureIndex == textureIndex;
    }

    // Phase 20: blend factor code (0..10) -> GLES blend factor enum. The NV2A
    // copied the GL values, so codes 2..10 map to 0x0300..0x0308.
    private static int glBlendFactor(int code) {
        switch (code) {
            case 0: return GLES30.GL_ZERO;
            case 1: return GLES30.GL_ONE;
            case 2: return GLES30.GL_SRC_COLOR;
            case 3: return GLES30.GL_ONE_MINUS_SRC_COLOR;
            case 4: return GLES30.GL_SRC_ALPHA;
            case 5: return GLES30.GL_ONE_MINUS_SRC_ALPHA;
            case 6: return GLES30.GL_DST_ALPHA;
            case 7: return GLES30.GL_ONE_MINUS_DST_ALPHA;
            case 8: return GLES30.GL_DST_COLOR;
            case 9: return GLES30.GL_ONE_MINUS_DST_COLOR;
            case 10: return GLES30.GL_SRC_ALPHA_SATURATE;
            default: return GLES30.GL_ZERO;
        }
    }

    private void flushBatch() {
        final int kind = batchKind;
        if (kind == BATCH_NONE) {
            return;
        }
        batchKind = BATCH_NONE;
        final int vertexCount = batchVertexCount;
        final int items = batchItemCount;
        if (vertexCount > 0) {
            vertexScratch.flip();
            if (kind == BATCH_CLEAR_QUADS) {
                // One quad per merged CLEAR rectangle: exactly the same colour
                // mask / depth mask / depth value semantics as the per-command
                // scissored glClear it replaces, without touching scissor state
                // and with a single vertex upload + draw call for the whole run.
                GLES30.glDisable(GLES30.GL_SCISSOR_TEST);
                GLES30.glDisable(GLES30.GL_BLEND);
                final boolean clearColor = (batchClearFlags & 1) != 0;
                final boolean clearDepth = (batchClearFlags & 2) != 0;
                if (clearColor) {
                    // Alpha stays masked off: the FBO alpha channel is opaque
                    // (1.0) already, matching the CPU reference's 0xFF alpha.
                    GLES30.glColorMask((batchChannelMask & 1) != 0, (batchChannelMask & 2) != 0,
                            (batchChannelMask & 4) != 0, false);
                } else {
                    GLES30.glColorMask(false, false, false, false);
                }
                if (clearDepth) {
                    // Depth writes require GL_DEPTH_TEST enabled: ALWAYS lets
                    // every quad fragment write the clear depth value.
                    GLES30.glEnable(GLES30.GL_DEPTH_TEST);
                    GLES30.glDepthFunc(GLES30.GL_ALWAYS);
                    GLES30.glDepthMask(true);
                } else {
                    GLES30.glDisable(GLES30.GL_DEPTH_TEST);
                    GLES30.glDepthMask(false);
                }
                GLES30.glBindTexture(GLES30.GL_TEXTURE_2D, 0);
                GLES30.glUniform1i(uTexModeLoc, 0);
                uploadAndDraw(vertexCount);
                ++frameQuadBatches;
                frameQuads += items;
                ++frameDrawCalls;
            } else {
                final boolean depthTest = (batchTriFlags & 1) != 0;
                final boolean depthWrite = (batchTriFlags & 2) != 0;
                final boolean bilinear = (batchTriFlags & 4) != 0;
                final boolean hasTexture = batchTextureIndex >= 0;
                GLES30.glEnable(GLES30.GL_SCISSOR_TEST);
                // Phase 19: guest clip rows map 1:1 to FBO rows (the vertex
                // shader puts guest y = 0 on FBO row 0), so the scissor box
                // starts at clipY0 instead of HEIGHT - clipY1.
                GLES30.glScissor(batchClipX0, batchClipY0,
                        batchClipX1 - batchClipX0, batchClipY1 - batchClipY0);
                if (depthTest) {
                    GLES30.glEnable(GLES30.GL_DEPTH_TEST);
                    GLES30.glDepthFunc(0x0200 + batchTriDepthFunc);
                } else {
                    GLES30.glDisable(GLES30.GL_DEPTH_TEST);
                }
                GLES30.glDepthMask(depthWrite);
                GLES30.glColorMask((batchTriColorMask & 1) != 0, (batchTriColorMask & 2) != 0,
                        (batchTriColorMask & 4) != 0, false);
                if (batchBlendEnable != 0) {
                    // Phase 20: src alpha = fragment vColor.a, dst alpha = 1.0
                    // (opaque FBO alpha), ADD equation - same as nv2aBlendChannel.
                    GLES30.glEnable(GLES30.GL_BLEND);
                    GLES30.glBlendFunc(glBlendFactor(batchBlendSrcFactor),
                            glBlendFactor(batchBlendDstFactor));
                } else {
                    GLES30.glDisable(GLES30.GL_BLEND);
                }
                GLES30.glActiveTexture(GLES30.GL_TEXTURE0);
                if (hasTexture) {
                    GLES30.glBindTexture(GLES30.GL_TEXTURE_2D, textures[batchTextureIndex]);
                    final int glFilter = bilinear ? GLES30.GL_LINEAR : GLES30.GL_NEAREST;
                    GLES30.glTexParameteri(GLES30.GL_TEXTURE_2D, GLES30.GL_TEXTURE_MIN_FILTER,
                            glFilter);
                    GLES30.glTexParameteri(GLES30.GL_TEXTURE_2D, GLES30.GL_TEXTURE_MAG_FILTER,
                            glFilter);
                } else {
                    GLES30.glBindTexture(GLES30.GL_TEXTURE_2D, 0);
                }
                final int texMode = hasTexture ? (((batchTriFlags & 16) != 0) ? 2 : 1) : 0;
                GLES30.glUniform1i(uTexModeLoc, texMode);
                uploadAndDraw(vertexCount);
                ++frameTriBatches;
                ++frameDrawCalls;
            }
        }
        vertexScratch.clear();
        batchVertexCount = 0;
        batchItemCount = 0;
    }

    private void uploadAndDraw(int vertexCount) {
        GLES30.glBufferSubData(GLES30.GL_ARRAY_BUFFER, 0,
                vertexCount * VERTEX_FLOATS * 4, vertexScratch);
        GLES30.glDrawArrays(GLES30.GL_TRIANGLES, 0, vertexCount);
    }

    /** Appends the two triangles covering pixel rectangle x0..x1, y0..y1. */
    private void putClearQuad(int x0, int y0, int x1, int y1, float z,
                              float r, float g, float b) {
        final float left = x0;
        final float top = y0;
        final float right = x1 + 1;
        final float bottom = y1 + 1;
        putVertex(left, top, z, r, g, b);
        putVertex(right, top, z, r, g, b);
        putVertex(left, bottom, z, r, g, b);
        putVertex(right, top, z, r, g, b);
        putVertex(right, bottom, z, r, g, b);
        putVertex(left, bottom, z, r, g, b);
        batchVertexCount += 6;
    }

    private void putVertex(float x, float y, float z, float r, float g, float b) {
        vertexScratch.put(x).put(y).put(z).put(r).put(g).put(b).put(1.0f).put(0.0f).put(0.0f);
    }

    /** Fast path: one full-surface glClear (no scissor, fast-clear friendly). */
    private void drawFullClear(int flags, int color, float depth) {
        final boolean clearColor = (flags & 1) != 0;
        final boolean clearDepth = (flags & 2) != 0;
        GLES30.glDisable(GLES30.GL_SCISSOR_TEST);
        GLES30.glDisable(GLES30.GL_DEPTH_TEST);
        int clearBits = 0;
        if (clearColor) {
            GLES30.glColorMask(true, true, true, true);
            GLES30.glClearColor(((color >> 16) & 0xFF) / 255.0f,
                    ((color >> 8) & 0xFF) / 255.0f, (color & 0xFF) / 255.0f, 1.0f);
            clearBits |= GLES30.GL_COLOR_BUFFER_BIT;
        }
        if (clearDepth) {
            GLES30.glDepthMask(true);
            GLES30.glClearDepthf(depth);
            clearBits |= GLES30.GL_DEPTH_BUFFER_BIT;
        }
        GLES30.glClear(clearBits);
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
        final long renderStartNs = System.nanoTime();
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
            // Culling stays off (the guest already culls on the CPU); this is
            // also why the Phase-19 vertex Y mapping needs no front-face change.
            GLES30.glDisable(GLES30.GL_CULL_FACE);
            GLES30.glDisable(GLES30.GL_SCISSOR_TEST);
            GLES30.glDisable(GLES30.GL_DEPTH_TEST);
            GLES30.glColorMask(true, true, true, true);
            GLES30.glDepthMask(true);
            GLES30.glUseProgram(program);
            GLES30.glUniform2f(uViewportLoc, (float) WIDTH, (float) HEIGHT);
            GLES30.glActiveTexture(GLES30.GL_TEXTURE0);
            GLES30.glUniform1i(uTextureLoc, 0);
            GLES30.glBindVertexArray(vao);
            GLES30.glBindBuffer(GLES30.GL_ARRAY_BUFFER, vbo);
            batchKind = BATCH_NONE;
            vertexScratch.clear();
            frameCommands = 0;
            frameClears = 0;
            frameFullClears = 0;
            frameQuadBatches = 0;
            frameQuads = 0;
            frameTriangles = 0;
            frameTriBatches = 0;
            frameDrawCalls = 0;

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
                    if ((!clearColor && !clearDepth) || x1 < x0 || y1 < y0) {
                        continue;  // no-op clear (matches the native planner)
                    }
                    ++frameCommands;
                    ++frameClears;
                    final boolean fullSurface =
                            x0 == 0 && y0 == 0 && x1 >= WIDTH - 1 && y1 >= HEIGHT - 1;
                    if (fullSurface && (!clearColor || (colorMask & 7) == 7)) {
                        flushBatch();
                        drawFullClear(flags, color, depth);
                        ++frameFullClears;
                        ++frameDrawCalls;
                        continue;
                    }
                    if (batchKind != BATCH_CLEAR_QUADS ||
                            !sameClearState(flags, colorMask, color, depth)) {
                        flushBatch();
                        beginBatch(BATCH_CLEAR_QUADS);
                        batchClearFlags = flags;
                        batchChannelMask = colorMask;
                        batchClearColor = color;
                        batchClearDepthBits = Float.floatToRawIntBits(depth);
                    }
                    if (batchVertexCount + 6 > MAX_BATCH_VERTICES) {
                        // Phase 19 hotfix: split a long same-state clear run
                        // into another identical batch instead of failing the
                        // frame (4096 same-state clears no longer fit one VBO).
                        flushBatch();
                        beginBatch(BATCH_CLEAR_QUADS);
                    }
                    putClearQuad(x0, y0, x1, y1, depth,
                            ((color >> 16) & 0xFF) / 255.0f,
                            ((color >> 8) & 0xFF) / 255.0f,
                            (color & 0xFF) / 255.0f);
                    ++batchItemCount;
                } else if (type == CMD_TRIANGLE) {
                    if (cursor + 124 > byteCount) {
                        return false;
                    }
                    final int clipX0 = drawList.getShort(cursor + 4) & 0xFFFF;
                    final int clipY0 = drawList.getShort(cursor + 6) & 0xFFFF;
                    final int clipX1 = drawList.getShort(cursor + 8) & 0xFFFF;
                    final int clipY1 = drawList.getShort(cursor + 10) & 0xFFFF;
                    final int textureIndex = drawList.getShort(cursor + 12) & 0xFFFF;
                    final int blendFactors = drawList.getShort(cursor + 14) & 0xFFFF;
                    final int vertexBase = cursor + 16;
                    cursor += 124;
                    if (clipX1 <= clipX0 || clipY1 <= clipY0) {
                        continue;  // empty clip rectangle (matches the native planner)
                    }
                    final boolean hasTexture = (flags & 8) != 0 && textureIndex < textureCount;
                    if ((flags & 8) != 0 && textureIndex >= textureCount) {
                        return false;
                    }
                    // Phase 20: alpha blending (flag bit 5 + factor nibbles).
                    final int blendEnable = (flags & FLAG_BLEND) != 0 ? 1 : 0;
                    final int blendSrcFactor = blendEnable != 0 ? (blendFactors & 0xF) : 1;
                    final int blendDstFactor = blendEnable != 0 ? ((blendFactors >> 4) & 0xF) : 0;
                    if (blendSrcFactor > BLEND_FACTOR_MAX || blendDstFactor > BLEND_FACTOR_MAX) {
                        Log.w(TAG, "GLES pgraph: unsupported blend factor code");
                        return false;
                    }
                    ++frameCommands;
                    ++frameTriangles;
                    final int batchTexture = hasTexture ? textureIndex : -1;
                    if (batchKind != BATCH_TRIANGLES ||
                            !sameTriangleState(flags, colorMask, depthFuncValue,
                                    blendEnable, blendSrcFactor, blendDstFactor,
                                    clipX0, clipY0, clipX1, clipY1, batchTexture)) {
                        flushBatch();
                        beginBatch(BATCH_TRIANGLES);
                        batchTriFlags = flags;
                        batchTriColorMask = colorMask;
                        batchTriDepthFunc = depthFuncValue;
                        batchBlendEnable = blendEnable;
                        batchBlendSrcFactor = blendSrcFactor;
                        batchBlendDstFactor = blendDstFactor;
                        batchClipX0 = clipX0;
                        batchClipY0 = clipY0;
                        batchClipX1 = clipX1;
                        batchClipY1 = clipY1;
                        batchTextureIndex = batchTexture;
                    }
                    if (batchVertexCount + 3 > MAX_BATCH_VERTICES) {
                        // Phase 19 hotfix: split a long same-state triangle run
                        // into another identical batch (order preserved).
                        flushBatch();
                        beginBatch(BATCH_TRIANGLES);
                    }
                    for (int k = 0; k < 27; ++k) {
                        vertexScratch.put(drawList.getFloat(vertexBase + k * 4));
                    }
                    batchVertexCount += 3;
                    ++batchItemCount;
                } else {
                    Log.w(TAG, "GLES pgraph: unknown command type " + type);
                    return false;
                }
            }
            flushBatch();

            GLES30.glBindVertexArray(0);
            GLES30.glBindBuffer(GLES30.GL_ARRAY_BUFFER, 0);
            GLES30.glDisable(GLES30.GL_SCISSOR_TEST);
            GLES30.glDisable(GLES30.GL_DEPTH_TEST);
            GLES30.glDisable(GLES30.GL_BLEND);
            GLES30.glColorMask(true, true, true, true);
            GLES30.glDepthMask(true);
            GLES30.glBindFramebuffer(GLES30.GL_FRAMEBUFFER, 0);
            final int error = GLES30.glGetError();
            if (error != GLES30.GL_NO_ERROR) {
                Log.w(TAG, "GLES pgraph: GL error 0x" + Integer.toHexString(error));
                return false;
            }
            windowFrames++;
            windowRenderNs += System.nanoTime() - renderStartNs;
            windowCommands += frameCommands;
            windowClears += frameClears;
            windowFullClears += frameFullClears;
            windowQuadBatches += frameQuadBatches;
            windowQuads += frameQuads;
            windowTriangles += frameTriangles;
            windowTriBatches += frameTriBatches;
            windowDrawCalls += frameDrawCalls;
            return true;
        } catch (Throwable error) {
            Log.w(TAG, "GLES pgraph: render failed", error);
            return false;
        }
    }

    /**
     * Compact diagnostic summary of the frames rendered since the previous
     * call (or null when none), for the periodic (every ~10 s) GPU3D log line:
     * draw calls per frame compared with the raw command count shows how well
     * the CLEAR/TRIANGLE batching collapsed the frame. Resets the window.
     */
    String consumeStatsSummary() {
        if (windowFrames == 0) {
            return null;
        }
        final String summary = String.format(Locale.US,
                "GLES3D %d frames, %.2f ms/frame, %.1f drawCalls/frame, %.1f cmds/frame" +
                        " (clear %d -> fullClear %d + quadBatch %d [%d quads], tri %d -> batch %d)",
                windowFrames,
                windowRenderNs / 1.0e6 / (double) windowFrames,
                (double) windowDrawCalls / (double) windowFrames,
                (double) windowCommands / (double) windowFrames,
                windowClears, windowFullClears, windowQuadBatches, windowQuads,
                windowTriangles, windowTriBatches);
        windowFrames = 0;
        windowRenderNs = 0;
        windowCommands = 0;
        windowClears = 0;
        windowFullClears = 0;
        windowQuadBatches = 0;
        windowQuads = 0;
        windowTriangles = 0;
        windowTriBatches = 0;
        windowDrawCalls = 0;
        return summary;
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
            batchKind = BATCH_NONE;
            ready = false;
        }
    }
}
