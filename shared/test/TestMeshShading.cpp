#include "MeshShadingParameters.h"
#include "TriangleMeshDescription.h"
#include "TriangleMeshFormat.h"
#include "TriangleMeshLayer.h"
#include "TriangleMeshTextureKind.h"
#include "TriangleMeshUpAxis.h"
#include <catch2/catch_test_macros.hpp>
#include <limits>

TEST_CASE("Mesh shading overrides are independent and survive queued mesh updates", "[triangle-mesh][shading]") {
    TriangleMeshLayer layer(nullptr);
    auto matte = MeshShadingParameters::DEFAULT_PARAMETERS;
    matte.specularStrength = 0.0;
    auto glossy = matte;
    glossy.specularStrength = 0.3;
    glossy.shininess = 128.0;

    layer.setShadingParameters("start", matte);
    layer.setShadingParameters("finish", glossy);
    CHECK(layer.getShadingParameters("start") == matte);
    CHECK(layer.getShadingParameters("finish") == glossy);
    CHECK(layer.getShadingParameters("unknown") == MeshShadingParameters::DEFAULT_PARAMETERS);

    TriangleMeshDescription description("start", "", TriangleMeshFormat::OBJ, Coord(4326, 8, 46, 1000), 24,
                                         TriangleMeshUpAxis::Z_UP, Color(1, 1, 1, 1));
    layer.addFromData(description, djinni::DataRef(std::string("v 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 3\n")));
    description.position.z = 1500;
    layer.add(description);
    CHECK(layer.getShadingParameters("start") == matte);

    // Replacing one material must not affect another identifier or require geometry.
    layer.setShadingParameters("start", glossy);
    CHECK(layer.getShadingParameters("start") == glossy);
    CHECK(layer.getShadingParameters("finish") == glossy);
    layer.remove("start");
    CHECK(layer.getShadingParameters("start") == MeshShadingParameters::DEFAULT_PARAMETERS);
    CHECK(layer.getShadingParameters("finish") == glossy);
    layer.clear();
    CHECK(layer.getShadingParameters("finish") == MeshShadingParameters::DEFAULT_PARAMETERS);
}

TEST_CASE("Invalid mesh shading preserves the previous override", "[triangle-mesh][shading]") {
    TriangleMeshLayer layer(nullptr);
    auto material = MeshShadingParameters::DEFAULT_PARAMETERS;
    material.specularStrength = 0.25;
    layer.setShadingParameters("mesh", material);
    for (const auto field : {&MeshShadingParameters::ambientStrength, &MeshShadingParameters::specularStrength}) {
        for (const auto value : {-0.01, 1.01, std::numeric_limits<double>::quiet_NaN(),
                                 std::numeric_limits<double>::infinity()}) {
            auto invalid = material;
            invalid.*field = value;
            layer.setShadingParameters("mesh", invalid);
            CHECK(layer.getShadingParameters("mesh") == material);
        }
    }
    for (const auto value : {0.0, 1025.0, std::numeric_limits<double>::quiet_NaN(),
                             std::numeric_limits<double>::infinity()}) {
        auto invalid = material;
        invalid.shininess = value;
        layer.setShadingParameters("mesh", invalid);
        CHECK(layer.getShadingParameters("mesh") == material);
    }
}

TEST_CASE("Mesh shading accepts documented parameter boundaries", "[triangle-mesh][shading]") {
    TriangleMeshLayer layer(nullptr);
    for (const auto strength : {0.0, 1.0}) {
        for (const auto shininess : {1.0, 1024.0}) {
            const MeshShadingParameters material(strength, strength, shininess);
            layer.setShadingParameters("mesh", material);
            CHECK(layer.getShadingParameters("mesh") == material);
        }
    }
}

TEST_CASE("Mesh texture slots match the base-color and normal shader bindings", "[triangle-mesh][shading]") {
    CHECK(static_cast<int>(TriangleMeshTextureKind::BASE_COLOR) == 0);
    CHECK(static_cast<int>(TriangleMeshTextureKind::NORMAL) == 1);
}
