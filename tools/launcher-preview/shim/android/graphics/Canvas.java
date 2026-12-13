// Desktop stand-in for android.graphics.Canvas on Java2D (tools/launcher-preview only).
// Implements just what LauncherScene uses, with Android's meaning.
package android.graphics;

import java.awt.AlphaComposite;
import java.awt.BasicStroke;
import java.awt.Graphics2D;
import java.awt.RenderingHints;
import java.awt.Shape;
import java.awt.geom.AffineTransform;
import java.awt.geom.Ellipse2D;
import java.awt.geom.Line2D;
import java.awt.geom.Rectangle2D;
import java.awt.image.BufferedImage;
import java.util.ArrayDeque;

public class Canvas {
	private final Graphics2D g;
	private final int w, h;
	private final ArrayDeque<Object[]> stack = new ArrayDeque<>();

	public Canvas(Bitmap b) {
		g = b.img.createGraphics();
		w = b.getWidth(); h = b.getHeight();
		g.setRenderingHint(RenderingHints.KEY_RENDERING, RenderingHints.VALUE_RENDER_QUALITY);
		g.setRenderingHint(RenderingHints.KEY_STROKE_CONTROL, RenderingHints.VALUE_STROKE_PURE);
	}
	public int getWidth() { return w; }
	public int getHeight() { return h; }
	public int save() { stack.push(new Object[] { g.getTransform(), g.getClip() }); return stack.size(); }
	public void restore() { Object[] s = stack.pop(); g.setTransform((AffineTransform) s[0]); g.setClip((Shape) s[1]); }
	public void translate(float dx, float dy) { g.translate(dx, dy); }
	public void scale(float sx, float sy) { g.scale(sx, sy); }
	public boolean clipRect(float l, float t, float r, float b) { g.clip(new Rectangle2D.Float(l, t, r - l, b - t)); return true; }
	public void drawColor(int c) {
		AffineTransform t = g.getTransform();
		g.setTransform(new AffineTransform());
		g.setComposite(AlphaComposite.SrcOver);
		g.setColor(awt(c));
		g.fillRect(0, 0, w, h);
		g.setTransform(t);
	}
	public void drawRect(float l, float t, float r, float b, Paint p) { shape(new Rectangle2D.Float(l, t, r - l, b - t), p); }
	public void drawRect(RectF r, Paint p) { drawRect(r.left, r.top, r.right, r.bottom, p); }
	public void drawCircle(float cx, float cy, float rad, Paint p) { shape(new Ellipse2D.Float(cx - rad, cy - rad, rad * 2, rad * 2), p); }
	public void drawLine(float x0, float y0, float x1, float y1, Paint p) {
		Paint.Style s = p.style; p.style = Paint.Style.STROKE;
		shape(new Line2D.Float(x0, y0, x1, y1), p);
		p.style = s;
	}
	public void drawPath(Path path, Paint p) { shape(path.p, p); }
	private void shape(Shape s, Paint p) {
		g.setRenderingHint(RenderingHints.KEY_ANTIALIASING, p.aa ? RenderingHints.VALUE_ANTIALIAS_ON : RenderingHints.VALUE_ANTIALIAS_OFF);
		if (p.shader != null) {
			g.setPaint(p.shader.awt);
			g.setComposite(AlphaComposite.getInstance(AlphaComposite.SRC_OVER, p.getAlpha() / 255f));
		} else {
			g.setComposite(AlphaComposite.SrcOver);
			g.setColor(awt(p.color));
		}
		if (p.style == Paint.Style.STROKE) {
			g.setStroke(new BasicStroke(p.strokeWidth > 0 ? p.strokeWidth : (float) (1 / Math.max(1e-3, g.getTransform().getScaleX()))));
			g.draw(s);
		} else g.fill(s);
		g.setComposite(AlphaComposite.SrcOver);
	}
	public void drawBitmap(Bitmap b, float left, float top, Paint p) {
		drawBitmap(b, null, new RectF(left, top, left + b.getWidth(), top + b.getHeight()), p);
	}
	public void drawBitmap(Bitmap b, Rect src, RectF dst, Paint p) {
		BufferedImage img = b.img;
		int sx = 0, sy = 0, sw = img.getWidth(), sh = img.getHeight();
		if (src != null) {
			sx = Math.max(0, src.left); sy = Math.max(0, src.top);
			sw = Math.min(img.getWidth(), src.right) - sx; sh = Math.min(img.getHeight(), src.bottom) - sy;
		}
		if (sw <= 0 || sh <= 0) return;
		BufferedImage sub = img.getSubimage(sx, sy, sw, sh);
		if (p != null && p.cf instanceof ColorMatrixColorFilter) sub = matrix(sub, ((ColorMatrixColorFilter) p.cf).m);
		float alpha = p == null ? 1 : p.getAlpha() / 255f;
		g.setComposite(AlphaComposite.getInstance(AlphaComposite.SRC_OVER, alpha));
		g.setRenderingHint(RenderingHints.KEY_INTERPOLATION, p != null && p.filter
			? RenderingHints.VALUE_INTERPOLATION_BILINEAR : RenderingHints.VALUE_INTERPOLATION_NEAREST_NEIGHBOR);
		AffineTransform at = new AffineTransform();
		at.translate(dst.left, dst.top);
		at.scale(dst.width() / sw, dst.height() / sh);
		g.drawImage(sub, at, null);
		g.setComposite(AlphaComposite.SrcOver);
	}
	private static BufferedImage matrix(BufferedImage in, float[] m) {
		BufferedImage out = new BufferedImage(in.getWidth(), in.getHeight(), BufferedImage.TYPE_INT_ARGB);
		for (int y = 0; y < in.getHeight(); y++) {
			for (int x = 0; x < in.getWidth(); x++) {
				int c = in.getRGB(x, y);
				float a = c >>> 24, r = (c >> 16) & 255, gg = (c >> 8) & 255, bb = c & 255;
				int nr = cl(m[0] * r + m[1] * gg + m[2] * bb + m[3] * a + m[4]);
				int ng = cl(m[5] * r + m[6] * gg + m[7] * bb + m[8] * a + m[9]);
				int nb = cl(m[10] * r + m[11] * gg + m[12] * bb + m[13] * a + m[14]);
				int na = cl(m[15] * r + m[16] * gg + m[17] * bb + m[18] * a + m[19]);
				out.setRGB(x, y, (na << 24) | (nr << 16) | (ng << 8) | nb);
			}
		}
		return out;
	}
	private static int cl(float v) { return v < 0 ? 0 : v > 255 ? 255 : Math.round(v); }
	private static java.awt.Color awt(int c) { return new java.awt.Color(Color.red(c), Color.green(c), Color.blue(c), Color.alpha(c)); }
}
