package io.openmobilemaps.mapscore.cli;

import org.junit.jupiter.api.Test;

import java.nio.file.Path;
import java.nio.file.Files;
import org.junit.jupiter.api.io.TempDir;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertNull;
import static org.junit.jupiter.api.Assertions.assertThrows;

class MapRenderCLITest {
    @TempDir Path temporaryDirectory;

    @Test
    void parsesMigratedNativeLineStyles() throws Exception {
        Path root = Path.of("../../tests/geometry/native-lines");
        for (String mode : new String[] {"planar", "globe"}) {
            var lines = (LineLayerDescription) new MapRenderCLI.LayerInput.Json(
                    root.resolve(mode).resolve("lines.json").toString()).describe(0);
            assertEquals(19, lines.lines().size());
            var mapWidth = lines.lines().getLast().style().nativeStyle();
            assertEquals(io.openmobilemaps.mapscore.shared.map.layers.SizeType.MAP_UNIT, mapWidth.getWidthType());
            assertEquals(mode.equals("globe") ? 0.0025f : 18.0f, mapWidth.getWidth());
        }
    }

    @Test
    void readsResolvedCorpusConfigurationAndState() throws Exception {
        Path config = temporaryDirectory.resolve("config.json");
        Files.writeString(config, """
                {"width":640,"height":480,"pixelsPerInch":160,"timeout":0.75,
                 "bounds":[7.4,46.9,7.5,47.0],"boundsPaddingPc":0.1,
                 "camera":{"cameraZoom":1000000,"bearing":32},
                 "globalState":{"selectedRouteIds":["route-b"]},
                 "featureState":[{"identifier":"42","properties":{"enabled":true}}]}
                """);
        var options = MapRenderCLI.parse(new String[] {"--style", "anything.json", "--config", config.toString(),
                "--fixtures", temporaryDirectory.toString(), "--output", "out.png"});
        assertEquals(640, options.width());
        assertEquals(160, options.configuration().pixelsPerInch());
        assertEquals(0.75, options.timeoutSeconds());
        assertEquals(0.1f, options.configuration().boundsPaddingPc());
        assertEquals(32.0f, options.configuration().camera().bearing());
        assertEquals(1000000.0, options.configuration().camera().cameraZoom());
        assertEquals(1, options.configuration().globalState().size());
        assertEquals("42", options.configuration().featureState().getFirst().identifier());
        assertEquals(temporaryDirectory.toAbsolutePath().normalize(), options.fixtures());
    }

    @Test
    void flagsOverrideConfigRegardlessOfOrder() throws Exception {
        Path config = temporaryDirectory.resolve("config.json");
        Files.writeString(config, """
                {"width":640,"height":480,"pixelsPerInch":160,"bounds":[0,0,1,1]}
                """);
        var options = MapRenderCLI.parse(new String[] {"--style", "style.json", "--width", "800", "--ppi", "320",
                "--center", "8,47", "--zoom", "200000", "--config", config.toString(), "--output", "out.png"});
        assertEquals(800, options.width());
        assertEquals(320, options.configuration().pixelsPerInch());
        assertNull(options.bounds());
        assertEquals(8, options.center().longitude());
    }

    @Test
    void rejectsInvalidConfigBeforeRendering() throws Exception {
        Path config = temporaryDirectory.resolve("config.json");
        for (String json : new String[] {"[]", "{broken", "{\"$matrix\":{}}",
                "{\"bounds\":[0,0,1,1],\"camera\":{\"pitch\":30}}",
                "{\"bounds\":[0,0,1,1],\"camera\":{\"bearing\":\"bad\"}}"}) {
            Files.writeString(config, json);
            assertThrows(MapRenderCLI.UsageException.class, () -> MapRenderCLI.parse(new String[] {
                    "--style", "style.json", "--config", config.toString(), "--output", "out.png"}));
        }
    }

    @Test
    void rejectsFixtureTraversal() {
        assertThrows(IllegalArgumentException.class, () -> MapRenderCLI.fixturePath(temporaryDirectory, "../outside.json"));
    }

    @Test
    void rejectsConflictingCameraFlagsInEitherOrder() {
        for (String[] flags : new String[][] {{"--bounds", "0,0,1,1", "--center", "8,47", "--zoom", "1000"},
                {"--zoom", "1000", "--bounds", "0,0,1,1"}}) {
            var arguments = new java.util.ArrayList<>(java.util.List.of("--style", "style.json", "--output", "out.png"));
            arguments.addAll(java.util.List.of(flags));
            assertThrows(MapRenderCLI.UsageException.class, () -> MapRenderCLI.parse(arguments.toArray(String[]::new)));
        }
    }

    @Test
    void parsesBoundsRender() throws Exception {
        MapRenderCLI.Options options = MapRenderCLI.parse(new String[] {
                "--style", "https://example.com/style.json",
                "--output", "render.png",
                "--bounds", "7.99,46.35,8.15,46.45",
                "--width", "800",
                "--height", "600",
                "--samples", "4",
                "--timeout", "60"
        });

        assertEquals(1, options.layers().size());
        assertEquals(Path.of("render.png"), options.output());
        assertEquals(7.99, options.bounds().minLongitude());
        assertEquals(46.45, options.bounds().maxLatitude());
        assertEquals(800, options.width());
        assertEquals(600, options.height());
        assertEquals(4, options.samples());
        assertEquals(60, options.timeoutSeconds());
    }

    @Test
    void parsesCenterAndRawCameraZoom() throws Exception {
        MapRenderCLI.Options options = MapRenderCLI.parse(new String[] {
                "--style", "style.json",
                "--output", "render.png",
                "--center", "8.5417,47.3769",
                "--zoom", "210000"
        });

        assertEquals(8.5417, options.center().longitude());
        assertEquals(47.3769, options.center().latitude());
        assertEquals(210000.0, options.zoom());
    }

    @Test
    void rejectsIncompleteCameraSelection() {
        assertThrows(MapRenderCLI.UsageException.class, () -> MapRenderCLI.parse(new String[] {
                "--style", "style.json", "--output", "render.png", "--center", "8.5,47.3"
        }));
    }

    @Test
    void rejectsInvalidBounds() {
        assertThrows(MapRenderCLI.UsageException.class, () -> MapRenderCLI.parse(new String[] {
                "--style", "style.json", "--output", "render.png", "--bounds", "8.2,46.4,8.1,46.5"
        }));
    }

    @Test
    void parsesRasterAndElevatedRasterLayerDescriptions() throws Exception {
        MapRenderCLI.Options options = MapRenderCLI.parse(new String[] {
                "--layer", "{\"type\":\"raster\",\"url\":\"https://example.com/{z}/{x}/{y}.png\",\"maxZoom\":18}",
                "--layer", "{\"type\":\"elevated-raster\",\"url\":\"https://example.com/{z}/{x}/{y}.jpg\",\"elevationUrl\":\"https://example.com/dem/{z}/{x}/{y}.webp\",\"subdivisionFactor\":5}",
                "--output", "render.png", "--bounds", "7.9,46.3,8.2,46.5", "--is3d", "--output-mode", "sampling", "--tile-scale-factor", "2"
        });

        assertEquals(2, options.layers().size());
        assertEquals(MapRenderCLI.OutputMode.SAMPLING, options.outputMode());
        assertEquals(2.0f, options.tileScaleFactor());
        assertEquals(true, options.is3D());
        assertEquals(18, ((MapRenderCLI.RasterLayer) options.layers().get(0).describe(0)).maxZoom());
        assertEquals(5, ((MapRenderCLI.ElevatedRasterLayer) options.layers().get(1).describe(1)).subdivisionFactor());
    }

    @Test
    void createsLayerZoomInfoWithRequestedTileScale() {
        assertNull(MapRenderCLI.vectorZoomInfoOverrides(1.0f));
        assertEquals(2.0f, MapRenderCLI.vectorZoomInfoOverrides(2.0f).getZoomLevelScaleFactor());
        assertEquals(2.0f, MapRenderCLI.rasterZoomInfo(2.0f).getZoomLevelScaleFactor());
    }
}
