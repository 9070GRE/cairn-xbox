package org.cairn.xbox;

import android.app.Activity;
import android.app.ActivityManager;
import android.app.AlertDialog;
import android.content.Intent;
import android.content.SharedPreferences;
import android.content.pm.ConfigurationInfo;
import android.content.pm.PackageManager;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Outline;
import android.graphics.Rect;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.hardware.input.InputManager;
import android.media.AudioAttributes;
import android.media.AudioFormat;
import android.media.AudioTrack;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.ParcelFileDescriptor;
import android.os.SystemClock;
import android.util.DisplayMetrics;
import android.util.Log;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.Surface;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.View;
import android.view.ViewOutlineProvider;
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
import android.widget.Toast;

import java.io.File;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.HashSet;
import java.util.Locale;
import java.util.Set;
import java.util.concurrent.atomic.AtomicInteger;

/**
 * Phase-4 player screen: a live RuntimeSession (nativeStartSessionFd ->
 * nativeStepSession loop) drives guest execution on a background thread while
 * a SurfaceView render loop (selectable 30 / 60 FPS frame cap, frame-skip aware) presents either the
 * guest framebuffer (XID/frame HLE hooks) or the live status/controller
 * screen at the chosen video preset (0.5x 240p .. 2.25x 1080p, 16:9 wide)
 * with frame interpolation and Nearest/Bilinear/Sharpen filters. The screen
 * also hosts the three-layer controller stack (virtual touch pad + physical
 * USB/Bluetooth pad + shared native input backend), the translucent CAIRNX
 * quick-menu button (now including the video/quality settings dialog), and
 * the top-left status HUD.
 *
 * Phase 8 adds the audio output pipeline: a lightweight `cairn-audio` thread
 * reads 48 kHz stereo 16-bit PCM frames from the native AudioBuffer
 * (nativeReadAudio) and writes them to an Android `AudioTrack` in MODE_STREAM,
 * and the quick menu gains a `♪ Audio settings` dialog (mute ON/OFF, volume
 * 0/25/50/75/100 %, test tone) persisted in SharedPreferences. Real Xbox MCPX
 * APU / AC'97 / DirectSound emulation is still future work.
 *
 * Demo (preview) mode: launch with EXTRA_DEMO = true and no EXTRA_URI to open
 * the player without loading a game file. The live status screen, controllers
 * and video settings all work, so the UI can be tested from the library screen
 * without any .xbe/.iso file.
 *
 * Crash safety net: every entry point (onCreate, render loop, run session,
 * controller touch/draw handlers) catches Throwable and reports it in an
 * on-screen AlertDialog (exception class + message + top stack frames) instead
 * of crashing the app process.
 *
 * Phase 16: when the renderer setting is OpenGL ES 3.0 and the device supports
 * it, the 640x480 frame is presented through the GlesPresenter GPU path (EGL +
 * GLES 3.0: texture upload, scaling, 4:3 / 16:9 aspect, Nearest / Bilinear /
 * Sharpen filtering and optional frame interpolation in a GLSL ES 3.00
 * shader). Vulkan / OpenGL ES 2.0 selection or any EGL/GLES failure falls back
 * to the original software SurfaceView / Canvas presenter.
 */
public final class PlayerActivity extends Activity {
    public static final String EXTRA_URI = "org.cairn.xbox.extra.URI";
    public static final String EXTRA_NAME = "org.cairn.xbox.extra.NAME";
    public static final String EXTRA_DEMO = "org.cairn.xbox.extra.DEMO";
    // Phase 10: inspected Title ID, used as the per-game profile key and the
    // persistent save directory key (falls back to a sanitized file name).
    public static final String EXTRA_TITLE_ID = "org.cairn.xbox.extra.TITLE_ID";

    private static final String TAG = "CAIRNX";
    // Phase 19: the render loop's frame-rate cap is a user setting (30 / 60 FPS)
    // persisted in SharedPreferences and the per-game profile. 30 FPS stays the
    // default; 60 FPS lets a phone whose GPU frame is cheaper than 16.7 ms
    // (e.g. the Galaxy A15 after the Phase-18 batching, ~8.3 ms/frame) present
    // twice as often. The frame interval is derived per frame in the loop.
    private static final int DEFAULT_FPS_CAP = 30;
    private static final int MAX_FPS_CAP = 60;
    // Phase 18: 20,000-step batches held the native session lock for ~3 ms at
    // a time, stalling the cairn-render thread behind whole emulation batches.
    // 5,000 steps keeps the lock hold around ~0.8 ms so the render loop
    // (30/60 fps) is not queued behind heavy emulation.
    private static final int STEP_BATCH = 5_000;
    private static final float STICK_DEADZONE = 0.15f;
    // Phase 18: how often the GPU 3D batch summary is written (one line).
    private static final long GPU_STATS_LOG_INTERVAL_MS = 10_000L;

    // Phase-8 audio output: fixed 48 kHz stereo 16-bit PCM, 1024-frame chunks
    // (21.3 ms) read into a reused short[] and streamed through AudioTrack.
    private static final int AUDIO_SAMPLE_RATE = 48000;
    private static final int AUDIO_CHUNK_FRAMES = 1024;
    private static final int AUDIO_TEST_TONE_FREQ = 440;
    private static final int AUDIO_TEST_TONE_MS = 500;
    private static final int[] AUDIO_VOLUME_STEPS = {0, 25, 50, 75, 100};

    private static final String PREFS_NAME = "cairn_player";
    private static final String KEY_VIRTUAL_CONTROLLER = "virtual_controller_enabled";
    private static final String KEY_AUTO_HIDE = "auto_hide_on_physical_pad";
    private static final String KEY_VIDEO_SCALE = "video_scale_preset";
    private static final String KEY_VIDEO_RENDERER = "video_renderer";
    private static final String KEY_VIDEO_FRAMESKIP = "video_frame_skip";
    private static final String KEY_VIDEO_INTERP = "video_frame_interp";
    private static final String KEY_VIDEO_FILTER = "video_filter";
    private static final String KEY_VIDEO_WIDESCREEN = "video_widescreen";
    private static final String KEY_VIDEO_FPS_CAP = "video_fps_cap";
    private static final String KEY_AUDIO_MUTED = "audio_muted";
    private static final String KEY_AUDIO_VOLUME = "audio_volume_percent";
    // Phase 9: x86 basic-block decode cache ON/OFF (quick-menu video dialog).
    private static final String KEY_BLOCK_CACHE = "x86_block_cache_enabled";
    // Phase 10: per-game override profile (video + audio + block cache) keyed
    // by Title ID (or sanitized file name) and one-slot save state per game.
    private static final String KEY_PROFILE_PREFIX = "profile_override_";
    private static final String PROFILE_OVERRIDE_VERSION = "v1";
    private static final String SAVE_STATE_DIR = "states";
    private static final String SAVE_STATE_EXT = ".crns";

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
    private static final int COLOR_LOGO_RING = Color.rgb(34, 197, 94);  // #22C55E
    private static final int LOGO_SIZE_DP = 44;
    private static final int LOGO_TOP_MARGIN_DP = 4;
    // Phase-5 compact 3-line HUD: 10sp monospace, but capped so the widest
    // line ("EIP 0x03E00310 EAX 0x00000037", 29 chars at 0.6em) always fits
    // inside the top-left 21% of the screen width on both 20:9 and 16:9.
    private static final int HUD_WIDEST_LINE_CHARS = 29;
    private static final float HUD_MAX_WIDTH_FRACTION = 0.21f;
    private static final int HUD_MARGIN_DP = 4;
    // Phase 9: the HUD gained a 4th perf line (steps/s + cache hit rate). The
    // font size is also capped by height so the whole HUD still ends above the
    // central 4:3 key zone (top 12% of the screen).
    private static final int HUD_LINE_COUNT = 4;
    private static final float HUD_MAX_HEIGHT_FRACTION = 0.118f;
    private static final float HUD_LINE_HEIGHT_EM = 1.20f;

    private FrameLayout rootLayout;
    private SurfaceView surfaceView;
    private VirtualControllerView virtualPad;
    private ImageButton quickMenuButton;
    private TextView hudView;
    private FrameLayout.LayoutParams quickLayoutParams;
    private FrameLayout.LayoutParams hudLayoutParams;

    private Uri gameUri;
    private String displayName = "";
    private boolean demoMode = false;
    // Phase 10: Title ID / file-name profile key and save-state slot id.
    private String titleIdExtra = "";
    private String profileId = "";
    private String profileOverrideKey = "";
    private volatile boolean profileOverrideActive = false;
    private int safeTopInset = 0;
    private volatile boolean crashDialogShown = false;

    private volatile boolean resumed = false;
    private volatile boolean surfaceReady = false;
    private volatile boolean renderRunning = false;
    // Phase 17: direct ByteBuffer size for the serialised NV2A PGRAPH GPU
    // drawlist ("CGD1" stream: 20-byte header + clears/triangles/textures).
    // Phase 19 hotfix: the native command cap is 4096 (two or more nxdk frames
    // per render pull), so the buffer starts at 256 KiB and grows only when a
    // frame actually needs it, up to the worst-case CGD1 size (20 + 4096*124 +
    // 4*8 + 2 MiB texture budget ≈ 2.49 MiB, capped at 3 MiB).
    private static final int GPU_DRAW_LIST_INITIAL_BYTES = 256 * 1024;
    private static final int GPU_DRAW_LIST_MAX_BYTES = 3 * 1024 * 1024;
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
    // Phase 19: 30 or 60 FPS frame pacing cap (Java render loop only).
    private volatile int videoFpsCap = DEFAULT_FPS_CAP;

    // Phase-8 audio settings and the cairn-audio AudioTrack thread state.
    private volatile boolean audioMuted = false;
    private volatile int audioVolumePercent = 100;
    private volatile boolean blockCacheEnabled = true;
    private volatile boolean audioRunning = false;
    private Thread audioThread;
    private AudioTrack audioTrack;
    // Test tone request counter (incremented on the UI thread, consumed by
    // the audio thread which owns the phase / remaining-frame fields below).
    private final AtomicInteger testToneRequests = new AtomicInteger(0);
    private int testToneSeenRequests = 0;
    private int testToneFramesRemaining = 0;
    private double testTonePhase = 0.0;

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
        try {
            final Intent intent = getIntent();
            demoMode = intent != null && intent.getBooleanExtra(EXTRA_DEMO, false);
            final String uriString = intent == null ? null : intent.getStringExtra(EXTRA_URI);
            if (!demoMode && (uriString == null || uriString.isEmpty())) {
                finish();
                return;
            }
            if (demoMode) {
                gameUri = null;
                displayName = getString(R.string.preview_session_title);
            } else {
                gameUri = Uri.parse(uriString);
                final String extraName = intent.getStringExtra(EXTRA_NAME);
                displayName = (extraName == null || extraName.isEmpty())
                        ? getString(R.string.fallback_selected_file) : extraName;
            }
            // Phase 10: per-game profile key (Title ID preferred, sanitized
            // file name fallback; demo preview uses the fixed PREVIEW key).
            final String extraTitleId = intent == null ? null : intent.getStringExtra(EXTRA_TITLE_ID);
            titleIdExtra = extraTitleId == null ? "" : extraTitleId;
            profileId = demoMode ? "PREVIEW" : buildProfileId(titleIdExtra, displayName);
            profileOverrideKey = KEY_PROFILE_PREFIX + profileId;

            final SharedPreferences prefs = getSharedPreferences(PREFS_NAME, MODE_PRIVATE);
            virtualEnabled = prefs.getBoolean(KEY_VIRTUAL_CONTROLLER, true);
            autoHideOnPhysical = prefs.getBoolean(KEY_AUTO_HIDE, true);
            // Phase 9: generalized device-RAM profile, applied only on the very
            // first run (before any value is stored) and never over user choices.
            applyDeviceDefaultProfileIfFirstRun(prefs);
            videoScale = clampInt(prefs.getInt(KEY_VIDEO_SCALE, 1), 0, 3);
            videoRenderer = clampInt(prefs.getInt(KEY_VIDEO_RENDERER, 0), 0, 2);
            videoFrameSkip = clampInt(prefs.getInt(KEY_VIDEO_FRAMESKIP, 0), 0, 3);
            videoFrameInterp = prefs.getBoolean(KEY_VIDEO_INTERP, false);
            videoFilter = clampInt(prefs.getInt(KEY_VIDEO_FILTER, 0), 0, 2);
            videoWidescreen = prefs.getBoolean(KEY_VIDEO_WIDESCREEN, false);
            videoFpsCap = normalizeFpsCap(prefs.getInt(KEY_VIDEO_FPS_CAP, DEFAULT_FPS_CAP));
            audioMuted = prefs.getBoolean(KEY_AUDIO_MUTED, false);
            audioVolumePercent = clampInt(prefs.getInt(KEY_AUDIO_VOLUME, 100), 0, 100);
            blockCacheEnabled = prefs.getBoolean(KEY_BLOCK_CACHE, true);
            // Phase 10: a stored per-game override (profile_override_<id>) is
            // applied automatically when this game runs.
            profileOverrideActive = false;
            applyProfileOverrideIfPresent(prefs);
            applyVideoSettingsToNative();
            applyAudioSettingsToNative();
            applyBlockCacheToNative();
            // Phase 10: persistent T:/U: saves live under files/saves/<id>/.
            try {
                final File savesDir = new File(getFilesDir(), "saves");
                NativeBridge.nativeSetSaveRoot(savesDir.getAbsolutePath());
            } catch (Throwable error) {
                Log.w(TAG, "nativeSetSaveRoot failed", error);
            }

            getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);

            // IMPORTANT: setContentView() (buildViews) must run BEFORE any
            // WindowInsetsController / getInsetsController() call.
            // PhoneWindow.getInsetsController() dereferences mDecor directly
            // (mDecor.getWindowInsetsController()), and mDecor is null until
            // setContentView()/getDecorView() installs the decor view. Calling
            // it first threw NullPointerException in PlayerActivity.onCreate on
            // the Galaxy A15 (Android 17 / One UI 9) and crashed on launch.
            buildViews();
            configureImmersiveSafely();
            if (rootLayout != null) {
                rootLayout.post(this::configureImmersiveSafely);
            }

            inputManager = (InputManager) getSystemService(INPUT_SERVICE);
            updateVirtualPadVisibility();
            startRunThread();
        } catch (Throwable error) {
            handleCrash("onCreate", error);
        }
    }

    @Override
    protected void onResume() {
        super.onResume();
        resumed = true;
        configureImmersiveSafely();
        try {
            if (inputManager != null) {
                inputManager.registerInputDeviceListener(inputDeviceListener, null);
            }
            refreshGamepadDevices();
            updateVirtualPadVisibility();
            if (surfaceReady) {
                startRenderThread();
            }
            startAudioThread();
        } catch (Throwable error) {
            handleCrash("onResume", error);
        }
    }

    @Override
    protected void onPause() {
        super.onPause();
        resumed = false;
        stopRenderThread();
        stopAudioThread();
        try {
            if (inputManager != null) {
                inputManager.unregisterInputDeviceListener(inputDeviceListener);
            }
        } catch (Throwable error) {
            Log.w(TAG, "unregisterInputDeviceListener failed", error);
        }
        releaseAllInputs();
    }

    @Override
    protected void onDestroy() {
        stopRunSession();
        stopRenderThread();
        stopAudioThread();
        releaseAllInputs();
        super.onDestroy();
    }

    @Override
    public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        if (hasFocus) {
            configureImmersiveSafely();
        }
    }

    private void configureImmersive() {
        final Window window = getWindow();
        if (window == null) {
            return;
        }
        // Resolve (install) the decor view first so PhoneWindow.mDecor is not
        // null when getInsetsController() is called below.
        final View decor = window.getDecorView();
        if (decor == null) {
            return;
        }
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

    private void configureImmersiveSafely() {
        try {
            configureImmersive();
        } catch (Throwable error) {
            Log.w(TAG, "configureImmersive failed", error);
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
        rootLayout.setOnApplyWindowInsetsListener((view, insets) -> {
            int top = 0;
            try {
                if (Build.VERSION.SDK_INT >= 30) {
                    top = insets.getInsets(
                            WindowInsets.Type.displayCutout() | WindowInsets.Type.statusBars()).top;
                } else {
                    top = insets.getSystemWindowInsetTop();
                }
            } catch (Throwable ignored) {
                top = 0;
            }
            applySafeTopInset(top);
            return insets;
        });

        surfaceView = new SurfaceView(this);
        rootLayout.addView(surfaceView, new FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.MATCH_PARENT));
        surfaceView.getHolder().addCallback(new SurfaceHolder.Callback() {
            @Override
            public void surfaceCreated(SurfaceHolder holder) {
                surfaceReady = true;
                if (resumed) {
                    startRenderThread();
                    startAudioThread();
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
                stopAudioThread();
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
        virtualPad.setOnErrorListener((where, error) -> handleCrash(where, error));
        rootLayout.addView(virtualPad, new FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.MATCH_PARENT));

        hudView = new TextView(this);
        hudView.setTextColor(COLOR_TEXT);
        // 10sp monospace, shrunk only if needed so the widest line stays
        // within the left 21% margin on narrower (16:9) screens.
        final DisplayMetrics hudMetrics = getResources().getDisplayMetrics();
        final float tenSpPx = TypedValue.applyDimension(TypedValue.COMPLEX_UNIT_SP, 10f, hudMetrics);
        final float widthCappedPx =
                (hudMetrics.widthPixels * HUD_MAX_WIDTH_FRACTION - 3f * dp(HUD_MARGIN_DP))
                        / (HUD_WIDEST_LINE_CHARS * 0.60f);
        // Phase 9: cap by height too so the 4-line HUD (stats / regs / video /
        // perf) stays entirely above the central key zone on any screen.
        final float heightCappedPx =
                (hudMetrics.heightPixels * HUD_MAX_HEIGHT_FRACTION - dp(HUD_MARGIN_DP) - 2f * dp(3))
                        / (HUD_LINE_COUNT * HUD_LINE_HEIGHT_EM);
        hudView.setTextSize(TypedValue.COMPLEX_UNIT_PX,
                Math.max(1f, Math.min(tenSpPx, Math.min(widthCappedPx, heightCappedPx))));
        hudView.setTypeface(Typeface.MONOSPACE);
        hudView.setLineSpacing(0f, 1.0f);
        hudView.setPadding(dp(HUD_MARGIN_DP), dp(3), dp(HUD_MARGIN_DP), dp(3));
        hudView.setElevation(dp(8));
        GradientDrawable hudBackground = new GradientDrawable();
        hudBackground.setShape(GradientDrawable.RECTANGLE);
        hudBackground.setCornerRadius(dp(8));
        hudBackground.setColor(Color.argb(150, 11, 15, 26));
        hudView.setBackground(hudBackground);
        hudLayoutParams = new FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.WRAP_CONTENT, FrameLayout.LayoutParams.WRAP_CONTENT,
                Gravity.TOP | Gravity.START);
        hudLayoutParams.leftMargin = dp(HUD_MARGIN_DP);
        hudLayoutParams.topMargin = dp(HUD_MARGIN_DP);
        rootLayout.addView(hudView, hudLayoutParams);

        // Translucent CAIRNX logo quick-menu button: the circular legacy launcher
        // icon (Liquid Glass tile cropped to a circle) fills the oval clip
        // edge-to-edge, with a semi-transparent dark disc and a 2dp green
        // (#22C55E) ring so it is clearly visible over both the status screen
        // and guest frames — no rounded-square tile border inside the ring.
        quickMenuButton = new ImageButton(this);
        quickMenuButton.setImageResource(R.mipmap.ic_launcher_round);
        quickMenuButton.setScaleType(ImageView.ScaleType.FIT_CENTER);
        quickMenuButton.setAlpha(0.78f);
        quickMenuButton.setPadding(dp(3), dp(3), dp(3), dp(3));
        GradientDrawable buttonBackground = new GradientDrawable();
        buttonBackground.setShape(GradientDrawable.OVAL);
        buttonBackground.setColor(Color.argb(190, 11, 15, 26));
        buttonBackground.setStroke(dp(2), COLOR_LOGO_RING);
        quickMenuButton.setBackground(buttonBackground);
        quickMenuButton.setClipToOutline(true);
        quickMenuButton.setOutlineProvider(new ViewOutlineProvider() {
            @Override
            public void getOutline(View view, Outline outline) {
                outline.setOval(0, 0, view.getWidth(), view.getHeight());
            }
        });
        quickMenuButton.setElevation(dp(12));
        quickMenuButton.setTranslationZ(dp(12));
        quickMenuButton.setContentDescription(getString(R.string.quick_menu_open));
        quickMenuButton.setOnClickListener(view -> showQuickMenu());
        quickMenuButton.setClickable(true);
        quickMenuButton.setFocusable(true);
        quickLayoutParams = new FrameLayout.LayoutParams(dp(LOGO_SIZE_DP), dp(LOGO_SIZE_DP),
                Gravity.TOP | Gravity.CENTER_HORIZONTAL);
        // Keep the green-ring circular logo inside the top 12% band: on shorter
        // or denser screens cap the diameter relative to screen height.
        final int cappedLogoPx = Math.round(Math.min(
                TypedValue.applyDimension(TypedValue.COMPLEX_UNIT_DIP, LOGO_SIZE_DP, hudMetrics),
                Math.max(hudMetrics.heightPixels * 0.105f, dp(30))));
        quickLayoutParams.width = cappedLogoPx;
        quickLayoutParams.height = cappedLogoPx;
        quickLayoutParams.topMargin = dp(LOGO_TOP_MARGIN_DP);
        rootLayout.addView(quickMenuButton, quickLayoutParams);
        quickMenuButton.bringToFront();

        setContentView(rootLayout);
        rootLayout.requestApplyInsets();
    }

    private void applySafeTopInset(int top) {
        if (top < 0) {
            top = 0;
        }
        final int hudTop = dp(HUD_MARGIN_DP) + top;
        final int logoTop = dp(LOGO_TOP_MARGIN_DP) + top;
        if (top == safeTopInset && quickLayoutParams != null
                && quickLayoutParams.topMargin == logoTop
                && hudLayoutParams != null && hudLayoutParams.topMargin == hudTop) {
            return;
        }
        safeTopInset = top;
        if (quickLayoutParams != null && quickMenuButton != null) {
            quickLayoutParams.topMargin = logoTop;
            quickMenuButton.setLayoutParams(quickLayoutParams);
        }
        if (hudLayoutParams != null && hudView != null) {
            hudLayoutParams.topMargin = hudTop;
            hudView.setLayoutParams(hudLayoutParams);
        }
    }

    // --- Crash safety net ---------------------------------------------------

    private static String describeThrowable(Throwable error) {
        if (error == null) {
            return "unknown error";
        }
        final StringBuilder out = new StringBuilder();
        out.append(error.getClass().getName());
        final String message = error.getMessage();
        if (message != null && !message.isEmpty()) {
            out.append(": ").append(message);
        }
        final StackTraceElement[] frames = error.getStackTrace();
        final int limit = Math.min(frames == null ? 0 : frames.length, 12);
        for (int i = 0; i < limit; i++) {
            out.append("\n  at ").append(frames[i].toString());
        }
        final Throwable cause = error.getCause();
        if (cause != null && cause != error) {
            out.append("\nCaused by: ").append(cause.getClass().getName());
            if (cause.getMessage() != null && !cause.getMessage().isEmpty()) {
                out.append(": ").append(cause.getMessage());
            }
            final StackTraceElement[] causeFrames = cause.getStackTrace();
            final int causeLimit = Math.min(causeFrames == null ? 0 : causeFrames.length, 6);
            for (int i = 0; i < causeLimit; i++) {
                out.append("\n  at ").append(causeFrames[i].toString());
            }
        }
        if (out.length() > 1800) {
            return out.substring(0, 1800) + "\n…";
        }
        return out.toString();
    }

    private void handleCrash(final String where, final Throwable error) {
        Log.e(TAG, "CAIRNX safety net caught error in " + where, error);
        final String detail = describeThrowable(error);
        if (crashDialogShown) {
            return;
        }
        crashDialogShown = true;
        try {
            runOnUiThread(() -> showCrashDialog(where, detail));
        } catch (Throwable ignored) {
            // Last resort: nothing else can be done without a UI thread.
        }
    }

    private void showCrashDialog(String where, String detail) {
        try {
            if (isFinishing() || isDestroyed()) {
                Toast.makeText(getApplicationContext(), detail, Toast.LENGTH_LONG).show();
                return;
            }
            new AlertDialog.Builder(this)
                    .setTitle(getString(R.string.crash_dialog_title) + "  ·  " + where)
                    .setMessage(detail)
                    .setPositiveButton(R.string.action_close, null)
                    .show();
        } catch (Throwable dialogError) {
            try {
                Toast.makeText(getApplicationContext(), detail, Toast.LENGTH_LONG).show();
            } catch (Throwable ignored) {
                // Nothing more can be presented safely.
            }
        }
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

    // Phase 19: only 30 and 60 FPS are valid caps; anything else falls back to 30.
    private static int normalizeFpsCap(int fps) {
        return fps >= MAX_FPS_CAP ? MAX_FPS_CAP : DEFAULT_FPS_CAP;
    }

    private static int targetHeight(int scale) {
        return SCALE_HEIGHTS[clampInt(scale, 0, 3)];
    }

    private static int targetWidth(int scale, boolean widescreen) {
        final int index = clampInt(scale, 0, 3);
        return widescreen ? SCALE_WIDTHS_16_9[index] : SCALE_WIDTHS_4_3[index];
    }

    private void renderLoop() {
        try {
            renderLoopInternal();
        } catch (Throwable error) {
            handleCrash("renderLoop", error);
        }
    }

    private void renderLoopInternal() {
        final long[] progress = new long[4];
        final long[] perf = new long[6];
        final Rect dstRect = new Rect();
        int[] pixels = null;
        Bitmap bitmap = null;
        int bufferWidth = 0;
        int bufferHeight = 0;

        // Phase 16: OpenGL ES 3.0 GPU presenter state (render thread only).
        GlesPresenter presenter = null;
        ByteBuffer gpuFrame = null;
        boolean gpuFailed = false;
        int lastRendererMode = -1;
        // Phase 17: GPU 3D draw-call offload state. gpuDrawList holds the
        // serialised NV2A PGRAPH frame drawlist ("CGD1"); gpuOffloadArmed
        // mirrors whether nativeSetGpuDrawOffload(true) is active.
        ByteBuffer gpuDrawList = null;
        int gpuDrawListBytes = GPU_DRAW_LIST_INITIAL_BYTES;
        boolean gpuPgraphFailed = false;
        boolean gpuOffloadArmed = false;

        long slotIndex = 0;
        long renderedFrame = 0;
        long fpsWindowStart = SystemClock.elapsedRealtime();
        int fpsFrames = 0;
        long lastHudUpdate = 0;
        long lastGpuStatsLog = SystemClock.elapsedRealtime();
        boolean autoSkipNext = false;
        // Phase 21: absolute frame deadline grid for drift-free frame pacing.
        long paceDeadlineNs = System.nanoTime();

        try {
            while (renderRunning) {
                final long frameStartNs = System.nanoTime();
                long presentNs = 0L;  // Phase 21: time spent presenting this frame
                // Phase 19: frame pacing uses the live FPS cap setting (30/60)
                // for both the loop sleep and the Auto frame-skip budget.
                final long frameIntervalNs = 1_000_000_000L / normalizeFpsCap(videoFpsCap);

                // Resolution/quality settings may change from the dialog at any
                // time. The software presenter allocates its pixel array and
                // Bitmap lazily only when it actually presents a frame.
                final int scale = videoScale;
                final boolean widescreen = videoWidescreen;
                final int targetW = targetWidth(scale, widescreen);
                final int targetH = targetHeight(scale);

                // Phase 16: presenter selection. Renderer mode 0 (OpenGL ES
                // 3.0) uses the EGL / GLES 3.0 GPU presenter when the device
                // supports it; Vulkan (1) and GLES 2.0 (2) keep the software
                // SurfaceView / Canvas presenter. After an init or draw
                // failure the GPU path stays off (and the software path is
                // used) until the user selects a different renderer mode.
                final int rendererMode = videoRenderer;
                if (rendererMode != lastRendererMode) {
                    lastRendererMode = rendererMode;
                    gpuFailed = false;
                    gpuPgraphFailed = false;
                }
                final boolean wantGpu = rendererMode == 0 && isGles3Supported() && !gpuFailed;
                if (!wantGpu && presenter != null) {
                    if (gpuOffloadArmed) {
                        NativeBridge.nativeSetGpuDrawOffload(false);
                        gpuOffloadArmed = false;
                    }
                    presenter.release();
                    presenter = null;
                }
                if (wantGpu && presenter == null) {
                    try {
                        final SurfaceView sv = surfaceView;
                        final Surface surface = sv != null ? sv.getHolder().getSurface() : null;
                        if (surface != null && surface.isValid()) {
                            if (gpuFrame == null) {
                                gpuFrame = ByteBuffer.allocateDirect(GlesPresenter.FRAME_BYTES)
                                        .order(ByteOrder.nativeOrder());
                            }
                            final GlesPresenter candidate = new GlesPresenter();
                            if (candidate.initialize(surface)) {
                                presenter = candidate;
                            } else {
                                candidate.release();
                                gpuFailed = true;
                            }
                        }
                    } catch (Throwable error) {
                        Log.w(TAG, "GLES 3.0 presenter unavailable; using software presenter",
                                error);
                        gpuFailed = true;
                        presenter = null;
                    }
                }

                // Frame skip: Off renders every frame; One skips 1 of every 2
                // render slots; Two skips 2 of every 3; Auto skips the next frame
                // only after the previous render overran the current FPS cap budget.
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

                    // Phase 16: GPU presenter path (OpenGL ES 3.0). The native
                    // side fills the raw 640x480 frame into a direct ByteBuffer;
                    // the GLSL ES 3.00 shader does scaling, aspect ratio,
                    // Nearest/Bilinear/Sharpen filtering and optional frame
                    // interpolation on the GPU. On failure the presenter is
                    // released and this frame is presented by the software
                    // Canvas path below instead.
                    final long presentStartNs = System.nanoTime();
                    boolean presented = false;
                    if (presenter != null) {
                        // Phase 17: GPU 3D draw-call offload. When the presenter's
                        // GlesPgraphRenderer is ready, the native core records the
                        // NV2A PGRAPH drawlist (clears + diffuse triangles) without
                        // CPU rasterising it; the GPU renders it into the FBO texture
                        // and the Phase-16 presenter shader scales/filters/interpolates
                        // it. Phase 19 hotfix: a transient overflow/bufsize fallback
                        // only skips this one frame on the CPU (offload stays armed);
                        // fatal reasons and GL draw failures disable the offload for
                        // this session and fall back to the CPU rasteriser.
                        boolean gpuFramePresented = false;
                        if (presenter.supportsPgraph() && !gpuPgraphFailed) {
                            try {
                                if (!gpuOffloadArmed) {
                                    NativeBridge.nativeSetGpuDrawOffload(true);
                                    gpuOffloadArmed = true;
                                }
                                if (gpuDrawList == null) {
                                    gpuDrawList = ByteBuffer.allocateDirect(gpuDrawListBytes)
                                            .order(ByteOrder.nativeOrder());
                                }
                                int drawBytes = NativeBridge.nativeRenderGpuDrawList(
                                        gpuDrawList, gpuDrawListBytes);
                                // Phase 19 hotfix: bufsize is transient — the native
                                // frame list is kept, so grow the direct buffer (only
                                // as far as this frame needs) and retry immediately.
                                while (drawBytes == NativeBridge.GPU_DRAW_PULL_BUFSIZE
                                        && gpuDrawListBytes < GPU_DRAW_LIST_MAX_BYTES) {
                                    gpuDrawListBytes = Math.min(GPU_DRAW_LIST_MAX_BYTES,
                                            gpuDrawListBytes * 2);
                                    gpuDrawList = ByteBuffer.allocateDirect(gpuDrawListBytes)
                                            .order(ByteOrder.nativeOrder());
                                    drawBytes = NativeBridge.nativeRenderGpuDrawList(
                                            gpuDrawList, gpuDrawListBytes);
                                }
                                if (drawBytes > 0) {
                                    if (presenter.drawGpuFrame(gpuDrawList, drawBytes, videoFilter,
                                            videoFrameInterp, widescreen)) {
                                        gpuFramePresented = true;
                                        presented = true;
                                    } else {
                                        Log.w(TAG, "GPU 3D frame draw failed; using CPU rasteriser");
                                        appendSessionLog("[GPU3D] GPU 3D frame draw failed; using CPU rasteriser");
                                        NativeBridge.nativeSetGpuDrawOffload(false);
                                        gpuOffloadArmed = false;
                                        gpuPgraphFailed = true;
                                        presenter.disablePgraph();
                                    }
                                } else if (drawBytes == 0) {
                                    // Phase 20: no new COMPLETED guest frame since the last
                                    // pull (the guest is mid-frame between scanout flips).
                                    // Keep the last completed GPU frame on screen: re-present
                                    // it through the presenter shader instead of drawing a
                                    // mid-frame partial/black drawlist or falling back to
                                    // the CPU framebuffer (which is not rasterised while
                                    // the GPU offload owns the frame and would be black).
                                    if (presenter.holdLastGpuFrame(videoFilter, widescreen)) {
                                        gpuFramePresented = true;
                                        presented = true;
                                    }
                                    // Still no completed GPU frame (boot / 2D-only title):
                                    // the software-frame path below presents the source.
                                } else if (drawBytes < 0) {
                                    final String reason = NativeBridge.gpuDrawPullReason(drawBytes);
                                    Log.w(TAG, "GPU drawlist fallback (" + reason
                                            + "); using CPU rasteriser");
                                    appendSessionLog("[GPU3D] GPU drawlist fallback (" + reason
                                            + "); using CPU rasteriser");
                                    if (NativeBridge.isGpuDrawPullTransient(drawBytes)) {
                                        // Phase 19 hotfix / Phase 20: overflow (the
                                        // staging list exceeded 4096 commands) or bufsize
                                        // is a one-frame hiccup. The offload stays armed
                                        // and the native gate discards the dropped
                                        // frame's tail at the next scanout flip; keep the
                                        // last completed GPU frame on screen meanwhile
                                        // (never a black/partial CPU frame).
                                        if (presenter.holdLastGpuFrame(videoFilter, widescreen)) {
                                            gpuFramePresented = true;
                                            presented = true;
                                        }
                                    } else {
                                        NativeBridge.nativeSetGpuDrawOffload(false);
                                        gpuOffloadArmed = false;
                                        gpuPgraphFailed = true;
                                        presenter.disablePgraph();
                                    }
                                }
                                // drawBytes < 0: transient overflow/bufsize keeps the
                                // GPU path armed and holds the last completed frame;
                                // fatal reasons disable the offload (CPU fallback).
                            } catch (Throwable error) {
                                Log.w(TAG, "GPU 3D drawlist path threw; falling back to CPU", error);
                                appendSessionLog("[GPU3D] GPU 3D drawlist path threw; falling back to CPU");
                                gpuOffloadArmed = false;
                                gpuPgraphFailed = true;
                                try {
                                    NativeBridge.nativeSetGpuDrawOffload(false);
                                } catch (Throwable ignored) {
                                }
                                try {
                                    presenter.disablePgraph();
                                } catch (Throwable ignored) {
                                }
                            }
                        } else if (gpuOffloadArmed) {
                            // Pgraph renderer unavailable: make sure the CPU
                            // rasteriser is active again.
                            NativeBridge.nativeSetGpuDrawOffload(false);
                            gpuOffloadArmed = false;
                        }
                        if (!gpuFramePresented) {
                            final int srcStatus = NativeBridge.nativeRenderSourceFrame(gpuFrame,
                                    GlesPresenter.SRC_WIDTH, GlesPresenter.SRC_HEIGHT, renderedFrame);
                            if (srcStatus >= 0 && presenter != null && presenter.drawFrame(gpuFrame,
                                    videoFilter, videoFrameInterp, widescreen)) {
                                presented = true;
                            } else {
                                Log.w(TAG, "GLES 3.0 presenter draw failed; falling back to software");
                                appendSessionLog("[GPU3D] GLES 3.0 presenter draw failed; falling back to software");
                                if (gpuOffloadArmed) {
                                    NativeBridge.nativeSetGpuDrawOffload(false);
                                    gpuOffloadArmed = false;
                                }
                                presenter.release();
                                presenter = null;
                                gpuFailed = true;
                            }
                        }
                    }

                    boolean surfaceBroken = false;
                    if (!presented) {
                        if (pixels == null || bitmap == null ||
                                bufferWidth != targetW || bufferHeight != targetH) {
                            if (bitmap != null) {
                                bitmap.recycle();
                            }
                            bufferWidth = targetW;
                            bufferHeight = targetH;
                            pixels = new int[bufferWidth * bufferHeight];
                            bitmap = Bitmap.createBitmap(bufferWidth, bufferHeight,
                                    Bitmap.Config.ARGB_8888);
                        }

                        NativeBridge.nativeRenderFrame(pixels, bufferWidth, bufferHeight, renderedFrame);
                        bitmap.setPixels(pixels, 0, bufferWidth, 0, 0, bufferWidth, bufferHeight);

                        final SurfaceHolder holder = surfaceView.getHolder();
                        Canvas canvas = null;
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
                    }
                    if (surfaceBroken) {
                        if (!surfaceReady) {
                            break;
                        }
                        sleepQuietly(50L);
                        slotIndex++;
                        continue;
                    }
                    presentNs = System.nanoTime() - presentStartNs;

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
                        NativeBridge.nativeGetPerfStats(perf);
                        final String hud = buildHudText(steps, eip, eax, currentFps, running, perf);
                        runOnUiThread(() -> {
                            if (hudView != null && !isFinishing() && !isDestroyed()) {
                                hudView.setText(hud);
                            }
                        });
                        // Phase 18: one compact GPU 3D batch summary line every
                        // 10 s (draw calls per frame vs raw drawlist commands),
                        // visible in logcat and the in-app execution log.
                        if (presenter != null && nowElapsed - lastGpuStatsLog >= GPU_STATS_LOG_INTERVAL_MS) {
                            final String gpuStats = presenter.consumePgraphStatsSummary();
                            if (gpuStats != null) {
                                lastGpuStatsLog = nowElapsed;
                                final String line = String.format(Locale.US, "[GPU3D] %s, %.1f fps",
                                        gpuStats, currentFps);
                                Log.i(TAG, line);
                                appendSessionLog(line);
                            }
                        }
                    }

                    if (skipMode == 1) {
                        final long renderNs = System.nanoTime() - frameStartNs;
                        autoSkipNext = renderNs > frameIntervalNs;
                    }
                } else {
                    // Skipped slot: keep the HUD usable (auto mode can skip one
                    // frame at a time) and pace the loop below.
                    final long nowElapsed = SystemClock.elapsedRealtime();
                    if (nowElapsed - lastHudUpdate >= 250L) {
                        lastHudUpdate = nowElapsed;
                        NativeBridge.nativeGetRunProgress(progress);
                        NativeBridge.nativeGetPerfStats(perf);
                        final String hud = buildHudText((int) progress[1], (int) progress[2], (int) progress[3],
                                currentFps, progress[0] != 0, perf);
                        runOnUiThread(() -> {
                            if (hudView != null && !isFinishing() && !isDestroyed()) {
                                hudView.setText(hud);
                            }
                        });
                    }
                }

                slotIndex++;
                paceDeadlineNs += frameIntervalNs;
                // Phase 21: precise frame pacing for 60 FPS without micro-stutter.
                //  1. If presentation itself already waited on the display
                //     pipeline (eglSwapBuffers / BufferQueue blocked for at
                //     least half the frame budget), do not add a sleep that
                //     could push the next swap past the following vsync —
                //     the next present paces the loop (re-anchor the grid).
                //  2. Otherwise Thread.sleep() only the bulk and spin-wait
                //     the last ~1.2 ms up to an ABSOLUTE deadline grid.
                //     Android's timer slack makes Thread.sleep() overshoot by
                //     1-3 ms; a per-frame "now + interval" sleep carried that
                //     overshoot into every frame (drift + missed vsyncs). The
                //     absolute grid absorbs it, and the short spin removes it.
                final boolean presenterPaced = presentNs > 0L && presentNs * 2L >= frameIntervalNs;
                if (presenterPaced) {
                    paceDeadlineNs = System.nanoTime();
                } else {
                    final long sleepNs = paceDeadlineNs - System.nanoTime();
                    if (sleepNs > 0L) {
                        final long spinGuardNs = 1_200_000L;
                        final long bulkNs = sleepNs - spinGuardNs;
                        if (bulkNs >= 2_000_000L) {
                            try {
                                Thread.sleep(bulkNs / 1_000_000L, (int) (bulkNs % 1_000_000L));
                            } catch (InterruptedException e) {
                                if (!renderRunning) {
                                    break;
                                }
                            }
                        }
                        while (renderRunning && System.nanoTime() < paceDeadlineNs) {
                            // Final <= ~1.2 ms: wait for the exact frame deadline.
                        }
                    }
                    // If a stall pushed us more than a whole frame behind,
                    // re-anchor instead of bursting frames to catch up.
                    final long nowNs = System.nanoTime();
                    if (nowNs - paceDeadlineNs >= frameIntervalNs) {
                        paceDeadlineNs = nowNs;
                    }
                }
            }
        } finally {
            // Release the EGL surface / context on the thread that owns it
            // before the render loop exits (surfaceDestroyed / onPause).
            if (gpuOffloadArmed) {
                try {
                    NativeBridge.nativeSetGpuDrawOffload(false);
                } catch (Throwable ignored) {
                    // Session may already be gone.
                }
                gpuOffloadArmed = false;
            }
            if (presenter != null) {
                presenter.release();
                presenter = null;
            }
            if (bitmap != null) {
                try {
                    bitmap.recycle();
                } catch (Throwable ignored) {
                    // Bitmap already recycled or GPU still referencing it.
                }
            }
        }
    }

    private static void sleepQuietly(long millis) {
        try {
            Thread.sleep(millis);
        } catch (InterruptedException ignored) {
            // The loop condition handles shutdown.
        }
    }

    // Phase 18: appends a diagnostic line to the in-app execution log (never throws).
    private static void appendSessionLog(String line) {
        try {
            NativeBridge.nativeAppendLog(line);
        } catch (Throwable ignored) {
            // Never let diagnostics crash the player.
        }
    }

    private String buildHudText(int steps, int eip, int eax, float fps, boolean running, long[] perf) {
        String summary = null;
        try {
            summary = NativeBridge.nativeGetGamepadSummary();
        } catch (Throwable error) {
            summary = error.getClass().getSimpleName();
        }
        if (summary == null || summary.isEmpty()) {
            summary = getString(R.string.hud_input_none);
        }
        // Keep the third line within the same 29-column budget as the EIP/EAX
        // line so the HUD stays inside the left 21% margin.
        if (summary.length() > 9) {
            summary = summary.substring(0, 8) + "…";
        }
        final String fpsText = String.format(Locale.US, "%.1f", fps);
        // Phase 9: 4th lightweight perf line, e.g. "1.2M/s · CACHE 96%".
        final long stepsPerSecond = (perf != null && perf.length >= 6) ? Math.max(0L, perf[0]) : 0L;
        final int cachePercent = (perf != null && perf.length >= 6)
                ? clampInt((int) (perf[3] / 10L), 0, 100) : 0;
        final String perfLine = getString(R.string.hud_line_perf,
                formatStepsPerSecond(stepsPerSecond), cachePercent);
        // Compact 4-line HUD: stats / registers / video-state-input / perf.
        return getString(R.string.hud_line_stats, fpsText, steps)
                + "\n" + getString(R.string.hud_line_regs, hex32(eip), hex32(eax))
                + "\n" + getString(R.string.hud_line_video, videoPresetLabel(), running ? "RUN" : "IDLE")
                + " · " + summary
                + "\n" + perfLine;
    }

    private static String formatStepsPerSecond(long stepsPerSecond) {
        if (stepsPerSecond >= 1_000_000L) {
            return String.format(Locale.US, "%.1fM/s", stepsPerSecond / 1_000_000.0);
        }
        if (stepsPerSecond >= 1_000L) {
            return String.format(Locale.US, "%.0fK/s", stepsPerSecond / 1_000.0);
        }
        return stepsPerSecond + "/s";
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
        if (demoMode || gameUri == null) {
            // Preview mode: no file is opened and no native session is started;
            // nativeRenderFrame safely shows the live status screen.
            runStarted = true;
            runRunning = false;
            runFinished = true;
            return;
        }
        runStarted = true;
        runRunning = true;
        runThread = new Thread(() -> {
            try {
                try (ParcelFileDescriptor descriptor = getContentResolver().openFileDescriptor(gameUri, "r")) {
                    if (descriptor == null) {
                        runErrorText = getString(R.string.error_no_descriptor);
                        return;
                    }
                    if (!NativeBridge.nativeStartSessionFd(descriptor.getFd(),
                            descriptor.getStatSize(), displayName)) {
                        runErrorText = getString(R.string.error_session_start);
                        return;
                    }
                } catch (Exception e) {
                    String detail = e.getMessage();
                    if (detail == null || detail.isEmpty()) {
                        detail = e.getClass().getSimpleName();
                    }
                    runErrorText = detail;
                    return;
                }
                runStepLoop();
            } catch (Throwable error) {
                runErrorText = describeThrowable(error);
                handleCrash("runSession", error);
            } finally {
                runRunning = false;
                runFinished = true;
            }
        }, "cairn-run");
        runThread.setDaemon(true);
        runThread.start();
    }

    // Steps the live native session until it stops/halts or runRunning clears.
    private void runStepLoop() {
        final long[] progress = new long[5];
        while (runRunning) {
            final boolean alive = NativeBridge.nativeStepSession(STEP_BATCH, progress);
            if (!alive) {
                break;
            }
            Thread.yield();
        }
    }

    // Phase 10: after nativeLoadState() re-arms a halted session, restart the
    // step thread (without starting a new native session).
    private void startSteppingThreadIfNeeded() {
        if (demoMode || gameUri == null || !runStarted) {
            return;
        }
        final Thread existing = runThread;
        if (runRunning && existing != null && existing.isAlive()) {
            return;
        }
        runRunning = true;
        runFinished = false;
        runThread = new Thread(() -> {
            try {
                runStepLoop();
            } catch (Throwable error) {
                runErrorText = describeThrowable(error);
                handleCrash("runSession", error);
            } finally {
                runRunning = false;
                runFinished = true;
            }
        }, "cairn-run");
        runThread.setDaemon(true);
        runThread.start();
    }

    private void stopRunSession() {
        runRunning = false;
        try {
            NativeBridge.nativeStopSession();
        } catch (Throwable error) {
            Log.w(TAG, "nativeStopSession failed", error);
        }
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
        try {
            final LinearLayout box = new LinearLayout(this);
            box.setOrientation(LinearLayout.VERTICAL);
            box.setPadding(dp(20), dp(8), dp(20), dp(12));

            final Button resumeButton = menuButton(getString(R.string.quick_menu_resume), COLOR_ACCENT);
            final Button videoButton = menuButton(getString(R.string.quick_menu_video), Color.rgb(45, 58, 86));
            final Button virtualButton = menuButton(virtualControllerLabel(), Color.rgb(45, 58, 86));
            final Button autoHideButton = menuButton(autoHideLabel(), Color.rgb(45, 58, 86));
            final Button audioButton = menuButton(getString(R.string.quick_menu_audio), Color.rgb(45, 58, 86));
            // Phase 10: one-slot save state save / load (BMP symbols only).
            final Button saveStateButton = menuButton(getString(R.string.quick_menu_save_state), Color.rgb(45, 58, 86));
            final Button loadStateButton = menuButton(getString(R.string.quick_menu_load_state), Color.rgb(45, 58, 86));
            final Button logsButton = menuButton(getString(R.string.quick_menu_logs), Color.rgb(45, 58, 86));
            final Button exitButton = menuButton(getString(R.string.quick_menu_exit), Color.rgb(86, 42, 52));

            box.addView(resumeButton, menuButtonParams(0, true));
            box.addView(videoButton, menuButtonParams(8, false));
            box.addView(virtualButton, menuButtonParams(8, false));
            box.addView(autoHideButton, menuButtonParams(8, false));
            box.addView(audioButton, menuButtonParams(8, false));
            box.addView(saveStateButton, menuButtonParams(8, false));
            box.addView(loadStateButton, menuButtonParams(8, false));
            box.addView(logsButton, menuButtonParams(8, false));
            box.addView(exitButton, menuButtonParams(12, false));

            final ScrollView quickScroll = new ScrollView(this);
            quickScroll.addView(box);

            final AlertDialog dialog = new AlertDialog.Builder(this)
                    .setTitle(R.string.quick_menu_title)
                    .setView(quickScroll)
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
            audioButton.setOnClickListener(view -> {
                dialog.dismiss();
                showAudioSettingsDialog();
            });
            saveStateButton.setOnClickListener(view -> {
                dialog.dismiss();
                saveStateToSlot();
            });
            loadStateButton.setOnClickListener(view -> {
                dialog.dismiss();
                loadStateFromSlot();
            });
            exitButton.setOnClickListener(view -> {
                dialog.dismiss();
                stopRunSession();
                finish();
            });
            dialog.show();
        } catch (Throwable error) {
            handleCrash("showQuickMenu", error);
        }
    }

    // --- Phase-4 video / quality settings dialog ----------------------------

    private void showVideoSettingsDialog() {
        if (isFinishing() || isDestroyed()) {
            return;
        }
        try {
            final LinearLayout box = new LinearLayout(this);
            box.setOrientation(LinearLayout.VERTICAL);
            box.setPadding(dp(20), dp(8), dp(20), dp(12));

            final Button scaleButton = menuButton(videoScaleLabel(), Color.rgb(45, 58, 86));
            final Button wideButton = menuButton(videoWidescreenLabel(), Color.rgb(45, 58, 86));
            final Button rendererButton = menuButton(videoRendererLabel(), Color.rgb(45, 58, 86));
            final Button skipButton = menuButton(videoFrameSkipLabel(), Color.rgb(45, 58, 86));
            final Button interpButton = menuButton(videoInterpLabel(), Color.rgb(45, 58, 86));
            final Button filterButton = menuButton(videoFilterLabel(), Color.rgb(45, 58, 86));
            // Phase 19: 30 / 60 FPS target cap (real unlock for the upgraded GPU path).
            final Button fpsButton = menuButton(videoFpsLabel(), Color.rgb(45, 58, 86));
            final Button cacheButton = menuButton(blockCacheLabel(), Color.rgb(45, 58, 86));
            // Phase 10: global defaults vs this game's override profile.
            final Button profileButton = menuButton(profileModeLabel(), Color.rgb(45, 58, 86));

            final TextView notice = new TextView(this);
            notice.setText(R.string.video_renderer_notice);
            notice.setTextColor(COLOR_MUTED);
            notice.setTextSize(11);
            notice.setPadding(dp(4), dp(8), dp(4), dp(10));

            final TextView profileNotice = new TextView(this);
            profileNotice.setText(R.string.profile_notice);
            profileNotice.setTextColor(COLOR_MUTED);
            profileNotice.setTextSize(11);
            profileNotice.setPadding(dp(4), dp(0), dp(4), dp(10));

            final Button closeButton = menuButton(getString(R.string.action_close), COLOR_ACCENT);

            box.addView(scaleButton, menuButtonParams(0, true));
            box.addView(wideButton, menuButtonParams(8, false));
            box.addView(rendererButton, menuButtonParams(8, false));
            box.addView(skipButton, menuButtonParams(8, false));
            box.addView(interpButton, menuButtonParams(8, false));
            box.addView(filterButton, menuButtonParams(8, false));
            box.addView(fpsButton, menuButtonParams(8, false));
            box.addView(cacheButton, menuButtonParams(8, false));
            box.addView(profileButton, menuButtonParams(8, false));
            box.addView(notice, new LinearLayout.LayoutParams(
                    LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT));
            box.addView(profileNotice, new LinearLayout.LayoutParams(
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
            fpsButton.setOnClickListener(view -> {
                videoFpsCap = normalizeFpsCap(videoFpsCap) == MAX_FPS_CAP
                        ? DEFAULT_FPS_CAP : MAX_FPS_CAP;
                saveVideoPrefs();
                fpsButton.setText(videoFpsLabel());
            });
            cacheButton.setOnClickListener(view -> {
                // Phase 9: x86 basic-block decode cache ON/OFF (persisted; phase
                // 10 routes the change into the per-game override when active).
                blockCacheEnabled = !blockCacheEnabled;
                if (profileOverrideActive) {
                    writeProfileOverride();
                } else {
                    saveBoolPref(KEY_BLOCK_CACHE, blockCacheEnabled);
                }
                applyBlockCacheToNative();
                cacheButton.setText(blockCacheLabel());
            });
            profileButton.setOnClickListener(view -> {
                // Phase 10: switch between the global defaults and this game's
                // override profile (profile_override_<id>). Turning it OFF
                // removes the override and reloads the global defaults.
                setProfileOverrideActive(!profileOverrideActive);
                profileButton.setText(profileModeLabel());
                scaleButton.setText(videoScaleLabel());
                wideButton.setText(videoWidescreenLabel());
                rendererButton.setText(videoRendererLabel());
                skipButton.setText(videoFrameSkipLabel());
                interpButton.setText(videoInterpLabel());
                filterButton.setText(videoFilterLabel());
                fpsButton.setText(videoFpsLabel());
                cacheButton.setText(blockCacheLabel());
            });
            closeButton.setOnClickListener(view -> dialog.dismiss());
            dialog.show();
        } catch (Throwable error) {
            handleCrash("showVideoSettingsDialog", error);
        }
    }

    // --- Phase 9: device-RAM profile + x86 block cache ----------------------

    // Generalized low-end / mid-range / high-end default profile based only on
    // ActivityManager.MemoryInfo.totalMem (no device model or SoC hardcoding):
    //   <= 4,500 MB -> 0.5x (240p) + Frame skip Auto
    //   <= 7,000 MB -> 1x (480p)  + Frame skip Auto
    //   >  7,000 MB -> 1.5x (720p) + Frame skip OFF
    // Applied at most once: only when SharedPreferences has no stored video
    // scale / frame-skip value yet, so any choice the user makes is respected.
    private void applyDeviceDefaultProfileIfFirstRun(SharedPreferences prefs) {
        try {
            if (prefs.contains(KEY_VIDEO_SCALE) || prefs.contains(KEY_VIDEO_FRAMESKIP)) {
                return;
            }
            final long totalMb = deviceTotalRamMb();
            if (totalMb <= 0L) {
                return;  // unknown RAM: keep the built-in defaults without persisting
            }
            final int scale;
            final int skip;
            if (totalMb <= 4500L) {
                scale = 0;  // 0.5x (240p)
                skip = 1;   // Frame skip: Auto
            } else if (totalMb <= 7000L) {
                scale = 1;  // 1x (480p)
                skip = 1;   // Frame skip: Auto
            } else {
                scale = 2;  // 1.5x (720p)
                skip = 0;   // Frame skip: OFF
            }
            prefs.edit()
                    .putInt(KEY_VIDEO_SCALE, scale)
                    .putInt(KEY_VIDEO_FRAMESKIP, skip)
                    .apply();
        } catch (Throwable error) {
            Log.w(TAG, "device profile detection failed", error);
        }
    }

    private long deviceTotalRamMb() {
        try {
            final ActivityManager activityManager =
                    (ActivityManager) getSystemService(ACTIVITY_SERVICE);
            if (activityManager == null) {
                return -1L;
            }
            final ActivityManager.MemoryInfo info = new ActivityManager.MemoryInfo();
            activityManager.getMemoryInfo(info);
            if (info.totalMem <= 0L) {
                return -1L;
            }
            return info.totalMem / (1024L * 1024L);
        } catch (Throwable error) {
            Log.w(TAG, "totalMem query failed", error);
            return -1L;
        }
    }

    private void applyBlockCacheToNative() {
        try {
            NativeBridge.nativeSetBlockCacheEnabled(blockCacheEnabled);
        } catch (Throwable error) {
            handleCrash("nativeSetBlockCacheEnabled", error);
        }
    }

    private String blockCacheLabel() {
        return getString(R.string.video_blockcache_label,
                getString(blockCacheEnabled ? R.string.video_on : R.string.video_off));
    }

    // --- Phase-8 audio output pipeline and audio settings dialog -----------

    private void showAudioSettingsDialog() {
        if (isFinishing() || isDestroyed()) {
            return;
        }
        try {
            final LinearLayout box = new LinearLayout(this);
            box.setOrientation(LinearLayout.VERTICAL);
            box.setPadding(dp(20), dp(8), dp(20), dp(12));

            final Button muteButton = menuButton(audioMuteLabel(), Color.rgb(45, 58, 86));
            final Button volumeButton = menuButton(audioVolumeLabel(), Color.rgb(45, 58, 86));
            final Button testToneButton = menuButton(getString(R.string.audio_test_tone), Color.rgb(45, 58, 86));
            // Phase 10: global defaults vs this game's override profile.
            final Button profileButton = menuButton(profileModeLabel(), Color.rgb(45, 58, 86));

            final TextView notice = new TextView(this);
            notice.setText(R.string.audio_notice);
            notice.setTextColor(COLOR_MUTED);
            notice.setTextSize(11);
            notice.setPadding(dp(4), dp(8), dp(4), dp(10));

            final TextView profileNotice = new TextView(this);
            profileNotice.setText(R.string.profile_notice);
            profileNotice.setTextColor(COLOR_MUTED);
            profileNotice.setTextSize(11);
            profileNotice.setPadding(dp(4), dp(0), dp(4), dp(10));

            final Button closeButton = menuButton(getString(R.string.action_close), COLOR_ACCENT);

            box.addView(muteButton, menuButtonParams(0, true));
            box.addView(volumeButton, menuButtonParams(8, false));
            box.addView(testToneButton, menuButtonParams(8, false));
            box.addView(profileButton, menuButtonParams(8, false));
            box.addView(notice, new LinearLayout.LayoutParams(
                    LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT));
            box.addView(profileNotice, new LinearLayout.LayoutParams(
                    LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT));
            box.addView(closeButton, menuButtonParams(12, false));

            final ScrollView scroll = new ScrollView(this);
            scroll.addView(box);

            final AlertDialog dialog = new AlertDialog.Builder(this)
                    .setTitle(R.string.audio_dialog_title)
                    .setView(scroll)
                    .create();

            muteButton.setOnClickListener(view -> {
                audioMuted = !audioMuted;
                saveAudioPrefs();
                muteButton.setText(audioMuteLabel());
            });
            volumeButton.setOnClickListener(view -> {
                audioVolumePercent = nextAudioVolumeStep(audioVolumePercent);
                saveAudioPrefs();
                volumeButton.setText(audioVolumeLabel());
            });
            testToneButton.setOnClickListener(view -> {
                // The audio thread notices the request, resets the phase and
                // synthesises 440 Hz for AUDIO_TEST_TONE_MS through the same
                // AudioTrack (works in demo mode without a guest session).
                testToneRequests.incrementAndGet();
            });
            profileButton.setOnClickListener(view -> {
                setProfileOverrideActive(!profileOverrideActive);
                profileButton.setText(profileModeLabel());
                muteButton.setText(audioMuteLabel());
                volumeButton.setText(audioVolumeLabel());
            });
            closeButton.setOnClickListener(view -> dialog.dismiss());
            dialog.show();
        } catch (Throwable error) {
            handleCrash("showAudioSettingsDialog", error);
        }
    }

    private static int nextAudioVolumeStep(int current) {
        for (int step : AUDIO_VOLUME_STEPS) {
            if (step > current) {
                return step;
            }
        }
        return AUDIO_VOLUME_STEPS[0];
    }

    private String audioMuteLabel() {
        return getString(R.string.audio_mute_label,
                getString(audioMuted ? R.string.audio_on : R.string.audio_off));
    }

    private String audioVolumeLabel() {
        return getString(R.string.audio_volume_label, clampInt(audioVolumePercent, 0, 100));
    }

    private void saveAudioPrefs() {
        if (profileOverrideActive) {
            // Phase 10: the game override profile stores audio + video + cache.
            writeProfileOverride();
        } else {
            getSharedPreferences(PREFS_NAME, MODE_PRIVATE).edit()
                    .putBoolean(KEY_AUDIO_MUTED, audioMuted)
                    .putInt(KEY_AUDIO_VOLUME, clampInt(audioVolumePercent, 0, 100))
                    .apply();
        }
        applyAudioSettingsToNative();
    }

    private void applyAudioSettingsToNative() {
        try {
            NativeBridge.nativeSetAudioSettings(audioMuted, clampInt(audioVolumePercent, 0, 100));
        } catch (Throwable error) {
            handleCrash("nativeSetAudioSettings", error);
        }
    }

    // Starts the cairn-audio thread and its streaming AudioTrack (48 kHz,
    // stereo, signed 16-bit). Buffer size is 2x the device minimum (at least
    // two 1024-frame chunks) so low-end phones do not underrun easily.
    private void startAudioThread() {
        if (audioRunning || audioThread != null) {
            return;
        }
        try {
            final int minBuffer = AudioTrack.getMinBufferSize(AUDIO_SAMPLE_RATE,
                    AudioFormat.CHANNEL_OUT_STEREO, AudioFormat.ENCODING_PCM_16BIT);
            if (minBuffer <= 0) {
                Log.w(TAG, "AudioTrack.getMinBufferSize returned " + minBuffer);
                return;
            }
            final int bufferBytes = Math.max(minBuffer * 2, AUDIO_CHUNK_FRAMES * 4 * 2);
            final AudioTrack track = new AudioTrack.Builder()
                    .setAudioAttributes(new AudioAttributes.Builder()
                            .setUsage(AudioAttributes.USAGE_GAME)
                            .setContentType(AudioAttributes.CONTENT_TYPE_MUSIC)
                            .build())
                    .setAudioFormat(new AudioFormat.Builder()
                            .setSampleRate(AUDIO_SAMPLE_RATE)
                            .setChannelMask(AudioFormat.CHANNEL_OUT_STEREO)
                            .setEncoding(AudioFormat.ENCODING_PCM_16BIT)
                            .build())
                    .setBufferSizeInBytes(bufferBytes)
                    .setTransferMode(AudioTrack.MODE_STREAM)
                    .build();
            if (track.getState() != AudioTrack.STATE_INITIALIZED) {
                Log.w(TAG, "AudioTrack not initialized (state=" + track.getState() + ")");
                releaseAudioTrack(track);
                return;
            }
            try {
                track.play();
            } catch (Throwable error) {
                Log.w(TAG, "AudioTrack.play failed", error);
                releaseAudioTrack(track);
                return;
            }
            audioTrack = track;
            audioRunning = true;
            audioThread = new Thread(() -> audioLoop(track), "cairn-audio");
            audioThread.setDaemon(true);
            audioThread.start();
        } catch (Throwable error) {
            Log.w(TAG, "startAudioThread failed", error);
            audioRunning = false;
            stopAudioThread();
        }
    }

    private void stopAudioThread() {
        audioRunning = false;
        final Thread thread = audioThread;
        audioThread = null;
        if (thread != null && thread != Thread.currentThread()) {
            try {
                thread.join(500L);
            } catch (InterruptedException e) {
                Thread.currentThread().interrupt();
            }
        }
        final AudioTrack track = audioTrack;
        audioTrack = null;
        if (track != null) {
            releaseAudioTrack(track);
        }
    }

    private static void releaseAudioTrack(AudioTrack track) {
        if (track == null) {
            return;
        }
        try {
            if (track.getPlayState() == AudioTrack.PLAYSTATE_PLAYING) {
                track.pause();
            }
        } catch (Throwable ignored) {
        }
        try {
            track.flush();
        } catch (Throwable ignored) {
        }
        try {
            track.stop();
        } catch (Throwable ignored) {
        }
        try {
            track.release();
        } catch (Throwable ignored) {
        }
    }

    // Lightweight audio thread: reads native ring-buffer audio into one reused
    // short[] (1024 frames = 21.3 ms) and streams it to AudioTrack. When no
    // frames are available it sleeps briefly instead of busy-spinning. The
    // test tone is synthesised on this thread (bypasses the native ring) and
    // respects the current mute/volume settings.
    private void audioLoop(AudioTrack track) {
        final short[] chunk = new short[AUDIO_CHUNK_FRAMES * 2];
        try {
            while (audioRunning) {
                final int requests = testToneRequests.get();
                if (requests != testToneSeenRequests) {
                    testToneSeenRequests = requests;
                    testTonePhase = 0.0;
                    testToneFramesRemaining = AUDIO_SAMPLE_RATE * AUDIO_TEST_TONE_MS / 1000;
                }
                if (testToneFramesRemaining > 0) {
                    final int count = Math.min(AUDIO_CHUNK_FRAMES, testToneFramesRemaining);
                    synthTestTone(chunk, count);
                    testToneFramesRemaining -= count;
                    applyTestToneGain(chunk, count);
                    if (track.write(chunk, 0, count * 2) < 0) {
                        break;
                    }
                    continue;
                }
                final int real = NativeBridge.nativeReadAudio(chunk, AUDIO_CHUNK_FRAMES);
                if (real > 0) {
                    if (track.write(chunk, 0, AUDIO_CHUNK_FRAMES * 2) < 0) {
                        break;
                    }
                } else {
                    try {
                        Thread.sleep(4L);
                    } catch (InterruptedException e) {
                        if (!audioRunning) {
                            break;
                        }
                    }
                }
            }
        } catch (Throwable error) {
            if (audioRunning) {
                Log.w(TAG, "audioLoop stopped", error);
            }
        }
    }

    private void synthTestTone(short[] out, int frames) {
        final double step = 2.0 * Math.PI * AUDIO_TEST_TONE_FREQ / AUDIO_SAMPLE_RATE;
        for (int i = 0; i < frames; ++i) {
            final short value = (short) Math.round(Math.sin(testTonePhase) * 0.35 * 32767.0);
            testTonePhase += step;
            if (testTonePhase > 2.0 * Math.PI) {
                testTonePhase -= 2.0 * Math.PI;
            }
            out[i * 2] = value;
            out[i * 2 + 1] = value;
        }
    }

    private void applyTestToneGain(short[] chunk, int frames) {
        if (audioMuted || audioVolumePercent <= 0) {
            for (int i = 0; i < frames * 2; ++i) {
                chunk[i] = 0;
            }
        } else if (audioVolumePercent < 100) {
            final float gain = audioVolumePercent / 100f;
            for (int i = 0; i < frames * 2; ++i) {
                chunk[i] = (short) Math.max(Short.MIN_VALUE,
                        Math.min(Short.MAX_VALUE, Math.round(chunk[i] * gain)));
            }
        }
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

    // --- Phase 7: graphics API capability detection ------------------------
    // The renderer entry shows what this device actually supports:
    // OpenGL ES 3.0+ / 2.0 via ActivityManager.getDeviceConfigurationInfo()
    // (reqGlEsVersion >= 0x00030000 / 0x00020000) and Vulkan via
    // PackageManager.FEATURE_VULKAN_HARDWARE_LEVEL. The choice stays a
    // preference: the phase-7 NV2A PGRAPH software rasteriser presents through
    // the 32-bit software framebuffer and issues no hardware draw calls yet.
    private int deviceGlEsVersion() {
        try {
            final ActivityManager activityManager =
                    (ActivityManager) getSystemService(ACTIVITY_SERVICE);
            if (activityManager != null) {
                final ConfigurationInfo info = activityManager.getDeviceConfigurationInfo();
                if (info != null) {
                    return info.reqGlEsVersion;
                }
            }
        } catch (Throwable error) {
            Log.w(TAG, "GLES capability query failed", error);
        }
        return 0;
    }

    private boolean isGles3Supported() {
        return deviceGlEsVersion() >= 0x00030000;
    }

    private boolean isGles2Supported() {
        return deviceGlEsVersion() >= 0x00020000;
    }

    private boolean isVulkanSupported() {
        try {
            return getPackageManager().hasSystemFeature(
                    PackageManager.FEATURE_VULKAN_HARDWARE_LEVEL);
        } catch (Throwable error) {
            return false;
        }
    }

    private String videoRendererLabel() {
        final int labelRes;
        final boolean supported;
        if (videoRenderer == 1) {
            labelRes = R.string.video_renderer_vulkan;
            supported = isVulkanSupported();
        } else if (videoRenderer == 2) {
            labelRes = R.string.video_renderer_gles2;
            supported = isGles2Supported();
        } else {
            labelRes = R.string.video_renderer_gles3;
            supported = isGles3Supported();
        }
        final String status = getString(supported ? R.string.video_renderer_supported
                : R.string.video_renderer_unsupported);
        return getString(R.string.video_renderer_label,
                getString(labelRes) + " (" + status + ")");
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

    private String videoFpsLabel() {
        return getString(R.string.video_fps_label,
                getString(normalizeFpsCap(videoFpsCap) == MAX_FPS_CAP
                        ? R.string.video_fps_60 : R.string.video_fps_30));
    }

    private void saveVideoPrefs() {
        if (profileOverrideActive) {
            writeProfileOverride();
        } else {
            getSharedPreferences(PREFS_NAME, MODE_PRIVATE).edit()
                    .putInt(KEY_VIDEO_SCALE, clampInt(videoScale, 0, 3))
                    .putInt(KEY_VIDEO_RENDERER, clampInt(videoRenderer, 0, 2))
                    .putInt(KEY_VIDEO_FRAMESKIP, clampInt(videoFrameSkip, 0, 3))
                    .putBoolean(KEY_VIDEO_INTERP, videoFrameInterp)
                    .putInt(KEY_VIDEO_FILTER, clampInt(videoFilter, 0, 2))
                    .putBoolean(KEY_VIDEO_WIDESCREEN, videoWidescreen)
                    .putInt(KEY_VIDEO_FPS_CAP, normalizeFpsCap(videoFpsCap))
                    .apply();
        }
        applyVideoSettingsToNative();
    }

    private void applyVideoSettingsToNative() {
        try {
            NativeBridge.nativeApplyVideoSettings(
                    clampInt(videoScale, 0, 3), clampInt(videoRenderer, 0, 2),
                    clampInt(videoFrameSkip, 0, 3), videoFrameInterp,
                    clampInt(videoFilter, 0, 2), videoWidescreen);
        } catch (Throwable error) {
            handleCrash("nativeApplyVideoSettings", error);
        }
    }

    // --- Phase-10 per-game profile, persistent saves and save states -------

    // Profile key: the inspected 8-hex Title ID when available, otherwise a
    // sanitized file name (uppercase A-Z 0-9 _ -, no extension, max 32 chars).
    private static String buildProfileId(String titleId, String name) {
        if (titleId != null) {
            final String trimmed = titleId.trim().toUpperCase(Locale.US);
            if (trimmed.matches("[0-9A-F]{8}")) {
                return trimmed;
            }
        }
        String base = name == null ? "" : name;
        final int slash = Math.max(base.lastIndexOf('/'), base.lastIndexOf('\\'));
        if (slash >= 0) {
            base = base.substring(slash + 1);
        }
        final int dot = base.lastIndexOf('.');
        if (dot > 0) {
            base = base.substring(0, dot);
        }
        final StringBuilder out = new StringBuilder();
        for (int i = 0; i < base.length() && out.length() < 32; ++i) {
            char c = base.charAt(i);
            if (c >= 'a' && c <= 'z') {
                c = (char) (c - 'a' + 'A');
            }
            final boolean ok = (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z')
                    || c == '_' || c == '-';
            out.append(ok ? c : '_');
        }
        if (out.length() == 0) {
            out.append("GAME");
        }
        return out.toString();
    }

    // profile_override_<id> value: "v1|scale=..|renderer=..|skip=..|interp=0/1|
    // filter=..|wide=0/1|cache=0/1|muted=0/1|volume=..|fps=30/60" (one
    // SharedPreferences String per game; fps is Phase 19).
    private String encodeProfileOverride() {
        return PROFILE_OVERRIDE_VERSION
                + "|scale=" + clampInt(videoScale, 0, 3)
                + "|renderer=" + clampInt(videoRenderer, 0, 2)
                + "|skip=" + clampInt(videoFrameSkip, 0, 3)
                + "|interp=" + (videoFrameInterp ? 1 : 0)
                + "|filter=" + clampInt(videoFilter, 0, 2)
                + "|wide=" + (videoWidescreen ? 1 : 0)
                + "|cache=" + (blockCacheEnabled ? 1 : 0)
                + "|muted=" + (audioMuted ? 1 : 0)
                + "|volume=" + clampInt(audioVolumePercent, 0, 100)
                + "|fps=" + normalizeFpsCap(videoFpsCap);
    }

    private void applyProfileOverrideIfPresent(SharedPreferences prefs) {
        if (profileOverrideKey == null || profileOverrideKey.isEmpty()) {
            return;
        }
        final String raw = prefs.getString(profileOverrideKey, null);
        if (raw == null || raw.isEmpty()) {
            return;
        }
        int scale = videoScale;
        int renderer = videoRenderer;
        int skip = videoFrameSkip;
        int filter = videoFilter;
        int volume = audioVolumePercent;
        boolean interp = videoFrameInterp;
        boolean wide = videoWidescreen;
        boolean cache = blockCacheEnabled;
        boolean muted = audioMuted;
        int fps = videoFpsCap;
        for (String part : raw.split("\\|")) {
            final int eq = part.indexOf('=');
            if (eq <= 0) {
                continue;
            }
            final String key = part.substring(0, eq);
            final String value = part.substring(eq + 1);
            try {
                switch (key) {
                    case "scale": scale = Integer.parseInt(value); break;
                    case "renderer": renderer = Integer.parseInt(value); break;
                    case "skip": skip = Integer.parseInt(value); break;
                    case "interp": interp = "1".equals(value) || "true".equals(value); break;
                    case "filter": filter = Integer.parseInt(value); break;
                    case "wide": wide = "1".equals(value) || "true".equals(value); break;
                    case "cache": cache = "1".equals(value) || "true".equals(value); break;
                    case "muted": muted = "1".equals(value) || "true".equals(value); break;
                    case "volume": volume = Integer.parseInt(value); break;
                    case "fps": fps = Integer.parseInt(value); break;
                    default: break;
                }
            } catch (NumberFormatException ignored) {
                // Keep the previous value for a malformed field.
            }
        }
        videoScale = clampInt(scale, 0, 3);
        videoRenderer = clampInt(renderer, 0, 2);
        videoFrameSkip = clampInt(skip, 0, 3);
        videoFrameInterp = interp;
        videoFilter = clampInt(filter, 0, 2);
        videoWidescreen = wide;
        blockCacheEnabled = cache;
        audioMuted = muted;
        audioVolumePercent = clampInt(volume, 0, 100);
        videoFpsCap = normalizeFpsCap(fps);
        profileOverrideActive = true;
    }

    private void writeProfileOverride() {
        if (profileOverrideKey == null || profileOverrideKey.isEmpty()) {
            return;
        }
        getSharedPreferences(PREFS_NAME, MODE_PRIVATE).edit()
                .putString(profileOverrideKey, encodeProfileOverride())
                .apply();
    }

    // ON: persists the current video + audio + block-cache state as this
    // game's profile. OFF: removes profile_override_<id> and reloads the
    // global defaults (applied to native immediately).
    private void setProfileOverrideActive(boolean on) {
        profileOverrideActive = on;
        final SharedPreferences prefs = getSharedPreferences(PREFS_NAME, MODE_PRIVATE);
        if (on) {
            writeProfileOverride();
            return;
        }
        if (profileOverrideKey != null && !profileOverrideKey.isEmpty()) {
            prefs.edit().remove(profileOverrideKey).apply();
        }
        videoScale = clampInt(prefs.getInt(KEY_VIDEO_SCALE, 1), 0, 3);
        videoRenderer = clampInt(prefs.getInt(KEY_VIDEO_RENDERER, 0), 0, 2);
        videoFrameSkip = clampInt(prefs.getInt(KEY_VIDEO_FRAMESKIP, 0), 0, 3);
        videoFrameInterp = prefs.getBoolean(KEY_VIDEO_INTERP, false);
        videoFilter = clampInt(prefs.getInt(KEY_VIDEO_FILTER, 0), 0, 2);
        videoWidescreen = prefs.getBoolean(KEY_VIDEO_WIDESCREEN, false);
        videoFpsCap = normalizeFpsCap(prefs.getInt(KEY_VIDEO_FPS_CAP, DEFAULT_FPS_CAP));
        audioMuted = prefs.getBoolean(KEY_AUDIO_MUTED, false);
        audioVolumePercent = clampInt(prefs.getInt(KEY_AUDIO_VOLUME, 100), 0, 100);
        blockCacheEnabled = prefs.getBoolean(KEY_BLOCK_CACHE, true);
        applyVideoSettingsToNative();
        applyAudioSettingsToNative();
        applyBlockCacheToNative();
    }

    private String profileModeLabel() {
        return getString(R.string.profile_mode_label,
                getString(profileOverrideActive ? R.string.video_on : R.string.video_off));
    }

    // One save-state slot per game: getFilesDir()/states/<id>.crns (BMP symbols
    // only in the labels: ▼ save, ▲ load).
    private File stateFile() {
        final String safeId = (profileId == null || profileId.isEmpty()) ? "GAME" : profileId;
        return new File(new File(getFilesDir(), SAVE_STATE_DIR), safeId + SAVE_STATE_EXT);
    }

    private void saveStateToSlot() {
        final File file = stateFile();
        try {
            final File dir = file.getParentFile();
            if (dir != null && !dir.exists()) {
                dir.mkdirs();
            }
            final boolean ok = NativeBridge.nativeSaveState(file.getAbsolutePath());
            Toast.makeText(this,
                    getString(ok ? R.string.state_saved : R.string.state_save_failed, file.getName()),
                    Toast.LENGTH_SHORT).show();
        } catch (Throwable error) {
            handleCrash("nativeSaveState", error);
        }
    }

    private void loadStateFromSlot() {
        final File file = stateFile();
        try {
            final boolean ok = NativeBridge.nativeLoadState(file.getAbsolutePath());
            Toast.makeText(this,
                    getString(ok ? R.string.state_loaded : R.string.state_load_failed, file.getName()),
                    Toast.LENGTH_SHORT).show();
            if (ok) {
                // nativeLoadState re-armed the native session; make sure the
                // step thread is running again (it exits when a session halts).
                final Thread previous = runThread;
                if (previous != null && previous != Thread.currentThread()) {
                    try {
                        previous.join(500L);
                    } catch (InterruptedException e) {
                        Thread.currentThread().interrupt();
                    }
                }
                startSteppingThreadIfNeeded();
            }
        } catch (Throwable error) {
            handleCrash("nativeLoadState", error);
        }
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
        try {
            String sessionLog = null;
            try {
                sessionLog = NativeBridge.nativeGetSessionLog();
            } catch (Throwable error) {
                sessionLog = describeThrowable(error);
            }
            final StringBuilder builder = new StringBuilder();
            if (demoMode) {
                builder.append(getString(R.string.session_console_header, displayName));
                builder.append("\n");
                if (sessionLog != null && !sessionLog.isEmpty()) {
                    builder.append(sessionLog);
                } else {
                    builder.append(getString(R.string.run_no_logs));
                }
            } else if (runStarted) {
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
        } catch (Throwable error) {
            handleCrash("showRunLogDialog", error);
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
        try {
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
        } catch (Throwable error) {
            handleCrash("dispatchKeyEvent", error);
            return false;
        }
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
        try {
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
        } catch (Throwable error) {
            handleCrash("dispatchGenericMotionEvent", error);
            return false;
        }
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
        try {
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
        } catch (Throwable error) {
            Log.w(TAG, "refreshGamepadDevices failed", error);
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
        try {
            if (virtualPad != null) {
                virtualPad.releaseAll();
            }
        } catch (Throwable error) {
            Log.w(TAG, "virtualPad.releaseAll failed", error);
        }
        virtualButtons = 0;
        virtualLt = 0;
        virtualRt = 0;
        virtualLx = 0;
        virtualLy = 0;
        virtualRx = 0;
        virtualRy = 0;
        resetPhysicalState();
        try {
            NativeBridge.nativeResetInput();
        } catch (Throwable error) {
            Log.w(TAG, "nativeResetInput failed", error);
        }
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
        try {
            NativeBridge.nativeSetGamepadState(buttons, lt, rt, lx, ly, rx, ry);
        } catch (Throwable error) {
            handleCrash("nativeSetGamepadState", error);
        }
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
