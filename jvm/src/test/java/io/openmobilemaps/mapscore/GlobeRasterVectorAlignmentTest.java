package io.openmobilemaps.mapscore;

import static org.junit.jupiter.api.Assertions.assertTrue;

import io.openmobilemaps.mapscore.map.loader.BaseDataLoader;
import io.openmobilemaps.mapscore.map.util.OffscreenMapRenderer;
import io.openmobilemaps.mapscore.shared.graphics.common.Color;
import io.openmobilemaps.mapscore.shared.map.Camera3dConfig;
import io.openmobilemaps.mapscore.shared.map.CameraInterpolation;
import io.openmobilemaps.mapscore.shared.map.CameraInterpolationValue;
import io.openmobilemaps.mapscore.shared.map.MapCamera3dMode;
import io.openmobilemaps.mapscore.shared.map.MapConfig;
import io.openmobilemaps.mapscore.shared.map.coordinates.Coord;
import io.openmobilemaps.mapscore.shared.map.coordinates.CoordinateSystemIdentifiers;
import io.openmobilemaps.mapscore.shared.map.coordinates.CoordinateSystemFactory;
import io.openmobilemaps.mapscore.shared.map.coordinates.RectCoord;
import io.openmobilemaps.mapscore.shared.map.layers.ColorStateList;
import io.openmobilemaps.mapscore.shared.map.layers.SizeType;
import io.openmobilemaps.mapscore.shared.map.layers.line.LineCapType;
import io.openmobilemaps.mapscore.shared.map.layers.line.LineFactory;
import io.openmobilemaps.mapscore.shared.map.layers.line.LineJoinType;
import io.openmobilemaps.mapscore.shared.map.layers.line.LineLayerInterface;
import io.openmobilemaps.mapscore.shared.map.layers.line.LineStyle;
import io.openmobilemaps.mapscore.shared.map.layers.tiled.DefaultTiled2dMapLayerConfigs;
import io.openmobilemaps.mapscore.shared.map.layers.tiled.raster.Tiled2dMapRasterLayerInterface;
import io.openmobilemaps.mapscore.shared.map.loader.LoaderInterface;
import io.openmobilemaps.mapscore.shared.map.loader.LoaderStatus;

import org.jetbrains.annotations.NotNull;
import org.jetbrains.annotations.Nullable;
import org.junit.jupiter.api.BeforeAll;
import org.junit.jupiter.api.Test;

import java.awt.Graphics2D;
import java.awt.image.BufferedImage;
import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.time.Duration;
import java.util.ArrayList;
import java.util.concurrent.CompletableFuture;

import javax.imageio.ImageIO;

public class GlobeRasterVectorAlignmentTest {
    private static final double MERCATOR_MIDPOINT_LATITUDE =
            Math.toDegrees(Math.atan(Math.sinh(Math.PI / 2.0)));

    @BeforeAll
    public static void setUp() {
        System.setProperty("io.openmobilemaps.mapscore.debug", "true");
        MapsCore.initialize();
    }

    @Test
    public void webMercatorRasterAlignsWithVectorOnGlobe() throws Exception {
        var renderer =
                new OffscreenMapRenderer(
                        800,
                        800,
                        4,
                        new MapConfig(CoordinateSystemFactory.getUnitSphereSystem()),
                        2 * 90.714286f,
                        true);
        try {
            var map = renderer.getMap();
            map.setBackgroundColor(new Color(0.01f, 0.01f, 0.02f, 1.0f));

            var loaders = new ArrayList<LoaderInterface>();
            loaders.add(new TestRasterLoader());
            var config =
                    DefaultTiled2dMapLayerConfigs.webMercatorCustom(
                            "alignment", "test://{z}/{x}/{y}", null, 1, 1);
            var raster = Tiled2dMapRasterLayerInterface.create(config, loaders);
            raster.setAlpha(0.65f);
            raster.set3dSubdivisionFactor(5);
            map.addLayer(raster.asLayerInterface());
            addLatitudeLine(map);

            map.getCamera()
                    .moveToBoundingBox(
                            new RectCoord(
                                    coord(5.0, 82.0),
                                    coord(175.0, 35.0)),
                            0.0f,
                            false,
                            null,
                            null);
            configureCamera(map.getCamera().asMapCamera3d());

            var image = renderer.drawFrame(Duration.ofSeconds(5));
            GoldenImageAssertions.assertImageMatchesGolden(
                    GlobeRasterVectorAlignmentTest.class, image, "alignment");
            assertAligned(image);
        } finally {
            renderer.destroy();
        }
    }

    private static void addLatitudeLine(io.openmobilemaps.mapscore.shared.map.MapInterface map) {
        var coordinates = new ArrayList<Coord>();
        for (int longitude = 5; longitude <= 175; longitude += 5) {
            coordinates.add(coord(longitude, MERCATOR_MIDPOINT_LATITUDE));
        }

        var cyan = new Color(0.0f, 1.0f, 1.0f, 0.75f);
        var transparent = new Color(0.0f, 0.0f, 0.0f, 0.0f);
        var style =
                new LineStyle(
                        new ColorStateList(cyan, cyan),
                        new ColorStateList(transparent, transparent),
                        1.0f,
                        0.0f,
                        SizeType.SCREEN_PIXEL,
                        5.0f,
                        0.0f,
                        new ArrayList<>(),
                        0.0f,
                        0.0f,
                        LineCapType.ROUND,
                        LineJoinType.ROUND,
                        0.0f,
                        false,
                        0.0f);
        LineLayerInterface layer = LineLayerInterface.create();
        layer.add(LineFactory.createLine("mercator-midpoint", coordinates, style));
        map.addLayer(layer.asLayerInterface());
    }

    private static Coord coord(double longitude, double latitude) {
        return new Coord(CoordinateSystemIdentifiers.EPSG4326(), longitude, latitude, 0.0);
    }

    private static void configureCamera(
            io.openmobilemaps.mapscore.shared.map.MapCamera3dInterface camera) {
        assertTrue(camera != null, "Expected a 3D camera");
        camera.setCameraMode(MapCamera3dMode.ORBIT);
        camera.setCameraConfig(
                new Camera3dConfig(
                        "raster_vector_alignment",
                        false,
                        null,
                        0,
                        200_000_000.0f,
                        1_000.0f,
                        constantInterpolation(20.0f),
                        constantInterpolation(0.0f)),
                null,
                null,
                null);
    }

    private static CameraInterpolation constantInterpolation(float value) {
        var stops = new ArrayList<CameraInterpolationValue>();
        stops.add(new CameraInterpolationValue(0.0f, value));
        stops.add(new CameraInterpolationValue(1.0f, value));
        return new CameraInterpolation(stops);
    }

    private static void assertAligned(BufferedImage image) {
        int vectorPixels = 0;
        int alignedPixels = 0;
        for (int y = 0; y < image.getHeight(); y++) {
            for (int x = 0; x < image.getWidth(); x++) {
                if (isCyan(image.getRGB(x, y))) {
                    vectorPixels++;
                    if (hasYellowNearby(image, x, y, 12)) {
                        alignedPixels++;
                    }
                }
            }
        }

        assertTrue(vectorPixels > 100, "Vector latitude line was not rendered");
        assertTrue(
                alignedPixels >= vectorPixels * 0.85,
                "Only " + alignedPixels + "/" + vectorPixels
                        + " vector pixels overlap the Web Mercator raster band");
    }

    private static boolean hasYellowNearby(BufferedImage image, int centerX, int centerY, int radius) {
        for (int y = Math.max(0, centerY - radius);
                y <= Math.min(image.getHeight() - 1, centerY + radius);
                y++) {
            for (int x = Math.max(0, centerX - radius);
                    x <= Math.min(image.getWidth() - 1, centerX + radius);
                    x++) {
                if (isYellow(image.getRGB(x, y))) {
                    return true;
                }
            }
        }
        return false;
    }

    private static boolean isCyan(int color) {
        return ((color >> 8) & 0xff) > 150
                && (color & 0xff) > 150
                && ((color >> 16) & 0xff) < 100;
    }

    private static boolean isYellow(int color) {
        return ((color >> 16) & 0xff) > 150
                && ((color >> 8) & 0xff) > 120
                && (color & 0xff) < 120;
    }

    private static final class TestRasterLoader extends BaseDataLoader {
        private final byte[] png = createTile();

        @Override
        protected @NotNull CompletableFuture<LoadResult> fetchData(
                @NotNull String url, @Nullable String etag) {
            return CompletableFuture.completedFuture(
                    new LoadResult(
                            url,
                            new ByteArrayInputStream(png),
                            null,
                            LoaderStatus.OK,
                            null));
        }

        private static byte[] createTile() {
            try {
                var image = new BufferedImage(256, 256, BufferedImage.TYPE_INT_ARGB);
                Graphics2D graphics = image.createGraphics();
                graphics.setColor(new java.awt.Color(32, 48, 86));
                graphics.fillRect(0, 0, 256, 256);
                graphics.setColor(new java.awt.Color(255, 205, 35));
                graphics.fillRect(0, 118, 256, 20);
                graphics.dispose();

                var output = new ByteArrayOutputStream();
                ImageIO.write(image, "png", output);
                return output.toByteArray();
            } catch (Exception exception) {
                throw new AssertionError(exception);
            }
        }
    }
}
