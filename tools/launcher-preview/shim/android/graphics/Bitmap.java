// Desktop stand-in for android.graphics.Bitmap (tools/launcher-preview only).
package android.graphics;

import java.awt.image.BufferedImage;

public final class Bitmap {
	public enum Config { ARGB_8888, RGB_565 }
	final BufferedImage img;
	Bitmap(BufferedImage img) { this.img = img; }
	public static Bitmap createBitmap(int w, int h, Config c) { return new Bitmap(new BufferedImage(w, h, BufferedImage.TYPE_INT_ARGB)); }
	public int getWidth() { return img.getWidth(); }
	public int getHeight() { return img.getHeight(); }
	public void recycle() {}
	public BufferedImage awt() { return img; }
}
