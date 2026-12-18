/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#include "TriangleMeshLayer.h"
#include "MeshShadingValidation.h"
#include "TriangleMeshProjection.h"
#include "TriangleMeshTextureKind.h"
#include "CoordinateSystemIdentifiers.h"
#include "DataLoaderResult.h"
#include "GraphicsObjectFactoryInterface.h"
#include "LambdaTask.h"
#include "LoaderStatus.h"
#include "Logger.h"
#include "MapInterface.h"
#include "MapCameraInterface.h"
#include "MapCamera3d.h"
#include "RenderPassConfig.h"
#include "RenderPassStencilOptions.h"
#include "SchedulerInterface.h"
#include "ShaderFactoryInterface.h"
#include "SharedBytes.h"
#include "TaskConfig.h"
#include "GraphicsObjectInterface.h"
#include "CoordinateConversionHelperInterface.h"
#include "DataRef.hpp"
#include "RenderingContextInterface.h"
#include <algorithm>
#include <cmath>
#include <cstring>

namespace {
constexpr double kEarthRadiusMeters = 6378137.0;

Vec3D vecSub(const Vec3D &a, const Vec3D &b) { return Vec3D(a.x - b.x, a.y - b.y, a.z - b.z); }
Vec3D vecAdd(const Vec3D &a, const Vec3D &b) { return Vec3D(a.x + b.x, a.y + b.y, a.z + b.z); }
Vec3D vecScale(const Vec3D &a, double s) { return Vec3D(a.x * s, a.y * s, a.z * s); }
double vecLength(const Vec3D &a) { return std::sqrt(a.x * a.x + a.y * a.y + a.z * a.z); }
Vec3D vecNormalize(const Vec3D &a) {
    const double len = vecLength(a);
    return len > 1e-12 ? vecScale(a, 1.0 / len) : Vec3D(0, 1, 0);
}
Vec3D vecCross(const Vec3D &a, const Vec3D &b) {
    return Vec3D(a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x);
}
double vecDot(const Vec3D &a, const Vec3D &b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec3D rotateAroundAxis(const Vec3D &vector, const Vec3D &axis, double degrees) {
    const Vec3D n = vecNormalize(axis);
    const double radians = degrees * M_PI / 180.0;
    const double c = std::cos(radians);
    const double s = std::sin(radians);
    return vecAdd(vecAdd(vecScale(vector, c), vecScale(vecCross(n, vector), s)),
                  vecScale(n, vecDot(n, vector) * (1.0 - c)));
}

Vec3D unitSphereCartesian(const Coord &wgs) {
    const double phi = (wgs.x - 180.0) * M_PI / 180.0;
    const double th = (wgs.y - 90.0) * M_PI / 180.0;
    const double r = 1.0 + wgs.z / kEarthRadiusMeters;
    return Vec3D(r * std::sin(th) * std::cos(phi), r * std::cos(th), -r * std::sin(th) * std::sin(phi));
}

struct LocalFrame {
    Vec3D east;
    Vec3D north;
    Vec3D up;
};

std::vector<float> identityModelMatrix() {
    return {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
}

std::vector<float> scaleModelMatrix(double scale) {
    const auto value = static_cast<float>(scale);
    return {value, 0, 0, 0, 0, value, 0, 0, 0, 0, value, 0, 0, 0, 0, 1};
}

bool renderVertexBounds(const SharedBytes &vertices, Vec3D &boundsMin, Vec3D &boundsMax) {
    if (!vertices.address || vertices.bytesPerElement != sizeof(float) || vertices.elementCount < 12) {
        return false;
    }
    const auto *bytes = reinterpret_cast<const uint8_t *>(vertices.address);
    bool hasBounds = false;
    for (int32_t offset = 0; offset <= vertices.elementCount - 12; offset += 12) {
        float position[3];
        std::memcpy(position, bytes + static_cast<size_t>(offset) * sizeof(float), sizeof(position));
        if (!std::isfinite(position[0]) || !std::isfinite(position[1]) || !std::isfinite(position[2])) {
            continue;
        }
        const Vec3D point(position[0], position[1], position[2]);
        if (!hasBounds) {
            boundsMin = point;
            boundsMax = point;
            hasBounds = true;
        } else {
            boundsMin.x = std::min(boundsMin.x, point.x);
            boundsMin.y = std::min(boundsMin.y, point.y);
            boundsMin.z = std::min(boundsMin.z, point.z);
            boundsMax.x = std::max(boundsMax.x, point.x);
            boundsMax.y = std::max(boundsMax.y, point.y);
            boundsMax.z = std::max(boundsMax.z, point.z);
        }
    }
    return hasBounds;
}

void scaleRenderBounds(const Vec3D &boundsMin, const Vec3D &boundsMax, double scale, Vec3D &scaledMin,
                       Vec3D &scaledMax) {
    scaledMin = vecScale(boundsMin, scale);
    scaledMax = vecScale(boundsMax, scale);
}

std::vector<float> basisModelMatrix(const Vec3D &xAxis, const Vec3D &yAxis, const Vec3D &zAxis) {
    return {static_cast<float>(xAxis.x), static_cast<float>(xAxis.y), static_cast<float>(xAxis.z), 0,
            static_cast<float>(yAxis.x), static_cast<float>(yAxis.y), static_cast<float>(yAxis.z), 0,
            static_cast<float>(zAxis.x), static_cast<float>(zAxis.y), static_cast<float>(zAxis.z), 0,
            0, 0, 0, 1};
}

void assignModelMatrix(const std::shared_ptr<RenderObject> &renderObject, std::vector<float> matrix) {
    if (renderObject) {
        renderObject->setCustomModelMatrix(std::move(matrix));
    }
}

void boundsFromModelAabb(const Vec3D &modelMin, const Vec3D &modelMax, const LocalFrame &frame, double scale, Vec3D &boundsMin,
                         Vec3D &boundsMax) {
    bool hasBounds = false;
    const double xs[2] = {modelMin.x, modelMax.x};
    const double ys[2] = {modelMin.y, modelMax.y};
    const double zs[2] = {modelMin.z, modelMax.z};
    for (const double x : xs) {
        for (const double y : ys) {
            for (const double z : zs) {
                const Vec3D p = vecAdd(vecAdd(vecScale(frame.east, x * scale), vecScale(frame.up, y * scale)),
                                       vecScale(frame.north, z * scale));
                if (!hasBounds) {
                    boundsMin = p;
                    boundsMax = p;
                    hasBounds = true;
                } else {
                    boundsMin.x = std::min(boundsMin.x, p.x);
                    boundsMin.y = std::min(boundsMin.y, p.y);
                    boundsMin.z = std::min(boundsMin.z, p.z);
                    boundsMax.x = std::max(boundsMax.x, p.x);
                    boundsMax.y = std::max(boundsMax.y, p.y);
                    boundsMax.z = std::max(boundsMax.z, p.z);
                }
            }
        }
    }
}

LocalFrame localFrame(const Vec3D &origin) {
    const Vec3D up = vecNormalize(origin);
    Vec3D east = vecCross(Vec3D(0, 1, 0), up);
    if (vecLength(east) < 1e-8) {
        east = vecCross(Vec3D(1, 0, 0), up);
    }
    east = vecNormalize(east);
    const Vec3D north = vecNormalize(vecCross(up, east));
    return {east, north, up};
}

void transformLocalMesh(const std::vector<float> &localVertices, const LocalFrame &frame, double scale,
                        std::vector<float> &outVertices) {
    if (outVertices.size() != localVertices.size()) {
        outVertices.resize(localVertices.size());
    }
    const size_t count = localVertices.size() / 12;
    for (size_t i = 0; i < count; ++i) {
        const size_t base = i * 12;
        const Vec3D p = vecAdd(vecAdd(vecScale(frame.east, static_cast<double>(localVertices[base]) * scale),
                                      vecScale(frame.up, static_cast<double>(localVertices[base + 1]) * scale)),
                               vecScale(frame.north, static_cast<double>(localVertices[base + 2]) * scale));
        Vec3D n = vecAdd(vecAdd(vecScale(frame.east, static_cast<double>(localVertices[base + 4])),
                                vecScale(frame.up, static_cast<double>(localVertices[base + 5]))),
                         vecScale(frame.north, static_cast<double>(localVertices[base + 6])));
        n = vecLength(n) > 1e-20 ? vecNormalize(n) : frame.up;
        outVertices[base] = static_cast<float>(p.x);
        outVertices[base + 1] = static_cast<float>(p.y);
        outVertices[base + 2] = static_cast<float>(p.z);
        outVertices[base + 3] = localVertices[base + 3];
        outVertices[base + 4] = static_cast<float>(n.x);
        outVertices[base + 5] = static_cast<float>(n.y);
        outVertices[base + 6] = static_cast<float>(n.z);
        outVertices[base + 7] = localVertices[base + 7];
        outVertices[base + 8] = localVertices[base + 8];
        outVertices[base + 9] = localVertices[base + 9];
        outVertices[base + 10] = localVertices[base + 10];
        outVertices[base + 11] = localVertices[base + 11];
    }
}

void plantedBoundsFromLocal(const std::vector<float> &localVertices, const LocalFrame &frame, double scale, Vec3D &boundsMin,
                            Vec3D &boundsMax, bool &hasBounds) {
    hasBounds = false;
    const size_t count = localVertices.size() / 12;
    for (size_t i = 0; i < count; ++i) {
        const size_t base = i * 12;
        const Vec3D p = vecAdd(vecAdd(vecScale(frame.east, static_cast<double>(localVertices[base]) * scale),
                                      vecScale(frame.up, static_cast<double>(localVertices[base + 1]) * scale)),
                               vecScale(frame.north, static_cast<double>(localVertices[base + 2]) * scale));
        if (!hasBounds) {
            boundsMin = p;
            boundsMax = p;
            hasBounds = true;
        } else {
            boundsMin.x = std::min(boundsMin.x, p.x);
            boundsMin.y = std::min(boundsMin.y, p.y);
            boundsMin.z = std::min(boundsMin.z, p.z);
            boundsMax.x = std::max(boundsMax.x, p.x);
            boundsMax.y = std::max(boundsMax.y, p.y);
            boundsMax.z = std::max(boundsMax.z, p.z);
        }
    }
}
} // namespace

std::shared_ptr<TriangleMeshLayer::LocalGpuMesh> TriangleMeshLayer::buildLocalGpuMesh(const TriangleMeshData &mesh) {
    const auto modelPos = [&](uint32_t index) {
        const float *p = &mesh.positions[index * 3];
        return Vec3D(p[0], p[1], p[2]);
    };

    Vec3D modelCentroid(0, 0, 0);
    const size_t modelVertexCount = mesh.positions.size() / 3;
    for (size_t i = 0; i < modelVertexCount; ++i) {
        modelCentroid = vecAdd(modelCentroid, modelPos(static_cast<uint32_t>(i)));
    }
    if (modelVertexCount > 0) {
        modelCentroid = vecScale(modelCentroid, 1.0 / static_cast<double>(modelVertexCount));
    }

    auto local = std::make_shared<TriangleMeshLayer::LocalGpuMesh>();
    const size_t triangleCount = mesh.indices.size() / 3;
    local->vertices.reserve(triangleCount * 36);
    local->indices.reserve(triangleCount * 3);
    const bool hasFileNormals = mesh.triangleNormals.size() >= triangleCount * 3;
    for (size_t t = 0; t + 2 < mesh.indices.size(); t += 3) {
        uint32_t i0 = mesh.indices[t];
        uint32_t i1 = mesh.indices[t + 1];
        uint32_t i2 = mesh.indices[t + 2];
        Vec3D m0 = modelPos(i0);
        Vec3D m1 = modelPos(i1);
        Vec3D m2 = modelPos(i2);

        float uv0x = 0.f, uv0y = 0.f, uv1x = 0.f, uv1y = 0.f, uv2x = 0.f, uv2y = 0.f;
        const bool hasUvs = mesh.uvs.size() >= (t + 3) * 2;
        if (hasUvs) {
            uv0x = mesh.uvs[t * 2];
            uv0y = mesh.uvs[t * 2 + 1];
            uv1x = mesh.uvs[(t + 1) * 2];
            uv1y = mesh.uvs[(t + 1) * 2 + 1];
            uv2x = mesh.uvs[(t + 2) * 2];
            uv2y = mesh.uvs[(t + 2) * 2 + 1];
        }

        float n0x = 0.f, n0y = 0.f, n0z = 0.f, n1x = 0.f, n1y = 0.f, n1z = 0.f, n2x = 0.f, n2y = 0.f, n2z = 0.f;
        const bool hasVertexNormals = mesh.vertexNormals.size() >= (t + 3) * 3;
        if (hasVertexNormals) {
            n0x = mesh.vertexNormals[t * 3];
            n0y = mesh.vertexNormals[t * 3 + 1];
            n0z = mesh.vertexNormals[t * 3 + 2];
            n1x = mesh.vertexNormals[(t + 1) * 3];
            n1y = mesh.vertexNormals[(t + 1) * 3 + 1];
            n1z = mesh.vertexNormals[(t + 1) * 3 + 2];
            n2x = mesh.vertexNormals[(t + 2) * 3];
            n2y = mesh.vertexNormals[(t + 2) * 3 + 1];
            n2z = mesh.vertexNormals[(t + 2) * 3 + 2];
        }

        const Vec3D modelOutward = vecSub(vecScale(vecAdd(vecAdd(m0, m1), m2), 1.0 / 3.0), modelCentroid);
        Vec3D modelN = vecCross(vecSub(m1, m0), vecSub(m2, m0));
        if (!hasVertexNormals && vecLength(modelOutward) > 1e-12 && vecLength(modelN) > 1e-20 &&
            vecDot(modelN, modelOutward) < 0.0) {
            std::swap(i1, i2);
            std::swap(m1, m2);
            std::swap(uv1x, uv2x);
            std::swap(uv1y, uv2y);
            std::swap(n1x, n2x);
            std::swap(n1y, n2y);
            std::swap(n1z, n2z);
            modelN = vecScale(modelN, -1.0);
        }

        const Vec3D p0(m0.x, m0.y, -m0.z);
        Vec3D p1(m1.x, m1.y, -m1.z);
        Vec3D p2(m2.x, m2.y, -m2.z);
        // z → -z is a reflection, so restore CCW winding in local space.
        std::swap(p1, p2);
        std::swap(uv1x, uv2x);
        std::swap(uv1y, uv2y);
        std::swap(n1x, n2x);
        std::swap(n1y, n2y);
        std::swap(n1z, n2z);
        Vec3D n = Vec3D(0.0, 0.0, 0.0);
        Vec3D ns[3] = {n, n, n};
        const size_t triangleIndex = t / 3;
        const auto localNormalFromModel = [](const float *modelNormal) {
            return vecNormalize(Vec3D(modelNormal[0], modelNormal[1], -modelNormal[2]));
        };
        if (hasVertexNormals) {
            const float modelNormals[3][3] = {{n0x, n0y, n0z}, {n1x, n1y, n1z}, {n2x, n2y, n2z}};
            for (int k = 0; k < 3; ++k) {
                const double normalLength =
                    vecLength(Vec3D(modelNormals[k][0], modelNormals[k][1], modelNormals[k][2]));
                ns[k] = normalLength > 1e-20 ? localNormalFromModel(modelNormals[k]) : Vec3D(0, 1, 0);
            }
        } else if (hasFileNormals) {
            const float *modelNormal = &mesh.triangleNormals[triangleIndex * 3];
            const double normalLength = vecLength(Vec3D(modelNormal[0], modelNormal[1], modelNormal[2]));
            if (normalLength > 1e-20) {
                float orientedNormal[3] = {modelNormal[0], modelNormal[1], modelNormal[2]};
                if (vecLength(modelN) > 1e-20 && vecDot(Vec3D(orientedNormal[0], orientedNormal[1], orientedNormal[2]), modelN) < 0.0) {
                    orientedNormal[0] = -orientedNormal[0];
                    orientedNormal[1] = -orientedNormal[1];
                    orientedNormal[2] = -orientedNormal[2];
                }
                n = localNormalFromModel(orientedNormal);
            } else {
                n = vecCross(vecSub(p1, p0), vecSub(p2, p0));
                n = vecLength(n) > 1e-20 ? vecNormalize(n) : Vec3D(0, 1, 0);
            }
            ns[0] = ns[1] = ns[2] = n;
        } else {
            n = vecCross(vecSub(p1, p0), vecSub(p2, p0));
            n = vecLength(n) > 1e-20 ? vecNormalize(n) : Vec3D(0, 1, 0);
            ns[0] = ns[1] = ns[2] = n;
        }
        const Vec3D pts[3] = {p0, p1, p2};
        const float uvs[3][2] = {{uv0x, uv0y}, {uv1x, uv1y}, {uv2x, uv2y}};
        const float defaultColor[3] = {1.f, 1.f, 1.f};
        const bool hasMaterialColors = mesh.materialColors.size() >= (t + 3) * 3;
        const uint32_t base = static_cast<uint32_t>(local->vertices.size() / 12);
        for (int k = 0; k < 3; ++k) {
            const auto &p = pts[k];
            local->vertices.push_back(static_cast<float>(p.x));
            local->vertices.push_back(static_cast<float>(p.y));
            local->vertices.push_back(static_cast<float>(p.z));
            local->vertices.push_back(uvs[k][0]);
            local->vertices.push_back(static_cast<float>(ns[k].x));
            local->vertices.push_back(static_cast<float>(ns[k].y));
            local->vertices.push_back(static_cast<float>(ns[k].z));
            local->vertices.push_back(uvs[k][1]);
            const float *materialColor = hasMaterialColors ? &mesh.materialColors[(t + k) * 3] : defaultColor;
            local->vertices.push_back(materialColor[0]);
            local->vertices.push_back(materialColor[1]);
            local->vertices.push_back(materialColor[2]);
            local->vertices.push_back(1.f);
        }
        local->indices.push_back(base);
        local->indices.push_back(base + 1);
        local->indices.push_back(base + 2);
    }
    return local;
}

TriangleMeshLayer::TriangleMeshLayer(const std::shared_ptr<LoaderInterface> &loader)
    : loader(loader) {}

std::shared_ptr<LayerInterface> TriangleMeshLayer::asLayerInterface() { return shared_from_this(); }

void TriangleMeshLayer::onAdded(const std::shared_ptr<MapInterface> &mapInterface, int32_t) {
    this->mapInterface = mapInterface;
    std::vector<PendingAdd> queued;
    {
        std::lock_guard<std::recursive_mutex> lock(mutex);
        queued.swap(addingQueue);
    }
    for (auto &pending : queued) {
        if (pending.data) {
            addFromData(pending.description, djinni::DataRef(std::move(*pending.data)));
        } else {
            add(pending.description);
        }
    }
}

void TriangleMeshLayer::onRemoved() {
    clear();
    teardownOffscreenGraphics();
    mapInterface = nullptr;
}

void TriangleMeshLayer::update() {
    auto mapInterface = this->mapInterface;
    auto camera = mapInterface ? mapInterface->getCamera() : nullptr;
    if (!camera) {
        return;
    }
    const auto cameraPosition = camera->getLastCameraPosition();
    if (!cameraPosition) {
        return;
    }
    auto camera3d = std::dynamic_pointer_cast<MapCamera3d>(camera);
    const auto renderState = camera3d ? camera3d->getRenderState() : std::nullopt;
    const auto axes = renderState ? TriangleMeshProjection::cameraAxes(*renderState) : std::nullopt;
    const auto now = std::chrono::steady_clock::now();
    double spinDt = 1.0 / 60.0;
    if (lastSpinTime) {
        spinDt = std::chrono::duration<double>(now - *lastSpinTime).count();
        spinDt = std::min(std::max(spinDt, 1.0 / 120.0), 1.0 / 20.0);
    }
    lastSpinTime = now;
    {
        std::lock_guard<std::recursive_mutex> lock(mutex);
        for (auto &[identifier, entry] : entries) {
            (void)identifier;
            if (entry.spinEnabled && std::abs(entry.spinDegreesPerSecond) > 1e-6) {
                entry.spinAngleDegrees = std::fmod(entry.spinAngleDegrees + entry.spinDegreesPerSecond * spinDt, 360.0);
                if (entry.spinAngleDegrees < 0.0) {
                    entry.spinAngleDegrees += 360.0;
                }
            }
            if (entry.cameraFollow && axes) {
                plantFollowWithAxes(entry, axes->right, axes->up, axes->forward, axes->eyeWorld, false, false);
            } else if (entry.spinEnabled) {
                plantGrounded(entry, false, false);
            }
        }
    }
    updateLocalVpMatrix();
    std::lock_guard<std::recursive_mutex> lock(mutex);
    for (auto &[identifier, entry] : entries) {
        if (entry.shader) {
            entry.shader->setCameraPosition(*cameraPosition);
        }
    }
}

void TriangleMeshLayer::updateLocalVpMatrix() {
    auto mapInterface = this->mapInterface;
    if (!mapInterface || !offscreenRenderingEnabled) {
        return;
    }
    auto camera3d = std::dynamic_pointer_cast<MapCamera3d>(mapInterface->getCamera());
    if (!camera3d) {
        return;
    }

    const auto renderState = camera3d->getRenderState();
    if (!renderState) {
        return;
    }
    std::vector<TriangleMeshProjection::CameraCentricBounds> boundsList;
    auto converter = mapInterface->getCoordinateConverterHelper();
    {
        std::lock_guard<std::recursive_mutex> lock(mutex);
        boundsList.reserve(entries.size());
        for (const auto &[identifier, entry] : entries) {
            (void)identifier;
            if (!isMeshVisible(entry) || !entry.hasLocalBounds) {
                continue;
            }
            Vec3D meshOrigin(0.0,0.0,0.0);
            if (entry.hasPlantedOrigin) {
                meshOrigin = entry.plantedOrigin;
            } else if (converter) {
                meshOrigin = unitSphereCartesian(converter->convert(CoordinateSystemIdentifiers::EPSG4326(),
                                                                    entry.description.position));
            } else {
                continue;
            }
            boundsList.push_back(
                {entry.localBoundsMin, entry.localBoundsMax, vecSub(meshOrigin, renderState->origin)});
        }
    }

    const auto nextLocalVp = TriangleMeshProjection::localVpMatrix(*renderState, boundsList, kLocalClipMarginMeters);
    std::lock_guard<std::recursive_mutex> lock(mutex);
    *localVpMatrix = nextLocalVp;
}

void TriangleMeshLayer::teardownOffscreenGraphics() {
    if (!offscreenRenderingEnabled) {
        return;
    }
    auto mapInterface = this->mapInterface;
    if (mapInterface) {
        auto context = mapInterface->getRenderingContext();
        if (context) {
            context->deleteOffscreenRenderTarget(kOffscreenTargetName);
            context->deleteOffscreenRenderTarget(kOffscreenDepthTargetName);
        }
    }
    offscreenRenderingEnabled = false;
    offscreenTarget = nullptr;
    offscreenDepthTarget = nullptr;
    composite = nullptr;
    compositeRenderObject = nullptr;
    renderPasses.clear();
}

void TriangleMeshLayer::ensureOffscreenGraphics() {
    auto mapInterface = this->mapInterface;
    if (!mapInterface || offscreenRenderingEnabled) {
        return;
    }
    auto objectFactory = mapInterface->getGraphicsObjectFactory();
    composite = objectFactory ? objectFactory->createRenderTargetComposite() : nullptr;
    if (!composite) {
        return;
    }

    auto context = mapInterface->getRenderingContext();
    offscreenTarget = context ? context->getCreateOffscreenRenderTarget(kOffscreenTargetName) : nullptr;
    offscreenDepthTarget = context ? context->getCreateOffscreenRenderTarget(kOffscreenDepthTargetName) : nullptr;
    if (!offscreenTarget || !offscreenDepthTarget) {
        if (context) {
            context->deleteOffscreenRenderTarget(kOffscreenTargetName);
            context->deleteOffscreenRenderTarget(kOffscreenDepthTargetName);
        }
        offscreenTarget = nullptr;
        offscreenDepthTarget = nullptr;
        composite = nullptr;
        return;
    }

    composite->setSourceRenderTarget(offscreenTarget);
    compositeRenderObject = std::make_shared<RenderObject>(composite->asGraphicsObject(), true);
    auto scheduler = mapInterface->getScheduler();
    if (scheduler) {
        scheduler->addTask(std::make_shared<LambdaTask>(
            TaskConfig("TriangleMeshLayer_composite_setup", 0, TaskPriority::NORMAL, ExecutionEnvironment::GRAPHICS),
            [weakSelf = weak_from_this()] {
                auto self = weakSelf.lock();
                if (!self || !self->mapInterface || !self->composite) {
                    return;
                }
                self->composite->asGraphicsObject()->setup(self->mapInterface->getRenderingContext());
            }));
    }
    offscreenRenderingEnabled = true;
    generateRenderPasses();
}

void TriangleMeshLayer::add(const TriangleMeshDescription &description) {
    auto mapInterface = this->mapInterface;
    if (!mapInterface) {
        std::lock_guard<std::recursive_mutex> lock(mutex);
        addingQueue.push_back({description, std::nullopt});
        return;
    }
    addOrQueue(description, true);
}

void TriangleMeshLayer::addFromData(const TriangleMeshDescription &description, const djinni::DataRef &data) {
    auto mapInterface = this->mapInterface;
    if (!mapInterface) {
        std::lock_guard<std::recursive_mutex> lock(mutex);
        addingQueue.push_back({description, std::vector<uint8_t>(data.buf(), data.buf() + data.len())});
        return;
    }
    addOrQueue(description, false);
    ingestMeshBytes(description, data.buf(), data.len());
}

void TriangleMeshLayer::addOrQueue(const TriangleMeshDescription &description, bool loadUrl) {
    {
        std::lock_guard<std::recursive_mutex> lock(mutex);
        auto it = entries.find(description.identifier);
        if (it == entries.end()) {
            it = entries.emplace(description.identifier, Entry{description, nullptr, nullptr, nullptr}).first;
        } else {
            it->second.description = description;
            // Reposition an existing planted mesh without parsing its asset again.
            if (it->second.localMesh && !it->second.cameraFollow)
                plantGrounded(it->second, false, false);
        }
        auto &entry = it->second;
        if (auto pendingScale = pendingScales.find(description.identifier); pendingScale != pendingScales.end()) {
            entry.scaleMultiplier = pendingScale->second;
        }
        ensureGraphics(entry);
        entry.shader->setColor(description.color.r, description.color.g, description.color.b, description.color.a * alpha);
        entry.shader->setSunPosition(sunPosition);
        entry.shader->setShadingParameters(getShadingParameters(description.identifier));
        auto pendingTexture = pendingTextures.find(description.identifier);
        if (pendingTexture != pendingTextures.end() && entry.mesh) {
            for (const auto &map : pendingTexture->second) {
                applyTexture(entry.mesh, map.first, map.second);
            }
        }
        auto pendingSpin = pendingSpins.find(description.identifier);
        if (pendingSpin != pendingSpins.end()) {
            applySpinConfig(entry, pendingSpin->second);
        }
    }
    generateRenderPasses();
    if (loadUrl && !description.url.empty()) {
        loadFromUrl(description);
    }
    if (mapInterface) {
        mapInterface->invalidate();
    }
}

void TriangleMeshLayer::ensureGraphics(Entry &entry) {
    if (entry.mesh && entry.shader) {
        return;
    }
    auto shaderFactory = mapInterface->getShaderFactory();
    auto objectFactory = mapInterface->getGraphicsObjectFactory();
    entry.shader = shaderFactory->createMeshLitShader();
    entry.mesh = objectFactory->createTriangleMesh(entry.shader->asShaderProgramInterface());
    entry.renderObject = std::make_shared<RenderObject>(entry.mesh->asGraphicsObject());
}

void TriangleMeshLayer::ingestMeshBytes(const TriangleMeshDescription &description, const uint8_t *buf, size_t len) {
    const bool zUp = description.upAxis == TriangleMeshUpAxis::Z_UP;
    std::optional<TriangleMeshData> parsed;
    if (description.format == TriangleMeshFormat::STL) {
        parsed = StlMeshParser::parse(buf, len, zUp);
    } else {
        parsed = ObjMeshParser::parse(buf, len, zUp);
    }
    if (!parsed) {
        LogError <<= "TriangleMeshLayer failed to parse mesh: " +
                     (description.url.empty() ? description.identifier : description.url);
        return;
    }
    applyParsedMesh(description, ObjMeshParser::grounded(*parsed));
}

void TriangleMeshLayer::loadFromUrl(const TriangleMeshDescription &description) {
    if (!loader) {
        LogError <<= "TriangleMeshLayer: no loader for " + description.url;
        return;
    }
    auto weakSelf = weak_from_this();
    loader->loadDataAsync(description.url, std::nullopt).then([weakSelf, description](auto future) {
        auto self = weakSelf.lock();
        if (!self) {
            return;
        }
        DataLoaderResult result = future.get();
        if (result.status != LoaderStatus::OK || !result.data) {
            LogError <<= "TriangleMeshLayer failed to load mesh: " + description.url;
            return;
        }
        const auto &data = *result.data;
        self->ingestMeshBytes(description, data.buf(), data.len());
    });
}

void TriangleMeshLayer::applyParsedMesh(const TriangleMeshDescription &description, const TriangleMeshData &mesh) {
    auto localMesh = buildLocalGpuMesh(mesh);
    auto mapInterface = this->mapInterface;
    std::optional<TriangleMeshProjection::CameraAxes> axes;
    if (mapInterface) {
        if (auto camera3d = std::dynamic_pointer_cast<MapCamera3d>(mapInterface->getCamera())) {
            if (const auto renderState = camera3d->getRenderState()) {
                axes = TriangleMeshProjection::cameraAxes(*renderState);
            }
        }
    }
    std::lock_guard<std::recursive_mutex> lock(mutex);
    auto it = entries.find(description.identifier);
    if (it == entries.end() || !it->second.mesh) {
        return;
    }
    it->second.localMesh = std::move(localMesh);
    it->second.directVertices = false;
    it->second.modelSpaceOnGpu = false;
    it->second.hasModelBounds = false;
    auto pendingSpin = pendingSpins.find(description.identifier);
    if (pendingSpin != pendingSpins.end()) {
        applySpinConfig(it->second, pendingSpin->second);
    } else {
        refreshSpinVertexIndices(it->second);
    }
    if (it->second.cameraFollow && axes) {
        plantFollowWithAxes(it->second, axes->right, axes->up, axes->forward, axes->eyeWorld, true, true);
    } else if (it->second.scaleMultiplier != 1.0 && !it->second.spinEnabled) {
        plantGroundedWithScaleMultiplier(it->second, true, true);
    } else {
        plantGrounded(it->second, true, true);
    }
}

void TriangleMeshLayer::plantGrounded(Entry &entry, bool requestSetup, bool shouldInvalidate) {
    auto mapInterface = this->mapInterface;
    if (!mapInterface || !entry.localMesh || !entry.mesh) {
        return;
    }
    auto converter = mapInterface->getCoordinateConverterHelper();
    if (!converter) {
        return;
    }
    const Coord wgs = converter->convert(CoordinateSystemIdentifiers::EPSG4326(), entry.description.position);
    const Vec3D origin = unitSphereCartesian(wgs);
    const LocalFrame frame = localFrame(origin);
    const double scale = entry.description.metersPerUnit * entry.scaleMultiplier / kEarthRadiusMeters;
    std::vector<float> spunStorage;
    const auto &localVertices = spunLocalVertices(entry, spunStorage);
    transformLocalMesh(localVertices, frame, scale, entry.plantedVertices);
    Vec3D boundsMin(0, 0, 0);
    Vec3D boundsMax(0, 0, 0);
    bool hasBounds = false;
    plantedBoundsFromLocal(entry.localMesh->vertices, frame, scale, boundsMin, boundsMax, hasBounds);
    if (hasBounds) {
        entry.localBoundsMin = boundsMin;
        entry.localBoundsMax = boundsMax;
        entry.hasLocalBounds = true;
    }
    uploadPlanted(entry, entry.plantedVertices, entry.localMesh->indices, origin, requestSetup, shouldInvalidate);
    assignModelMatrix(entry.renderObject, identityModelMatrix());
    entry.modelSpaceOnGpu = false;
}

void TriangleMeshLayer::plantGroundedWithScaleMultiplier(Entry &entry, bool requestSetup, bool shouldInvalidate) {
    if (!entry.localMesh || !entry.mesh || entry.scaleMultiplier <= 0.0) {
        return;
    }
    auto converter = mapInterface ? mapInterface->getCoordinateConverterHelper() : nullptr;
    if (!converter) {
        return;
    }
    const Coord wgs = converter->convert(CoordinateSystemIdentifiers::EPSG4326(), entry.description.position);
    const Vec3D origin = unitSphereCartesian(wgs);
    const LocalFrame frame = localFrame(origin);
    const double scale = entry.description.metersPerUnit * entry.scaleMultiplier / kEarthRadiusMeters;

    if (!entry.modelSpaceOnGpu) {
        const Vec3D zero(0.0, 0.0, 0.0);
        std::vector<float> spunStorage;
        const auto &localVertices = spunLocalVertices(entry, spunStorage);
        entry.plantedVertices = localVertices;
        uploadPlanted(entry, entry.plantedVertices, entry.localMesh->indices, zero, requestSetup, false);
        const LocalFrame modelFrame{Vec3D(1, 0, 0), Vec3D(0, 0, 1), Vec3D(0, 1, 0)};
        plantedBoundsFromLocal(localVertices, modelFrame, 1.0, entry.modelBoundsMin, entry.modelBoundsMax,
                               entry.hasModelBounds);
        entry.modelSpaceOnGpu = true;
        entry.mesh->setOrigin(origin);
        entry.plantedOrigin = origin;
        entry.hasPlantedOrigin = true;
    }
    assignModelMatrix(entry.renderObject,
                      basisModelMatrix(vecScale(frame.east, scale), vecScale(frame.up, scale), vecScale(frame.north, scale)));
    if (entry.hasModelBounds) {
        boundsFromModelAabb(entry.modelBoundsMin, entry.modelBoundsMax, frame, scale, entry.localBoundsMin,
                            entry.localBoundsMax);
        entry.hasLocalBounds = true;
    }
}

void TriangleMeshLayer::plantFollowWithAxes(Entry &entry, const Vec3D &right, const Vec3D &up, const Vec3D &forward,
                                            const Vec3D &eyeWorld, bool requestSetup, bool shouldInvalidate) {
    if (!entry.localMesh || !entry.mesh) {
        return;
    }
    const double metersPerUnit =
        entry.followMetersPerUnit > 0.0 ? entry.followMetersPerUnit : entry.description.metersPerUnit;
    const double scale = metersPerUnit * entry.scaleMultiplier / kEarthRadiusMeters;
    // Position stays in the camera local frame (SceneKit child of pointOfView).
    const Vec3D origin = vecAdd(
        eyeWorld, vecAdd(vecAdd(vecScale(forward, entry.followForwardMeters / kEarthRadiusMeters),
                                vecScale(right, entry.followRightMeters / kEarthRadiusMeters)),
                         vecScale(up, entry.followVerticalMeters / kEarthRadiusMeters)));
    Vec3D planeRight = right;
    Vec3D planeUp = up;
    Vec3D planeForward = forward;
    if (std::abs(entry.followYawDegrees) > 1e-6) {
        planeForward = vecNormalize(rotateAroundAxis(planeForward, planeUp, entry.followYawDegrees));
        planeRight = vecNormalize(rotateAroundAxis(planeRight, planeUp, entry.followYawDegrees));
    }
    if (std::abs(entry.followPitchDegrees) > 1e-6) {
        planeForward = vecNormalize(rotateAroundAxis(planeForward, planeRight, entry.followPitchDegrees));
        planeUp = vecNormalize(rotateAroundAxis(planeUp, planeRight, entry.followPitchDegrees));
    }
    if (std::abs(entry.followRollDegrees) > 1e-6) {
        planeRight = vecNormalize(rotateAroundAxis(planeRight, planeForward, entry.followRollDegrees));
        planeUp = vecNormalize(rotateAroundAxis(planeUp, planeForward, entry.followRollDegrees));
    }
    // Model +X = right, +Y = up, +Z = nose (Apple SceneKit). Chase cam: nose along
    // look direction, so model -Z (parser north) maps to -forward.
    const LocalFrame frame{planeRight, vecScale(planeForward, -1.0), planeUp};
    const bool spinning = entry.spinEnabled && !entry.spinVertexIndices.empty() && std::abs(entry.spinAngleDegrees) > 1e-6;
    if (spinning) {
        std::vector<float> spunStorage;
        const auto &localVertices = spunLocalVertices(entry, spunStorage);
        transformLocalMesh(localVertices, frame, scale, entry.plantedVertices);
        Vec3D boundsMin(0, 0, 0);
        Vec3D boundsMax(0, 0, 0);
        bool hasBounds = false;
        plantedBoundsFromLocal(entry.localMesh->vertices, frame, scale, boundsMin, boundsMax, hasBounds);
        if (hasBounds) {
            entry.localBoundsMin = boundsMin;
            entry.localBoundsMax = boundsMax;
            entry.hasLocalBounds = true;
        }
        uploadPlanted(entry, entry.plantedVertices, entry.localMesh->indices, origin, requestSetup, shouldInvalidate);
        assignModelMatrix(entry.renderObject, identityModelMatrix());
        entry.modelSpaceOnGpu = false;
        return;
    }

    if (!entry.modelSpaceOnGpu) {
        const Vec3D zero(0.0, 0.0, 0.0);
        uploadPlanted(entry, entry.localMesh->vertices, entry.localMesh->indices, zero, requestSetup || !entry.modelSpaceOnGpu,
                      false);
        const LocalFrame modelFrame{Vec3D(1, 0, 0), Vec3D(0, 0, 1), Vec3D(0, 1, 0)};
        plantedBoundsFromLocal(entry.localMesh->vertices, modelFrame, 1.0, entry.modelBoundsMin, entry.modelBoundsMax,
                               entry.hasModelBounds);
        entry.modelSpaceOnGpu = true;
    }
    entry.mesh->setOrigin(origin);
    entry.plantedOrigin = origin;
    entry.hasPlantedOrigin = true;
    assignModelMatrix(entry.renderObject,
                      basisModelMatrix(vecScale(frame.east, scale), vecScale(frame.up, scale), vecScale(frame.north, scale)));
    if (entry.hasModelBounds) {
        boundsFromModelAabb(entry.modelBoundsMin, entry.modelBoundsMax, frame, scale, entry.localBoundsMin, entry.localBoundsMax);
        entry.hasLocalBounds = true;
    }
    if (shouldInvalidate && mapInterface) {
        mapInterface->invalidate();
    }
}

void TriangleMeshLayer::uploadPlanted(Entry &entry, std::vector<float> &vertices, const std::vector<uint32_t> &indices,
                                      const Vec3D &origin, bool requestSetup, bool shouldInvalidate) {
    auto mapInterface = this->mapInterface;
    if (!mapInterface || !entry.mesh) {
        return;
    }
    auto v = SharedBytes(reinterpret_cast<int64_t>(vertices.data()), static_cast<int32_t>(vertices.size()),
                         static_cast<int32_t>(sizeof(float)));
    auto i = SharedBytes(reinterpret_cast<int64_t>(indices.data()), static_cast<int32_t>(indices.size()),
                         static_cast<int32_t>(sizeof(uint32_t)));
    entry.mesh->setVertices(v, i, origin);
    entry.plantedOrigin = origin;
    entry.hasPlantedOrigin = true;
    if (requestSetup) {
        auto graphics = entry.mesh;
        auto scheduler = mapInterface->getScheduler();
        if (scheduler) {
            scheduler->addTask(std::make_shared<LambdaTask>(
                TaskConfig("TriangleMeshLayer_setup_" + entry.description.identifier, 0, TaskPriority::NORMAL,
                           ExecutionEnvironment::GRAPHICS),
                [weakSelf = weak_from_this(), graphics] {
                    auto self = weakSelf.lock();
                    if (self) {
                        self->setupMesh(graphics);
                    }
                }));
        }
    }
    if (shouldInvalidate) {
        mapInterface->invalidate();
    }
}

void TriangleMeshLayer::setupMesh(const std::shared_ptr<TriangleMeshInterface> &mesh) {
    auto mapInterface = this->mapInterface;
    if (!mapInterface || !mesh) {
        return;
    }
    mesh->asGraphicsObject()->setup(mapInterface->getRenderingContext());
    mapInterface->invalidate();
}

void TriangleMeshLayer::remove(const std::string &identifier) {
    std::shared_ptr<TriangleMeshInterface> toClear;
    {
        std::lock_guard<std::recursive_mutex> lock(mutex);
        shadingParametersByIdentifier.erase(identifier);
        auto it = entries.find(identifier);
        if (it == entries.end()) {
            addingQueue.erase(std::remove_if(addingQueue.begin(), addingQueue.end(),
                                             [&](const auto &pending) { return pending.description.identifier == identifier; }),
                              addingQueue.end());
            pendingScales.erase(identifier);
            return;
        }
        toClear = it->second.mesh;
        pendingTextures.erase(identifier);
        pendingSpins.erase(identifier);
        pendingScales.erase(identifier);
        entries.erase(it);
    }
    generateRenderPasses();
    if (toClear && mapInterface && mapInterface->getScheduler()) {
        mapInterface->getScheduler()->addTask(std::make_shared<LambdaTask>(
            TaskConfig("TriangleMeshLayer_clear_" + identifier, 0, TaskPriority::NORMAL, ExecutionEnvironment::GRAPHICS),
            [toClear] { toClear->asGraphicsObject()->clear(); }));
        mapInterface->invalidate();
    }
}

void TriangleMeshLayer::clear() {
    std::vector<std::shared_ptr<TriangleMeshInterface>> toClear;
    {
        std::lock_guard<std::recursive_mutex> lock(mutex);
        addingQueue.clear();
        pendingTextures.clear();
        pendingSpins.clear();
        pendingScales.clear();
        shadingParametersByIdentifier.clear();
        for (auto &entry : entries) {
            if (entry.second.mesh) {
                toClear.push_back(entry.second.mesh);
            }
        }
        entries.clear();
    }
    generateRenderPasses();
    if (mapInterface && mapInterface->getScheduler()) {
        mapInterface->getScheduler()->addTask(std::make_shared<LambdaTask>(
            TaskConfig("TriangleMeshLayer_clearAll", 0, TaskPriority::NORMAL, ExecutionEnvironment::GRAPHICS), [toClear] {
                for (const auto &mesh : toClear) {
                    mesh->asGraphicsObject()->clear();
                }
            }));
        mapInterface->invalidate();
    }
}

void TriangleMeshLayer::applyTexture(const std::shared_ptr<TriangleMeshInterface> &mesh, TriangleMeshTextureKind kind,
                                     const std::shared_ptr<TextureHolderInterface> &texture) {
    auto mapInterface = this->mapInterface;
    if (!mesh || !texture || !mapInterface || !mapInterface->getScheduler()) {
        return;
    }
    mapInterface->getScheduler()->addTask(std::make_shared<LambdaTask>(
        TaskConfig("TriangleMeshLayer_texture", 0, TaskPriority::NORMAL, ExecutionEnvironment::GRAPHICS),
        [weakSelf = weak_from_this(), mesh, kind, texture] {
            auto self = weakSelf.lock();
            if (!self || !self->mapInterface) {
                return;
            }
            mesh->loadTextureMap(self->mapInterface->getRenderingContext(), kind, texture);
            self->mapInterface->invalidate();
        }));
}

void TriangleMeshLayer::setTexture(const std::string &identifier, const std::shared_ptr<TextureHolderInterface> &texture) {
    setTextureMap(identifier, TriangleMeshTextureKind::BASE_COLOR, texture);
}

void TriangleMeshLayer::setTextureMap(const std::string &identifier, TriangleMeshTextureKind kind,
                                      const std::shared_ptr<TextureHolderInterface> &texture) {
    std::shared_ptr<TriangleMeshInterface> mesh;
    {
        std::lock_guard<std::recursive_mutex> lock(mutex);
        pendingTextures[identifier][kind] = texture;
        auto it = entries.find(identifier);
        if (it != entries.end() && it->second.mesh) {
            mesh = it->second.mesh;
        }
    }
    applyTexture(mesh, kind, texture);
}

void TriangleMeshLayer::setVertices(const std::string &identifier, const SharedBytes &vertices, const SharedBytes &indices,
                                    const Vec3D &origin) {
    std::shared_ptr<TriangleMeshInterface> mesh;
    {
        std::lock_guard<std::recursive_mutex> lock(mutex);
        auto it = entries.find(identifier);
        if (it == entries.end() || !it->second.mesh) {
            return;
        }
        auto &entry = it->second;
        mesh = entry.mesh;
        entry.localMesh.reset();
        entry.spinVertexIndices.clear();
        entry.directVertices = true;
        entry.modelSpaceOnGpu = false;
        entry.hasModelBounds = renderVertexBounds(vertices, entry.modelBoundsMin, entry.modelBoundsMax);
        entry.hasLocalBounds = entry.hasModelBounds;
        if (entry.hasModelBounds) {
            scaleRenderBounds(entry.modelBoundsMin, entry.modelBoundsMax, entry.scaleMultiplier, entry.localBoundsMin,
                              entry.localBoundsMax);
        }
        entry.plantedOrigin = origin;
        entry.hasPlantedOrigin = true;
        // Caller-supplied vertices are already relative to this render-space origin.
        assignModelMatrix(entry.renderObject, scaleModelMatrix(entry.scaleMultiplier));
    }
    mesh->setVertices(vertices, indices, origin);
    if (mapInterface && mapInterface->getScheduler()) {
        mapInterface->getScheduler()->addTask(std::make_shared<LambdaTask>(
            TaskConfig("TriangleMeshLayer_setup_" + identifier, 0, TaskPriority::NORMAL, ExecutionEnvironment::GRAPHICS),
            [weakSelf = weak_from_this(), mesh] {
                auto self = weakSelf.lock();
                if (self) {
                    self->setupMesh(mesh);
                }
            }));
        mapInterface->invalidate();
    }
}

void TriangleMeshLayer::setSunPosition(const Vec3D &direction) {
    std::lock_guard<std::recursive_mutex> lock(mutex);
    sunPosition = direction;
    for (auto &entry : entries) {
        if (entry.second.shader) {
            entry.second.shader->setSunPosition(direction);
        }
    }
    if (mapInterface) {
        mapInterface->invalidate();
    }
}

void TriangleMeshLayer::setColor(const std::string &identifier, const Color &color) {
    std::lock_guard<std::recursive_mutex> lock(mutex);
    auto it = entries.find(identifier);
    if (it != entries.end()) {
        it->second.description.color = color;
        if (it->second.shader) {
            it->second.shader->setColor(color.r, color.g, color.b, color.a * alpha);
        }
        generateRenderPasses();
    }
    if (mapInterface) {
        mapInterface->invalidate();
    }
}

void TriangleMeshLayer::setShadingParameters(const std::string &identifier, const MeshShadingParameters &parameters) {
    if (!MeshShadingValidation::isValid(parameters)) {
        return;
    }
    std::lock_guard<std::recursive_mutex> lock(mutex);
    shadingParametersByIdentifier.insert_or_assign(identifier, parameters);
    if (auto it = entries.find(identifier); it != entries.end() && it->second.shader) {
        it->second.shader->setShadingParameters(parameters);
    }
    if (mapInterface) {
        mapInterface->invalidate();
    }
}

MeshShadingParameters TriangleMeshLayer::getShadingParameters(const std::string &identifier) {
    std::lock_guard<std::recursive_mutex> lock(mutex);
    const auto it = shadingParametersByIdentifier.find(identifier);
    return it != shadingParametersByIdentifier.end() ? it->second : MeshShadingParameters::DEFAULT_PARAMETERS;
}

void TriangleMeshLayer::setScaleMultiplier(const std::string &identifier, double scaleMultiplier) {
    std::lock_guard<std::recursive_mutex> lock(mutex);
    if (!std::isfinite(scaleMultiplier) || scaleMultiplier <= 0.0) {
        return;
    }
    pendingScales[identifier] = scaleMultiplier;
    auto it = entries.find(identifier);
    if (it == entries.end()) {
        return;
    }
    auto &entry = it->second;
    if (std::abs(entry.scaleMultiplier - scaleMultiplier) < 1e-6) {
        return;
    }
    entry.scaleMultiplier = scaleMultiplier;
    if (entry.localMesh && !entry.cameraFollow) {
        if (scaleMultiplier == 1.0) {
            plantGrounded(entry, false, true);
        } else if (!entry.spinEnabled) {
            plantGroundedWithScaleMultiplier(entry, false, true);
        } else {
            plantGrounded(entry, false, true);
        }
    } else if (entry.directVertices) {
        assignModelMatrix(entry.renderObject, scaleModelMatrix(scaleMultiplier));
        if (entry.hasModelBounds) {
            scaleRenderBounds(entry.modelBoundsMin, entry.modelBoundsMax, scaleMultiplier, entry.localBoundsMin,
                              entry.localBoundsMax);
        }
    }
    if (mapInterface) {
        mapInterface->invalidate();
    }
}

void TriangleMeshLayer::setCameraFollow(const std::string &identifier, bool enabled, double forwardOffsetMeters,
                                        double rightOffsetMeters, double verticalOffsetMeters, double yawDegrees,
                                        double pitchDegrees, double rollDegrees, double metersPerUnit) {
    std::lock_guard<std::recursive_mutex> lock(mutex);
    auto it = entries.find(identifier);
    if (it == entries.end()) {
        return;
    }
    auto &entry = it->second;
    const bool followChanged = entry.cameraFollow != enabled;
    entry.cameraFollow = enabled;
    entry.followForwardMeters = forwardOffsetMeters;
    entry.followRightMeters = rightOffsetMeters;
    entry.followVerticalMeters = verticalOffsetMeters;
    entry.followYawDegrees = yawDegrees;
    entry.followPitchDegrees = pitchDegrees;
    entry.followRollDegrees = rollDegrees;
    entry.followMetersPerUnit = metersPerUnit;
    if (followChanged) {
        generateRenderPasses();
    }
    if (!entry.localMesh) {
        return;
    }
    // Follow meshes are rebuilt in update(). Rebuilding here as well copies the whole
    // mesh on the caller thread every pose change and trips the memory limit.
    if (!enabled) {
        plantGrounded(entry, false, true);
    } else if (mapInterface) {
        mapInterface->invalidate();
    }
}

void TriangleMeshLayer::setLocalSpin(const std::string &identifier, bool enabled, const Vec3D &origin, const Vec3D &axis,
                                     const Vec3D &aabbMin, const Vec3D &aabbMax, double degreesPerSecond) {
    PendingSpin spin;
    spin.enabled = enabled && std::abs(degreesPerSecond) > 1e-6;
    spin.origin = origin;
    spin.axis = axis;
    spin.aabbMin = aabbMin;
    spin.aabbMax = aabbMax;
    spin.degreesPerSecond = degreesPerSecond;
    std::lock_guard<std::recursive_mutex> lock(mutex);
    pendingSpins[identifier] = spin;
    auto it = entries.find(identifier);
    if (it != entries.end()) {
        applySpinConfig(it->second, spin);
    }
    if (mapInterface) {
        mapInterface->invalidate();
    }
}

void TriangleMeshLayer::applySpinConfig(Entry &entry, const PendingSpin &spin) {
    entry.spinEnabled = spin.enabled;
    entry.spinOrigin = spin.origin;
    entry.spinAxis = spin.axis;
    entry.spinAabbMin = spin.aabbMin;
    entry.spinAabbMax = spin.aabbMax;
    entry.spinDegreesPerSecond = spin.degreesPerSecond;
    if (!entry.spinEnabled) {
        entry.spinAngleDegrees = 0.0;
        entry.spinVertexIndices.clear();
        return;
    }
    refreshSpinVertexIndices(entry);
}

const std::vector<float> &TriangleMeshLayer::spunLocalVertices(Entry &entry, std::vector<float> &storage) {
    if (!entry.localMesh) {
        storage.clear();
        return storage;
    }
    if (!entry.spinEnabled || entry.spinVertexIndices.empty() || std::abs(entry.spinAngleDegrees) < 1e-6) {
        return entry.localMesh->vertices;
    }
    storage = entry.localMesh->vertices;
    const Vec3D axis = vecNormalize(entry.spinAxis);
    const double radians = entry.spinAngleDegrees * M_PI / 180.0;
    const double c = std::cos(radians);
    const double s = std::sin(radians);
    const double c1 = 1.0 - c;
    const Vec3D origin = entry.spinOrigin;
    auto rotate = [&](const Vec3D &vector) {
        return vecAdd(vecAdd(vecScale(vector, c), vecScale(vecCross(axis, vector), s)),
                      vecScale(axis, vecDot(axis, vector) * c1));
    };
    for (const size_t base : entry.spinVertexIndices) {
        if (base + 6 >= storage.size()) {
            continue;
        }
        const Vec3D p = rotate(vecSub(Vec3D(storage[base], storage[base + 1], storage[base + 2]), origin));
        storage[base] = static_cast<float>(p.x + origin.x);
        storage[base + 1] = static_cast<float>(p.y + origin.y);
        storage[base + 2] = static_cast<float>(p.z + origin.z);
        Vec3D n = rotate(Vec3D(storage[base + 4], storage[base + 5], storage[base + 6]));
        n = vecLength(n) > 1e-20 ? vecNormalize(n) : axis;
        storage[base + 4] = static_cast<float>(n.x);
        storage[base + 5] = static_cast<float>(n.y);
        storage[base + 6] = static_cast<float>(n.z);
    }
    return storage;
}

void TriangleMeshLayer::refreshSpinVertexIndices(Entry &entry) {
    entry.spinVertexIndices.clear();
    if (!entry.spinEnabled || !entry.localMesh) {
        return;
    }
    const auto &vertices = entry.localMesh->vertices;
    const Vec3D &min = entry.spinAabbMin;
    const Vec3D &max = entry.spinAabbMax;
    auto inside = [&](size_t base) {
        const double x = vertices[base];
        const double y = vertices[base + 1];
        const double z = vertices[base + 2];
        return x >= min.x && x <= max.x && y >= min.y && y <= max.y && z >= min.z && z <= max.z;
    };
    // Triangle soup: never spin only some corners of a triangle or the face tears.
    for (size_t base = 0; base + 36 <= vertices.size(); base += 36) {
        const size_t i0 = base;
        const size_t i1 = base + 12;
        const size_t i2 = base + 24;
        const int count = (inside(i0) ? 1 : 0) + (inside(i1) ? 1 : 0) + (inside(i2) ? 1 : 0);
        if (count > 0) {
            entry.spinVertexIndices.push_back(i0);
            entry.spinVertexIndices.push_back(i1);
            entry.spinVertexIndices.push_back(i2);
        }
    }
}

bool TriangleMeshLayer::isMeshVisible(const Entry &entry) const {
    // Alpha-zero fragments still write depth, so omit the mesh from both render passes.
    return entry.renderObject && entry.description.color.a * alpha > 0.0f;
}

void TriangleMeshLayer::generateRenderPasses() {
    std::lock_guard<std::recursive_mutex> lock(mutex);
    const bool hasMeshes =
        !hidden && std::any_of(entries.begin(), entries.end(), [this](const auto &entry) { return isMeshVisible(entry.second); });

    if (!hasMeshes) {
        renderPasses.clear();
        if (offscreenRenderingEnabled) {
            teardownOffscreenGraphics();
        }
        return;
    }

    if (!offscreenRenderingEnabled) {
        ensureOffscreenGraphics();
    }

    std::vector<std::shared_ptr<RenderObjectInterface>> localColorObjects;
    std::vector<std::shared_ptr<RenderObjectInterface>> mainDepthObjects;
    for (const auto &entry : entries) {
        if (!isMeshVisible(entry.second)) {
            continue;
        }
        if (offscreenRenderingEnabled) {
            // Color and depth have to cover the same pixels. A tighter local VP clips
            // parts the main depth pass still draws, and the composite then drops them.
            localColorObjects.push_back(entry.second.renderObject);
            mainDepthObjects.push_back(entry.second.renderObject);
        } else {
            localColorObjects.push_back(entry.second.renderObject);
        }
    }

    if (localColorObjects.empty()) {
        renderPasses.clear();
        return;
    }

    if (offscreenRenderingEnabled && offscreenTarget && offscreenDepthTarget && compositeRenderObject) {
        renderPasses = {
            std::make_shared<RenderPass>(
                RenderPassConfig(kOffscreenColorPassIndex, false, offscreenTarget, StencilBits::none, StencilBits::none,
                                 StencilBits::none, StencilBits::none),
                localColorObjects),
            std::make_shared<RenderPass>(
                RenderPassConfig(kOffscreenMainDepthPassIndex, false, offscreenDepthTarget, StencilBits::none, StencilBits::none,
                                 StencilBits::none, StencilBits::none),
                mainDepthObjects),
            std::make_shared<RenderPass>(
                RenderPassConfig(kCompositePassIndex, false, nullptr, StencilBits::none, StencilBits::none, StencilBits::none,
                                 StencilBits::none),
                std::vector<std::shared_ptr<RenderObjectInterface>>{compositeRenderObject})};
    } else {
        renderPasses = {std::make_shared<RenderPass>(
            RenderPassConfig(1, false, renderTarget, StencilBits::none, StencilBits::none, StencilBits::none, StencilBits::none),
            localColorObjects)};
    }
}

std::vector<std::shared_ptr<RenderPassInterface>> TriangleMeshLayer::buildRenderPasses() {
    std::lock_guard<std::recursive_mutex> lock(mutex);
    return hidden ? std::vector<std::shared_ptr<RenderPassInterface>>{} : renderPasses;
}

void TriangleMeshLayer::pause() {
    std::lock_guard<std::recursive_mutex> lock(mutex);
    if (composite) {
        composite->asGraphicsObject()->pause();
    }
    for (const auto &entry : entries) {
        if (entry.second.mesh) {
            entry.second.mesh->asGraphicsObject()->pause();
        }
    }
}

void TriangleMeshLayer::resume() {
    auto mapInterface = this->mapInterface;
    auto context = mapInterface ? mapInterface->getRenderingContext() : nullptr;
    if (!context) {
        return;
    }
    std::lock_guard<std::recursive_mutex> lock(mutex);
    for (const auto &entry : entries) {
        if (entry.second.mesh) {
            entry.second.mesh->asGraphicsObject()->resume(context);
        }
    }
    if (composite) {
        composite->asGraphicsObject()->resume(context);
    }
}

void TriangleMeshLayer::hide() { hidden = true; }

void TriangleMeshLayer::show() {
    std::lock_guard<std::recursive_mutex> lock(mutex);
    hidden = false;
    generateRenderPasses();
    if (mapInterface) {
        mapInterface->invalidate();
    }
}

void TriangleMeshLayer::setAlpha(float alpha_) {
    std::lock_guard<std::recursive_mutex> lock(mutex);
    alpha = alpha_;
    for (auto &entry : entries) {
        const auto &color = entry.second.description.color;
        if (entry.second.shader) {
            entry.second.shader->setColor(color.r, color.g, color.b, color.a * alpha);
        }
    }
    generateRenderPasses();
    if (mapInterface) {
        mapInterface->invalidate();
    }
}

float TriangleMeshLayer::getAlpha() { return alpha; }

LayerReadyState TriangleMeshLayer::isReadyToRenderOffscreen() {
    std::lock_guard<std::recursive_mutex> lock(mutex);
    for (const auto &entry : entries) {
        if (entry.second.mesh && !entry.second.mesh->asGraphicsObject()->isReady()) {
            return LayerReadyState::NOT_READY;
        }
    }
    return LayerReadyState::READY;
}
