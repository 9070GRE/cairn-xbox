package org.cairn.xbox;

import android.app.Activity;
import android.app.AlertDialog;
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

public final class MainActivity extends Activity {
    private static final int REQUEST_GAME_FILE = 1;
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

        static LibraryEntry fromInspect(String uri, String displayName, long addedAt, String inspectJson) {
            LibraryEntry entry = new LibraryEntry();
            entry.uri = uri;
            entry.displayName = displayName;
            entry.addedAt = addedAt;
            entry.inspectJson = inspectJson;
            entry.applyInspect();
            return entry;
        }

        static LibraryEntry fromStored(JSONObject object) {
            LibraryEntry entry = new LibraryEntry();
            entry.uri = object.optString("uri", "");
            entry.displayName = object.optString("displayName", "");
            entry.addedAt = object.optLong("addedAt", 0L);
            entry.inspectJson = object.optString("inspectJson", "");
            entry.applyInspect();
            return entry;
        }

        void applyInspect() {
            JSONObject inspect = parseObject(inspectJson);
            if (inspect == null) {
                ok = false;
                format = "ERR";
                title = "";
                titleId = "";
                status = "Inspection failed";
                error = "Invalid inspection result";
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
        Window window = getWindow();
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
        page.setPadding(dp(20), dp(26), dp(20), dp(28));
        scrollView.addView(page);

        TextView brand = text("CAIRNX  /  XBOX LIBRARY", 11, COLOR_MUTED);
        brand.setTypeface(Typeface.MONOSPACE);
        brand.setLetterSpacing(0.14f);
        page.addView(brand);

        TextView subtitle = text("Original Xbox Emulator  ·  Low-End Android", 12, COLOR_ACCENT);
        subtitle.setTypeface(Typeface.DEFAULT_BOLD);
        subtitle.setPadding(0, dp(6), 0, 0);
        page.addView(subtitle);

        TextView title = text("Game library", 30, COLOR_TEXT);
        title.setTypeface(Typeface.DEFAULT_BOLD);
        title.setPadding(0, dp(10), 0, dp(4));
        page.addView(title);

        page.addView(text("Add an Xbox executable or disc image. CAIRNX is a low-end Android emulator that reads the file header and shows what it found.", 14, COLOR_MUTED));

        addGameButton = new Button(this);
        addGameButton.setText("＋   Add game file");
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

        TextView supportedTypes = text("XBE executable   •   XISO disc image   •   ISO disc dump", 12, COLOR_MUTED);
        supportedTypes.setPadding(0, dp(12), 0, 0);
        page.addView(supportedTypes);

        scanStatusView = text("", 13, COLOR_ACCENT);
        scanStatusView.setPadding(0, dp(10), 0, 0);
        scanStatusView.setVisibility(View.GONE);
        page.addView(scanStatusView);

        libraryHeading = text("GAME LIBRARY  ·  0", 12, COLOR_MUTED);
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

        TextView nativeStatus = text(NativeBridge.nativeStatus(), 11, COLOR_DIM);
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
            Toast.makeText(this, "Choose an .iso, .xiso, or .xbe file.", Toast.LENGTH_LONG).show();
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
            Toast.makeText(this, "Still inspecting a file. Try again in a moment.", Toast.LENGTH_SHORT).show();
            return;
        }
        scanInProgress = true;
        if (addGameButton != null) {
            addGameButton.setEnabled(false);
        }
        if (scanStatusView != null) {
            scanStatusView.setText("Inspecting  " + name + " …");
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
                        uriString, displayName, System.currentTimeMillis(), json);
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
                        ? "Inspected " + entry.displayTitle()
                        : "Inspection failed for " + displayName;
                Toast.makeText(this, message, Toast.LENGTH_SHORT).show();
            });
        });
    }

    private String inspectUri(Uri uri, String name) {
        try (ParcelFileDescriptor descriptor = getContentResolver().openFileDescriptor(uri, "r")) {
            if (descriptor == null) {
                return errorJson(name, "The document provider did not return a file descriptor.");
            }
            long statSize = descriptor.getStatSize();
            String result = NativeBridge.nativeInspectFd(descriptor.getFd(), statSize, name);
            if (result == null || result.isEmpty()) {
                return errorJson(name, "Native inspection returned no data.");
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

    private static String errorJson(String name, String message) {
        try {
            JSONObject object = new JSONObject();
            object.put("ok", false);
            object.put("format", "ERR");
            object.put("displayName", name);
            object.put("fileSize", 0L);
            object.put("status", "Inspection failed");
            object.put("error", message == null ? "Unknown error" : message);
            return object.toString();
        } catch (JSONException e) {
            return "{\"ok\":false,\"format\":\"ERR\",\"status\":\"Inspection failed\",\"error\":\"Unknown error\"}";
        }
    }

    private void renderLibrary() {
        if (libraryPanel == null) {
            return;
        }
        libraryPanel.removeAllViews();
        if (libraryHeading != null) {
            libraryHeading.setText("GAME LIBRARY  ·  " + library.size());
        }
        if (library.isEmpty()) {
            LinearLayout empty = new LinearLayout(this);
            empty.setOrientation(LinearLayout.VERTICAL);
            empty.setPadding(dp(18), dp(22), dp(18), dp(22));
            empty.setBackground(rounded(COLOR_PANEL, COLOR_PANEL_BORDER, 16, 1));
            TextView headline = text("No games yet", 16, COLOR_TEXT);
            headline.setTypeface(Typeface.DEFAULT_BOLD);
            empty.addView(headline);
            TextView hint = text("Add an .xbe or disc image and CAIRNX will read its title, Title ID, sections, and directory listing.", 13, COLOR_MUTED);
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
        TextView meta = text("TITLE ID " + titleId + "   ·   " + formatBytes(entry.fileSize), 12, COLOR_MUTED);
        meta.setTypeface(Typeface.MONOSPACE);
        meta.setPadding(0, dp(4), 0, 0);
        body.addView(meta);

        LinearLayout statusRow = new LinearLayout(this);
        statusRow.setOrientation(LinearLayout.HORIZONTAL);
        statusRow.setGravity(Gravity.CENTER_VERTICAL);
        statusRow.setPadding(0, dp(6), 0, 0);

        boolean partial = entry.ok && entry.error != null && !entry.error.isEmpty();
        int statusColor = !entry.ok ? COLOR_ERROR : (partial ? COLOR_WARNING : COLOR_SUCCESS);
        String statusLabel = !entry.ok ? "✕  Parse failed" : (partial ? "!  Partial" : "✓  Ready");
        TextView chip = text(statusLabel, 11, statusColor);
        chip.setTypeface(Typeface.DEFAULT_BOLD);
        chip.setPadding(dp(8), dp(3), dp(8), dp(3));
        chip.setBackground(rounded(tint(statusColor, 34), tint(statusColor, 90), 8, 1));
        statusRow.addView(chip);

        StringBuilder details = new StringBuilder();
        if (entry.ok) {
            if ("XISO".equals(format) || "ISO".equals(format)) {
                details.append("  ·  ").append(entry.fileCount)
                        .append(entry.fileCount == 1 ? " file" : " files");
            }
            if (entry.sections > 0) {
                details.append("  ·  ").append(entry.sections)
                        .append(entry.sections == 1 ? " section" : " sections");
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

        TextView reinspect = text("Re-inspect", 12, COLOR_TEXT);
        reinspect.setTypeface(Typeface.DEFAULT_BOLD);
        reinspect.setPadding(dp(10), dp(5), dp(10), dp(5));
        reinspect.setBackground(rounded(Color.rgb(45, 58, 86), COLOR_PANEL_BORDER, 8, 1));
        reinspect.setClickable(true);
        reinspect.setOnClickListener(view -> startInspection(Uri.parse(entry.uri), entry.displayName));
        actions.addView(reinspect);

        TextView remove = text("Remove", 12, COLOR_ERROR);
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
        message.append("File: ").append(entry.displayName).append('\n');
        message.append("Format: ").append(format).append('\n');
        String statusText = (entry.status == null || entry.status.isEmpty())
                ? (entry.ok ? "Parsed" : "Failed")
                : entry.status;
        message.append("Status: ").append(statusText).append('\n');
        if (entry.error != null && !entry.error.isEmpty()) {
            message.append("Detail: ").append(entry.error).append('\n');
        }
        message.append("Size: ").append(formatBytes(entry.fileSize))
                .append(" (").append(entry.fileSize).append(" bytes)\n");

        if (inspect != null) {
            String title = inspect.optString("title", "");
            if (!title.isEmpty()) {
                message.append("Title: ").append(title).append('\n');
            }
            String titleId = inspect.optString("titleId", "");
            if (!titleId.isEmpty()) {
                message.append("Title ID: ").append(titleId).append('\n');
            }
            if (inspect.optBoolean("hasXbe", false)) {
                message.append("Base address: ").append(hex32(inspect.optLong("baseAddress", 0L))).append('\n');
                message.append("Entry point: ").append(hex32(inspect.optLong("entryPoint", 0L))).append('\n');
                message.append("Kernel thunk: ").append(hex32(inspect.optLong("kernelThunk", 0L))).append('\n');
                message.append("Build: ").append(inspect.optBoolean("isDebug", false) ? "Debug (XDK)" : "Retail").append('\n');
                message.append("Sections (").append(inspect.optInt("sections", 0)).append("):\n");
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
                            sectionName = "(unnamed)";
                        }
                        message.append("  ").append(i + 1).append(". ").append(sectionName)
                                .append("  VA ").append(hex32(section.optLong("vaddr", 0L)))
                                .append("  size ").append(hex32(section.optLong("vsize", 0L)))
                                .append("  flags ").append(hex32(section.optLong("flags", 0L)))
                                .append('\n');
                    }
                    if (sectionList.length() > limit) {
                        message.append("  … ").append(sectionList.length() - limit).append(" more\n");
                    }
                }
            }
            if ("XISO".equals(format)) {
                message.append("Partition offset: ").append(hex32(inspect.optLong("partitionOffset", 0L))).append('\n');
                message.append("Root directory: sector ").append(inspect.optLong("rootSector", 0L))
                        .append(", ").append(inspect.optLong("rootSize", 0L)).append(" bytes\n");
                message.append("Files: ").append(inspect.optInt("fileCount", 0))
                        .append("   Directories: ").append(inspect.optInt("directoryCount", 0)).append('\n');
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
                    message.append("Root files: ").append(fileLine).append('\n');
                }
                if (inspect.optBoolean("defaultXbeFound", false)) {
                    message.append("default.xbe: offset ")
                            .append(hex32(inspect.optLong("defaultXbeOffset", 0L)))
                            .append(", ").append(inspect.optLong("defaultXbeSize", 0L)).append(" bytes\n");
                    String defaultError = inspect.optString("defaultXbeError", "");
                    if (!defaultError.isEmpty()) {
                        message.append("default.xbe issue: ").append(defaultError).append('\n');
                    }
                } else {
                    message.append("default.xbe: not found\n");
                }
            }
        }
        message.append('\n').append("Phase 2 notice: the x86 interpreter and Xbox kernel HLE are not implemented yet. This build only inspects game files.");

        new AlertDialog.Builder(this)
                .setTitle(entry.displayTitle())
                .setMessage(message.toString())
                .setPositiveButton("Re-inspect", (dialog, which) ->
                        startInspection(Uri.parse(entry.uri), entry.displayName))
                .setNeutralButton("Remove", (dialog, which) -> removeEntry(entry))
                .setNegativeButton("Close", null)
                .show();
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
        Toast.makeText(this, "Removed " + entry.displayTitle(), Toast.LENGTH_SHORT).show();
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
                LibraryEntry entry = LibraryEntry.fromStored(object);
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
        return lastSegment == null ? "Selected game file" : lastSegment;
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

    private static String formatBytes(long bytes) {
        if (bytes < 0) {
            return "Unknown size";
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
