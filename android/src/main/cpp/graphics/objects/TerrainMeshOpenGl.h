#pragma once
#include "TerrainMeshInterface.h"
#include "opengl_wrapper.h"
#include "TerrainShaderStateOpenGl.h"

// Backend-owned uploads; subdivision and culling live in MapCore shared.
class TerrainMeshOpenGl {
public:
    void setSubdivisionFactor(int32_t factor);
    void setGeometry(const djinni::DataRef &vertices, const djinni::DataRef &indices, const Vec3D &origin, bool mercator);
    bool draw(const TerrainMeshLocationsOpenGl &locations, int64_t vp, int64_t model, const Vec3D &renderOrigin, bool hardware = true);
    void clear();
    void setDisplacementBound(float maximum) { displacementBound = maximum; }
    bool enabled() const { return settings.has_value(); }
private:
    std::optional<int32_t> settings;
    std::shared_ptr<TerrainMeshInterface> mesh;
    djinni::DataRef vertices{0}, indices{0}, visibleData{0};
    Vec3D origin{0,0,0};
    bool mercator = false, dirty = true;
    struct SoftwareBuffer { GLuint vao, vertices, indices; int firstPatch, patchCount, indexElementSize; GLsizei indicesPerPatch; };
    std::vector<SoftwareBuffer> softwareBuffers;
    bool hardwareMode = true;
    float displacementBound = -1.0f;
    GLuint vao = 0, vertexBuffer = 0, factorBuffer = 0, visibleBuffer = 0;
};
