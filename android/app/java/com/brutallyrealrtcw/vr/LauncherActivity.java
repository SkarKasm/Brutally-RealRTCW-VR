// Brutally RealRTCW VR for Quest: the launcher panel, the headset version of the PC launcher
// ("Brutally RealRTCW VR.exe"). LauncherScene draws it and knows what each entry does; this
// activity gives it the panel, the controller's pointer, the music, the settings storage and
// the dialogs. Pick what to play; the game then starts in VR.
// GPL v3 or later, like the rest of RealRTCW-VR.
package com.brutallyrealrtcw.vr;

import android.app.Activity;
import android.app.ActivityOptions;
import android.app.AlertDialog;
import android.content.Context;
import android.content.ContextWrapper;
import android.content.Intent;
import android.content.SharedPreferences;
import android.graphics.Canvas;
import android.graphics.Color;
import android.hardware.display.DisplayManager;
import android.media.MediaPlayer;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Environment;
import android.os.SystemClock;
import android.provider.Settings;
import android.text.InputType;
import android.util.Log;
import android.view.Display;
import android.view.Gravity;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.View;
import android.view.WindowManager;
import android.widget.Button;
import android.widget.EditText;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Enumeration;
import java.util.Locale;
import java.util.zip.ZipEntry;
import java.util.zip.ZipFile;

public class LauncherActivity extends Activity implements LauncherScene.Host {
	static final String DATA_DIR = "/sdcard/BrutallyRealRTCW";
	private static final String TAG = "BRRTCW";

	private LauncherScene scene;
	private SharedPreferences prefs;
	private boolean resumed;

	@Override
	protected void onCreate(Bundle saved) {
		super.onCreate(saved);
		prefs = getSharedPreferences("launcher", MODE_PRIVATE);
		try {
			LauncherScene.setVersion(getPackageManager().getPackageInfo(getPackageName(), 0).versionName);
		} catch (Throwable t) {
			Log.w(TAG, "no version name", t);
		}
		try {
			scene = new LauncherScene(this, new File(DATA_DIR));
			scene.rescan(haveStorage());
			setContentView(new LauncherView(this));
		} catch (Throwable t) {
			// the plain launcher, so the game can still be started
			Log.e(TAG, "launcher art failed, using the plain launcher", t);
			scene = null;
			buildSimple();
		}
	}

	@Override
	protected void onResume() {
		super.onResume();
		resumed = true;
		boolean storage = haveStorage();
		if (storage) new File(DATA_DIR).mkdirs();
		if (scene != null) {
			scene.rescan(storage);
			musicChanged(scene.musicOn());
		} else updateStatus();
	}

	@Override
	protected void onPause() {
		super.onPause();
		resumed = false;
		if (music != null && music.isPlaying()) music.pause();
	}

	@Override
	protected void onDestroy() {
		super.onDestroy();
		if (music != null) { music.release(); music = null; }
		shots.shutdownNow();
	}

	// if drawing or a click ever fails, the plain launcher takes over so the game can still start
	private void fallBack(Throwable t) {
		Log.e(TAG, "launcher failed, using the plain launcher", t);
		if (scene == null) return;
		scene = null;
		buildSimple();
		updateStatus();
	}

	// the add-ons' level shots, read from their pk3s one at a time when first shown
	private final java.util.concurrent.ExecutorService shots = java.util.concurrent.Executors.newSingleThreadExecutor();

	@Override
	public void wantShot(LauncherScene.Addon a) {
		final LauncherScene sc = scene;
		if (sc != null) shots.execute(() -> sc.loadShot(a));
	}

	@Override
	public void onBackPressed() {
		if (scene != null && scene.back()) return;
		super.onBackPressed();
	}

	private boolean haveStorage() {
		return Build.VERSION.SDK_INT < 30 || Environment.isExternalStorageManager();
	}

	// ------------------------------------------------------------ the panel
	private final class LauncherView extends View {
		private long last;
		private float downY, lastY;
		private boolean dragging;

		LauncherView(Context c) {
			super(c);
			setFocusable(true);
			setFocusableInTouchMode(true);
			setBackgroundColor(Color.BLACK);
		}

		@Override
		protected void onSizeChanged(int w, int h, int ow, int oh) {
			if (scene != null) scene.setViewSize(w, h);
		}

		@Override
		protected void onDraw(Canvas c) {
			if (scene == null) return;
			long now = SystemClock.uptimeMillis();
			float dt = last == 0 ? 0 : Math.min(0.1f, (now - last) / 1000f);
			last = now;
			try {
				scene.tick(dt);
				scene.draw(c, now);
			} catch (Throwable t) {
				post(() -> fallBack(t));
				return;
			}
			postInvalidateOnAnimation();
		}

		private boolean safely(Runnable r) {
			if (scene == null) return false;
			try {
				r.run();
			} catch (Throwable t) {
				post(() -> fallBack(t));
			}
			return true;
		}

		// the controller's ray: hovering moves the highlight, the trigger clicks
		@Override
		public boolean onHoverEvent(MotionEvent e) {
			switch (e.getActionMasked()) {
			case MotionEvent.ACTION_HOVER_ENTER:
			case MotionEvent.ACTION_HOVER_MOVE:
				return safely(() -> scene.pointer(e.getX(), e.getY()));
			case MotionEvent.ACTION_HOVER_EXIT:
				return safely(() -> scene.leave());
			default:
				return super.onHoverEvent(e);
			}
		}

		@Override
		public boolean onTouchEvent(MotionEvent e) {
			switch (e.getActionMasked()) {
			case MotionEvent.ACTION_DOWN:
				downY = lastY = e.getY();
				dragging = false;
				return safely(() -> scene.pointer(e.getX(), e.getY()));
			case MotionEvent.ACTION_MOVE:
				if (Math.abs(e.getY() - downY) > 16 * getResources().getDisplayMetrics().density) dragging = true;
				if (dragging) {
					final float dy = lastY - e.getY();
					lastY = e.getY();
					return safely(() -> scene.scrollBy(dy));
				}
				return true;
			case MotionEvent.ACTION_UP: {
				final boolean click = !dragging, finger = e.getToolType(0) == MotionEvent.TOOL_TYPE_FINGER;
				final float x = e.getX(), y = e.getY();
				dragging = false;
				return safely(() -> {
					if (click) { scene.pointer(x, y); scene.click(); }
					if (finger && scene != null) scene.leave();
				});
			}
			case MotionEvent.ACTION_CANCEL:
				dragging = false;
				return true;
			default:
				return super.onTouchEvent(e);
			}
		}

		// the thumbstick scrolls the open page
		@Override
		public boolean onGenericMotionEvent(MotionEvent e) {
			if (e.getActionMasked() == MotionEvent.ACTION_SCROLL) {
				final float v = e.getAxisValue(MotionEvent.AXIS_VSCROLL);
				return safely(() -> scene.scrollBy(-v * 60 * scene.scale()));
			}
			return super.onGenericMotionEvent(e);
		}

		@Override
		public boolean onKeyDown(int code, KeyEvent e) {
			if (code == KeyEvent.KEYCODE_BACK || code == KeyEvent.KEYCODE_ESCAPE || code == KeyEvent.KEYCODE_BUTTON_B) {
				if (scene != null && scene.back()) return true;
			}
			return super.onKeyDown(code, e);
		}
	}

	// ------------------------------------------------------------ LauncherScene.Host
	@Override
	public InputStream openArt(String name) throws IOException {
		return getAssets().open("launcher/" + name);
	}

	@Override
	public String getPref(String key, String def) {
		return prefs.getString(key, def);
	}

	@Override
	public void putPref(String key, String value) {
		prefs.edit().putString(key, value).apply();
	}

	@Override
	public void play(String[] args) {
		// ask every time: seated or standing changes the player's height in the game
		final int current = scene != null ? scene.stancePick() : 0;   // 0 keep, 1 standing, 2 seated
		AlertDialog.Builder b = new AlertDialog.Builder(this, android.R.style.Theme_DeviceDefault_Dialog_Alert)
			.setTitle("How are you playing?")
			.setMessage(current == 2 ? "Last time: seated." : current == 1 ? "Last time: standing." : "Seated raises you to a standing height in the game.")
			.setPositiveButton("Standing", (dlg, w) -> startWithStance(args, 1))
			.setNegativeButton("Seated", (dlg, w) -> startWithStance(args, 2))
			.setNeutralButton("Cancel", null);
		b.show();
	}

	private void startWithStance(String[] args, int pick) {
		java.util.ArrayList<String> a = new java.util.ArrayList<>();
		for (int i = 0; i < args.length; i++) {
			if (i + 2 < args.length && args[i].equals("+set") && args[i + 1].equalsIgnoreCase("vr_seated")) { i += 2; continue; }
			a.add(args[i]);
		}
		a.add("+set"); a.add("vr_seated"); a.add(pick == 2 ? "1" : "0");
		if (scene != null) scene.setStancePick(pick);
		start(a.toArray(new String[0]));
	}

	@Override
	public void askJoinAddress(String current) {
		EditText edit = new EditText(this);
		edit.setInputType(InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_VARIATION_URI);
		edit.setHint("192.168.1.20");
		edit.setText(current);
		edit.setSelectAllOnFocus(true);
		AlertDialog d = new AlertDialog.Builder(this, android.R.style.Theme_DeviceDefault_Dialog_Alert)
			.setTitle("Your friend's address")
			.setMessage("The address your friend sees under Host RealRTCW Campaign in their launcher.")
			.setView(edit)
			.setPositiveButton("Join", (dlg, w) -> { if (scene != null) scene.joinAddress(edit.getText().toString()); })
			.setNegativeButton("Cancel", null)
			.create();
		d.getWindow().setSoftInputMode(WindowManager.LayoutParams.SOFT_INPUT_STATE_VISIBLE);
		d.show();
	}

	@Override
	public void editExtraCommands(String current) {
		EditText edit = new EditText(this);
		edit.setInputType(InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS);
		edit.setHint("+set g_voxelGore 1");
		edit.setText(current);
		new AlertDialog.Builder(this, android.R.style.Theme_DeviceDefault_Dialog_Alert)
			.setTitle("Extra console commands")
			.setMessage("Added to the game's command line each time it starts, for example +set g_voxelGore 1")
			.setView(edit)
			.setPositiveButton("OK", (dlg, w) -> { if (scene != null) scene.setExtraCommands(edit.getText().toString()); })
			.setNeutralButton("Clear", (dlg, w) -> { if (scene != null) scene.setExtraCommands(""); })
			.setNegativeButton("Cancel", null)
			.show();
	}

	@Override
	public void requestStorage() {
		try {
			startActivity(new Intent(Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION,
				Uri.parse("package:" + getPackageName())));
		} catch (Exception e) {
			startActivity(new Intent(Settings.ACTION_MANAGE_ALL_FILES_ACCESS_PERMISSION));
		}
	}

	@Override
	public void quit() {
		finish();
	}

	// ------------------------------------------------------------ music: RealRTCW's own menu theme, read from its pk3s
	private MediaPlayer music;
	private boolean musicWanted, musicLoading, musicMissing;

	@Override
	public void musicChanged(boolean on) {
		musicWanted = on;
		if (!on) {
			if (music != null && music.isPlaying()) music.pause();
			return;
		}
		if (music != null) {
			if (resumed && !music.isPlaying()) music.start();
			return;
		}
		if (musicLoading || musicMissing || !haveStorage()) return;
		musicLoading = true;
		new Thread(() -> {
			File f = extractTheme();
			runOnUiThread(() -> {
				musicLoading = false;
				if (f == null) { musicMissing = true; return; }
				try {
					MediaPlayer m = new MediaPlayer();
					m.setDataSource(f.getPath());
					m.setLooping(true);
					m.prepare();
					music = m;
					if (musicWanted && resumed) music.start();
				} catch (Exception e) {
					Log.w(TAG, "launcher music: " + e);
					musicMissing = true;
				}
			});
		}, "launcher-music").start();
	}

	// like the game: the pk3 that sorts last wins
	private File extractTheme() {
		File main = new File(DATA_DIR, "Main");
		if (!main.isDirectory()) main = new File(DATA_DIR, "main");
		String[] names = main.list();
		if (names == null) return null;
		Arrays.sort(names, String.CASE_INSENSITIVE_ORDER);
		for (int i = names.length - 1; i >= 0; i--) {
			if (!names[i].toLowerCase(Locale.ROOT).endsWith(".pk3")) continue;
			try (ZipFile z = new ZipFile(new File(main, names[i]))) {
				ZipEntry e = z.getEntry("sound/music/l_theme.wav");
				if (e == null) {
					for (Enumeration<? extends ZipEntry> it = z.entries(); it.hasMoreElements(); ) {
						ZipEntry x = it.nextElement();
						if (x.getName().equalsIgnoreCase("sound/music/l_theme.wav")) { e = x; break; }
					}
				}
				if (e == null) continue;
				File out = new File(getCacheDir(), "l_theme.wav");
				if (out.length() == e.getSize()) return out;
				try (InputStream in = z.getInputStream(e); OutputStream o = new FileOutputStream(out)) {
					byte[] b = new byte[65536]; int n;
					while ((n = in.read(b)) > 0) o.write(b, 0, n);
				}
				return out;
			} catch (IOException ex) {
				// not a readable pk3
			}
		}
		return null;
	}

	// ------------------------------------------------------------ starting the game
	private void start(String[] args) {
		Intent intent = new Intent(this, GameActivity.class);
		intent.putExtra(GameActivity.EXTRA_ARGS, args);
		intent.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_CLEAR_TASK
			| Intent.FLAG_ACTIVITY_CLEAR_TOP | Intent.FLAG_ACTIVITY_SINGLE_TOP);

		// open on the headset's main display, out of the 2D panel (Meta's hybrid app pattern)
		ActivityOptions options = ActivityOptions.makeBasic();
		DisplayManager dm = (DisplayManager) getSystemService(Context.DISPLAY_SERVICE);
		if (dm != null && dm.getDisplay(Display.DEFAULT_DISPLAY) != null) {
			options.setLaunchDisplayId(Display.DEFAULT_DISPLAY);
		}
		Context ctx = this;
		if (ctx instanceof ContextWrapper && ((ContextWrapper) ctx).getBaseContext() != null) {
			ctx = ((ContextWrapper) ctx).getBaseContext();
		}
		if (music != null && music.isPlaying()) music.pause();
		ctx.startActivity(intent, options.toBundle());
		finish();
	}

	// ------------------------------------------------------------ the plain launcher (if the art can't load)
	private LinearLayout list;
	private EditText joinAddress, extraArgs;
	private TextView status;

	private void buildSimple() {
		ScrollView scroll = new ScrollView(this);
		list = new LinearLayout(this);
		list.setOrientation(LinearLayout.VERTICAL);
		list.setPadding(48, 32, 48, 32);
		scroll.addView(list);

		TextView title = new TextView(this);
		title.setText("Brutally RealRTCW VR");
		title.setTextSize(28);
		title.setGravity(Gravity.CENTER_HORIZONTAL);
		list.addView(title);

		status = new TextView(this);
		status.setPadding(0, 16, 0, 16);
		list.addView(status);

		heading("SINGLE PLAYER");
		game("RealRTCW campaign", new String[] {});
		game("Cursed Sands campaign", new String[] { "+set", "fs_game", "EE" });
		game("Enemy Territory single player", new String[] { "+set", "fs_game", "ET" });
		game("The Dark Army: Uprising", new String[] { "+set", "fs_game", "TDA" });

		heading("CO-OP (same Wi-Fi, or port 27960 open on the host's router)");
		game("Host the RealRTCW campaign (then start a NEW GAME)", new String[] { "+set", "g_spCoop", "1" });
		game("Host the Cursed Sands campaign (then start a NEW GAME)", new String[] { "+set", "fs_game", "EE", "+set", "g_spCoop", "1" });
		joinAddress = new EditText(this);
		joinAddress.setHint("Host's IP address, e.g. 192.168.1.20");
		joinAddress.setInputType(InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_VARIATION_URI);
		joinAddress.setText(prefs.getString("join", ""));
		list.addView(joinAddress);
		Button join = new Button(this);
		join.setText("Join a friend who is hosting");
		join.setOnClickListener(v -> {
			String ip = joinAddress.getText().toString().trim();
			if (ip.isEmpty()) {
				status.setText("Type the host's IP address first.");
				return;
			}
			prefs.edit().putString("join", ip).apply();
			startSimple(new String[] { "+set", "g_spCoop", "1", "+connect", ip });
		});
		list.addView(join);

		heading("ADVANCED");
		extraArgs = new EditText(this);
		extraArgs.setHint("Extra console commands, e.g. +set vr_goreLite 1");
		extraArgs.setText(prefs.getString("extra", ""));
		list.addView(extraArgs);

		setContentView(scroll);
	}

	private void heading(String text) {
		TextView t = new TextView(this);
		t.setText(text);
		t.setTextSize(16);
		t.setPadding(0, 32, 0, 8);
		list.addView(t);
	}

	private void game(String label, String[] args) {
		Button b = new Button(this);
		b.setText(label);
		b.setOnClickListener(v -> startSimple(args));
		list.addView(b);
	}

	private void updateStatus() {
		if (status == null) return;
		if (!haveStorage()) {
			status.setText("Allow \"access to all files\" so the game can read the RealRTCW files you copy to "
				+ DATA_DIR + ". Tap here to open the setting.");
			status.setTextColor(Color.YELLOW);
			status.setOnClickListener(v -> requestStorage());
			return;
		}
		status.setOnClickListener(null);
		File main = new File(DATA_DIR, "Main");
		if (!main.isDirectory() && !new File(DATA_DIR, "main").isDirectory()) {
			status.setText("Copy RealRTCW's \"Main\" folder (and EE, ET, TDA if you have them) from your PC's "
				+ "RealRTCW folder to " + DATA_DIR + " on the headset, then come back.");
			status.setTextColor(Color.YELLOW);
		} else if (!new File(main.isDirectory() ? main : new File(DATA_DIR, "main"), "pak0.pk3").exists()) {
			status.setText("RealRTCW's files are there, but not the original game's paks. Copy pak0.pk3 and "
				+ "sp_pak1.pk3 to sp_pak4.pk3 from your PC's \"Return to Castle Wolfenstein\\Main\" folder into "
				+ DATA_DIR + "/Main.");
			status.setTextColor(Color.YELLOW);
		} else {
			status.setText("Game files found in " + DATA_DIR + ".");
			status.setTextColor(Color.GREEN);
		}
	}

	private void startSimple(String[] args) {
		ArrayList<String> all = new ArrayList<>(Arrays.asList(args));
		String extra = extraArgs != null ? extraArgs.getText().toString().trim() : "";
		prefs.edit().putString("extra", extra).apply();
		if (!extra.isEmpty()) all.addAll(Arrays.asList(extra.split("\\s+")));
		start(all.toArray(new String[0]));
	}
}
