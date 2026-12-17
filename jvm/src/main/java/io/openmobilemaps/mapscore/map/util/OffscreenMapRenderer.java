package io.openmobilemaps.mapscore.map.util;

import io.openmobilemaps.mapscore.graphics.util.OSMesa;
import io.openmobilemaps.mapscore.shared.graphics.common.Color;
import io.openmobilemaps.mapscore.shared.graphics.common.Vec2I;
import io.openmobilemaps.mapscore.shared.map.LayerInterface;
import io.openmobilemaps.mapscore.shared.map.LayerReadyState;
import io.openmobilemaps.mapscore.shared.map.MapCallbackInterface;
import io.openmobilemaps.mapscore.shared.map.MapConfig;
import io.openmobilemaps.mapscore.shared.map.MapInterface;
import io.openmobilemaps.mapscore.shared.map.coordinates.CoordinateSystemFactory;
import io.openmobilemaps.mapscore.shared.map.scheduling.ThreadPoolScheduler;

import org.jetbrains.annotations.Nullable;

import java.awt.image.BufferedImage;
import java.time.Duration;

public class OffscreenMapRenderer {
    private final MapInterface map;
    private final OSMesa ctx;
    private long threadId;

    public OffscreenMapRenderer(int width, int height, int numSamples) {
        this(width, height, numSamples, false);
    }

    public OffscreenMapRenderer(int width, int height, int numSamples, boolean is3D) {
        // Screen DPI: 1 inch / 0.28mm (as defined in Annex E "Well-known scale sets" in "OpenGIS®
        // Web Map Tile Service Implementation Standard").
        this(
                width,
                height,
                numSamples,
                new MapConfig(CoordinateSystemFactory.getEpsg3857System()),
                2 * 90.714286f,
                is3D);
    }

    public OffscreenMapRenderer(
            int width, int height, int numSamples, MapConfig mapConfig, float dpi) {
        this(width, height, numSamples, mapConfig, dpi, false);
    }

    public OffscreenMapRenderer(
            int width, int height, int numSamples, MapConfig mapConfig, float dpi, boolean is3D) {
        threadId = Thread.currentThread().threadId();

        map = MapInterface.createWithOpenGl(mapConfig, ThreadPoolScheduler.create(), dpi, is3D);
        // Set dummy callbacks, we don't use these here.
        map.setCallbackHandler(
                new MapCallbackInterface() {
                    @Override
                    public void invalidate() {}

                    @Override
                    public void onMapResumed() {}
                });
        map.resume();

        ctx = new OSMesa(width, height, numSamples);
        map.getRenderingContext().onSurfaceCreated();
        map.setViewportSize(new Vec2I(width, height));
        map.setBackgroundColor(new Color(0.0f, 0.0f, 0.0f, 0.0f));
        map.getRenderingContext().asOpenGlRenderingContext().resume();
    }

    public void destroy() {
        map.destroy();
        ctx.destroy();
    }

    public void setFramebufferSize(int width, int height, int numSamples) {
        threadId = Thread.currentThread().threadId();
        ctx.makeCurrent(width, height, numSamples);
        map.setViewportSize(new Vec2I(width, height));
    }

    public MapInterface getMap() {
        return map;
    }

    public BufferedImage drawFrame() throws MapLayerException {
        return drawFrame(null);
    }

    public BufferedImage drawFrame(@Nullable Duration timeout) throws MapLayerException {
        // Initialize the camera matrix before awaitReady() updates the layers.
        map.getCamera().asCameraInterface().getVpMatrix();
        for (var layer : map.getLayers()) {
            layer.enableAnimations(false);
        }

        awaitReady(timeout);

        for (int i = 0; i < 3; i++) {
            map.prepare();
            drawPreparedFrame();
        }
        return ctx.getImage();
    }

    /**
     * Occasionally map layers may get stuck and return an unready state, but might in fact be ready
     * to render. This method simply draws the map anyway, but all bets are off.
     */
    public BufferedImage forceDrawFrame() {
        map.prepare();
        drawPreparedFrame();
        return ctx.getImage();
    }

    private void drawPreparedFrame() {
        var context = map.getRenderingContext();
        for (var target : context.getOffscreenRenderTargets()) {
            var glTarget = target.asGlRenderTargetInterface();
            if (glTarget == null || !target.needsRender()) continue;
            // Allocation failure leaves the target dirty for the next requested frame.
            if (target.getTexture(context.getViewportSize()) == null) continue;
            glTarget.bindFramebuffer(context);
            map.drawOffscreenFrame(target);
            target.didRender();
            glTarget.unbindFramebuffer();
        }
        map.compute();
        map.drawFrame();
    }

    private void awaitReady(@Nullable Duration timeout) throws MapLayerException {
        final Duration readinessTimeout = timeout == null ? Duration.ofMinutes(1) : timeout;
        final long start = System.nanoTime();
        while (true) {
            runGraphicsTasks();
            // Preparation publishes any pending render passes before we check readiness.
            map.prepare();
            LayerInterface pendingLayer = null;
            for (var layer : map.getLayers()) {
                var readyState = layer.isReadyToRenderOffscreen();
                if (readyState == LayerReadyState.READY) {
                    continue;
                }
                if (readyState != LayerReadyState.NOT_READY) {
                    throw new MapLayerException(layer, readyState);
                }
                if (pendingLayer == null) {
                    pendingLayer = layer;
                }
            }
            if (pendingLayer == null) {
                return;
            }
            if (Duration.ofNanos(System.nanoTime() - start).compareTo(readinessTimeout) >= 0) {
                throw new MapLayerException(pendingLayer, LayerReadyState.NOT_READY);
            }
            Thread.yield();
        }
    }

    private void runGraphicsTasks() {
        assertGlContextThread();
        //noinspection StatementWithEmptyBody
        while (map.getScheduler().runGraphicsTasks()) {}
    }

    private void assertGlContextThread() {
        if (Thread.currentThread().threadId() != threadId) {
            throw new RuntimeException(
                    "must be called from the thread that initialized this OffscreenMapRenderer object -- the GL context is made active _only_ on that thread");
        }
    }

    public static class MapLayerException extends Exception {
        private final LayerInterface layer;
        private final LayerReadyState state;

        MapLayerException(LayerInterface layer, LayerReadyState state) {
            this.layer = layer;
            this.state = state;
        }

        public LayerReadyState getState() {
            return state;
        }

        public LayerInterface getLayer() {
            return layer;
        }

        @Override
        public String getMessage() {
            return String.format(
                    "Layer of type %s returned readiness state %s",
                    layer.getClass().getCanonicalName(), state);
        }
    }
}
