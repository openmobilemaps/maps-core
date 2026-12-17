package io.openmobilemaps.mapscore.cli;

import com.fasterxml.jackson.databind.JsonNode;
import com.snapchat.djinni.Future;
import com.snapchat.djinni.Promise;
import io.openmobilemaps.mapscore.graphics.BufferedImageTextureHolder;
import io.openmobilemaps.mapscore.shared.map.MapInterface;
import io.openmobilemaps.mapscore.shared.map.layers.tiled.DefaultTiled2dMapLayerConfigs;
import io.openmobilemaps.mapscore.shared.map.layers.tiled.Tiled2dMapLayerConfig;
import io.openmobilemaps.mapscore.shared.map.layers.tiled.raster.Tiled2dMapRasterLayerInterface;
import io.openmobilemaps.mapscore.shared.map.loader.DataLoaderResult;
import io.openmobilemaps.mapscore.shared.map.loader.LoaderInterface;
import io.openmobilemaps.mapscore.shared.map.loader.LoaderStatus;
import io.openmobilemaps.mapscore.shared.map.loader.TextureLoaderResult;
import io.openmobilemaps.mapsxr.shared.xr.MountainShadowRenderingInterface;

import javax.imageio.ImageIO;
import java.awt.image.BufferedImage;
import java.awt.image.Raster;
import java.io.ByteArrayInputStream;
import java.io.IOException;
import java.nio.ByteBuffer;
import java.time.Instant;
import java.time.format.DateTimeParseException;
import java.util.ArrayList;
import java.util.List;

/**
 * MapsXR mountain shadow layer: terrain shadows and sky occlusion from grid-layout horizon tiles, drawn over
 * the preceding elevated-raster layer, using the map terrain with independent horizon zooms. It multiplies the colour
 * of the layers listed before it.
 */
record MountainShadowLayerDescription(String name, String url, int minZoom, int maxZoom, int azimuths, float shadowStrength,
                                      float skyOcclusion, Long timeMillis) implements MapRenderCLI.LayerDescription {

    /** Geometry density of the preceding elevated-raster layer. */
    record Terrain(int subdivisionFactor) {}

    static MountainShadowLayerDescription parse(JsonNode json, String name) {
        JsonNode url = json.get("url");
        if (url == null || !url.isTextual()) throw new IllegalArgumentException("mountain-shadow layer requires url");
        int minZoom = json.path("minZoom").asInt(0);
        int maxZoom = json.path("maxZoom").asInt(12);
        if (minZoom < 0 || maxZoom < minZoom || maxZoom > 20) {
            throw new IllegalArgumentException("mountain-shadow minZoom and maxZoom must satisfy 0 <= minZoom <= maxZoom <= 20");
        }
        int azimuths = json.path("azimuths").asInt(36);
        int side = (int) Math.round(Math.sqrt(azimuths));
        if (side < 2 || side > 10 || side * side != azimuths) {
            throw new IllegalArgumentException("mountain-shadow azimuths must be a square between 4 and 100 (16, 36, ...)");
        }
        float shadow = (float) json.path("shadowStrength").asDouble(0.6);
        float sky = (float) json.path("skyOcclusion").asDouble(0.5);
        if (!(shadow >= 0 && shadow <= 1) || !(sky >= 0 && sky <= 1)) {
            throw new IllegalArgumentException("mountain-shadow shadowStrength and skyOcclusion must be between 0 and 1");
        }
        Long time = null;
        JsonNode configuredTime = json.get("time");
        if (configuredTime != null) {
            try {
                time = Instant.parse(configuredTime.asText()).toEpochMilli();
            } catch (DateTimeParseException exception) {
                throw new IllegalArgumentException("mountain-shadow time must be an ISO-8601 instant such as 2026-09-27T15:00:00Z");
            }
        }
        return new MountainShadowLayerDescription(name, url.textValue(), minZoom, maxZoom, azimuths, shadow, sky, time);
    }

    MountainShadowRenderingInterface addTo(MapInterface map, List<LoaderInterface> loaders, Terrain terrain) {
        Tiled2dMapLayerConfig horizonConfig = DefaultTiled2dMapLayerConfigs.webMercatorCustom(name, url, null, minZoom, maxZoom);
        var horizonLoaders = new ArrayList<LoaderInterface>();
        for (LoaderInterface loader : loaders) horizonLoaders.add(new ExactGreyTextureLoader(loader));
        var layer = MountainShadowRenderingInterface.create(azimuths, MountainShadowRenderingInterface.createOpenGlFactory());
        var raster = Tiled2dMapRasterLayerInterface.create(horizonConfig, horizonLoaders);
        raster.setRendering(layer.asRasterRenderingInterface());
        layer.setShadowStrength(shadowStrength);
        layer.setSkyOcclusion(skyOcclusion);
        layer.setTime(timeMillis);
        raster.set3dSubdivisionFactor(terrain.subdivisionFactor());
        map.addLayer(raster.asLayerInterface());
        return layer;
    }

    /**
     * Decodes horizon tiles into textures with their grey values unchanged. The default JVM texture path reads
     * pixels through BufferedImage.getRGB, which converts 8-bit grey PNGs from their linear grey colour space to
     * sRGB and so changes the stored angles; WebP tiles decode as RGB and are unaffected.
     */
    static final class ExactGreyTextureLoader extends LoaderInterface {
        private final LoaderInterface delegate;

        ExactGreyTextureLoader(LoaderInterface delegate) {
            this.delegate = delegate;
        }

        @Override
        public TextureLoaderResult loadTexture(String url, String etag, boolean generateMipmaps, boolean premultiplyAlpha) {
            DataLoaderResult data = delegate.loadData(url, etag);
            if (data.getStatus() != LoaderStatus.OK || data.getData() == null) {
                return new TextureLoaderResult(null, data.getEtag(), data.getStatus(), data.getErrorCode(), null);
            }
            BufferedImage image = decode(data.getData());
            if (image == null) {
                return new TextureLoaderResult(null, data.getEtag(), LoaderStatus.ERROR_OTHER, "No image reader can decode data", null);
            }
            return new TextureLoaderResult(new BufferedImageTextureHolder(image, premultiplyAlpha), data.getEtag(), LoaderStatus.OK, null, null);
        }

        @Override
        public Future<TextureLoaderResult> loadTextureAsync(String url, String etag, boolean generateMipmaps, boolean premultiplyAlpha) {
            var promise = new Promise<TextureLoaderResult>();
            promise.setValue(loadTexture(url, etag, generateMipmaps, premultiplyAlpha));
            return promise.getFuture();
        }

        @Override
        public DataLoaderResult loadData(String url, String etag) {
            return delegate.loadData(url, etag);
        }

        @Override
        public Future<DataLoaderResult> loadDataAsync(String url, String etag) {
            return delegate.loadDataAsync(url, etag);
        }

        @Override
        public Boolean hasCached(String url) {
            return delegate.hasCached(url);
        }

        @Override
        public void cancel(String url) {
            delegate.cancel(url);
        }

        /** An ARGB image whose red, green and blue are the first band of the decoded image. */
        static BufferedImage decode(ByteBuffer data) {
            // Loaders hand the buffer on as written, with the position at its end.
            ByteBuffer source = data.duplicate();
            source.rewind();
            byte[] bytes = new byte[source.remaining()];
            source.get(bytes);
            BufferedImage image;
            try {
                image = ImageIO.read(new ByteArrayInputStream(bytes));
            } catch (IOException exception) {
                return null;
            }
            if (image == null) return null;
            int width = image.getWidth();
            int height = image.getHeight();
            Raster raster = image.getRaster();
            BufferedImage argb = new BufferedImage(width, height, BufferedImage.TYPE_INT_ARGB);
            int[] row = new int[width];
            int[] pixels = new int[width];
            for (int y = 0; y < height; y++) {
                // The first band is the grey value of a grey image and red of an RGB one; the server writes equal channels.
                raster.getSamples(0, y, width, 1, 0, row);
                for (int x = 0; x < width; x++) pixels[x] = 0xFF000000 | row[x] << 16 | row[x] << 8 | row[x];
                argb.setRGB(0, y, width, 1, pixels, 0, width);
            }
            return argb;
        }
    }
}
