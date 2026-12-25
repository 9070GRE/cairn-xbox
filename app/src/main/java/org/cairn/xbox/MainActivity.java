package org.cairn.xbox;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.Context;
import android.content.Intent;
import android.content.SharedPreferences;
import android.content.res.ColorStateList;
import android.database.Cursor;
import android.graphics.Color;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.ParcelFileDescriptor;
import android.provider.OpenableColumns;
import android.text.TextUtils;
import android.view.Gravity;
import android.view.View;
import android.view.Window;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;
import android.widget.Toast;

import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;

import java.util.ArrayList;
import java.util.List;
import java.util.Locale;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

public final class MainActivity extends Activity {
    private static final int REQUEST_GAME_FILE = 1;
    private static final int RUN_MAX_STEPS = 2_000_000;
    private static final String PREFS_NAME = "cairn_library";
    private static final String LIBRARY_KEY = "library_entries_v1";

    private static final int COLOR_BACKGROUND = Color.rgb(11, 15, 26);
    private static final int COLOR_BACKGROUND_ALT = Color.rgb(13, 20, 36);
    private static final int COLOR_PANEL = Color.rgb(27, 36, 54);
    private static final int COLOR_PANEL_BORDER = Color.rgb(47, 61, 92);
    private static final int COLOR_ACCENT = Color.rgb(112, 96, 255);
    private static final int COLOR_TEXT = Color.rgb(245, 247, 255);
    private static final int COLOR_MUTED = Color.rgb(167, 178, 198);
    private static final int COLOR_DIM = Color.rgb(110, 124, 150);
    private static final int COLOR_SUCCESS = Color.rgb(61, 220, 151);
    private static final int COLOR_WARNING = Color.rgb(242, 169, 59);
    private static final int COLOR_ERROR = Color.rgb(255, 107, 107);
    private static final int COLOR_BADGE_XBE = Color.rgb(124, 92, 255);
    private static final int COLOR_BADGE_XISO = Color.rgb(46, 166, 255);
    private static final int COLOR_BADGE_ISO = Color.rgb(242, 169, 59);

    private final List<LibraryEntry> library = new ArrayList<>();
    private final ExecutorService executor = Executors.newSingleThreadExecutor();

    private LinearLayout libraryPanel;
    private TextView libraryHeading;
    private TextView scanStatusView;
    private Button addGameButton;
    private boolean scanInProgress = false;

    private static final class LibraryEntry {
        String uri;
        String displayName;
        long addedAt;
        String inspectJson;
        boolean ok;
        String format;
        String title;
        String titleId;
        String status;
        String error;
        int sections;
        int fileCount;
        long fileSize;

        static LibraryEntry fromInspect(Context context, String uri, String displayName, long addedAt, String inspectJson) {
            LibraryEntry entry = new LibraryEntry();
            entry.uri = uri;
            entry.displayName = displayName;
            entry.addedAt = addedAt;
            entry.inspectJson = inspectJson;
            entry.applyInspect(context);
            return entry;
        }

        static LibraryEntry fromStored(Context context, JSONObject object) {
            LibraryEntry entry = new LibraryEntry();
            entry.uri = object.optString("uri", "");
            entry.displayName = object.optString("displayName", "");
            entry.addedAt = object.optLong("addedAt", 0L);
            entry.inspectJson = object.optString("inspectJson", "");
            entry.applyInspect(context);
            return entry;
        }

        void applyInspect(Context context) {
            JSONObject inspect = parseObject(inspectJson);
            if (inspect == null) {
                ok = false;
                format = "ERR";
                title = "";
                titleId = "";
                status = context.getString(R.string.status_inspection_failed);
                error = context.getString(R.string.error_invalid_result);
                sections = 0;
                fileCount = 0;
                fileSize = 0L;
                return;
            }
            ok = inspect.optBoolean("ok", false);
            format = inspect.optString("format", "ERR");
            title = inspect.optString("title", "");
            titleId = inspect.optString("titleId", "");
            status = inspect.optString("status", "");
            error = inspect.optString("error", "");
            sections = inspect.optInt("sections", 0);
            fileCount = inspect.optInt("fileCount", 0);
            fileSize = inspect.optLong("fileSize", 0L);
        }

        JSONObject toStored() {
            JSONObject object = new JSONObject();
            try {
                object.put("uri", uri);
                object.put("displayName", displayName);
                object.put("addedAt", addedAt);
                object.put("inspectJson", inspectJson);
            } catch (JSONException ignored) {
                // Values are plain strings and numbers; this cannot fail in practice.
            }
            return object;
        }

        String displayTitle() {
            return (title != null && !title.isEmpty()) ? title : (displayName == null ? "" : displayName);
        }
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        configureSystemBars();
        loadLibrary();
        buildLibraryScreen();
    }

    @Override
    protected void onDestroy() {
        executor.shutdownNow();
        super.onDestroy();
    }

    private void configureSystemBars() {
        try {
            Window window = getWindow();
            // getDecorView() installs the decor so getInsetsController() is safe.
            window.getDecorView().setBackgroundColor(COLOR_BACKGROUND);
            if (Build.VERSION.SDK_INT >= 30) {
                WindowInsetsController controller = window.getInsetsController();
                if (controller != null) {
                    controller.setSystemBarsAppearance(0,
                            WindowInsetsController.APPEARANCE_LIGHT_STATUS_BARS
                                    | WindowInsetsController.APPEARANCE_LIGHT_NAVIGATION_BARS);
                }
            } else {
                applyLegacySystemBars(window);
            }
        } catch (Throwable ignored) {
            // System bar styling is cosmetic; never fail the library screen for it.
        }
    }

    @SuppressWarnings("deprecation")
    private void applyLegacySystemBars(Window window) {
        window.getDecorView().setSystemUiVisibility(View.SYSTEM_UI_FLAG_LAYOUT_STABLE);
    }

    private void buildLibraryScreen() {
        ScrollView scrollView = new ScrollView(this);
        scrollView.setFillViewport(true);
        GradientDrawable background = new GradientDrawable(
                GradientDrawable.Orientation.TOP_BOTTOM,
                new int[]{COLOR_BACKGROUND, COLOR_BACKGROUND_ALT, Color.rgb(10, 13, 22)});
        scrollView.setBackground(background);

        LinearLayout page = new LinearLayout(this);
        page.setOrientation(LinearLayout.VERTICAL);
        final int pageLeft = dp(20);
        final int pageTop = dp(26);
        final int pageRight = dp(20);
        final int pageBottom = dp(28);
        page.setPadding(pageLeft, pageTop, pageRight, pageBottom);
        applySystemInsetPadding(scrollView, page, pageLeft, pageTop, pageRight, pageBottom);
        scrollView.addView(page);

        TextView brand = text(getString(R.string.brand), 11, COLOR_MUTED);
        brand.setTypeface(Typeface.MONOSPACE);
        brand.setLetterSpacing(0.14f);
        page.addView(brand);

        TextView subtitle = text(getString(R.string.subtitle), 12, COLOR_ACCENT);
        subtitle.setTypeface(Typeface.DEFAULT_BOLD);
        subtitle.setPadding(0, dp(6), 0, 0);
        page.addView(subtitle);

        TextView title = text(getString(R.string.screen_title), 30, COLOR_TEXT);
        title.setTypeface(Typeface.DEFAULT_BOLD);
        title.setPadding(0, dp(10), 0, dp(4));
        page.addView(title);

        page.addView(text(getString(R.string.screen_intro), 14, COLOR_MUTED));

        addGameButton = new Button(this);
        addGameButton.setText(getString(R.string.add_game_file));
        addGameButton.setAllCaps(false);
        addGameButton.setTextColor(Color.WHITE);
        addGameButton.setTextSize(16);
        addGameButton.setTypeface(Typeface.DEFAULT_BOLD);
        addGameButton.setPadding(dp(16), 0, dp(16), 0);
        addGameButton.setBackground(rounded(COLOR_ACCENT, 0, 14, 0));
        addGameButton.setBackgroundTintList(null);
        addGameButton.setOnClickListener(view -> openGamePicker());
        LinearLayout.LayoutParams addParams = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, dp(54));
        addParams.topMargin = dp(20);
        page.addView(addGameButton, addParams);

        TextView supportedTypes = text(getString(R.string.supported_types), 12, COLOR_MUTED);
        supportedTypes.setPadding(0, dp(12), 0, 0);
        page.addView(supportedTypes);

        // Opens PlayerActivity in demo mode without any .xbe/.iso file, so the
        // translucent CAIRNX quick-menu logo, virtual/physical controllers and
        // Video / Quality settings can be tested straight from the library.
        Button previewButton = new Button(this);
        previewButton.setText(getString(R.string.player_preview_button));
        previewButton.setAllCaps(false);
        previewButton.setTextColor(Color.WHITE);
        previewButton.setTextSize(15);
        previewButton.setTypeface(Typeface.DEFAULT_BOLD);
        previewButton.setPadding(dp(16), 0, dp(16), 0);
        previewButton.setBackground(rounded(Color.rgb(45, 58, 86), COLOR_SUCCESS, 14, 1));
        previewButton.setBackgroundTintList(null);
        previewButton.setOnClickListener(view -> openPlayerPreview());
        LinearLayout.LayoutParams previewParams = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, dp(50));
        previewParams.topMargin = dp(12);
        page.addView(previewButton, previewParams);

        scanStatusView = text("", 13, COLOR_ACCENT);
        scanStatusView.setPadding(0, dp(10), 0, 0);
        scanStatusView.setVisibility(View.GONE);
        page.addView(scanStatusView);

        libraryHeading = text(getString(R.string.library_heading, 0), 12, COLOR_MUTED);
        libraryHeading.setTypeface(Typeface.MONOSPACE);
        libraryHeading.setLetterSpacing(0.08f);
        LinearLayout.LayoutParams headingParams = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        headingParams.topMargin = dp(26);
        page.addView(libraryHeading, headingParams);

        libraryPanel = new LinearLayout(this);
        libraryPanel.setOrientation(LinearLayout.VERTICAL);
        LinearLayout.LayoutParams panelParams = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        panelParams.topMargin = dp(10);
        page.addView(libraryPanel, panelParams);

        TextView nativeStatus = text(localizeNativeStatus(), 11, COLOR_DIM);
        nativeStatus.setTypeface(Typeface.MONOSPACE);
        nativeStatus.setPadding(0, dp(26), 0, 0);
        page.addView(nativeStatus);

        renderLibrary();
        setContentView(scrollView);
    }

    private void openGamePicker() {
        Intent intent = new Intent(Intent.ACTION_OPEN_DOCUMENT);
        intent.addCategory(Intent.CATEGORY_OPENABLE);
        intent.setType("*/*");
        startActivityForResult(intent, REQUEST_GAME_FILE);
    }

    private void openPlayerPreview() {
        try {
            Intent intent = new Intent(this, PlayerActivity.class);
            intent.putExtra(PlayerActivity.EXTRA_DEMO, true);
            startActivity(intent);
        } catch (Throwable error) {
            String detail = error.getMessage();
            if (detail == null || detail.isEmpty()) {
                detail = error.getClass().getSimpleName();
            }
            Toast.makeText(this, detail, Toast.LENGTH_LONG).show();
        }
    }

    // Adds the status bar / display cutout / navigation bar insets to the
    // page padding. Android 15+ (targetSdk 35+) forces edge-to-edge, so the
    // library header would otherwise sit right under the status bar/notch.
    private void applySystemInsetPadding(View root, LinearLayout page,
                                         int baseLeft, int baseTop, int baseRight, int baseBottom) {
        try {
            root.setOnApplyWindowInsetsListener((view, insets) -> {
                int left = baseLeft;
                int top = baseTop;
                int right = baseRight;
                int bottom = baseBottom;
                try {
                    if (Build.VERSION.SDK_INT >= 30) {
                        top += insets.getInsets(WindowInsets.Type.systemBars()
                                | WindowInsets.Type.displayCutout()).top;
                        left += insets.getInsets(WindowInsets.Type.systemBars()
                                | WindowInsets.Type.displayCutout()).left;
                        right += insets.getInsets(WindowInsets.Type.systemBars()
                                | WindowInsets.Type.displayCutout()).right;
                        bottom += insets.getInsets(WindowInsets.Type.systemBars()
                                | WindowInsets.Type.displayCutout()).bottom;
                    } else {
                        top += insets.getSystemWindowInsetTop();
                        left += insets.getSystemWindowInsetLeft();
                        right += insets.getSystemWindowInsetRight();
                        bottom += insets.getSystemWindowInsetBottom();
                    }
                } catch (Throwable ignored) {
                    // Keep the base padding if insets cannot be read.
                }
                page.setPadding(left, top, right, bottom);
                return insets;
            });
            root.requestApplyInsets();
        } catch (Throwable ignored) {
            // Fall back to the base padding.
        }
    }

    @Override
    protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        super.onActivityResult(requestCode, resultCode, data);
        if (requestCode != REQUEST_GAME_FILE || resultCode != RESULT_OK || data == null) {
            return;
        }
        Uri uri = data.getData();
        if (uri == null) {
            return;
        }
        String name = displayName(uri);
        if (!isSupportedGameFile(name)) {
            Toast.makeText(this, getString(R.string.toast_choose_supported), Toast.LENGTH_LONG).show();
            return;
        }
        try {
            getContentResolver().takePersistableUriPermission(uri, Intent.FLAG_GRANT_READ_URI_PERMISSION);
        } catch (SecurityException ignored) {
            // Some document providers grant a temporary read permission only.
        }
        startInspection(uri, name);
    }

    private void startInspection(Uri uri, String name) {
        if (scanInProgress) {
            Toast.makeText(this, getString(R.string.toast_inspection_busy), Toast.LENGTH_SHORT).show();
            return;
        }
        scanInProgress = true;
        if (addGameButton != null) {
            addGameButton.setEnabled(false);
        }
        if (scanStatusView != null) {
            scanStatusView.setText(getString(R.string.scan_inspecting, name));
            scanStatusView.setVisibility(View.VISIBLE);
        }
        final String uriString = uri.toString();
        final String displayName = name;
        executor.execute(() -> {
            final String json = inspectUri(uri, displayName);
            runOnUiThread(() -> {
                scanInProgress = false;
                if (isFinishing() || isDestroyed()) {
                    return;
                }
                if (addGameButton != null) {
                    addGameButton.setEnabled(true);
                }
                if (scanStatusView != null) {
                    scanStatusView.setVisibility(View.GONE);
                }
                LibraryEntry entry = LibraryEntry.fromInspect(
                        this, uriString, displayName, System.currentTimeMillis(), json);
                int existingIndex = -1;
                for (int i = 0; i < library.size(); i++) {
                    if (library.get(i).uri.equals(uriString)) {
                        existingIndex = i;
                        break;
                    }
                }
                if (existingIndex >= 0) {
                    library.remove(existingIndex);
                }
                library.add(0, entry);
                saveLibrary();
                renderLibrary();
                String message = entry.ok
                        ? getString(R.string.toast_inspected, entry.displayTitle())
                        : getString(R.string.toast_inspection_failed, displayName);
                Toast.makeText(this, message, Toast.LENGTH_SHORT).show();
            });
        });
    }

    private String inspectUri(Uri uri, String name) {
        try (ParcelFileDescriptor descriptor = getContentResolver().openFileDescriptor(uri, "r")) {
            if (descriptor == null) {
                return errorJson(name, getString(R.string.error_no_descriptor));
            }
            long statSize = descriptor.getStatSize();
            String result = NativeBridge.nativeInspectFd(descriptor.getFd(), statSize, name);
            if (result == null || result.isEmpty()) {
                return errorJson(name, getString(R.string.error_native_no_data));
            }
            return result;
        } catch (Exception e) {
            String detail = e.getMessage();
            if (detail == null || detail.isEmpty()) {
                detail = e.getClass().getSimpleName();
            }
            return errorJson(name, detail);
        }
    }

    private String errorJson(String name, String message) {
        try {
            JSONObject object = new JSONObject();
            object.put("ok", false);
            object.put("format", "ERR");
            object.put("displayName", name);
            object.put("fileSize", 0L);
            object.put("status", getString(R.string.status_inspection_failed));
            object.put("error", message == null ? getString(R.string.error_unknown) : message);
            return object.toString();
        } catch (JSONException e) {
            return "{\"ok\":false,\"format\":\"ERR\"}";
        }
    }

    private void renderLibrary() {
        if (libraryPanel == null) {
            return;
        }
        libraryPanel.removeAllViews();
        if (libraryHeading != null) {
            libraryHeading.setText(getString(R.string.library_heading, library.size()));
        }
        if (library.isEmpty()) {
            LinearLayout empty = new LinearLayout(this);
            empty.setOrientation(LinearLayout.VERTICAL);
            empty.setPadding(dp(18), dp(22), dp(18), dp(22));
            empty.setBackground(rounded(COLOR_PANEL, COLOR_PANEL_BORDER, 16, 1));
            TextView headline = text(getString(R.string.empty_headline), 16, COLOR_TEXT);
            headline.setTypeface(Typeface.DEFAULT_BOLD);
            empty.addView(headline);
            TextView hint = text(getString(R.string.empty_hint), 13, COLOR_MUTED);
            hint.setPadding(0, dp(6), 0, 0);
            empty.addView(hint);
            libraryPanel.addView(empty, matchWrap());
            return;
        }
        for (int i = 0; i < library.size(); i++) {
            LinearLayout.LayoutParams params = matchWrap();
            params.topMargin = i == 0 ? 0 : dp(12);
            libraryPanel.addView(buildGameCard(library.get(i)), params);
        }
    }

    private View buildGameCard(LibraryEntry entry) {
        LinearLayout card = new LinearLayout(this);
        card.setOrientation(LinearLayout.HORIZONTAL);
        card.setPadding(dp(14), dp(14), dp(14), dp(12));
        card.setBackground(rounded(COLOR_PANEL, COLOR_PANEL_BORDER, 16, 1));
        card.setClickable(true);
        card.setFocusable(true);
        card.setOnClickListener(view -> showDetailDialog(entry));

        String format = entry.format == null ? "ERR" : entry.format;
        TextView badge = new TextView(this);
        badge.setText(format);
        badge.setTextSize(12);
        badge.setTextColor(Color.WHITE);
        badge.setTypeface(Typeface.MONOSPACE, Typeface.BOLD);
        badge.setGravity(Gravity.CENTER);
        badge.setLetterSpacing(0.06f);
        badge.setBackground(rounded(formatColor(format), 0, 12, 0));
        LinearLayout.LayoutParams badgeParams = new LinearLayout.LayoutParams(dp(58), dp(58));
        badgeParams.topMargin = dp(2);
        card.addView(badge, badgeParams);

        LinearLayout body = new LinearLayout(this);
        body.setOrientation(LinearLayout.VERTICAL);
        LinearLayout.LayoutParams bodyParams = new LinearLayout.LayoutParams(
                0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f);
        bodyParams.leftMargin = dp(14);
        card.addView(body, bodyParams);

        TextView title = text(entry.displayTitle(), 17, COLOR_TEXT);
        title.setTypeface(Typeface.DEFAULT_BOLD);
        title.setMaxLines(2);
        title.setEllipsize(TextUtils.TruncateAt.END);
        body.addView(title);

        String titleId = (entry.titleId == null || entry.titleId.isEmpty()) ? "--------" : entry.titleId;
        TextView meta = text(getString(R.string.card_title_id, titleId, formatBytes(entry.fileSize)), 12, COLOR_MUTED);
        meta.setTypeface(Typeface.MONOSPACE);
        meta.setPadding(0, dp(4), 0, 0);
        body.addView(meta);

        LinearLayout statusRow = new LinearLayout(this);
        statusRow.setOrientation(LinearLayout.HORIZONTAL);
        statusRow.setGravity(Gravity.CENTER_VERTICAL);
        statusRow.setPadding(0, dp(6), 0, 0);

        boolean partial = entry.ok && entry.error != null && !entry.error.isEmpty();
        int statusColor = !entry.ok ? COLOR_ERROR : (partial ? COLOR_WARNING : COLOR_SUCCESS);
        String statusLabel = !entry.ok
                ? getString(R.string.chip_parse_failed)
                : (partial ? getString(R.string.chip_partial) : getString(R.string.chip_ready));
        TextView chip = text(statusLabel, 11, statusColor);
        chip.setTypeface(Typeface.DEFAULT_BOLD);
        chip.setPadding(dp(8), dp(3), dp(8), dp(3));
        chip.setBackground(rounded(tint(statusColor, 34), tint(statusColor, 90), 8, 1));
        statusRow.addView(chip);

        StringBuilder details = new StringBuilder();
        if (entry.ok) {
            if ("XISO".equals(format) || "ISO".equals(format)) {
                details.append("  ·  ").append(getResources().getQuantityString(
                        R.plurals.files_count, entry.fileCount, entry.fileCount));
            }
            if (entry.sections > 0) {
                details.append("  ·  ").append(getResources().getQuantityString(
                        R.plurals.sections_count, entry.sections, entry.sections));
            }
        }
        if (details.length() > 0) {
            statusRow.addView(text(details.toString(), 12, COLOR_MUTED));
        }
        body.addView(statusRow, matchWrap());

        if (entry.error != null && !entry.error.isEmpty()) {
            TextView errorView = text(entry.error, 11, partial ? COLOR_WARNING : COLOR_ERROR);
            errorView.setMaxLines(2);
            errorView.setEllipsize(TextUtils.TruncateAt.END);
            errorView.setPadding(0, dp(4), 0, 0);
            body.addView(errorView);
        }

        LinearLayout actions = new LinearLayout(this);
        actions.setOrientation(LinearLayout.HORIZONTAL);
        actions.setPadding(0, dp(9), 0, 0);

        TextView reinspect = text(getString(R.string.action_reinspect), 12, COLOR_TEXT);
        reinspect.setTypeface(Typeface.DEFAULT_BOLD);
        reinspect.setPadding(dp(10), dp(5), dp(10), dp(5));
        reinspect.setBackground(rounded(Color.rgb(45, 58, 86), COLOR_PANEL_BORDER, 8, 1));
        reinspect.setClickable(true);
        reinspect.setOnClickListener(view -> startInspection(Uri.parse(entry.uri), entry.displayName));
        actions.addView(reinspect);

        TextView remove = text(getString(R.string.action_remove), 12, COLOR_ERROR);
        remove.setTypeface(Typeface.DEFAULT_BOLD);
        remove.setPadding(dp(10), dp(5), dp(10), dp(5));
        remove.setBackground(rounded(tint(COLOR_ERROR, 30), tint(COLOR_ERROR, 80), 8, 1));
        remove.setClickable(true);
        remove.setOnClickListener(view -> removeEntry(entry));
        LinearLayout.LayoutParams removeParams = wrapWrap();
        removeParams.leftMargin = dp(8);
        actions.addView(remove, removeParams);

        body.addView(actions, matchWrap());
        return card;
    }

    private void showDetailDialog(LibraryEntry entry) {
        String format = entry.format == null ? "ERR" : entry.format;
        JSONObject inspect = parseObject(entry.inspectJson);
        StringBuilder message = new StringBuilder();
        message.append(getString(R.string.dialog_line_file, entry.displayName));
        message.append(getString(R.string.dialog_line_format, format));
        String statusText = (entry.status == null || entry.status.isEmpty())
                ? getString(entry.ok ? R.string.dialog_status_parsed : R.string.dialog_status_failed)
                : localizeStatus(entry.status);
        message.append(getString(R.string.dialog_line_status, statusText));
        if (entry.error != null && !entry.error.isEmpty()) {
            message.append(getString(R.string.dialog_line_detail, entry.error));
        }
        message.append(getString(R.string.dialog_line_size, formatBytes(entry.fileSize), entry.fileSize));

        if (inspect != null) {
            String title = inspect.optString("title", "");
            if (!title.isEmpty()) {
                message.append(getString(R.string.dialog_line_title, title));
            }
            String titleId = inspect.optString("titleId", "");
            if (!titleId.isEmpty()) {
                message.append(getString(R.string.dialog_line_title_id, titleId));
            }
            if (inspect.optBoolean("hasXbe", false)) {
                message.append(getString(R.string.dialog_line_base_address, hex32(inspect.optLong("baseAddress", 0L))));
                message.append(getString(R.string.dialog_line_entry_point, hex32(inspect.optLong("entryPoint", 0L))));
                message.append(getString(R.string.dialog_line_kernel_thunk, hex32(inspect.optLong("kernelThunk", 0L))));
                String buildLabel = getString(inspect.optBoolean("isDebug", false)
                        ? R.string.dialog_build_debug : R.string.dialog_build_retail);
                message.append(getString(R.string.dialog_line_build, buildLabel));
                message.append(getString(R.string.dialog_sections_header, inspect.optInt("sections", 0)));
                JSONArray sectionList = inspect.optJSONArray("sectionList");
                if (sectionList != null) {
                    int limit = Math.min(sectionList.length(), 12);
                    for (int i = 0; i < limit; i++) {
                        JSONObject section = sectionList.optJSONObject(i);
                        if (section == null) {
                            continue;
                        }
                        String sectionName = section.optString("name", "");
                        if (sectionName.isEmpty()) {
                            sectionName = getString(R.string.dialog_section_unnamed);
                        }
                        message.append(getString(R.string.dialog_section_line,
                                i + 1,
                                sectionName,
                                hex32(section.optLong("vaddr", 0L)),
                                hex32(section.optLong("vsize", 0L)),
                                hex32(section.optLong("flags", 0L))));
                    }
                    if (sectionList.length() > limit) {
                        message.append(getString(R.string.dialog_section_more, sectionList.length() - limit));
                    }
                }
            }
            if ("XISO".equals(format)) {
                message.append(getString(R.string.dialog_line_partition_offset,
                        hex32(inspect.optLong("partitionOffset", 0L))));
                message.append(getString(R.string.dialog_line_root_directory,
                        inspect.optLong("rootSector", 0L), inspect.optLong("rootSize", 0L)));
                message.append(getString(R.string.dialog_line_files_dirs,
                        inspect.optInt("fileCount", 0), inspect.optInt("directoryCount", 0)));
                JSONArray files = inspect.optJSONArray("files");
                if (files != null && files.length() > 0) {
                    StringBuilder fileLine = new StringBuilder();
                    int limit = Math.min(files.length(), 12);
                    for (int i = 0; i < limit; i++) {
                        if (i > 0) {
                            fileLine.append(", ");
                        }
                        fileLine.append(files.optString(i));
                    }
                    if (files.length() > limit) {
                        fileLine.append(", …");
                    }
                    message.append(getString(R.string.dialog_line_root_files, fileLine));
                }
                if (inspect.optBoolean("defaultXbeFound", false)) {
                    message.append(getString(R.string.dialog_line_default_xbe,
                            hex32(inspect.optLong("defaultXbeOffset", 0L)),
                            inspect.optLong("defaultXbeSize", 0L)));
                    String defaultError = inspect.optString("defaultXbeError", "");
                    if (!defaultError.isEmpty()) {
                        message.append(getString(R.string.dialog_line_default_xbe_issue, defaultError));
                    }
                } else {
                    message.append(getString(R.string.dialog_line_default_xbe_missing));
                }
            }
        }
        message.append(getString(R.string.dialog_phase2_notice));

        LinearLayout box = new LinearLayout(this);
        box.setOrientation(LinearLayout.VERTICAL);
        box.setPadding(dp(20), dp(8), dp(20), dp(4));

        ScrollView messageScroll = new ScrollView(this);
        TextView messageView = text(message.toString(), 14, COLOR_TEXT);
        messageView.setLineSpacing(0f, 1.15f);
        messageScroll.addView(messageView);
        int messageHeight = (int) (getResources().getDisplayMetrics().heightPixels * 0.48f);
        messageHeight = Math.max(dp(160), Math.min(messageHeight, dp(420)));
        box.addView(messageScroll, new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, messageHeight));

        LinearLayout actions = new LinearLayout(this);
        actions.setOrientation(LinearLayout.HORIZONTAL);
        actions.setPadding(0, dp(8), 0, 0);

        Button runButton = new Button(this);
        runButton.setText(getString(R.string.action_run));
        runButton.setAllCaps(false);
        runButton.setTextColor(Color.WHITE);
        runButton.setTextSize(13);
        runButton.setTypeface(Typeface.DEFAULT_BOLD);
        runButton.setPadding(dp(12), 0, dp(12), 0);
        runButton.setBackground(rounded(COLOR_ACCENT, 0, 10, 0));
        runButton.setBackgroundTintList(null);
        actions.addView(runButton, new LinearLayout.LayoutParams(0, dp(42), 1f));

        TextView reinspect = text(getString(R.string.action_reinspect), 12, COLOR_TEXT);
        reinspect.setTypeface(Typeface.DEFAULT_BOLD);
        reinspect.setGravity(Gravity.CENTER);
        reinspect.setPadding(dp(10), dp(10), dp(10), dp(10));
        reinspect.setBackground(rounded(Color.rgb(45, 58, 86), COLOR_PANEL_BORDER, 10, 1));
        LinearLayout.LayoutParams reinspectParams = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.WRAP_CONTENT, dp(42));
        reinspectParams.leftMargin = dp(8);
        actions.addView(reinspect, reinspectParams);

        TextView remove = text(getString(R.string.action_remove), 12, COLOR_ERROR);
        remove.setTypeface(Typeface.DEFAULT_BOLD);
        remove.setGravity(Gravity.CENTER);
        remove.setPadding(dp(10), dp(10), dp(10), dp(10));
        remove.setBackground(rounded(tint(COLOR_ERROR, 30), tint(COLOR_ERROR, 80), 10, 1));
        LinearLayout.LayoutParams removeParams = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.WRAP_CONTENT, dp(42));
        removeParams.leftMargin = dp(8);
        actions.addView(remove, removeParams);

        box.addView(actions, matchWrap());

        final AlertDialog dialog = new AlertDialog.Builder(this)
                .setTitle(entry.displayTitle())
                .setView(box)
                .setNegativeButton(R.string.action_close, null)
                .create();
        runButton.setOnClickListener(view -> {
            dialog.dismiss();
            startRun(entry);
        });
        reinspect.setOnClickListener(view -> {
            dialog.dismiss();
            startInspection(Uri.parse(entry.uri), entry.displayName);
        });
        remove.setOnClickListener(view -> {
            dialog.dismiss();
            removeEntry(entry);
        });
        dialog.show();
    }

    private void startRun(LibraryEntry entry) {
        // Phase 3: the run button opens the SurfaceView player with the virtual
        // controller, physical pad support, and the translucent quick menu.
        // Phase 10: pass the inspected Title ID so the player can key per-game
        // settings profiles (profile_override_<id>) by Title ID (file name fallback).
        Intent intent = new Intent(this, PlayerActivity.class);
        intent.putExtra(PlayerActivity.EXTRA_URI, entry.uri);
        intent.putExtra(PlayerActivity.EXTRA_NAME, entry.displayName);
        intent.putExtra(PlayerActivity.EXTRA_TITLE_ID, entry.titleId == null ? "" : entry.titleId);
        startActivity(intent);
    }

    private String runUri(Uri uri, String name) {
        try (ParcelFileDescriptor descriptor = getContentResolver().openFileDescriptor(uri, "r")) {
            if (descriptor == null) {
                return runErrorJson(name, getString(R.string.error_no_descriptor));
            }
            long statSize = descriptor.getStatSize();
            String result = NativeBridge.nativeRunFd(descriptor.getFd(), statSize, name, RUN_MAX_STEPS);
            if (result == null || result.isEmpty()) {
                return runErrorJson(name, getString(R.string.error_native_no_data));
            }
            return result;
        } catch (Exception e) {
            String detail = e.getMessage();
            if (detail == null || detail.isEmpty()) {
                detail = e.getClass().getSimpleName();
            }
            return runErrorJson(name, detail);
        }
    }

    private String runErrorJson(String name, String message) {
        try {
            JSONObject object = new JSONObject();
            object.put("ok", false);
            object.put("loaded", false);
            object.put("halted", false);
            object.put("format", "ERR");
            object.put("displayName", name);
            object.put("exitReason", "load_error");
            object.put("steps", 0L);
            object.put("maxSteps", 0L);
            object.put("eip", 0L);
            object.put("eax", 0L);
            object.put("entryPoint", 0L);
            object.put("initialEsp", 0L);
            object.put("finalEsp", 0L);
            object.put("kernelCalls", 0L);
            object.put("kernelImports", 0L);
            object.put("logsDropped", 0L);
            object.put("error", message == null ? getString(R.string.error_unknown) : message);
            object.put("logs", new JSONArray());
            return object.toString();
        } catch (JSONException e) {
            return "{\"ok\":false,\"exitReason\":\"load_error\"}";
        }
    }

    private void showRunResultDialog(LibraryEntry entry, String runJson) {
        JSONObject result = parseObject(runJson);
        StringBuilder console = new StringBuilder();
        if (result == null) {
            console.append(getString(R.string.run_line_error, getString(R.string.error_invalid_result)));
        } else {
            String reason = result.optString("exitReason", "error");
            console.append(getString(R.string.run_line_reason, localizeExitReason(reason)));
            console.append(getString(R.string.run_line_steps,
                    result.optLong("steps", 0L), result.optLong("maxSteps", 0L)));
            console.append(getString(R.string.run_line_registers,
                    hex32(result.optLong("eip", 0L)), hex32(result.optLong("eax", 0L))));
            console.append(getString(R.string.run_line_entry_esp,
                    hex32(result.optLong("entryPoint", 0L)),
                    hex32(result.optLong("initialEsp", 0L)),
                    hex32(result.optLong("finalEsp", 0L))));
            console.append(getString(R.string.run_line_kernel,
                    result.optLong("kernelCalls", 0L), result.optLong("kernelImports", 0L)));
            String error = result.optString("error", "");
            if (!error.isEmpty()) {
                console.append(getString(R.string.run_line_error, error));
            }
            JSONArray logs = result.optJSONArray("logs");
            int logCount = logs == null ? 0 : logs.length();
            console.append("\n");
            console.append(getString(R.string.run_logs_header, logCount));
            if (logCount == 0) {
                console.append(getString(R.string.run_no_logs));
            } else {
                for (int i = 0; i < logCount; i++) {
                    console.append(logs.optString(i, ""));
                    console.append("\n");
                }
            }
            int dropped = result.optInt("logsDropped", 0);
            if (dropped > 0) {
                console.append(getString(R.string.run_logs_dropped, dropped));
            }
        }
        TextView consoleView = text(console.toString(), 12, COLOR_TEXT);
        consoleView.setTypeface(Typeface.MONOSPACE);
        consoleView.setTextIsSelectable(true);
        consoleView.setPadding(dp(18), dp(14), dp(18), dp(14));

        ScrollView scroll = new ScrollView(this);
        scroll.setBackgroundColor(COLOR_BACKGROUND);
        scroll.addView(consoleView);
        int height = (int) (getResources().getDisplayMetrics().heightPixels * 0.58f);
        height = Math.max(dp(180), Math.min(height, dp(520)));

        AlertDialog dialog = new AlertDialog.Builder(this)
                .setTitle(getString(R.string.run_console_title) + "  ·  " + entry.displayTitle())
                .setView(scroll)
                .setPositiveButton(R.string.action_close, null)
                .create();
        dialog.show();
        if (dialog.getWindow() != null) {
            dialog.getWindow().setLayout(LinearLayout.LayoutParams.MATCH_PARENT, height);
        }
    }

    private String localizeExitReason(String reason) {
        if (reason == null) {
            return "";
        }
        switch (reason) {
            case "halted":
                return getString(R.string.run_reason_halted);
            case "returned_from_entry":
                return getString(R.string.run_reason_returned_from_entry);
            case "step_limit":
                return getString(R.string.run_reason_step_limit);
            case "unimplemented_opcode":
                return getString(R.string.run_reason_unimplemented_opcode);
            case "invalid_instruction":
                return getString(R.string.run_reason_invalid_instruction);
            case "memory_fault":
                return getString(R.string.run_reason_memory_fault);
            case "stack_overflow":
                return getString(R.string.run_reason_stack_overflow);
            case "unimplemented_kernel_call":
                return getString(R.string.run_reason_unimplemented_kernel_call);
            case "breakpoint":
                return getString(R.string.run_reason_breakpoint);
            case "load_error":
                return getString(R.string.run_reason_load_error);
            default:
                return getString(R.string.run_reason_error);
        }
    }

    private String localizeStatus(String status) {
        if (status == null) {
            return "";
        }
        switch (status) {
            case "XBE parsed":
                return getString(R.string.native_status_xbe_parsed);
            case "XISO parsed":
                return getString(R.string.native_status_xiso_parsed);
            case "XISO parsed; default.xbe not found":
                return getString(R.string.native_status_xiso_no_default);
            case "XISO parsed; default.xbe unreadable":
                return getString(R.string.native_status_xiso_unreadable);
            case "Not an XDVDFS Xbox disc image":
                return getString(R.string.native_status_not_xdvdfs);
            case "Parse failed":
                return getString(R.string.native_status_parse_failed);
            case "Unsupported file":
                return getString(R.string.native_status_unsupported);
            case "Cannot read file":
                return getString(R.string.native_status_cannot_read);
            case "Inspection failed":
                return getString(R.string.status_inspection_failed);
            default:
                return status;
        }
    }

    private String localizeNativeStatus() {
        String raw = NativeBridge.nativeStatus();
        if (raw == null) {
            return "";
        }
        Matcher matcher = Pattern.compile("Cairn native core (\\S+) loaded").matcher(raw);
        if (matcher.find()) {
            return getString(R.string.native_status, matcher.group(1));
        }
        return raw;
    }

    private void removeEntry(LibraryEntry entry) {
        for (int i = 0; i < library.size(); i++) {
            if (library.get(i).uri.equals(entry.uri)) {
                library.remove(i);
                break;
            }
        }
        saveLibrary();
        renderLibrary();
        Toast.makeText(this, getString(R.string.toast_removed, entry.displayTitle()), Toast.LENGTH_SHORT).show();
    }

    private void loadLibrary() {
        SharedPreferences preferences = getSharedPreferences(PREFS_NAME, MODE_PRIVATE);
        String saved = preferences.getString(LIBRARY_KEY, "");
        if (saved.isEmpty()) {
            return;
        }
        try {
            JSONArray array = new JSONArray(saved);
            for (int i = 0; i < array.length(); i++) {
                JSONObject object = array.optJSONObject(i);
                if (object == null) {
                    continue;
                }
                LibraryEntry entry = LibraryEntry.fromStored(this, object);
                if (entry.uri != null && !entry.uri.isEmpty()) {
                    library.add(entry);
                }
            }
        } catch (JSONException ignored) {
            // Corrupt library storage is discarded rather than crashing the app.
        }
    }

    private void saveLibrary() {
        JSONArray array = new JSONArray();
        for (LibraryEntry entry : library) {
            array.put(entry.toStored());
        }
        getSharedPreferences(PREFS_NAME, MODE_PRIVATE).edit()
                .putString(LIBRARY_KEY, array.toString())
                .apply();
    }

    private String displayName(Uri uri) {
        try (Cursor cursor = getContentResolver().query(uri, null, null, null, null)) {
            if (cursor != null && cursor.moveToFirst()) {
                int nameColumn = cursor.getColumnIndex(OpenableColumns.DISPLAY_NAME);
                if (nameColumn >= 0) {
                    return cursor.getString(nameColumn);
                }
            }
        } catch (RuntimeException ignored) {
            // Fall back to the provider URI if its metadata is unavailable.
        }
        String lastSegment = uri.getLastPathSegment();
        return lastSegment == null ? getString(R.string.fallback_selected_file) : lastSegment;
    }

    private boolean isSupportedGameFile(String name) {
        String lowerName = name.toLowerCase(Locale.ROOT);
        return lowerName.endsWith(".iso") || lowerName.endsWith(".xiso") || lowerName.endsWith(".xbe");
    }

    private static JSONObject parseObject(String value) {
        if (value == null || value.isEmpty()) {
            return null;
        }
        try {
            return new JSONObject(value);
        } catch (JSONException e) {
            return null;
        }
    }

    private int formatColor(String format) {
        if ("XBE".equals(format)) {
            return COLOR_BADGE_XBE;
        }
        if ("XISO".equals(format)) {
            return COLOR_BADGE_XISO;
        }
        if ("ISO".equals(format)) {
            return COLOR_BADGE_ISO;
        }
        return COLOR_ERROR;
    }

    private String formatBytes(long bytes) {
        if (bytes < 0) {
            return getString(R.string.size_unknown);
        }
        if (bytes < 1024L) {
            return bytes + " B";
        }
        double value = bytes;
        String[] units = {"KB", "MB", "GB", "TB"};
        int unit = -1;
        while (value >= 1024.0 && unit < units.length - 1) {
            value /= 1024.0;
            unit++;
        }
        return String.format(Locale.US, "%.1f %s", value, units[unit]);
    }

    private static String hex32(long value) {
        return String.format(Locale.US, "0x%08X", value & 0xFFFFFFFFL);
    }

    private static int tint(int color, int alpha) {
        return Color.argb(alpha, Color.red(color), Color.green(color), Color.blue(color));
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

    private LinearLayout.LayoutParams matchWrap() {
        return new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
    }

    private LinearLayout.LayoutParams wrapWrap() {
        return new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT);
    }

    private TextView text(String value, float size, int color) {
        TextView view = new TextView(this);
        view.setText(value);
        view.setTextSize(size);
        view.setTextColor(color);
        return view;
    }

    private int dp(int value) {
        return Math.round(value * getResources().getDisplayMetrics().density);
    }
}
