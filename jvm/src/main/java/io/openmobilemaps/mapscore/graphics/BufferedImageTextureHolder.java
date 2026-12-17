package io.openmobilemaps.mapscore.graphics;

import io.openmobilemaps.mapscore.graphics.util.GlTextureHelper;
import io.openmobilemaps.mapscore.shared.graphics.objects.TextureHolderInterface;

import org.jetbrains.annotations.NotNull;

import java.awt.image.BufferedImage;

/** Implementation of the TextureHolderInterface for BufferedImage and OpenGL. */
public class BufferedImageTextureHolder extends TextureHolderInterface {
    protected final BufferedImage image;
    protected int usageCounter;
    protected int textureId;

    private final boolean premultiplyAlpha;

    public BufferedImageTextureHolder(@NotNull BufferedImage image) {
        this(image, true);
    }

    public BufferedImageTextureHolder(@NotNull BufferedImage image, boolean premultiplyAlpha) {
        this.premultiplyAlpha = premultiplyAlpha;
        this.image = image;
        this.usageCounter = 0;
    }

    @Override
    public int getImageWidth() {
        return image.getWidth();
    }

    @Override
    public int getImageHeight() {
        return image.getHeight();
    }

    @Override
    public int getTextureWidth() {
        return image.getWidth();
    }

    @Override
    public int getTextureHeight() {
        return image.getHeight();
    }

    @Override
    public int attachToGraphics() {
        synchronized (this) {
            if (usageCounter == 0) {
                textureId = GlTextureHelper.createTexture(image, premultiplyAlpha);
            }
            usageCounter++;
        }
        return textureId;
    }

    @Override
    public void clearFromGraphics() {
        synchronized (this) {
            usageCounter--;
            if (usageCounter == 0) {
                GlTextureHelper.deleteTexture(textureId);
                textureId = 0;
            }
        }
    }

    @Override
    public java.nio.ByteBuffer getRetainedTextureRgbaBytes() { return getTextureRgbaBytes(); }

    @Override
    public java.nio.ByteBuffer getTextureRgbaBytes() {
        int w = image.getWidth();
        int h = image.getHeight();
        int[] pixels = GlTextureHelper.texturePixels(image, premultiplyAlpha);
        byte[] bytes = new byte[w * h * 4];
        for (int i = 0; i < pixels.length; i++) {
            int argb = pixels[i];
            bytes[i * 4] = (byte) ((argb >> 16) & 0xFF); // R
            bytes[i * 4 + 1] = (byte) ((argb >> 8) & 0xFF); // G
            bytes[i * 4 + 2] = (byte) (argb & 0xFF); // B
            bytes[i * 4 + 3] = (byte) ((argb >> 24) & 0xFF); // A
        }
        return java.nio.ByteBuffer.wrap(bytes);
    }
}
