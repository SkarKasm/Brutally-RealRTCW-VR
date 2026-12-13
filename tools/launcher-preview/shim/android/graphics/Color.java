// Desktop stand-in for android.graphics.Color (tools/launcher-preview only).
package android.graphics;

public final class Color {
	public static final int BLACK = 0xff000000, WHITE = 0xffffffff, TRANSPARENT = 0;
	public static int argb(int a, int r, int g, int b) { return (clamp(a) << 24) | (clamp(r) << 16) | (clamp(g) << 8) | clamp(b); }
	private static int clamp(int v) { return v < 0 ? 0 : v > 255 ? 255 : v; }
	public static int alpha(int c) { return c >>> 24; }
	public static int red(int c) { return (c >> 16) & 255; }
	public static int green(int c) { return (c >> 8) & 255; }
	public static int blue(int c) { return c & 255; }
}
