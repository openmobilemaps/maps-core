package io.openmobilemaps.mapscore;

import static org.junit.jupiter.api.Assertions.assertTrue;

import io.openmobilemaps.mapscore.map.util.OffscreenMapRenderer;
import io.openmobilemaps.mapscore.map.util.Tiled2dMapVectorLayerBuilder;
import io.openmobilemaps.mapscore.shared.map.coordinates.Coord;
import io.openmobilemaps.mapscore.shared.map.coordinates.CoordinateSystemIdentifiers;
import io.openmobilemaps.mapscore.shared.map.coordinates.RectCoord;

import org.junit.jupiter.api.BeforeAll;
import org.junit.jupiter.api.Test;

import java.awt.image.BufferedImage;
import java.time.Duration;

public class LineRenderingTest {
    private static final int NUM_SAMPLES = 4;

    @BeforeAll
    public static void setUp() {
        System.setProperty("io.openmobilemaps.mapscore.debug", "true");
        MapsCore.initialize();
    }

    @Test
    public void testGradientOverridesTransparentLineColor() throws Exception {
        var renderer = new OffscreenMapRenderer(256, 256, NUM_SAMPLES);
        try {
            var map = renderer.getMap();
            new Tiled2dMapVectorLayerBuilder(map)
                    .withLayerName("gradient-alpha-test")
                    .withStyleJsonData("""
                            {"version":8,"sources":{"route":{"type":"geojson","lineMetrics":true,
                            "data":{"type":"LineString","coordinates":[[-0.01,0],[0.01,0]]}}},
                            "layers":[{"id":"bg","type":"background","paint":{"background-color":"white"}},
                            {"id":"line","type":"line","source":"route","paint":{
                            "line-width":20,"line-color":"rgba(0,0,0,0)",
                            "line-gradient":["interpolate",["linear"],["line-progress"],0,"red",1,"blue"]}}]}
                            """)
                    .build();
            map.getCamera().moveToBoundingBox(new RectCoord(
                    new Coord(CoordinateSystemIdentifiers.EPSG4326(), -0.015, 0.01, 0),
                    new Coord(CoordinateSystemIdentifiers.EPSG4326(), 0.015, -0.01, 0)),
                    0.0f, false, null, null);
            BufferedImage image = renderer.drawFrame(Duration.ofSeconds(10));
            int pixel = image.getRGB(128, 128);
            int red = (pixel >> 16) & 255;
            int green = (pixel >> 8) & 255;
            int blue = pixel & 255;
            assertTrue(red > 40 && blue > 40 && green < 30,
                    "Expected visible red/blue gradient over transparent line-color, got "
                            + Integer.toHexString(pixel));
        } finally {
            renderer.destroy();
        }
    }

}
