package io.openmobilemaps.mapscore.cli;

import com.fasterxml.jackson.databind.JsonNode;
import com.fasterxml.jackson.databind.json.JsonMapper;
import io.openmobilemaps.mapscore.shared.graphics.common.Color;
import io.openmobilemaps.mapscore.shared.map.MapInterface;
import io.openmobilemaps.mapscore.shared.map.coordinates.Coord;
import io.openmobilemaps.mapscore.shared.map.layers.ColorStateList;
import io.openmobilemaps.mapscore.shared.map.layers.SizeType;
import io.openmobilemaps.mapscore.shared.map.layers.line.*;
import java.io.IOException;
import java.util.ArrayList;
import java.util.List;

/** Native lines, independent of the vector-tile style pipeline. Coordinates are WGS84. */
record LineLayerDescription(String type, String name, List<Line> lines)
        implements MapRenderCLI.LayerDescription {
    static LineLayerDescription parse(JsonNode json) throws IOException {
        return JsonMapper.builder().build().treeToValue(json, LineLayerDescription.class);
    }

    LineLayerDescription {
        if (lines == null || lines.isEmpty()) throw new IllegalArgumentException("line layer requires lines");
        lines = List.copyOf(lines);
    }

    void addTo(MapInterface map) {
        var layer = LineLayerInterface.create();
        for (Line line : lines) {
            var coordinates = new ArrayList<Coord>();
            for (double[] point : line.coordinates()) {
                coordinates.add(new Coord(4326, point[0], point[1], point.length == 3 ? point[2] : 0));
            }
            layer.add(LineFactory.createLine(line.identifier(), coordinates, line.style().nativeStyle()));
        }
        map.addLayer(layer.asLayerInterface());
    }

    record Line(String identifier, List<double[]> coordinates, Style style) {
        Line {
            if (identifier == null || style == null || coordinates == null || coordinates.size() < 2)
                throw new IllegalArgumentException("line requires identifier, style and at least two coordinates");
            for (double[] point : coordinates) {
                if (point == null || (point.length != 2 && point.length != 3))
                    throw new IllegalArgumentException("line coordinates require longitude, latitude and optional altitude");
                for (double value : point) if (!Double.isFinite(value))
                    throw new IllegalArgumentException("line coordinates must be finite");
            }
        }
    }

    record Style(float[] color, float[] gapColor, float opacity, float blur, SizeType widthType,
                 float width, float gapWidth, List<Float> dashArray, float dashFade,
                 float dashAnimationSpeed, LineCapType lineCap, LineJoinType lineJoin,
                 float offset, boolean dotted, float dottedSkew) {
        Style {
            LineLayerDescription.color(color);
            LineLayerDescription.color(gapColor);
            if (widthType == null || lineCap == null || lineJoin == null || dashArray == null)
                throw new IllegalArgumentException("line style requires widthType, lineCap, lineJoin and dashArray");
            for (float value : new float[] {opacity, blur, width, gapWidth, dashFade, dashAnimationSpeed, offset, dottedSkew})
                if (!Float.isFinite(value)) throw new IllegalArgumentException("line style values must be finite");
            for (Float value : dashArray) if (value == null || !Float.isFinite(value) || value < 0)
                throw new IllegalArgumentException("dashArray values must be finite and nonnegative");
        }

        LineStyle nativeStyle() {
            Color foreground = LineLayerDescription.color(color), gap = LineLayerDescription.color(gapColor);
            return new LineStyle(new ColorStateList(foreground, foreground), new ColorStateList(gap, gap),
                    opacity, blur, widthType, width, gapWidth, new ArrayList<>(dashArray), dashFade,
                    dashAnimationSpeed, lineCap, lineJoin, offset, dotted, dottedSkew);
        }
    }

    private static Color color(float[] rgba) {
        if (rgba == null || rgba.length != 4) throw new IllegalArgumentException("colors require four RGBA components");
        for (float value : rgba) if (!Float.isFinite(value) || value < 0 || value > 1)
            throw new IllegalArgumentException("color components must be between 0 and 1");
        return new Color(rgba[0], rgba[1], rgba[2], rgba[3]);
    }
}
