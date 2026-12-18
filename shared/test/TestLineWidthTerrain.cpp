#include "CoordinateConversionHelper.h"
#include "CoordinateSystemFactory.h"
#include "Line2dLayerObject.h"
#include "LineTerrainMesh.h"
#include "TessellationSettings.h"
#include <cstring>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

namespace {
constexpr double earthRadius = 6378137.0;
const auto converter = std::make_shared<CoordinateConversionHelper>(CoordinateSystemFactory::getUnitSphereSystem(), false);

ElevationTileReference crossSlope() {
    // A ridge perpendicular to the stroke width, with different slopes on each side.
    std::vector<float> elevations;
    for (float height : {100, 200, 400, 800, 1200, 900, 500, 250, 100}) elevations.push_back(height / earthRadius);
    auto grid = std::make_shared<CpuElevationGrid>(std::move(elevations), 1, 9);
    return {nullptr, RectCoord(Coord(4326, -3, 2, 0), Coord(4326, 3, -2, 0)), RectD(0, 0, 1, 1), grid};
}

LineStyle stroke(LineCapType cap = LineCapType::BUTT, float offset = 0) {
    const ColorStateList color(Color(1, 0, 0, 1), Color(1, 0, 0, 1));
    return LineStyle(color, color, 1, 0, SizeType::SCREEN_PIXEL, 12, 0, {}, 0, 0, cap, LineJoinType::ROUND, offset, false, 1);
}

LineTerrainView view() {
    return {{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1}, {0, 0, 0}, 1024, 2.0f / 1024};
}

class CapturedLine final : public LineGroup2dInterface {
public:
    int uploads = 0;
    bool draped = false;
    Vec3D origin{0, 0, 0};
    std::vector<PackedLineVertex3d> vertices;
    std::shared_ptr<IndexedGeometryInterface> getGeometry() override { return nullptr; }
    void setGeometry(const std::shared_ptr<IndexedGeometryInterface> &) override {}
    void setLines(const OwnedBytes &lines, const OwnedBytes &indices, const Vec3D &o, bool) override {
        auto [data, size] = OwnedBytesHelper::toUniquePtr<PackedLineVertex3d>(lines);
        vertices.assign(data.get(), data.get() + size);
        if (indices.bytesPerElement == 2) OwnedBytesHelper::toUniquePtr<uint16_t>(indices);
        else OwnedBytesHelper::toUniquePtr<uint32_t>(indices);
        origin = o;
        ++uploads;
    }
    void setTerrainDraped(bool value) override { draped = value; }
    void setTerrainDisplacement(bool, float) override {}
    std::shared_ptr<GraphicsObjectInterface> asGraphicsObject() override { return nullptr; }
};

class Shader final : public LineGroupShaderInterface {
public:
    void setStyles(const SharedBytes &) override {}
    void setGradient(const SharedBytes &) override {}
    void setLineTrim(const SharedBytes &) override {}
    void setDashingScaleFactor(float) override {}
    std::shared_ptr<ShaderProgramInterface> asShaderProgramInterface() override { return nullptr; }
};
}

TEST_CASE("Displaced line meshes add shared interior vertices and preserve attributes", "[line][terrain][line-width]") {
    const int factor = GENERATE(0, 1, 2, 3, 4, 5, 6);
    const auto cap = GENERATE(LineCapType::BUTT, LineCapType::SQUARE, LineCapType::ROUND);
    const Vec3D origin(1, 0, 0);
    const std::vector<std::tuple<std::vector<Vec3D>, int>> lines{{{{0, 0, 0}, {-0.01, 0, 0.1}}, 3}};
    auto mesh = LineGeometryBuilder::buildMesh<PackedLineVertex3d>(lines, origin, cap, LineJoinType::ROUND, true, false);
    const auto initialVertices = mesh.vertices.size(), initialIndices = mesh.indices.size();
    LineGeometryBuilder::subdivide(mesh, origin, factor);
    CHECK(mesh.indices.size() >= initialIndices);
    CHECK(mesh.indices.size() <= initialIndices * (1 << (2 * factor + 2)));
    if (factor == 0) CHECK(mesh.indices.size() == initialIndices);
    CHECK((factor == 0 ? mesh.vertices.size() == initialVertices : mesh.vertices.size() > initialVertices));
    bool interior = false;
    for (const auto &vertex : mesh.vertices) {
        const float side = vertex.styling - 300;
        CHECK(side >= -1);
        CHECK(side <= 1);
        CHECK(std::isfinite(vertex.lengthPrefix));
        CHECK(std::isfinite(vertex.lengthCorrection));
        interior |= side > -0.99f && side < 0.99f;
    }
    if (factor > 0) CHECK(interior);
    for (auto index : mesh.indices) REQUIRE(index < mesh.vertices.size());
    if (factor > 0) {
        for (size_t i = 0; i < mesh.indices.size(); i += 3) {
            for (int edge = 0; edge < 3; ++edge) {
                const auto &a = mesh.vertices[mesh.indices[i + edge]];
                const auto &b = mesh.vertices[mesh.indices[i + (edge + 1) % 3]];
                CHECK(std::abs(a.styling - b.styling) <= 2.0f / (1 << factor) + 1e-5f);
            }
        }
    }
    // Compact vertices use exactly the same subdivision and style/side interpolation.
    auto compact = LineGeometryBuilder::buildMesh<SimpleLineVertex3d>(lines, origin, cap, LineJoinType::ROUND, true, false);
    LineGeometryBuilder::subdivide(compact, origin, factor);
    CHECK(compact.vertices.size() == mesh.vertices.size());
    CHECK(compact.indices == mesh.indices);
}

TEST_CASE("Width refinement preserves stroke triangle coverage and winding", "[line][terrain][line-width]") {
    const auto cap = GENERATE(LineCapType::BUTT, LineCapType::SQUARE, LineCapType::ROUND);
    const auto join = GENERATE(LineJoinType::MITER, LineJoinType::BEVEL, LineJoinType::ROUND);
    auto mesh = LineGeometryBuilder::buildMesh<PackedLineVertex>(
        {{{{0, 0, 0}, {10, 0, 0}, {11, 4, 0}}, 0}}, {0, 0, 0}, cap, join, false, false);
    auto area = [](const auto &m) {
        double total = 0;
        for (size_t i = 0; i < m.indices.size(); i += 3) {
            Vec2D points[3]{{0, 0}, {0, 0}, {0, 0}};
            for (int corner = 0; corner < 3; ++corner) {
                const auto &v = m.vertices[m.indices[i + corner]];
                points[corner] = Vec2D(v.position[0] + LineGeometryBuilder::unpackExtrude(v.packedExtrude[0], false),
                                      v.position[1] + LineGeometryBuilder::unpackExtrude(v.packedExtrude[1], false));
            }
            const double signedArea = (points[1].x - points[0].x) * (points[2].y - points[0].y) -
                                      (points[1].y - points[0].y) * (points[2].x - points[0].x);
            CHECK(signedArea >= -0.0002);
            total += signedArea;
        }
        return total;
    };
    const double originalArea = area(mesh);
    LineGeometryBuilder::subdivide(mesh, {0, 0, 0}, 4);
    CHECK(area(mesh) == Catch::Approx(originalArea).margin(.003));
}

TEST_CASE("A curved longitudinal terrain profile cannot fan out a width-subdivided strip", "[line][terrain][line-width]") {
    const int factor = GENERATE(1, 2, 4, 6);
    auto mesh = LineGeometryBuilder::buildMesh<PackedLineVertex>(
        {{{{0, 0, 0}, {10, 0, 0}}, 0}}, {0, 0, 0}, LineCapType::BUTT, LineJoinType::MITER, false, false);
    LineGeometryBuilder::subdivide(mesh, {0, 0, 0}, factor);
    // Endpoint heights are zero. Sampling this intervening ridge only at
    // diagonal midpoints used to drag the stroke interior far outside its width.
    for (const auto &v : mesh.vertices) {
        REQUIRE((v.position[0] == 0 || v.position[0] == 10));
        const double height = 100 * std::sin(M_PI * v.position[0] / 10);
        const double displaced = height + LineGeometryBuilder::unpackExtrude(v.packedExtrude[1], false);
        CHECK(std::abs(displaced) <= 1.0001);
    }
    // Matching cross-sections include the same width rows at each endpoint.
    REQUIRE(mesh.vertices.size() == 2 * ((1 << factor) + 1));
    REQUIRE(mesh.indices.size() == 6 * (1 << factor));
    for (int station : {0, 10}) {
        for (int width = 0; width <= (1 << factor); ++width) {
            const float side = -1 + 2.0f * width / (1 << factor);
            CHECK(std::any_of(mesh.vertices.begin(), mesh.vertices.end(), [&](const auto &v) {
                return v.position[0] == station && v.styling == side;
            }));
        }
    }
}

TEST_CASE("Width-only globe refinement retains source stations at bends caps and reversals", "[line][terrain][line-width]") {
    const auto cap = GENERATE(LineCapType::BUTT, LineCapType::SQUARE, LineCapType::ROUND);
    const auto join = GENERATE(LineJoinType::MITER, LineJoinType::BEVEL, LineJoinType::ROUND);
    const float offset = GENERATE(-4.0f, 0.0f, 4.0f);
    const Vec3D origin(1, 0, 0);
    const std::vector<std::tuple<std::vector<Vec3D>, int>> lines{
        {{{0, 0, 0}, {-.001, .01, .02}, {-.002, .03, .025}, {-.0011, .011, .021}, {-.002, .03, .025}}, 0}};
    auto mesh = LineGeometryBuilder::buildMesh<PackedLineVertex3d>(lines, origin, cap, join, true, false, offset);
    const auto original = mesh.vertices;
    LineGeometryBuilder::subdivide(mesh, origin, 2);
    for (const auto &v : mesh.vertices) {
        CHECK(std::any_of(original.begin(), original.end(), [&](const auto &source) {
            return std::equal(std::begin(v.position), std::end(v.position), std::begin(source.position));
        }));
    }
}

TEST_CASE("Round cap diameters keep the adjoining miter strip's width rows", "[line][terrain][line-width]") {
    auto mesh = LineGeometryBuilder::buildMesh<PackedLineVertex>(
        {{{{0, 0, 0}, {10, 0, 0}, {10, 10, 0}}, 0}}, {0, 0, 0}, LineCapType::ROUND, LineJoinType::MITER, false, false);
    LineGeometryBuilder::subdivide(mesh, {0, 0, 0}, 2);
    std::vector<uint32_t> capRows, stripRows;
    for (size_t i = 0; i < mesh.indices.size(); i += 3) {
        // Select the start cap, whose diameter has zero longitudinal extrusion.
        bool cap = true;
        for (int corner = 0; corner < 3; ++corner) {
            const auto &v = mesh.vertices[mesh.indices[i + corner]];
            cap &= v.position[0] == 0 && v.position[1] == 0;
        }
        for (int corner = 0; corner < 3; ++corner) {
            const auto &v = mesh.vertices[mesh.indices[i + corner]];
            if (v.position[0] == 0 && v.position[1] == 0 && LineGeometryBuilder::unpackExtrude(v.packedExtrude[0], false) == 0)
                (cap ? capRows : stripRows).push_back(v.packedExtrude[1]);
        }
    }
    for (auto *rows : {&capRows, &stripRows}) {
        std::sort(rows->begin(), rows->end());
        rows->erase(std::unique(rows->begin(), rows->end()), rows->end());
    }
    REQUIRE(stripRows.size() >= 5);
    REQUIRE(capRows.size() == stripRows.size());
    // Normalized round-cap rim endpoints can differ from the strip endpoint
    // by one packed extrusion unit; compare within that existing precision.
    for (size_t i = 0; i < capRows.size(); ++i)
        CHECK(std::abs(int64_t(capRows[i]) - int64_t(stripRows[i])) <= 1);
}

TEST_CASE("Width subdivision preserves the draw order of differently styled lines", "[line][terrain][line-width]") {
    auto mesh = LineGeometryBuilder::buildMesh<PackedLineVertex>(
        {{{{0, 0, 0}, {10, 0, 0}}, 1}, {{{5, -5, 0}, {5, 5, 0}}, 3}}, {0, 0, 0},
        LineCapType::ROUND, LineJoinType::ROUND, false, false);
    const auto groups = [](const auto &m) {
        std::vector<int> sequence;
        for (size_t i = 0; i < m.indices.size(); i += 3) {
            const int group = std::lround(m.vertices[m.indices[i]].styling / LineGeometryBuilder::styleSidePackingFactor);
            for (int corner = 1; corner < 3; ++corner)
                CHECK(std::lround(m.vertices[m.indices[i + corner]].styling / LineGeometryBuilder::styleSidePackingFactor) == group);
            if (sequence.empty() || sequence.back() != group) sequence.push_back(group);
        }
        return sequence;
    };
    const auto original = groups(mesh);
    REQUIRE(original == std::vector<int>{3, 1});
    LineGeometryBuilder::subdivide(mesh, {0, 0, 0}, 2);
    CHECK(groups(mesh) == original);
}

TEST_CASE("Standalone strokes sample terrain across their width and refresh for view changes", "[line][terrain][line-width]") {
    if (DISPLACED_LINE_SUBDIVISION_FACTOR == 0) SKIP("Width draping disabled at compile time");
    const auto cap = GENERATE(LineCapType::BUTT, LineCapType::SQUARE, LineCapType::ROUND);
    const float offset = GENERATE(0.0f, 4.0f, -4.0f);
    const auto style = stroke(cap, offset);
    const auto tile = crossSlope();
    const auto sampler = LineTerrainSampler({tile}, converter);
    auto sink = std::make_shared<CapturedLine>();
    Line2dLayerObject object(converter, sink, std::make_shared<Shader>(), true);
    object.setStyle(style);
    object.updateTerrainView(view());
    object.setPositions({Coord(4326, 0, 0, 25), Coord(4326, 1, 0, 25)}, {tile});
    REQUIRE(sink->draped);
    REQUIRE(sink->vertices.size() > 4);
    double minHeight = 1e9, maxHeight = -1e9;
    bool interior = false, centerChecked = false;
    for (const auto &vertex : sink->vertices) {
        const Vec3D p = Vec3D(vertex.position[0], vertex.position[1], vertex.position[2]) + sink->origin;
        const double altitude = (Vec3DHelper::length(p) - 1) * earthRadius;
        CHECK(std::isfinite(altitude));
        // With butt caps, side zero identifies unextruded center vertices.
        // Other caps can extrude along the stroke even when their side is zero.
        // Clamped edges can leave curved terrain while preserving the vector.
        if (offset == 0 && cap == LineCapType::BUTT && std::abs(vertex.styling) < 1e-6) {
            CHECK(altitude == Catch::Approx(25 + sampler.height(p) * earthRadius).margin(.05));
            centerChecked = true;
        }
        for (auto packed : vertex.packedExtrude) CHECK(packed == 0);
        minHeight = std::min(minHeight, altitude);
        maxHeight = std::max(maxHeight, altitude);
        interior |= std::abs(vertex.styling) < 0.9;
    }
    CHECK(maxHeight - minHeight > 100);
    CHECK(interior);
    if (offset == 0 && cap == LineCapType::BUTT) CHECK(centerChecked);
    const int uploads = sink->uploads;
    object.updateTerrainView(view());
    object.updateTerrain({tile});
    CHECK(sink->uploads == uploads);
    auto closer = view();
    closer.viewportHeight *= 2;
    object.updateTerrainView(closer);
    CHECK(sink->uploads == uploads + 1);
    // Removing elevation restores the ordinary shader-extruded mesh and source altitude.
    object.updateTerrain({});
    CHECK_FALSE(sink->draped);
    if (cap == LineCapType::BUTT) CHECK(sink->vertices.size() == 4);
    for (const auto &vertex : sink->vertices) {
        const Vec3D p = Vec3D(vertex.position[0], vertex.position[1], vertex.position[2]) + sink->origin;
        CHECK((Vec3DHelper::length(p) - 1) * earthRadius == Catch::Approx(25).margin(.01));
    }
}

TEST_CASE("Terrain width constraints preserve planar slopes with one sample", "[line][terrain][line-width]") {
    const double slope = GENERATE(-12.0, -2.0, 0.0, 2.0, 12.0);
    const double side = GENERATE(-1.0, -.5, .5, 1.0);
    const Vec3D center(2, 3, 25), extrusion(4 * side, 0, 0);
    int samples = 0;
    double scale = -1;
    const auto point = constrainLineTerrainWidth(center, extrusion, [&](double fraction) {
        ++samples;
        CHECK(fraction == 1);
        const double x = extrusion.x * fraction;
        return center + Vec3D(x, 0, x * slope);
    }, &scale);
    CHECK(Vec3DHelper::length(point - center) == Catch::Approx(std::abs(extrusion.x)).epsilon(.001));
    CHECK(point.z - center.z == Catch::Approx((point.x - center.x) * slope));
    CHECK(samples == 1);
    CHECK(scale == Catch::Approx(1 / std::sqrt(1 + slope * slope)));
    CHECK(scale >= 0);
    CHECK(scale <= 1);
    CHECK(constrainLineTerrainWidth(center, {0, 0, 0}, [&](double) {
        FAIL("A centerline vertex must not sample its extrusion");
        return center;
    }, &scale) == center);
    CHECK(scale == 0);
}

TEST_CASE("Single width clamps preserve direction across changing slopes and discontinuities", "[line][terrain][line-width]") {
    const Vec3D center(0, 0, 25), extrusion(4, 0, 0);
    int samples = 0;
    const auto height = [](double x) { return x < 1 ? x * 4 : 4 + (x - 1) * .5; };
    const auto point = constrainLineTerrainWidth(center, extrusion, [&](double fraction) {
        ++samples;
        const double x = 4 * fraction;
        return center + Vec3D(x, 0, height(x));
    });
    CHECK(Vec3DHelper::length(point - center) == Catch::Approx(4));
    CHECK((point.z - center.z) / point.x == Catch::Approx(height(4) / 4));
    CHECK(samples == 1);
    // Keeping the original vector rather than re-sampling its new location
    // deliberately sacrifices terrain contact when the slope changes.
    CHECK(point.z < 25 + height(point.x));
    samples = 0;
    double scale = -1;
    const auto cliff = constrainLineTerrainWidth(center, extrusion, [&](double fraction) {
        ++samples;
        return center + Vec3D(4 * fraction, 0, 1000);
    }, &scale);
    CHECK(Vec3DHelper::length(cliff - center) == Catch::Approx(4));
    CHECK((cliff.z - center.z) / cliff.x == Catch::Approx(250));
    CHECK(scale == Catch::Approx(4 / std::sqrt(4 * 4 + 1000 * 1000)));
    CHECK(samples == 1);
    // Already-short and zero-distance vectors must not grow or divide by zero.
    for (const auto &displaced : {center + Vec3D(2, 0, 0), center}) {
        samples = 0;
        CHECK(constrainLineTerrainWidth(center, extrusion, [&](double fraction) {
            ++samples;
            CHECK(fraction == 1);
            return displaced;
        }, &scale) == displaced);
        CHECK(scale == 1);
        CHECK(samples == 1);
    }
}

TEST_CASE("Displaced joins caps and offsets retain their original 3D width bounds", "[line][terrain][line-width]") {
    const auto cap = GENERATE(LineCapType::BUTT, LineCapType::SQUARE, LineCapType::ROUND);
    const auto join = GENERATE(LineJoinType::MITER, LineJoinType::BEVEL, LineJoinType::ROUND);
    const float offset = GENERATE(-4.0f, 0.0f, 4.0f);
    auto style = stroke(cap, offset);
    style.gapWidth = 3;
    style.blur = 2;
    const auto worldPosition = [&](double longitude, double latitude) {
        const auto r = converter->convertToRenderSystem(Coord(4326, longitude, latitude, 25));
        return Vec3D(r.z * std::sin(r.y) * std::cos(r.x), r.z * std::cos(r.y),
                     -r.z * std::sin(r.y) * std::sin(r.x));
    };
    const Vec3D origin = Vec3DHelper::normalize(worldPosition(0, 0));
    auto mesh = LineGeometryBuilder::buildMesh<PackedLineVertex3d>(
        {{{worldPosition(0, 0) - origin, worldPosition(.001, 0) - origin,
           worldPosition(.0015, .0003) - origin}, 0}}, origin, cap, join, true, false, offset);
    LineGeometryBuilder::subdivide(mesh, origin, 2);
    const auto original = mesh.vertices;
    auto tile = crossSlope();
    tile.tileBounds = RectCoord(Coord(4326, -.01, .002, 0), Coord(4326, .01, -.002, 0));
    const LineTerrainSampler terrain({tile}, converter);
    auto camera = view();
    camera.viewportHeight = 1024000;
    camera.scalingFactor = 2.0f / camera.viewportHeight;
    drapeLineMesh(mesh, origin, style, camera, terrain);
    REQUIRE(mesh.vertices.size() == original.size());
    bool clamped = false, phaseAdjusted = false;
    for (size_t i = 0; i < original.size(); ++i) {
        const auto &v = original[i];
        const Vec3D base = Vec3D(v.position[0], v.position[1], v.position[2]) + origin;
        const double pixel = lineTerrainPixelWidth(base + Vec3DHelper::normalize(base) * terrain.height(base), camera);
        Vec3D extrude(0, 0, 0), shift(0, 0, 0);
        extrude.x = LineGeometryBuilder::unpackExtrude(v.packedExtrude[0], false);
        extrude.y = LineGeometryBuilder::unpackExtrude(v.packedExtrude[1], false);
        extrude.z = LineGeometryBuilder::unpackExtrude(v.packedExtrude[2], false);
        shift.x = LineGeometryBuilder::unpackExtrude(v.packedExtrude[0], true);
        shift.y = LineGeometryBuilder::unpackExtrude(v.packedExtrude[1], true);
        shift.z = LineGeometryBuilder::unpackExtrude(v.packedExtrude[2], true);
        const auto anchor = base + shift * (offset * pixel);
        const auto center = Vec3DHelper::normalize(anchor) * (Vec3DHelper::length(base) + terrain.height(anchor));
        const auto &out = mesh.vertices[i];
        const Vec3D point = Vec3D(out.position[0], out.position[1], out.position[2]) + origin;
        const double limit = Vec3DHelper::length(extrude) * ((style.gapWidth + 2 * style.width) * .5 + style.blur) * pixel;
        const auto endpoint = anchor + extrude * (((style.gapWidth + 2 * style.width) * .5 + style.blur) * pixel);
        const auto displaced = Vec3DHelper::normalize(endpoint) * (Vec3DHelper::length(base) + terrain.height(endpoint));
        const auto delta = displaced - center;
        const double distance = Vec3DHelper::length(delta);
        const double scale = limit > 0 ? (distance > limit ? limit / distance : 1) : 0;
        CHECK(Vec3DHelper::length(point - center) <= limit + 1e-8);
        CHECK(Vec3DHelper::length(point - (center + delta * scale)) < 1e-8);
        clamped |= scale < .999 && limit > 0;
        const double correction = v.lengthCorrection * (style.gapWidth + 2 * style.width) * .5 * pixel;
        const double adjusted = out.lengthPrefix - v.lengthPrefix;
        CHECK(std::abs(adjusted) <= std::abs(correction) + 1e-7);
        CHECK(adjusted * correction >= -1e-7);
        CHECK(adjusted == Catch::Approx(correction * scale).margin(1e-7));
        phaseAdjusted |= std::abs(correction) > 1e-8 && std::abs(adjusted) < std::abs(correction) * .999;
        CHECK(out.styling == v.styling);
        CHECK(out.lengthCorrection == 0);
    }
    CHECK(clamped);
    if (cap != LineCapType::BUTT) CHECK(phaseAdjusted);
}

TEST_CASE("Width extrusion samples neighboring tiles beyond the route centerline", "[line][terrain][line-width]") {
    if (DISPLACED_LINE_SUBDIVISION_FACTOR == 0) SKIP("Width draping disabled at compile time");
    auto tile = crossSlope();
    tile.tileBounds = RectCoord(Coord(4326, -3, -0.2, 0), Coord(4326, 3, -2, 0));
    auto sink = std::make_shared<CapturedLine>();
    Line2dLayerObject object(converter, sink, std::make_shared<Shader>(), true);
    object.setStyle(stroke());
    object.updateTerrainView(view());
    object.setPositions({Coord(4326, 0, 0, 25), Coord(4326, 1, 0, 25)}, {tile});
    double lowest = 1e9, highest = -1e9;
    for (const auto &vertex : sink->vertices) {
        const Vec3D p = Vec3D(vertex.position[0], vertex.position[1], vertex.position[2]) + sink->origin;
        const double altitude = (Vec3DHelper::length(p) - 1) * earthRadius;
        lowest = std::min(lowest, altitude);
        highest = std::max(highest, altitude);
    }
    CHECK(lowest == Catch::Approx(25).margin(.01));
    CHECK(highest > 125);
}

TEST_CASE("Undisplaced standalone lines keep their ordinary mesh", "[line][terrain][line-width]") {
    auto sink = std::make_shared<CapturedLine>();
    Line2dLayerObject object(converter, sink, std::make_shared<Shader>(), true);
    object.setStyle(stroke());
    object.updateTerrainView(view());
    object.setPositions({Coord(4326, 0, 0, 25), Coord(4326, 1, 0, 25)});
    CHECK_FALSE(sink->draped);
    CHECK(sink->vertices.size() == 4);
    for (const auto &vertex : sink->vertices) {
        CHECK(vertex.packedExtrude[1] != 0);
        const Vec3D p = Vec3D(vertex.position[0], vertex.position[1], vertex.position[2]) + sink->origin;
        CHECK((Vec3DHelper::length(p) - 1) * earthRadius == Catch::Approx(25).margin(.01));
    }
    if (DISPLACED_LINE_SUBDIVISION_FACTOR == 0) {
        object.updateTerrain({crossSlope()});
        CHECK(sink->draped);
        for (const auto &vertex : sink->vertices) CHECK(vertex.packedExtrude[1] != 0);
    }
}

TEST_CASE("Stroke terrain sampling preserves provider priority and wraps across the date line", "[line][terrain][line-width]") {
    auto west = crossSlope(), east = crossSlope();
    west.tileBounds = RectCoord(Coord(4326, 179, 2, 0), Coord(4326, 180, -2, 0));
    east.tileBounds = RectCoord(Coord(4326, -180, 2, 0), Coord(4326, -179, -2, 0));
    west.cpuGrid = std::make_shared<CpuElevationGrid>(CpuElevationGrid{{100.0f / earthRadius}, 1, 1});
    east.cpuGrid = std::make_shared<CpuElevationGrid>(CpuElevationGrid{{400.0f / earthRadius}, 1, 1});
    auto point = [](double longitude, double latitude = 0) {
        const auto r = converter->convertToRenderSystem(Coord(4326, longitude, latitude, 0));
        return Vec3D(std::sin(r.y) * std::cos(r.x), std::cos(r.y), -std::sin(r.y) * std::sin(r.x));
    };
    const LineTerrainSampler terrain({west, east}, converter);
    CHECK(terrain.height(point(179.5)) * earthRadius == Catch::Approx(100).margin(.001));
    CHECK(terrain.height(point(-179.5)) * earthRadius == Catch::Approx(400).margin(.001));
    CHECK(terrain.height(point(170)) == 0);
    CHECK(terrain.height(point(179.5, 10)) == 0);
    auto override = west;
    override.cpuGrid = east.cpuGrid;
    CHECK(LineTerrainSampler({override, west}, converter).height(point(179.5)) * earthRadius == Catch::Approx(400).margin(.001));
}

TEST_CASE("Displaced vector mesh edges refine to the covering elevation tile density", "[line][terrain][line-width]") {
    const Vec3D origin(1, 0, 0);
    auto mesh = LineGeometryBuilder::buildMesh<PackedLineVertex3d>(
        {{{{0, 0, 0}, {std::cos(.04) - 1, 0, std::sin(.04)}}, 0}}, origin,
        LineCapType::BUTT, LineJoinType::MITER, true, false);
    LineGeometryBuilder::subdivide(mesh, origin, 2, 0.005);
    for (size_t i = 0; i < mesh.indices.size(); i += 3) {
        for (int edge = 0; edge < 3; ++edge) {
            const auto &a = mesh.vertices[mesh.indices[i + edge]], &b = mesh.vertices[mesh.indices[i + (edge + 1) % 3]];
            const Vec3D pa(a.position[0], a.position[1], a.position[2]), pb(b.position[0], b.position[1], b.position[2]);
            CHECK(Vec3DHelper::length(pa - pb) <= 0.005001);
            CHECK(Vec3DHelper::length(pa + origin) == Catch::Approx(1).margin(1e-8));
            CHECK(std::abs(a.styling - b.styling) <= .50001f);
        }
    }
}

TEST_CASE("Length refinement works independently of width refinement", "[line][terrain][line-width][review-regression]") {
    const int factor = GENERATE(0, -1);
    const Vec3D origin(1, 0, 0);
    auto mesh = LineGeometryBuilder::buildMesh<PackedLineVertex3d>(
        {{{{0, 0, 0}, {std::cos(.04) - 1, 0, std::sin(.04)}}, 0}}, origin,
        LineCapType::BUTT, LineJoinType::MITER, true, false);
    const auto original = mesh;
    SECTION("A finite positive limit refines all longitudinal edges") {
        LineGeometryBuilder::subdivide(mesh, origin, factor, .005);
        REQUIRE(mesh.vertices.size() > original.vertices.size());
        for (size_t i = 0; i < mesh.indices.size(); i += 3) {
            for (int edge = 0; edge < 3; ++edge) {
                const auto &a = mesh.vertices[mesh.indices[i + edge]];
                const auto &b = mesh.vertices[mesh.indices[i + (edge + 1) % 3]];
                CHECK(Vec3DHelper::length(Vec3D(a.position[0] - b.position[0], a.position[1] - b.position[1],
                                               a.position[2] - b.position[2])) <= .005001);
                CHECK(Vec3DHelper::length(Vec3D(a.position[0], a.position[1], a.position[2]) + origin) ==
                      Catch::Approx(1).margin(1e-8));
            }
        }
    }
    SECTION("Absent or invalid limits preserve the ordinary mesh") {
        const double limit = GENERATE(0., -1., std::numeric_limits<double>::infinity(),
                                      std::numeric_limits<double>::quiet_NaN());
        LineGeometryBuilder::subdivide(mesh, origin, factor, limit);
        CHECK(mesh.indices == original.indices);
        REQUIRE(mesh.vertices.size() == original.vertices.size());
        CHECK(std::memcmp(mesh.vertices.data(), original.vertices.data(), mesh.vertices.size() * sizeof(PackedLineVertex3d)) == 0);
    }
}

TEST_CASE("Standalone width draping ignores distant DEM tiles and rechecks the stroke footprint",
          "[line][terrain][line-width][review-regression]") {
    if (DISPLACED_LINE_SUBDIVISION_FACTOR == 0) SKIP("Width draping disabled at compile time");
    auto near = crossSlope(), far = crossSlope();
    near.tileBounds = RectCoord(Coord(4326, -3, -0.5, 0), Coord(4326, 3, -2, 0));
    far.tileBounds = RectCoord(Coord(4326, 80, 2, 0), Coord(4326, 85, -2, 0));
    auto sink = std::make_shared<CapturedLine>();
    Line2dLayerObject object(converter, sink, std::make_shared<Shader>(), true);
    object.setStyle(stroke());
    auto camera = view();
    camera.viewportHeight *= 16;
    object.updateTerrainView(camera);
    object.setPositions({Coord(4326, 0, 0, 25), Coord(4326, 1, 0, 25)}, {far});
    CHECK_FALSE(sink->draped);
    CHECK(sink->vertices.size() == 4);
    const int uploads = sink->uploads;
    camera.viewportHeight *= 2;
    object.updateTerrainView(camera);
    object.updateTerrain({far});
    CHECK(sink->uploads == uploads);
    object.updateTerrain({near, far});
    CHECK_FALSE(sink->draped);
    SECTION("Camera changes activate and deactivate neighboring coverage") {
        object.updateTerrainView(view());
        CHECK(sink->draped);
        CHECK(sink->vertices.size() > 4);
        object.updateTerrainView(camera);
        CHECK_FALSE(sink->draped);
    }
    SECTION("Style changes activate and deactivate neighboring coverage") {
        auto wide = stroke(LineCapType::SQUARE);
        const int expansion = GENERATE(0, 1, 2, 3);
        CAPTURE(expansion);
        if (expansion == 0) wide.width = 2000;
        if (expansion == 1) wide.gapWidth = 2000;
        if (expansion == 2) wide.blur = 1000;
        if (expansion == 3) wide.offset = 1000;
        object.setStyle(wide);
        CHECK(sink->draped);
        object.setStyle(stroke());
        CHECK_FALSE(sink->draped);
    }
    const int inactiveUploads = sink->uploads;
    camera.viewportHeight *= 2;
    object.updateTerrainView(camera);
    CHECK(sink->uploads == inactiveUploads);
}

TEST_CASE("Width coverage stays local across the date line and near the poles",
          "[line][terrain][line-width][review-regression]") {
    if (DISPLACED_LINE_SUBDIVISION_FACTOR == 0) SKIP("Width draping disabled at compile time");
    const double latitude = GENERATE(0., 80., -80.);
    auto tile = crossSlope(), distant = crossSlope();
    tile.tileBounds = RectCoord(Coord(4326, -179, latitude + 1, 0), Coord(4326, -176, latitude - 1, 0));
    distant.tileBounds = RectCoord(Coord(4326, 0, latitude + 1, 0), Coord(4326, 3, latitude - 1, 0));
    auto sink = std::make_shared<CapturedLine>();
    Line2dLayerObject object(converter, sink, std::make_shared<Shader>(), true);
    object.setStyle(stroke(LineCapType::SQUARE));
    object.updateTerrainView(view());
    object.setPositions({Coord(4326, 179.5, latitude, 25), Coord(4326, -179.5, latitude, 25)}, {distant});
    CHECK_FALSE(sink->draped);
    object.updateTerrain({tile, distant});
    CHECK(sink->draped);
    auto close = view();
    close.viewportHeight *= 128;
    object.updateTerrainView(close);
    CHECK_FALSE(sink->draped);
}

TEST_CASE("Stroke footprint elevation bounds cover explicit and texture-backed grids", "[line][terrain][line-width]") {
    const CpuElevationGrid explicitGrid({-.03f, .02f}, 2, 1);
    CHECK(explicitGrid.absoluteHeightBound() == Catch::Approx(.03));
    const std::array<uint8_t, 8> pixels{0, 255, 0, 255, 255, 0, 255, 255};
    const CpuElevationGrid textureGrid(djinni::DataRef(pixels.data(), pixels.size()), 2, 1,
                                        Vec3D(.1f, -.2f, .3f), -.4f);
    CHECK(textureGrid.absoluteHeightBound() >= .99);
    for (double u : {0., .25, .5, .75, 1.}) {
        CHECK(std::abs(textureGrid.sample(u, 0)) <= textureGrid.absoluteHeightBound());
    }
}

TEST_CASE("Dense terrain line meshes retain the requested width refinement", "[line][terrain][line-width]") {
    const int lineCount = GENERATE(256, 768);
    std::vector<std::tuple<std::vector<Vec3D>, int>> lines;
    for (int line = 0; line < lineCount; ++line) {
        std::vector<Vec3D> points;
        for (int point = 0; point < 17; ++point) {
            const double angle = point * .00001;
            points.emplace_back(std::cos(angle) - 1, line * .00001 + (point % 2) * .000003, std::sin(angle));
        }
        lines.emplace_back(std::move(points), 0);
    }
    auto mesh = LineGeometryBuilder::buildMesh<SimpleLineVertex3d>(lines, {1, 0, 0}, LineCapType::ROUND,
                                                                 LineJoinType::ROUND, true, false);
    const auto vertices = mesh.vertices.size(), indices = mesh.indices.size();
    // Exercise both a source above the former vertex cap and the conservative
    // estimate that used to reject a smaller mesh's shared width edges.
    if (lineCount == 768) REQUIRE(vertices > 65536);
    LineGeometryBuilder::subdivide(mesh, {1, 0, 0}, 1);
    CHECK(mesh.vertices.size() > vertices);
    CHECK(mesh.indices.size() > indices);
    if (lineCount == 768) {
        CHECK(mesh.vertices.size() > 65536);
        CHECK(mesh.indices.size() > 393216);
    }
    for (auto index : mesh.indices) REQUIRE(index < mesh.vertices.size());
    for (size_t i = 0; i < mesh.indices.size(); i += 3) {
        for (int edge = 0; edge < 3; ++edge) {
            const auto &a = mesh.vertices[mesh.indices[i + edge]];
            const auto &b = mesh.vertices[mesh.indices[i + (edge + 1) % 3]];
            CHECK(std::abs(a.styling - b.styling) <= 1.00001f);
        }
    }
}


TEST_CASE("Standalone dash distances follow the elevated centerline across width-draping transitions", "[line][terrain][line-width]") {
    if (DISPLACED_LINE_SUBDIVISION_FACTOR == 0) SKIP("Width draping disabled at compile time");
    const bool dotted = GENERATE(false, true);
    const bool descending = GENERATE(false, true);
    const bool duplicateStart = GENERATE(false, true);
    CAPTURE(dotted, descending, duplicateStart);
    const double longitude = 100.0 / earthRadius * 180.0 / M_PI;
    auto grid = std::make_shared<CpuElevationGrid>(
        descending ? std::vector<float>{100.0f / earthRadius, 0} : std::vector<float>{0, 100.0f / earthRadius}, 2, 1);
    const ElevationTileReference tile{
        nullptr, RectCoord(Coord(4326, 0, .001, 0), Coord(4326, longitude, -.001, 0)), RectD(0, 0, 1, 1), grid};
    std::vector<Coord> route{Coord(4326, 0, 0, 25)};
    if (duplicateStart) route.push_back(route.front());
    route.emplace_back(4326, longitude, 0, 25);
    auto sink = std::make_shared<CapturedLine>();
    Line2dLayerObject object(converter, sink, std::make_shared<Shader>(), true);
    auto style = stroke();
    style.dotted = dotted;
    style.dashArray = {2, 2};
    object.setStyle(style);
    object.setPositions(route, {tile}); // Fallback before the first camera snapshot.
    REQUIRE_FALSE(sink->vertices.empty());
    const auto endpoint = std::max_element(sink->vertices.begin(), sink->vertices.end(),
        [](const auto &a, const auto &b) { return a.lengthPrefix < b.lengthPrefix; });
    const double elevatedLength = endpoint->lengthPrefix * earthRadius;
    const Vec3D endPosition(endpoint->position[0], endpoint->position[1], endpoint->position[2]);
    CHECK(elevatedLength == Catch::Approx(std::hypot(100.0, 100.0)).margin(.01));
    auto camera = view();
    camera.viewportHeight = 2e9;
    camera.scalingFactor = 2 / camera.viewportHeight;
    const auto checkDistance = [&] {
        const auto nearest = std::min_element(sink->vertices.begin(), sink->vertices.end(), [&](const auto &a, const auto &b) {
            return Vec3DHelper::length(Vec3D(a.position[0], a.position[1], a.position[2]) - endPosition) <
                   Vec3DHelper::length(Vec3D(b.position[0], b.position[1], b.position[2]) - endPosition);
        });
        REQUIRE(nearest != sink->vertices.end());
        CHECK(nearest->lengthPrefix * earthRadius == Catch::Approx(elevatedLength).margin(.002));
    };
    object.updateTerrainView(camera);
    checkDistance();
    camera.viewportHeight *= 2;
    object.updateTerrainView(camera);
    checkDistance();
}
