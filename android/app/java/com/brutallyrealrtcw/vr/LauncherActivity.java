// Brutally RealRTCW VR for Quest: the launcher panel, the headset version of
// "Brutally RealRTCW VR.cmd". Pick what to play; the game then starts in VR.
// GPL v3 or later, like the rest of RealRTCW-VR.
package com.brutallyrealrtcw.vr;

import android.app.Activity;
import android.app.ActivityOptions;
import android.content.Context;
import android.content.ContextWrapper;
import android.content.Intent;
import android.content.SharedPreferences;
import android.graphics.Color;
import android.hardware.display.DisplayManager;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Environment;
import android.provider.Settings;
import android.text.InputType;
import android.view.Display;
import android.view.Gravity;
import android.view.View;
import android.widget.Button;
import android.widget.EditText;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;

import java.io.File;
import java.util.ArrayList;
import java.util.Arrays;

public class LauncherActivity extends Activity {
	static final String DATA_DIR = "/sdcard/BrutallyRealRTCW";

	private LinearLayout list;
	private EditText joinAddress, extraArgs;
	private TextView status;

	@Override
	protected void onCreate(Bundle saved) {
		super.onCreate(saved);
		build();
	}

	@Override
	protected void onResume() {
		super.onResume();
		updateStatus();
	}

	private void build() {
		SharedPreferences prefs = getPreferences(MODE_PRIVATE);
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
			getPreferences(MODE_PRIVATE).edit().putString("join", ip).apply();
			start(new String[] { "+set", "g_spCoop", "1", "+connect", ip });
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
		b.setOnClickListener(v -> start(args));
		list.addView(b);
	}

	private boolean haveStorage() {
		return Build.VERSION.SDK_INT < 30 || Environment.isExternalStorageManager();
	}

	private void updateStatus() {
		if (!haveStorage()) {
			status.setText("Allow \"access to all files\" so the game can read the RealRTCW files you copy to "
				+ DATA_DIR + ". Tap here to open the setting.");
			status.setTextColor(Color.YELLOW);
			status.setOnClickListener(v -> {
				try {
					startActivity(new Intent(Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION,
						Uri.parse("package:" + getPackageName())));
				} catch (Exception e) {
					startActivity(new Intent(Settings.ACTION_MANAGE_ALL_FILES_ACCESS_PERMISSION));
				}
			});
			return;
		}
		status.setOnClickListener(null);
		File main = new File(DATA_DIR, "Main");
		if (!main.isDirectory() && !new File(DATA_DIR, "main").isDirectory()) {
			new File(DATA_DIR).mkdirs();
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

	private void start(String[] args) {
		ArrayList<String> all = new ArrayList<>(Arrays.asList(args));
		String extra = extraArgs != null ? extraArgs.getText().toString().trim() : "";
		getPreferences(MODE_PRIVATE).edit().putString("extra", extra).apply();
		if (!extra.isEmpty()) {
			all.addAll(Arrays.asList(extra.split("\\s+")));
		}

		Intent intent = new Intent(this, GameActivity.class);
		intent.putExtra(GameActivity.EXTRA_ARGS, all.toArray(new String[0]));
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
		ctx.startActivity(intent, options.toBundle());
		finish();
	}
}
