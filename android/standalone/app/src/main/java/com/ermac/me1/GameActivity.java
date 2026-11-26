package com.ermac.me1;

import android.os.Bundle;
import android.view.ViewGroup;

import com.udarmolota.xdroid360.VirtualPadView;

import org.libsdl.app.SDLActivity;

/** SDL entry point for the verified flat extracted game root. */
public final class GameActivity extends SDLActivity {
    static final String GAME_ROOT = "/sdcard/MassEffect1";

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        if (mLayout != null) {
            mLayout.addView(new VirtualPadView(this), new ViewGroup.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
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
