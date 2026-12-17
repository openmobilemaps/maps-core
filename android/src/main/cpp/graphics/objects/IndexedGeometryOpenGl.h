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

#include "IndexedGeometryInterface.h"
#include "OpenGlContext.h"
#include "SharedBytes.h"
#include "Vec3D.h"
#include <cassert>
#include <cstring>
#include <stdexcept>
#include <vector>

// Buffer storage has no shader/VAO state. All GPU methods run on the graphics
// thread; destruction can run elsewhere and queues deletion on its owning context.
class IndexedGeometryOpenGl final : public IndexedGeometryInterface {
public:
    enum class Kind { Line2d, Line3d, Polygon, PolygonPattern };

    IndexedGeometryOpenGl(const SharedBytes &vertices, const SharedBytes &indices, Vec3D origin, Kind kind, bool compactLineVertices = false)
        : origin(origin), kind(kind), indexCount(indices.elementCount),
          compactLineVertices(compactLineVertices), indexElementSize(indices.bytesPerElement),
          vertexData(size_t(vertices.elementCount) * vertices.bytesPerElement),
          indexData(size_t(indices.elementCount) * indices.bytesPerElement) {
        if (!vertexData.empty()) std::memcpy(vertexData.data(), reinterpret_cast<void *>(vertices.address), vertexData.size());
        if (!indexData.empty()) std::memcpy(indexData.data(), reinterpret_cast<void *>(indices.address), indexData.size());
    }

    ~IndexedGeometryOpenGl() override { discardBuffers(); }

    void acquire(const std::shared_ptr<OpenGlContext> &context, bool retainCpu) {
        if (auto owner = this->context.lock(); owner && owner != context) {
            throw std::logic_error("Geometry belongs to another OpenGL context");
        }
        this->context = context;
        keepCpu = retainCpu;
        if (generation != context->getGeometryGeneration()) {
            vertexBuffer = indexBuffer = 0; // names from a lost context must never be deleted in its replacement
            generation = context->getGeometryGeneration();
        }
        if (!vertexBuffer) {
            if (vertexData.empty() || indexData.empty()) throw std::logic_error("Geometry has no upload data");
            glGenBuffers(1, &vertexBuffer);
            glBindBuffer(GL_ARRAY_BUFFER, vertexBuffer);
            glBufferData(GL_ARRAY_BUFFER, vertexData.size(), vertexData.data(), GL_STATIC_DRAW);
            glGenBuffers(1, &indexBuffer);
            // WebGL requires the first binding to classify this as an index buffer.
            // Preserve the caller's element-buffer binding; only create a temporary
            // VAO when none is bound, as required by an OpenGL core profile.
            GLint previousVao = 0;
            glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &previousVao);
            GLint previousIndexBuffer = 0;
            GLuint uploadVao = 0;
            if (previousVao) {
                glGetIntegerv(GL_ELEMENT_ARRAY_BUFFER_BINDING, &previousIndexBuffer);
            } else {
                glGenVertexArrays(1, &uploadVao);
                glBindVertexArray(uploadVao);
            }
            glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, indexBuffer);
            glBufferData(GL_ELEMENT_ARRAY_BUFFER, indexData.size(), indexData.data(), GL_STATIC_DRAW);
            if (uploadVao) {
                glBindVertexArray(0);
                glDeleteVertexArrays(1, &uploadVao);
            } else {
                glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, previousIndexBuffer);
            }
            if (!keepCpu) {
                std::vector<uint8_t>().swap(vertexData);
                std::vector<uint8_t>().swap(indexData);
            }
        }
        ++users;
    }

    void release() {
        assert(users > 0);
        if (--users == 0 && keepCpu) discardBuffers();
    }

    const Vec3D origin;
    const Kind kind;
    const size_t indexCount;
    const bool compactLineVertices;
    const size_t indexElementSize;
    GLuint vertexBuffer = 0;
    GLuint indexBuffer = 0;

private:
    void discardBuffers() {
        if (vertexBuffer) {
            if (auto owner = context.lock()) owner->deferGeometryBufferDeletion(vertexBuffer, indexBuffer, generation);
            vertexBuffer = indexBuffer = 0;
        }
    }

    std::vector<uint8_t> vertexData, indexData;
    std::weak_ptr<OpenGlContext> context;
    uint64_t generation = 0;
    size_t users = 0;
    bool keepCpu = false;
};
