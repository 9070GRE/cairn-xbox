package org.cairn.xbox;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.Intent;
import android.content.SharedPreferences;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Rect;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.hardware.input.InputManager;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.ParcelFileDescriptor;
import android.os.SystemClock;
import android.view.Gravity;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.View;
import android.view.Window;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.WindowManager;
import android.widget.Button;
import android.widget.FrameLayout;
import android.widget.ImageButton;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;

import java.util.HashSet;
import java.util.Locale;
import java.util.Set;

/**
 * Phase-4 player screen: a live RuntimeSession (nativeStartSessionFd ->
 * nativeStepSession loop) drives guest execution on a background thread while
 * a SurfaceView render loop (30 fps, frame-skip aware) presents either the
 * guest framebuffer (XID/frame HLE hooks) or the live status/controller
 * screen at the chosen video preset (0.5x 240p .. 2.25x 1080p, 16:9 wide)
 * with frame interpolation and Nearest/Bilinear/Sharpen filters. The screen
 * also hosts the three-layer controller stack (virtual touch pad + physical
 * USB/Bluetooth pad + shared native input backend), the translucent CAIRNX
 * quick-menu button (now including the video/quality settings dialog), and
 * the top-left status HUD.
 */
public final class PlayerActivity extends Activity {
    public static final String EXTRA_URI = "org.cairn.xbox.extra.URI";
    public static final String EXTRA_NAME = "org.cairn.xbox.extra.NAME";

    private static final int TARGET_FPS = 30;
    private static final long FRAME_INTERVAL_NS = 1_000_000_000L / TARGET_FPS;
    private static final int STEP_BATCH = 20_000;
    private static final float STICK_DEADZONE = 0.15f;

    private static final String PREFS_NAME = "cairn_player";
    private static final String KEY_VIRTUAL_CONTROLLER = "virtual_controller_enabled";
    private static final String KEY_AUTO_HIDE = "auto_hide_on_physical_pad";
    private static final String KEY_VIDEO_SCALE = "video_scale_preset";
    private static final String KEY_VIDEO_RENDERER = "video_renderer";
    private static final String KEY_VIDEO_FRAMESKIP = "video_frame_skip";
    private static final String KEY_VIDEO_INTERP = "video_frame_interp";
    private static final String KEY_VIDEO_FILTER = "video_filter";
    private static final String KEY_VIDEO_WIDESCREEN = "video_widescreen";

    // Must stay in sync with cairn::VideoSettings::targetSize() in
    // include/cairn/video_settings.hpp (4:3 sizes and 16:9 wide sizes).
    private static final String[] SCALE_SHORT = {"0.5x 240p", "1x 480p", "1.5x 720p", "2.25x 1080p"};
    private static final int[] SCALE_HEIGHTS = {240, 480, 720, 1080};
    private static final int[] SCALE_WIDTHS_4_3 = {320, 640, 960, 1440};
    private static final int[] SCALE_WIDTHS_16_9 = {426, 854, 1280, 1920};

    private static final int COLOR_ACCENT = Color.rgb(112, 96, 255);
    private static final int COLOR_PANEL = Color.rgb(27, 36, 54);
    private static final int COLOR_PANEL_BORDER = Color.rgb(47, 61, 92);
    private static final int COLOR_TEXT = Color.rgb(245, 247, 255);
    private static final int COLOR_MUTED = Color.rgb(167, 178, 198);
    private static final int COLOR_ERROR = Color.rgb(255, 107, 107);

    private FrameLayout rootLayout;
    private SurfaceView surfaceView;
    private VirtualControllerView virtualPad;
    private ImageButton quickMenuButton;
    private TextView hudView;

    private Uri gameUri;
    private String displayName = "";

    private volatile boolean resumed = false;
    private volatile boolean surfaceReady = false;
    private volatile boolean renderRunning = false;
    private Thread renderThread;

    private volatile boolean runStarted = false;
    private volatile boolean runFinished = false;
    private volatile boolean runRunning = false;
    private volatile String runErrorText = null;
    private Thread runThread;
    private volatile float currentFps = 0f;

    private boolean virtualEnabled = true;
    private boolean autoHideOnPhysical = true;

    // Phase-4 video/quality settings (persisted in SharedPreferences and
    // applied immediately through nativeApplyVideoSettings).
    private volatile int videoScale = 1;
    private volatile int videoRenderer = 0;
    private volatile int videoFrameSkip = 0;
    private volatile boolean videoFrameInterp = false;
    private volatile int videoFilter = 0;
    private volatile boolean videoWidescreen = false;

    private InputManager inputManager;
    private final Set<Integer> gamepadIds = new HashSet<>();

    // Virtual pad state (written on the UI thread from VirtualControllerView).
    private int virtualButtons = 0;
    private int virtualLt = 0;
    private int virtualRt = 0;
    private int virtualLx = 0;
    private int virtualLy = 0;
    private int virtualRx = 0;
    private int virtualRy = 0;

    // Physical pad state (keys + analog axes).
    private int physicalButtons = 0;
    private int physicalHatButtons = 0;
    private int physicalLt = 0;
    private int physicalRt = 0;
    private int physicalLx = 0;
    private int physicalLy = 0;
    private int physicalRx = 0;
    private int physicalRy = 0;

    private final InputManager.InputDeviceListener inputDeviceListener =
            new InputManager.InputDeviceListener() {
                @Override
                public void onInputDeviceAdded(int deviceId) {
                    refreshGamepadDevices();
                }

                @Override
                public void onInputDeviceRemoved(int deviceId) {
                    refreshGamepadDevices();
                }

                @Override
                public void onInputDeviceChanged(int deviceId) {
                    refreshGamepadDevices();
                }
            };

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);

        final Intent intent = getIntent();
        final String uriString = intent == null ? null : intent.getStringExtra(EXTRA_URI);
        if (uriString == null || uriString.isEmpty()) {
            finish();
            return;
        }
        gameUri = Uri.parse(uriString);
        final String extraName = intent.getStringExtra(EXTRA_NAME);
        displayName = (extraName == null || extraName.isEmpty())
                ? getString(R.string.fallback_selected_file) : extraName;

        final SharedPreferences prefs = getSharedPreferences(PREFS_NAME, MODE_PRIVATE);
        virtualEnabled = prefs.getBoolean(KEY_VIRTUAL_CONTROLLER, true);
        autoHideOnPhysical = prefs.getBoolean(KEY_AUTO_HIDE, true);
        videoScale = clampInt(prefs.getInt(KEY_VIDEO_SCALE, 1), 0, 3);
        videoRenderer = clampInt(prefs.getInt(KEY_VIDEO_RENDERER, 0), 0, 2);
        videoFrameSkip = clampInt(prefs.getInt(KEY_VIDEO_FRAMESKIP, 0), 0, 3);
        videoFrameInterp = prefs.getBoolean(KEY_VIDEO_INTERP, false);
        videoFilter = clampInt(prefs.getInt(KEY_VIDEO_FILTER, 0), 0, 2);
        videoWidescreen = prefs.getBoolean(KEY_VIDEO_WIDESCREEN, false);
        applyVideoSettingsToNative();

        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        configureImmersive();
        buildViews();

        inputManager = (InputManager) getSystemService(INPUT_SERVICE);
        updateVirtualPadVisibility();
        startRunThread();
    }

    @Override
    protected void onResume() {
        super.onResume();
        resumed = true;
        configureImmersive();
        if (inputManager != null) {
            inputManager.registerInputDeviceListener(inputDeviceListener, null);
        }
        refreshGamepadDevices();
        updateVirtualPadVisibility();
        if (surfaceReady) {
            startRenderThread();
        }
    }

    @Override
    protected void onPause() {
        super.onPause();
        resumed = false;
        stopRenderThread();
        if (inputManager != null) {
            inputManager.unregisterInputDeviceListener(inputDeviceListener);
        }
        releaseAllInputs();
    }

    @Override
    protected void onDestroy() {
        stopRunSession();
        stopRenderThread();
        releaseAllInputs();
        super.onDestroy();
    }

    @Override
    public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        if (hasFocus) {
            configureImmersive();
        }
    }

    private void configureImmersive() {
        final Window window = getWindow();
        window.setStatusBarColor(Color.BLACK);
        window.setNavigationBarColor(Color.BLACK);
        if (Build.VERSION.SDK_INT >= 30) {
            window.setDecorFitsSystemWindows(false);
            final WindowInsetsController controller = window.getInsetsController();
            if (controller != null) {
                controller.hide(WindowInsets.Type.systemBars());
                controller.setSystemBarsBehavior(
                        WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
            }
        } else {
            applyLegacyImmersive(window);
        }
    }

    @SuppressWarnings("deprecation")
    private void applyLegacyImmersive(Window window) {
        final View decor = window.getDecorView();
        decor.setSystemUiVisibility(View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY
                | View.SYSTEM_UI_FLAG_FULLSCREEN
                | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION
                | View.SYSTEM_UI_FLAG_LAYOUT_STABLE
                | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION
                | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN);
    }

    private void buildViews() {
        rootLayout = new FrameLayout(this);
        rootLayout.setBackgroundColor(Color.BLACK);

        surfaceView = new SurfaceView(this);
        rootLayout.addView(surfaceView, new FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.MATCH_PARENT));
        surfaceView.getHolder().addCallback(new SurfaceHolder.Callback() {
            @Override
            public void surfaceCreated(SurfaceHolder holder) {
                surfaceReady = true;
                if (resumed) {
                    startRenderThread();
                }
            }

            @Override
            public void surfaceChanged(SurfaceHolder holder, int format, int width, int height) {
                surfaceReady = true;
            }

            @Override
            public void surfaceDestroyed(SurfaceHolder holder) {
                surfaceReady = false;
                stopRenderThread();
                stopRunSession();
            }
        });

        virtualPad = new VirtualControllerView(this);
        virtualPad.setOnStateChangedListener((buttons, lt, rt, lx, ly, rx, ry) -> {
            virtualButtons = buttons;
            virtualLt = lt;
            virtualRt = rt;
            virtualLx = lx;
            virtualLy = ly;
            virtualRx = rx;
            virtualRy = ry;
            applyGamepadState();
        });
        rootLayout.addView(virtualPad, new FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.MATCH_PARENT));

        hudView = new TextView(this);
        hudView.setTextColor(COLOR_TEXT);
        hudView.setTextSize(11);
        hudView.setTypeface(Typeface.MONOSPACE);
        hudView.setLineSpacing(0f, 1.1f);
        hudView.setPadding(dp(8), dp(6), dp(8), dp(6));
        GradientDrawable hudBackground = new GradientDrawable();
        hudBackground.setShape(GradientDrawable.RECTANGLE);
        hudBackground.setCornerRadius(dp(8));
        hudBackground.setColor(Color.argb(150, 11, 15, 26));
        hudView.setBackground(hudBackground);
        FrameLayout.LayoutParams hudParams = new FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.WRAP_CONTENT, FrameLayout.LayoutParams.WRAP_CONTENT,
                Gravity.TOP | Gravity.START);
        hudParams.leftMargin = dp(10);
        hudParams.topMargin = dp(10);
        rootLayout.addView(hudView, hudParams);

        quickMenuButton = new ImageButton(this);
        quickMenuButton.setImageResource(R.drawable.ic_launcher_foreground);
        quickMenuButton.setScaleType(ImageView.ScaleType.FIT_CENTER);
        quickMenuButton.setAlpha(0.55f);
        quickMenuButton.setPadding(dp(9), dp(9), dp(9), dp(9));
        GradientDrawable buttonBackground = new GradientDrawable();
        buttonBackground.setShape(GradientDrawable.OVAL);
        buttonBackground.setColor(Color.argb(110, 27, 36, 54));
        buttonBackground.setStroke(dp(1), Color.argb(150, 245, 247, 255));
        quickMenuButton.setBackground(buttonBackground);
        quickMenuButton.setContentDescription(getString(R.string.quick_menu_open));
        quickMenuButton.setOnClickListener(view -> showQuickMenu());
        FrameLayout.LayoutParams quickParams = new FrameLayout.LayoutParams(dp(60), dp(60),
                Gravity.TOP | Gravity.CENTER_HORIZONTAL);
        quickParams.topMargin = dp(10);
        rootLayout.addView(quickMenuButton, quickParams);

        setContentView(rootLayout);
    }

    // --- Phase-4 live render loop (SurfaceView) -----------------------------

    private void startRenderThread() {
        if (renderRunning || !surfaceReady) {
            return;
        }
        renderRunning = true;
        renderThread = new Thread(this::renderLoop, "cairn-render");
        renderThread.setDaemon(true);
        renderThread.start();
    }

    private void stopRenderThread() {
        renderRunning = false;
        final Thread thread = renderThread;
        renderThread = null;
        if (thread != null && thread != Thread.currentThread()) {
            try {
                thread.join(700L);
            } catch (InterruptedException e) {
                Thread.currentThread().interrupt();
            }
        }
    }

    private static int clampInt(int value, int low, int high) {
        return Math.max(low, Math.min(high, value));
    }

    private static int targetHeight(int scale) {
        return SCALE_HEIGHTS[clampInt(scale, 0, 3)];
    }

    private static int targetWidth(int scale, boolean widescreen) {
        final int index = clampInt(scale, 0, 3);
        return widescreen ? SCALE_WIDTHS_16_9[index] : SCALE_WIDTHS_4_3[index];
    }

    private void renderLoop() {
        final long[] progress = new long[4];
        final Rect dstRect = new Rect();
        int[] pixels = null;
        Bitmap bitmap = null;
        int bufferWidth = 0;
        int bufferHeight = 0;

        long slotIndex = 0;
        long renderedFrame = 0;
        long fpsWindowStart = SystemClock.elapsedRealtime();
        int fpsFrames = 0;
        long lastHudUpdate = 0;
        boolean autoSkipNext = false;

        while (renderRunning) {
            final long frameStartNs = System.nanoTime();

            // Resolution/quality settings may change from the dialog at any
            // time. Reallocate the pixel array and Bitmap only when the
            // selected output size actually changes.
            final int scale = videoScale;
            final boolean widescreen = videoWidescreen;
            final int targetW = targetWidth(scale, widescreen);
            final int targetH = targetHeight(scale);
            if (pixels == null || bitmap == null || bufferWidth != targetW || bufferHeight != targetH) {
                if (bitmap != null) {
                    bitmap.recycle();
                }
                bufferWidth = targetW;
                bufferHeight = targetH;
                pixels = new int[bufferWidth * bufferHeight];
                bitmap = Bitmap.createBitmap(bufferWidth, bufferHeight, Bitmap.Config.ARGB_8888);
            }

            // Frame skip: Off renders every frame; One skips 1 of every 2
            // render slots; Two skips 2 of every 3; Auto skips the next frame
            // only after the previous render overran the 30 fps budget.
            final int skipMode = videoFrameSkip;
            boolean skipThisFrame = false;
            if (skipMode == 2) {
                skipThisFrame = (slotIndex % 2L) != 0L;
            } else if (skipMode == 3) {
                skipThisFrame = (slotIndex % 3L) != 0L;
            } else if (skipMode == 1 && autoSkipNext) {
                skipThisFrame = true;
                autoSkipNext = false;
            }

            if (!skipThisFrame) {
                NativeBridge.nativeGetRunProgress(progress);
                final boolean running = progress[0] != 0;
                final int steps = (int) progress[1];
                final int eip = (int) progress[2];
                final int eax = (int) progress[3];

                NativeBridge.nativeRenderFrame(pixels, bufferWidth, bufferHeight, renderedFrame);
                bitmap.setPixels(pixels, 0, bufferWidth, 0, 0, bufferWidth, bufferHeight);

                final SurfaceHolder holder = surfaceView.getHolder();
                Canvas canvas = null;
                boolean surfaceBroken = false;
                try {
                    canvas = holder.lockCanvas();
                    if (canvas != null) {
                        final int viewWidth = canvas.getWidth();
                        final int viewHeight = canvas.getHeight();
                        canvas.drawColor(Color.BLACK);
                        final float aspect = (float) bufferWidth / (float) bufferHeight;
                        int drawWidth = viewWidth;
                        int drawHeight = Math.round(viewWidth / aspect);
                        if (drawHeight > viewHeight) {
                            drawHeight = viewHeight;
                            drawWidth = Math.round(viewHeight * aspect);
                        }
                        final int left = (viewWidth - drawWidth) / 2;
                        final int top = (viewHeight - drawHeight) / 2;
                        dstRect.set(left, top, left + drawWidth, top + drawHeight);
                        canvas.drawBitmap(bitmap, null, dstRect, null);
                    }
                } catch (RuntimeException e) {
                    surfaceBroken = true;
                } finally {
                    if (canvas != null) {
                        try {
                            holder.unlockCanvasAndPost(canvas);
                        } catch (RuntimeException ignored) {
                            surfaceBroken = true;
                        }
                    }
                }
                if (surfaceBroken) {
                    if (!surfaceReady) {
                        break;
                    }
                    sleepQuietly(50L);
                    slotIndex++;
                    continue;
                }

                renderedFrame++;
                fpsFrames++;
                final long nowElapsed = SystemClock.elapsedRealtime();
                if (nowElapsed - fpsWindowStart >= 1000L) {
                    currentFps = fpsFrames * 1000f / Math.max(1L, nowElapsed - fpsWindowStart);
                    fpsFrames = 0;
                    fpsWindowStart = nowElapsed;
                }
                if (nowElapsed - lastHudUpdate >= 250L) {
                    lastHudUpdate = nowElapsed;
                    final String hud = buildHudText(steps, eip, eax, currentFps, running);
                    runOnUiThread(() -> {
                        if (hudView != null && !isFinishing() && !isDestroyed()) {
                            hudView.setText(hud);
                        }
                    });
                }

                if (skipMode == 1) {
                    final long renderNs = System.nanoTime() - frameStartNs;
                    autoSkipNext = renderNs > FRAME_INTERVAL_NS;
                }
            } else {
                // Skipped slot: keep the HUD usable (auto mode can skip one
                // frame at a time) and pace the loop below.
                final long nowElapsed = SystemClock.elapsedRealtime();
                if (nowElapsed - lastHudUpdate >= 250L) {
                    lastHudUpdate = nowElapsed;
                    NativeBridge.nativeGetRunProgress(progress);
                    final String hud = buildHudText((int) progress[1], (int) progress[2], (int) progress[3],
                            currentFps, progress[0] != 0);
                    runOnUiThread(() -> {
                        if (hudView != null && !isFinishing() && !isDestroyed()) {
                            hudView.setText(hud);
                        }
                    });
                }
            }

            slotIndex++;
            final long elapsedNs = System.nanoTime() - frameStartNs;
            final long sleepNs = FRAME_INTERVAL_NS - elapsedNs;
            if (sleepNs > 0L) {
                try {
                    Thread.sleep(sleepNs / 1_000_000L, (int) (sleepNs % 1_000_000L));
                } catch (InterruptedException e) {
                    if (!renderRunning) {
                        break;
                    }
                }
            }
        }
        if (bitmap != null) {
            bitmap.recycle();
        }
    }

    private static void sleepQuietly(long millis) {
        try {
            Thread.sleep(millis);
        } catch (InterruptedException ignored) {
            // The loop condition handles shutdown.
        }
    }

    private String buildHudText(int steps, int eip, int eax, float fps, boolean running) {
        String summary = NativeBridge.nativeGetGamepadSummary();
        if (summary == null || summary.isEmpty()) {
            summary = getString(R.string.hud_input_none);
        }
        final String fpsText = String.format(Locale.US, "%.1f", fps);
        return getString(R.string.hud_line_stats, fpsText, steps)
                + "\n" + getString(R.string.hud_line_video, videoPresetLabel(), running ? "RUN" : "IDLE")
                + "\n" + getString(R.string.hud_line_regs, hex32(eip), hex32(eax))
                + "\n" + getString(R.string.hud_input_prefix, summary);
    }

    private String videoPresetLabel() {
        final int scale = clampInt(videoScale, 0, 3);
        return SCALE_SHORT[scale] + (videoWidescreen ? " 16:9" : " 4:3");
    }

    // --- Phase-4 native RuntimeSession on a background thread ---------------

    private void startRunThread() {
        if (runStarted) {
            return;
        }
        runStarted = true;
        runRunning = true;
        runThread = new Thread(() -> {
            try (ParcelFileDescriptor descriptor = getContentResolver().openFileDescriptor(gameUri, "r")) {
                if (descriptor == null) {
                    runErrorText = getString(R.string.error_no_descriptor);
                    runRunning = false;
                    runFinished = true;
                    return;
                }
                if (!NativeBridge.nativeStartSessionFd(descriptor.getFd(),
                        descriptor.getStatSize(), displayName)) {
                    runErrorText = getString(R.string.error_session_start);
                    runRunning = false;
                    runFinished = true;
                    return;
                }
            } catch (Exception e) {
                String detail = e.getMessage();
                if (detail == null || detail.isEmpty()) {
                    detail = e.getClass().getSimpleName();
                }
                runErrorText = detail;
                runRunning = false;
                runFinished = true;
                return;
            }

            final long[] progress = new long[5];
            while (runRunning) {
                final boolean alive = NativeBridge.nativeStepSession(STEP_BATCH, progress);
                if (!alive) {
                    break;
                }
                Thread.yield();
            }
            runRunning = false;
            runFinished = true;
        }, "cairn-run");
        runThread.setDaemon(true);
        runThread.start();
    }

    private void stopRunSession() {
        runRunning = false;
        NativeBridge.nativeStopSession();
        final Thread thread = runThread;
        runThread = null;
        if (thread != null && thread != Thread.currentThread()) {
            try {
                thread.join(700L);
            } catch (InterruptedException e) {
                Thread.currentThread().interrupt();
            }
        }
    }

    // --- Quick menu ---------------------------------------------------------

    private void showQuickMenu() {
        if (isFinishing() || isDestroyed()) {
            return;
        }
        final LinearLayout box = new LinearLayout(this);
        box.setOrientation(LinearLayout.VERTICAL);
        box.setPadding(dp(20), dp(8), dp(20), dp(12));

        final Button resumeButton = menuButton(getString(R.string.quick_menu_resume), COLOR_ACCENT);
        final Button videoButton = menuButton(getString(R.string.quick_menu_video), Color.rgb(45, 58, 86));
        final Button virtualButton = menuButton(virtualControllerLabel(), Color.rgb(45, 58, 86));
        final Button autoHideButton = menuButton(autoHideLabel(), Color.rgb(45, 58, 86));
        final Button logsButton = menuButton(getString(R.string.quick_menu_logs), Color.rgb(45, 58, 86));
        final Button exitButton = menuButton(getString(R.string.quick_menu_exit), Color.rgb(86, 42, 52));

        box.addView(resumeButton, menuButtonParams(0, true));
        box.addView(videoButton, menuButtonParams(8, false));
        box.addView(virtualButton, menuButtonParams(8, false));
        box.addView(autoHideButton, menuButtonParams(8, false));
        box.addView(logsButton, menuButtonParams(8, false));
        box.addView(exitButton, menuButtonParams(12, false));

        final AlertDialog dialog = new AlertDialog.Builder(this)
                .setTitle(R.string.quick_menu_title)
                .setView(box)
                .create();

        resumeButton.setOnClickListener(view -> dialog.dismiss());
        videoButton.setOnClickListener(view -> {
            dialog.dismiss();
            showVideoSettingsDialog();
        });
        virtualButton.setOnClickListener(view -> {
            virtualEnabled = !virtualEnabled;
            saveBoolPref(KEY_VIRTUAL_CONTROLLER, virtualEnabled);
            virtualButton.setText(virtualControllerLabel());
            updateVirtualPadVisibility();
        });
        autoHideButton.setOnClickListener(view -> {
            autoHideOnPhysical = !autoHideOnPhysical;
            saveBoolPref(KEY_AUTO_HIDE, autoHideOnPhysical);
            autoHideButton.setText(autoHideLabel());
            updateVirtualPadVisibility();
        });
        logsButton.setOnClickListener(view -> {
            dialog.dismiss();
            showRunLogDialog();
        });
        exitButton.setOnClickListener(view -> {
            dialog.dismiss();
            stopRunSession();
            finish();
        });
        dialog.show();
    }

    // --- Phase-4 video / quality settings dialog ----------------------------

    private void showVideoSettingsDialog() {
        if (isFinishing() || isDestroyed()) {
            return;
        }
        final LinearLayout box = new LinearLayout(this);
        box.setOrientation(LinearLayout.VERTICAL);
        box.setPadding(dp(20), dp(8), dp(20), dp(12));

        final Button scaleButton = menuButton(videoScaleLabel(), Color.rgb(45, 58, 86));
        final Button wideButton = menuButton(videoWidescreenLabel(), Color.rgb(45, 58, 86));
        final Button rendererButton = menuButton(videoRendererLabel(), Color.rgb(45, 58, 86));
        final Button skipButton = menuButton(videoFrameSkipLabel(), Color.rgb(45, 58, 86));
        final Button interpButton = menuButton(videoInterpLabel(), Color.rgb(45, 58, 86));
        final Button filterButton = menuButton(videoFilterLabel(), Color.rgb(45, 58, 86));

        final TextView notice = new TextView(this);
        notice.setText(R.string.video_renderer_notice);
        notice.setTextColor(COLOR_MUTED);
        notice.setTextSize(11);
        notice.setPadding(dp(4), dp(8), dp(4), dp(10));

        final Button closeButton = menuButton(getString(R.string.action_close), COLOR_ACCENT);

        box.addView(scaleButton, menuButtonParams(0, true));
        box.addView(wideButton, menuButtonParams(8, false));
        box.addView(rendererButton, menuButtonParams(8, false));
        box.addView(skipButton, menuButtonParams(8, false));
        box.addView(interpButton, menuButtonParams(8, false));
        box.addView(filterButton, menuButtonParams(8, false));
        box.addView(notice, new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT));
        box.addView(closeButton, menuButtonParams(12, false));

        final ScrollView scroll = new ScrollView(this);
        scroll.addView(box);

        final AlertDialog dialog = new AlertDialog.Builder(this)
                .setTitle(R.string.video_dialog_title)
                .setView(scroll)
                .create();

        scaleButton.setOnClickListener(view -> {
            videoScale = (clampInt(videoScale, 0, 3) + 1) % 4;
            saveVideoPrefs();
            scaleButton.setText(videoScaleLabel());
        });
        wideButton.setOnClickListener(view -> {
            videoWidescreen = !videoWidescreen;
            saveVideoPrefs();
            wideButton.setText(videoWidescreenLabel());
        });
        rendererButton.setOnClickListener(view -> {
            videoRenderer = (clampInt(videoRenderer, 0, 2) + 1) % 3;
            saveVideoPrefs();
            rendererButton.setText(videoRendererLabel());
        });
        skipButton.setOnClickListener(view -> {
            videoFrameSkip = (clampInt(videoFrameSkip, 0, 3) + 1) % 4;
            saveVideoPrefs();
            skipButton.setText(videoFrameSkipLabel());
        });
        interpButton.setOnClickListener(view -> {
            videoFrameInterp = !videoFrameInterp;
            saveVideoPrefs();
            interpButton.setText(videoInterpLabel());
        });
        filterButton.setOnClickListener(view -> {
            videoFilter = (clampInt(videoFilter, 0, 2) + 1) % 3;
            saveVideoPrefs();
            filterButton.setText(videoFilterLabel());
        });
        closeButton.setOnClickListener(view -> dialog.dismiss());
        dialog.show();
    }

    private String videoScaleLabel() {
        final int scale = clampInt(videoScale, 0, 3);
        final int labelRes;
        if (scale == 0) {
            labelRes = R.string.video_scale_0;
        } else if (scale == 1) {
            labelRes = R.string.video_scale_1;
        } else if (scale == 2) {
            labelRes = R.string.video_scale_2;
        } else {
            labelRes = R.string.video_scale_3;
        }
        return getString(R.string.video_scale_label, getString(labelRes));
    }

    private String videoWidescreenLabel() {
        return getString(R.string.video_widescreen_label,
                getString(videoWidescreen ? R.string.video_on : R.string.video_off));
    }

    private String videoRendererLabel() {
        final int labelRes;
        if (videoRenderer == 1) {
            labelRes = R.string.video_renderer_vulkan;
        } else if (videoRenderer == 2) {
            labelRes = R.string.video_renderer_gles2;
        } else {
            labelRes = R.string.video_renderer_gles3;
        }
        return getString(R.string.video_renderer_label, getString(labelRes));
    }

    private String videoFrameSkipLabel() {
        final int labelRes;
        if (videoFrameSkip == 1) {
            labelRes = R.string.video_frameskip_auto;
        } else if (videoFrameSkip == 2) {
            labelRes = R.string.video_frameskip_one;
        } else if (videoFrameSkip == 3) {
            labelRes = R.string.video_frameskip_two;
        } else {
            labelRes = R.string.video_frameskip_off;
        }
        return getString(R.string.video_frameskip_label, getString(labelRes));
    }

    private String videoInterpLabel() {
        return getString(R.string.video_interp_label,
                getString(videoFrameInterp ? R.string.video_interp_on : R.string.video_interp_off));
    }

    private String videoFilterLabel() {
        final int labelRes;
        if (videoFilter == 1) {
            labelRes = R.string.video_filter_bilinear;
        } else if (videoFilter == 2) {
            labelRes = R.string.video_filter_sharpen;
        } else {
            labelRes = R.string.video_filter_nearest;
        }
        return getString(R.string.video_filter_label, getString(labelRes));
    }

    private void saveVideoPrefs() {
        getSharedPreferences(PREFS_NAME, MODE_PRIVATE).edit()
                .putInt(KEY_VIDEO_SCALE, clampInt(videoScale, 0, 3))
                .putInt(KEY_VIDEO_RENDERER, clampInt(videoRenderer, 0, 2))
                .putInt(KEY_VIDEO_FRAMESKIP, clampInt(videoFrameSkip, 0, 3))
                .putBoolean(KEY_VIDEO_INTERP, videoFrameInterp)
                .putInt(KEY_VIDEO_FILTER, clampInt(videoFilter, 0, 2))
                .putBoolean(KEY_VIDEO_WIDESCREEN, videoWidescreen)
                .apply();
        applyVideoSettingsToNative();
    }

    private void applyVideoSettingsToNative() {
        NativeBridge.nativeApplyVideoSettings(
                clampInt(videoScale, 0, 3), clampInt(videoRenderer, 0, 2),
                clampInt(videoFrameSkip, 0, 3), videoFrameInterp,
                clampInt(videoFilter, 0, 2), videoWidescreen);
    }

    private String virtualControllerLabel() {
        return getString(virtualEnabled ? R.string.quick_menu_virtual_on
                : R.string.quick_menu_virtual_off);
    }

    private String autoHideLabel() {
        return getString(autoHideOnPhysical ? R.string.quick_menu_autohide_on
                : R.string.quick_menu_autohide_off);
    }

    private Button menuButton(String label, int backgroundColor) {
        Button button = new Button(this);
        button.setText(label);
        button.setAllCaps(false);
        button.setTextColor(Color.WHITE);
        button.setTextSize(14);
        button.setTypeface(Typeface.DEFAULT_BOLD);
        button.setAllCaps(false);
        button.setPadding(dp(14), 0, dp(14), 0);
        button.setBackground(rounded(backgroundColor, COLOR_PANEL_BORDER, 10, 1));
        button.setBackgroundTintList(null);
        return button;
    }

    private LinearLayout.LayoutParams menuButtonParams(int topMarginDp, boolean first) {
        LinearLayout.LayoutParams params = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, dp(48));
        params.topMargin = dp(first ? 4 : topMarginDp);
        return params;
    }

    private void showRunLogDialog() {
        final String sessionLog = NativeBridge.nativeGetSessionLog();
        final StringBuilder builder = new StringBuilder();
        if (runStarted) {
            builder.append(getString(R.string.session_console_header, displayName));
            builder.append("\n");
            if (runErrorText != null && !runErrorText.isEmpty()) {
                builder.append(getString(R.string.run_line_error, runErrorText));
            }
            if (sessionLog != null && !sessionLog.isEmpty()) {
                builder.append(sessionLog);
            } else if (runFinished) {
                builder.append(getString(R.string.run_no_logs));
            } else {
                builder.append(getString(R.string.run_running, displayName));
                builder.append("\n");
            }
        } else {
            builder.append(getString(R.string.run_running, displayName));
            builder.append("\n");
        }
        final String console = builder.toString();
        final TextView consoleView = new TextView(this);
        consoleView.setText(console);
        consoleView.setTextSize(12);
        consoleView.setTextColor(COLOR_TEXT);
        consoleView.setTypeface(Typeface.MONOSPACE);
        consoleView.setTextIsSelectable(true);
        consoleView.setPadding(dp(16), dp(12), dp(16), dp(12));

        final ScrollView scroll = new ScrollView(this);
        scroll.setBackgroundColor(Color.rgb(11, 15, 26));
        scroll.addView(consoleView);

        final AlertDialog dialog = new AlertDialog.Builder(this)
                .setTitle(getString(R.string.run_console_title) + "  ·  " + displayName)
                .setView(scroll)
                .setPositiveButton(R.string.action_close, null)
                .create();
        dialog.show();
        if (dialog.getWindow() != null) {
            final int height = Math.max(dp(200), Math.min(
                    (int) (getResources().getDisplayMetrics().heightPixels * 0.62f), dp(560)));
            dialog.getWindow().setLayout(LinearLayout.LayoutParams.MATCH_PARENT, height);
        }
    }

    // --- Controller layer 1: virtual touch pad ------------------------------

    private void updateVirtualPadVisibility() {
        if (virtualPad == null) {
            return;
        }
        final boolean show = virtualEnabled && !(autoHideOnPhysical && !gamepadIds.isEmpty());
        if (show) {
            virtualPad.setVisibility(View.VISIBLE);
        } else {
            if (virtualPad.getVisibility() == View.VISIBLE) {
                virtualButtons = 0;
                virtualLt = 0;
                virtualRt = 0;
                virtualLx = 0;
                virtualLy = 0;
                virtualRx = 0;
                virtualRy = 0;
                virtualPad.releaseAll();
            }
            virtualPad.setVisibility(View.GONE);
        }
        applyGamepadState();
    }

    // --- Controller layer 2: physical USB / Bluetooth pads ------------------

    @Override
    public boolean dispatchKeyEvent(KeyEvent event) {
        if (event == null) {
            return super.dispatchKeyEvent(event);
        }
        final int action = event.getAction();
        final boolean down = action == KeyEvent.ACTION_DOWN;
        final boolean up = action == KeyEvent.ACTION_UP;
        if (!down && !up) {
            return super.dispatchKeyEvent(event);
        }
        final int keyCode = event.getKeyCode();
        final int mask = keyCodeToButtonMask(keyCode);
        boolean handled = false;
        if (mask != 0) {
            if (down) {
                physicalButtons |= mask;
            } else {
                physicalButtons &= ~mask;
            }
            handled = true;
        } else if (keyCode == KeyEvent.KEYCODE_BUTTON_L2) {
            physicalLt = down ? 255 : 0;
            handled = true;
        } else if (keyCode == KeyEvent.KEYCODE_BUTTON_R2) {
            physicalRt = down ? 255 : 0;
            handled = true;
        }
        if (handled) {
            applyGamepadState();
            return true;
        }
        return super.dispatchKeyEvent(event);
    }

    private static int keyCodeToButtonMask(int keyCode) {
        switch (keyCode) {
            case KeyEvent.KEYCODE_BUTTON_A:
                return VirtualControllerView.BTN_A;
            case KeyEvent.KEYCODE_BUTTON_B:
                return VirtualControllerView.BTN_B;
            case KeyEvent.KEYCODE_BUTTON_X:
                return VirtualControllerView.BTN_X;
            case KeyEvent.KEYCODE_BUTTON_Y:
                return VirtualControllerView.BTN_Y;
            case KeyEvent.KEYCODE_BUTTON_START:
                return VirtualControllerView.BTN_START;
            case KeyEvent.KEYCODE_BUTTON_SELECT:
                return VirtualControllerView.BTN_BACK;
            case KeyEvent.KEYCODE_BUTTON_L1:
                return VirtualControllerView.BTN_BLACK;
            case KeyEvent.KEYCODE_BUTTON_R1:
                return VirtualControllerView.BTN_WHITE;
            case KeyEvent.KEYCODE_BUTTON_THUMBL:
                return VirtualControllerView.BTN_LSTICK;
            case KeyEvent.KEYCODE_BUTTON_THUMBR:
                return VirtualControllerView.BTN_RSTICK;
            case KeyEvent.KEYCODE_DPAD_UP:
                return VirtualControllerView.BTN_UP;
            case KeyEvent.KEYCODE_DPAD_DOWN:
                return VirtualControllerView.BTN_DOWN;
            case KeyEvent.KEYCODE_DPAD_LEFT:
                return VirtualControllerView.BTN_LEFT;
            case KeyEvent.KEYCODE_DPAD_RIGHT:
                return VirtualControllerView.BTN_RIGHT;
            default:
                return 0;
        }
    }

    @Override
    public boolean dispatchGenericMotionEvent(MotionEvent event) {
        if (event == null) {
            return super.dispatchGenericMotionEvent(event);
        }
        final int source = event.getSource();
        if ((source & InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK
                && event.getAction() == MotionEvent.ACTION_MOVE) {
            physicalLx = axisToStick(event.getAxisValue(MotionEvent.AXIS_X));
            physicalLy = -axisToStick(event.getAxisValue(MotionEvent.AXIS_Y));
            physicalRx = axisToStick(pickAxis(event, MotionEvent.AXIS_Z, MotionEvent.AXIS_RX));
            physicalRy = -axisToStick(pickAxis(event, MotionEvent.AXIS_RZ, MotionEvent.AXIS_RY));

            final float hatX = event.getAxisValue(MotionEvent.AXIS_HAT_X);
            final float hatY = event.getAxisValue(MotionEvent.AXIS_HAT_Y);
            int hat = 0;
            if (hatX > 0.5f) {
                hat |= VirtualControllerView.BTN_RIGHT;
            } else if (hatX < -0.5f) {
                hat |= VirtualControllerView.BTN_LEFT;
            }
            if (hatY > 0.5f) {
                hat |= VirtualControllerView.BTN_DOWN;
            } else if (hatY < -0.5f) {
                hat |= VirtualControllerView.BTN_UP;
            }
            physicalHatButtons = hat;

            final float ltRaw = Math.max(event.getAxisValue(MotionEvent.AXIS_LTRIGGER),
                    event.getAxisValue(MotionEvent.AXIS_BRAKE));
            final float rtRaw = Math.max(event.getAxisValue(MotionEvent.AXIS_RTRIGGER),
                    event.getAxisValue(MotionEvent.AXIS_GAS));
            physicalLt = triggerToByte(ltRaw);
            physicalRt = triggerToByte(rtRaw);

            applyGamepadState();
            return true;
        }
        return super.dispatchGenericMotionEvent(event);
    }

    private static float pickAxis(MotionEvent event, int primaryAxis, int fallbackAxis) {
        final float primary = event.getAxisValue(primaryAxis);
        final float fallback = event.getAxisValue(fallbackAxis);
        return Math.abs(primary) >= Math.abs(fallback) ? primary : fallback;
    }

    private static int axisToStick(float raw) {
        if (Float.isNaN(raw)) {
            return 0;
        }
        final float magnitude = Math.min(Math.abs(raw), 1f);
        if (magnitude <= STICK_DEADZONE) {
            return 0;
        }
        final float scaled = (magnitude - STICK_DEADZONE) / (1f - STICK_DEADZONE);
        final int value = Math.round(scaled * 32767f);
        return raw < 0f ? -value : value;
    }

    private static int triggerToByte(float raw) {
        if (Float.isNaN(raw)) {
            return 0;
        }
        final float clamped = Math.max(0f, Math.min(1f, raw));
        if (clamped <= 0.08f) {
            return 0;
        }
        return Math.round(clamped * 255f);
    }

    private void refreshGamepadDevices() {
        if (inputManager == null) {
            return;
        }
        final Set<Integer> found = new HashSet<>();
        for (int id : inputManager.getInputDeviceIds()) {
            final InputDevice device = inputManager.getInputDevice(id);
            if (device == null) {
                continue;
            }
            final int sources = device.getSources();
            final boolean gamepad = (sources & InputDevice.SOURCE_GAMEPAD) == InputDevice.SOURCE_GAMEPAD;
            final boolean joystick = (sources & InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK;
            if (gamepad || joystick) {
                found.add(id);
            }
        }
        if (!found.equals(gamepadIds)) {
            gamepadIds.clear();
            gamepadIds.addAll(found);
            if (gamepadIds.isEmpty()) {
                resetPhysicalState();
            }
            updateVirtualPadVisibility();
        }
    }

    private void resetPhysicalState() {
        physicalButtons = 0;
        physicalHatButtons = 0;
        physicalLt = 0;
        physicalRt = 0;
        physicalLx = 0;
        physicalLy = 0;
        physicalRx = 0;
        physicalRy = 0;
        applyGamepadState();
    }

    private void releaseAllInputs() {
        if (virtualPad != null) {
            virtualPad.releaseAll();
        }
        virtualButtons = 0;
        virtualLt = 0;
        virtualRt = 0;
        virtualLx = 0;
        virtualLy = 0;
        virtualRx = 0;
        virtualRy = 0;
        resetPhysicalState();
        NativeBridge.nativeResetInput();
    }

    // --- Controller layer 3: shared native input backend --------------------

    private void applyGamepadState() {
        final int virtualMask = virtualEnabled ? virtualButtons : 0;
        final int physicalMask = (physicalButtons | physicalHatButtons)
                & VirtualControllerView.BTN_ALL;
        final int buttons = (virtualMask | physicalMask) & VirtualControllerView.BTN_ALL;
        final int lt = Math.max(virtualLt, physicalLt);
        final int rt = Math.max(virtualRt, physicalRt);
        final int lx = physicalLx != 0 ? physicalLx : virtualLx;
        final int ly = physicalLy != 0 ? physicalLy : virtualLy;
        final int rx = physicalRx != 0 ? physicalRx : virtualRx;
        final int ry = physicalRy != 0 ? physicalRy : virtualRy;
        NativeBridge.nativeSetGamepadState(buttons, lt, rt, lx, ly, rx, ry);
    }

    // --- Helpers ------------------------------------------------------------

    private void saveBoolPref(String key, boolean value) {
        getSharedPreferences(PREFS_NAME, MODE_PRIVATE).edit()
                .putBoolean(key, value)
                .apply();
    }
    private static String hex32(long value) {
        return String.format(Locale.US, "0x%08X", value & 0xFFFFFFFFL);
    }

    private GradientDrawable rounded(int fillColor, int strokeColor, int radiusDp, int strokeWidthDp) {
        GradientDrawable drawable = new GradientDrawable();
        drawable.setShape(GradientDrawable.RECTANGLE);
        drawable.setColor(fillColor);
        drawable.setCornerRadius(dp(radiusDp));
        if (strokeWidthDp > 0) {
            drawable.setStroke(dp(strokeWidthDp), strokeColor);
        }
        return drawable;
    }

    private int dp(int value) {
        return Math.round(value * getResources().getDisplayMetrics().density);
    }
}
