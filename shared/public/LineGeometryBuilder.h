//
//  LineGeometryBuilder.h
//  MapCore
//
//  Created by Nicolas Märki on 26.05.2025.
//
#pragma once
#include "Vec3DHelper.h"
#include "LineGroup2dInterface.h"
#include "LineCapType.h"
#include "LineJoinType.h"
#include "ReleasableAllocator.h"
#include "OwnedBytesHelper.h"
#include "LineVertex.h"
#include "Vec2F.h"
#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <limits>
#include <type_traits>
#include <utility>

class LineGeometryBuilder {
  public:
    template <typename Attribute> struct Mesh {
        std::vector<Attribute, ReleasableAllocator<Attribute>> vertices;
        std::vector<uint32_t, ReleasableAllocator<uint32_t>> indices;
    };

    // Width rows share the existing centerline stations. Splitting a strip's
    // diagonal would add longitudinal terrain samples only inside the stroke,
    // leaving its outer edges on a different path over curved terrain.
    template <typename Attribute>
    static void subdivide(Mesh<Attribute> &mesh, const Vec3D &origin, int factor,
                          double maxSegmentLength = std::numeric_limits<double>::infinity()) {
        const int widthLevels = std::clamp(factor, 0, maxWidthLevels);
        if (widthLevels > 0) {
            subdivideAtLevel(mesh, origin, widthLevels, std::numeric_limits<double>::infinity());
        }
        if (maxSegmentLength > 0 && std::isfinite(maxSegmentLength)) {
            // Length refinement splits every edge spanning the same stations,
            // including the outer edges, independently of width refinement.
            subdivideAtLevel(mesh, origin, 0, maxSegmentLength);
        }
    }

    static double unpackExtrude(uint32_t packed, bool offset) {
        const uint16_t bits = offset ? packed >> 16 : packed & 0xffff;
        return (bits >= 32768 ? int(bits) - 65536 : int(bits)) * (2.0 / 32767.0);
    }

    template <typename Attribute>
    static void upload(const std::shared_ptr<LineGroup2dInterface> &line, Mesh<Attribute> mesh, const Vec3D &origin, bool is3d) {
        const auto count = static_cast<uint32_t>(mesh.vertices.size());
        auto indices = compactLineIndices(std::move(mesh.indices), count);
        line->setLines(OwnedBytesHelper::fromVector(std::move(mesh.vertices)), indices, origin, is3d);
    }
    // Packing factor used to combine the per-vertex line style index and the line side into a
    // single vertex attribute float: styling = styleIndex * styleSidePackingFactor + side.
    // side is in [-1, 1] and styleIndex is a small non-negative integer (< maxStylesPerGroup),
    // so the shader recovers them via round(styling / factor) and styling - styleIndex * factor.
    // This constant MUST match the decode constant in the line shaders (Metal LineShader.metal
    // and the OpenGL ColorLineGroup2dShaderOpenGl vertex shader).
    static constexpr float styleSidePackingFactor = 100.0f;

    // Fit original source progress to the same float distances accumulated by lengthPrefix.
    // Fragment endpoints stay fixed; interior progress is approximate after simplification/projection.
    static Vec2F progressConversion(const std::vector<Vec3D> &points, double start, double end) {
        float length = 0.0f;
        for (size_t i = 1; i < points.size(); ++i)
            length += float(Vec3DHelper::length(points[i] - points[i - 1]));
        return Vec2F(float(start), length > 0.0f ? float((end - start) / length) : 0.0f);
    }

    template <typename Attribute>
    static void buildLines(const std::shared_ptr<LineGroup2dInterface> &line,
                           const std::vector<std::tuple<std::vector<Vec3D>, int>> &lines, const Vec3D &origin, LineCapType capType,
                           LineJoinType defaultJoinType, bool is3d, bool optimizeForDots, float lineOffset = 0.0f) {
        upload(line, buildMesh<Attribute>(lines, origin, capType, defaultJoinType, is3d, optimizeForDots, lineOffset), origin, is3d);
    }

    template <typename Attribute>
    static Mesh<Attribute> buildMesh(const std::vector<std::tuple<std::vector<Vec3D>, int>> &lines, const Vec3D &origin,
                                    LineCapType capType, LineJoinType defaultJoinType, bool is3d, bool optimizeForDots,
                                    float lineOffset = 0.0f,
                                    const std::vector<std::vector<float>> *lengthPrefixes = nullptr) {

        if (optimizeForDots) {
            defaultJoinType = LineJoinType::ROUND; // Force miter join for dot optimization
            capType = LineCapType::ROUND; // Force round cap for dot optimization
        }

        static_assert(std::is_same_v<Attribute, SimpleLineVertex> || std::is_same_v<Attribute, SimpleLineVertex3d> ||
                      std::is_same_v<Attribute, PackedLineVertex> || std::is_same_v<Attribute, PackedLineVertex3d>);
        assert(((std::is_same_v<Attribute, SimpleLineVertex3d> || std::is_same_v<Attribute, PackedLineVertex3d>) == is3d));
        std::vector<Attribute, ReleasableAllocator<Attribute>> lineAttributes;
        std::vector<uint32_t, ReleasableAllocator<uint32_t>> lineIndices;
        reserveEstimatedNumVertices(lines, defaultJoinType, capType, is3d, lineAttributes, lineIndices);

        uint32_t vertexCount = 0;
        int numLines = (int)lines.size();
        for (int lineIndex = numLines - 1; lineIndex >= 0; lineIndex--) {
            const auto &lineData = lines[lineIndex];
            const auto &renderCoords = std::get<0>(lineData);
            const int lineStyleIndex = std::get<1>(lineData);

            int pointCount = (int)renderCoords.size();

            if (pointCount < 2) {
                continue; // Skip lines with less than 2 points
            }

            float prefixTotalLineLength = 0.0;
            float lineLength = 0;
            float cosHalfAngle = 0;

            Vec3D pLast(0, 0, 0), normal(0, 0, 0), lastNormal(0, 0, 0), lineVec(0, 0, 0), lastLineVec(0, 0, 0),
                pOriginLine(0, 0, 0);

            int32_t preIndex = -1, prePreIndex = -1;

            for (int currentIndex = 0, nextIndex = 0; currentIndex < pointCount; currentIndex = nextIndex) {
                const Vec3D &p = renderCoords[currentIndex];

                // Positions can omit terrain height while dash distances follow
                // the elevated centerline. Keep those per-point metrics separate.
                if (lengthPrefixes) prefixTotalLineLength = lengthPrefixes->at(lineIndex).at(currentIndex);
                else prefixTotalLineLength += lineLength;

                bool sharpCornerHandling = false;
                bool isUTurn = false;
                float extrudeScale = 1.0;
                LineJoinType actualJoinType = defaultJoinType;

                float turnDirection = 0;

                Vec3D extrude(0, 0, 0), extrudeMirror(0, 0, 0), extrudeMirrorLast(0, 0, 0), extrudeLineVec(0, 0, 0);

                if (currentIndex > 0) {
                    lastNormal = normal;
                    lastLineVec = lineVec;
                }

                // search for next point with non-zero length vector from current point
                lineLength = 0;
                while (lineLength == 0) {
                    nextIndex++;
                    if (nextIndex >= pointCount) {
                        break;
                    }
                    lineVec = renderCoords[nextIndex] - p;
                    lineLength = Vec3DHelper::length(lineVec);
                }

                if (lineLength > 0 && nextIndex < pointCount) {

                    lineVec /= lineLength;

                    if (is3d) {
                        pOriginLine = Vec3DHelper::normalize(Vec3D(p.x + origin.x, p.y + origin.y, p.z + origin.z));
                        normal = Vec3DHelper::normalize(Vec3DHelper::crossProduct(pOriginLine, lineVec));
                    } else {
                        normal = Vec3DHelper::normalize(Vec3D(-lineVec.y, lineVec.x, 0.0));
                    }

                    if (currentIndex > 0) {
                        // A 180-degree turn has no unique bisector. Use the previous normal
                        // for this extrusion while preserving the outgoing segment normal.
                        isUTurn = Vec3DHelper::dotProduct(lastNormal, normal) <= -0.999;
                        extrude = isUTurn ? lastNormal : (normal + lastNormal);
                        extrudeMirrorLast = extrude - 2.0 * (lastLineVec * (Vec3DHelper::dotProduct(extrude, lastLineVec)));
                        extrudeMirror = extrude - 2.0 * (lineVec * (Vec3DHelper::dotProduct(extrude, lineVec)));

                        double extrudeLength = Vec3DHelper::length(extrude);
                        if (extrudeLength > 0) {
                            extrude /= extrudeLength;
                        }
                        double extrudeMirrorLastLength = Vec3DHelper::length(extrudeMirrorLast);
                        if (extrudeMirrorLastLength > 0) {
                            extrudeMirrorLast /= extrudeMirrorLastLength;
                        }
                        double extrudeMirrorLength = Vec3DHelper::length(extrudeMirror);
                        if (extrudeMirrorLength > 0) {
                            extrudeMirror /= extrudeMirrorLength;
                        }

                        if (is3d) {
                            cosHalfAngle = Vec3DHelper::dotProduct(extrude, normal);

                            Vec3D cross = Vec3DHelper::crossProduct(lastLineVec, lineVec); // 3D cross product
                            turnDirection = Vec3DHelper::dotProduct(cross, pOriginLine);   // Project onto reference normal

                        } else {
                            cosHalfAngle = extrude.x * normal.x + extrude.y * normal.y;
                            turnDirection = (lastNormal.x * normal.y - lastNormal.y * normal.x); // 2D cross product
                        }

                        if (isUTurn) {
                            turnDirection = 0.0;
                        }

                        extrudeScale = !isUTurn && cosHalfAngle != 0 ? std::abs(1.0 / cosHalfAngle) : 1.0;

                        if (extrudeScale > 2.0) {
                            if (actualJoinType == LineJoinType::MITER) {
                                actualJoinType = LineJoinType::BEVEL;
                            }
                            sharpCornerHandling = true;
                        }
                    } else {
                        extrude = normal;
                        extrudeLineVec = lineVec;
                    }
                } else if (currentIndex > 0) {
                    // last point
                    extrude = lastNormal;
                    extrudeLineVec = -lastLineVec;
                } else {
                    lineLength = 0;
                    continue;
                }

                // Move every vertex at this point together, including cap centers and join fans.
                Vec3D offsetExtrude = extrude * extrudeScale;
                if (pointCount > 3 && renderCoords.front() == renderCoords.back() &&
                    (currentIndex == 0 || nextIndex >= pointCount)) {
                    // Both copies of a closed ring's endpoint need the same offset miter.
                    Vec3D incoming(0, 0, 0), outgoing(0, 0, 0);
                    for (int i = pointCount - 2; i > 0 && Vec3DHelper::length(incoming) == 0; --i)
                        incoming = p - renderCoords[i];
                    for (int i = 1; i < pointCount && Vec3DHelper::length(outgoing) == 0; ++i)
                        outgoing = renderCoords[i] - p;
                    const Vec3D radial = is3d ? Vec3DHelper::normalize(p + origin) : Vec3D(0, 0, 1);
                    const Vec3D a = Vec3DHelper::normalize(is3d ? Vec3DHelper::crossProduct(radial, incoming)
                                                               : Vec3D(-incoming.y, incoming.x, 0));
                    const Vec3D b = Vec3DHelper::normalize(is3d ? Vec3DHelper::crossProduct(radial, outgoing)
                                                               : Vec3D(-outgoing.y, outgoing.x, 0));
                    const double denominator = 1.0 + Vec3DHelper::dotProduct(a, b);
                    offsetExtrude = denominator > 1e-6 ? (a + b) / denominator : b;
                }
                // ponytail: limit offset miters like stroke joins; split offset bevels if exact acute joins are needed.
                const double offsetLength = Vec3DHelper::length(offsetExtrude);
                if (offsetLength > 2.0) offsetExtrude *= 2.0 / offsetLength;
                // Flat render coordinates have y down; sphere coordinates have outward normals.
                if (is3d) offsetExtrude = -offsetExtrude;

                float endSide = 0;
                if (currentIndex == 0) {
                    endSide = -1;
                } else if (currentIndex == pointCount - 1) {
                    endSide = 1;
                }

                if (endSide == -1 && capType == LineCapType::ROUND) {
                    auto originalPrePreIndex = prePreIndex;
                    auto originalPreIndex = preIndex;
                    float prefixCorrection = 0.0;
                    pushLineVertex(p, Vec3D(0, 0, 0), 1.0, 0, prefixTotalLineLength, prefixCorrection, lineStyleIndex, false, false, vertexCount,
                                   prePreIndex, preIndex, lineAttributes, lineIndices, is3d, offsetExtrude);
                    int32_t centerIndex = preIndex;
                    bool isFirstCapRingVertex = true;
                    for (float r = -1; r <= 1; r += 0.2) {
                        Vec3D roundExtrude = Vec3DHelper::normalize(extrude * r - extrudeLineVec * (1.0 - std::abs(r)));
                        prefixCorrection = Vec3DHelper::dotProduct(roundExtrude, lastLineVec);
                        prePreIndex = centerIndex;
                        pushLineVertex(p, roundExtrude, 1.0, 1.0, prefixTotalLineLength, prefixCorrection, lineStyleIndex, !isFirstCapRingVertex, endSide == -1,
                                       vertexCount, prePreIndex, preIndex, lineAttributes, lineIndices, is3d, offsetExtrude);
                        isFirstCapRingVertex = false;
                    }
                    prePreIndex = originalPrePreIndex;
                    preIndex = originalPreIndex;
                }

                for (int8_t side = -1; side <= 1; side += 2) {
                    Vec3D pointExtrude = extrude * (double)side;
                    if (capType == LineCapType::SQUARE && endSide != 0) {
                        pointExtrude = pointExtrude + extrudeLineVec * endSide;
                    }
                    if (side * turnDirection < 0 && endSide == 0) {
                        if (sharpCornerHandling) {
                            float prefixCorrection = Vec3DHelper::dotProduct(lastNormal * (double)side * 1.0, lastLineVec);
                            pushLineVertex(p, lastNormal * (double)side, 1.0, side, prefixTotalLineLength, prefixCorrection, lineStyleIndex, true, side == -1,
                                           vertexCount, prePreIndex, preIndex, lineAttributes, lineIndices, is3d, offsetExtrude); // Vertex 2
                        } else {
                            float prefixCorrection = Vec3DHelper::dotProduct(extrudeMirrorLast * (double)side * extrudeScale, lastLineVec);
                            pushLineVertex(p, extrudeMirrorLast * (double)side, extrudeScale, side, prefixTotalLineLength, prefixCorrection, lineStyleIndex, true, side == -1,
                                           vertexCount, prePreIndex, preIndex, lineAttributes, lineIndices, is3d, offsetExtrude); // Vertex 2
                        }
                    } else {
                        if (endSide == 0 && sharpCornerHandling) {
                            float prefixCorrection = Vec3DHelper::dotProduct(lastNormal * 1.0, lastLineVec);
                            pushLineVertex(p, lastNormal * (double) side, 1.0, side, prefixTotalLineLength, prefixCorrection, lineStyleIndex, true, side == -1,
                                           vertexCount, prePreIndex, preIndex, lineAttributes, lineIndices, is3d, offsetExtrude); // Vertex 3
                        } else {
                            float prefixCorrection = Vec3DHelper::dotProduct(pointExtrude * extrudeScale, lastLineVec);
                            pushLineVertex(p, pointExtrude, extrudeScale, side, prefixTotalLineLength, prefixCorrection, lineStyleIndex, true, side == -1,
                                           vertexCount, prePreIndex, preIndex, lineAttributes, lineIndices, is3d, offsetExtrude); // Vertex 0, 1, 10, 11
                        }
                    }
                }

                if (isUTurn) {
                    // Finish the incoming strip here: a U-turn swaps geometric left and right,
                    // so keeping the strip connected would create crossing triangles.
                    prePreIndex = -1;
                    preIndex = -1;

                    const Vec3D outgoingOffsetExtrude = is3d ? -normal : normal;
                    const auto addRoundJoin = [&](const Vec3D &endpointOffset, const Vec3D &from, const Vec3D &to) {
                        prePreIndex = -1;
                        preIndex = -1;
                        pushLineVertex(p, Vec3D(0, 0, 0), 1.0, 0.0, prefixTotalLineLength, 0.0, lineStyleIndex, false, false,
                                       vertexCount, prePreIndex, preIndex, lineAttributes, lineIndices, is3d, endpointOffset);
                        const int32_t centerIndex = preIndex;
                        constexpr int joinSegmentCount = 5;
                        for (int step = 0; step <= joinSegmentCount; ++step) {
                            const double t = (double)step / joinSegmentCount;
                            const Vec3D roundExtrude = Vec3DHelper::normalize(from * (1.0 - t) + to * t);
                            const float prefixCorrection = Vec3DHelper::dotProduct(roundExtrude, lastLineVec);
                            prePreIndex = centerIndex;
                            pushLineVertex(p, roundExtrude, 1.0, 1.0, prefixTotalLineLength, prefixCorrection, lineStyleIndex, step > 0, false,
                                           vertexCount, prePreIndex, preIndex, lineAttributes, lineIndices, is3d, endpointOffset);
                        }
                    };

                    if (lineOffset == 0.0f) {
                        // Both offset endpoints coincide, so two quarter-arcs form one round tip.
                        addRoundJoin(offsetExtrude, -lastNormal, lastLineVec);
                        addRoundJoin(offsetExtrude, lastLineVec, lastNormal);
                    } else {
                        const double offsetDirection = lineOffset > 0.0f ? 1.0 : -1.0;
                        const Vec3D incomingShift = lastNormal * -offsetDirection;
                        const Vec3D outgoingShift = lastNormal * offsetDirection;

                        addRoundJoin(offsetExtrude, lastLineVec, -incomingShift);
                        addRoundJoin(outgoingOffsetExtrude, lastLineVec, -outgoingShift);

                        // Trim the connector's inner half to the route edge. Its outer half and
                        // the quarter-arcs complete the join without overlapping triangles.
                        const Vec3D across = lastNormal - normal;
                        const Vec3D connectorNormal = Vec3DHelper::normalize(is3d
                                                                             ? Vec3DHelper::crossProduct(across, pOriginLine)
                                                                             : Vec3D(across.y, -across.x, 0));
                        prePreIndex = -1;
                        preIndex = -1;
                        for (const auto &endpoint : {std::pair{offsetExtrude, incomingShift},
                                                     std::pair{outgoingOffsetExtrude, outgoingShift}}) {
                            for (int8_t side = -1; side <= 1; side += 2) {
                                const Vec3D pointExtrude = connectorNormal * (double)side + endpoint.second;
                                const float prefixCorrection = Vec3DHelper::dotProduct(pointExtrude, lastLineVec);
                                pushLineVertex(p, pointExtrude, 1.0, side, prefixTotalLineLength, prefixCorrection,
                                               lineStyleIndex, true, side == -1, vertexCount, prePreIndex, preIndex,
                                               lineAttributes, lineIndices, is3d, endpoint.first);
                            }
                        }

                        const auto addConnectorEnd = [&](const Vec3D &endpointOffset, const Vec3D &endpointShift) {
                            prePreIndex = -1;
                            preIndex = -1;
                            for (const Vec3D &shift : {endpointShift, Vec3D(0, 0, 0)}) {
                                for (int8_t side = 0; side <= 1; ++side) {
                                    const Vec3D pointExtrude = connectorNormal * (double)side + shift;
                                    const float prefixCorrection = Vec3DHelper::dotProduct(pointExtrude, lastLineVec);
                                    pushLineVertex(p, pointExtrude, 1.0, side, prefixTotalLineLength, prefixCorrection,
                                                   lineStyleIndex, true, false, vertexCount, prePreIndex, preIndex,
                                                   lineAttributes, lineIndices, is3d, endpointOffset);
                                }
                            }
                        };
                        addConnectorEnd(offsetExtrude, incomingShift);
                        addConnectorEnd(outgoingOffsetExtrude, outgoingShift);
                    }

                    // Seed the outgoing route independently, with its own normal and offset.
                    prePreIndex = -1;
                    preIndex = -1;

                    for (int8_t side = -1; side <= 1; side += 2) {
                        const Vec3D pointExtrude = normal * (double)side;
                        const float prefixCorrection = Vec3DHelper::dotProduct(pointExtrude, lineVec);
                        pushLineVertex(p, pointExtrude, 1.0, side, prefixTotalLineLength, prefixCorrection, lineStyleIndex, false, false,
                                       vertexCount, prePreIndex, preIndex, lineAttributes, lineIndices, is3d, outgoingOffsetExtrude);
                    }
                    continue;
                }

                for (int8_t side = -1; side <= 1; side += 2) {
                    Vec3D pointExtrude = extrude * (double)side;
                    if (capType == LineCapType::SQUARE && endSide != 0) {
                        pointExtrude = pointExtrude + extrudeLineVec * endSide;
                    }
                    if (side * turnDirection < 0 && endSide == 0) {
                        bool shouldRound = extrudeScale > 1.1 || optimizeForDots;
                        if (shouldRound && actualJoinType != LineJoinType::MITER) {
                            const double approxAngle = 2 * std::sqrt(2 - 2 * cosHalfAngle);
                            // 2.86 ~= 180/pi / 20 -> approximately one slice per 20 degrees
                            const int stepCount = (actualJoinType == LineJoinType::ROUND) ? std::max(1.0, round(approxAngle * 1.46)) : 1;
                            for (int step = 0; step <= stepCount; step++) {
                                double r = (double)step / (double)stepCount * 0.5;
                                pointExtrude = Vec3DHelper::normalize(lastNormal * (1.0 - r) + normal * r) * (double)side;
                                if (side == 1) {
                                    std::swap(prePreIndex, preIndex);
                                }
                                float prefixCorrection = Vec3DHelper::dotProduct(pointExtrude, lastLineVec);
                                pushLineVertex(p, pointExtrude, 1.0, side, prefixTotalLineLength, prefixCorrection, lineStyleIndex, true, side == -1,
                                               vertexCount, prePreIndex, preIndex, lineAttributes, lineIndices, is3d, offsetExtrude);// Vertex 4, 5
                                if (side == -1) {
                                    std::swap(prePreIndex, preIndex);
                                }
                            }

                            if (sharpCornerHandling) {
                                float prefixCorrection = Vec3DHelper::dotProduct(normal * (double)-side * 1.0, lineVec);
                                pushLineVertex(p, normal * (double)-side, 1.0, -side, prefixTotalLineLength, prefixCorrection, lineStyleIndex, false, -side == -1,
                                               vertexCount, prePreIndex, preIndex, lineAttributes, lineIndices, is3d, offsetExtrude);// Vertex 6
                            } else {
                                float prefixCorrection = Vec3DHelper::dotProduct(extrude * (double)-side * extrudeScale, lineVec);
                                pushLineVertex(p, extrude * (double)-side, extrudeScale, -side, prefixTotalLineLength, prefixCorrection, lineStyleIndex, false, -side == -1,
                                               vertexCount, prePreIndex, preIndex, lineAttributes, lineIndices, is3d, offsetExtrude);// Vertex 6
                            }
                            if (side == 1) {
                                std::swap(prePreIndex, preIndex);
                            }
                            for (int step = 0; step <= stepCount; step++) {
                                double r = (double)step / (double)stepCount * 0.5 + 0.5;
                                pointExtrude = Vec3DHelper::normalize(lastNormal * (1.0 - r) + normal * r) * (double)side;
                                if (side == 1) {
                                    std::swap(prePreIndex, preIndex);
                                }
                                float prefixCorrection = Vec3DHelper::dotProduct(pointExtrude, lineVec);
                                pushLineVertex(p, pointExtrude, 1.0, side, prefixTotalLineLength, prefixCorrection, lineStyleIndex, true, side == -1,
                                               vertexCount, prePreIndex, preIndex, lineAttributes, lineIndices, is3d, offsetExtrude);// Vertex 7, 8
                                if (side == -1) {
                                    std::swap(prePreIndex, preIndex);
                                }
                            }
                            if (side == 1) {
                                std::swap(prePreIndex, preIndex);
                            }
                        }
                        else {
                            if (side == 1) {
                                std::swap(prePreIndex, preIndex);
                            }
                            float prefixCorrection = Vec3DHelper::dotProduct(extrude * (double)side, lastLineVec);
                            pushLineVertex(p, extrude * (double)side, 1.0, side, prefixTotalLineLength, prefixCorrection, lineStyleIndex, true, side == -1,
                                           vertexCount, prePreIndex, preIndex, lineAttributes, lineIndices, is3d, offsetExtrude);
                            std::swap(prePreIndex, preIndex);
                            prefixCorrection = Vec3DHelper::dotProduct(extrude * (double)side, lineVec);
                            pushLineVertex(p, extrude * (double)side, 1.0, side, prefixTotalLineLength, prefixCorrection, lineStyleIndex, false, side == -1,
                                           vertexCount, prePreIndex, preIndex, lineAttributes, lineIndices, is3d, offsetExtrude);
                            std::swap(prePreIndex, preIndex);
                        }

                        if (sharpCornerHandling) {
                            float prefixCorrection = Vec3DHelper::dotProduct(normal * (double)side * 1.0, lineVec);
                            pushLineVertex(p, normal * (double)side, 1.0, side, prefixTotalLineLength, prefixCorrection, lineStyleIndex, true, side == -1,
                                           vertexCount, prePreIndex, preIndex, lineAttributes, lineIndices, is3d, offsetExtrude);// Vertex 9
                        } else {
                            float prefixCorrection = Vec3DHelper::dotProduct(extrudeMirror * (double)side * extrudeScale, lineVec);
                            pushLineVertex(p, extrudeMirror * (double)side, extrudeScale, side, prefixTotalLineLength, prefixCorrection, lineStyleIndex, true, side == -1,
                                           vertexCount, prePreIndex, preIndex, lineAttributes, lineIndices, is3d, offsetExtrude);// Vertex 9
                        }
                        if (side == -1) {
                            std::swap(prePreIndex, preIndex);
                        }
                    }


                }

                if (endSide == 1 && capType == LineCapType::ROUND) {
                    auto originalPrePreIndex = prePreIndex;
                    auto originalPreIndex = preIndex;
                    float prefixCorrection = 0;
                    pushLineVertex(p, Vec3D(0, 0, 0), 1.0, 0, prefixTotalLineLength, prefixCorrection, lineStyleIndex, false, false, vertexCount,
                                   prePreIndex, preIndex, lineAttributes, lineIndices, is3d, offsetExtrude);
                    int32_t centerIndex = preIndex;
                    bool isFirstCapRingVertex = true;
                    for (float r = -1; r <= 1; r += 0.2) {
                        Vec3D roundExtrude = Vec3DHelper::normalize(extrude * r - extrudeLineVec * (1.0 - std::abs(r)));
                        float prefixCorrection = Vec3DHelper::dotProduct(roundExtrude, lineVec);
                        prePreIndex = centerIndex;
                        pushLineVertex(p, roundExtrude, 1.0, 1.0, prefixTotalLineLength, prefixCorrection, lineStyleIndex, !isFirstCapRingVertex, endSide == -1,
                                       vertexCount, prePreIndex, preIndex, lineAttributes, lineIndices, is3d, offsetExtrude);
                        isFirstCapRingVertex = false;
                    }
                    prePreIndex = originalPrePreIndex;
                    preIndex = originalPreIndex;
                }


            }
        }

        return {std::move(lineAttributes), std::move(lineIndices)};
    }

    // Unfold the centerline into a straight strip, then orient its width along
    // local up. This avoids rotating horizontal miters into height spikes at bends.
    // Round/square caps keep their along-line extension and distance correction.
    template <typename Attribute>
    static Mesh<Attribute> buildVerticalMesh(const std::vector<std::tuple<std::vector<Vec3D>, int>> &lines,
                                            const Vec3D &origin, LineCapType cap, bool dotted,
                                            const std::vector<std::vector<bool>> *ownedSegments = nullptr) {
        static_assert(std::is_same_v<Attribute, SimpleLineVertex3d> || std::is_same_v<Attribute, PackedLineVertex3d>);
        using Flat = std::conditional_t<std::is_same_v<Attribute, SimpleLineVertex3d>, SimpleLineVertex, PackedLineVertex>;
        Mesh<Attribute> result;
        for (size_t lineIndex = 0; lineIndex < lines.size(); ++lineIndex) {
            const auto &[source, style] = lines[lineIndex];
            const auto *mask = ownedSegments ? &ownedSegments->at(lineIndex) : nullptr;
            if (mask && std::none_of(mask->begin(), mask->end(), [](bool owned) { return owned; })) continue;
            std::vector<Vec3D> points;
            std::vector<Vec3D> unfolded;
            std::vector<size_t> sourceStations;
            float distance = 0;
            for (size_t station = 0; station < source.size(); ++station) {
                const auto &point = source[station];
                if (!points.empty()) {
                    const float segment = float(Vec3DHelper::length(point - points.back()));
                    if (segment == 0 || distance + segment == distance) continue;
                    distance += segment;
                }
                points.push_back(point);
                unfolded.emplace_back(distance, 0, 0);
                if (mask) sourceStations.push_back(station);
            }
            if (points.size() < 2) continue;
            const auto flat = buildMesh<Flat>({{unfolded, style}}, {0, 0, 0}, cap, LineJoinType::MITER, false, dotted);
            const auto first = static_cast<uint32_t>(result.vertices.size());
            std::vector<size_t> vertexStations;
            if (mask) vertexStations.reserve(flat.vertices.size());
            for (const auto &v : flat.vertices) {
                const auto station = std::lower_bound(unfolded.begin(), unfolded.end(), v.position[0],
                    [](const Vec3D &p, float x) { return p.x < x; });
                const size_t i = std::min(size_t(station - unfolded.begin()), points.size() - 1);
                if (mask) vertexStations.push_back(i);
                const auto up = Vec3DHelper::normalize(points[i] + origin);
                Vec3D tangent = i == 0 ? points[1] - points[0] :
                    i + 1 == points.size() ? points[i] - points[i - 1] : points[i + 1] - points[i - 1];
                tangent = tangent - up * Vec3DHelper::dotProduct(tangent, up);
                if (Vec3DHelper::length(tangent) < 1e-12) {
                    tangent = points[i == 0 ? 1 : i - 1] - points[i];
                    tangent = tangent - up * Vec3DHelper::dotProduct(tangent, up);
                }
                tangent = Vec3DHelper::normalize(tangent);
                auto right = -Vec3DHelper::normalize(Vec3DHelper::crossProduct(up, tangent));
                // The lateral pixel offset still follows the path around bends.
                // Use a shared, bounded offset miter, including the closed seam.
                const bool closed = points.size() > 3 && points.front() == points.back();
                const size_t before = i > 0 ? i - 1 : closed ? points.size() - 2 : i;
                const size_t after = i + 1 < points.size() ? i + 1 : closed ? 1 : i;
                if (before != i && after != i) {
                    const auto incoming = -Vec3DHelper::normalize(Vec3DHelper::crossProduct(up, points[i] - points[before]));
                    const auto outgoing = -Vec3DHelper::normalize(Vec3DHelper::crossProduct(up, points[after] - points[i]));
                    const double denominator = 1.0 + Vec3DHelper::dotProduct(incoming, outgoing);
                    right = denominator > 1e-6 ? (incoming + outgoing) / denominator : outgoing;
                    const double length = Vec3DHelper::length(right);
                    if (length > 2.0) right *= 2.0 / length;
                }
                const auto extrusion = tangent * unpackExtrude(v.packedExtrude[0], false)
                    + up * unpackExtrude(v.packedExtrude[1], false);
                Attribute out{};
                out.position[0] = points[i].x; out.position[1] = points[i].y; out.position[2] = points[i].z;
                out.packedExtrude[0] = packExtrudePair(extrusion.x, right.x);
                out.packedExtrude[1] = packExtrudePair(extrusion.y, right.y);
                out.packedExtrude[2] = packExtrudePair(extrusion.z, right.z);
                out.styling = v.styling;
                if constexpr (std::is_same_v<Attribute, PackedLineVertex3d>) {
                    out.lengthPrefix = v.lengthPrefix;
                    out.lengthCorrection = v.lengthCorrection;
                }
                result.vertices.push_back(out);
            }
            for (size_t j = 0; j < flat.indices.size(); j += 3) {
                if (mask) {
                    const auto lastStation = std::max({vertexStations[flat.indices[j]], vertexStations[flat.indices[j + 1]],
                                                       vertexStations[flat.indices[j + 2]]});
                    // A round cap has all three vertices at one station. Assign
                    // it to its adjacent segment, just like a square cap.
                    const size_t segment = sourceStations[std::max(size_t(1), lastStation)] - 1;
                    if (!mask->at(segment)) continue;
                }
                for (size_t k = j; k < j + 3; ++k) result.indices.push_back(first + flat.indices[k]);
            }
        }
        return result;
    }

    static OwnedBytes compactLineIndices(std::vector<uint32_t, ReleasableAllocator<uint32_t>> indices,
                                          uint32_t vertexCount) {
        // Leave 0xffff unused, so the compact buffer is safe with fixed-index restart too.
        // Larger groups keep their original indices; never split or reorder triangles.
        if (vertexCount <= std::numeric_limits<uint16_t>::max()) {
            std::vector<uint16_t, ReleasableAllocator<uint16_t>> compact(indices.begin(), indices.end());
            return OwnedBytesHelper::fromVector(std::move(compact));
        }
        return OwnedBytesHelper::fromVector(std::move(indices));
    }

    template <typename Attribute>
    static void pushLineVertex(const Vec3D &p, const Vec3D &extrude, const float extrudeScale, const float side,
                               const float prefixTotalLineLength, const float prefixCorrection, const int lineStyleIndex, const bool addTriangle,
                               const bool reverse, uint32_t &vertexCount, int32_t &prePreIndex, int32_t &preIndex,
                               std::vector<Attribute, ReleasableAllocator<Attribute>> &lineAttributes,
                               std::vector<uint32_t, ReleasableAllocator<uint32_t>> &lineIndices,
                               bool is3d, const Vec3D &offsetExtrude) {

        assert(lineStyleIndex >= 0 && lineStyleIndex < 256);
        Attribute vertex{};
        vertex.position[0] = p.x;
        vertex.position[1] = p.y;
        constexpr bool globe = std::is_same_v<Attribute, SimpleLineVertex3d> || std::is_same_v<Attribute, PackedLineVertex3d>;
        if constexpr (globe) vertex.position[2] = p.z;
        vertex.styling = lineStyleIndex * styleSidePackingFactor + side;
        vertex.packedExtrude[0] = packExtrudePair(extrude.x * extrudeScale, offsetExtrude.x);
        vertex.packedExtrude[1] = packExtrudePair(extrude.y * extrudeScale, offsetExtrude.y);
        if constexpr (globe) vertex.packedExtrude[2] = packExtrudePair(extrude.z * extrudeScale, offsetExtrude.z);
        if constexpr (std::is_same_v<Attribute, PackedLineVertex> || std::is_same_v<Attribute, PackedLineVertex3d>) {
            vertex.lengthPrefix = prefixTotalLineLength;
            vertex.lengthCorrection = prefixCorrection;
        }
        lineAttributes.push_back(vertex);

        uint32_t newIndex = vertexCount++;

        if (addTriangle) {
            if (prePreIndex != -1 && preIndex != -1) {
                if (reverse) {
                    lineIndices.push_back(newIndex);
                    lineIndices.push_back(preIndex);
                    lineIndices.push_back(prePreIndex);
                } else {
                    lineIndices.push_back(prePreIndex);
                    lineIndices.push_back(preIndex);
                    lineIndices.push_back(newIndex);
                }
            }
        }
        prePreIndex = preIndex;
        preIndex = newIndex;
    }

    static uint64_t estimateVertexCount(const size_t countCoordinates, const uint64_t capVertices = roundCapVertexCount) {
        return countCoordinates * numVertexPointFactor + numVertexOffset + capVertices;
    }

    static uint64_t getMaxNumLineCoordsForVertexLimit(const uint64_t vertexLimit, const uint64_t capVertices = roundCapVertexCount) {
        return (vertexLimit - capVertices - numVertexOffset) / numVertexPointFactor;
    }

  private:
    static constexpr int maxWidthLevels = 6;

    // Edge lookups dominate subdivision. Keep their short-lived entries in a
    // flat table instead of allocating a tree/hash node for every mesh edge.
    // Traversal always follows triangle order, never hash-table order.
    template <typename Value> class EdgeTable {
        struct Entry { uint64_t key = 0; Value value{}; };
        std::vector<Entry> entries;
        size_t count = 0;

        Entry *slot(uint64_t key) {
            uint64_t hash = key;
            hash ^= hash >> 33;
            hash *= 0xff51afd7ed558ccdULL;
            hash ^= hash >> 33;
            const auto mask = entries.size() - 1;
            auto index = size_t(hash) & mask;
            auto *data = entries.data();
            while (data[index].key != 0 && data[index].key != key) index = (index + 1) & mask;
            return data + index;
        }

      public:
        void reserve(size_t expected) {
            if (expected <= entries.size() - entries.size() / 4) return;
            size_t capacity = 16;
            while (capacity - capacity / 4 < expected) capacity *= 2;
            if (capacity <= entries.size()) return;
            auto previous = std::move(entries);
            entries = std::vector<Entry>(capacity);
            for (const auto &entry : previous) {
                if (entry.key != 0) *slot(entry.key) = entry;
            }
        }

        Value *find(uint64_t key) {
            if (entries.empty()) return nullptr;
            auto *entry = slot(key);
            return entry->key != 0 ? &entry->value : nullptr;
        }

        bool contains(uint64_t key) { return find(key) != nullptr; }

        std::pair<Value *, bool> emplace(uint64_t key, Value value) {
            // Zero denotes the self-edge (0, 0), which is never subdivided.
            assert(key != 0);
            if (entries.empty()) reserve(1);
            auto *entry = slot(key);
            if (entry->key != 0) return {&entry->value, false};
            if (count + 1 > entries.size() - entries.size() / 4) {
                reserve(count + 1);
                entry = slot(key);
            }
            entry->key = key;
            entry->value = value;
            ++count;
            return {&entry->value, true};
        }
    };

    using Midpoints = EdgeTable<uint32_t>;

    static uint64_t edgeKey(uint32_t a, uint32_t b) {
        if (a > b) std::swap(a, b);
        return (uint64_t(a) << 32) | b;
    }

    template <typename Attribute>
    static bool sameStation(const Attribute &a, const Attribute &b) {
        if (a.position[0] != b.position[0] || a.position[1] != b.position[1]) return false;
        if constexpr (std::extent_v<decltype(Attribute::position)> == 3) return a.position[2] == b.position[2];
        return true;
    }

    template <typename Attribute>
    static uint32_t sharedMidpoint(Mesh<Attribute> &mesh, const Vec3D &origin,
                                   Midpoints &midpoints, uint32_t a, uint32_t b) {
        const auto key = edgeKey(a, b);
        const uint32_t index = static_cast<uint32_t>(mesh.vertices.size());
        const auto [cached, inserted] = midpoints.emplace(key, index);
        if (!inserted) return *cached;
        const auto va = mesh.vertices[a], vb = mesh.vertices[b];
        Attribute vertex{};
        for (size_t axis = 0; axis < std::size(vertex.position); ++axis) {
            vertex.position[axis] = (va.position[axis] + vb.position[axis]) * 0.5f;
            vertex.packedExtrude[axis] = packExtrudePair(
                (unpackExtrude(va.packedExtrude[axis], false) + unpackExtrude(vb.packedExtrude[axis], false)) * 0.5,
                (unpackExtrude(va.packedExtrude[axis], true) + unpackExtrude(vb.packedExtrude[axis], true)) * 0.5);
        }
        if constexpr (std::extent_v<decltype(Attribute::position)> == 3) {
            // Preserve width stations bit for bit, including their altitude.
            if (!sameStation(va, vb)) {
                const Vec3D pa = Vec3D(va.position[0], va.position[1], va.position[2]) + origin;
                const Vec3D pb = Vec3D(vb.position[0], vb.position[1], vb.position[2]) + origin;
                const Vec3D p = Vec3DHelper::normalize(pa + pb) * ((Vec3DHelper::length(pa) + Vec3DHelper::length(pb)) * 0.5) - origin;
                vertex.position[0] = p.x; vertex.position[1] = p.y; vertex.position[2] = p.z;
            }
        }
        vertex.styling = (va.styling + vb.styling) * 0.5f;
        if constexpr (std::is_same_v<Attribute, PackedLineVertex> || std::is_same_v<Attribute, PackedLineVertex3d>) {
            vertex.lengthPrefix = (va.lengthPrefix + vb.lengthPrefix) * 0.5f;
            vertex.lengthCorrection = (va.lengthCorrection + vb.lengthCorrection) * 0.5f;
        }
        mesh.vertices.push_back(vertex);
        return index;
    }

    template <typename Attribute>
    static void subdivideStrips(Mesh<Attribute> &mesh, const Vec3D &origin, int factor,
                                Midpoints &midpoints,
                                uint32_t &divisions) {
        constexpr auto missing = std::numeric_limits<size_t>::max();
        const size_t triangleCount = mesh.indices.size() / 3;
        EdgeTable<std::pair<size_t, size_t>> adjacent;
        adjacent.reserve(triangleCount + triangleCount / 2);
        for (size_t i = 0; i < triangleCount; ++i) {
            for (int edge = 0; edge < 3; ++edge) {
                const auto a = mesh.indices[3 * i + edge], b = mesh.indices[3 * i + (edge + 1) % 3];
                if (sameStation(mesh.vertices[a], mesh.vertices[b])) continue;
                const auto [it, inserted] = adjacent.emplace(edgeKey(a, b), std::pair{i, missing});
                if (!inserted) {
                    if (it->second == missing) it->second = i;
                    else it->first = missing; // leave non-manifold edges unpaired
                }
            }
        }
        struct Strip { size_t triangle; uint32_t a, b, c, d; };
        std::vector<Strip> strips;
        strips.reserve(triangleCount / 2);
        std::vector<bool> paired(triangleCount, false);
        divisions = 1;
        const float step = 2.0f / (1 << factor);
        const auto requireDivisions = [&](uint32_t x, uint32_t y) {
            const auto &a = mesh.vertices[x], &b = mesh.vertices[y];
            double squared = 0;
            for (size_t axis = 0; axis < std::size(a.packedExtrude); ++axis) {
                const double d = unpackExtrude(a.packedExtrude[axis], false) - unpackExtrude(b.packedExtrude[axis], false);
                squared += d * d;
            }
            while (divisions < (1u << (factor + 1)) &&
                   (std::abs(a.styling - b.styling) / divisions > step + 1e-5f ||
                    std::sqrt(squared) / divisions > step + 1e-4f)) divisions *= 2;
        };
        for (size_t i = 0; i < triangleCount; ++i) {
            if (paired[i]) continue;
            for (int edge = 0; edge < 3 && !paired[i]; ++edge) {
                const auto a = mesh.indices[3 * i + edge], b = mesh.indices[3 * i + (edge + 1) % 3];
                const auto c = mesh.indices[3 * i + (edge + 2) % 3];
                if (!sameStation(mesh.vertices[a], mesh.vertices[b]) || sameStation(mesh.vertices[a], mesh.vertices[c])) continue;
                for (int side = 0; side < 2 && !paired[i]; ++side) {
                    const auto x = side == 0 ? b : c, y = side == 0 ? c : a;
                    const auto it = adjacent.find(edgeKey(x, y));
                    if (!it || it->first == missing || it->second == missing) continue;
                    const auto other = it->first == i ? it->second : it->first;
                    if (other < i || paired[other]) continue;
                    for (int corner = 0; corner < 3; ++corner) {
                        if (mesh.indices[3 * other + corner] != y || mesh.indices[3 * other + (corner + 1) % 3] != x) continue;
                        const auto d = mesh.indices[3 * other + (corner + 2) % 3];
                        if (d == c || !sameStation(mesh.vertices[c], mesh.vertices[d])) continue;
                        const auto last = side == 0 ? c : d, next = side == 0 ? d : c;
                        // A segment joins matching sides of two cross-sections.
                        // Partial fans and style boundaries remain triangle patches.
                        if (mesh.vertices[a].styling != mesh.vertices[last].styling ||
                            mesh.vertices[b].styling != mesh.vertices[next].styling) continue;
                        strips.push_back(Strip{i, a, b, next, last});
                        paired[i] = paired[other] = true;
                        requireDivisions(a, b); requireDivisions(last, next);
                        break;
                    }
                }
            }
        }
        const size_t indexCount = mesh.indices.size() + strips.size() * 6 * (divisions - 1);
        using EdgePath = std::array<uint32_t, (1u << (maxWidthLevels + 1)) + 1>;
        const auto edgePath = [&](EdgePath &path, uint32_t a, uint32_t b) {
            path[0] = a; path[divisions] = b;
            const auto fill = [&](auto &&self, uint32_t begin, uint32_t end) -> void {
                if (end - begin < 2) return;
                const uint32_t middle = (begin + end) / 2;
                path[middle] = sharedMidpoint(mesh, origin, midpoints, path[begin], path[end]);
                self(self, begin, middle); self(self, middle, end);
            };
            fill(fill, 0, divisions);
        };
        decltype(mesh.indices) indices;
        indices.reserve(indexCount);
        size_t nextStrip = 0;
        for (size_t i = 0; i < triangleCount; ++i) {
            if (nextStrip < strips.size() && strips[nextStrip].triangle == i) {
                const auto &strip = strips[nextStrip++];
                EdgePath a, b;
                edgePath(a, strip.a, strip.b);
                edgePath(b, strip.d, strip.c);
                for (uint32_t width = 0; width < divisions; ++width)
                    indices.insert(indices.end(), {a[width], a[width + 1], b[width + 1], a[width], b[width + 1], b[width]});
            } else if (!paired[i]) {
                indices.insert(indices.end(), mesh.indices.begin() + 3 * i, mesh.indices.begin() + 3 * i + 3);
            }
        }
        mesh.indices = std::move(indices);
    }

    template <typename Attribute>
    static void subdivideAtLevel(Mesh<Attribute> &mesh, const Vec3D &origin, int factor, double maxSegmentLength) {
        const int widthLevels = std::clamp(factor, 0, maxWidthLevels);
        Midpoints midpoints;
        midpoints.reserve(mesh.indices.size() / 3);
        uint32_t stripDivisions = 1;
        if (widthLevels > 0) subdivideStrips(mesh, origin, widthLevels, midpoints, stripDivisions);
        const float maxSideStep = 2.0f / (1 << widthLevels);
        // Cap diameters may use separate, coincident endpoint vertices. Give
        // their radial rows the same side spacing as the adjoining strips.
        const float maxStyleStep = std::min(maxSideStep, 2.0f / stripDivisions);
        int levels = widthLevels > 0 ? widthLevels + 1 : 0;
        const bool refineLength = maxSegmentLength > 0 && std::isfinite(maxSegmentLength);
        if (refineLength) {
            double longest = 0;
            for (size_t i = 0; i < mesh.indices.size(); i += 3) {
                for (int edge = 0; edge < 3; ++edge) {
                    const auto &a = mesh.vertices[mesh.indices[i + edge]];
                    const auto &b = mesh.vertices[mesh.indices[i + (edge + 1) % 3]];
                    double squared = 0;
                    for (size_t axis = 0; axis < std::size(a.position); ++axis) {
                        const double delta = double(a.position[axis]) - b.position[axis];
                        squared += delta * delta;
                    }
                    longest = std::max(longest, std::sqrt(squared));
                }
            }
            if (longest > maxSegmentLength)
                levels = std::max(levels, std::min(12, int(std::ceil(std::log2(longest / maxSegmentLength))) + 1));
        }
        const auto split = [&](uint32_t x, uint32_t y) {
            const auto &a = mesh.vertices[x], &b = mesh.vertices[y];
            const bool widthEdge = widthLevels > 0 && sameStation(a, b);
            if (!widthEdge && !refineLength) return false;
            if (widthEdge && midpoints.contains(edgeKey(x, y))) return true;
            if (widthEdge && std::abs(a.styling - b.styling) > maxStyleStep + 1e-5f) return true;
            if (widthEdge) {
                double extrusionSquared = 0;
                for (size_t axis = 0; axis < std::size(a.packedExtrude); ++axis) {
                    const double delta = unpackExtrude(a.packedExtrude[axis], false) - unpackExtrude(b.packedExtrude[axis], false);
                    extrusionSquared += delta * delta;
                }
                // Cap/join rim vertices can share lineSide but span different directions.
                if (extrusionSquared > (maxSideStep + 1e-4) * (maxSideStep + 1e-4)) return true;
            }
            if (!refineLength) return false;
            double squared = 0;
            for (size_t axis = 0; axis < std::size(a.position); ++axis) {
                const double delta = double(a.position[axis]) - b.position[axis];
                squared += delta * delta;
            }
            return maxSegmentLength > 0 && squared > maxSegmentLength * maxSegmentLength;
        };
        for (int level = 0; level < levels; ++level) {
            size_t nextIndices = 0;
            for (size_t i = 0; i < mesh.indices.size(); i += 3) {
                const int count = int(split(mesh.indices[i], mesh.indices[i + 1])) +
                                  int(split(mesh.indices[i + 1], mesh.indices[i + 2])) +
                                  int(split(mesh.indices[i + 2], mesh.indices[i]));
                nextIndices += 3 * (count + 1);
            }
            if (nextIndices == mesh.indices.size()) break;
            const auto midpoint = [&](uint32_t a, uint32_t b) {
                return sharedMidpoint(mesh, origin, midpoints, a, b);
            };
            decltype(mesh.indices) indices;
            indices.reserve(nextIndices);
            for (size_t i = 0; i < mesh.indices.size(); i += 3) {
                auto a = mesh.indices[i], b = mesh.indices[i + 1], c = mesh.indices[i + 2];
                const bool splitAB = split(a, b), splitBC = split(b, c), splitCA = split(c, a);
                const int count = int(splitAB) + int(splitBC) + int(splitCA);
                if (count == 0) {
                    indices.insert(indices.end(), {a, b, c});
                } else if (count == 3) {
                    const auto ab = midpoint(a, b), bc = midpoint(b, c), ca = midpoint(c, a);
                    indices.insert(indices.end(), {a, ab, ca, ab, b, bc, ca, bc, c, ab, bc, ca});
                } else {
                    // Rotate cyclically to put a single split on AB, or two on AB/BC.
                    if ((count == 1 && splitBC) || (count == 2 && !splitAB)) {
                        const auto oldA = a; a = b; b = c; c = oldA;
                    } else if ((count == 1 && splitCA) || (count == 2 && !splitBC)) {
                        const auto oldA = a; a = c; c = b; b = oldA;
                    }
                    const auto ab = midpoint(a, b);
                    if (count == 1) {
                        indices.insert(indices.end(), {a, ab, c, ab, b, c});
                    } else {
                        const auto bc = midpoint(b, c);
                        indices.insert(indices.end(), {a, ab, bc, a, bc, c, ab, b, bc});
                    }
                }
            }
            if (indices.size() == mesh.indices.size()) break;
            mesh.indices = std::move(indices);
        }
    }


    static int16_t encodeExtrude(double value) {
        return static_cast<int16_t>(std::lround(std::clamp(value * 0.5, -1.0, 1.0) * 32767.0));
    }

    static uint32_t packExtrudePair(double extrude, double offset) {
        return uint32_t(static_cast<uint16_t>(encodeExtrude(extrude))) |
               (uint32_t(static_cast<uint16_t>(encodeExtrude(offset))) << 16);
    }

    // Empirical values: simple linear fit for observed number of vertices and triangles,
    // biased to lightly overestimate -- slightly too large reservation is less wasted memory
    // than slightly understimating and then doubling it.
    // JoinType does not appear to make a large enough difference to warrant using different parameters here.
    const static int64_t numVertexPointFactor = 9; // Includes four connector vertices at a reversal.
    const static int64_t numVertexOffset = -3;
    const static int64_t numTrianglePointFactor = 4; // fitted value was ~4.03, integer seems close enough
    const static int64_t numTriangleOffset = -5;
    const static int64_t roundCapVertexCount = 24;

    template <typename Attribute>
    static void reserveEstimatedNumVertices(const std::vector<std::tuple<std::vector<Vec3D>, int>> &lines,
                                            LineJoinType joinType, LineCapType capType, bool is3d,
                                            std::vector<Attribute, ReleasableAllocator<Attribute>> &lineAttributes,
                                            std::vector<uint32_t, ReleasableAllocator<uint32_t>> &lineIndices)
    {
        const int64_t capVertices = capType == LineCapType::ROUND ? roundCapVertexCount : 0;
        const int64_t capTriangles = capType == LineCapType::ROUND ? roundCapVertexCount : 0;

        size_t numVertices = 0;
        size_t numTriangles = 0;
        for(auto &[lineCoords, lineStyleIndex]  : lines) {
            int64_t numPoints = (int64_t)lineCoords.size();
            if(numPoints < 2) {
                continue;
            }
            numVertices += estimateVertexCount(numPoints, capVertices);
            numTriangles += numPoints*numTrianglePointFactor + numTriangleOffset + capTriangles;
        }

        lineAttributes.reserve(numVertices);
        lineIndices.reserve(numTriangles * 3);
    }
};
