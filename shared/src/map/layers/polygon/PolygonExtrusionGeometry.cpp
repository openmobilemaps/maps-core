/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#include "PolygonExtrusionGeometry.h"
#include "HashedTuple.h"
#include "Vec2DHelper.h"
#include "earcut.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <unordered_map>
#include <stdexcept>

namespace {
using Point = std::array<double, 2>;
}

PolygonExtrusionGeometry PolygonExtrusionGeometry::build(const std::vector<Vec2D> &coordinates,
                                                         const std::vector<uint16_t> &triangles,
                                                         const RectD &bounds, double radius, double maxSegmentLength, double lineWidth) {
    PolygonExtrusionGeometry mesh;
    if (triangles.size() % 3 != 0 || std::any_of(triangles.begin(), triangles.end(), [&](auto i) { return i >= coordinates.size(); }))
        throw std::invalid_argument("Invalid extrusion triangles");
    if (triangles.empty()) return mesh;
    if (!(maxSegmentLength > 0) || std::any_of(coordinates.begin(), coordinates.end(), [](auto p) { return !std::isfinite(p.x) || !std::isfinite(p.y); }))
        throw std::invalid_argument("Invalid extrusion coordinates or subdivision length");
    if (!std::isfinite(lineWidth) || lineWidth < 0) throw std::invalid_argument("Invalid extrusion line width");
    if (lineWidth > 0) radius = 0; // Wall mode has square roof edges.
    // Normalize triangle winding, then remove shared edges to recover outer/hole rings.
    std::map<std::pair<uint16_t, uint16_t>, std::pair<uint16_t, uint16_t>> edges;
    for (size_t i = 0; i < triangles.size(); i += 3) {
        auto a = triangles[i], b = triangles[i + 1], c = triangles[i + 2];
        if (Vec2DHelper::crossProduct(coordinates[a], coordinates[b], coordinates[c]) < 0) std::swap(b, c);
        for (auto edge : {std::pair(a, b), std::pair(b, c), std::pair(c, a)}) {
            auto key = std::minmax(edge.first, edge.second);
            if (auto it = edges.find(key); it != edges.end()) edges.erase(it);
            else edges.emplace(key, edge);
        }
    }
    std::multimap<uint16_t, uint16_t> next;
    for (auto &[key, edge] : edges) next.emplace(edge);
    std::vector<std::vector<Vec2D>> loops;
    while (!next.empty()) {
        auto start = next.begin()->first, current = start;
        std::vector<Vec2D> ring;
        do {
            auto it = next.find(current);
            if (it == next.end()) throw std::invalid_argument("Open extrusion boundary");
            ring.push_back(coordinates[current]);
            current = it->second;
            next.erase(it);
        } while (current != start);
        if (ring.size() >= 3) loops.push_back(std::move(ring));
    }
    if (loops.empty()) return mesh;
    auto area = [](const auto &ring) {
        double value = 0;
        for (size_t i = 0; i < ring.size(); ++i) value += Vec2DHelper::crossProduct(ring[i], ring[(i + 1) % ring.size()]);
        return value;
    };
    // A triangulated polygon contains one outer ring and zero or more holes.
    auto outer = std::max_element(loops.begin(), loops.end(), [&](auto &a, auto &b) { return area(a) < area(b); });
    std::iter_swap(loops.begin(), outer);
    Vec2D minimum = loops[0][0], maximum = minimum;
    for (const auto &ring : loops) for (auto p : ring) {
        minimum.x = std::min(minimum.x, p.x); minimum.y = std::min(minimum.y, p.y);
        maximum.x = std::max(maximum.x, p.x); maximum.y = std::max(maximum.y, p.y);
    }
    mesh.anchor = Vec2DHelper::midpoint(minimum, maximum);
    radius = std::isfinite(radius) ? std::max(0.0, radius) : 0;
    // Limit the inset at narrow corridors and holes. This quadratic clearance
    // check runs only while building a rounded mesh, never during paint updates.
    if (radius > 0) {
        for (const auto &ring : loops) for (size_t i = 0; i < ring.size(); ++i) {
            const auto p = ring[i];
            const auto incoming = p - ring[(i + ring.size() - 1) % ring.size()];
            const auto outgoing = ring[(i + 1) % ring.size()] - p;
            const auto d0 = Vec2DHelper::normalizeOrZero(incoming), d1 = Vec2DHelper::normalizeOrZero(outgoing);
            const double tangent = std::abs(Vec2DHelper::crossProduct(d0, d1)) / std::max(1e-12, 1 + (d0 * d1));
            radius = std::min(radius, std::min(Vec2DHelper::length(incoming), Vec2DHelper::length(outgoing)) * 0.125 / std::max(1.0, tangent));
            for (const auto &other : loops) for (size_t j = 0; j < other.size(); ++j) {
                if (&ring == &other && (j == i || (j + 1) % ring.size() == i)) continue;
                auto a = other[j], d = other[(j + 1) % other.size()] - a;
                const double clearance = radius * 8;
                // Segments outside this box cannot reduce the current radius.
                if (p.x + clearance <= std::min(a.x, a.x + d.x) || p.x - clearance >= std::max(a.x, a.x + d.x) ||
                    p.y + clearance <= std::min(a.y, a.y + d.y) || p.y - clearance >= std::max(a.y, a.y + d.y)) continue;
                double t = (d * d) > 0 ? std::clamp(((p - a) * d) / (d * d), 0.0, 1.0) : 0;
                const double distanceSquared = Vec2DHelper::distanceSquared(p, a + d * t);
                if (distanceSquared < clearance * clearance) radius = std::sqrt(distanceSquared) * 0.125;
            }
        }
    }
    struct BoundaryPoint { Vec2D position, inward; };
    std::vector<std::vector<BoundaryPoint>> boundaries;
    std::vector<std::vector<Point>> roof;
    if (lineWidth == 0) for (const auto &ring : loops) {
        std::vector<BoundaryPoint> boundary;
        boundary.reserve(ring.size());
        for (size_t i = 0; i < ring.size(); ++i) {
            auto p = ring[i];
            if (radius == 0) { boundary.push_back({p, {0, 0}}); continue; }
            auto incoming = Vec2DHelper::normalizeOrZero(p - ring[(i + ring.size() - 1) % ring.size()]);
            auto outgoing = Vec2DHelper::normalizeOrZero(ring[(i + 1) % ring.size()] - p);
            double turn = std::atan2(Vec2DHelper::crossProduct(incoming, outgoing), incoming * outgoing);
            auto bisector = Vec2DHelper::perpendicular(incoming) + Vec2DHelper::perpendicular(outgoing);
            double divisor = 1 + (incoming * outgoing);
            if (radius == 0 || std::abs(turn) < 1e-5 || divisor < 1e-5) {
                boundary.push_back({p, divisor > 1e-5 ? bisector * (radius / divisor) : Vec2D(0, 0)});
                continue;
            }
            const double signedRadius = std::copysign(radius, turn);
            auto center = p + bisector * (signedRadius / divisor);
            auto radial = Vec2DHelper::perpendicular(incoming) * -signedRadius;
            const int segments = std::max(1, static_cast<int>(std::ceil(std::abs(turn) / (M_PI / 8))));
            for (int step = 0; step <= segments; ++step) {
                double angle = turn * step / segments;
                auto rotated = Vec2DHelper::rotate(radial, Vec2D(0, 0), std::sin(angle), std::cos(angle));
                boundary.push_back({center + rotated, rotated * (-radius / signedRadius)});
            }
        }
        if (radius > 0) {
            roof.emplace_back();
            for (auto &p : boundary) roof.back().push_back({p.position.x, p.position.y});
        }
        boundaries.push_back(std::move(boundary));
    }
    struct VertexHash {
        size_t operator()(const std::array<double, 12> &key) const {
            size_t result = 0;
            // Position, normal and level distribute vertices; equality still checks every attribute.
            for (size_t i : {0, 1, 2, 3, 7, 8}) std::hash_combine(result, key[i]);
            return result;
        }
    };
    std::unordered_map<std::array<double, 12>, uint16_t, VertexHash> welded;

    const size_t estimatedVertices = std::min<size_t>(coordinates.size() * (radius > 0 ? 48 : lineWidth > 0 ? 10 : 5), UINT16_MAX);
    welded.reserve(estimatedVertices);
    mesh.vertices.reserve(estimatedVertices);
    mesh.indices.reserve(triangles.size() + coordinates.size() * 6);
    std::vector<PolygonExtrusionVertex> polygon, clipped;
    std::vector<std::array<PolygonExtrusionVertex, 3>> pending;
    const auto weldVertex = [&](PolygonExtrusionVertex v) {
        if (v.position.x == bounds.x || v.position.x == bounds.x + bounds.width) v.inset.x = 0;
        if (v.position.y == bounds.y || v.position.y == bounds.y + bounds.height) v.inset.y = 0;
        const std::array<double, 12> key{v.position.x, v.position.y, v.normal.x, v.normal.y, v.inset.x, v.inset.y,
                                        v.drop, v.level, v.normalUp, v.patternPosition.x, v.patternPosition.y, v.wall};
        auto [it, inserted] = welded.try_emplace(key, static_cast<uint16_t>(mesh.vertices.size()));
        if (inserted) {
            if (mesh.vertices.size() >= UINT16_MAX) throw std::length_error("Extrusion exceeds 16-bit vertex capacity");
            mesh.vertices.push_back(v);
        }
        return it->second;
    };
    const auto writeIndices = [&](uint16_t a, uint16_t b, uint16_t c) {
        if (a != b && b != c && a != c) mesh.indices.insert(mesh.indices.end(), {a, b, c});
    };
    const auto writeTriangle = [&](const PolygonExtrusionVertex &a, const PolygonExtrusionVertex &b, const PolygonExtrusionVertex &c) {
        const auto ia = weldVertex(a), ib = weldVertex(b), ic = weldVertex(c);
        writeIndices(ia, ib, ic);
    };
    const auto inBounds = [&](const auto &v) {
        return v.position.x >= bounds.x && v.position.x <= bounds.x + bounds.width &&
               v.position.y >= bounds.y && v.position.y <= bounds.y + bounds.height;
    };
    const auto needsSubdivision = [&](const auto &a, const auto &b, const auto &c) {
        return std::isfinite(maxSegmentLength) &&
            (Vec2DHelper::distance(a.position, b.position) > maxSegmentLength ||
             Vec2DHelper::distance(b.position, c.position) > maxSegmentLength ||
             Vec2DHelper::distance(c.position, a.position) > maxSegmentLength);
    };
    auto emit = [&](const PolygonExtrusionVertex &a, const PolygonExtrusionVertex &b, const PolygonExtrusionVertex &c) {
        // Contained triangles that already meet the subdivision limit need no scratch buffers.
        const bool contained = inBounds(a) && inBounds(b) && inBounds(c);
        if (contained && !needsSubdivision(a, b, c)) {
            writeTriangle(a, b, c);
            return;
        }
        polygon.assign({a, b, c});
        for (int plane = 0; !contained && plane < 4 && !polygon.empty(); ++plane) {
            bool x = plane < 2, low = plane % 2 == 0;
            double edge = x ? bounds.x + (low ? 0 : bounds.width) : bounds.y + (low ? 0 : bounds.height);
            auto axis = [x](const auto &v) { return x ? v.position.x : v.position.y; };
            auto inside = [&](const auto &v) { return low ? axis(v) >= edge : axis(v) <= edge; };
            clipped.clear();
            auto previous = polygon.back();
            for (auto point : polygon) {
                if (inside(previous) != inside(point)) {
                    auto first = axis(previous) < axis(point) ? previous : point;
                    auto last = axis(previous) < axis(point) ? point : previous;
                    auto cut = PolygonExtrusionVertex::mix(first, last, (edge - axis(first)) / (axis(last) - axis(first)));
                    if (x) { cut.position.x = edge; cut.inset.x = 0; }
                    else { cut.position.y = edge; cut.inset.y = 0; }
                    clipped.push_back(cut);
                }
                if (inside(point)) clipped.push_back(point);
                previous = point;
            }
            polygon.swap(clipped);
        }
        pending.clear();
        for (size_t i = 1; i + 1 < polygon.size(); ++i) pending.push_back({polygon[0], polygon[i], polygon[i + 1]});
        while (!pending.empty()) {
            auto triangle = pending.back(); pending.pop_back();
            int longest = 0;
            double longestLength = 0;
            if (std::isfinite(maxSegmentLength)) for (int i = 0; i < 3; ++i) {
                const double length = Vec2DHelper::distance(triangle[i].position, triangle[(i + 1) % 3].position);
                if (length > longestLength) { longest = i; longestLength = length; }
            }
            if (longestLength > maxSegmentLength) {
                auto a = triangle[longest], b = triangle[(longest + 1) % 3], c = triangle[(longest + 2) % 3];
                auto midpoint = PolygonExtrusionVertex::mix(a, b, 0.5);
                pending.push_back({a, midpoint, c}); pending.push_back({midpoint, b, c});
                continue;
            }
            writeTriangle(triangle[0], triangle[1], triangle[2]);
        }
    };
    const auto emitQuad = [&](const PolygonExtrusionVertex &a, const PolygonExtrusionVertex &b,
                              const PolygonExtrusionVertex &c, const PolygonExtrusionVertex &d) {
        if (inBounds(a) && inBounds(b) && inBounds(c) && inBounds(d) &&
            !needsSubdivision(a, b, c) && !needsSubdivision(b, d, c)) {
            const auto ia = weldVertex(a), ib = weldVertex(b), ic = weldVertex(c), id = weldVertex(d);
            writeIndices(ia, ib, ic);
            writeIndices(ib, id, ic);
        } else {
            emit(a, b, c);
            emit(b, d, c);
        }
    };
    const auto tileCut = [&](Vec2D a, Vec2D b) {
        return (a.x == b.x && (a.x <= bounds.x || a.x >= bounds.x + bounds.width)) ||
               (a.y == b.y && (a.y <= bounds.y || a.y >= bounds.y + bounds.height));
    };
    if (lineWidth > 0) {
        for (const auto &ring : loops) {
            std::vector<Vec2D> offsets;
            for (size_t i = 0; i < ring.size(); ++i) {
                auto incoming = Vec2DHelper::normalizeOrZero(ring[i] - ring[(i + ring.size() - 1) % ring.size()]);
                auto outgoing = Vec2DHelper::normalizeOrZero(ring[(i + 1) % ring.size()] - ring[i]);
                double denominator = 1 + incoming * outgoing;
                auto miter = denominator > 1e-6 ? (Vec2DHelper::perpendicular(incoming) + Vec2DHelper::perpendicular(outgoing)) / denominator
                                              : Vec2DHelper::perpendicular(outgoing);
                // A buffered source cut is not a corner. Continue the real edge through
                // the cut so widening cannot bring a false wall or miter into the tile.
                if (tileCut(ring[(i + ring.size() - 1) % ring.size()], ring[i])) miter = Vec2DHelper::perpendicular(outgoing);
                if (tileCut(ring[i], ring[(i + 1) % ring.size()])) miter = Vec2DHelper::perpendicular(incoming);
                // Bound acute joins, matching the existing line renderer's miter limit.
                double length = Vec2DHelper::length(miter);
                offsets.push_back(miter * (0.5 * lineWidth / std::max(1.0, length / 2.0)));
            }
            double distance = 0;
            for (size_t i = 0; i < ring.size(); ++i) {
                size_t j = (i + 1) % ring.size();
                double end = distance + Vec2DHelper::distance(ring[i], ring[j]);
                if (!tileCut(ring[i], ring[j])) {
                    auto a = ring[i] + offsets[i], b = ring[j] + offsets[j];
                    auto c = ring[i] - offsets[i], d = ring[j] - offsets[j];
                    const auto top = [](Vec2D p) { return PolygonExtrusionVertex{p, {0, 0}, {0, 0}, 0, 1, 1, p, 0}; };
                    emitQuad(top(a), top(c), top(b), top(d));
                    const auto side = [&](Vec2D p, Vec2D q, double start, double finish) {
                        auto n = -Vec2DHelper::perpendicular(Vec2DHelper::normalizeOrZero(q - p));
                        PolygonExtrusionVertex lowP{p, n, {0, 0}, 0, 0, 0, {start, 0}, 1};
                        PolygonExtrusionVertex lowQ{q, n, {0, 0}, 0, 0, 0, {finish, 0}, 1};
                        auto highP = lowP, highQ = lowQ; highP.level = highQ.level = 1;
                        emitQuad(lowP, lowQ, highP, highQ);
                    };
                    side(b, a, end, distance); side(c, d, distance, end);
                }
                distance = end;
            }
        }
        return mesh;
    }
    if (radius == 0) {
        const auto top = [](Vec2D p) { return PolygonExtrusionVertex{p, {0, 0}, {0, 0}, 0, 1, 1, p, 0}; };
        for (size_t i = 0; i < triangles.size(); i += 3) {
            auto a = coordinates[triangles[i]], b = coordinates[triangles[i + 1]], c = coordinates[triangles[i + 2]];
            if (Vec2DHelper::crossProduct(a, b, c) < 0) std::swap(b, c);
            emit(top(a), top(b), top(c));
        }
    } else {
        std::vector<PolygonExtrusionVertex> top;
        for (auto &boundary : boundaries) for (auto &p : boundary)
            top.push_back({p.position, {0, 0}, p.inward, 0, 1, 1, p.position, 0});
        auto roofIndices = mapbox::earcut<uint32_t>(roof);
        for (size_t i = 0; i < roofIndices.size(); i += 3) emit(top[roofIndices[i]], top[roofIndices[i + 1]], top[roofIndices[i + 2]]);
    }
    for (auto &boundary : boundaries) {
        double distance = 0;
        for (size_t i = 0; i < boundary.size(); ++i) {
          auto a = boundary[i], b = boundary[(i + 1) % boundary.size()];
          double start = distance;
          distance += Vec2DHelper::distance(a.position, b.position);
          // Buffered source cuts outside the tile disappear during clipping.
          if ((a.position.x == bounds.x && b.position.x == bounds.x) || (a.position.x == bounds.x + bounds.width && b.position.x == bounds.x + bounds.width) ||
              (a.position.y == bounds.y && b.position.y == bounds.y) || (a.position.y == bounds.y + bounds.height && b.position.y == bounds.y + bounds.height)) continue;
          auto normal = -Vec2DHelper::perpendicular(Vec2DHelper::normalizeOrZero(b.position - a.position));
          auto make = [&](BoundaryPoint p, double angle, double level, double u) {
              auto n = radius > 0 ? -Vec2DHelper::normalizeOrZero(p.inward) : normal;
              return PolygonExtrusionVertex{p.position, n * std::cos(angle), p.inward * (1 - std::cos(angle)),
                                            level * radius * (1 - std::sin(angle)), level, std::sin(angle), {u, 0}, 1};
          };
          auto bottomA = make(a, 0, 0, start), bottomB = make(b, 0, 0, distance);
          auto upperA = make(a, 0, 1, start), upperB = make(b, 0, 1, distance);
          emitQuad(bottomA, bottomB, upperA, upperB);
          if (radius > 0) for (int step = 1; step <= 4; ++step) {
              double angle = step * M_PI / 8;
              auto nextA = make(a, angle, 1, start), nextB = make(b, angle, 1, distance);
              emitQuad(upperA, upperB, nextA, nextB);
              upperA = nextA; upperB = nextB;
          }
      }
    }
    return mesh;
}
