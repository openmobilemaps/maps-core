package io.openmobilemaps.mapscore.cli;

import com.fasterxml.jackson.databind.JsonNode;
import com.fasterxml.jackson.databind.ObjectMapper;
import com.fasterxml.jackson.databind.node.ObjectNode;
import io.openmobilemaps.mapscore.shared.map.Camera3dConfig;
import io.openmobilemaps.mapscore.shared.map.CameraInterpolation;
import io.openmobilemaps.mapscore.shared.map.CameraInterpolationValue;
import io.openmobilemaps.mapscore.MapsCore;
import io.openmobilemaps.mapscore.map.util.OffscreenMapRenderer;
import io.openmobilemaps.mapscore.map.util.Tiled2dMapVectorLayerBuilder;
import io.openmobilemaps.mapscore.shared.map.coordinates.Coord;
import io.openmobilemaps.mapscore.shared.map.coordinates.CoordinateSystemIdentifiers;
import io.openmobilemaps.mapscore.shared.map.coordinates.CoordinateSystemFactory;
import io.openmobilemaps.mapscore.shared.map.coordinates.RectCoord;
import io.openmobilemaps.mapscore.shared.map.MapConfig;
import io.openmobilemaps.mapscore.shared.map.layers.tiled.DefaultTiled2dMapLayerConfigs;
import io.openmobilemaps.mapscore.shared.map.layers.tiled.Tiled2dMapZoomInfo;
import io.openmobilemaps.mapscore.shared.map.layers.tiled.Tiled2dMapZoomInfoOverrides;
import io.openmobilemaps.mapscore.shared.map.layers.tiled.raster.Tiled2dMapRasterLayerInterface;
import io.openmobilemaps.mapscore.shared.map.loader.LoaderInterface;
import io.openmobilemaps.mapscore.map.loader.HttpDataLoader;

import javax.imageio.ImageIO;
import java.io.IOException;
import java.net.URI;
import java.net.URL;
import java.net.URLClassLoader;
import java.nio.file.Files;
import java.nio.file.Path;
import java.time.Duration;
import java.util.ArrayList;
import java.util.List;

/** Linux OpenGL/OSMesa implementation of omm-render for still-image rendering. */
public final class MapRenderCLI {
    private static final String USAGE = """
            Usage: omm-render (--style <input> | --layer <json>)... --output <png> (--bounds <minLon,minLat,maxLon,maxLat> | --center <lon,lat> --zoom <cameraZoom>) [options]

            Renders a 2D MapLibre vector style with the JVM OpenGL/OSMesa backend.

              --style <input>       HTTP(S) URL, local JSON file, or inline MapLibre style JSON
              --layer <json>        inline JSON or a JSON file: vector, line, raster, elevated-raster, or mountain-shadow
              --config <json>       resolved rendering configuration; CLI flags override it
              --fixtures <dir>      local fixture root; disables network access
              --ppi <number>        pixels per inch
              --output <path>       PNG output path
              --bounds <a,b,c,d>    min longitude, min latitude, max longitude, max latitude
              --center <lon,lat>    camera center; requires --zoom (raw MapCamera zoom)
              --zoom <value>        raw MapCamera zoom for --center
              --width <px>          output width (default: 1024)
              --height <px>         output height (default: 768)
              --samples <count>     MSAA samples (default: 4)
              --timeout <seconds>   layer readiness timeout (default: 30)
              --is3d / --is2d        use globe/displaced rendering or planar rendering
              --output-mode <mode>  color (default) or sampling (raster source-texel diagnostic)
              --tile-scale-factor <f> raise tile LOD, e.g. 2 for 2x-resolution output
              --font-dir <dir>      directory containing <font>.json and <font>.png files
              --help                show this help

            Raster layers use {"type":"raster","url":".../{z}/{x}/{y}.png","maxZoom":20}.
            Elevated raster layers additionally require elevationUrl and accept elevationMinZoom,
            elevationMaxZoom and subdivisionFactor. Mountain shadow layers (MapsXR) use grid-layout horizon tiles (WebP or PNG):
            {"type":"mountain-shadow","url":".../horizon/{z}/{x}/{y}.webp","minZoom":0,"maxZoom":12,"azimuths":36,
            "shadowStrength":0.6,"skyOcclusion":0.5,"time":"2026-09-27T15:00:00Z"} (time defaults to now);
            they need is3d, follow the elevated-raster layer they lie on and darken the layers listed before them. Depth images and movie export are not yet
            implemented for the OSMesa backend.
            """;

    private static final ObjectMapper JSON = new ObjectMapper();

    private MapRenderCLI() {}

    public static void main(String[] args) {
        try {
            Options options = parse(args);
            render(options);
        } catch (UsageException exception) {
            if (!exception.getMessage().isEmpty()) {
                System.err.println("omm-render: " + exception.getMessage());
            }
            System.err.print(USAGE);
            System.exit(exception.showHelp ? 0 : 2);
        } catch (Exception exception) {
            System.err.println("omm-render failed: " + exception.getMessage());
            exception.printStackTrace(System.err);
            System.exit(1);
        }
    }

    static Options parse(String[] args) throws UsageException {
        ObjectNode config = readConfig(args);
        List<LayerInput> layers = new ArrayList<>();
        Path output = null;
        Bounds bounds = config.has("bounds") ? Bounds.parse(coordinates(config.get("bounds"), 4, "bounds")) : null;
        Center center = bounds == null && config.path("camera").has("center") ? Center.parse(coordinates(config.path("camera").get("center"), 2, "camera.center")) : null;
        Double zoom = center == null ? null : config.path("camera").has("cameraZoom") ? parseDouble(config.path("camera").get("cameraZoom").asText(), "cameraZoom") : null;
        int width = parsePositiveInt(config.path("width").asText("1024"), "width");
        int height = parsePositiveInt(config.path("height").asText("768"), "height");
        int samples = 4;
        double timeoutSeconds = positiveDouble(config.path("timeout").asText("30"), "timeout");
        float pixelsPerInch = parsePositiveFloat(config.path("pixelsPerInch").asText("181.42857"), "pixelsPerInch");
        Path fixtures = null;
        boolean explicitBounds = false;
        boolean explicitCenter = false;
        boolean explicitZoom = false;
        Path fontDirectory = null;
        boolean is3D = config.path("is3d").asBoolean(false);
        OutputMode outputMode = OutputMode.COLOR;
        float tileScaleFactor = 1.0f;

        for (int index = 0; index < args.length; index++) {
            String option = args[index];
            if ("--help".equals(option)) {
                throw UsageException.help();
            }
            if ("--is3d".equals(option)) {
                is3D = true;
                continue;
            }
            if ("--is2d".equals(option)) {
                is3D = false;
                continue;
            }
            String value = switch (option) {
                case "--config", "--fixtures", "--ppi", "--style", "--layer", "--output", "--bounds", "--center", "--zoom", "--width", "--height", "--samples", "--timeout", "--font-dir", "--output-mode", "--tile-scale-factor" -> nextValue(args, ++index, option);
                default -> throw new UsageException("unknown option " + option);
            };
            switch (option) {
                case "--config" -> { /* Loaded before flags, independent of argument order. */ }
                case "--fixtures" -> fixtures = Path.of(value).toAbsolutePath().normalize();
                case "--ppi" -> pixelsPerInch = parsePositiveFloat(value, option);
                case "--style" -> layers.add(new LayerInput.Style(value));
                case "--layer" -> layers.add(new LayerInput.Json(value));
                case "--output" -> output = Path.of(value);
                case "--bounds" -> { bounds = Bounds.parse(value); center = null; if (!explicitZoom) zoom = null; explicitBounds = true; }
                case "--center" -> { center = Center.parse(value); bounds = null; explicitCenter = true; }
                case "--zoom" -> { zoom = parseDouble(value, option); explicitZoom = true; }
                case "--width" -> width = parsePositiveInt(value, option);
                case "--height" -> height = parsePositiveInt(value, option);
                case "--samples" -> samples = parseSamples(value);
                case "--timeout" -> timeoutSeconds = positiveDouble(value, option);
                case "--font-dir" -> fontDirectory = Path.of(value);
                case "--output-mode" -> outputMode = OutputMode.parse(value);
                case "--tile-scale-factor" -> tileScaleFactor = parsePositiveFloat(value, option);
                default -> throw new AssertionError("validated option is missing a handler");
            }
        }

        if (explicitBounds && explicitCenter) throw new UsageException("--bounds and --center are mutually exclusive");
        if (layers.isEmpty()) {
            throw new UsageException("at least one --style or --layer is required");
        }
        if (output == null) {
            throw new UsageException("--output is required");
        }
        if ((bounds == null) == (center == null)) {
            throw new UsageException("specify exactly one of --bounds or --center with --zoom");
        }
        if (center != null && zoom == null) {
            throw new UsageException("--center requires --zoom");
        }
        if (bounds != null && zoom != null) {
            throw new UsageException("--zoom can only be used with --center");
        }
        if (zoom != null && zoom <= 0) throw new UsageException("--zoom must be positive");
        if (fixtures != null && !Files.isDirectory(fixtures)) throw new UsageException("--fixtures must be an existing directory");
        config.put("width", width).put("height", height).put("pixelsPerInch", pixelsPerInch).put("timeout", timeoutSeconds).put("is3d", is3D);
        if (bounds != null) config.set("bounds", JSON.valueToTree(List.of(bounds.minLongitude(), bounds.minLatitude(), bounds.maxLongitude(), bounds.maxLatitude())));
        else config.remove("bounds");
        try {
            return new Options(layers, output, bounds, center, zoom, width, height, samples, timeoutSeconds, fontDirectory, is3D, outputMode, tileScaleFactor, fixtures, RenderingConfiguration.fromJson(config));
        } catch (IllegalArgumentException exception) {
            throw new UsageException(exception.getMessage());
        }
    }

    private static void render(Options options) throws Exception {
        MapsCore.initialize();
        try (URLClassLoader fontClassLoader = createFontClassLoader(options.fontDirectory())) {
            OffscreenMapRenderer renderer = new OffscreenMapRenderer(
                    options.width(), options.height(), options.samples(),
                    new MapConfig(options.is3D() ? CoordinateSystemFactory.getUnitSphereSystem() : CoordinateSystemFactory.getEpsg3857System()),
                    options.configuration().pixelsPerInch(), options.is3D());
            try {
                float[] clear = options.configuration().clearColor();
                if (clear != null) renderer.getMap().setBackgroundColor(
                        new io.openmobilemaps.mapscore.shared.graphics.common.Color(clear[0], clear[1], clear[2], clear[3]));
                addLayers(renderer, options, fontClassLoader);
                configureCamera(renderer, options);
                Path parent = options.output().toAbsolutePath().getParent();
                if (parent != null) {
                    Files.createDirectories(parent);
                }
                if (!ImageIO.write(renderer.drawFrame(Duration.ofMillis((long) Math.ceil(options.timeoutSeconds() * 1000))), "png", options.output().toFile())) {
                    throw new IOException("no PNG writer is available");
                }
            } finally {
                renderer.destroy();
            }
        }
    }

    private static void addLayers(OffscreenMapRenderer renderer, Options options, URLClassLoader fontClassLoader) throws Exception {
        int index = 0;
        List<LayerDescription> descriptions = new ArrayList<>();
        ElevatedRasterLayer firstElevated = null;
        boolean vectorTerrain = false;
        for (LayerInput input : options.layers()) {
            LayerDescription description = input.describe(index++);
            descriptions.add(description);
            if (description instanceof ElevatedRasterLayer elevated) {
                if (firstElevated == null) firstElevated = elevated;
                else if (!sameTerrainSource(firstElevated, elevated)) {
                    throw new UsageException("elevated-raster layers define different DEM sources; use one elevation URL, zoom range, and availability URL");
                }
            }
        }
        if (firstElevated != null) {
            for (int i = 0; i < descriptions.size(); i++) {
                if (descriptions.get(i) instanceof VectorLayer vector) {
                    vectorTerrain |= declaresTerrain(readStyleDocument(vector.style(), options.layers().get(i), options));
                }
            }
        }
        if (firstElevated != null && !vectorTerrain) {
            var terrain = new Tiled2dMapVectorLayerBuilder(renderer.getMap())
                    .withLayerName("omm-render-terrain")
                    .withStyleJsonData(terrainStyle(firstElevated, options.tileScaleFactor()));
            if (options.fixtures() == null) terrain.withHttpLoader();
            else terrain.withLoader(new FixtureDataLoader(options.fixtures()));
            terrain.build();
        }

        MountainShadowLayerDescription.Terrain terrain = null;
        index = 0;
        for (LayerDescription description : descriptions) {
            LayerInput input = options.layers().get(index++);
            if (description instanceof VectorLayer vector) {
                Tiled2dMapVectorLayerBuilder layer = new Tiled2dMapVectorLayerBuilder(renderer.getMap())
                        .withLayerName(vector.name())
                        .withZoomInfoOverrides(vectorZoomInfoOverrides(options.tileScaleFactor()));
                if (options.fixtures() != null) {
                    configureFixtures(layer, vector.style(), input, options);
                } else {
                    layer.withHttpLoader();
                    configureStyle(layer, vector.style());
                }
                if (fontClassLoader != null) {
                    Path fontDirectory = options.fontDirectory().toAbsolutePath().normalize();
                    layer.withFontLoader(fontClassLoader, fontDirectory.getFileName().toString(), null);
                }
                var built = layer.build();
                built.setGlobalState(options.configuration().globalState());
                for (RenderingConfiguration.FeatureState state : options.configuration().featureState()) {
                    built.setFeatureState(state.identifier(), state.properties());
                }
            } else if (description instanceof StencilLayerDescription stencil) {
                stencil.addTo(renderer.getMap());
            } else if (description instanceof LineLayerDescription lines) {
                lines.addTo(renderer.getMap());
            } else if (description instanceof RasterLayer raster) {
                Tiled2dMapRasterLayerInterface layer = createRasterLayer(raster, options);
                renderer.getMap().addLayer(layer.asLayerInterface());
            } else if (description instanceof ElevatedRasterLayer raster) {
                ElevatedRaster elevated = createElevatedRasterLayer(raster, options);
                renderer.getMap().addLayer(elevated.layer().asLayerInterface());
                terrain = elevated.terrain();
            } else if (description instanceof MountainShadowLayerDescription shadow) {
                if (!options.is3D()) throw new UsageException("mountain-shadow requires --is3d");
                if (terrain == null) throw new UsageException("mountain-shadow must follow the elevated-raster layer it lies on");
                var loaders = new ArrayList<LoaderInterface>();
                loaders.add(options.fixtures() == null ? new HttpDataLoader() : new FixtureDataLoader(options.fixtures()));
                shadow.addTo(renderer.getMap(), loaders, terrain);
            }
        }
    }

    private static Tiled2dMapRasterLayerInterface createRasterLayer(RasterLayer raster, Options options) {
        var config = DefaultTiled2dMapLayerConfigs.webMercatorCustom(raster.name(), raster.url(), rasterZoomInfo(options.tileScaleFactor()), raster.minZoom(), raster.maxZoom());
        var loaders = new ArrayList<LoaderInterface>();
        loaders.add(options.fixtures() == null ? new HttpDataLoader() : new FixtureDataLoader(options.fixtures()));
        Tiled2dMapRasterLayerInterface layer = options.outputMode() == OutputMode.SAMPLING
                ? Tiled2dMapRasterLayerInterface.createWithSamplingVisualization(config, loaders)
                : Tiled2dMapRasterLayerInterface.create(config, loaders);
        return layer;
    }

    /** An elevated raster layer and its geometry density for following mountain-shadow layers. */
    private record ElevatedRaster(Tiled2dMapRasterLayerInterface layer, MountainShadowLayerDescription.Terrain terrain) {}

    private static ElevatedRaster createElevatedRasterLayer(ElevatedRasterLayer raster, Options options) {
        Tiled2dMapZoomInfo zoomInfo = rasterZoomInfo(options.tileScaleFactor());
        var config = DefaultTiled2dMapLayerConfigs.webMercatorCustom(raster.name(), raster.url(), zoomInfo, raster.minZoom(), raster.maxZoom());
        var loaders = new ArrayList<LoaderInterface>();
        loaders.add(options.fixtures() == null ? new HttpDataLoader() : new FixtureDataLoader(options.fixtures()));
        Tiled2dMapRasterLayerInterface layer = options.outputMode() == OutputMode.SAMPLING
                ? Tiled2dMapRasterLayerInterface.createWithSamplingVisualization(config, loaders)
                : Tiled2dMapRasterLayerInterface.create(config, loaders);
        layer.set3dSubdivisionFactor(raster.subdivisionFactor());
        return new ElevatedRaster(layer, new MountainShadowLayerDescription.Terrain(raster.subdivisionFactor()));
    }

    private static boolean sameTerrainSource(ElevatedRasterLayer first, ElevatedRasterLayer other) {
        return first.elevationUrl().equals(other.elevationUrl())
                && first.elevationMinZoom() == other.elevationMinZoom()
                && first.elevationMaxZoom() == other.elevationMaxZoom()
                && java.util.Objects.equals(first.availabilityUrl(), other.availabilityUrl());
    }

    private static String terrainStyle(ElevatedRasterLayer raster, float tileScaleFactor) throws IOException {
        ObjectNode style = JSON.createObjectNode();
        style.put("version", 8);
        ObjectNode source = style.putObject("sources").putObject("terrain");
        source.put("type", "raster-dem");
        source.putArray("tiles").add(raster.elevationUrl());
        source.put("encoding", "terrarium");
        source.put("minzoom", raster.elevationMinZoom());
        source.put("maxzoom", raster.elevationMaxZoom());
        source.put("zoomLevelScaleFactor", tileScaleFactor);
        source.put("adaptScaleToScreen", false);
        source.put("underzoom", true);
        source.put("overzoom", true);
        if (raster.availabilityUrl() != null) source.put("availabilityUrl", raster.availabilityUrl());
        style.putObject("terrain").put("source", "terrain").put("exaggeration", 1);
        style.putArray("layers");
        return JSON.writeValueAsString(style);
    }

    private static boolean declaresTerrain(String styleDocument) throws IOException {
        JsonNode style = JSON.readTree(styleDocument);
        if (style == null) return false;
        String sourceName = style.path("terrain").path("source").asText();
        return !sourceName.isEmpty() && "raster-dem".equals(style.path("sources").path(sourceName).path("type").asText());
    }

    private static String readStyleDocument(String style, LayerInput input, Options options) throws IOException {
        if (style.stripLeading().startsWith("{")) return style;
        if (options.fixtures() != null) {
            Path root = options.fixtures();
            if (style.startsWith("fixture://")) return Files.readString(fixturePath(root, style.substring(10)));
            Path path = Path.of(style);
            if (!path.isAbsolute() && input instanceof LayerInput.Json json && !json.value().stripLeading().startsWith("{")) {
                path = Path.of(json.value()).toAbsolutePath().getParent().resolve(path);
            }
            return Files.readString(path);
        }
        Path path = Path.of(style);
        if (Files.isRegularFile(path)) return Files.readString(path);
        if (style.startsWith("http://") || style.startsWith("https://")) {
            try (var stream = URI.create(style).toURL().openStream()) {
                return new String(stream.readAllBytes(), java.nio.charset.StandardCharsets.UTF_8);
            }
        }
        throw new IOException("vector style must be a file, inline JSON, or HTTP(S) URL: " + style);
    }

    static Tiled2dMapZoomInfoOverrides vectorZoomInfoOverrides(float tileScaleFactor) {
        return tileScaleFactor == 1.0f
                ? null
                : new Tiled2dMapZoomInfoOverrides(tileScaleFactor, null, null, null, null, null, null);
    }

    static Tiled2dMapZoomInfo rasterZoomInfo(float tileScaleFactor) {
        return new Tiled2dMapZoomInfo(tileScaleFactor, 0, 0, false, false, true, true);
    }

    private static void configureStyle(Tiled2dMapVectorLayerBuilder layer, String input) throws IOException {
        Path styleFile = Path.of(input);
        if (Files.isRegularFile(styleFile)) {
            layer.withStyleJsonData(Files.readString(styleFile));
        } else if (input.startsWith("{") || input.startsWith("[")) {
            layer.withStyleJsonData(input);
        } else if (input.startsWith("http://") || input.startsWith("https://")) {
            layer.withStyleJsonURL(input);
        } else {
            throw new IOException("--style must be an existing file, inline JSON, or HTTP(S) URL: " + input);
        }
    }

    private static void configureCamera(OffscreenMapRenderer renderer, Options options) {
        var camera = renderer.getMap().getCamera();
        var settings = options.configuration().camera();
        var camera3d = camera.asMapCamera3d();
        if (camera3d != null) {
            var previous = camera3d.getCameraConfig();
            camera3d.setCameraConfig(new Camera3dConfig("omm-render", false, null, 0,
                    200_000_000, 1_000,
                    settings.pitch() == null ? previous.getPitchInterpolationValues() : constantInterpolation(settings.pitch()),
                    settings.verticalDisplacement() == null ? previous.getVerticalDisplacementInterpolationValues() : constantInterpolation(settings.verticalDisplacement())), null, null, null);
        }
        if (options.bounds() != null) {
            Bounds bounds = options.bounds();
            camera.moveToBoundingBox(
                    new RectCoord(
                            coordinate(bounds.minLongitude(), bounds.maxLatitude()),
                            coordinate(bounds.maxLongitude(), bounds.minLatitude())),
                    options.configuration().boundsPaddingPc(),
                    false,
                    null,
                    null);
        } else {
            Center center = options.center();
            camera.moveToCenterPositionZoom(coordinate(center.longitude(), center.latitude()), options.zoom(), false);
        }
        if (options.bounds() != null) {
            if (settings.center() != null) camera.moveToCenterPosition(coordinate(settings.center()[0], settings.center()[1]), false);
            if (settings.cameraZoom() != null) camera.setZoom(settings.cameraZoom(), false);
        }
        if (settings.bearing() != null) camera.setRotation(settings.bearing(), false);
    }

    private static CameraInterpolation constantInterpolation(float value) {
        return new CameraInterpolation(new ArrayList<>(List.of(new CameraInterpolationValue(0, value), new CameraInterpolationValue(1, value))));
    }

    private static Coord coordinate(double longitude, double latitude) {
        return new Coord(CoordinateSystemIdentifiers.EPSG4326(), longitude, latitude, 0.0);
    }

    private static URLClassLoader createFontClassLoader(Path fontDirectory) throws IOException {
        if (fontDirectory == null) {
            return null;
        }
        Path normalized = fontDirectory.toAbsolutePath().normalize();
        if (!Files.isDirectory(normalized)) {
            throw new IOException("--font-dir is not a directory: " + normalized);
        }
        Path parent = normalized.getParent();
        if (parent == null) {
            throw new IOException("--font-dir must have a parent directory: " + normalized);
        }
        return new URLClassLoader(new URL[] {parent.toUri().toURL()});
    }

    private static ObjectNode readConfig(String[] args) throws UsageException {
        ObjectNode result = JSON.createObjectNode();
        boolean found = false;
        for (int index = 0; index < args.length; index++) {
            if (!args[index].equals("--config")) continue;
            if (found) throw new UsageException("--config may be provided only once");
            found = true;
            String path = nextValue(args, ++index, "--config");
            try {
                JsonNode value = JSON.readTree(Path.of(path).toFile());
                if (value == null || !value.isObject()) throw new UsageException("--config must contain an object");
                result = (ObjectNode) value;
                if (result.has("$matrix")) throw new UsageException("Expand $matrix with rendering_corpus.py before calling omm-render");
            } catch (IOException exception) {
                throw new UsageException("Cannot read --config: " + exception.getMessage());
            }
        }
        return result;
    }

    private static String coordinates(JsonNode value, int count, String field) throws UsageException {
        if (!value.isArray() || value.size() != count) throw new UsageException(field + " requires " + count + " numbers");
        List<String> values = new ArrayList<>();
        for (JsonNode coordinate : value) {
            if (!coordinate.isNumber()) throw new UsageException(field + " requires numbers");
            values.add(coordinate.asText());
        }
        return String.join(",", values);
    }

    private static double positiveDouble(String value, String option) throws UsageException {
        double parsed = parseDouble(value, option);
        if (parsed <= 0) throw new UsageException(option + " must be positive");
        return parsed;
    }

    private static void configureFixtures(Tiled2dMapVectorLayerBuilder layer, String style, LayerInput input, Options options) throws IOException {
        Path root = options.fixtures();
        String document;
        if (style.stripLeading().startsWith("{")) document = style;
        else if (style.startsWith("fixture://")) document = Files.readString(fixturePath(root, style.substring(10)));
        else {
            Path path = Path.of(style);
            if (!path.isAbsolute() && input instanceof LayerInput.Json json && !json.value().stripLeading().startsWith("{"))
                path = Path.of(json.value()).toAbsolutePath().getParent().resolve(path);
            document = Files.readString(path);
        }
        layer.withFontLoader(new FileFontLoader(options.configuration().pixelsPerInch(), root.resolve("fonts")))
                .withLoader(new FixtureDataLoader(root))
                .withLocalDataProvider(document,
                        (id, url, scale) -> readImage(fixturePath(root, "sprites/" + id + ".png")),
                        (id, url, scale) -> readString(fixturePath(root, "sprites/" + id + ".json")),
                        (name, url) -> readString(fixturePath(root, "geojson/" + name + ".geojson")));
    }

    static Path fixturePath(Path root, String relative) {
        Path normalized = root.toAbsolutePath().normalize();
        Path path = normalized.resolve(relative).normalize();
        if (!path.startsWith(normalized)) throw new IllegalArgumentException("Fixture path escapes root: " + relative);
        return path;
    }

    private static java.awt.image.BufferedImage readImage(Path path) {
        try { return Files.isRegularFile(path) ? ImageIO.read(path.toFile()) : null; }
        catch (IOException exception) { throw new IllegalStateException("Cannot read fixture " + path, exception); }
    }

    private static String readString(Path path) {
        try { return Files.isRegularFile(path) ? Files.readString(path) : null; }
        catch (IOException exception) { throw new IllegalStateException("Cannot read fixture " + path, exception); }
    }

    private static String nextValue(String[] args, int index, String option) throws UsageException {
        if (index >= args.length || args[index].startsWith("--")) {
            throw new UsageException(option + " requires a value");
        }
        return args[index];
    }

    private static int parsePositiveInt(String value, String option) throws UsageException {
        try {
            int parsed = Integer.parseInt(value);
            if (parsed <= 0) {
                throw new NumberFormatException();
            }
            return parsed;
        } catch (NumberFormatException exception) {
            throw new UsageException(option + " requires a positive integer");
        }
    }

    private static int parseSamples(String value) throws UsageException {
        int samples = parsePositiveInt(value, "--samples");
        if (samples > 4) {
            throw new UsageException("--samples must be between 1 and 4 for OSMesa");
        }
        return samples;
    }

    private static double parseDouble(String value, String option) throws UsageException {
        try {
            double parsed = Double.parseDouble(value);
            if (!Double.isFinite(parsed)) {
                throw new NumberFormatException();
            }
            return parsed;
        } catch (NumberFormatException exception) {
            throw new UsageException(option + " requires a finite number");
        }
    }

    private static float parsePositiveFloat(String value, String option) throws UsageException {
        double parsed = parseDouble(value, option);
        if (parsed <= 0 || parsed > Float.MAX_VALUE) {
            throw new UsageException(option + " requires a positive finite number");
        }
        return (float) parsed;
    }

    record Options(List<LayerInput> layers, Path output, Bounds bounds, Center center, Double zoom, int width, int height, int samples, double timeoutSeconds, Path fontDirectory, boolean is3D, OutputMode outputMode, float tileScaleFactor, Path fixtures, RenderingConfiguration configuration) {}

    sealed interface LayerInput {
        LayerDescription describe(int index) throws Exception;

        record Style(String value) implements LayerInput {
            @Override public LayerDescription describe(int index) { return new VectorLayer("style-" + index, value); }
        }

        record Json(String value) implements LayerInput {
            @Override public LayerDescription describe(int index) throws Exception {
                JsonNode root = JSON.readTree(loadJson(value));
                String type = requiredText(root, "type");
                String name = root.path("name").asText("layer-" + index + "-" + type);
                return switch (type) {
                    case "vector" -> new VectorLayer(name, vectorStyle(root));
                    case "line" -> LineLayerDescription.parse(root);
                    case "stencil" -> StencilLayerDescription.parse(root);
                    case "raster" -> new RasterLayer(name, requiredText(root, "url"), root.path("minZoom").asInt(0), root.path("maxZoom").asInt(20));
                    case "mountain-shadow" -> MountainShadowLayerDescription.parse(root, name);
                    case "elevated-raster" -> new ElevatedRasterLayer(name, requiredText(root, "url"), root.path("minZoom").asInt(0), root.path("maxZoom").asInt(20), requiredText(root, "elevationUrl"), root.path("elevationMinZoom").asInt(0), root.path("elevationMaxZoom").asInt(17), root.path("subdivisionFactor").asInt(5), root.path("availabilityUrl").isTextual() ? root.path("availabilityUrl").asText() : null);
                    default -> throw new UsageException("unknown layer type " + type);
                };
            }
        }
    }

    sealed interface LayerDescription permits VectorLayer, RasterLayer, ElevatedRasterLayer, LineLayerDescription, StencilLayerDescription, MountainShadowLayerDescription {}
    record VectorLayer(String name, String style) implements LayerDescription {}
    record RasterLayer(String name, String url, int minZoom, int maxZoom) implements LayerDescription {}
    record ElevatedRasterLayer(String name, String url, int minZoom, int maxZoom, String elevationUrl, int elevationMinZoom, int elevationMaxZoom, int subdivisionFactor, String availabilityUrl) implements LayerDescription {}

    enum OutputMode {
        COLOR, SAMPLING;
        static OutputMode parse(String value) throws UsageException {
            return switch (value) {
                case "color" -> COLOR;
                case "sampling" -> SAMPLING;
                default -> throw new UsageException("--output-mode must be color or sampling");
            };
        }
    }

    private static String loadJson(String input) throws IOException {
        if (input.trim().startsWith("{")) return input;
        return Files.readString(Path.of(input));
    }

    private static String requiredText(JsonNode root, String field) throws UsageException {
        if (!root.hasNonNull(field) || !root.get(field).isTextual() || root.get(field).asText().isBlank()) {
            throw new UsageException("layer requires " + field);
        }
        return root.get(field).asText();
    }

    private static String vectorStyle(JsonNode root) throws UsageException {
        if (root.hasNonNull("styleUrl") && root.get("styleUrl").isTextual()) {
            return root.get("styleUrl").asText();
        }
        if (root.hasNonNull("style") && root.get("style").isObject()) {
            return root.get("style").toString();
        }
        throw new UsageException("vector layer requires styleUrl or an inline style object");
    }

    record Bounds(double minLongitude, double minLatitude, double maxLongitude, double maxLatitude) {
        static Bounds parse(String value) throws UsageException {
            List<Double> values = parseCoordinates(value, "--bounds", 4);
            if (values.get(0) >= values.get(2) || values.get(1) >= values.get(3)) {
                throw new UsageException("--bounds must satisfy minLon < maxLon and minLat < maxLat");
            }
            return new Bounds(values.get(0), values.get(1), values.get(2), values.get(3));
        }
    }

    record Center(double longitude, double latitude) {
        static Center parse(String value) throws UsageException {
            List<Double> values = parseCoordinates(value, "--center", 2);
            return new Center(values.get(0), values.get(1));
        }
    }

    private static List<Double> parseCoordinates(String value, String option, int expectedCount) throws UsageException {
        String[] components = value.split(",", -1);
        if (components.length != expectedCount) {
            throw new UsageException(option + " requires " + expectedCount + " comma-separated values");
        }
        List<Double> values = new ArrayList<>(expectedCount);
        for (String component : components) {
            values.add(parseDouble(component, option));
        }
        return values;
    }

    static final class UsageException extends Exception {
        private final boolean showHelp;

        UsageException(String message) {
            super(message);
            showHelp = false;
        }

        private UsageException() {
            super("");
            showHelp = true;
        }

        static UsageException help() {
            return new UsageException();
        }
    }
}
