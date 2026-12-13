// Desktop stand-in for android.graphics.BitmapFactory (tools/launcher-preview only).
package android.graphics;

import java.awt.Graphics2D;
import java.awt.RenderingHints;
import java.awt.image.BufferedImage;
import java.io.ByteArrayInputStream;
import java.io.IOException;
import java.io.InputStream;
import javax.imageio.ImageIO;

public final class BitmapFactory {
	public static class Options {
		public boolean inJustDecodeBounds;
		public int inSampleSize = 1;
		public int outWidth, outHeight;
		public Bitmap.Config inPreferredConfig;   // ignored here: always ARGB
	}
	public static Bitmap decodeStream(InputStream in) { return decode(in, null); }
	public static Bitmap decodeByteArray(byte[] d, int off, int len) { return decode(new ByteArrayInputStream(d, off, len), null); }
	public static Bitmap decodeByteArray(byte[] d, int off, int len, Options o) { return decode(new ByteArrayInputStream(d, off, len), o); }
	private static Bitmap decode(InputStream in, Options o) {
		try {
			BufferedImage i = ImageIO.read(in);
			if (i == null) return null;
			if (o != null) {
				o.outWidth = i.getWidth(); o.outHeight = i.getHeight();
				if (o.inJustDecodeBounds) return null;
			}
			int s = o != null && o.inSampleSize > 1 ? o.inSampleSize : 1;
			BufferedImage out = new BufferedImage(i.getWidth() / s, i.getHeight() / s, BufferedImage.TYPE_INT_ARGB);
			Graphics2D g = out.createGraphics();
			g.setRenderingHint(RenderingHints.KEY_INTERPOLATION, RenderingHints.VALUE_INTERPOLATION_BILINEAR);
			g.drawImage(i, 0, 0, out.getWidth(), out.getHeight(), null);
			g.dispose();
			return new Bitmap(out);
		} catch (IOException e) {
			return null;
		}
	}
}
