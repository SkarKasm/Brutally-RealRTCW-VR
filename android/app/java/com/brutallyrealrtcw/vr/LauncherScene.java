// Brutally RealRTCW VR for Quest: the launcher's look and behaviour, ported from the PC
// launcher (misc/launcher/launcher.cpp). RealRTCW's own menu art and font, drawn on a
// 1280x720 canvas scaled to the panel. Uses only android.graphics and java.*, so
// tools/launcher-preview can draw it on a PC as well. GPL v3 or later.
package com.brutallyrealrtcw.vr;

import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.ColorMatrix;
import android.graphics.ColorMatrixColorFilter;
import android.graphics.LinearGradient;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.Rect;
import android.graphics.RectF;
import android.graphics.Shader;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.IOException;
import java.io.InputStream;
import java.net.Inet4Address;
import java.net.InetAddress;
import java.net.NetworkInterface;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collections;
import java.util.Enumeration;
import java.util.HashMap;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.Random;
import java.util.zip.ZipEntry;
import java.util.zip.ZipFile;

final class LauncherScene {
	static final int CW = 1280, CH = 720;
	// the version shown in the corner: the APK's own (AndroidManifest versionName), set by
	// LauncherActivity, so it can't be left behind when the version goes up
	static String BUILD = "Quest build";

	static void setVersion(String versionName) {
		if (versionName == null || versionName.isEmpty()) return;
		String v = versionName, kind = "";
		int dash = v.indexOf('-');
		if (dash > 0) {
			if (v.contains("test")) kind = " (test)";
			v = v.substring(0, dash);
		}
		BUILD = "Quest build " + v + kind;
	}

	/** What the scene needs from the platform. */
	interface Host {
		InputStream openArt(String name) throws IOException;   // misc/launcher/res/<name>
		String getPref(String key, String def);
		void putPref(String key, String value);
		void play(String[] args);                              // start the game with these arguments
		void askJoinAddress(String current);                   // answers with joinAddress()
		void editExtraCommands(String current);                // answers with setExtraCommands()
		void requestStorage();
		void quit();
		void musicChanged(boolean on);
		void wantShot(Addon a);                                // call loadShot(a), off the UI thread
	}

	private final Host host;
	private final File dataDir;

	// ------------------------------------------------------------ what is on the headset
	private boolean haveStorage = true, haveMain, havePak0, haveEE, haveET, haveTDA;
	static final class Addon {
		final String dir, name;
		volatile Bitmap shot;          // its level shot, once loadShot() has read it
		volatile boolean shotTried;
		boolean shotAsked;             // UI thread: wantShot() was called
		Addon(String dir, String name) { this.dir = dir; this.name = name; }
	}
	private final List<Addon> addons = new ArrayList<>();
	private String ip = "";
	// folders that are not add-ons: the base game, the ones with entries of their own, the
	// settings folder, and PC-only parts of RealRTCW
	private static final List<String> NOT_ADDONS = Arrays.asList(
		"main", "game", "ee", "et", "tda", "coop", "coopmain", "coop_ee", "mp", "sdk", "video");

	// ------------------------------------------------------------ settings
	static final class Setting {
		final String key, label, cvar;
		final String[] names, values;
		int pick;
		Setting(String key, String label, String cvar, String[] names, String[] values) {
			this.key = key; this.label = label; this.cvar = cvar; this.names = names; this.values = values;
		}
	}
	private final Setting[] settings = {
		new Setting("gore", "Gore detail", "vr_goreLite", new String[] { "Keep", "High", "Medium", "Low" }, new String[] { "", "0", "1", "2" }),
		new Setting("turn", "Turning", "vr_snapTurn", new String[] { "Keep", "Snap 45", "Snap 30", "Smooth" }, new String[] { "", "45", "30", "0" }),
		new Setting("stance", "Play stance", "vr_seated", new String[] { "Keep", "Standing", "Seated" }, new String[] { "", "0", "1" }),
		new Setting("move", "Moving", "vr_teleport", new String[] { "Keep", "Thumbstick", "Teleport" }, new String[] { "", "0", "1" }),
		new Setting("sights", "Shots follow the sights", "vr_sightShots", new String[] { "Keep", "On", "Off" }, new String[] { "", "1", "0" }),
		new Setting("music", "Launcher music", null, new String[] { "On", "Off" }, new String[] { "1", "0" }),
	};
	private String extra = "", joinIp = "";

	// ------------------------------------------------------------ menu
	enum Act { SP, EE, ET, TDA, ADDONS, HOST, HOST_EE, JOIN, SETTINGS, HELP, QUIT }
	private static boolean playable(Act a) { return a.ordinal() <= Act.JOIN.ordinal(); }
	static final int BG_MAIN = 0, BG_CASTLE = 1, BG_CHATEAU = 2, BG_CHURCH = 3, BG_CRYPT = 4, BG_ESCAPE = 5,
		BG_FOREST = 6, BG_MALTA = 7, BG_VILLAGE = 8, BG_XLABS = 9, BG_COUNT = 10, BG_ADDON = 10;
	private static final String[] BG_FILES = { "bg.jpg", "ls_castle.jpg", "ls_chateau.jpg", "ls_church.jpg", "ls_crypt1.jpg",
		"ls_escape1.jpg", "ls_forest.jpg", "ls_malta_1.jpg", "ls_village1.jpg", "ls_xlabs.jpg" };

	static final class Item {
		final String section, label; final Act act; final int bg; final boolean eeLogo; final String title, desc, hint;
		Item(String section, String label, Act act, int bg, boolean eeLogo, String title, String desc, String hint) {
			this.section = section; this.label = label; this.act = act; this.bg = bg; this.eeLogo = eeLogo;
			this.title = title; this.desc = desc; this.hint = hint;
		}
	}
	private final Item[] items = {
		new Item("SINGLE PLAYER", "RealRTCW Campaign", Act.SP, BG_ESCAPE, false, "RealRTCW Campaign",
			"The Return to Castle Wolfenstein campaign as RealRTCW remade it, played in VR on your Quest.", ""),
		new Item(null, "Cursed Sands", Act.EE, BG_MAIN, true, "Cursed Sands",
			"RealRTCW's Cursed Sands campaign.", ""),
		new Item(null, "Enemy Territory", Act.ET, BG_VILLAGE, false, "Enemy Territory",
			"RealRTCW's single player missions on Enemy Territory's maps.", ""),
		new Item(null, "The Dark Army: Uprising", Act.TDA, BG_FOREST, false, "The Dark Army: Uprising",
			"The campaign from RealRTCW's Steam Workshop. Copy its folder from your PC to BrutallyRealRTCW/TDA on the headset.", ""),
		new Item(null, "Add-ons", Act.ADDONS, BG_CASTLE, false, "Add-ons",
			"RealRTCW's add-on campaigns that you copied to the headset.", ""),
		new Item("CO-OP", "Host RealRTCW Campaign", Act.HOST, BG_CHURCH, false, "Host the RealRTCW Campaign",
			"The single player campaign, cutscenes and all, with a friend on another Quest. There is no multiplayer menu in this mode.",
			"In the game: start a NEW GAME. Your friend then picks Join a Friend and types your address"),
		new Item(null, "Host Cursed Sands Campaign", Act.HOST_EE, BG_MAIN, true, "Host the Cursed Sands Campaign",
			"The Cursed Sands single player campaign with a friend on another Quest.",
			"In the game: start a NEW GAME. Your friend then picks Join a Friend and types your address"),
		new Item(null, "Join a Friend", Act.JOIN, BG_XLABS, false, "Join a Friend",
			"Joins a friend who is hosting the RealRTCW or Cursed Sands campaign on another Quest. Start it once your friend is in the game.",
			"Asks for your friend's address"),
		new Item("MORE", "Settings", Act.SETTINGS, BG_CRYPT, false, "Settings",
			"Gore detail, turning, stance and more, set each time the game starts.", ""),
		new Item(null, "How to Play Co-op", Act.HELP, BG_MALTA, false, "How to Play Co-op",
			"Step by step, for the host and the friend.", ""),
		new Item(null, "Quit", Act.QUIT, BG_MAIN, false, "Quit", "", ""),
	};
	private final int nItems = items.length;
	private final RectF[] itemRect = new RectF[nItems];
	private final float[] itemHover = new float[nItems];
	private int hover = -1, selected = 0, selectedAddon = -1;
	private enum Panel { NONE, SETTINGS, HELP, ADDONS }
	private Panel panel = Panel.NONE;
	private float helpScroll, helpMax, addonScroll, addonMax;
	private String toast = ""; private long toastTime;
	private String error = "";
	private long now;

	// hot spots
	private static final int H_NONE = 0, H_ITEM = 1, H_PLAY = 2, H_STORAGE = 3, H_SETTING = 4, H_PANEL_CLOSE = 5, H_ERROR = 6, H_ADDON = 7;
	private int hot = H_NONE, hotIndex = -1;
	private final RectF rPlay = new RectF(994, 602, 994 + 230, 602 + 62);
	private final RectF rPanel = new RectF(600, 112, 600 + 624, 112 + 470);
	private RectF rPanelClose = new RectF(), rStorage = new RectF();
	private final RectF[] rSetting = new RectF[16];
	private final List<RectF> rAddon = new ArrayList<>();
	private final RectF rAddonList = new RectF();

	// ------------------------------------------------------------ art
	private final Bitmap[] bgSrc = new Bitmap[BG_COUNT];
	private Bitmap logo, eeLogo, bar, fontAtlas;
	private int bgCur = BG_MAIN, bgPrev = BG_MAIN; private float bgFade = 1;
	private Addon bgAddonCur, bgAddonPrev;
	private float eeAlpha = 0;

	// view
	private int viewW = CW, viewH = CH;
	private float scale = 1; private int offX, offY;

	LauncherScene(Host host, File dataDir) throws IOException {
		this.host = host;
		this.dataDir = dataDir;
		loadFont(readAll(host.openArt("font.dat")));
		fontAtlas = art("font.png");
		for (int i = 0; i < BG_COUNT; i++) bgSrc[i] = art(BG_FILES[i]);
		logo = art("logo.png"); eeLogo = art("eelogo.png"); bar = art("bar.png");
		if (fontAtlas == null || bar == null || logo == null) throw new IOException("launcher art missing");
		for (Setting s : settings) {
			int v = parseInt(host.getPref("s_" + s.key, "0"));
			if (v >= 0 && v < s.names.length) s.pick = v;
		}
		extra = host.getPref("extra", "");
		joinIp = host.getPref("join", "");
		selected = parseInt(host.getPref("selected", "0"));
		if (selected < 0 || selected >= nItems || !playable(items[selected].act)) selected = 0;
		for (int i = 0; i < embers.length; i++) { embers[i] = new Ember(); spawn(embers[i], true); }
	}

	private Bitmap art(String name) {
		try (InputStream in = host.openArt(name)) {
			return BitmapFactory.decodeStream(in);
		} catch (IOException e) {
			return null;
		}
	}
	private static byte[] readAll(InputStream in) throws IOException {
		try (InputStream i = in) {
			ByteArrayOutputStream o = new ByteArrayOutputStream();
			byte[] b = new byte[16384]; int n;
			while ((n = i.read(b)) > 0) o.write(b, 0, n);
			return o.toByteArray();
		}
	}
	private static int parseInt(String s) {
		try { return Integer.parseInt(s.trim()); } catch (Exception e) { return 0; }
	}

	// ------------------------------------------------------------ files
	private File dir(String name) {
		// the headset's shared storage doesn't care about case, a PC copy might
		File f = new File(dataDir, name);
		if (f.isDirectory()) return f;
		String[] list = dataDir.list();
		if (list != null) for (String n : list) if (n.equalsIgnoreCase(name)) return new File(dataDir, n);
		return f;
	}
	private static boolean hasPk3(File d) {
		String[] l = d.list();
		if (l == null) return false;
		for (String n : l) if (n.toLowerCase(Locale.ROOT).endsWith(".pk3")) return true;
		return false;
	}
	private static boolean hasFile(File d, String name) {
		String[] l = d.list();
		if (l == null) return false;
		for (String n : l) if (n.equalsIgnoreCase(name)) return true;
		return false;
	}

	/** Looks at what is on the headset again (on start, and when the launcher comes back). */
	void rescan(boolean storage) {
		haveStorage = storage;
		File main = dir("Main");
		haveMain = storage && main.isDirectory() && hasPk3(main);
		havePak0 = haveMain && hasFile(main, "pak0.pk3");
		haveEE = storage && hasPk3(dir("EE"));
		haveET = storage && hasPk3(dir("ET"));
		haveTDA = storage && hasFile(dir("TDA"), "tda.pk3");
		String keep = selectedAddon >= 0 && selectedAddon < addons.size() ? addons.get(selectedAddon).dir : host.getPref("addon", "");
		addons.clear();
		String[] list = storage ? dataDir.list() : null;
		if (list != null) {
			for (String n : list) {
				File d = new File(dataDir, n);
				if (!d.isDirectory() || NOT_ADDONS.contains(n.toLowerCase(Locale.ROOT)) || !hasPk3(d)) continue;
				addons.add(new Addon(n, addonName(d)));
			}
		}
		Collections.sort(addons, (a, b) -> a.name.compareToIgnoreCase(b.name));
		selectedAddon = -1;
		for (int i = 0; i < addons.size(); i++) if (addons.get(i).dir.equalsIgnoreCase(keep)) selectedAddon = i;
		if (selectedAddon < 0 && !addons.isEmpty()) selectedAddon = 0;
		ip = localAddress();
	}
	private static String addonName(File d) {
		File desc = new File(d, "description.txt");
		String[] l = d.list();
		if (l != null) for (String n : l) if (n.equalsIgnoreCase("description.txt")) desc = new File(d, n);
		if (desc.isFile() && desc.length() < 4096) {
			try (InputStream in = new FileInputStream(desc)) {
				String s = new String(readAll(in), "ISO-8859-1");
				s = s.replaceAll("\\^.", "").replaceAll("[\\r\\n\\t]+", " ").trim();
				if (s.length() > 40) s = s.substring(0, 40).trim();
				if (!s.isEmpty()) return s;
			} catch (IOException e) {
				// fall back to the folder's name
			}
		}
		return d.getName();
	}
	private static String localAddress() {
		try {
			for (Enumeration<NetworkInterface> e = NetworkInterface.getNetworkInterfaces(); e != null && e.hasMoreElements(); ) {
				NetworkInterface ni = e.nextElement();
				if (!ni.isUp() || ni.isLoopback()) continue;
				for (Enumeration<InetAddress> a = ni.getInetAddresses(); a.hasMoreElements(); ) {
					InetAddress x = a.nextElement();
					if (x instanceof Inet4Address && x.isSiteLocalAddress()) return x.getHostAddress();
				}
			}
		} catch (Exception e) {
			// no network
		}
		return "";
	}

	/** The add-ons found by the last rescan. */
	List<Addon> addonList() { return new ArrayList<>(addons); }
	// level shots are read when an add-on is first shown, and only the last few are kept:
	// a headset can have dozens of add-ons
	private static final int MAX_SHOTS = 6;
	private final ArrayList<Addon> shotsKept = new ArrayList<>();
	private void askShot(Addon a) {
		if (a.shotAsked) return;
		a.shotAsked = true;
		host.wantShot(a);
	}
	private void keepShot(Addon a) {
		shotsKept.remove(a);
		shotsKept.add(a);
		while (shotsKept.size() > MAX_SHOTS) {
			Addon old = shotsKept.remove(0);
			old.shot = null; old.shotTried = false; old.shotAsked = false;   // read again if needed
		}
	}
	/** Reads the add-on's own level shot (levelshots/ui_*.jpg in its pk3s, else any levelshots/*.jpg).
	 *  Slow (opens its pk3s): call it off the UI thread. */
	void loadShot(Addon a) {
		if (a.shotTried) return;
		a.shotTried = true;
		File d = new File(dataDir, a.dir);
		String[] l = d.list();
		if (l == null) return;
		Arrays.sort(l, String.CASE_INSENSITIVE_ORDER);
		Bitmap shot = null;
		for (int pass = 0; pass < 2 && shot == null; pass++) {
			for (int i = l.length - 1; i >= 0 && shot == null; i--) {
				if (!l[i].toLowerCase(Locale.ROOT).endsWith(".pk3")) continue;
				try (ZipFile z = new ZipFile(new File(d, l[i]))) {
					ZipEntry best = null;
					for (Enumeration<? extends ZipEntry> e = z.entries(); e.hasMoreElements(); ) {
						ZipEntry ze = e.nextElement();
						String n = ze.getName().toLowerCase(Locale.ROOT);
						if (!n.startsWith("levelshots/") || !n.endsWith(".jpg")) continue;
						if (pass == 0 && !n.startsWith("levelshots/ui_")) continue;
						if (best == null || ze.getName().compareToIgnoreCase(best.getName()) < 0) best = ze;
					}
					if (best != null) {
						byte[] jpg;
						try (InputStream in = z.getInputStream(best)) { jpg = readAll(in); }
						BitmapFactory.Options o = new BitmapFactory.Options();
						o.inJustDecodeBounds = true;
						BitmapFactory.decodeByteArray(jpg, 0, jpg.length, o);
						o.inJustDecodeBounds = false;
						o.inSampleSize = 1;
						while (o.outWidth / (o.inSampleSize * 2) >= 1280) o.inSampleSize *= 2;
						o.inPreferredConfig = Bitmap.Config.RGB_565;   // a photo: half the memory
						shot = BitmapFactory.decodeByteArray(jpg, 0, jpg.length, o);
					}
				} catch (IOException | RuntimeException e) {
					// not a readable pk3
				}
			}
		}
		a.shot = shot;
	}

	// ------------------------------------------------------------ RealRTCW's menu font
	private static final class Glyph { int top, xSkip, w, h; float s, t, s2, t2; }
	private final Glyph[] glyphs = new Glyph[256];
	private static final int FONT_ATLAS_Y = 112;   // font.png is fontImage_0_24.tga cropped from this row

	private void loadFont(byte[] dat) {
		ByteBuffer b = ByteBuffer.wrap(dat).order(ByteOrder.LITTLE_ENDIAN);
		for (int i = 0; i < 256; i++) {
			Glyph g = new Glyph();
			int o = i * 80;   // Quake 3's glyphInfo_t
			if (dat.length >= o + 44) {
				g.top = b.getInt(o + 4); g.xSkip = b.getInt(o + 16); g.w = b.getInt(o + 20); g.h = b.getInt(o + 24);
				g.s = b.getFloat(o + 28); g.t = b.getFloat(o + 32); g.s2 = b.getFloat(o + 36); g.t2 = b.getFloat(o + 40);
			}
			glyphs[i] = g;
		}
	}
	private Glyph glyph(char c) { return glyphs[c < 256 ? c : '?']; }
	float textWidth(String s, float size) {
		float w = 0, k = size / 64f;
		for (int i = 0; i < s.length(); i++) w += glyph(s.charAt(i)).xSkip * k;
		return w;
	}
	// strings are rendered once into a cache at the panel's pixel scale
	private final LinkedHashMap<String, Bitmap> textCache = new LinkedHashMap<String, Bitmap>(64, 0.75f, true) {
		@Override
		protected boolean removeEldestEntry(Map.Entry<String, Bitmap> e) { return size() > 500; }
	};
	private Bitmap textBitmap(String s, float size, int col) {
		String key = s + '\u0001' + (int) (size * 10) + '\u0001' + col;
		Bitmap b = textCache.get(key);
		if (b != null) return b;
		float k = size / 64f * scale;
		int w = (int) Math.ceil(textWidth(s, size) * scale) + 4, h = (int) Math.ceil(size * 1.45f * scale) + 4;
		b = Bitmap.createBitmap(Math.max(1, w), Math.max(1, h), Bitmap.Config.ARGB_8888);
		Canvas c = new Canvas(b);
		Paint p = new Paint(Paint.FILTER_BITMAP_FLAG | Paint.ANTI_ALIAS_FLAG);
		p.setColorFilter(new ColorMatrixColorFilter(new ColorMatrix(new float[] {
			Color.red(col) / 255f, 0, 0, 0, 0,
			0, Color.green(col) / 255f, 0, 0, 0,
			0, 0, Color.blue(col) / 255f, 0, 0,
			0, 0, 0, Color.alpha(col) / 255f, 0 })));
		float x = 2, base = 2 + 64 * k;
		Rect src = new Rect(); RectF dst = new RectF();
		for (int i = 0; i < s.length(); i++) {
			Glyph g = glyph(s.charAt(i));
			if (g.w > 0) {
				int sx = Math.round(g.s * 1024), sy = Math.round(g.t * 1024) - FONT_ATLAS_Y;
				src.set(sx, sy, Math.round(g.s2 * 1024), Math.round(g.t2 * 1024) - FONT_ATLAS_Y);
				dst.set(x, base - g.top * k, x + g.w * k, base - g.top * k + g.h * k);
				c.drawBitmap(fontAtlas, src, dst, p);
			}
			x += g.xSkip * k;
		}
		textCache.put(key, b);
		return b;
	}
	// align: 0 left, 1 centre, 2 right. y is the top of the line box.
	private void text(Canvas c, String s, float x, float y, float size, int col, int align, boolean shadow) {
		float w = textWidth(s, size);
		if (align == 1) x -= w / 2; else if (align == 2) x -= w;
		c.save();
		c.scale(1 / scale, 1 / scale);   // whole pixels, as the text was rendered
		if (shadow) {
			c.drawBitmap(textBitmap(s, size, Color.argb((int) (Color.alpha(col) * 0.8f), 0, 0, 0)),
				(int) ((x + 1.5f) * scale - 2), (int) ((y + 1.5f) * scale - 2), null);
		}
		c.drawBitmap(textBitmap(s, size, col), (int) (x * scale - 2), (int) (y * scale - 2), null);
		c.restore();
	}
	private void text(Canvas c, String s, float x, float y, float size, int col) { text(c, s, x, y, size, col, 0, true); }
	private List<String> wrap(String s, float size, float width) {
		List<String> lines = new ArrayList<>();
		StringBuilder line = new StringBuilder(), word = new StringBuilder();
		for (int i = 0; i <= s.length(); i++) {
			char ch = i < s.length() ? s.charAt(i) : ' ';
			if (ch == '\n' || ch == ' ') {
				if (word.length() > 0) {
					String t = line.length() == 0 ? word.toString() : line + " " + word;
					if (line.length() > 0 && textWidth(t, size) > width) { lines.add(line.toString()); line.setLength(0); line.append(word); }
					else { line.setLength(0); line.append(t); }
					word.setLength(0);
				}
				if (ch == '\n') { lines.add(line.toString()); line.setLength(0); }
			} else word.append(ch);
		}
		if (line.length() > 0) lines.add(line.toString());
		return lines;
	}

	// ------------------------------------------------------------ view
	void setViewSize(int w, int h) {
		if (w <= 0 || h <= 0) return;
		float s = Math.min(w / (float) CW, h / (float) CH);
		if (w == viewW && h == viewH && s == scale) return;
		viewW = w; viewH = h; scale = s;
		offX = Math.round((w - CW * s) / 2); offY = Math.round((h - CH * s) / 2);
		textCache.clear();
		bgCache.clear();
	}
	float scale() { return scale; }

	// backgrounds: the level shot with the main menu's own look, made once at the panel's size
	private final LinkedHashMap<Object, Bitmap> bgCache = new LinkedHashMap<Object, Bitmap>(16, 0.75f, true) {
		@Override
		protected boolean removeEldestEntry(Map.Entry<Object, Bitmap> e) { return size() > 16; }
	};
	private Bitmap background(int i, Addon a) {
		Object key = i == BG_ADDON ? a : (Object) i;
		if (key == null) return null;
		Bitmap b = bgCache.get(key);
		if (b != null) return b;
		Bitmap src = i == BG_ADDON ? a.shot : bgSrc[i];
		if (src == null) src = bgSrc[BG_CASTLE];
		if (src == null) return null;
		// made at the panel's size, but no bigger than 1280x720: it is a photo, the text stays sharp
		float bs = Math.min(scale, 1f);
		int w = Math.round(CW * bs), h = Math.round(CH * bs);
		b = Bitmap.createBitmap(w, h, Bitmap.Config.ARGB_8888);
		Canvas c = new Canvas(b);
		Paint p = new Paint(Paint.FILTER_BITMAP_FLAG);
		float iw = src.getWidth(), ih = src.getHeight(), s = Math.max(w / iw, h / ih), dw = iw * s, dh = ih * s;
		c.drawBitmap(src, null, new RectF((w - dw) / 2, (h - dh) / 2, (w + dw) / 2, (h + dh) / 2), p);
		c.scale(bs, bs);
		if (i != BG_MAIN) {
			// level shots get the main menu's own look: dark on the left where the menu is
			Paint g = new Paint();
			g.setShader(new LinearGradient(-1, 0, 862, 0, new int[] { Color.argb(250, 0, 0, 0), Color.argb(200, 0, 0, 0), Color.argb(0, 0, 0, 0) },
				new float[] { 0f, 0.45f, 1f }, Shader.TileMode.CLAMP));
			c.drawRect(0, 0, 860, CH, g);
			Paint tint = new Paint(); tint.setColor(Color.argb(40, 60, 20, 0));
			c.drawRect(0, 0, CW, CH, tint);
		}
		Paint bot = new Paint();
		bot.setShader(new LinearGradient(0, 539, 0, 722, Color.argb(0, 0, 0, 0), Color.argb(230, 0, 0, 0), Shader.TileMode.CLAMP));
		c.drawRect(0, 540, CW, CH, bot);
		Paint top = new Paint();
		top.setShader(new LinearGradient(0, -1, 0, 121, Color.argb(160, 0, 0, 0), Color.argb(0, 0, 0, 0), Shader.TileMode.CLAMP));
		c.drawRect(0, 0, CW, 120, top);
		bgCache.put(key, b);
		return b;
	}

	// ------------------------------------------------------------ embers
	private static final class Ember { float x, y, vx, vy, life, max, size, phase; }
	private final Ember[] embers = new Ember[110];
	private final Random rnd = new Random();
	private float rand() { return rnd.nextFloat(); }
	private void spawn(Ember e, boolean anywhere) {
		e.x = 300 + rand() * 1000; e.y = anywhere ? rand() * CH : CH + 10;
		e.vx = -8 + rand() * 16; e.vy = -(14 + rand() * 34);
		e.max = 5 + rand() * 9; e.life = anywhere ? rand() * e.max : 0;
		e.size = 1.6f + rand() * 2.8f; e.phase = rand() * 6.28f;
	}

	// ------------------------------------------------------------ settings and launching
	boolean musicOn() { return "1".equals(settingValue("music")); }
	private String settingValue(String key) {
		for (Setting s : settings) if (s.key.equals(key)) return s.values[s.pick];
		return "";
	}
	private void save() {
		host.putPref("selected", Integer.toString(selected));
		for (Setting s : settings) host.putPref("s_" + s.key, Integer.toString(s.pick));
		if (selectedAddon >= 0 && selectedAddon < addons.size()) host.putPref("addon", addons.get(selectedAddon).dir);
	}
	private boolean found(Act a) {
		boolean game = haveMain && havePak0;
		switch (a) {
		case EE: case HOST_EE: return game && haveEE;
		case ET: return game && haveET;
		case TDA: return game && haveTDA;
		case ADDONS: return game && !addons.isEmpty();
		case SETTINGS: case HELP: case QUIT: return true;
		default: return game;
		}
	}
	private String missingShort(Act a) {
		if (!haveStorage) return "Allow access to all files first (the red bar)";
		if (!haveMain) return "RealRTCW's Main folder isn't on the headset";
		if (!havePak0) return "The original game's paks aren't in Main yet";
		switch (a) {
		case EE: case HOST_EE: return "Cursed Sands isn't on the headset";
		case ET: return "Enemy Territory isn't on the headset";
		case TDA: return "Not on the headset yet";
		case ADDONS: return "No add-ons on the headset yet";
		default: return "";
		}
	}
	private String missingLong(Act a) {
		String d = "BrutallyRealRTCW";
		if (!haveStorage) return "Allow \"access to all files\" first, so the game can read RealRTCW's files: click the red bar at the top.";
		if (!haveMain) return "RealRTCW's files aren't on the headset. Plug the Quest into your PC and copy RealRTCW's Main folder "
			+ "(Steam\\steamapps\\common\\RealRTCW\\Main) into the " + d + " folder on the headset.";
		if (!havePak0) return "The original game's paks aren't on the headset. Copy pak0.pk3 and sp_pak1.pk3 to sp_pak4.pk3 from "
			+ "Steam\\steamapps\\common\\Return to Castle Wolfenstein\\Main into " + d + "\\Main on the headset.";
		switch (a) {
		case EE: case HOST_EE: return "Cursed Sands isn't on the headset. Copy RealRTCW's EE folder from your PC into " + d + " on the headset.";
		case ET: return "Enemy Territory isn't on the headset. Copy RealRTCW's ET folder from your PC into " + d + " on the headset.";
		case TDA: return "The Dark Army: Uprising isn't on the headset. Subscribe to it on RealRTCW's Steam Workshop page, then copy "
			+ "Steam\\steamapps\\workshop\\content\\1379630\\2253494213 from your PC to " + d + "\\TDA on the headset.";
		case ADDONS: return "No add-ons are on the headset. Copy add-on folders (for example capuzzo) from your RealRTCW folder on the PC "
			+ "into " + d + " on the headset.";
		default: return "";
		}
	}
	/** The play stance setting, as the stance question before each start answered it. */
	void setStancePick(int pick) {
		for (Setting s : settings) {
			if (s.key.equals("stance") && pick >= 0 && pick < s.values.length) { s.pick = pick; break; }
		}
		save();
	}
	int stancePick() {
		for (Setting s : settings) if (s.key.equals("stance")) return s.pick;
		return 0;
	}
	private List<String> baseArgs() {
		List<String> a = new ArrayList<>();
		for (Setting s : settings) {
			if (s.cvar != null && !s.values[s.pick].isEmpty()) { a.add("+set"); a.add(s.cvar); a.add(s.values[s.pick]); }
		}
		return a;
	}
	private void launch(List<String> args) {
		if (!extra.trim().isEmpty()) args.addAll(Arrays.asList(extra.trim().split("\\s+")));
		save();
		host.play(args.toArray(new String[0]));
	}
	private void play(int idx) {
		if (idx < 0 || idx >= nItems) return;
		Item it = items[idx];
		error = "";
		if (!playable(it.act)) return;
		if (!found(it.act)) { error = missingLong(it.act); return; }
		List<String> a = baseArgs();
		switch (it.act) {
		case EE: a.addAll(Arrays.asList("+set", "fs_game", "EE")); break;
		case ET: a.addAll(Arrays.asList("+set", "fs_game", "ET")); break;
		case TDA: a.addAll(Arrays.asList("+set", "fs_game", dir("TDA").getName())); break;
		case ADDONS:
			if (selectedAddon < 0 || selectedAddon >= addons.size()) { panel = Panel.ADDONS; return; }
			a.addAll(Arrays.asList("+set", "fs_game", addons.get(selectedAddon).dir));
			break;
		case HOST: a.addAll(Arrays.asList("+set", "g_spCoop", "1")); break;
		case HOST_EE: a.addAll(Arrays.asList("+set", "fs_game", "EE", "+set", "g_spCoop", "1")); break;
		case JOIN: host.askJoinAddress(joinIp); return;
		default: break;
		}
		launch(a);
	}
	/** The friend's address, typed after Join a Friend. */
	void joinAddress(String address) {
		address = address == null ? "" : address.trim();
		if (address.isEmpty()) return;
		joinIp = address;
		host.putPref("join", joinIp);
		List<String> a = baseArgs();
		a.addAll(Arrays.asList("+set", "g_spCoop", "1", "+connect", joinIp));
		launch(a);
	}
	void setExtraCommands(String s) {
		extra = s == null ? "" : s.trim();
		host.putPref("extra", extra);
	}
	private void activate(int idx) {
		if (idx < 0 || idx >= nItems) return;
		switch (items[idx].act) {
		case SETTINGS: panel = panel == Panel.SETTINGS ? Panel.NONE : Panel.SETTINGS; break;
		case HELP: panel = panel == Panel.HELP ? Panel.NONE : Panel.HELP; helpScroll = 0; break;
		case QUIT: save(); host.quit(); break;
		case ADDONS:
			if (selected == idx && panel == Panel.ADDONS && selectedAddon >= 0) { play(idx); break; }
			selected = idx;
			panel = found(Act.ADDONS) ? Panel.ADDONS : Panel.NONE;
			if (!found(Act.ADDONS) && haveStorage && haveMain && havePak0) error = missingLong(Act.ADDONS);
			break;
		default:
			panel = Panel.NONE;
			if (selected == idx) play(idx); else selected = idx;
		}
	}
	private void toast(String s) { toast = s; toastTime = now; }

	// ------------------------------------------------------------ help text
	private String helpText() {
		return "#BEFORE YOU START (BOTH PLAYERS)\n"
			+ "1. Both of you have this same Quest version of the mod, with the same RealRTCW files on the headset.\n"
			+ "2. Both headsets are on the same Wi-Fi. Over the internet, the host's router has to forward UDP port 27960 to the host's Quest.\n"
			+ "3. The host's address is shown in this launcher, under Host RealRTCW Campaign. It is also in the Quest's Settings, Wi-Fi, your network.\n"
			+ "\n"
			+ "#HOST\n"
			+ "Pick Host RealRTCW Campaign (or Host Cursed Sands Campaign) and press PLAY, then start a NEW GAME. There is no multiplayer menu in this mode.\n"
			+ "\n"
			+ "#FRIEND\n"
			+ "Once the host is in the game, pick Join a Friend, press PLAY and type the host's address. It joins on its own.\n"
			+ "\n"
			+ "#IF SOMETHING GOES WRONG\n"
			+ "Nothing happens when joining: check the address, and that both headsets are on the same Wi-Fi.\n"
			+ "Could not download ... autodownloading is disabled: you have different versions of the mod. Both install the same one.";
	}

	// ------------------------------------------------------------ drawing
	private static final int RED = Color.argb(255, 196, 22, 22), WHITE = Color.argb(255, 236, 232, 226),
		GREY = Color.argb(255, 150, 146, 140), DIM = Color.argb(255, 100, 96, 92), INK = Color.argb(255, 12, 12, 12);
	private final Paint fill = new Paint(Paint.ANTI_ALIAS_FLAG);
	private final Paint bmp = new Paint(Paint.FILTER_BITMAP_FLAG | Paint.ANTI_ALIAS_FLAG);
	private final Path path = new Path();
	private final Rect src = new Rect();
	private final RectF dst = new RectF();

	private Paint solid(int col) { fill.setShader(null); fill.setStyle(Paint.Style.FILL); fill.setColor(col); return fill; }
	private void rect(Canvas c, float x, float y, float w, float h, int col) { c.drawRect(x, y, x + w, y + h, solid(col)); }
	private void drawBar(Canvas c, float x, float y, float w, float h, float alpha) {
		if (bar == null || alpha <= 0.01f) return;
		bmp.setAlpha((int) (alpha * 255));
		float bw = bar.getWidth(), bh = bar.getHeight();
		float split = 300;                      // left of here is plain bar, right of it the skull end
		float rw = (bw - split) * h / bh;
		if (rw > w * 0.7f) rw = w * 0.7f;
		src.set(0, 0, (int) split, (int) bh); dst.set(x, y, x + w - rw + 1, y + h);
		c.drawBitmap(bar, src, dst, bmp);
		src.set((int) split, 0, (int) bw, (int) bh); dst.set(x + w - rw, y, x + w, y + h);
		c.drawBitmap(bar, src, dst, bmp);
		bmp.setAlpha(255);
	}
	private void slant(Canvas c, float x, float y, float w, float h, float k, int col) {   // parallelogram, the game's menu shape
		path.reset();
		path.moveTo(x + k, y); path.lineTo(x + w, y); path.lineTo(x + w - k, y + h); path.lineTo(x, y + h); path.close();
		c.drawPath(path, solid(col));
	}

	void draw(Canvas c, long nowMs) {
		now = nowMs;
		c.drawColor(Color.BLACK);
		c.save();
		c.translate(offX, offY);
		c.clipRect(0, 0, Math.round(CW * scale), Math.round(CH * scale));

		// background, cross-faded between level shots
		Bitmap prev = background(bgPrev, bgAddonPrev), cur = background(bgCur, bgAddonCur);
		RectF full = new RectF(0, 0, Math.round(CW * scale), Math.round(CH * scale));
		if (prev != null) c.drawBitmap(prev, null, full, bmp);
		if (cur != null) {
			bmp.setAlpha(bgFade < 1 ? (int) (bgFade * 255) : 255);
			c.drawBitmap(cur, null, full, bmp);
			bmp.setAlpha(255);
		}
		c.scale(scale, scale);

		// embers rising from the bottom
		for (Ember e : embers) {
			float t = e.life / e.max, a = (float) (Math.sin(t * 3.14159f) * (0.55f + 0.45f * Math.sin(now * 0.006f + e.phase)));
			if (a <= 0) continue;
			c.drawCircle(e.x, e.y, e.size * 2.2f, solid(Color.argb((int) (70 * a), 255, 110, 20)));
			c.drawCircle(e.x, e.y, e.size / 2, solid(Color.argb((int) (230 * a), 255, 190, 90)));
		}

		// Cursed Sands logo over its entries
		if (eeLogo != null && eeAlpha > 0.01f) {
			float w = 500, h = w * eeLogo.getHeight() / eeLogo.getWidth();
			bmp.setAlpha((int) (eeAlpha * 255));
			dst.set(1224 - w, 120, 1224, 120 + h);
			c.drawBitmap(eeLogo, null, dst, bmp);
			bmp.setAlpha(255);
		}

		// title: BRUTALLY / RealRTCW / VR
		text(c, "BRUTALLY", 58, 22, 22, RED);
		{
			float w = 300, h = w * logo.getHeight() / logo.getWidth();
			dst.set(56, 50, 56 + w, 50 + h);
			c.drawBitmap(logo, null, dst, bmp);
			slant(c, 368, 50, 78, h, 12, RED);
			text(c, "VR", 407, 50 + h / 2 - 22, 36, Color.WHITE, 1, false);
		}

		// menu
		float y = 132;
		for (int i = 0; i < nItems; i++) {
			Item it = items[i];
			if (it.section != null) {
				y += i > 0 ? 10 : 0;
				text(c, it.section, 60, y, 15, GREY, 0, false);
				fill.setShader(null); fill.setStyle(Paint.Style.STROKE); fill.setStrokeWidth(1.5f); fill.setColor(Color.argb(160, 196, 22, 22));
				c.drawLine(68 + textWidth(it.section, 15), y + 12, 440, y + 12, fill);
				fill.setStyle(Paint.Style.FILL);
				y += 24;
			}
			RectF r = new RectF(46, y, 46 + 410, y + 34);
			itemRect[i] = r;
			float hv = itemHover[i];
			boolean sel = i == selected && playable(it.act);
			if (sel) {
				slant(c, r.left, r.top + 2, r.width(), r.height() - 4, 10, Color.argb(120, 150, 10, 10));
				rect(c, r.left - 6, r.top + 3, 4, r.height() - 6, RED);
			}
			drawBar(c, r.left - 4 + (1 - hv) * -18, r.top - 1, r.width() + 8, r.height() + 2, hv);
			boolean ok = found(it.act);
			int tc = hv > 0.5f ? INK : (ok ? Color.argb(255, (int) (236 - 226 * hv), (int) (232 - 222 * hv), (int) (226 - 216 * hv)) : DIM);
			String label = it.label;
			if (it.act == Act.ADDONS && !addons.isEmpty()) label += "  (" + addons.size() + ")";
			text(c, label, r.left + 18 + hv * 8, r.top + 5, 21, tc, 0, hv < 0.5f);
			y += 34;
		}

		int show = hover >= 0 ? hover : selected;
		if (panel == Panel.NONE && show >= 0 && show < nItems && items[show].act != Act.QUIT) drawCard(c, items[show]);
		if (panel != Panel.NONE) drawPanel(c);

		// PLAY
		{
			boolean can = selected >= 0 && playable(items[selected].act);
			boolean h = hot == H_PLAY;
			float pulse = 0.5f + 0.5f * (float) Math.sin(now * 0.004f);
			if (can) rect(c, rPlay.left - 6, rPlay.top + 6, rPlay.width() + 12, rPlay.height() - 12, Color.argb((int) (40 + 50 * pulse), 220, 30, 20));
			drawBar(c, rPlay.left, rPlay.top, rPlay.width(), rPlay.height(), can ? (h ? 1.0f : 0.92f) : 0.35f);
			text(c, "PLAY", rPlay.left + 26 + (h ? 4 : 0), rPlay.top + 12, 40, Color.argb(255, 14, 12, 12), 0, false);
		}

		// status line
		{
			String st = "Game files: " + dataDir.getPath() + (haveMain && havePak0 ? "" : haveStorage ? "  (not all there yet)" : "  (no access yet)");
			st += "     Add-ons: " + addons.size();
			text(c, st, 58, 690, 14, DIM, 0, false);
			text(c, BUILD, 1224, 690, 14, DIM, 2, false);
		}

		// no access to the shared storage: red bar
		if (!haveStorage) {
			rStorage = new RectF(470, 14, 470 + 740, 14 + 30);
			slant(c, rStorage.left, rStorage.top, rStorage.width(), rStorage.height(), 8, hot == H_STORAGE ? Color.argb(240, 220, 30, 30) : Color.argb(220, 160, 14, 14));
			text(c, "Allow \"access to all files\" so the game can read RealRTCW. Click here", rStorage.centerX(), rStorage.top + 6, 16, Color.WHITE, 1, false);
		} else rStorage = new RectF();

		// error box
		if (!error.isEmpty()) {
			List<String> lines = wrap(error, 19, 560);
			float h = 50 + lines.size() * 24;
			RectF r = new RectF((CW - 620) / 2f, (CH - h) / 2, (CW - 620) / 2f + 620, (CH - h) / 2 + h);
			rect(c, 0, 0, CW, CH, Color.argb(120, 0, 0, 0));
			c.drawRect(r, solid(Color.argb(245, 20, 8, 8)));
			fill.setStyle(Paint.Style.STROKE); fill.setStrokeWidth(2); fill.setColor(RED);
			c.drawRect(r, fill);
			fill.setStyle(Paint.Style.FILL);
			float ly = r.top + 16;
			for (String l : lines) { text(c, l, r.left + 30, ly, 19, WHITE); ly += 24; }
			text(c, "click to close", r.right - 16, r.bottom - 22, 13, GREY, 2, false);
		}

		// toast
		if (!toast.isEmpty()) {
			long age = now - toastTime;
			if (age > 4000) toast = "";
			else {
				float a = age < 200 ? age / 200f : (age > 3500 ? (4000 - age) / 500f : 1);
				float w = textWidth(toast, 20) + 50;
				slant(c, (CW - w) / 2, 20, w, 36, 10, Color.argb((int) (220 * a), 150, 12, 12));
				text(c, toast, CW / 2f, 27, 20, Color.argb((int) (255 * a), 255, 255, 255), 1, false);
			}
		}

		// frame
		fill.setStyle(Paint.Style.STROKE); fill.setStrokeWidth(1 / scale); fill.setColor(Color.argb(255, 90, 10, 10));
		c.drawRect(0, 0, CW - 1 / scale, CH - 1 / scale, fill);
		fill.setStyle(Paint.Style.FILL);
		c.restore();
	}

	private void drawCard(Canvas c, Item it) {
		String desc = it.desc, hint = it.hint;
		if (it.act == Act.ADDONS) {
			if (!addons.isEmpty()) {
				desc += " " + addons.size() + (addons.size() == 1 ? " is" : " are") + " there. Pick one on this page, then press PLAY.";
				if (selectedAddon >= 0) hint = "Selected: " + addons.get(selectedAddon).name;
			} else desc += " Copy add-on folders from your RealRTCW folder on the PC into BrutallyRealRTCW on the headset.";
		} else if ((it.act == Act.HOST || it.act == Act.HOST_EE) && !ip.isEmpty()) {
			hint = "In the game: start a NEW GAME. Your friend then picks Join a Friend and types " + ip;
		} else if (it.act == Act.JOIN && !joinIp.isEmpty()) {
			hint = "Asks for your friend's address (last time: " + joinIp + ")";
		}
		List<String> lines = wrap(desc, 17, 440);
		List<String> hints = hint.isEmpty() ? new ArrayList<String>() : wrap(hint, 16, 440);
		boolean ok = found(it.act);
		List<String> miss = ok ? new ArrayList<String>() : wrap(missingShort(it.act), 17, 444);
		float h = 62 + lines.size() * 23 + (hints.isEmpty() ? 0 : 12 + hints.size() * 21) + (!ok ? 8 + miss.size() * 22 : 0);
		RectF card = new RectF(740, 576 - h, 740 + 484, 576);
		c.drawRect(card, solid(Color.argb(185, 8, 6, 6)));
		rect(c, card.left, card.top, card.width(), 3, RED);
		float ts = Math.min(26f, 26f * 448f / Math.max(1f, textWidth(it.title, 26)));   // long titles shrink to fit
		text(c, it.title, card.left + 20, card.top + 14 + (26 - ts) * 0.6f, ts, WHITE);
		float ly = card.top + 54;
		for (String l : lines) { text(c, l, card.left + 20, ly, 17, GREY); ly += 23; }
		if (!hints.isEmpty()) {
			ly += 8;
			for (String l : hints) { text(c, l, card.left + 20, ly, 16, Color.argb(255, 235, 72, 52)); ly += 21; }
			ly += 4;
		}
		for (String l : miss) { text(c, l, card.left + 20, ly + 4, 17, Color.argb(255, 255, 120, 60)); ly += 22; }
	}

	private void drawPanel(Canvas c) {
		RectF P = rPanel;
		c.drawRect(P, solid(Color.argb(225, 8, 6, 6)));
		rect(c, P.left, P.top, P.width(), 3, RED);
		String title = panel == Panel.SETTINGS ? "SETTINGS" : panel == Panel.HELP ? "HOW TO PLAY CO-OP" : "ADD-ONS";
		text(c, title, P.left + 24, P.top + 16, 30, WHITE);
		rPanelClose = new RectF(P.right - 50, P.top + 12, P.right - 10, P.top + 48);
		text(c, "X", rPanelClose.centerX(), rPanelClose.top + 2, 26, hot == H_PANEL_CLOSE ? RED : GREY, 1, true);
		if (panel == Panel.SETTINGS) {
			float sy = P.top + 58;
			for (String l : wrap("Click a setting to change it. Keep leaves what you set inside the game alone.", 15, P.width() - 60)) {
				text(c, l, P.left + 24, sy, 15, GREY); sy += 19;
			}
			sy += 10;
			for (int i = 0; i <= settings.length; i++) {
				RectF r = new RectF(P.left + 16, sy, P.right - 16, sy + 44);
				rSetting[i] = r;
				boolean h = hot == H_SETTING && hotIndex == i;
				if (h) drawBar(c, r.left, r.top + 2, r.width() - 170, r.height() - 4, 1);
				String label, v; boolean keep;
				if (i < settings.length) {
					Setting s = settings[i];
					label = s.label; v = "< " + s.names[s.pick] + " >"; keep = s.pick == 0 && s.cvar != null;
				} else {
					label = "Extra console commands"; v = extra.isEmpty() ? "< None >" : "< Edit >"; keep = extra.isEmpty();
				}
				text(c, label, r.left + 18, r.top + 8, 22, h ? INK : WHITE, 0, !h);
				text(c, v, r.right - 20, r.top + 8, 22, h ? WHITE : (keep ? GREY : RED), 2, true);
				sy += 48;
			}
			if (!extra.isEmpty()) {
				String e = extra.length() > 60 ? extra.substring(0, 60) + "..." : extra;
				text(c, e, P.left + 34, sy, 15, GREY);
			}
		} else if (panel == Panel.HELP) {
			float hy = P.top + 66 - helpScroll;
			for (String para : helpText().split("\n", -1)) {
				if (para.isEmpty()) { hy += 12; continue; }
				boolean head = para.charAt(0) == '#';
				if (head) para = para.substring(1);
				float sz = head ? 18f : 16f;
				for (String l : wrap(para, sz, P.width() - 64)) {
					if (hy >= P.top + 60 && hy + 22 <= P.bottom - 34) text(c, l, P.left + 28, hy, sz, head ? RED : WHITE);
					hy += head ? 27 : 21;
				}
				hy += 3;
			}
			helpMax = Math.max(0, hy + helpScroll - (P.bottom - 40));
			if (helpMax > 0) text(c, helpScroll < helpMax - 1 ? "scroll down for more" : "scroll up", P.right - 24, P.bottom - 26, 14, GREY, 2, true);
		} else {
			float sy = P.top + 58;
			for (String l : wrap("RealRTCW's add-on campaigns on the headset. Pick one, then press PLAY. More go in the BrutallyRealRTCW folder, "
				+ "copied from your RealRTCW folder on the PC.", 15, P.width() - 60)) {
				text(c, l, P.left + 24, sy, 15, GREY); sy += 19;
			}
			sy += 8;
			rAddonList.set(P.left, sy, P.right, P.bottom - 34);
			rAddon.clear();
			float ry = sy - addonScroll;
			for (int i = 0; i < addons.size(); i++) {
				Addon a = addons.get(i);
				RectF r = new RectF(P.left + 16, ry, P.right - 16, ry + 38);
				rAddon.add(r);
				if (r.top >= rAddonList.top - 1 && r.bottom <= rAddonList.bottom + 1) {
					boolean h = hot == H_ADDON && hotIndex == i, sel = i == selectedAddon;
					if (sel) {
						slant(c, r.left, r.top + 2, r.width(), r.height() - 4, 10, Color.argb(120, 150, 10, 10));
						rect(c, r.left - 6, r.top + 5, 4, r.height() - 10, RED);
					}
					if (h) drawBar(c, r.left, r.top + 1, r.width() - 120, r.height() - 2, 1);
					text(c, a.name, r.left + 18, r.top + 7, 21, h ? INK : WHITE, 0, !h);
					if (!a.name.equalsIgnoreCase(a.dir)) text(c, a.dir, r.right - 16, r.top + 11, 15, h ? WHITE : DIM, 2, !h);
				}
				ry += 40;
			}
			addonMax = Math.max(0, ry + addonScroll - rAddonList.bottom);
			if (addons.isEmpty()) text(c, "None on the headset yet.", P.left + 34, sy + 10, 19, Color.argb(255, 255, 120, 60));
			if (addonMax > 0) text(c, addonScroll < addonMax - 1 ? "scroll down for more" : "scroll up", P.right - 24, P.bottom - 26, 14, GREY, 2, true);
		}
	}

	// ------------------------------------------------------------ input (view pixels)
	private static boolean in(RectF r, float x, float y) { return r != null && x >= r.left && y >= r.top && x < r.right && y < r.bottom; }
	/** The pointer (the controller's ray) is at x, y. */
	void pointer(float px, float py) {
		float x = (px - offX) / scale, y = (py - offY) / scale;
		hot = H_NONE; hotIndex = -1; hover = -1;
		if (!error.isEmpty()) { hot = H_ERROR; return; }
		if (in(rStorage, x, y)) { hot = H_STORAGE; return; }
		if (panel != Panel.NONE) {
			if (in(rPanelClose, x, y)) { hot = H_PANEL_CLOSE; return; }
			if (panel == Panel.SETTINGS)
				for (int i = 0; i <= settings.length; i++) if (in(rSetting[i], x, y)) { hot = H_SETTING; hotIndex = i; return; }
			if (panel == Panel.ADDONS && in(rAddonList, x, y))
				for (int i = 0; i < rAddon.size(); i++) if (in(rAddon.get(i), x, y)) { hot = H_ADDON; hotIndex = i; return; }
			if (in(rPanel, x, y)) return;
		}
		for (int i = 0; i < nItems; i++) if (in(itemRect[i], x, y)) { hot = H_ITEM; hotIndex = i; hover = i; return; }
		if (in(rPlay, x, y)) hot = H_PLAY;
	}
	void leave() { hot = H_NONE; hover = -1; hotIndex = -1; }
	void click() {
		switch (hot) {
		case H_ERROR: error = ""; break;
		case H_STORAGE: host.requestStorage(); break;
		case H_PANEL_CLOSE: panel = Panel.NONE; break;
		case H_SETTING:
			if (hotIndex < settings.length) {
				Setting s = settings[hotIndex];
				s.pick = (s.pick + 1) % s.names.length;
				save();
				if (s.key.equals("music")) host.musicChanged(musicOn());
			} else host.editExtraCommands(extra);
			break;
		case H_ADDON:
			for (int i = 0; i < nItems; i++) if (items[i].act == Act.ADDONS) selected = i;
			if (selectedAddon == hotIndex) play(selected);
			else { selectedAddon = hotIndex; save(); }
			break;
		case H_ITEM: activate(hotIndex); save(); break;
		case H_PLAY: play(selected); break;
		default: break;
		}
	}
	/** Scroll the open page by dy view pixels (the thumbstick, or dragging). */
	void scrollBy(float dy) {
		float d = dy / scale;
		if (panel == Panel.HELP) helpScroll = Math.min(helpMax, Math.max(0, helpScroll + d));
		else if (panel == Panel.ADDONS) addonScroll = Math.min(addonMax, Math.max(0, addonScroll + d));
	}
	/** Back button: closes the error, then the open page. False when there is nothing to close. */
	boolean back() {
		if (!error.isEmpty()) { error = ""; return true; }
		if (panel != Panel.NONE) { panel = Panel.NONE; return true; }
		return false;
	}
	void showError(String s) { error = s; }
	void showToast(String s) { toast(s); }

	// ------------------------------------------------------------ animation
	void tick(float dt) {
		for (Ember e : embers) {
			e.life += dt; e.x += (e.vx + (float) Math.sin(e.life * 1.3f + e.phase) * 10) * dt; e.y += e.vy * dt;
			if (e.life > e.max || e.y < -10) spawn(e, false);
		}
		for (int i = 0; i < nItems; i++) {
			float target = hover == i ? 1f : 0f;
			itemHover[i] += (target - itemHover[i]) * Math.min(1, dt * 14);
		}
		int show = hover >= 0 ? hover : selected;
		Act forced = panel == Panel.SETTINGS ? Act.SETTINGS : panel == Panel.HELP ? Act.HELP : panel == Panel.ADDONS ? Act.ADDONS : null;
		if (forced != null) for (int i = 0; i < nItems; i++) if (items[i].act == forced) show = i;
		int want = show >= 0 && show < nItems ? items[show].bg : BG_MAIN;
		Addon wantAddon = null;
		if (show >= 0 && show < nItems && items[show].act == Act.ADDONS) {
			int a = panel == Panel.ADDONS && hot == H_ADDON ? hotIndex : selectedAddon;
			if (a >= 0 && a < addons.size()) {
				Addon ad = addons.get(a);
				if (ad.shot != null) {
					want = BG_ADDON; wantAddon = ad;
					if (shotsKept.isEmpty() || shotsKept.get(shotsKept.size() - 1) != ad) keepShot(ad);
				} else if (!ad.shotTried) askShot(ad);
			}
		}
		if (want != bgCur || wantAddon != bgAddonCur) {
			if (bgFade >= 1) { bgPrev = bgCur; bgAddonPrev = bgAddonCur; }
			bgCur = want; bgAddonCur = wantAddon; bgFade = 0;
		}
		if (bgFade < 1) {
			bgFade += dt * 3.2f;
			if (bgFade >= 1) { bgFade = 1; bgPrev = bgCur; bgAddonPrev = bgAddonCur; }
		}
		boolean ee = show >= 0 && show < nItems && items[show].eeLogo && panel == Panel.NONE;
		eeAlpha += ((ee ? 1f : 0f) - eeAlpha) * Math.min(1, dt * 6);
	}

	// for tools/launcher-preview
	void debugSelect(String what, int index) {
		switch (what) {
		case "item": selected = index; panel = Panel.NONE; break;
		case "panel-settings": panel = Panel.SETTINGS; break;
		case "panel-help": panel = Panel.HELP; break;
		case "panel-addons": for (int i = 0; i < nItems; i++) if (items[i].act == Act.ADDONS) selected = i; panel = Panel.ADDONS; break;
		case "addon": selectedAddon = index; break;
		default: break;
		}
	}
	Map<String, Object> debugState() {
		Map<String, Object> m = new HashMap<>();
		m.put("panel", panel.name()); m.put("selected", selected); m.put("addons", addons.size()); m.put("error", error);
		return m;
	}
}
