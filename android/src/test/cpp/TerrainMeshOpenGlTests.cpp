// Exercises the production mesh upload/draw path with recorded GL calls; no GPU is required.
#include "TerrainMeshOpenGl.h"
#include "TextureHolderInterface.h"
#include <array>
#include <cassert>
#include <cmath>
#include <cstring>
#include <iostream>
#include <limits>
#include <unordered_map>

namespace {
GLuint nextName = 1, arrayBuffer = 0, elementBuffer = 0, factorBuffer = 0;
std::unordered_map<GLuint, std::vector<uint8_t>> buffers;
std::vector<uint32_t> drawnIndices;
size_t drawnElements = 0, elementUploads = 0;
size_t uniformQueries = 0, attributeQueries = 0, uniformWrites = 0, textureBinds = 0;
GLenum activeTexture = GL_TEXTURE0;
std::unordered_map<GLenum, GLuint> texturesByUnit;
std::unordered_map<GLint, std::vector<float>> uniformValues;
}

extern "C" {
void glGenBuffers(GLsizei n, GLuint *names) { while (n--) *names++ = nextName++; }
void glGenVertexArrays(GLsizei n, GLuint *names) { glGenBuffers(n, names); }
void glDeleteBuffers(GLsizei, const GLuint *) {}
void glDeleteVertexArrays(GLsizei, const GLuint *) {}
void glBindVertexArray(GLuint) {}
void glBindBuffer(GLenum target, GLuint name) { (target == GL_ARRAY_BUFFER ? arrayBuffer : elementBuffer) = name; }
void glBufferData(GLenum target, GLsizeiptr size, const void *data, GLenum) {
    auto &bytes = buffers[target == GL_ARRAY_BUFFER ? arrayBuffer : elementBuffer];
    bytes.resize(size);
    if (size) std::memcpy(bytes.data(), data, size);
    if (target == GL_ELEMENT_ARRAY_BUFFER) ++elementUploads;
}
GLint glGetUniformLocation(GLuint program, const GLchar *name) {
    ++uniformQueries;
    if (std::strcmp(name, "uTerrainFactors") == 0) return 1;
    if (program == 100 && std::strncmp(name, "uTerrainField", 13) == 0) return -1;
    if (std::strcmp(name, "uTerrainFieldWindows") == 0) return 2;
    if (std::strcmp(name, "uTerrainFieldLevelCount") == 0) return 3;
    if (std::strcmp(name, "uTerrainFieldBlendBand") == 0) return 4;
    if (std::strcmp(name, "uTerrainDisplacement") == 0) return 5;
    const int level = std::stoi(name + std::strlen("uTerrainField"));
    return program == 3 && level > 0 ? -1 : 6 + level;
}
GLint glGetAttribLocation(GLuint, const GLchar *name) { ++attributeQueries; return std::strcmp(name, "terrainOuter") == 0 ? 1 : 0; }
void glEnableVertexAttribArray(GLuint) {}
void glVertexAttribPointer(GLuint index, GLint, GLenum, GLboolean, GLsizei stride, const void *) {
    if (index == 1 && stride == 24) factorBuffer = arrayBuffer;
}
void glUniform1i(GLint location, GLint value) { ++uniformWrites; uniformValues[location] = {float(value)}; }
void glUniform1f(GLint location, GLfloat value) { ++uniformWrites; uniformValues[location] = {value}; }
void glUniform2f(GLint location, GLfloat a, GLfloat b) { ++uniformWrites; uniformValues[location] = {a,b}; }
void glUniform4fv(GLint location, GLsizei count, const GLfloat *values) {
    ++uniformWrites;
    uniformValues[location] = std::vector<float>(values, values + count * 4);
}
void glActiveTexture(GLenum unit) { activeTexture = unit; }
void glBindTexture(GLenum, GLuint texture) { ++textureBinds; texturesByUnit[activeTexture] = texture; }
void glDrawElements(GLenum mode, GLsizei count, GLenum type, const void *offset) {
    drawnElements += count;
    if (mode != GL_PATCHES) return;
    assert(type == GL_UNSIGNED_INT);
    const auto *begin = buffers[elementBuffer].data() + reinterpret_cast<uintptr_t>(offset);
    drawnIndices.resize(count);
    std::memcpy(drawnIndices.data(), begin, count * sizeof(uint32_t));
}
}

namespace {
using Vertex = std::array<float, 12>;
Vertex vertex(float longitude, float colatitude, float u, float v, float skirt = 0) {
    Vertex result{};
    result[0] = std::sin(double(colatitude)) * std::cos(double(longitude));
    result[1] = std::cos(double(colatitude));
    result[2] = -std::sin(double(longitude)) * std::sin(double(colatitude));
    result[4] = longitude; result[5] = colatitude;
    result[6] = u; result[7] = v; result[8] = skirt;
    return result;
}

void check(bool triangles, bool hardware) {
    auto a = vertex(-.1f, 1.45f, 0, 0), b = vertex(.1f, 1.45f, 1, 0);
    auto c = vertex(-.1f, 1.65f, 0, 1), d = vertex(.1f, 1.65f, 1, 1);
    auto skirtA = a, skirtB = b;
    skirtA[8] = skirtB[8] = .0001f;
    std::vector<Vertex> vertices = triangles ? std::vector<Vertex>{a,b,c,d,skirtB,skirtA} : std::vector<Vertex>{a,b,c,d};
    const std::array<uint16_t, 12> indices{0,1,2,1,3,2,0,1,4,0,4,5};
    const djinni::DataRef vertexData(vertices.data(), vertices.size() * sizeof(Vertex));
    const djinni::DataRef indexData(indices.data(), triangles ? sizeof(indices) : 0);
    TerrainMeshOpenGl mesh;
    TerrainShaderStateOpenGl state;
    mesh.setGeometry(vertexData, indexData, Vec3D(0,0,0), false);
    mesh.setSubdivisionFactor(9);
    // A narrow orthographic view through the patch, with terrain outside both side planes.
    const std::array<float, 16> vp{0,0,1,0, 0,1,0,0, 20,0,0,0, 0,0,0,1};
    const std::array<float, 16> identity{1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};
    auto draw = [&] {
        drawnElements = 0;
        assert(mesh.draw(state.meshLocations(1), reinterpret_cast<int64_t>(vp.data()), reinterpret_cast<int64_t>(identity.data()), Vec3D(0,0,0), hardware));
        return drawnElements;
    };
    // Unknown displacement must retain every patch, including on the first draw.
    const auto all = draw();
    assert(all > 0);
    mesh.setDisplacementBound(0);
    const auto culled = draw();
    assert(culled > 0 && culled < all);
    if (hardware) {
        const auto uploads = elementUploads;
        const auto lookups = uniformQueries + attributeQueries;
        assert(draw() == culled);
        assert(uniformQueries + attributeQueries == lookups);
        assert(elementUploads == uploads); // An unchanged visible list reuses the index buffer.
        const auto reference = TerrainMeshInterface::create(vertexData, indexData, Vec3D(0,0,0), false, 512, 32);
        const auto factors = reference->getFactors();
        const auto &uploaded = buffers[factorBuffer];
        const auto points = triangles ? 3 : 4;
        bool sawSurface = false, sawSkirt = false;
        for (auto controlPoint : drawnIndices) {
            const auto patch = controlPoint / points;
            assert((patch + 1) * 24 <= factors.len());
            assert(std::memcmp(uploaded.data() + controlPoint * 24, factors.buf() + patch * 24, 24) == 0);
            float inner;
            std::memcpy(&inner, factors.buf() + patch * 24 + 16, sizeof(inner));
            sawSurface |= inner == 32;
            sawSkirt |= inner == 2;
        }
        assert(sawSurface && (!triangles || sawSkirt));
    }
    mesh.setDisplacementBound(-1);
    assert(draw() == all);
    mesh.setDisplacementBound(std::numeric_limits<float>::quiet_NaN());
    assert(draw() == all);
    mesh.setDisplacementBound(10); // A large displacement expands bounds and keeps all patches.
    assert(draw() == all);
    mesh.clear();
}
}

namespace {
struct FieldTexture : TextureHolderInterface {
    int name, attaches = 0;
    explicit FieldTexture(int name) : name(name) {}
    int32_t getImageWidth() override { return 1; }
    int32_t getImageHeight() override { return 1; }
    int32_t getTextureWidth() override { return 1; }
    int32_t getTextureHeight() override { return 1; }
    int32_t attachToGraphics() override { ++attaches; return name; }
    djinni::DataRef getTextureRgbaBytes() override { return djinni::DataRef(0); }
    djinni::DataRef getRetainedTextureRgbaBytes() override { return djinni::DataRef(0); }
    void clearFromGraphics() override {}
};

void checkFieldCache() {
    TerrainShaderStateOpenGl state;
    auto fine = std::make_shared<FieldTexture>(41), coarse = std::make_shared<FieldTexture>(42);
    const std::vector<std::shared_ptr<TextureHolderInterface>> textures{fine, coarse};
    std::vector<std::array<float, 4>> windows{{0,0,1,1}, {-1,-1,2,2}};
    state.bindField(1, true, .001f, textures, windows);
    assert(uniformValues[3][0] == 2 && uniformValues[5][0] == 1);
    assert(texturesByUnit[GL_TEXTURE4] == 41 && texturesByUnit[GL_TEXTURE5] == 42);
    assert(texturesByUnit[GL_TEXTURE15] == 42 && activeTexture == GL_TEXTURE0);
    const auto queries = uniformQueries, writes = uniformWrites, binds = textureBinds;
    for (int i = 0; i < 100; ++i) state.bindField(1, true, .001f, textures, windows);
    assert(uniformQueries == queries && uniformWrites == writes && textureBinds == binds);
    assert(fine->attaches == 1 && coarse->attaches == 1);

    // Per-object offsets remain independent even when everything else is unchanged.
    state.bindField(1, true, .002f, textures, windows);
    assert(uniformWrites == writes + 1 && uniformValues[5][1] == .002f);
    state.bindField(2, true, .002f, textures, windows);
    assert(textureBinds == binds); // A different program samples the same already-bound textures.
    assert(uniformValues[5][1] == .002f);

    // Reallocation can reuse a holder while changing its GL name; pass boundaries re-resolve it.
    fine->name = 51;
    state.invalidateFieldBindings();
    const auto beforePassWrites = uniformWrites;
    state.bindField(1, true, .002f, textures, windows);
    assert(uniformWrites == beforePassWrites && texturesByUnit[GL_TEXTURE4] == 51);
    assert(fine->attaches == 2 && coarse->attaches == 2);
    windows[0][2] = .5f;
    state.invalidateFieldBindings();
    state.bindField(1, true, .002f, textures, windows);
    assert(uniformValues[2][2] == .5f);

    // A missing field disables displacement; a ready replacement must recover even in the same pass.
    fine->name = 0;
    state.invalidateFieldBindings();
    state.bindField(1, true, .002f, textures, windows);
    assert(uniformValues[3][0] == 0 && uniformValues[5][0] == 0);
    assert(texturesByUnit[GL_TEXTURE4] == 0);
    fine->name = 61;
    state.bindField(1, true, .002f, textures, windows);
    assert(uniformValues[3][0] == 2 && uniformValues[5][0] == 1);
    assert(texturesByUnit[GL_TEXTURE4] == 61);

    // Programs may optimize out most samplers; a later program must still bind the omitted slots.
    state.invalidateFieldBindings();
    texturesByUnit[GL_TEXTURE15] = 999;
    state.bindField(3, true, .002f, textures, windows);
    assert(texturesByUnit[GL_TEXTURE15] == 999);
    state.bindField(1, true, .002f, textures, windows);
    assert(texturesByUnit[GL_TEXTURE15] == 42);

    // Empty fields and programs without the field block preserve their existing behavior.
    state.invalidateFieldBindings();
    state.bindField(1, true, .002f, {}, {});
    assert(uniformValues[3][0] == 0 && uniformValues[5][0] == 0);
    state.bindField(100, true, .003f, {}, {});
    assert(uniformValues[5][0] == 1 && uniformValues[5][1] == .003f);
    const auto missingQueries = uniformQueries;
    state.bindField(100, true, .003f, {}, {});
    assert(uniformQueries == missingQueries);

    // Context recreation invalidates both positive and negative locations, even for reused IDs.
    state.meshLocations(1);
    const auto beforeClearQueries = uniformQueries + attributeQueries;
    state.clear();
    state.meshLocations(1);
    state.bindField(1, true, .001f, textures, windows);
    assert(uniformQueries + attributeQueries > beforeClearQueries);
    assert(texturesByUnit[GL_TEXTURE4] == 61);
}
}

int main() {
    for (bool triangles : {false, true}) for (bool hardware : {false, true}) check(triangles, hardware);
    checkFieldCache();
    std::cout << "4 OpenGL draw-path cases and terrain-state cache regressions passed\n";
}
