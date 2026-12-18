package io.openmobilemaps.mapscore.cli;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertNotNull;
import static org.junit.jupiter.api.Assertions.assertNull;
import static org.junit.jupiter.api.Assertions.assertThrows;

import com.fasterxml.jackson.databind.ObjectMapper;
import java.awt.image.BufferedImage;
import java.io.ByteArrayOutputStream;
import java.nio.ByteBuffer;
import javax.imageio.ImageIO;
import org.junit.jupiter.api.Test;

class MountainShadowLayerDescriptionTest {
    private static final ObjectMapper MAPPER = new ObjectMapper();

    @Test
    void parsesDefaultsAndTime() throws Exception {
        var defaults = MountainShadowLayerDescription.parse(MAPPER.readTree("{\"url\": \"http://tiles/{z}/{x}/{y}.webp\"}"), "shadow");
        assertEquals(0, defaults.minZoom());
        assertEquals(12, defaults.maxZoom());
        assertEquals(36, defaults.azimuths());
        assertEquals(0.6f, defaults.shadowStrength());
        assertEquals(0.5f, defaults.skyOcclusion());
        assertNull(defaults.timeMillis());

        var timed = MountainShadowLayerDescription.parse(
                MAPPER.readTree("{\"url\": \"u\", \"minZoom\": 11, \"maxZoom\": 11, \"azimuths\": 16, \"time\": \"2026-09-27T15:30:00Z\"}"),
                "shadow");
        assertEquals(11, timed.minZoom());
        assertEquals(11, timed.maxZoom());
        assertEquals(16, timed.azimuths());
        assertEquals(1790523000000L, timed.timeMillis());

        for (String json : new String[] {
                "{}",
                "{\"url\": \"u\", \"minZoom\": 13, \"maxZoom\": 12}",
                "{\"url\": \"u\", \"azimuths\": 20}",
                "{\"url\": \"u\", \"shadowStrength\": 1.5}",
                "{\"url\": \"u\", \"time\": \"today\"}"}) {
            assertThrows(IllegalArgumentException.class, () -> MountainShadowLayerDescription.parse(MAPPER.readTree(json), "shadow"), json);
        }
    }

    @Test
    void decodesGreyTilesWithoutColourConversion() throws Exception {
        int width = 12;
        BufferedImage grey = new BufferedImage(width, width, BufferedImage.TYPE_BYTE_GRAY);
        for (int y = 0; y < width; y++) {
            for (int x = 0; x < width; x++) {
                grey.getRaster().setSample(x, y, 0, y * width + x);
            }
        }
        var png = new ByteArrayOutputStream();
        ImageIO.write(grey, "png", png);
        // Loaders hand the buffer on with the position at its end.
        ByteBuffer buffer = ByteBuffer.allocateDirect(png.size());
        buffer.put(png.toByteArray());

        BufferedImage decoded = MountainShadowLayerDescription.ExactGreyTextureLoader.decode(buffer);
        assertNotNull(decoded);
        for (int y = 0; y < width; y++) {
            for (int x = 0; x < width; x++) {
                int argb = decoded.getRGB(x, y);
                int value = y * width + x;
                assertEquals(0xFF000000 | value << 16 | value << 8 | value, argb, "pixel " + x + "," + y);
            }
        }
    }
}
