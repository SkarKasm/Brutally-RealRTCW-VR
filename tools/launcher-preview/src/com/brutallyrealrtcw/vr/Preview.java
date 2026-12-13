// Draws the Quest launcher (android/.../LauncherScene.java) on a PC, through the stand-ins in
// shim/, into PNG files: a check of its look without a headset. See README.txt.
package com.brutallyrealrtcw.vr;

import java.io.File;
import java.io.FileInputStream;
import java.io.IOException;
import java.io.InputStream;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import javax.imageio.ImageIO;

import android.graphics.Bitmap;
import android.graphics.Canvas;

public class Preview {
	static final class Host implements LauncherScene.Host {
		final File art; final Map<String, String> prefs = new HashMap<>();
		final List<String> log = new ArrayList<>();
		Host(File art) { this.art = art; }
		public InputStream openArt(String name) throws IOException { return new FileInputStream(new File(art, name)); }
		public String getPref(String k, String d) { return prefs.getOrDefault(k, d); }
		public void putPref(String k, String v) { prefs.put(k, v); }
		public void play(String[] args) { log.add("play " + String.join(" ", args)); }
		public void askJoinAddress(String cur) { log.add("askJoinAddress " + cur); }
		public void editExtraCommands(String cur) { log.add("editExtra " + cur); }
		public void requestStorage() { log.add("requestStorage"); }
		public void quit() { log.add("quit"); }
		public void musicChanged(boolean on) { log.add("music " + on); }
		LauncherScene scene;
		public void wantShot(LauncherScene.Addon a) { log.add("shot " + a.dir); scene.loadShot(a); }
	}

	static File out;
	static void shot(LauncherScene s, int w, int h, String name) throws IOException {
		Bitmap b = Bitmap.createBitmap(w, h, Bitmap.Config.ARGB_8888);
		Canvas c = new Canvas(b);
		s.draw(c, 1000);
		ImageIO.write(b.awt(), "png", new File(out, name));
		System.out.println("wrote " + name);
	}
	static void settle(LauncherScene s) { for (int i = 0; i < 90; i++) s.tick(1 / 60f); }
	static LauncherScene scene(Host host, File data, boolean storage, int w, int h) throws IOException {
		LauncherScene s = new LauncherScene(host, data);
		s.setViewSize(w, h);
		host.scene = s;                       // level shots load as add-ons are shown, as on the headset
		s.rescan(storage);
		settle(s);
		return s;
	}
	// a pointer at canvas coordinates (1280x720), in view pixels
	static void at(LauncherScene s, int w, int h, float x, float y) {
		float k = Math.min(w / 1280f, h / 720f);
		s.pointer(Math.round((w - 1280 * k) / 2) + x * k, Math.round((h - 720 * k) / 2) + y * k);
	}

	public static void main(String[] a) throws Exception {
		File art = new File(a[0]), data = new File(a[1]), empty = new File(a[2]);
		out = new File(a[3]); out.mkdirs();
		int W = 1280, H = 720;
		Host host = new Host(art);

		LauncherScene s = scene(host, data, true, W, H);
		shot(s, W, H, "01-main.png");

		at(s, W, H, 200, 222); settle(s);          // Cursed Sands
		shot(s, W, H, "02-hover-cursed-sands.png");

		s.leave(); s.debugSelect("item", 5); settle(s);
		shot(s, W, H, "03-host-card.png");

		s.debugSelect("panel-settings", 0); settle(s);
		shot(s, W, H, "04-settings.png");

		s.debugSelect("panel-addons", 0); settle(s); settle(s);
		shot(s, W, H, "05-addons.png");
		at(s, W, H, 900, 295); settle(s);         // hover Capuzzo, which has its own level shots
		shot(s, W, H, "06-addons-hover.png");

		s.leave(); s.debugSelect("panel-help", 0); settle(s);
		shot(s, W, H, "07-help.png");

		// clicks: pick Add-ons, then an add-on, then PLAY
		s.back(); at(s, W, H, 200, 324); s.click(); settle(s);
		at(s, W, H, 900, 300); s.click(); settle(s);
		at(s, W, H, 1100, 630); s.click();
		System.out.println("after PLAY on add-on: " + host.log);

		LauncherScene n = scene(new Host(art), empty, false, W, H);
		shot(n, W, H, "08-no-access.png");
		n.rescan(true); settle(n);
		at(n, W, H, 1100, 630); n.click(); settle(n);
		shot(n, W, H, "09-no-files-error.png");

		LauncherScene t = scene(new Host(art), data, true, 1500, 1000);
		shot(t, 1500, 1000, "10-other-panel-size.png");
		System.out.println("state " + s.debugState());
	}
}
