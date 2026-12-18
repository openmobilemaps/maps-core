#include "TerrainShaderStateOpenGl.h"
#include "TextureHolderInterface.h"
#include <algorithm>
#include <string>

const TerrainMeshLocationsOpenGl &TerrainShaderStateOpenGl::meshLocations(GLuint program) {
    auto [entry, inserted] = meshes.try_emplace(program);
    if (inserted) {
        entry->second = {glGetUniformLocation(program, "uTerrainFactors"),
                         glGetAttribLocation(program, "vPosition"),
                         glGetAttribLocation(program, "vFrameCoord"),
                         glGetAttribLocation(program, "texCoordinate"),
                         glGetAttribLocation(program, "vSkirtOffset"),
                         glGetAttribLocation(program, "terrainOuter"),
                         glGetAttribLocation(program, "terrainInner")};
    }
    return entry->second;
}

void TerrainShaderStateOpenGl::invalidateFieldBindings() {
    resolved = false;
    boundSlots.fill(false);
}

void TerrainShaderStateOpenGl::clear() {
    meshes.clear();
    fields.clear();
    invalidateFieldBindings();
}

void TerrainShaderStateOpenGl::bindField(GLuint program, bool enabled, float offset,
                                        const std::vector<std::shared_ptr<TextureHolderInterface>> &textures,
                                        const std::vector<std::array<float, 4>> &windows) {
    auto [entry, inserted] = fields.try_emplace(program);
    auto &uniforms = entry->second;
    if (inserted) {
        uniforms.windows = glGetUniformLocation(program, "uTerrainFieldWindows");
        uniforms.levelCount = glGetUniformLocation(program, "uTerrainFieldLevelCount");
        uniforms.blendBand = glGetUniformLocation(program, "uTerrainFieldBlendBand");
        uniforms.displacement = glGetUniformLocation(program, "uTerrainDisplacement");
        for (int l = 0; l < maxLevels; ++l) {
            uniforms.levels[l] = glGetUniformLocation(program, ("uTerrainField" + std::to_string(l)).c_str());
            if (uniforms.levelCount >= 0 && uniforms.levels[l] >= 0)
                glUniform1i(uniforms.levels[l], textureUnit + l);
        }
        if (uniforms.levelCount >= 0 && uniforms.blendBand >= 0)
            glUniform1f(uniforms.blendBand, 0.15f);
    }
    if (uniforms.levelCount >= 0 && !resolved) {
        // Lazy uploads bind to the active unit. Keep them away from the reserved field units.
        glActiveTexture(GL_TEXTURE0);
        boundSlots.fill(false);
        textureIds.fill(0);
        levelCount = static_cast<int>(std::min({textures.size(), windows.size(), size_t(maxLevels)}));
        resolved = true;
        for (int l = 0; l < levelCount; ++l) {
            textureIds[l] = static_cast<GLuint>(textures[l]->attachToGraphics());
            if (textureIds[l] == 0) {
                levelCount = 0;
                resolved = false; // Retry if a replacement becomes available later in this pass.
                break;
            }
        }
        packedWindows.fill(0);
        for (int l = 0; l < maxLevels; ++l) {
            if (l < levelCount) std::copy(windows[l].begin(), windows[l].end(), packedWindows.begin() + l * 4);
            else { packedWindows[l * 4 + 2] = 1.0f; packedWindows[l * 4 + 3] = -1.0f; }
        }
    }
    const std::array<float, 2> displacement{
        enabled && (uniforms.levelCount < 0 || levelCount > 0) ? 1.0f : 0.0f, offset};
    if (uniforms.displacement >= 0 && uniforms.lastDisplacement != displacement) {
        glUniform2f(uniforms.displacement, displacement[0], displacement[1]);
        uniforms.lastDisplacement = displacement;
    }
    if (uniforms.levelCount < 0) return;
    if (uniforms.lastLevelCount != levelCount) {
        glUniform1i(uniforms.levelCount, levelCount);
        uniforms.lastLevelCount = levelCount;
    }
    if (uniforms.windows >= 0 && uniforms.lastWindows != packedWindows) {
        glUniform4fv(uniforms.windows, maxLevels, packedWindows.data());
        uniforms.lastWindows = packedWindows;
    }
    // Units 4..15 are reserved for the terrain field. Other SDK draws use units 0..3.
    // Invalidate at every pass boundary rather than assuming GL state survives external work.
    const GLuint fallback = levelCount > 0 ? textureIds[levelCount - 1] : 0;
    for (int l = 0; l < maxLevels; ++l) {
        if (uniforms.levels[l] < 0 || boundSlots[l]) continue;
        glActiveTexture(GL_TEXTURE0 + textureUnit + l);
        glBindTexture(GL_TEXTURE_2D, l < levelCount ? textureIds[l] : fallback);
        boundSlots[l] = true;
    }
    glActiveTexture(GL_TEXTURE0);
}
