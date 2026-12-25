package org.cairn.xbox;

import android.content.Context;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.graphics.RectF;
import android.graphics.Typeface;
import android.util.SparseIntArray;
import android.view.HapticFeedbackConstants;
import android.view.MotionEvent;
import android.view.View;

/**
 * PPSSPP-style translucent virtual Xbox controller. Tracks each touch pointer
 * ID independently so the D-Pad, left analog stick, triggers, and face buttons
 * can be held at the same time. Every change is reported through
 * {@link OnStateChangedListener} using the same normalized state layout as
 * physical USB/Bluetooth pads.
 *
 * Phase-5 wide-phone layout (20:9 like 2340x1080 and 16:9 like 1280x720):
 * every control lives in the left/right/top/bottom margins so the central 4:3
 * picture key zone (x 22%..78%, y 12%..82%) stays clear, and no two hit
 * areas overlap. All control sizes scale with screen height; horizontal
 * anchors hug the left and right edges.
 */
public final class VirtualControllerView extends View {

    // Digital button bits (must match include/cairn/input.hpp).
    public static final int BTN_UP = 1 << 0;
    public static final int BTN_DOWN = 1 << 1;
    public static final int BTN_LEFT = 1 << 2;
    public static final int BTN_RIGHT = 1 << 3;
    public static final int BTN_A = 1 << 4;
    public static final int BTN_B = 1 << 5;
    public static final int BTN_X = 1 << 6;
    public static final int BTN_Y = 1 << 7;
    public static final int BTN_START = 1 << 8;
    public static final int BTN_BACK = 1 << 9;
    public static final int BTN_BLACK = 1 << 10;
    public static final int BTN_WHITE = 1 << 11;
    public static final int BTN_LSTICK = 1 << 12;
    public static final int BTN_RSTICK = 1 << 13;
    public static final int BTN_ALL = 0x3FFF;

    public interface OnStateChangedListener {
        void onGamepadStateChanged(int buttons, int lt, int rt, int lx, int ly, int rx, int ry);
    }

    /** Crash safety net: reports unexpected errors instead of killing the app. */
    public interface OnErrorListener {
        void onControllerError(String where, Throwable error);
    }

    private static final int CONTROL_NONE = 0;
    private static final int CONTROL_DPAD = 1;
    private static final int CONTROL_LSTICK = 2;
    private static final int CONTROL_LT = 3;
    private static final int CONTROL_RT = 4;
    private static final int CONTROL_A = 5;
    private static final int CONTROL_B = 6;
    private static final int CONTROL_X = 7;
    private static final int CONTROL_Y = 8;
    private static final int CONTROL_BLACK = 9;
    private static final int CONTROL_WHITE = 10;
    private static final int CONTROL_START = 11;
    private static final int CONTROL_BACK = 12;

    private static final int COLOR_DPAD_IDLE = Color.argb(170, 38, 50, 74);
    private static final int COLOR_DPAD_PRESSED = Color.argb(235, 61, 220, 151);
    private static final int COLOR_BORDER = Color.argb(200, 120, 140, 180);
    private static final int COLOR_BORDER_ACTIVE = Color.argb(240, 245, 247, 255);
    private static final int COLOR_TRIGGER_IDLE = Color.argb(165, 38, 50, 74);
    private static final int COLOR_TRIGGER_ACTIVE = Color.argb(220, 112, 96, 255);
    private static final int COLOR_STICK_BASE = Color.argb(130, 14, 21, 34);
    private static final int COLOR_STICK_THUMB = Color.argb(215, 167, 178, 198);
    private static final int COLOR_STICK_THUMB_ACTIVE = Color.argb(235, 61, 220, 151);
    private static final int COLOR_TEXT = Color.argb(240, 245, 247, 255);
    private static final int COLOR_TEXT_DARK = Color.argb(255, 11, 15, 26);
    private static final int COLOR_FACE_A = Color.argb(225, 61, 220, 151);
    private static final int COLOR_FACE_B = Color.argb(225, 255, 90, 90);
    private static final int COLOR_FACE_X = Color.argb(225, 74, 155, 255);
    private static final int COLOR_FACE_Y = Color.argb(225, 255, 212, 59);
    private static final int COLOR_BLACK_BUTTON = Color.argb(210, 74, 81, 100);
    private static final int COLOR_WHITE_BUTTON = Color.argb(215, 220, 226, 240);

    // Hit-test reach expressed as a multiple of the drawn control size. Kept
    // identical to tools/verify_ui_layout.py so the overlap validation matches
    // what onTouchEvent actually accepts.
    private static final float DPAD_HIT_SCALE = 1.8f;
    private static final float STICK_HIT_SCALE = 1.3f;
    private static final float FACE_HIT_SCALE = 1.25f;

    private final SparseIntArray pointerControls = new SparseIntArray(8);

    private final Paint fillPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint strokePaint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint textPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint smallTextPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final RectF tempRect = new RectF();

    private final RectF ltRect = new RectF();
    private final RectF rtRect = new RectF();
    private final RectF backRect = new RectF();
    private final RectF startRect = new RectF();
    private final RectF blackRect = new RectF();
    private final RectF whiteRect = new RectF();

    private float dpadCx;
    private float dpadCy;
    private float dpadCell;
    private float stickCx;
    private float stickCy;
    private float stickRadius;
    private float faceCx;
    private float faceCy;
    private float faceOffset;
    private float faceRadius;
    private float strokeWidth;

    private int currentButtons = 0;
    private int currentLt = 0;
    private int currentRt = 0;
    private int currentLx = 0;
    private int currentLy = 0;
    private int dpadButtons = 0;
    private boolean stickActive = false;
    private float stickNormX = 0f;
    private float stickNormY = 0f;

    private OnStateChangedListener stateListener;
    private OnErrorListener errorListener;

    public VirtualControllerView(Context context) {
        super(context);
        try {
            init();
        } catch (Throwable error) {
            reportError("controller.init", error);
        }
    }

    private void init() {
        setFocusable(false);
        setClickable(false);
        fillPaint.setStyle(Paint.Style.FILL);
        strokePaint.setStyle(Paint.Style.STROKE);
        textPaint.setTextAlign(Paint.Align.CENTER);
        textPaint.setTypeface(Typeface.DEFAULT_BOLD);
        smallTextPaint.setTextAlign(Paint.Align.CENTER);
        smallTextPaint.setTypeface(Typeface.DEFAULT_BOLD);
    }

    public void setOnStateChangedListener(OnStateChangedListener listener) {
        stateListener = listener;
    }

    public void setOnErrorListener(OnErrorListener listener) {
        errorListener = listener;
    }

    private void reportError(String where, Throwable error) {
        final OnErrorListener listener = errorListener;
        if (listener != null) {
            try {
                listener.onControllerError(where, error);
            } catch (Throwable ignored) {
                // The listener itself failed; nothing else is safe to do here.
            }
        }
    }

    @Override
    protected void onSizeChanged(int w, int h, int oldw, int oldh) {
        super.onSizeChanged(w, h, oldw, oldh);
        try {
            layoutControls(w, h);
        } catch (Throwable error) {
            reportError("controller.onSizeChanged", error);
        }
    }

    private void layoutControls(int w, int h) {
        if (w <= 0 || h <= 0) {
            return;
        }
        final float width = w;
        final float height = h;
        // Horizontal edge anchors; sizes are height-relative so the pad looks
        // the same on 16:9 and 20:9 screens.
        final float left = height * 0.025f;
        final float right = width - height * 0.025f;

        // LEFT/RIGHT MID-UPPER: LT / RT (y 0.345..0.430), safely below the
        // compact top-left HUD and the top-centre CAIRNX logo.
        final float triggerWidth = height * 0.30f;
        final float triggerHeight = height * 0.085f;
        final float triggerTop = height * 0.345f;
        ltRect.set(left, triggerTop, left + triggerWidth, triggerTop + triggerHeight);
        rtRect.set(right - triggerWidth, triggerTop, right, triggerTop + triggerHeight);

        // LEFT COLUMN: L-Stick (y 0.565) stacked above the D-Pad (y 0.795) in
        // the left margin; their hit circles keep a clear gap.
        stickRadius = height * 0.080f;
        stickCx = left + height * 0.098f;
        stickCy = height * 0.565f;

        dpadCell = height * 0.064f;
        dpadCx = left + height * 0.098f;
        dpadCy = height * 0.795f;

        // RIGHT BOTTOM: A/B/X/Y diamond anchored to the right edge
        // (hit circles: x 0.829..0.988 on 20:9, 0.792..0.986 on 16:9 — outside x 78%).
        faceRadius = height * 0.050f;
        faceOffset = height * 0.110f;
        faceCx = right - height * 0.1725f;
        faceCy = height * 0.760f;

        // RIGHT MID: BLACK / WHITE chips right-aligned under RT and above the
        // Y button hit circle (y 0.442..0.504 and 0.512..0.574, x > 0.80).
        final float chipWidth = height * 0.20f;
        final float chipHeight = height * 0.062f;
        final float chipLeft = right - chipWidth;
        final float blackTop = height * 0.442f;
        blackRect.set(chipLeft, blackTop, right, blackTop + chipHeight);
        final float whiteTop = height * 0.512f;
        whiteRect.set(chipLeft, whiteTop, right, whiteTop + chipHeight);

        // BOTTOM CENTRE: compact BACK / START capsules (y 0.900..0.962), well
        // below the EIP/EAX lines and clear of the 4:3 key zone (y <= 82%).
        final float menuWidth = height * 0.16f;
        final float menuHeight = height * 0.062f;
        final float menuTop = height * 0.900f;
        final float gap = height * 0.020f;
        backRect.set(width * 0.5f - gap * 0.5f - menuWidth, menuTop,
                width * 0.5f - gap * 0.5f, menuTop + menuHeight);
        startRect.set(width * 0.5f + gap * 0.5f, menuTop,
                width * 0.5f + gap * 0.5f + menuWidth, menuTop + menuHeight);

        strokeWidth = Math.max(2f, height * 0.004f);
        strokePaint.setStrokeWidth(strokeWidth);
        textPaint.setTextSize(height * 0.036f);
        smallTextPaint.setTextSize(height * 0.023f);
    }

    public void releaseAll() {
        try {
            if (pointerControls.size() == 0 && currentButtons == 0 && currentLt == 0
                    && currentRt == 0 && currentLx == 0 && currentLy == 0) {
                return;
            }
            pointerControls.clear();
            dpadButtons = 0;
            stickActive = false;
            stickNormX = 0f;
            stickNormY = 0f;
            applyState(0, 0, 0, 0, 0);
            invalidate();
        } catch (Throwable error) {
            reportError("controller.releaseAll", error);
        }
    }

    @Override
    public boolean onTouchEvent(MotionEvent event) {
        try {
            if (event == null) {
                return false;
            }
            final int action = event.getActionMasked();
            switch (action) {
                case MotionEvent.ACTION_DOWN:
                case MotionEvent.ACTION_POINTER_DOWN: {
                    final int index = event.getActionIndex();
                    if (index < 0 || index >= event.getPointerCount()) {
                        return true;
                    }
                    final int id = event.getPointerId(index);
                    final int control = hitTest(event.getX(index), event.getY(index));
                    if (control != CONTROL_NONE) {
                        pointerControls.put(id, control);
                        performHapticFeedback(HapticFeedbackConstants.VIRTUAL_KEY);
                    }
                    updateFromPointers(event);
                    return true;
                }
                case MotionEvent.ACTION_MOVE:
                    updateFromPointers(event);
                    return true;
                case MotionEvent.ACTION_UP:
                case MotionEvent.ACTION_POINTER_UP: {
                    final int index = event.getActionIndex();
                    if (index >= 0 && index < event.getPointerCount()) {
                        pointerControls.delete(event.getPointerId(index));
                    }
                    updateFromPointers(event);
                    return true;
                }
                case MotionEvent.ACTION_CANCEL:
                    releaseAll();
                    return true;
                default:
                    return super.onTouchEvent(event);
            }
        } catch (Throwable error) {
            reportError("controller.onTouchEvent", error);
            try {
                releaseAll();
            } catch (Throwable ignored) {
                // Keep the touch dispatcher alive even if cleanup fails.
            }
            return true;
        }
    }

    private int hitTest(float x, float y) {
        if (dpadCell <= 0f) {
            return CONTROL_NONE;
        }
        if (ltRect.contains(x, y)) {
            return CONTROL_LT;
        }
        if (rtRect.contains(x, y)) {
            return CONTROL_RT;
        }
        if (backRect.contains(x, y)) {
            return CONTROL_BACK;
        }
        if (startRect.contains(x, y)) {
            return CONTROL_START;
        }
        if (blackRect.contains(x, y)) {
            return CONTROL_BLACK;
        }
        if (whiteRect.contains(x, y)) {
            return CONTROL_WHITE;
        }
        final float dpadDx = x - dpadCx;
        final float dpadDy = y - dpadCy;
        final float dpadReach = dpadCell * DPAD_HIT_SCALE;
        if (dpadDx * dpadDx + dpadDy * dpadDy <= dpadReach * dpadReach) {
            return CONTROL_DPAD;
        }
        final float stickDx = x - stickCx;
        final float stickDy = y - stickCy;
        final float stickReach = stickRadius * STICK_HIT_SCALE;
        if (stickDx * stickDx + stickDy * stickDy <= stickReach * stickReach) {
            return CONTROL_LSTICK;
        }
        final float hitRadius = faceRadius * FACE_HIT_SCALE;
        if (isNear(x, y, faceCx, faceCy - faceOffset, hitRadius)) {
            return CONTROL_Y;
        }
        if (isNear(x, y, faceCx - faceOffset, faceCy, hitRadius)) {
            return CONTROL_X;
        }
        if (isNear(x, y, faceCx + faceOffset, faceCy, hitRadius)) {
            return CONTROL_B;
        }
        if (isNear(x, y, faceCx, faceCy + faceOffset, hitRadius)) {
            return CONTROL_A;
        }
        return CONTROL_NONE;
    }

    private static boolean isNear(float x, float y, float cx, float cy, float radius) {
        final float dx = x - cx;
        final float dy = y - cy;
        return dx * dx + dy * dy <= radius * radius;
    }

    private void updateFromPointers(MotionEvent event) {
        int buttons = 0;
        int lt = 0;
        int rt = 0;
        int dpad = 0;
        boolean hasStick = false;
        float normX = 0f;
        float normY = 0f;

        for (int i = 0; i < pointerControls.size(); i++) {
            final int pointerId = pointerControls.keyAt(i);
            final int control = pointerControls.valueAt(i);
            final int pointerIndex = event.findPointerIndex(pointerId);
            if (pointerIndex < 0 || pointerIndex >= event.getPointerCount()) {
                continue;
            }
            final float x = event.getX(pointerIndex);
            final float y = event.getY(pointerIndex);
            switch (control) {
                case CONTROL_DPAD:
                    dpad |= dpadBitsFor(x, y);
                    break;
                case CONTROL_LSTICK: {
                    hasStick = true;
                    final float dx = x - stickCx;
                    final float dy = y - stickCy;
                    final float distance = (float) Math.hypot(dx, dy);
                    float nx = 0f;
                    float ny = 0f;
                    if (distance > 0.001f) {
                        final float clamped = Math.min(distance, stickRadius) / stickRadius;
                        nx = (dx / distance) * clamped;
                        ny = -(dy / distance) * clamped;
                    }
                    final float magnitude = (float) Math.hypot(nx, ny);
                    if (magnitude < 0.09f) {
                        normX = 0f;
                        normY = 0f;
                    } else {
                        final float rescaled = (magnitude - 0.09f) / 0.91f;
                        normX = (nx / magnitude) * rescaled;
                        normY = (ny / magnitude) * rescaled;
                    }
                    break;
                }
                case CONTROL_LT:
                    lt = 255;
                    break;
                case CONTROL_RT:
                    rt = 255;
                    break;
                default:
                    buttons |= controlToMask(control);
                    break;
            }
        }

        dpadButtons = dpad;
        stickActive = hasStick;
        stickNormX = normX;
        stickNormY = normY;

        final int mergedButtons = (buttons | dpad) & BTN_ALL;
        final int lx = Math.round(normX * 32767f);
        final int ly = Math.round(normY * 32767f);
        applyState(mergedButtons, lt, rt, lx, ly);
    }

    private int dpadBitsFor(float x, float y) {
        if (dpadCell <= 0f) {
            return 0;
        }
        final float dx = x - dpadCx;
        final float dy = y - dpadCy;
        final float distance = (float) Math.hypot(dx, dy);
        if (distance < dpadCell * 0.32f) {
            return 0;
        }
        final double degrees = Math.toDegrees(Math.atan2(dy, dx));
        int sector = (int) Math.round(degrees / 45.0);
        sector = ((sector % 8) + 8) % 8;
        switch (sector) {
            case 0:
                return BTN_RIGHT;
            case 1:
                return BTN_RIGHT | BTN_DOWN;
            case 2:
                return BTN_DOWN;
            case 3:
                return BTN_DOWN | BTN_LEFT;
            case 4:
                return BTN_LEFT;
            case 5:
                return BTN_UP | BTN_LEFT;
            case 6:
                return BTN_UP;
            default:
                return BTN_UP | BTN_RIGHT;
        }
    }

    private static int controlToMask(int control) {
        switch (control) {
            case CONTROL_A:
                return BTN_A;
            case CONTROL_B:
                return BTN_B;
            case CONTROL_X:
                return BTN_X;
            case CONTROL_Y:
                return BTN_Y;
            case CONTROL_BLACK:
                return BTN_BLACK;
            case CONTROL_WHITE:
                return BTN_WHITE;
            case CONTROL_START:
                return BTN_START;
            case CONTROL_BACK:
                return BTN_BACK;
            default:
                return 0;
        }
    }

    private void applyState(int buttons, int lt, int rt, int lx, int ly) {
        if (buttons == currentButtons && lt == currentLt && rt == currentRt
                && lx == currentLx && ly == currentLy) {
            return;
        }
        currentButtons = buttons;
        currentLt = lt;
        currentRt = rt;
        currentLx = lx;
        currentLy = ly;
        invalidate();
        if (stateListener != null) {
            stateListener.onGamepadStateChanged(buttons, lt, rt, lx, ly, 0, 0);
        }
    }

    @Override
    protected void onDraw(Canvas canvas) {
        super.onDraw(canvas);
        if (canvas == null || dpadCell <= 0f || getWidth() <= 0 || getHeight() <= 0) {
            return;
        }
        try {
            drawTriggers(canvas);
            drawDpad(canvas);
            drawLeftStick(canvas);
            drawMenuChips(canvas);
            drawFaceButtons(canvas);
        } catch (Throwable error) {
            reportError("controller.onDraw", error);
        }
    }

    private void drawRoundedRect(Canvas canvas, RectF rect, float radius, int fillColor,
                                 int borderColor) {
        fillPaint.setColor(fillColor);
        canvas.drawRoundRect(rect, radius, radius, fillPaint);
        strokePaint.setColor(borderColor);
        canvas.drawRoundRect(rect, radius, radius, strokePaint);
    }

    private void drawCenteredText(Canvas canvas, String text, float cx, float cy, Paint paint) {
        final Paint.FontMetrics metrics = paint.getFontMetrics();
        final float baseline = cy - (metrics.ascent + metrics.descent) / 2f;
        canvas.drawText(text, cx, baseline, paint);
    }

    private void drawTriggers(Canvas canvas) {
        drawRoundedRect(canvas, ltRect, strokeWidth * 3f,
                currentLt > 0 ? COLOR_TRIGGER_ACTIVE : COLOR_TRIGGER_IDLE,
                currentLt > 0 ? COLOR_BORDER_ACTIVE : COLOR_BORDER);
        drawRoundedRect(canvas, rtRect, strokeWidth * 3f,
                currentRt > 0 ? COLOR_TRIGGER_ACTIVE : COLOR_TRIGGER_IDLE,
                currentRt > 0 ? COLOR_BORDER_ACTIVE : COLOR_BORDER);
        textPaint.setColor(COLOR_TEXT);
        drawCenteredText(canvas, "LT", ltRect.centerX(), ltRect.centerY(), textPaint);
        drawCenteredText(canvas, "RT", rtRect.centerX(), rtRect.centerY(), textPaint);
    }

    private void drawDpad(Canvas canvas) {
        final float half = dpadCell / 2f;
        final float radius = dpadCell * 0.18f;
        final boolean up = (dpadButtons & BTN_UP) != 0;
        final boolean down = (dpadButtons & BTN_DOWN) != 0;
        final boolean left = (dpadButtons & BTN_LEFT) != 0;
        final boolean right = (dpadButtons & BTN_RIGHT) != 0;

        tempRect.set(dpadCx - half, dpadCy - half, dpadCx + half, dpadCy + half);
        drawRoundedRect(canvas, tempRect, radius, COLOR_DPAD_IDLE, COLOR_BORDER);

        tempRect.set(dpadCx - half, dpadCy - half - dpadCell, dpadCx + half, dpadCy - half);
        drawRoundedRect(canvas, tempRect, radius,
                up ? COLOR_DPAD_PRESSED : COLOR_DPAD_IDLE,
                up ? COLOR_BORDER_ACTIVE : COLOR_BORDER);

        tempRect.set(dpadCx - half, dpadCy + half, dpadCx + half, dpadCy + half + dpadCell);
        drawRoundedRect(canvas, tempRect, radius,
                down ? COLOR_DPAD_PRESSED : COLOR_DPAD_IDLE,
                down ? COLOR_BORDER_ACTIVE : COLOR_BORDER);

        tempRect.set(dpadCx - half - dpadCell, dpadCy - half, dpadCx - half, dpadCy + half);
        drawRoundedRect(canvas, tempRect, radius,
                left ? COLOR_DPAD_PRESSED : COLOR_DPAD_IDLE,
                left ? COLOR_BORDER_ACTIVE : COLOR_BORDER);

        tempRect.set(dpadCx + half, dpadCy - half, dpadCx + half + dpadCell, dpadCy + half);
        drawRoundedRect(canvas, tempRect, radius,
                right ? COLOR_DPAD_PRESSED : COLOR_DPAD_IDLE,
                right ? COLOR_BORDER_ACTIVE : COLOR_BORDER);

        // Small direction arrows drawn as simple triangles.
        fillPaint.setColor(up ? COLOR_TEXT_DARK : COLOR_TEXT);
        drawArrow(canvas, dpadCx, dpadCy - dpadCell, 0f, fillPaint);
        drawArrow(canvas, dpadCx, dpadCy + dpadCell, 180f, fillPaint);
        drawArrow(canvas, dpadCx - dpadCell, dpadCy, 270f, fillPaint);
        drawArrow(canvas, dpadCx + dpadCell, dpadCy, 90f, fillPaint);
    }

    private void drawArrow(Canvas canvas, float cx, float cy, float rotationDegrees, Paint paint) {
        canvas.save();
        canvas.rotate(rotationDegrees, cx, cy);
        final float size = dpadCell * 0.16f;
        android.graphics.Path path = new android.graphics.Path();
        path.moveTo(cx, cy - size);
        path.lineTo(cx + size, cy + size * 0.7f);
        path.lineTo(cx - size, cy + size * 0.7f);
        path.close();
        canvas.drawPath(path, paint);
        canvas.restore();
    }

    private void drawLeftStick(Canvas canvas) {
        final boolean active = stickActive && (stickNormX != 0f || stickNormY != 0f);
        fillPaint.setColor(COLOR_STICK_BASE);
        canvas.drawCircle(stickCx, stickCy, stickRadius, fillPaint);
        strokePaint.setColor(active ? COLOR_BORDER_ACTIVE : COLOR_BORDER);
        canvas.drawCircle(stickCx, stickCy, stickRadius, strokePaint);
        fillPaint.setColor(active ? COLOR_STICK_THUMB_ACTIVE : COLOR_STICK_THUMB);
        final float reach = stickRadius * 0.72f;
        canvas.drawCircle(stickCx + stickNormX * reach, stickCy - stickNormY * reach,
                stickRadius * 0.36f, fillPaint);
    }

    private void drawMenuChips(Canvas canvas) {
        drawChip(canvas, backRect, "BACK", (currentButtons & BTN_BACK) != 0, COLOR_DPAD_IDLE);
        drawChip(canvas, startRect, "START", (currentButtons & BTN_START) != 0, COLOR_DPAD_IDLE);
        drawChip(canvas, blackRect, "BLACK", (currentButtons & BTN_BLACK) != 0, COLOR_BLACK_BUTTON);
        drawChip(canvas, whiteRect, "WHITE", (currentButtons & BTN_WHITE) != 0, COLOR_WHITE_BUTTON);
    }

    private void drawChip(Canvas canvas, RectF rect, String label, boolean pressed, int baseColor) {
        final int fillColor;
        if (pressed) {
            fillColor = baseColor;
        } else {
            fillColor = Color.argb(150, Color.red(baseColor), Color.green(baseColor), Color.blue(baseColor));
        }
        drawRoundedRect(canvas, rect, strokeWidth * 3f, fillColor,
                pressed ? COLOR_BORDER_ACTIVE : COLOR_BORDER);
        smallTextPaint.setColor(pressed && baseColor == COLOR_WHITE_BUTTON ? COLOR_TEXT_DARK : COLOR_TEXT);
        drawCenteredText(canvas, label, rect.centerX(), rect.centerY(), smallTextPaint);
    }

    private void drawFaceButtons(Canvas canvas) {
        drawFaceButton(canvas, faceCx, faceCy - faceOffset, "Y", COLOR_FACE_Y,
                (currentButtons & BTN_Y) != 0);
        drawFaceButton(canvas, faceCx - faceOffset, faceCy, "X", COLOR_FACE_X,
                (currentButtons & BTN_X) != 0);
        drawFaceButton(canvas, faceCx + faceOffset, faceCy, "B", COLOR_FACE_B,
                (currentButtons & BTN_B) != 0);
        drawFaceButton(canvas, faceCx, faceCy + faceOffset, "A", COLOR_FACE_A,
                (currentButtons & BTN_A) != 0);
    }

    private void drawFaceButton(Canvas canvas, float cx, float cy, String label, int color,
                                boolean pressed) {
        final float radius = pressed ? faceRadius * 1.08f : faceRadius;
        fillPaint.setColor(color);
        canvas.drawCircle(cx, cy, radius, fillPaint);
        strokePaint.setColor(pressed ? COLOR_BORDER_ACTIVE : COLOR_BORDER);
        canvas.drawCircle(cx, cy, radius, strokePaint);
        textPaint.setColor(COLOR_TEXT_DARK);
        drawCenteredText(canvas, label, cx, cy, textPaint);
    }
}
