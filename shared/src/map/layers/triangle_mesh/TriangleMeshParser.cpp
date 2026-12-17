/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#include "TriangleMeshParser.h"

#include <array>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace {
void remapUpAxis(std::vector<float> &positions, bool zUp) {
    if (!zUp) {
        return;
    }
    for (size_t i = 0; i + 2 < positions.size(); i += 3) {
        const float x = positions[i];
        const float y = positions[i + 1];
        const float z = positions[i + 2];
        positions[i] = x;
        positions[i + 1] = z;
        positions[i + 2] = -y;
    }
}

void remapUpAxisNormals(std::vector<float> &normals, bool zUp) {
    remapUpAxis(normals, zUp);
}

bool startsWith(std::string_view line, std::string_view prefix) {
    return line.size() >= prefix.size() && line.substr(0, prefix.size()) == prefix;
}

struct Corner {
    uint32_t pos = 0;
    float u = 0;
    float v = 0;
    float nx = 0;
    float ny = 0;
    float nz = 0;
    bool hasUv = false;
    bool hasNormal = false;
};

void emitTriangle(std::vector<uint32_t> &indices, std::vector<float> &uvs, std::vector<float> &vertexNormals,
                  std::vector<float> &materialColors, const float materialColor[3], bool &anyUv, bool &anyNormal,
                  const Corner &a, const Corner &b, const Corner &c) {
    const Corner corners[3] = {a, b, c};
    for (const auto &corner : corners) {
        indices.push_back(corner.pos);
        uvs.push_back(corner.u);
        uvs.push_back(corner.v);
        vertexNormals.push_back(corner.nx);
        vertexNormals.push_back(corner.ny);
        vertexNormals.push_back(corner.nz);
        materialColors.push_back(materialColor[0]);
        materialColors.push_back(materialColor[1]);
        materialColors.push_back(materialColor[2]);
        anyUv = anyUv || corner.hasUv;
        anyNormal = anyNormal || corner.hasNormal;
    }
}

void positionAt(const std::vector<float> &positions, uint32_t index, float out[3]) {
    out[0] = positions[index * 3];
    out[1] = positions[index * 3 + 1];
    out[2] = positions[index * 3 + 2];
}

void sub3(const float a[3], const float b[3], float out[3]) {
    out[0] = a[0] - b[0];
    out[1] = a[1] - b[1];
    out[2] = a[2] - b[2];
}

void cross3(const float a[3], const float b[3], float out[3]) {
    out[0] = a[1] * b[2] - a[2] * b[1];
    out[1] = a[2] * b[0] - a[0] * b[2];
    out[2] = a[0] * b[1] - a[1] * b[0];
}

float dot3(const float a[3], const float b[3]) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }

float length3(const float a[3]) { return std::sqrt(dot3(a, a)); }

float triangleNormalAgreement(const float a[3], const float b[3], const float c[3], const float d[3]) {
    float e1[3], e2[3], e3[3], n0[3], n1[3];
    sub3(b, a, e1);
    sub3(c, a, e2);
    sub3(d, a, e3);
    cross3(e1, e2, n0);
    cross3(e2, e3, n1);
    const float l0 = length3(n0);
    const float l1 = length3(n1);
    if (l0 < 1e-20f || l1 < 1e-20f) {
        return -1.0f;
    }
    return dot3(n0, n1) / (l0 * l1);
}

float dist2(const float a[3], const float b[3]) {
    float d[3];
    sub3(a, b, d);
    return dot3(d, d);
}

// Split a quad on the diagonal that keeps the two triangles closer to coplanar.
// Fall back to the shorter diagonal if both splits are similarly planar.
bool splitQuadAlong02(const std::vector<float> &positions, const Corner &c0, const Corner &c1, const Corner &c2,
                      const Corner &c3) {
    float p0[3], p1[3], p2[3], p3[3];
    positionAt(positions, c0.pos, p0);
    positionAt(positions, c1.pos, p1);
    positionAt(positions, c2.pos, p2);
    positionAt(positions, c3.pos, p3);
    const float agree02 = triangleNormalAgreement(p0, p1, p2, p3);
    const float agree13 = triangleNormalAgreement(p1, p2, p3, p0);
    if (std::abs(agree02 - agree13) > 0.02f) {
        return agree02 >= agree13;
    }
    return dist2(p0, p2) <= dist2(p1, p3);
}
} // namespace

std::optional<TriangleMeshData> ObjMeshParser::parse(const uint8_t *data, size_t length, bool zUp) {
    if (!data || length == 0) {
        return std::nullopt;
    }

    std::string text(reinterpret_cast<const char *>(data), length);
    std::istringstream stream(text);
    std::string line;
    std::vector<float> sourcePositions;
    std::vector<float> sourceUvs;
    std::vector<float> sourceNormals;
    std::vector<uint32_t> indices;
    std::vector<float> uvs;
    std::vector<float> vertexNormals;
    std::vector<float> materialColors;
    std::unordered_map<std::string, std::array<float, 3>> materials;
    std::string currentMaterial;
    bool anyUv = false;
    bool anyNormal = false;

    const auto parseIndex = [](const std::string &token, int32_t count) -> int {
        if (token.empty() || count <= 0) {
            return -1;
        }
        char *end = nullptr;
        const long parsed = std::strtol(token.c_str(), &end, 10);
        if (end == token.c_str()) {
            return -1;
        }
        return parsed < 0 ? count + static_cast<int>(parsed) : static_cast<int>(parsed) - 1;
    };

    while (std::getline(stream, line)) {
        if (line.empty() || line[0] == '#') {
            continue;
        }
        if (startsWith(line, "newmtl ")) {
            currentMaterial = line.substr(7);
        } else if (startsWith(line, "Kd ") && !currentMaterial.empty()) {
            std::istringstream parts(line);
            std::string tag;
            std::array<float, 3> color{1.f, 1.f, 1.f};
            parts >> tag >> color[0] >> color[1] >> color[2];
            materials[currentMaterial] = color;
        } else if (startsWith(line, "usemtl ")) {
            currentMaterial = line.substr(7);
        } else if (startsWith(line, "v ")) {
            std::istringstream parts(line);
            std::string tag;
            float x = 0, y = 0, z = 0;
            parts >> tag >> x >> y >> z;
            sourcePositions.push_back(x);
            sourcePositions.push_back(y);
            sourcePositions.push_back(z);
        } else if (startsWith(line, "vt ")) {
            std::istringstream parts(line);
            std::string tag;
            float u = 0, v = 0;
            parts >> tag >> u >> v;
            sourceUvs.push_back(u);
            sourceUvs.push_back(1.0f - v);
        } else if (startsWith(line, "vn ")) {
            std::istringstream parts(line);
            std::string tag;
            float x = 0, y = 0, z = 0;
            parts >> tag >> x >> y >> z;
            sourceNormals.push_back(x);
            sourceNormals.push_back(y);
            sourceNormals.push_back(z);
        } else if (startsWith(line, "f ")) {
            const auto material = materials.find(currentMaterial);
            const float materialColor[3] = {
                material == materials.end() ? 1.f : material->second[0],
                material == materials.end() ? 1.f : material->second[1],
                material == materials.end() ? 1.f : material->second[2],
            };
            std::istringstream parts(line);
            std::string tag;
            parts >> tag;
            std::vector<Corner> face;
            std::string token;
            const int32_t positionCount = static_cast<int32_t>(sourcePositions.size() / 3);
            const int32_t uvCount = static_cast<int32_t>(sourceUvs.size() / 2);
            const int32_t normalCount = static_cast<int32_t>(sourceNormals.size() / 3);
            while (parts >> token) {
                const auto firstSlash = token.find('/');
                const std::string vertexToken = firstSlash == std::string::npos ? token : token.substr(0, firstSlash);
                const int resolved = parseIndex(vertexToken, positionCount);
                if (resolved < 0 || resolved >= positionCount) {
                    continue;
                }
                Corner corner;
                corner.pos = static_cast<uint32_t>(resolved);
                if (firstSlash != std::string::npos) {
                    const auto secondSlash = token.find('/', firstSlash + 1);
                    const std::string uvToken = secondSlash == std::string::npos ? token.substr(firstSlash + 1)
                                                                                : token.substr(firstSlash + 1, secondSlash - firstSlash - 1);
                    const int uvResolved = parseIndex(uvToken, uvCount);
                    if (uvResolved >= 0 && uvResolved < uvCount) {
                        corner.u = sourceUvs[static_cast<size_t>(uvResolved) * 2];
                        corner.v = sourceUvs[static_cast<size_t>(uvResolved) * 2 + 1];
                        corner.hasUv = true;
                    }
                    if (secondSlash != std::string::npos) {
                        const int normalResolved = parseIndex(token.substr(secondSlash + 1), normalCount);
                        if (normalResolved >= 0 && normalResolved < normalCount) {
                            corner.nx = sourceNormals[static_cast<size_t>(normalResolved) * 3];
                            corner.ny = sourceNormals[static_cast<size_t>(normalResolved) * 3 + 1];
                            corner.nz = sourceNormals[static_cast<size_t>(normalResolved) * 3 + 2];
                            corner.hasNormal = true;
                        }
                    }
                }
                face.push_back(corner);
            }
            if (face.size() == 3) {
                emitTriangle(indices, uvs, vertexNormals, materialColors, materialColor, anyUv, anyNormal, face[0], face[1], face[2]);
            } else if (face.size() == 4) {
                if (splitQuadAlong02(sourcePositions, face[0], face[1], face[2], face[3])) {
                    emitTriangle(indices, uvs, vertexNormals, materialColors, materialColor, anyUv, anyNormal, face[0], face[1], face[2]);
                    emitTriangle(indices, uvs, vertexNormals, materialColors, materialColor, anyUv, anyNormal, face[0], face[2], face[3]);
                } else {
                    emitTriangle(indices, uvs, vertexNormals, materialColors, materialColor, anyUv, anyNormal, face[0], face[1], face[3]);
                    emitTriangle(indices, uvs, vertexNormals, materialColors, materialColor, anyUv, anyNormal, face[1], face[2], face[3]);
                }
            } else if (face.size() > 4) {
                for (size_t i = 1; i + 1 < face.size(); ++i) {
                    emitTriangle(indices, uvs, vertexNormals, materialColors, materialColor, anyUv, anyNormal, face[0], face[i], face[i + 1]);
                }
            }
        }
    }

    if (sourcePositions.empty() || indices.empty()) {
        return std::nullopt;
    }

    remapUpAxis(sourcePositions, zUp);
    TriangleMeshData mesh;
    mesh.positions = std::move(sourcePositions);
    mesh.indices = std::move(indices);
    mesh.materialColors = std::move(materialColors);
    if (anyUv) {
        mesh.uvs = std::move(uvs);
    }
    if (anyNormal) {
        remapUpAxisNormals(vertexNormals, zUp);
        mesh.vertexNormals = std::move(vertexNormals);
    }
    return mesh;
}

TriangleMeshData ObjMeshParser::grounded(const TriangleMeshData &mesh) {
    if (mesh.positions.size() < 3) {
        return mesh;
    }
    float minY = std::numeric_limits<float>::max();
    float sumX = 0;
    float sumZ = 0;
    const size_t count = mesh.positions.size() / 3;
    for (size_t i = 0; i < count; ++i) {
        minY = std::min(minY, mesh.positions[i * 3 + 1]);
        sumX += mesh.positions[i * 3];
        sumZ += mesh.positions[i * 3 + 2];
    }
    const float originX = sumX / static_cast<float>(count);
    const float originZ = sumZ / static_cast<float>(count);
    TriangleMeshData out;
    out.positions.resize(mesh.positions.size());
    out.indices = mesh.indices;
    out.uvs = mesh.uvs;
    out.vertexNormals = mesh.vertexNormals;
    out.materialColors = mesh.materialColors;
    out.triangleNormals = mesh.triangleNormals;
    for (size_t i = 0; i < count; ++i) {
        out.positions[i * 3] = mesh.positions[i * 3] - originX;
        out.positions[i * 3 + 1] = mesh.positions[i * 3 + 1] - minY;
        out.positions[i * 3 + 2] = mesh.positions[i * 3 + 2] - originZ;
    }
    return out;
}

namespace {
bool isBinaryStl(const uint8_t *data, size_t length) {
    if (length < 84) {
        return false;
    }
    uint32_t triangleCount = 0;
    std::memcpy(&triangleCount, data + 80, sizeof(uint32_t));
    return length == 84 + static_cast<size_t>(triangleCount) * 50;
}

std::optional<TriangleMeshData> parseBinaryStl(const uint8_t *data, size_t length) {
    uint32_t triangleCount = 0;
    std::memcpy(&triangleCount, data + 80, sizeof(uint32_t));
    TriangleMeshData mesh;
    mesh.positions.reserve(static_cast<size_t>(triangleCount) * 9);
    mesh.indices.reserve(static_cast<size_t>(triangleCount) * 3);
    size_t offset = 84;
    for (uint32_t t = 0; t < triangleCount; ++t) {
        if (offset + 50 > length) {
            return std::nullopt;
        }
        float normal[3];
        std::memcpy(normal, data + offset, sizeof(normal));
        offset += 12;
        for (int v = 0; v < 3; ++v) {
            float xyz[3];
            std::memcpy(xyz, data + offset, sizeof(xyz));
            mesh.indices.push_back(static_cast<uint32_t>(mesh.positions.size() / 3));
            mesh.positions.push_back(xyz[0]);
            mesh.positions.push_back(xyz[1]);
            mesh.positions.push_back(xyz[2]);
            offset += 12;
        }
        mesh.triangleNormals.push_back(normal[0]);
        mesh.triangleNormals.push_back(normal[1]);
        mesh.triangleNormals.push_back(normal[2]);
        offset += 2;
    }
    return mesh;
}

std::optional<TriangleMeshData> parseAsciiStl(const uint8_t *data, size_t length) {
    std::string text(reinterpret_cast<const char *>(data), length);
    std::istringstream stream(text);
    std::string line;
    TriangleMeshData mesh;
    float facetNormal[3] = {0, 0, 0};
    bool hasFacetNormal = false;
    while (std::getline(stream, line)) {
        const auto first = line.find_first_not_of(" \t");
        if (first == std::string::npos) {
            continue;
        }
        std::string_view trimmed(line.c_str() + first, line.size() - first);
        if (startsWith(trimmed, "facet normal ") || startsWith(trimmed, "FACET NORMAL ")) {
            std::string facetLine(trimmed);
            std::istringstream parts(facetLine);
            std::string tag, normalTag;
            parts >> tag >> normalTag >> facetNormal[0] >> facetNormal[1] >> facetNormal[2];
            hasFacetNormal = true;
            continue;
        }
        if (startsWith(trimmed, "endfacet") || startsWith(trimmed, "ENDFACET")) {
            hasFacetNormal = false;
            continue;
        }
        if (!startsWith(trimmed, "vertex ") && !startsWith(trimmed, "VERTEX ")) {
            continue;
        }
        std::string vertexLine(trimmed);
        std::istringstream parts(vertexLine);
        std::string tag;
        float x = 0, y = 0, z = 0;
        parts >> tag >> x >> y >> z;
        mesh.indices.push_back(static_cast<uint32_t>(mesh.positions.size() / 3));
        mesh.positions.push_back(x);
        mesh.positions.push_back(y);
        mesh.positions.push_back(z);
        if (mesh.indices.size() % 3 == 0 && hasFacetNormal) {
            mesh.triangleNormals.push_back(facetNormal[0]);
            mesh.triangleNormals.push_back(facetNormal[1]);
            mesh.triangleNormals.push_back(facetNormal[2]);
        }
    }
    if (mesh.positions.size() < 9 || mesh.positions.size() % 9 != 0) {
        return std::nullopt;
    }
    return mesh;
}
} // namespace

std::optional<TriangleMeshData> StlMeshParser::parse(const uint8_t *data, size_t length, bool zUp) {
    if (!data || length == 0) {
        return std::nullopt;
    }
    auto mesh = isBinaryStl(data, length) ? parseBinaryStl(data, length) : parseAsciiStl(data, length);
    if (!mesh) {
        return std::nullopt;
    }
    remapUpAxis(mesh->positions, zUp);
    if (!mesh->triangleNormals.empty()) {
        remapUpAxisNormals(mesh->triangleNormals, zUp);
    }
    return mesh;
}
