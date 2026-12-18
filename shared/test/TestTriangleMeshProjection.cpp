#include "TriangleMeshProjection.h"
#include "Matrix.h"
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

namespace {
MapCamera3d::RenderState cameraState() {
    std::vector<float> view(16, 0.0f);
    Matrix::setIdentityM(view, 0);
    std::vector<float> projection(16, 0.0f);
    Matrix::perspectiveM(projection, 0, 60.0f, 1.5f, 0.000001f, 1.0f);
    std::vector<float> vp(16, 0.0f);
    Matrix::multiplyMM(vp, 0, projection, 0, view, 0);
    return {view, projection, vp, Vec3D(1.0, 0.0, 0.0), Vec3D(0.2, 0.3, 0.4)};
}

std::vector<TriangleMeshProjection::CameraCentricBounds> meshBounds() {
    return {{Vec3D(-1e-6, -1e-6, -8e-6), Vec3D(1e-6, 1e-6, -6e-6), Vec3D(0.0, 0.0, -2e-6)}};
}
} // namespace

TEST_CASE("Triangle mesh projection keeps orbit padding while tightening depth", "[triangle-mesh][projection]") {
    auto camera = cameraState();
    camera.projectionMatrix[8] = 0.15f;
    camera.projectionMatrix[9] = -0.10f;
    Matrix::multiplyMM(camera.viewProjectionMatrix, 0, camera.projectionMatrix, 0, camera.viewMatrix, 0);

    const auto local = TriangleMeshProjection::localVpMatrix(camera, meshBounds(), 5.0f);
    REQUIRE(local.size() == 16);
    CHECK(local[0] == Catch::Approx(camera.projectionMatrix[0]));
    CHECK(local[5] == Catch::Approx(camera.projectionMatrix[5]));
    CHECK(local[8] == Catch::Approx(0.15f));
    CHECK(local[9] == Catch::Approx(-0.10f));
    CHECK(local[14] != Catch::Approx(camera.projectionMatrix[14]));

    const auto clip = Matrix::multiply(local, Vec4D(0.0, 0.0, -9e-6, 1.0));
    const double depth = clip.z / clip.w;
#ifdef __APPLE__
    CHECK(depth >= 0.0);
#else
    CHECK(depth >= -1.0);
#endif
    CHECK(depth <= 1.0);
}

TEST_CASE("Triangle mesh projection keeps calibrated pose intrinsics", "[triangle-mesh][projection]") {
    auto camera = cameraState();
    camera.projectionMatrix[0] *= 1.2f;
    camera.projectionMatrix[8] = 0.25f;
    camera.projectionMatrix[9] = -0.20f;
    Matrix::multiplyMM(camera.viewProjectionMatrix, 0, camera.projectionMatrix, 0, camera.viewMatrix, 0);

    const auto local = TriangleMeshProjection::localVpMatrix(camera, meshBounds(), 5.0f);
    CHECK(local[0] == Catch::Approx(camera.projectionMatrix[0]));
    CHECK(local[8] == Catch::Approx(camera.projectionMatrix[8]));
    CHECK(local[9] == Catch::Approx(camera.projectionMatrix[9]));
    CHECK(local[14] != Catch::Approx(camera.projectionMatrix[14]));
}

TEST_CASE("Triangle mesh projection leaves unsupported custom projections intact", "[triangle-mesh][projection]") {
    auto camera = cameraState();
    camera.projectionMatrix[11] = 0.0f;
    camera.projectionMatrix[15] = 1.0f;
    Matrix::multiplyMM(camera.viewProjectionMatrix, 0, camera.projectionMatrix, 0, camera.viewMatrix, 0);
    CHECK(TriangleMeshProjection::localVpMatrix(camera, meshBounds(), 5.0f) == camera.viewProjectionMatrix);

    camera = cameraState();
    camera.projectionMatrix[2] = 0.1f;
    Matrix::multiplyMM(camera.viewProjectionMatrix, 0, camera.projectionMatrix, 0, camera.viewMatrix, 0);
    CHECK(TriangleMeshProjection::localVpMatrix(camera, meshBounds(), 5.0f) == camera.viewProjectionMatrix);
}

TEST_CASE("Triangle mesh camera axes use the camera origin", "[triangle-mesh][projection]") {
    const auto axes = TriangleMeshProjection::cameraAxes(cameraState());
    REQUIRE(axes);
    CHECK(axes->right.x == Catch::Approx(1.0));
    CHECK(axes->up.y == Catch::Approx(1.0));
    CHECK(axes->forward.z == Catch::Approx(-1.0));
    CHECK(axes->eyeWorld.x == Catch::Approx(1.2));
    CHECK(axes->eyeWorld.y == Catch::Approx(0.3));
    CHECK(axes->eyeWorld.z == Catch::Approx(0.4));
}
