package com.ermac.me1;

import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.graphics.Color;
import android.view.Gravity;
import android.view.ViewGroup;
import android.widget.RelativeLayout;
import android.widget.TextView;

import java.io.BufferedReader;
import java.io.File;
import java.io.FileReader;
import java.io.IOException;
import java.util.Locale;

import com.udarmolota.xdroid360.VirtualPadView;

import org.libsdl.app.SDLActivity;

/** SDL entry point for the verified flat extracted game root. */
public final class GameActivity extends SDLActivity {
    static final String GAME_ROOT = "/sdcard/MassEffect1";
    private static native long nativeGetSubmittedFrames();

    private final Handler fpsHandler = new Handler(Looper.getMainLooper());
    private TextView fpsText;
    // 0: hidden, 1: FPS only, 2: FPS plus the current display panel rate.
    private int fpsDisplayMode;
    private long fpsLastFrames = -1;
    private long fpsLastTimeNanos;
    private final Runnable fpsUpdate = new Runnable() {
        @Override public void run() {
            if (fpsText == null || isFinishing() || isDestroyed()) {
                return;
            }
            long now = System.nanoTime();
            long frames = nativeGetSubmittedFrames();
            if (fpsLastFrames >= 0 && now > fpsLastTimeNanos) {
                double fps = (frames - fpsLastFrames) * 1_000_000_000.0 / (now - fpsLastTimeNanos);
                if (fpsDisplayMode == 2) {
                    fpsText.setText(String.format(Locale.US, "FPS: %.0f | Panel: %.0fHz",
                            Math.max(0.0, fps), panelRefreshRate()));
                } else {
                    fpsText.setText(String.format(Locale.US, "FPS: %.0f", Math.max(0.0, fps)));
                }
            }
            fpsLastFrames = frames;
            fpsLastTimeNanos = now;
            fpsHandler.postDelayed(this, 500);
        }
    };

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        fpsDisplayMode = readFpsDisplayMode();
        if (mLayout != null) {
            mLayout.addView(new VirtualPadView(this), new ViewGroup.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
            if (fpsDisplayMode != 0) {
                addFpsOverlay();
            }
        }
    }

    private int readFpsDisplayMode() {
        try (BufferedReader reader = new BufferedReader(
                new FileReader(new File(GAME_ROOT, "commandline.txt")))) {
            String line;
            while ((line = reader.readLine()) != null) {
                String[] tokens = line.split("\\s+");
                for (int i = 0; i < tokens.length; i++) {
                    String token = tokens[i];
                    if ("-showfps".equals(token)) {
                        // Bare -showfps is the compact FPS-only form. A following 2
                        // requests the optional panel-rate field; 0 disables it.
                        if (i + 1 < tokens.length && !tokens[i + 1].startsWith("-")) {
                            return normalizeFpsDisplayMode(tokens[i + 1]);
                        }
                        return 1;
                    }
                    if (token.startsWith("-showfps=")) {
                        return normalizeFpsDisplayMode(token.substring("-showfps=".length()));
                    }
                }
            }
        } catch (IOException | SecurityException ignored) {
            // StorageGateActivity normally guarantees this file is readable. Keep the
            // overlay disabled if a user removes it while the activity is starting.
        }
        return 0;
    }

    private int normalizeFpsDisplayMode(String value) {
        try {
            int mode = Integer.parseInt(value);
            return mode == 0 ? 0 : mode == 2 ? 2 : 1;
        } catch (NumberFormatException ignored) {
            return 1;
        }
    }

    private void addFpsOverlay() {
        fpsText = new TextView(this);
        fpsText.setText(fpsDisplayMode == 2 ? "FPS: -- | Panel: --Hz" : "FPS: --");
        fpsText.setTextColor(Color.WHITE);
        fpsText.setTextSize(14);
        fpsText.setGravity(Gravity.CENTER);
        fpsText.setBackgroundColor(Color.argb(160, 0, 0, 0));
        float density = getResources().getDisplayMetrics().density;
        int horizontal = Math.round(8 * density);
        int vertical = Math.round(4 * density);
        fpsText.setPadding(horizontal, vertical, horizontal, vertical);
        fpsText.setClickable(false);
        fpsText.setFocusable(false);
        fpsText.setImportantForAccessibility(TextView.IMPORTANT_FOR_ACCESSIBILITY_NO);

        RelativeLayout.LayoutParams params = new RelativeLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        params.addRule(RelativeLayout.ALIGN_PARENT_TOP);
        params.addRule(RelativeLayout.CENTER_HORIZONTAL);
        params.topMargin = Math.round(12 * density);
        mLayout.addView(fpsText, params);
    }

    @Override
    protected void onResume() {
        super.onResume();
        if (fpsText == null) {
            return;
        }
        fpsLastFrames = -1;
        fpsHandler.removeCallbacks(fpsUpdate);
        fpsHandler.post(fpsUpdate);
    }

    @Override
    protected void onPause() {
        fpsHandler.removeCallbacks(fpsUpdate);
        super.onPause();
    }

    private float panelRefreshRate() {
        try {
            return getWindowManager().getDefaultDisplay().getRefreshRate();
        } catch (RuntimeException ignored) {
            return 0.0f;
        }
    }

    @Override
    protected String[] getLibraries() {
        return new String[] {"SDL3", "game"};
    }

    @Override
    protected String[] getArguments() {
        // The explicit switch preserves the existing positional install-root protocol for the
        // launcher while selecting the standalone flat-root layout in app_main.cpp.
        return new String[] {"--flat-game-root", GAME_ROOT};
    }
}
