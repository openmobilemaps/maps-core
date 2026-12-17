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

#include "ColorPolygonGroup2dShaderOpenGl.h"

// Shares extrusion projection and lighting, but compiles its own pattern program
// and uses the larger style buffer only for patterned layers.
class PolygonExtrusionPatternGroupShaderOpenGl final : public ColorPolygonGroup2dShaderOpenGl {
public:
    explicit PolygonExtrusionPatternGroupShaderOpenGl(bool unitSphere)
        : ColorPolygonGroup2dShaderOpenGl(false, unitSphere, true, true) {}
};
