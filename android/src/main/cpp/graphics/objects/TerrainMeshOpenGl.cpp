#include "TerrainMeshOpenGl.h"
#include <algorithm>
#include "TerrainMeshBatch.h"
#include <cstring>
#include <vector>

void TerrainMeshOpenGl::setSubdivisionFactor(int32_t factor) {
    const auto value = factor > 5 ? std::make_optional(1 << std::min(factor, 9)) : std::nullopt;
    if (settings != value) { settings = value; dirty = true; }
    if (!settings) mesh.reset();
}
void TerrainMeshOpenGl::setGeometry(const djinni::DataRef &v, const djinni::DataRef &i, const Vec3D &o, bool m) {
    vertices = v; indices = i; origin = o; mercator = m; dirty = true;
}
void TerrainMeshOpenGl::clear() {
    if (vao) glDeleteVertexArrays(1, &vao);
    if (vertexBuffer) glDeleteBuffers(1, &vertexBuffer);
    if (factorBuffer) glDeleteBuffers(1, &factorBuffer);
    if (visibleBuffer) glDeleteBuffers(1, &visibleBuffer);
    visibleData = djinni::DataRef(0);
    for (const auto &b : softwareBuffers) {
        glDeleteVertexArrays(1,&b.vao); glDeleteBuffers(1,&b.vertices); glDeleteBuffers(1,&b.indices);
    }
    softwareBuffers.clear();
    mesh.reset();
    vao = vertexBuffer = factorBuffer = visibleBuffer = 0; dirty = true;
}
bool TerrainMeshOpenGl::draw(const TerrainMeshLocationsOpenGl &locations, int64_t vp, int64_t model, const Vec3D &renderOrigin, bool hardware) {
    // GL deletion belongs to the graphics thread; settings can be changed on another thread.
    if (!settings && (vao || !softwareBuffers.empty())) clear();
    const int enabled = locations.factors;
    if (!settings || !vertices.len() || (hardware && enabled < 0)) { if (enabled >= 0) glUniform1i(enabled, 0); return false; }
    if (hardwareMode != hardware) { clear(); hardwareMode = hardware; }
    if (dirty) {
        mesh = TerrainMeshInterface::create(vertices, indices, origin, mercator, *settings, 32);
        if (!vao) { glGenVertexArrays(1, &vao); glGenBuffers(1, &vertexBuffer); glGenBuffers(1, &factorBuffer); glGenBuffers(1, &visibleBuffer); }
        glBindVertexArray(vao); glBindBuffer(GL_ARRAY_BUFFER, vertexBuffer);
        const auto data = mesh->getVertices();
        glBufferData(GL_ARRAY_BUFFER, data.len(), data.buf(), GL_STATIC_DRAW);
        const GLint attributes[] = {locations.position, locations.frame, locations.uv, locations.skirt};
        const int sizes[] = {3,2,2,1}, offsets[] = {0,4,6,8};
        for (int i = 0; i < 4; ++i) {
            const int location = attributes[i];
            if (location >= 0) { glEnableVertexAttribArray(location); glVertexAttribPointer(location, sizes[i], GL_FLOAT, GL_FALSE, 48, reinterpret_cast<void *>(offsets[i] * sizeof(float))); }
        }
        if (hardware) {
            const auto original = mesh->getFactors();
            const size_t points = indices.len() ? 3 : 4;
            std::vector<float> factors(original.len() / 4 * points);
            for (size_t patch = 0; patch < original.len() / 24; ++patch)
                for (size_t point = 0; point < points; ++point)
                    std::memcpy(factors.data() + (patch * points + point) * 6, original.buf() + patch * 24, 24);
            glBindVertexArray(vao);
            glBindBuffer(GL_ARRAY_BUFFER, factorBuffer);
            glBufferData(GL_ARRAY_BUFFER, factors.size() * 4, factors.data(), GL_STATIC_DRAW);
        }
        visibleData = djinni::DataRef(0);
        // The shared height field is sampled by the draw shader. Keep the mesh geometric,
        // so its tessellation and software batches do not depend on individual DEM tiles.
        if (!hardware) {
            for (const auto &b : softwareBuffers) { glDeleteVertexArrays(1,&b.vao); glDeleteBuffers(1,&b.vertices); glDeleteBuffers(1,&b.indices); }
            softwareBuffers.clear();
            for (const auto &batch : mesh->getSoftwareBatches()) {
                SoftwareBuffer b{};
                b.firstPatch = batch.firstPatch;
                b.patchCount = batch.patchCount;
                b.indexElementSize = batch.indexElementSize;
                b.indicesPerPatch = batch.indices.len() / b.indexElementSize / batch.patchCount;
                glGenVertexArrays(1,&b.vao); glGenBuffers(1,&b.vertices); glGenBuffers(1,&b.indices);
                glBindVertexArray(b.vao); glBindBuffer(GL_ARRAY_BUFFER,b.vertices);
                glBufferData(GL_ARRAY_BUFFER,batch.vertices.len(),batch.vertices.buf(),GL_STATIC_DRAW);
                const int position = locations.position, uv = locations.uv;
                if (position >= 0) { glEnableVertexAttribArray(position); glVertexAttribPointer(position,3,GL_FLOAT,GL_FALSE,32,nullptr); }
                if (uv >= 0) { glEnableVertexAttribArray(uv); glVertexAttribPointer(uv,2,GL_FLOAT,GL_FALSE,32,reinterpret_cast<void *>(16)); }
                glBindBuffer(GL_ELEMENT_ARRAY_BUFFER,b.indices);
                glBufferData(GL_ELEMENT_ARRAY_BUFFER,batch.indices.len(),batch.indices.buf(),GL_STATIC_DRAW);
                softwareBuffers.push_back(b);
            }
        }
        dirty = false;
    }
    mesh->setDisplacementBound(displacementBound);
    const auto visible = mesh->visiblePatches(vp ? djinni::DataRef(reinterpret_cast<void *>(vp),64) : djinni::DataRef(0),
        model ? djinni::DataRef(reinterpret_cast<void *>(model),64) : djinni::DataRef(0), renderOrigin);
    if (!visible.len()) return true;
    if (!hardware) {
        size_t next = 0;
        auto patchAt = [&](size_t offset) { uint32_t patch; std::memcpy(&patch, visible.buf() + offset, 4); return patch; };
        for (const auto &b : softwareBuffers) {
            glBindVertexArray(b.vao);
            while (next < visible.len() && patchAt(next) < b.firstPatch + b.patchCount) {
                const auto first = patchAt(next);
                auto last = first;
                next += 4;
                while (next < visible.len() && patchAt(next) == last + 1 && patchAt(next) < b.firstPatch + b.patchCount) {
                    last++; next += 4;
                }
                const size_t offset = (first - b.firstPatch) * b.indicesPerPatch * b.indexElementSize;
                glDrawElements(GL_TRIANGLES, (last - first + 1) * b.indicesPerPatch,
                               b.indexElementSize == sizeof(uint32_t) ? GL_UNSIGNED_INT : GL_UNSIGNED_SHORT,
                               reinterpret_cast<void *>(offset));
            }
        }
        return true;
    }
    glBindVertexArray(vao);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, visibleBuffer);
    const size_t points = indices.len() ? 3 : 4;
    if (visibleData.len() != visible.len() || (visible.len() && std::memcmp(visibleData.buf(), visible.buf(), visible.len()) != 0)) {
        std::vector<uint32_t> controlPoints;
        controlPoints.reserve(visible.len() / 4 * points);
        for (size_t i = 0; i < visible.len(); i += 4) {
            uint32_t patch; std::memcpy(&patch, visible.buf() + i, 4);
            for (size_t point = 0; point < points; ++point) controlPoints.push_back(patch * points + point);
        }
        glBufferData(GL_ELEMENT_ARRAY_BUFFER, controlPoints.size() * 4, controlPoints.data(), GL_DYNAMIC_DRAW);
        visibleData = visible;
    }
    // GL indexes these per-control-point factors with the same element indices as geometry.
    // Unlike Metal, compacting the patch list needs no separate factor gather.
    glBindBuffer(GL_ARRAY_BUFFER, factorBuffer);
    const int outer = locations.outer, inner = locations.inner;
    if (outer >= 0) { glEnableVertexAttribArray(outer); glVertexAttribPointer(outer,4,GL_FLOAT,GL_FALSE,24,nullptr); }
    if (inner >= 0) { glEnableVertexAttribArray(inner); glVertexAttribPointer(inner,2,GL_FLOAT,GL_FALSE,24,reinterpret_cast<void *>(16)); }
    glUniform1i(enabled, 1);
    glDrawElements(GL_PATCHES, static_cast<GLsizei>(visible.len() / 4 * points), GL_UNSIGNED_INT, nullptr);
    glUniform1i(enabled, 0);
    return true;
}
