package android.graphics;
public class ColorMatrix {
	final float[] m = new float[20];
	public ColorMatrix(float[] src) { System.arraycopy(src, 0, m, 0, 20); }
}
