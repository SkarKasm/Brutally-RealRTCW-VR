package android.graphics;
public class ColorMatrixColorFilter extends ColorFilter {
	final float[] m;
	public ColorMatrixColorFilter(ColorMatrix cm) { m = cm.m.clone(); }
	public ColorMatrixColorFilter(float[] a) { m = a.clone(); }
}
