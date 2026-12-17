// Compile the public line headers using only MapCore's exported include paths.
// Satellite modules must not need private vector-tile parsing dependencies.
#include "Line2dLayerObject.h"
#include "LineTerrainMesh.h"

static_assert(sizeof(LineTerrainView) > 0);

// Instantiate refinement for every vertex layout so CI compiles the dimension
// branches with its toolchain, including the 2D layouts' absent third component.
template void LineGeometryBuilder::subdivide(LineGeometryBuilder::Mesh<SimpleLineVertex> &, const Vec3D &, int, double);
template void LineGeometryBuilder::subdivide(LineGeometryBuilder::Mesh<SimpleLineVertex3d> &, const Vec3D &, int, double);
template void LineGeometryBuilder::subdivide(LineGeometryBuilder::Mesh<PackedLineVertex> &, const Vec3D &, int, double);
template void LineGeometryBuilder::subdivide(LineGeometryBuilder::Mesh<PackedLineVertex3d> &, const Vec3D &, int, double);
