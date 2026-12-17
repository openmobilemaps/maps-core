package io.openmobilemaps.mapscore.cli;

import io.openmobilemaps.mapscore.shared.graphics.*;
import io.openmobilemaps.mapscore.shared.graphics.common.*;
import io.openmobilemaps.mapscore.shared.graphics.objects.*;
import io.openmobilemaps.mapscore.shared.map.*;
import io.openmobilemaps.mapscore.shared.map.coordinates.*;
import io.openmobilemaps.mapscore.shared.map.layers.polygon.*;
import com.fasterxml.jackson.databind.JsonNode;
import com.fasterxml.jackson.databind.json.JsonMapper;
import java.io.IOException;
import java.util.ArrayList;
import java.util.List;

/** Data-driven native stencil scenes shared with the Metal rendering corpus. */
record StencilLayerDescription(String type, double[] bounds, double[] maskBounds,
                               float[] color, Integer drawCount, List<Case> cases)
        implements MapRenderCLI.LayerDescription {
    static StencilLayerDescription parse(JsonNode json) throws IOException {
        return JsonMapper.builder().build().treeToValue(json, StencilLayerDescription.class);
    }

    StencilLayerDescription {
        for (double[] rect : new double[][] {bounds, maskBounds}) {
            finiteArray(rect, 4);
            if (rect[0] >= rect[2] || rect[1] >= rect[3])
                throw new IllegalArgumentException("stencil bounds require [west, south, east, north] with positive area");
        }
        if (color == null || color.length != 4 || drawCount == null || drawCount <= 0 || cases == null || cases.isEmpty())
            throw new IllegalArgumentException("stencil requires RGBA color, positive drawCount and cases");
        for (float value : color) if (!Float.isFinite(value) || value < 0 || value > 1)
            throw new IllegalArgumentException("stencil color components must be in [0,1]");
        cases = List.copyOf(cases);
    }

    record Case(String primitive, Boolean inverse, Boolean passMasked, double[] offset) {
        Case {
            if (primitive == null || !List.of("polygon", "quad").contains(primitive) || inverse == null || passMasked == null)
                throw new IllegalArgumentException("stencil cases require primitive polygon/quad and inverse/passMasked flags");
            finiteArray(offset, 2);
        }
    }

    private static void finiteArray(double[] values, int count) {
        if (values == null || values.length != count)
            throw new IllegalArgumentException("stencil coordinate array requires " + count + " numbers");
        for (double value : values) if (!Double.isFinite(value))
            throw new IllegalArgumentException("stencil coordinates must be finite");
    }

    void addTo(MapInterface map) {
        for (Case testCase : cases) map.addLayer(new StencilLayer(this, testCase));
    }

    private static PolygonCoord rectangle(double[] bounds, double[] offset) {
        double left = bounds[0] + offset[0], bottom = bounds[1] + offset[1];
        double right = bounds[2] + offset[0], top = bounds[3] + offset[1];
        return new PolygonCoord(new ArrayList<>(List.of(new Coord(4326, left, top, 0),
                new Coord(4326, right, top, 0), new Coord(4326, right, bottom, 0),
                new Coord(4326, left, bottom, 0), new Coord(4326, left, top, 0))), new ArrayList<>());
    }

    private static final class StencilLayer extends LayerInterface {
        private final StencilLayerDescription scene;
        private final Case testCase;
        private final PolygonLayerInterface polygons = PolygonLayerInterface.create();
        private final LayerInterface delegate = polygons.asLayerInterface();
        private GraphicsObjectInterface quad;
        private RenderingContextInterface context;

        StencilLayer(StencilLayerDescription scene, Case testCase) {
            this.scene = scene;
            this.testCase = testCase;
            polygons.setLayerClickable(false);
        }

        @Override public void onAdded(MapInterface map, int index) {
            delegate.onAdded(map, index);
            context = map.getRenderingContext();
            var geometry = rectangle(scene.bounds(), testCase.offset());
            var color = new Color(scene.color()[0], scene.color()[1], scene.color()[2], scene.color()[3]);
            polygons.add(new PolygonInfo("stencil-content", geometry, color, color));
            var mask = PolygonMaskObjectInterface.create(map.getGraphicsObjectFactory(), map.getCoordinateConverterHelper(), false);
            mask.setPolygon(rectangle(scene.maskBounds(), testCase.offset()), new Vec3D(0, 0, 0));
            delegate.setMaskingObject(mask.getPolygonObject().asMaskingObject());
            if (testCase.primitive().equals("quad")) {
                var shader = map.getShaderFactory().createAlphaShader();
                shader.updateAlpha(scene.color()[3]);
                var object = map.getGraphicsObjectFactory().createQuad(shader.asShaderProgramInterface());
                var points = geometry.getPositions().stream().map(map.getCoordinateConverterHelper()::convertToRenderSystem)
                        .map(c -> new Vec3D(c.getX(), c.getY(), c.getZ())).toList();
                object.setFrame(new Quad3dD(points.get(0), points.get(1), points.get(2), points.get(3)),
                        new RectD(0, 0, 1, 1), new Vec3D(0, 0, 0), false);
                var pixels = java.nio.ByteBuffer.allocateDirect(4);
                for (int i = 0; i < 3; i++) pixels.put((byte) Math.round(scene.color()[i] * 255));
                pixels.put((byte) 255).flip();
                var texture = map.getGraphicsObjectFactory().createMutableTextureHolder(pixels, 1, 1);
                object.loadTexture(context, texture.asTextureHolder());
                quad = object.asGraphicsObject();
            }
        }

        @Override public void update() {
            delegate.update();
            if (quad != null && !quad.isReady()) quad.setup(context);
        }
        @Override public ArrayList<RenderPassInterface> buildRenderPasses() {
            var result = new ArrayList<RenderPassInterface>();
            for (var pass : delegate.buildRenderPasses()) {
                var objects = pass.getRenderObjects();
                if (quad != null) objects = new ArrayList<>(List.of(new QuadRenderObject(quad)));
                for (var object : objects) object.getGraphicsObject().setIsInverseMasked(testCase.inverse());
                // Repeated translucent draws make overlap suppression visible in the image.
                var draws = new ArrayList<RenderObjectInterface>();
                for (int i = 0; i < scene.drawCount(); i++) draws.addAll(objects);
                result.add(new RenderPassInterface() {
                    @Override public ArrayList<RenderObjectInterface> getRenderObjects() { return draws; }
                    @Override public void addRenderObject(RenderObjectInterface object) { draws.add(object); }
                    @Override public RenderPassConfig getRenderPassConfig() {
                        return new RenderPassConfig(0, testCase.passMasked(), null, 0, 0, 0, 0);
                    }
                    @Override public MaskingObjectInterface getMaskingObject() { return pass.getMaskingObject(); }
                    @Override public RectI getScissoringRect() { return null; }
                });
            }
            return result;
        }
        @Override public LayerReadyState isReadyToRenderOffscreen() {
            return quad != null && !quad.isReady() ? LayerReadyState.NOT_READY : delegate.isReadyToRenderOffscreen();
        }
        @Override public void onRemoved() { delegate.onRemoved(); if (quad != null) quad.clear(); }
        @Override public void pause() { delegate.pause(); if (quad != null) quad.pause(); }
        @Override public void resume() { delegate.resume(); if (quad != null) quad.resume(context); }
        @Override public void setMaskingObject(MaskingObjectInterface mask) { delegate.setMaskingObject(mask); }
        @Override public ArrayList<ComputePassInterface> buildComputePasses() { return delegate.buildComputePasses(); }
        @Override public void hide() { delegate.hide(); }
        @Override public void show() { delegate.show(); }
        @Override public void setAlpha(float alpha) { delegate.setAlpha(alpha); }
        @Override public float getAlpha() { return delegate.getAlpha(); }
        @Override public void setScissorRect(RectI rect) { delegate.setScissorRect(rect); }
        @Override public void enableAnimations(boolean enabled) { delegate.enableAnimations(enabled); }
        @Override public void setErrorManager(ErrorManager manager) { delegate.setErrorManager(manager); }
        @Override public void forceReload() { delegate.forceReload(); }
        @Override public void setPrimaryRenderTarget(RenderTargetInterface target) { delegate.setPrimaryRenderTarget(target); }
    }

    private static final class QuadRenderObject extends RenderObjectInterface {
        private final GraphicsObjectInterface object;
        private boolean hidden;
        QuadRenderObject(GraphicsObjectInterface object) { this.object = object; }
        @Override public GraphicsObjectInterface getGraphicsObject() { return object; }
        @Override public boolean hasCustomModelMatrix() { return false; }
        @Override public boolean isScreenSpaceCoords() { return false; }
        @Override public ArrayList<Float> getCustomModelMatrix() { return new ArrayList<>(); }
        @Override public MaskingObjectInterface getMaskingObject() { return null; }
        @Override public void setHidden(boolean hidden) { this.hidden = hidden; }
        @Override public boolean isHidden() { return hidden; }
    }
}
