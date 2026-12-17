# Line terrain displacement

`DISPLACED_LINE_SUBDIVISION_FACTOR` in
[TessellationSettings.h](../shared/src/graphics/TessellationSettings.h) controls
line mesh density while DEM height displacement is in use. It can also be
overridden with a C++ compiler definition. The default is `1`, and supported
values are `0` through `6`.

Edges spanning the stroke are split until their line-side interval is at most
`2 / 2^factor`. `1` targets two segments across a straight stroke (`2` targets
four), while lengthwise edges keep their existing density. `0` disables the additional
refinement. Ordinary 2D lines
and 3D lines without DEM displacement retain their existing meshes. Original
lengthwise subdivision at DEM resolution remains in place.
Cap and join edges also refine when their extrusion directions span more than
the target interval, including rim vertices with the same line-side value.

Standalone `LineLayer` lines use the loaded CPU elevation grids. The refined
vertices sample terrain after applying perspective width, blur and line offset;
their supplied altitude remains an offset above terrain. Interior vertices,
edges, joins and caps sample their own positions. Camera changes refresh the
displaced vertex positions; an unchanged camera and terrain reuse the mesh.
The centerline draping path remains available until a valid camera viewport is
available and when the factor is zero.

3D vector-tile lines prepare and cache a refined mesh on the tile worker,
including tiles loaded before an elevation provider is attached. This adds
preparation and cache storage for 3D tiles without terrain, while drawing still
uses the ordinary mesh until displacement is enabled. Elevation updates refresh
the map-wide height field; they never tessellate lines on the graphics queue or
rebuild them for a finer DEM. Width refinement preserves the existing
lengthwise density: 32 segments per tile's extent when terrain is already
attached at load time, or 2 otherwise. Displacement eligibility uses that actual
density when terrain is attached later.
Both Metal and OpenGL sample the shared terrain height field at each extruded vertex's position.
Disabling displacement restores the ordinary mesh. Refined and ordinary meshes
use separate geometry cache keys.

Tile preparation reuses the CPU base mesh for refinement instead of converting
and tessellating the same lines twice. Subdivision uses flat edge lookup tables
and fixed scratch storage for width rows; it preserves the same vertices,
indices and draw order. These are CPU preparation optimizations, not reductions
in subdivision or terrain sampling. The synthetic `[line-width-benchmark]`
shared C++ test separates base mesh construction from width refinement; it does
not measure network loading or device frame rate.

Vertical style lines bypass width refinement and sample terrain only at their
centerline; see [vertical line ribbons](vertical-lines.md).

The requested factor applies to the complete horizontal mesh, including dense road networks,
caps and joins. Mesh size does not reduce or skip the requested width refinement.

Higher factors increase vertex/index memory and sampling cost. Standalone
lines also upload new vertex positions when the camera changes. Sampling uses
only loaded terrain; it does not request extra DEM tiles. Standalone lines
preserve their supplied altitude where terrain coverage is missing; vector
lines use the finest covered field level, blending towards coarser coverage near its edge.
Very wide strokes over sharp ridges require more width subdivisions than thin
strokes; low factors can leave triangles below the rendered terrain between
samples. The terrain mesh must also be dense enough to represent the DEM.
