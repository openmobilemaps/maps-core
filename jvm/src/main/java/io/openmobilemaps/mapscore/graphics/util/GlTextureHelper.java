package io.openmobilemaps.mapscore.graphics.util;

import java.awt.image.BufferedImage;
import java.awt.image.DataBufferInt;

public class GlTextureHelper {
    private GlTextureHelper() {
        // Prevent instantiation of utility class
    }

    public static int createTexture(BufferedImage image) {
        return createTexture(image, false);
    }

    public static int createTexture(BufferedImage image, boolean premultiplyAlpha) {
        return createTextureARGB(texturePixels(image, premultiplyAlpha), image.getWidth(), image.getHeight());
    }

    public static int[] texturePixels(BufferedImage image, boolean premultiplyAlpha) {
        int width = image.getWidth();
        int height = image.getHeight();
        if (!premultiplyAlpha || !image.getColorModel().hasAlpha()) {
            return image.getRGB(0, 0, width, height, null, 0, width);
        }
        var argb = new BufferedImage(width, height, BufferedImage.TYPE_INT_ARGB);
        int[] pixels = ((DataBufferInt) argb.getRaster().getDataBuffer()).getData();
        image.getRGB(0, 0, width, height, pixels, 0, width);
        argb.coerceData(true);
        return pixels;
    }

    public static native void deleteTexture(int textureId);

    private static native int createTextureARGB(int[] data, int width, int height);
}
