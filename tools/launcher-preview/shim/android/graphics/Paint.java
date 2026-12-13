// Desktop stand-in for android.graphics.Paint (tools/launcher-preview only).
package android.graphics;

public class Paint {
	public static final int ANTI_ALIAS_FLAG = 1, FILTER_BITMAP_FLAG = 2;
	public enum Style { FILL, STROKE, FILL_AND_STROKE }
	int color = 0xff000000;
	Style style = Style.FILL;
	float strokeWidth = 0;
	boolean aa, filter;
	Shader shader;
	ColorFilter cf;
	public Paint() {}
	public Paint(int flags) { aa = (flags & ANTI_ALIAS_FLAG) != 0; filter = (flags & FILTER_BITMAP_FLAG) != 0; }
	public void setColor(int c) { color = c; }
	public int getColor() { return color; }
	public void setAlpha(int a) { color = (color & 0xffffff) | ((a < 0 ? 0 : a > 255 ? 255 : a) << 24); }
	public int getAlpha() { return color >>> 24; }
	public void setStyle(Style s) { style = s; }
	public void setStrokeWidth(float w) { strokeWidth = w; }
	public void setAntiAlias(boolean b) { aa = b; }
	public void setFilterBitmap(boolean b) { filter = b; }
	public Shader setShader(Shader s) { shader = s; return s; }
	public ColorFilter setColorFilter(ColorFilter f) { cf = f; return f; }
}
