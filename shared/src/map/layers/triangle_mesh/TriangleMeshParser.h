/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

struct TriangleMeshData {
    std::vector<float> positions; // xyz triplets
    std::vector<uint32_t> indices;
    // Optional per-triangle-corner UVs (u,v), two floats per index. Empty if the file has no vt.
    std::vector<float> uvs;
    // Optional per-triangle-corner vertex normals (xyz), three floats per index. Empty if the file has no vn.
    std::vector<float> vertexNormals;
    // Diffuse material color (rgb), three floats per triangle corner. OBJ material definitions
    // may be prepended to the OBJ data so `usemtl` can resolve them without filesystem access.
    std::vector<float> materialColors;
    // Optional per-triangle normals (xyz), one entry per triangle (= indices.size() / 3).
    // Empty means face normals are derived from triangle geometry when planting.
    std::vector<float> triangleNormals;
};

class ObjMeshParser {
  public:
    static std::optional<TriangleMeshData> parse(const uint8_t *data, size_t length, bool zUp);
    static TriangleMeshData grounded(const TriangleMeshData &mesh);
};

class StlMeshParser {
  public:
    static std::optional<TriangleMeshData> parse(const uint8_t *data, size_t length, bool zUp);
};
