package org.cairn.xbox;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.Intent;
import android.content.res.ColorStateList;
import android.database.Cursor;
import android.graphics.Color;
import android.net.Uri;
import android.os.Bundle;
import android.provider.OpenableColumns;
import android.view.Gravity;
import android.view.View;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;
import android.widget.Toast;

import java.util.ArrayList;
import java.util.List;

public final class MainActivity extends Activity {
    private static final int REQUEST_GAME_FILE = 1;
    private static final String PREFS_NAME = "cairn_library";
    private static final String RECENT_URIS_KEY = "recent_uris";
    private static final int COLOR_BACKGROUND = Color.rgb(16, 22, 34);
    private static final int COLOR_PANEL = Color.rgb(28, 38, 54);
    private static final int COLOR_ACCENT = Color.rgb(112, 96, 255);
    private static final int COLOR_TEXT = Color.rgb(245, 247, 255);
    private static final int COLOR_MUTED = Color.rgb(167, 178, 198);

    private final List<Uri> recentUris = new ArrayList<>();
    private LinearLayout recentGamesPanel;

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        getWindow().getDecorView().setSystemUiVisibility(View.SYSTEM_UI_FLAG_LAYOUT_STABLE);
        loadRecentUris();
        buildLibraryScreen();
    }

    private void buildLibraryScreen() {
        ScrollView scrollView = new ScrollView(this);
        scrollView.setFillViewport(true);
        scrollView.setBackgroundColor(COLOR_BACKGROUND);

        LinearLayout page = new LinearLayout(this);
        page.setOrientation(LinearLayout.VERTICAL);
        page.setPadding(dp(24), dp(28), dp(24), dp(28));
        scrollView.addView(page);

        TextView brand = text("CAIRN  /  ORIGINAL XBOX", 12, COLOR_MUTED);
        brand.setLetterSpacing(0.12f);
        page.addView(brand);

        TextView title = text("Game library", 30, COLOR_TEXT);
        title.setPadding(0, dp(12), 0, dp(4));
        page.addView(title);
        page.addView(text("Choose a game image to add it to your library.", 15, COLOR_MUTED));

        Button addGame = new Button(this);
        addGame.setText("＋   Add game file");
        addGame.setAllCaps(false);
        addGame.setTextColor(Color.WHITE);
        addGame.setTextSize(16);
        addGame.setBackgroundTintList(ColorStateList.valueOf(COLOR_ACCENT));
        addGame.setOnClickListener(view -> openGamePicker());
        LinearLayout.LayoutParams addParams = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, dp(56));
        addParams.topMargin = dp(24);
        page.addView(addGame, addParams);

        TextView supportedTypes = text("Disc images: .iso or .xiso    •    Executable: .xbe", 13, COLOR_MUTED);
        supportedTypes.setPadding(0, dp(10), 0, dp(8));
        page.addView(supportedTypes);

        TextView recentHeading = text("Recent games", 20, COLOR_TEXT);
        LinearLayout.LayoutParams headingParams = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        headingParams.topMargin = dp(28);
        page.addView(recentHeading, headingParams);

        recentGamesPanel = new LinearLayout(this);
        recentGamesPanel.setOrientation(LinearLayout.VERTICAL);
        recentGamesPanel.setPadding(dp(14), dp(8), dp(14), dp(8));
        recentGamesPanel.setBackgroundColor(COLOR_PANEL);
        LinearLayout.LayoutParams panelParams = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        panelParams.topMargin = dp(12);
        page.addView(recentGamesPanel, panelParams);

        TextView nativeStatus = text(NativeBridge.nativeStatus(), 12, COLOR_MUTED);
        nativeStatus.setPadding(0, dp(24), 0, 0);
        page.addView(nativeStatus);

        renderRecentGames();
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

        recentUris.remove(uri);
        recentUris.add(0, uri);
        while (recentUris.size() > 12) {
            recentUris.remove(recentUris.size() - 1);
        }
        saveRecentUris();
        renderRecentGames();
        showNotReadyMessage(name);
    }

    private void showNotReadyMessage(String name) {
        new AlertDialog.Builder(this)
                .setTitle(name)
                .setMessage("Added to your library. Game loading is not implemented in this build yet.")
                .setPositiveButton("OK", null)
                .show();
    }

    private void renderRecentGames() {
        if (recentGamesPanel == null) {
            return;
        }
        recentGamesPanel.removeAllViews();
        if (recentUris.isEmpty()) {
            TextView empty = text("Your library is empty. Add an Xbox game file to get started.", 14, COLOR_MUTED);
            empty.setPadding(dp(8), dp(12), dp(8), dp(12));
            recentGamesPanel.addView(empty);
            return;
        }

        for (Uri uri : recentUris) {
            Button game = new Button(this);
            game.setText("▶   " + displayName(uri));
            game.setAllCaps(false);
            game.setGravity(Gravity.START | Gravity.CENTER_VERTICAL);
            game.setTextColor(COLOR_TEXT);
            game.setBackgroundTintList(ColorStateList.valueOf(COLOR_PANEL));
            game.setOnClickListener(view -> showNotReadyMessage(displayName(uri)));
            recentGamesPanel.addView(game, new LinearLayout.LayoutParams(
                    LinearLayout.LayoutParams.MATCH_PARENT, dp(54)));
        }
    }

    private void loadRecentUris() {
        String saved = getSharedPreferences(PREFS_NAME, MODE_PRIVATE).getString(RECENT_URIS_KEY, "");
        if (saved.isEmpty()) {
            return;
        }
        for (String value : saved.split("\\n")) {
            if (!value.isEmpty()) {
                recentUris.add(Uri.parse(value));
            }
        }
    }

    private void saveRecentUris() {
        StringBuilder saved = new StringBuilder();
        for (Uri uri : recentUris) {
            if (saved.length() > 0) {
                saved.append('\n');
            }
            saved.append(uri);
        }
        getSharedPreferences(PREFS_NAME, MODE_PRIVATE).edit()
                .putString(RECENT_URIS_KEY, saved.toString())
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
        String lowerName = name.toLowerCase(java.util.Locale.ROOT);
        return lowerName.endsWith(".iso") || lowerName.endsWith(".xiso") || lowerName.endsWith(".xbe");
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
