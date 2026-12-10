// Brutally RealRTCW VR for Quest: the game itself (SDL runs libmain.so, the engine).
// GPL v3 or later, like the rest of RealRTCW-VR.
package com.brutallyrealrtcw.vr;

import org.libsdl.app.SDLActivity;

public class GameActivity extends SDLActivity {
	public static final String EXTRA_ARGS = "com.brutallyrealrtcw.vr.ARGS";

	@Override
	protected String[] getLibraries() {
		return new String[] { "c++_shared", "SDL3", "gl4es", "avutil", "swresample", "swscale", "avcodec", "avformat", "main" };
	}

	@Override
	protected String[] getArguments() {
		String[] args = getIntent() != null ? getIntent().getStringArrayExtra(EXTRA_ARGS) : null;
		return args != null ? args : new String[0];
	}
}
