// Desktop stand-in for android.graphics.LinearGradient (tools/launcher-preview only).
package android.graphics;

import java.awt.MultipleGradientPaint;
import java.awt.geom.Point2D;

public class LinearGradient extends Shader {
	public LinearGradient(float x0, float y0, float x1, float y1, int c0, int c1, TileMode t) {
		this(x0, y0, x1, y1, new int[] { c0, c1 }, null, t);
	}
	public LinearGradient(float x0, float y0, float x1, float y1, int[] colors, float[] pos, TileMode t) {
		float[] f = new float[colors.length];
		java.awt.Color[] c = new java.awt.Color[colors.length];
		for (int i = 0; i < colors.length; i++) {
			f[i] = pos != null ? pos[i] : i / (float) (colors.length - 1);
			if (i > 0 && f[i] <= f[i - 1]) f[i] = Math.min(1f, f[i - 1] + 1e-4f);
			c[i] = new java.awt.Color(Color.red(colors[i]), Color.green(colors[i]), Color.blue(colors[i]), Color.alpha(colors[i]));
		}
		awt = new java.awt.LinearGradientPaint(new Point2D.Float(x0, y0), new Point2D.Float(x1, y1), f, c, MultipleGradientPaint.CycleMethod.NO_CYCLE);
	}
}
