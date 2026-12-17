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

#include "SphereSubdivision.h"

#define POLYGON_SUBDIVISION_FACTOR 4
// finer subdivision for polygons draped onto the displaced terrain (matches the terrain mesh density);
// same +2 margin as Tiled2dMapVectorRasterTile's subdivisionFactor/displacedSubdivisionFactor (3/5)
#define DISPLACED_POLYGON_SUBDIVISION_FACTOR 6
#define POLYGON_MASK_SUBDIVISION_FACTOR 4
// Limit vector masks to 64 segments; finer tiles are needed beyond this budget.
#define TERRAIN_MASK_MAX_SUBDIVISION_FACTOR 6
// Lengthwise density of terrain lines.
#define DISPLACED_LINE_MESH_SUBDIVISION_FACTOR 5

// Displaced lines: 2^factor segments across the stroke, preserving lengthwise density.
// 0 keeps the original mesh; 1 targets two segments across its width.
// Only used with DEM displacement.
#ifndef DISPLACED_LINE_SUBDIVISION_FACTOR
#define DISPLACED_LINE_SUBDIVISION_FACTOR 1
#endif
static_assert(DISPLACED_LINE_SUBDIVISION_FACTOR >= 0 && DISPLACED_LINE_SUBDIVISION_FACTOR <= 6,
              "Displaced line subdivision factor must be between 0 and 6");

#ifndef HARDWARE_TESSELLATION_SUPPORTED
    #if defined(__ANDROID__)
        #define HARDWARE_TESSELLATION_SUPPORTED 1
    #elif defined(__APPLE__)
        #include <TargetConditionals.h>
        #define HARDWARE_TESSELLATION_SUPPORTED !TARGET_OS_SIMULATOR
    #else
        #define HARDWARE_TESSELLATION_SUPPORTED 0
    #endif
#endif

// OpenGL wireframe overlay (set to 1 to enable).
#ifndef HARDWARE_TESSELLATION_WIREFRAME_OPENGL
    #define HARDWARE_TESSELLATION_WIREFRAME_OPENGL 0
#endif
// Metal wireframe overlay is controlled by Swift build settings in:
// maps-core/Package.swift (swiftSettings). Define HARDWARE_TESSELLATION_WIREFRAME_METAL.

#define RASTER_TILE_RENDER_OVERLAP_FACTOR 1.0 / 512.0

// Displaced tiles (Quad2dTessellatedDisplaced) subdivide into at most 2^5 segments per edge. A tile far
// coarser than the finest loaded DEM tiles cannot follow the terrain: its chords cut through ridges and
// valleys and, writing depth, hide finer draped geometry despite the draped depth tolerance. Such tiles are
// not draped (TerrainHeightField::isDraped, Tiled2dMapVectorBackgroundSubLayer). A tile is draped
// when its chords are shorter than DRAPED_TILE_MAX_CHORD_METERS (equator metres on the unit sphere, about
// a z11 tile) or at most DRAPED_TILE_CHORD_FACTOR times the chord of the finest DEM tiles.
#define DRAPED_TILE_MESH_SEGMENTS 32.0
#define DRAPED_TILE_MAX_CHORD_METERS 650.0
#define DRAPED_TILE_CHORD_FACTOR 4.0
// Raster tiles without a patch grid refine their fixed mesh up to 2^9 segments per edge (rendered through
// the terrain mesh, see TerrainMeshBuffers) before falling back to the sphere. This keeps sources capped
// at a low level, such as a z10 hillshade, draped over a finer DEM.
#define MAX_FIXED_MESH_SUBDIVISION_FACTOR 9

// Raster tiles draped over the terrain depth of a vector style's background pass the depth test this
// far behind that surface without writing depth themselves (RasterShaderInterface::setDrapedDepth). It
// covers the chord error of a z12 tile (300 m chords) against the finer background mesh.
#define DRAPED_RASTER_DEPTH_TOLERANCE_METERS 300.0f

// The terrain-following background of a vector style is the depth reference of the draped layers. Where
// its mesh differs from theirs (tiles coarser than the finest DEM tiles cannot share the patch grid,
// see Tiled2dMapVectorBackgroundSubLayer::updateTerrainTiles), a crest of the reference that is higher
// than the draped surface shows as a sliver at the silhouette: no draped fragment covers those pixels,
// whatever the depth tolerance. With the height field, the background is therefore drawn this many
// metres below the terrain, so it stays behind the draped layers at every silhouette.
#define DRAPED_REFERENCE_FLOOR_METERS 20.0

// Masks of displaced raster tiles use the tile mesh's segment count so both surfaces coincide.
#define DISPLACED_RASTER_MASK_SUBDIVISION_FACTOR 5
