/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#include "ShaderFactoryOpenGl.h"
#include "TerrainHeightFieldBlitShaderOpenGl.h"
#include "AlphaShaderOpenGl.h"
#include "ColorCircleShaderOpenGl.h"
#include "ColorLineGroup2dShaderOpenGl.h"
#include "ColorPolygonGroup2dShaderOpenGl.h"
#include "PolygonPatternGroup2dShaderOpenGl.h"
#include "PolygonExtrusionPatternGroupShaderOpenGl.h"
#include "ColorShaderOpenGl.h"
#include "TextShaderOpenGl.h"
#include "TextInstancedShaderOpenGl.h"
#include "RasterShaderOpenGl.h"
#include "StretchShaderOpenGl.h"
#include "AlphaInstancedShaderOpenGl.h"
#include "StretchInstancedShaderOpenGl.h"
#include "IcosahedronColorShaderOpenGl.h"
#include "MeshLitShaderOpenGl.h"
#include "SphereEffectShaderOpenGl.h"
#include "SkySphereShaderOpenGl.h"
#include "TessellatedRasterShaderOpenGl.h"
#include "TessellatedDisplacedRasterShaderOpenGl.h"
#include "TessellatedColorShaderOpenGl.h"
#include "ElevationInterpolationShaderOpenGl.h"

std::shared_ptr<AlphaShaderInterface> ShaderFactoryOpenGl::createAlphaShader() {
    return std::make_shared<AlphaShaderOpenGl>(false);
}

std::shared_ptr<AlphaShaderInterface> ShaderFactoryOpenGl::createUnitSphereAlphaShader() {
    return std::make_shared<AlphaShaderOpenGl>(true);
}

std::shared_ptr<AlphaInstancedShaderInterface> ShaderFactoryOpenGl::createAlphaInstancedShader() {
    return std::make_shared<AlphaInstancedShaderOpenGl>(false);
}

std::shared_ptr<AlphaInstancedShaderInterface> ShaderFactoryOpenGl::createUnitSphereAlphaInstancedShader() {
    return std::make_shared<AlphaInstancedShaderOpenGl>(true);
}

std::shared_ptr<RasterShaderInterface> ShaderFactoryOpenGl::createRasterShader() {
    return std::make_shared<RasterShaderOpenGl>(false, false, true);
}

std::shared_ptr<RasterShaderInterface> ShaderFactoryOpenGl::createUnitSphereRasterShader() {
    return std::make_shared<RasterShaderOpenGl>(true, false, true);
}

std::shared_ptr<RasterShaderInterface> ShaderFactoryOpenGl::createQuadTessellatedShader() {
    return std::make_shared<TessellatedRasterShaderOpenGl>(true, false, true);
}

std::shared_ptr<RasterShaderInterface> ShaderFactoryOpenGl::createQuadTessellatedDisplacedShader() {
    return std::make_shared<TessellatedDisplacedRasterShaderOpenGl>(true);
}

std::shared_ptr<ColorShaderInterface> ShaderFactoryOpenGl::createQuadTessellatedDisplacedColorShader() {
    return std::make_shared<TessellatedColorShaderOpenGl>(true, true);
}

std::shared_ptr<RasterShaderInterface> ShaderFactoryOpenGl::createRasterSamplingVisualizationShader() {
    return std::make_shared<RasterShaderOpenGl>(false, true, true);
}

std::shared_ptr<RasterShaderInterface> ShaderFactoryOpenGl::createUnitSphereRasterSamplingVisualizationShader() {
    return std::make_shared<RasterShaderOpenGl>(true, true, true);
}

std::shared_ptr<RasterShaderInterface> ShaderFactoryOpenGl::createQuadTessellatedSamplingVisualizationShader() {
    return std::make_shared<TessellatedRasterShaderOpenGl>(true, true, true);
}

std::shared_ptr<RasterShaderInterface> ShaderFactoryOpenGl::createQuadTessellatedDisplacedSamplingVisualizationShader() {
    return std::make_shared<TessellatedDisplacedRasterShaderOpenGl>(true, true);
}

std::shared_ptr<LineGroupShaderInterface> ShaderFactoryOpenGl::createLineGroupShader() {
    return std::make_shared<ColorLineGroup2dShaderOpenGl>(false, false);
}

std::shared_ptr<LineGroupShaderInterface> ShaderFactoryOpenGl::createUnitSphereLineGroupShader() {
    return std::make_shared<ColorLineGroup2dShaderOpenGl>(true, false);
}

std::shared_ptr<LineGroupShaderInterface> ShaderFactoryOpenGl::createSimpleLineGroupShader() {
    return std::make_shared<ColorLineGroup2dShaderOpenGl>(false, true);
}

std::shared_ptr<LineGroupShaderInterface> ShaderFactoryOpenGl::createUnitSphereSimpleLineGroupShader() {
    return std::make_shared<ColorLineGroup2dShaderOpenGl>(true, true);
}

std::shared_ptr<ColorShaderInterface> ShaderFactoryOpenGl::createColorShader() {
    return std::make_shared<ColorShaderOpenGl>(false);
}

std::shared_ptr<ColorShaderInterface> ShaderFactoryOpenGl::createUnitSphereColorShader() {
    return std::make_shared<ColorShaderOpenGl>(true);
}

std::shared_ptr<ColorShaderInterface> ShaderFactoryOpenGl::createPolygonTessellatedShader(bool projectOntoUnitSphere) {
    return std::make_shared<TessellatedColorShaderOpenGl>(projectOntoUnitSphere);
}

std::shared_ptr<ColorCircleShaderInterface> ShaderFactoryOpenGl::createColorCircleShader() {
    return std::make_shared<ColorCircleShaderOpenGl>(false);
}

std::shared_ptr<ColorCircleShaderInterface> ShaderFactoryOpenGl::createUnitSphereColorCircleShader() {
    return std::make_shared<ColorCircleShaderOpenGl>(true);
}

std::shared_ptr<PolygonGroupShaderInterface>
ShaderFactoryOpenGl::createPolygonGroupShader(bool isStriped, bool projectOntoUnitSphere) {
    return std::make_shared<ColorPolygonGroup2dShaderOpenGl>(isStriped, projectOntoUnitSphere);
}

std::shared_ptr<PolygonGroupShaderInterface>
ShaderFactoryOpenGl::createPolygonExtrusionGroupShader(bool unitSphere) {
    return std::make_shared<ColorPolygonGroup2dShaderOpenGl>(false, unitSphere, true);
}

std::shared_ptr<PolygonGroupShaderInterface>
ShaderFactoryOpenGl::createPolygonExtrusionPatternGroupShader(bool unitSphere) {
    return std::make_shared<PolygonExtrusionPatternGroupShaderOpenGl>(unitSphere);
}

std::shared_ptr<PolygonPatternGroupShaderInterface>
ShaderFactoryOpenGl::createPolygonPatternGroupShader(bool fadeInPattern, bool projectOntoUnitSphere) {
    return std::make_shared<PolygonPatternGroup2dShaderOpenGl>(fadeInPattern, projectOntoUnitSphere);
}

std::shared_ptr<TextShaderInterface> ShaderFactoryOpenGl::createTextShader() {
    return std::make_shared<TextShaderOpenGl>();
}

std::shared_ptr<TextInstancedShaderInterface> ShaderFactoryOpenGl::createTextInstancedShader() {
    return std::make_shared<TextInstancedShaderOpenGl>(false);
}

std::shared_ptr<TextInstancedShaderInterface> ShaderFactoryOpenGl::createUnitSphereTextInstancedShader() {
    return std::make_shared<TextInstancedShaderOpenGl>(true);
}

std::shared_ptr<StretchShaderInterface> ShaderFactoryOpenGl::createStretchShader() {
    return std::make_shared<StretchShaderOpenGl>();
}

std::shared_ptr<StretchInstancedShaderInterface> ShaderFactoryOpenGl::createStretchInstancedShader(bool unitSphere) {
    return std::make_shared<StretchInstancedShaderOpenGl>(unitSphere);
}

std::shared_ptr<ColorShaderInterface> ShaderFactoryOpenGl::createIcosahedronColorShader() {
    return std::make_shared<IcosahedronColorShaderOpenGl>();
}

std::shared_ptr<MeshLitShaderInterface> ShaderFactoryOpenGl::createMeshLitShader() {
    return std::make_shared<MeshLitShaderOpenGl>();
}

std::shared_ptr<SphereEffectShaderInterface> ShaderFactoryOpenGl::createSphereEffectShader() {
    return std::make_shared<SphereEffectShaderOpenGl>();
}

std::shared_ptr<SkySphereShaderInterface> ShaderFactoryOpenGl::createSkySphereShader() {
    return std::make_shared<SkySphereShaderOpenGl>();
}

std::shared_ptr<SkySphereShaderInterface> ShaderFactoryOpenGl::createSkySphereLocalShader() {
    return std::make_shared<SkySphereShaderOpenGl>(true);
}

std::shared_ptr<ElevationInterpolationShaderInterface> ShaderFactoryOpenGl::createElevationInterpolationShader() {
    return std::make_shared<ElevationInterpolationShaderOpenGl>();
}

std::shared_ptr<TerrainHeightFieldBlitShaderInterface> ShaderFactoryOpenGl::createTerrainHeightFieldBlitShader() {
    return std::make_shared<TerrainHeightFieldBlitShaderOpenGl>();
}
