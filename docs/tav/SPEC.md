# TAV — tile availability format

Version 1 (`TAV1`)

A TAV file states which tiles a tile source actually has, and nothing else. It exists so that a
client can answer *"is there a tile here, and how deep does detail go"* before requesting anything,
for sources whose coverage is neither a rectangle nor uniform in depth.

It is a sidecar file. It says nothing about where tile bytes live or how to fetch them — the source
keeps whatever URL template or archive format it already uses.

## Why a separate file

A tile index such as a PMTiles directory can answer the same question, but availability is not what
it is built for. Measured over the 439 archives of the Mapterhorn global terrain set — 132,770,648
tiles across z0–z18:

| | size |
|---|---:|
| PMTiles root + leaf directories | 272.8 MiB |
| TAV | 80.8 KiB (36.6 KiB gzipped) |

Two thirds of those directories are per-tile `length` and `offset` fields — where a tile's bytes
are, which tile selection never asks. The remaining columns still cost one entry per tile, because
adjacent tiles have unrelated byte layouts and cannot share one. Availability has no such
constraint: it is coherent over large areas, so a quadtree collapses it. The same 132.8 M tiles
become 116,649 nodes.

A rectangle list is the other obvious option and is much smaller still, but it cannot describe
coastlines. For the same data set, 141 rectangles fitted to the published regions claim
367,116,288 tiles exist where only 71,338,208 do — 80.6% of the claimed tiles would be requested
and 404.

## Wire format

All multi-byte reasoning is on a bit stream, most significant bit of each byte first. There is no
alignment or padding between fields; trailing bits in the final byte are ignored.

### Header, 12 bytes

| offset | size | field | notes |
|---|---|---|---|
| 0 | 4 | magic | ASCII `TAV1` |
| 4 | 1 | `minZoom` | u8, shallowest zoom the source publishes |
| 5 | 1 | `maxZoom` | u8, deepest zoom reached anywhere |
| 6 | 1 | `flags` | MUST be 0 |
| 7 | 1 | reserved | MUST be 0 |
| 8 | 4 | `crs` | i32 little endian, the tile scheme the file describes |

A reader MUST reject a file whose `flags` or reserved byte is not 0. They mean nothing today, and
refusing them is what lets them mean something later: a reader that ignored an unknown flag would
answer confidently from a file it only half understood.

`maxZoom` MUST be ≤ 30 and ≥ `minZoom`. A reader MUST reject a file failing either check, and MUST
reject a file whose magic does not match.

`crs` MUST NOT be 0: every file states the tile scheme it was built from.

`minZoom` and `maxZoom` are advisory bounds for the reader; the tree is authoritative.

### Body

A depth-first walk of the tile pyramid starting at the root tile z0/0/0. Each node is a 2-bit code,
optionally followed by a payload:

| code | meaning | payload | children follow |
|---|---|---|---|
| `00` | this subtree is entirely absent | — | no |
| `01` | present from this level down to level `M` | 5-bit `M` | no |
| `10` | mixed: this tile is present, its subtree is not uniform | — | yes, 4 |
| `11` | reserved | — | — |

A reader MUST reject a file containing `11`.

Children of a node at z/x/y are emitted in this order:

```
(2x,   2y  )   (2x+1, 2y  )
(2x,   2y+1)   (2x+1, 2y+1)
```

that is, index `((y & 1) << 1) | (x & 1)` of the child coordinates.

`01` means every tile in this subtree exists, at every level from the node's own down to `M`
inclusive, and none below. `M` MUST be ≥ the node's own level and ≤ `maxZoom`, and a reader MUST
reject a file breaking either: below the node's level would be a second way of writing `00`, and
past `maxZoom` would contradict the header.

`10` means the tile at this node exists and its four children must be read to say more.

`00` means neither this tile nor anything under it exists.

### The depth payload is not optional

An earlier draft let `01` mean "present down to the file's global `maxZoom`". That collapses well
only when every covered area has the same depth. Take the common shape — the world to z13, a few
regions to z17 — and no node outside those regions can be uniform any more, because its z14–z17
descendants are missing. Every node down to z13 becomes `10` and emits four children:

| | count |
|---|---:|
| mixed nodes, z0–z12 | 22,369,621 |
| mixed nodes at z13 | 67,108,864 |
| emitted nodes | 357,913,941 |
| at 2 bits per node | 85.3 MiB |

Worse than the directories it replaces. With the per-node depth, "the world to z13" is a handful of
nodes and the same file is a few KiB. Cost then scales with the *perimeter* of the deep regions
rather than their area.

## Lookup

To decide whether a tile z/x/y exists:

1. Reject immediately if `z > maxZoom`, or if x or y fall outside `0 .. 2^z - 1`.
2. Start at the root node with `level = 0`.
3. Read the node's code.
   - `00` → the tile does not exist.
   - `01` with depth `M` → the tile exists if and only if `z <= M`.
   - `10` → if `level == z` the tile exists. Otherwise descend into child
     `((y >> (z - level - 1)) & 1) << 1 | ((x >> (z - level - 1)) & 1)`, increment `level`, repeat.

The walk visits at most `z + 1` nodes.

The same walk answers "what is the deepest level covering this point": it is the `M` of the `01`
node the walk lands on. A renderer that has to pick a fallback level when the target level is
missing gets both answers from one traversal. Where the walk ends on a `10` node instead — which
only happens for a query tile shallower than the depth at which coverage stops varying — the deepest
level is the largest `M` in the subtree below it, and takes a walk of that subtree to find.

A reader that stores the tree as a flat array of nodes during parsing — each node holding the index
of the first of its four consecutive children — makes each lookup a pointer chase of `z` steps with
no bit scanning at all. That is what `TavIndex` does.

## What the format cannot say

A node claims presence from its own level *down* to `M`. There is no way to spell "absent here, but
present below me": every present tile's ancestors are present too, necessarily.

That matters for a source that starts deeper than z0 — a regional extract published from z8, say.
Its file has to claim the z0–z7 tiles above the data, and a writer should claim only the ancestor
chain above what exists rather than the whole world at those levels, so the over-claim stays a
handful of tiles. `minZoom` in the header records where the real data starts, for a reader that
wants to tell the two apart. Tile selection driven by a style does not need to: the source's own
`minzoom` already keeps it from asking.

The same applies to a source with a gap in the middle — z0–z3 and z10–z14, nothing between. The
zooms in the gap have to be claimed for the deep ones to be reachable at all.

## Coordinates

Tile coordinates are the source's own tile scheme, and `crs` in the header names it — the same
integer the map SDK's `CoordinateSystemIdentifiers` uses, so `3857` for web mercator and `4326` for
WGS84.

A consumer MUST compare `crs` against the scheme of the layer it is answering for, and refuse the
file when they differ. The same x/y/zoom refer to different ground under a different scheme, so a
mismatched file answers every question wrongly and nothing downstream can tell.

The format itself only requires that the scheme be a quadtree with a single root: one tile at z0,
and `2^z` by `2^z` tiles at every level below. Web mercator is that. So is EPSG:4326 as this SDK
tiles it, where z0 is one tile spanning the whole coordinate system and each level halves it in
both directions — the tiles are twice as wide as they are tall in ground units, which the format
neither knows nor cares about.

A scheme with more than one root tile at z0 — OGC's WorldCRS84Quad, with its two side by side —
cannot be described by one file as it stands. That would need either a tile per root or a zoom
numbering offset by one, and neither is defined here.

## Compression

Serve the file gzipped. It compresses well — the Mapterhorn file goes from 80.8 KiB to 36.6 KiB —
and every HTTP stack handles it. The format itself defines no internal compression.

## Referencing one from a style

A source in a style JSON points at its availability file with `availabilityUrl`:

```json
"sources": {
  "terrain": {
    "type": "raster",
    "tiles": ["https://tiles.mapterhorn.com/{z}/{x}/{y}.webp"],
    "minzoom": 0,
    "maxzoom": 18,
    "availabilityUrl": "https://example.org/mapterhorn.tav"
  }
}
```

The URL is resolved through the layer's loaders, so any scheme those loaders accept works, including
a scheme an application defines for files it ships itself.

`maxzoom` should be the deepest zoom the source reaches *anywhere*, because it sets how deep tile
selection is allowed to look. The TAV file then decides, per tile, what actually exists.

When a source carries both `availabilityUrl` and the rectangle-based `availability` list, the TAV
file wins and the rectangles are ignored — the two disagree by design, since rectangles
over-declare and a TAV file is exact. If the file fails to load the source keeps working: tile
availability falls back to being discovered by request, as it is for any source that declares
nothing.

## Generating one

The input is the set of tiles a source has. Build the quadtree bottom-up:

1. At `maxZoom`, every present tile is uniform with depth `maxZoom`.
2. At each shallower level, a present tile is uniform with depth `D` when all four of its children
   are uniform with the same depth `D`; uniform with depth equal to its own level when it has no
   present children; and mixed otherwise.
3. Emit depth-first from the root.

Coverage produced by a quadtree process — "emit a tile if this quadrant has any data, then recurse"
— collapses extremely well, which is why the Mapterhorn file is as small as it is. Coverage from a
hand-drawn boundary or a per-city extract branches far more. A dense bitmap of one bit per tile is
the fallback worst case; measure before assuming a size.

[`tools/pmtiles_to_tav.py`](tools/pmtiles_to_tav.py) does this for PMTiles archives, one or many at a time.

## Conformance

This file is a whole TAV file, sixteen bytes:

```
54 41 56 31 00 05 00 00  11 0F 00 00  91 25 11 00
```

It describes the world at z0, three of its four z1 quadrants going down to z2, the north-east one
going to z5, and the south-west one holding nothing at all:

| field | value |
|---|---|
| `TAV1`, `minZoom` 0, `maxZoom` 5, flags and reserved 0 | `54 41 56 31 00 05 00 00` |
| `crs` 3857, little endian | `11 0F 00 00` |
| root, `10` mixed | `1 0` |
| z1 (0,0), `01` depth 2 | `0 1 0 0 0 1 0` |
| z1 (1,0), `01` depth 5 | `0 1 0 0 1 0 1` |
| z1 (0,1), `00` absent | `0 0` |
| z1 (1,1), `01` depth 2 | `0 1 0 0 0 1 0` |
| padding to a byte boundary | `0 0 0 0 0 0 0` |

It holds 352 tiles, in web mercator. A reader must answer: z0/0/0 yes, z2/3/3 yes, z5/31/7 yes,
z5/0/0 no, z1/0/1 no, z2/0/2 no. The reader in maps-core and the Python codec both write exactly
these bytes and assert these answers, which is what keeps them describing the same format.

## Implementations

| | |
|---|---|
| `maps-core/shared/public/TavIndex.h` | the reader the map SDK uses, wired into vector layer parsing so a source naming an `availabilityUrl` gets its answers from the file |
| [`tools/tav.py`](tools/tav.py) | the Python codec, reader and writer |

Both are checked against the conformance vector above.
