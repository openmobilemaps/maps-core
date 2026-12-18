/*
 * Copyright (c) 2026 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#include "BaseGraphicsObjectOpenGl.h"
#include "RenderingContextInterface.h"
#include "opengl_wrapper.h"

#ifndef OPENMOBILEMAPS_GL_CLEAR_ON_PAUSE
#ifdef __ANDROID__
#define OPENMOBILEMAPS_GL_CLEAR_ON_PAUSE true
#else
#define OPENMOBILEMAPS_GL_CLEAR_ON_PAUSE false
#endif
#endif

const bool BaseGraphicsObjectOpenGl::clearOnPause = OPENMOBILEMAPS_GL_CLEAR_ON_PAUSE;

void BaseGraphicsObjectOpenGl::pause() {
    if(clearOnPause) {
        clear();
    }
}

void BaseGraphicsObjectOpenGl::resume(const std::shared_ptr<RenderingContextInterface> &context) {
    if(clearOnPause) {
        setup(context);
    }
}

void BaseGraphicsObjectOpenGl::enableDepthTest() {
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LEQUAL);
    glDepthMask(GL_TRUE);
}

void BaseGraphicsObjectOpenGl::disableDepthTest() {
    glDepthMask(GL_FALSE);
    glDisable(GL_DEPTH_TEST);
}

void BaseGraphicsObjectOpenGl::enableElevationDepthTest() {
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LEQUAL);
    glDepthMask(GL_FALSE);
}

void BaseGraphicsObjectOpenGl::applyMaskStencilState(bool isMasked, const RenderPassConfig &renderPass, bool isMaskInversed) {
    GLuint stencilMask = 0;
    GLuint validTarget = 0;
    GLenum zpass = GL_KEEP;
    if (isMasked) {
        if (renderPass.stencilReadMask != 0) {
            stencilMask = static_cast<GLuint>(renderPass.stencilReadMask);
            validTarget = isMaskInversed ? 0 : static_cast<GLuint>(renderPass.stencilReadReference);
        } else {
            stencilMask += 128;
            validTarget = isMaskInversed ? 0 : 128;
        }
    }
    const bool tracksCoverage = isMasked && renderPass.stencilWriteMask != 0;
    if (tracksCoverage) {
        // Coverage compares against zero, then sets only the coverage bit on depth pass.
        zpass = GL_INVERT;
    } else if (renderPass.isPassMasked) {
        stencilMask |= 127;
        zpass = GL_INCR;
    }

    if (stencilMask != 0) {
        glStencilMask(tracksCoverage ? static_cast<GLuint>(renderPass.stencilWriteMask) : 0xFF);
        glStencilFunc(GL_EQUAL, validTarget, stencilMask);
        glStencilOp(GL_KEEP, GL_KEEP, zpass);
    }
}

void BaseGraphicsObjectOpenGl::setElevationPolygonOffset(bool enabled, float factor, float units) {
    if (enabled) {
        glEnable(GL_POLYGON_OFFSET_FILL);
        glPolygonOffset(factor, units);
    } else {
        glDisable(GL_POLYGON_OFFSET_FILL);
    }
}
