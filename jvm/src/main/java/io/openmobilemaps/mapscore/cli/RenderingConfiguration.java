package io.openmobilemaps.mapscore.cli;

import com.fasterxml.jackson.annotation.JsonIgnoreProperties;
import com.fasterxml.jackson.annotation.JsonProperty;
import com.fasterxml.jackson.core.JsonParser;
import com.fasterxml.jackson.core.JsonProcessingException;
import com.fasterxml.jackson.databind.DeserializationContext;
import com.fasterxml.jackson.databind.DeserializationFeature;
import com.fasterxml.jackson.databind.JsonDeserializer;
import com.fasterxml.jackson.databind.JsonNode;
import com.fasterxml.jackson.databind.MapperFeature;
import com.fasterxml.jackson.databind.ObjectMapper;
import com.fasterxml.jackson.databind.annotation.JsonDeserialize;
import com.fasterxml.jackson.databind.json.JsonMapper;
import com.fasterxml.jackson.databind.cfg.CoercionAction;
import com.fasterxml.jackson.databind.cfg.CoercionInputShape;
import com.fasterxml.jackson.databind.type.LogicalType;
import io.openmobilemaps.mapscore.shared.map.layers.tiled.vector.VectorLayerFeatureInfoValue;

import java.io.IOException;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;

@JsonIgnoreProperties(ignoreUnknown = true)
public record RenderingConfiguration(
        @JsonProperty(required = true) int width,
        @JsonProperty(required = true) int height,
        Float pixelsPerInch,
        @JsonProperty("timeout") Double timeoutSeconds,
        double[] bounds,
        float[] clearColor,
        Float boundsPaddingPc,
        Camera camera,
        Boolean is3d,
        @JsonDeserialize(contentUsing = StateValueDeserializer.class)
                HashMap<String, VectorLayerFeatureInfoValue> globalState,
        List<FeatureState> featureState) {
    private static final ObjectMapper OBJECT_MAPPER = JsonMapper.builder()
            .disable(MapperFeature.ALLOW_COERCION_OF_SCALARS)
            .disable(DeserializationFeature.ACCEPT_FLOAT_AS_INT)
            .enable(DeserializationFeature.FAIL_ON_NULL_FOR_PRIMITIVES)
            .withCoercionConfig(LogicalType.Textual, config -> config
                    .setCoercion(CoercionInputShape.Integer, CoercionAction.Fail)
                    .setCoercion(CoercionInputShape.Float, CoercionAction.Fail)
                    .setCoercion(CoercionInputShape.Boolean, CoercionAction.Fail))
            .build();

    public RenderingConfiguration {
        if (width <= 0 || height <= 0) {
            throw new IllegalArgumentException("width and height must be positive integers");
        }
        pixelsPerInch = pixelsPerInch == null ? 72.0f : pixelsPerInch;
        timeoutSeconds = timeoutSeconds == null ? 30.0 : timeoutSeconds;
        requireFinite(pixelsPerInch, "pixelsPerInch");
        requireFinite(timeoutSeconds, "timeout");
        if (pixelsPerInch <= 0 || timeoutSeconds <= 0) {
            throw new IllegalArgumentException("pixelsPerInch and timeout must be positive");
        }
        bounds = coordinates(bounds, 4, "bounds");
        if (clearColor != null) {
            if (clearColor.length != 4) throw new IllegalArgumentException("clearColor requires four RGBA components");
            for (float value : clearColor) if (!Float.isFinite(value) || value < 0 || value > 1)
                throw new IllegalArgumentException("clearColor components must be between 0 and 1");
            clearColor = clearColor.clone();
        }
        boundsPaddingPc = boundsPaddingPc == null ? 0.0f : boundsPaddingPc;
        requireFinite(boundsPaddingPc, "boundsPaddingPc");
        if (boundsPaddingPc < 0) {
            throw new IllegalArgumentException("boundsPaddingPc must not be negative");
        }
        camera = camera == null ? new Camera(null, null, null, null, null) : camera;
        is3d = is3d != null && is3d;
        if (!is3d && (camera.pitch() != null || camera.verticalDisplacement() != null)) {
            throw new IllegalArgumentException("pitch and verticalDisplacement require is3d");
        }
        globalState = globalState == null ? new HashMap<>() : new HashMap<>(globalState);
        featureState = featureState == null ? List.of() : List.copyOf(featureState);
    }

    @JsonIgnoreProperties(ignoreUnknown = true)
    public record Camera(
            Double cameraZoom,
            Float bearing,
            double[] center,
            Float pitch,
            Float verticalDisplacement) {
        public Camera {
            requireFinite(cameraZoom, "cameraZoom");
            requireFinite(bearing, "bearing");
            requireFinite(pitch, "pitch");
            requireFinite(verticalDisplacement, "verticalDisplacement");
            if (cameraZoom != null && cameraZoom <= 0) {
                throw new IllegalArgumentException("cameraZoom must be positive");
            }
            if (pitch != null && (pitch < 0 || pitch > 89)) {
                throw new IllegalArgumentException("pitch must be between 0 and 89");
            }
            center = coordinates(center, 2, "camera.center");
        }

        @Override
        public double[] center() {
            return center == null ? null : center.clone();
        }
    }

    @JsonIgnoreProperties(ignoreUnknown = true)
    public record FeatureState(
            @JsonProperty(required = true) String identifier,
            @JsonDeserialize(contentUsing = StateValueDeserializer.class)
                    HashMap<String, VectorLayerFeatureInfoValue> properties) {
        public FeatureState {
            if (identifier == null) throw new IllegalArgumentException("featureState identifier must be a string");
            properties = properties == null ? new HashMap<>() : new HashMap<>(properties);
        }

        @Override
        public HashMap<String, VectorLayerFeatureInfoValue> properties() {
            return new HashMap<>(properties);
        }
    }

    public static RenderingConfiguration read(Path path) throws IOException {
        return fromJson(OBJECT_MAPPER.readTree(path.toFile()));
    }

    public static RenderingConfiguration fromJson(JsonNode root) {
        if (root == null || !root.isObject()) {
            throw new IllegalArgumentException("configuration must be an object");
        }
        try {
            return OBJECT_MAPPER.treeToValue(root, RenderingConfiguration.class);
        } catch (JsonProcessingException exception) {
            throw new IllegalArgumentException(exception.getOriginalMessage(), exception);
        }
    }

    @Override
    public float[] clearColor() {
        return clearColor == null ? null : clearColor.clone();
    }

    @Override
    public double[] bounds() {
        return bounds == null ? null : bounds.clone();
    }

    @Override
    public HashMap<String, VectorLayerFeatureInfoValue> globalState() {
        return new HashMap<>(globalState);
    }

    private static void requireFinite(Number value, String field) {
        if (value != null && !Double.isFinite(value.doubleValue())) {
            throw new IllegalArgumentException(field + " must be finite");
        }
    }

    private static double[] coordinates(double[] values, int length, String field) {
        if (values == null) return null;
        if (values.length != length) throw new IllegalArgumentException(field + " requires " + length + " coordinates");
        for (double value : values) requireFinite(value, field);
        return values.clone();
    }

    // State values are a generated Djinni union, so only this conversion needs a custom reader.
    public static final class StateValueDeserializer extends JsonDeserializer<VectorLayerFeatureInfoValue> {
        @Override
        public VectorLayerFeatureInfoValue deserialize(JsonParser parser, DeserializationContext context) throws IOException {
            return stateValue(parser.readValueAsTree());
        }

        @Override
        public VectorLayerFeatureInfoValue getNullValue(DeserializationContext context) {
            throw new IllegalArgumentException("Unsupported state value: null");
        }
    }

    private static VectorLayerFeatureInfoValue stateValue(JsonNode value) {
        String stringValue = value.isTextual() ? value.textValue() : null;
        Double doubleValue = value.isFloatingPointNumber() ? value.doubleValue() : null;
        Long intValue = value.isIntegralNumber() ? value.longValue() : null;
        Boolean boolValue = value.isBoolean() ? value.booleanValue() : null;
        ArrayList<Float> floatList = null;
        ArrayList<String> stringList = null;
        if (value.isArray()) {
            if (allMatch(value, JsonNode::isNumber)) {
                floatList = new ArrayList<>();
                for (JsonNode item : value) {
                    floatList.add(item.floatValue());
                }
            } else if (allMatch(value, JsonNode::isTextual)) {
                stringList = new ArrayList<>();
                for (JsonNode item : value) {
                    stringList.add(item.textValue());
                }
            }
        }
        if (stringValue == null
                && doubleValue == null
                && intValue == null
                && boolValue == null
                && floatList == null
                && stringList == null) {
            throw new IllegalArgumentException("Unsupported state value: " + value);
        }
        return new VectorLayerFeatureInfoValue(
                stringValue, doubleValue, intValue, boolValue, null, floatList, stringList);
    }

    private static boolean allMatch(JsonNode array, java.util.function.Predicate<JsonNode> test) {
        for (JsonNode item : array) {
            if (!test.test(item)) {
                return false;
            }
        }
        return true;
    }
}
