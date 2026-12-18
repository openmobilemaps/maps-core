#pragma once

#include "LineGeometryBuilder.h"
#include "LineStyle.h"
#include "Tiled2dMapElevationProvider.h"
#include <array>

// CPU equivalent of the line shader's perspective width. Camera-relative matrices
// and the camera origin must come from the same frame.
struct LineTerrainView {
    std::array<float, 16> vp;
    Vec3D origin;
    float viewportHeight;
    float scalingFactor;
    bool operator==(const LineTerrainView &) const = default;
};

class LineTerrainSampler {
public:
    LineTerrainSampler(const std::vector<ElevationTileReference> &references,
                       const std::shared_ptr<CoordinateConversionHelperInterface> &converter) {
        for (const auto &reference : references) {
            if (!reference.cpuGrid || !reference.cpuGrid->valid()) continue;
            const auto b = converter->convertRectToRenderSystem(reference.tileBounds);
            if (!std::isfinite(b.topLeft.x) || !std::isfinite(b.topLeft.y) ||
                !std::isfinite(b.bottomRight.x) || !std::isfinite(b.bottomRight.y)) continue;
            const RectD bounds(b.topLeft.x, b.topLeft.y, b.bottomRight.x - b.topLeft.x, b.bottomRight.y - b.topLeft.y);
            if (bounds.width != 0 && bounds.height != 0) tiles.push_back({bounds, reference.cpuGrid});
        }
    }

    double height(const Vec3D &point) const {
        const auto up = Vec3DHelper::normalize(point);
        const double x = std::atan2(up.z, -up.x), y = -std::acos(std::clamp(up.y, -1.0, 1.0));
        for (const auto &[b, grid] : tiles) {
            const double wrapped = x - std::round((x - b.x - b.width * 0.5) / (2.0 * M_PI)) * (2.0 * M_PI);
            const double u = (wrapped - b.x) / b.width, v = (y - b.y) / b.height;
            if (u >= -1e-9 && u <= 1 + 1e-9 && v >= -1e-9 && v <= 1 + 1e-9) return grid->sample(u, v);
        }
        return 0;
    }

private:
    std::vector<std::pair<RectD, std::shared_ptr<CpuElevationGrid>>> tiles;
};

inline float lineTerrainPixelWidth(const Vec3D &center, const LineTerrainView &view) {
    const auto p = center - view.origin;
    const auto &m = view.vp;
    const double w = m[3] * p.x + m[7] * p.y + m[11] * p.z + m[15];
    const double focal = std::sqrt(m[1] * m[1] + m[5] * m[5] + m[9] * m[9]);
    const double units = 2 * std::abs(w) / std::max(focal * view.viewportHeight, 1e-9);
    return units > 0 ? units * std::sqrt(std::clamp(view.scalingFactor / units, 0.0, 1.0)) : 0;
}

// Sample the full extrusion once, then shorten its displaced vector to the
// original 3D length without changing direction. Do not enlarge shorter vectors.
// This preserves planar slopes; curved terrain can lie above or below the result.
// Match the vector clamp in the Metal/OpenGL line shaders.
template <typename Sample>
inline Vec3D constrainLineTerrainWidth(const Vec3D &center, const Vec3D &extrusion, Sample &&sample,
                                      double *extrusionScale = nullptr) {
    const double limit = Vec3DHelper::length(extrusion);
    if (extrusionScale) *extrusionScale = 0;
    if (!(limit > 0)) return center;
    const Vec3D point = sample(1.0);
    const Vec3D delta = point - center;
    const double distance = Vec3DHelper::length(delta);
    if (distance <= limit) {
        if (extrusionScale) *extrusionScale = 1;
        return point;
    }
    const double scale = limit / distance;
    if (extrusionScale) *extrusionScale = scale;
    return center + delta * scale;
}

// Bake the extrusion before sampling height, retaining the supplied altitude in
// the initial terrain samples. Clamp interior, edge, join and cap vectors once.
// Clearing extrusion prevents the GPU from applying width/offset a second time.
inline void drapeLineMesh(LineGeometryBuilder::Mesh<PackedLineVertex3d> &mesh, const Vec3D &origin,
                          const LineStyle &style, const LineTerrainView &view, const LineTerrainSampler &terrain) {
    const float renderedWidth = style.gapWidth > 0 ? style.gapWidth + 2 * style.width : style.width;
    for (auto &vertex : mesh.vertices) {
        const Vec3D center = Vec3D(vertex.position[0], vertex.position[1], vertex.position[2]) + origin;
        const auto up = Vec3DHelper::normalize(center);
        const double centerHeight = terrain.height(center);
        const double pixelWidth = lineTerrainPixelWidth(center + up * centerHeight, view);
        const double width = renderedWidth * 0.5 * pixelWidth;
        const double blur = std::max(1.0f, style.blur) * pixelWidth;
        Vec3D extrude(0, 0, 0), offset(0, 0, 0);
        extrude.x = LineGeometryBuilder::unpackExtrude(vertex.packedExtrude[0], false);
        extrude.y = LineGeometryBuilder::unpackExtrude(vertex.packedExtrude[1], false);
        extrude.z = LineGeometryBuilder::unpackExtrude(vertex.packedExtrude[2], false);
        offset.x = LineGeometryBuilder::unpackExtrude(vertex.packedExtrude[0], true);
        offset.y = LineGeometryBuilder::unpackExtrude(vertex.packedExtrude[1], true);
        offset.z = LineGeometryBuilder::unpackExtrude(vertex.packedExtrude[2], true);
        const Vec3D anchor = center + offset * (style.offset * pixelWidth);
        const double radius = Vec3DHelper::length(center);
        const auto sample = [&](const Vec3D &point) {
            return Vec3DHelper::normalize(point) * (radius + terrain.height(point));
        };
        const Vec3D extrusion = extrude * (width + blur);
        const Vec3D elevatedCenter = style.offset == 0 ? up * (radius + centerHeight) : sample(anchor);
        double extrusionScale;
        const Vec3D position = constrainLineTerrainWidth(elevatedCenter, extrusion, [&](double fraction) {
            return sample(anchor + extrusion * fraction);
        }, &extrusionScale) - origin;
        vertex.position[0] = position.x; vertex.position[1] = position.y; vertex.position[2] = position.z;
        vertex.lengthPrefix += vertex.lengthCorrection * width * extrusionScale;
        vertex.lengthCorrection = 0;
        for (auto &packed : vertex.packedExtrude) packed = 0;
    }
}
