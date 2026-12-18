#pragma once

#include "opengl_wrapper.h"
#include <array>
#include <memory>
#include <optional>
#include <unordered_map>
#include <vector>

class TextureHolderInterface;

struct TerrainMeshLocationsOpenGl {
    GLint factors, position, frame, uv, skirt, outer, inner;
};

// Owned by one GL context and used only on its graphics thread.
class TerrainShaderStateOpenGl {
public:
    static constexpr int maxLevels = 12;
    static constexpr int textureUnit = 4;
    const TerrainMeshLocationsOpenGl &meshLocations(GLuint program);
    void bindField(GLuint program, bool enabled, float offset,
                   const std::vector<std::shared_ptr<TextureHolderInterface>> &textures,
                   const std::vector<std::array<float, 4>> &windows);
    // Texture names and bindings may change between passes or after field replacement.
    void invalidateFieldBindings();
    // Program names and uniform locations may be reused after context recreation.
    void clear();

private:
    struct FieldUniforms {
        GLint windows, levelCount, blendBand, displacement;
        std::array<GLint, maxLevels> levels;
        std::optional<std::array<float, 2>> lastDisplacement;
        int lastLevelCount = -1;
        std::optional<std::array<float, maxLevels * 4>> lastWindows;
    };
    std::unordered_map<GLuint, TerrainMeshLocationsOpenGl> meshes;
    std::unordered_map<GLuint, FieldUniforms> fields;
    bool resolved = false;
    std::array<bool, maxLevels> boundSlots{};
    int levelCount = 0;
    std::array<GLuint, maxLevels> textureIds{};
    std::array<float, maxLevels * 4> packedWindows{};
};
