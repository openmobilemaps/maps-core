#include "TerrainMeshInterface.h"
#include "TerrainMeshBatch.h"
#include "WebMercatorTessellation.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <numeric>
#include <stdexcept>
#include <vector>

namespace {
constexpr float earthRadius = 6378137.0f;
using Vertex = std::array<float, 12>;
using UV = std::array<float, 2>;
using Factors = std::array<float, 6>;

template<class T> djinni::DataRef bytes(const std::vector<T> &values) {
    return djinni::DataRef(values.data(), values.size() * sizeof(T));
}

class TerrainMesh final : public TerrainMeshInterface {
    Vec3D origin;
    bool mercator;
    int points;
    int patchSubdivisions;
    std::vector<Vertex> vertices;
    std::vector<std::array<float, 4>> bounds;
    std::vector<float> heights;
    int width = 0, height = 0;
    std::optional<RectD> elevationBounds;
    float displacement = 0;
    bool canCull = false;
    djinni::DataRef vertexData{0}, factorData{0}, allPatches{0}, visibleData{0};
    std::array<float, 32> visibilityMatrices{};
    Vec3D visibilityOrigin{0, 0, 0};
    bool visibilityValid = false;

    Vertex interpolate(const Vertex &a, const Vertex &b, float t) const {
        if (t == 0) return a;
        if (t == 1) return b;
        if (b < a) return interpolate(b, a, 1 - t);
        Vertex v{};
        for (size_t i = 4; i <= 8; ++i) v[i] = a[i] + (b[i] - a[i]) * t;
        if (mercator) v[5] = WebMercatorTessellation::interpolateTheta(a[5], b[5], t);
        v[0] = std::sin(double(v[5])) * std::cos(double(v[4])) - origin.x;
        v[1] = std::cos(double(v[5])) - origin.y;
        v[2] = -std::sin(double(v[4])) * std::sin(double(v[5])) - origin.z;
        return v;
    }
    void triangle(const Vertex &a, const Vertex &b, const Vertex &c, int divisions) {
        if (divisions == 1) { vertices.insert(vertices.end(), {a, b, c}); return; }
        const auto ab = interpolate(a, b, .5f), bc = interpolate(b, c, .5f), ca = interpolate(c, a, .5f);
        triangle(a, ab, ca, divisions / 2); triangle(ab, b, bc, divisions / 2);
        triangle(ca, bc, c, divisions / 2); triangle(ab, bc, ca, divisions / 2);
    }
    void dyadicEdge(const Vertex &a, const Vertex &b, int divisions, std::vector<Vertex> &edge) const {
        if (divisions == 1) { edge.push_back(a); return; }
        const auto midpoint = interpolate(a, b, .5f);
        dyadicEdge(a, midpoint, divisions / 2, edge);
        dyadicEdge(midpoint, b, divisions / 2, edge);
    }
    static bool sameSkirtEndpoint(const Vertex &top, const Vertex &bottom) {
        if (top[8] != 0 || bottom[8] <= 0) return false;
        for (size_t i = 0; i < top.size(); ++i) if (i != 8 && top[i] != bottom[i]) return false;
        return true;
    }
    bool skirtPair(const Vertex &topA, const Vertex &topB, const Vertex &bottomB, const Vertex &bottomA,
                   int divisions) {
        if (!sameSkirtEndpoint(topA, bottomA) || !sameSkirtEndpoint(topB, bottomB) ||
            bottomA[8] != bottomB[8] || topA == topB) return false;
        // The source emits two triangles for one ruled skirt. Only its longitudinal
        // edge needs the same dyadic subdivisions as the neighboring surface.
        std::vector<Vertex> top, bottom;
        top.reserve(divisions + 1); bottom.reserve(divisions + 1);
        dyadicEdge(topA, topB, divisions, top); top.push_back(topB);
        dyadicEdge(bottomA, bottomB, divisions, bottom); bottom.push_back(bottomB);
        for (int i = 0; i < divisions; ++i) vertices.insert(vertices.end(), {
            top[i], top[i + 1], bottom[i + 1], top[i], bottom[i + 1], bottom[i]});
        return true;
    }
    UV uv(const Vertex &v) const {
        if (!elevationBounds) return {v[6], v[7]};
        const auto &b = *elevationBounds;
        return {float((v[4] - b.x) / b.width), float((v[5] - b.y) / b.height)};
    }
    float sample(UV p) const {
        const float x = std::clamp(p[0] * width - .5f, 0.f, float(width - 1));
        const float y = std::clamp(p[1] * height - .5f, 0.f, float(height - 1));
        const int ix = int(x), iy = int(y), nx = std::min(ix + 1, width - 1), ny = std::min(iy + 1, height - 1);
        const float fx = x - ix, fy = y - iy;
        return (heights[iy * width + ix] * (1 - fx) + heights[iy * width + nx] * fx) * (1 - fy) +
               (heights[ny * width + ix] * (1 - fx) + heights[ny * width + nx] * fx) * fy;
    }
    float edge(const Vertex &a, const Vertex &b) const {
        return a[6] == b[6] && a[7] == b[7] ? 2 : patchSubdivisions;
    }
public:
    TerrainMesh(const djinni::DataRef &input, const djinni::DataRef &indices, const Vec3D &origin,
                bool mercator, int32_t subdivisions, int patchSubdivisions)
        : origin(origin), mercator(mercator), points(indices.len() ? 3 : 4), patchSubdivisions(patchSubdivisions) {
        if (patchSubdivisions != 16 && patchSubdivisions != 32) throw std::invalid_argument("Unsupported patch subdivision limit");
        const int n = subdivisions;
        if (n < 32 || n > 512 || (n & (n - 1)))
            throw std::invalid_argument("Terrain subdivisions must be a power of two from 32 through 512");
        if (input.len() % sizeof(Vertex) || indices.len() % (3 * sizeof(uint16_t)))
            throw std::invalid_argument("Invalid terrain control-point layout");
        std::vector<Vertex> source(input.len() / sizeof(Vertex));
        if (input.len()) std::memcpy(source.data(), input.buf(), input.len());
        for (auto &v : source) {
            v[3] = v[9] = v[10] = v[11] = 0;
            for (float value : v) if (!std::isfinite(value)) throw std::invalid_argument("Nonfinite terrain vertex");
        }
        const int divisions = n / patchSubdivisions;
        if (points == 3) {
            for (size_t i = 0; i < indices.len(); i += 6) {
                uint16_t ids[3]; std::memcpy(ids, indices.buf() + i, sizeof(ids));
                for (auto id : ids) if (id >= source.size()) throw std::invalid_argument("Terrain index outside vertex buffer");
                if (i + 12 <= indices.len()) {
                    uint16_t next[3]; std::memcpy(next, indices.buf() + i + 6, sizeof(next));
                    if (ids[0] == next[0] && ids[2] == next[1] &&
                        next[2] < source.size() &&
                        skirtPair(source[ids[0]], source[ids[1]], source[ids[2]], source[next[2]], divisions)) {
                        i += 6;
                        continue;
                    }
                }
                triangle(source[ids[0]], source[ids[1]], source[ids[2]], divisions);
            }
        } else {
            if (source.size() % 4) throw std::invalid_argument("Incomplete terrain quad");
            for (size_t i = 0; i < source.size(); i += 4) for (int y = 0; y < divisions; ++y) {
                const auto a = interpolate(source[i], source[i + 2], float(y) / divisions);
                const auto b = interpolate(source[i + 1], source[i + 3], float(y) / divisions);
                const auto c = interpolate(source[i], source[i + 2], float(y + 1) / divisions);
                const auto d = interpolate(source[i + 1], source[i + 3], float(y + 1) / divisions);
                for (int x = 0; x < divisions; ++x) vertices.insert(vertices.end(), {
                    interpolate(a, b, float(x) / divisions), interpolate(a, b, float(x + 1) / divisions),
                    interpolate(c, d, float(x) / divisions), interpolate(c, d, float(x + 1) / divisions)});
            }
        }
        std::vector<Factors> factors;
        factors.reserve(vertices.size() / points);
        for (size_t i = 0; i < vertices.size(); i += points) {
            float minX = vertices[i][4], maxX = minX, minY = vertices[i][5], maxY = minY, skirt = 0;
            for (int j = 0; j < points; ++j) {
                const auto &v = vertices[i + j]; minX = std::min(minX, v[4]); maxX = std::max(maxX, v[4]);
                minY = std::min(minY, v[5]); maxY = std::max(maxY, v[5]); skirt = std::max(skirt, std::abs(v[8]));
            }
            const double x = (minX + maxX) * .5, y = (minY + maxY) * .5;
            std::array<float, 4> b{float(std::sin(y) * std::cos(x) - origin.x), float(std::cos(y) - origin.y),
                float(-std::sin(x) * std::sin(y) - origin.z), float(2 * std::sin(std::min(double(M_PI), (maxX-minX+maxY-minY)*.5) * .5))};
            for (int j = 0; j < points; ++j) {
                const auto &v = vertices[i+j]; b[3] = std::max(b[3], std::sqrt((v[0]-b[0])*(v[0]-b[0])+(v[1]-b[1])*(v[1]-b[1])+(v[2]-b[2])*(v[2]-b[2])));
            }
            b[3] += skirt + .000002f; bounds.push_back(b);
            const auto *p = vertices.data() + i;
            const float inner = skirt != 0 ? 2 : patchSubdivisions;
            factors.push_back(points == 3 ? Factors{edge(p[1], p[2]), edge(p[2], p[0]), edge(p[0], p[1]), 0, inner, inner}
                : Factors{edge(p[0], p[2]), edge(p[0], p[1]), edge(p[1], p[3]), edge(p[2], p[3]), inner, inner});
        }
        std::vector<uint32_t> patches(bounds.size());
        std::iota(patches.begin(), patches.end(), 0);
        allPatches = bytes(patches);
        vertexData = bytes(vertices); factorData = bytes(factors);
    }
    void setDisplacementBound(float maximum) override {
        const bool valid = std::isfinite(maximum) && maximum >= 0;
        if (canCull == valid && (!valid || displacement == maximum)) return;
        canCull = valid;
        displacement = valid ? maximum : 0;
        visibilityValid = false;
    }
    void setElevation(const djinni::DataRef &pixels, int32_t w, int32_t h, const Vec3F &decode,
                      float shift, const std::optional<RectD> &b) override {
        visibilityValid = false;
        heights.clear(); width = w; height = h; elevationBounds = b; displacement = 0; canCull = false;
        const bool validBounds = !b || (b->width != 0 && b->height != 0 && std::isfinite(b->x) && std::isfinite(b->y) && std::isfinite(b->width) && std::isfinite(b->height));
        if (validBounds && w > 0 && h > 0 && uint64_t(w) * uint64_t(h) * 4 == pixels.len() &&
            std::isfinite(decode.x) && std::isfinite(decode.y) && std::isfinite(decode.z) && std::isfinite(shift)) {
            heights.resize(size_t(w) * h);
            const auto *rgba = pixels.buf();
            for (size_t i = 0; i < heights.size(); ++i) {
                const auto *p = rgba + i * 4;
                heights[i] = (p[0] * decode.x + p[1] * decode.y + p[2] * decode.z) / 255 - shift;
                displacement = std::max(displacement, std::abs(heights[i]) / earthRadius);
            }
            canCull = true;
        }
    }
    std::vector<TerrainMeshBatch> getSoftwareBatches() override {
        const size_t verticesPerPatch = points == 3 ? 33 * 34 / 2 : 33 * 33;
        return vertices.size() / points <= 65536 / verticesPerPatch
            ? softwareBatches<uint16_t>() : softwareBatches<uint32_t>();
    }
    template<typename Index> std::vector<TerrainMeshBatch> softwareBatches() {
        std::vector<TerrainMeshBatch> batches;
        std::vector<float> output;
        std::vector<Index> indices;
        const size_t verticesPerPatch = points == 3 ? 33 * 34 / 2 : 33 * 33;
        const size_t indicesPerPatch = points == 3 ? 32 * 32 * 3 : 32 * 32 * 6;
        // Bound temporary allocations for large masks; ordinary 512 tiles fit in one batch.
        const size_t patchesPerBatch = std::min(vertices.size() / points,
            (32 * 1024 * 1024) / (verticesPerPatch * 8 * sizeof(float)));
        output.reserve(patchesPerBatch * verticesPerPatch * 8);
        indices.reserve(patchesPerBatch * indicesPerPatch);
        int firstPatch = 0, patchCount = 0;
        auto flush = [&] {
            batches.emplace_back(bytes(output), bytes(indices), firstPatch, patchCount, sizeof(Index));
            firstPatch += patchCount;
            patchCount = 0;
            output.clear();
            indices.clear();
        };
        for (size_t first = 0; first < vertices.size(); first += points) {
            const auto *p = vertices.data() + first;
            std::array<std::array<Index, 33>, 33> ids{};
            for (int y = 0; y <= 32; ++y) for (int x = 0; x <= (points == 3 ? 32 - y : 32); ++x) {
                Vertex v;
                if (points == 4) {
                    v = interpolate(interpolate(p[0], p[2], float(y)/32), interpolate(p[1], p[3], float(y)/32), float(x)/32);
                } else {
                    const auto left = interpolate(p[0], p[2], float(y)/32);
                    const auto right = interpolate(p[1], p[2], float(y)/32);
                    v = interpolate(left, right, y == 32 ? 0 : float(x)/(32-y));
                }
                if (!heights.empty() || v[8] != 0) {
                    const float elevation = (heights.empty() ? 0 : sample(uv(v)) / earthRadius) - v[8];
                    const double wx = v[0]+origin.x, wy = v[1]+origin.y, wz = v[2]+origin.z;
                    const double length = std::sqrt(wx*wx+wy*wy+wz*wz);
                    if (length > 0) { v[0] += wx/length*elevation; v[1] += wy/length*elevation; v[2] += wz/length*elevation; }
                }
                ids[y][x] = Index(output.size()/8);
                output.insert(output.end(), {v[0],v[1],v[2],0,v[6],v[7],0,0});
            }
            for (int y = 0; y < 32; ++y) for (int x = 0; x < (points == 3 ? 32-y : 32); ++x) {
                const auto a = ids[y][x], b = ids[y][x+1], c = ids[y+1][x];
                if (points == 3) {
                    indices.insert(indices.end(), {a,b,c});
                    if (x < 31-y) indices.insert(indices.end(), {b,ids[y+1][x+1],c});
                } else { indices.insert(indices.end(), {a,c,ids[y+1][x+1],a,ids[y+1][x+1],b}); }
            }
            if (++patchCount == patchesPerBatch) flush();
        }
        if (patchCount) flush();
        return batches;
    }
    djinni::DataRef getVertices() override { return vertexData; }
    djinni::DataRef getFactors() override { return factorData; }
    djinni::DataRef visiblePatches(const djinni::DataRef &vpData, const djinni::DataRef &modelData, const Vec3D &renderOrigin) override {
        if (!canCull || vpData.len() != 64 || modelData.len() != 64) return allPatches;
        if (visibilityValid && visibilityOrigin == renderOrigin &&
            std::memcmp(visibilityMatrices.data(), vpData.buf(), 64) == 0 &&
            std::memcmp(visibilityMatrices.data() + 16, modelData.buf(), 64) == 0) return visibleData;
        std::vector<uint32_t> visible;
        visible.reserve(bounds.size());
        float vp[16], model[16], matrix[16]{};
        std::memcpy(vp, vpData.buf(), 64); std::memcpy(model, modelData.buf(), 64);
        const float offset[4] = {float(origin.x - renderOrigin.x), float(origin.y - renderOrigin.y), float(origin.z - renderOrigin.z), 0};
        float translation[4]{};
        for (int r = 0; r < 4; ++r) for (int c = 0; c < 4; ++c) {
            translation[r] += vp[c * 4 + r] * offset[c];
            for (int k = 0; k < 4; ++k) matrix[c * 4 + r] += vp[k * 4 + r] * model[c * 4 + k];
        }
        std::array<std::array<float, 4>, 5> planes{};
        for (int p = 0; p < 5; ++p) for (int c = 0; c < 4; ++c) {
            const float sign = p % 2 == 0 ? 1.f : -1.f;
            planes[p][c] = matrix[c * 4 + 3] + (p < 4 ? sign * matrix[c * 4 + p / 2] : 0);
            if (c == 3) planes[p][c] += translation[3] + (p < 4 ? sign * translation[p / 2] : 0);
        }
        std::array<float, 5> planeLengths{};
        for (size_t i = 0; i < planes.size(); ++i) {
            const auto &p = planes[i];
            planeLengths[i] = std::sqrt(p[0]*p[0]+p[1]*p[1]+p[2]*p[2]);
        }
        for (size_t i = 0; i < bounds.size(); ++i) {
            const auto &b = bounds[i]; bool inside = true;
            for (size_t plane = 0; plane < planes.size(); ++plane) {
                const auto &p = planes[plane];
                if (p[0]*b[0]+p[1]*b[1]+p[2]*b[2]+p[3]+(b[3]+displacement)*planeLengths[plane] < 0) { inside = false; break; }
            }
            if (inside) visible.push_back(uint32_t(i));
        }
        std::memcpy(visibilityMatrices.data(), vp, 64);
        std::memcpy(visibilityMatrices.data() + 16, model, 64);
        visibilityOrigin = renderOrigin;
        visibilityValid = true;
        visibleData = bytes(visible);
        return visibleData;
    }
};
}

std::shared_ptr<TerrainMeshInterface> TerrainMeshInterface::create(const djinni::DataRef &vertices,
    const djinni::DataRef &indices, const Vec3D &origin, bool webMercator, int32_t subdivisions, int32_t patchSubdivisions) {
    return std::make_shared<TerrainMesh>(vertices, indices, origin, webMercator, subdivisions, patchSubdivisions);
}
