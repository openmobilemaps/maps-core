#!/usr/bin/env python3
"""Reference codec for the TAV tile availability format, version 1.

The format is specified in ../SPEC.md. This module is both the Python reference
implementation and the encoder used by pmtiles_to_tav.py.

    from tav import TavTree, TavIndex

    tree = TavTree()
    tree.add_tile(3, 4, 2)              # this one tile exists
    tree.add_subtree(2, 1, 1, 7)        # every z7 tile under z2/1/1 exists
    data = tree.encode()

    index = TavIndex.parse(data)
    index.is_available(4, 2, 3)         # -> True
    index.deepest_zoom_at(4, 2, 3)      # -> 3

Run `python3 tav.py --help` for the command line side: inspecting a file,
looking a tile up, and a self test.
"""

from __future__ import annotations

import argparse
import gzip
import sys
from typing import Iterable, List, Optional, Tuple

MAGIC = b"TAV1"
HEADER_SIZE = 12

# Coordinate system identifiers, matching the map SDK's CoordinateSystemIdentifiers.
CRS_EPSG3857 = 3857
CRS_EPSG4326 = 4326

#: The deepest zoom the header may declare. The per-node depth is 5 bits, so 31
#: is what the encoding could hold; the format stops one short of that.
MAX_ZOOM = 30

CODE_ABSENT = 0b00
CODE_LEAF = 0b01
CODE_MIXED = 0b10
CODE_RESERVED = 0b11


class TavError(Exception):
    """Raised when bytes are not a well formed TAV file."""


# --------------------------------------------------------------------------
# bit plumbing
# --------------------------------------------------------------------------


class BitWriter:
    """Most significant bit first, no padding between fields."""

    def __init__(self) -> None:
        self._out = bytearray()
        self._bit = 0  # how many bits of the last byte are used

    def write(self, value: int, bits: int) -> None:
        for i in range(bits - 1, -1, -1):
            if self._bit == 0:
                self._out.append(0)
            self._out[-1] |= ((value >> i) & 1) << (7 - self._bit)
            self._bit = (self._bit + 1) & 7

    def bytes(self) -> bytes:
        return bytes(self._out)


class BitReader:
    """Refuses to run off the end of the buffer rather than reading garbage."""

    def __init__(self, data: bytes) -> None:
        self._data = data
        self._bits = len(data) * 8
        self._pos = 0

    def read(self, bits: int) -> int:
        if self._pos + bits > self._bits:
            raise TavError("truncated node stream")
        value = 0
        for _ in range(bits):
            byte = self._data[self._pos >> 3]
            value = (value << 1) | ((byte >> (7 - (self._pos & 7))) & 1)
            self._pos += 1
        return value


# --------------------------------------------------------------------------
# reading
# --------------------------------------------------------------------------


class TavIndex:
    """A parsed TAV file: the quadtree of which tiles a source has.

    Nodes are kept in a flat array, each holding the index of the first of its
    four consecutive children, so a lookup is a pointer chase of `zoom` steps
    with no bit scanning.
    """

    __slots__ = ("_first_child", "_depth", "min_zoom", "max_zoom", "crs")

    def __init__(
        self, first_child: List[int], depth: List[int], min_zoom: int, max_zoom: int, crs: int
    ) -> None:
        self._first_child = first_child
        self._depth = depth
        self.min_zoom = min_zoom
        self.max_zoom = max_zoom
        self.crs = crs

    @classmethod
    def parse(cls, data: bytes) -> "TavIndex":
        """Parses a TAV file, raising TavError on anything it cannot trust."""
        if len(data) < HEADER_SIZE or data[:4] != MAGIC:
            raise TavError("not a TAV1 file")
        min_zoom = data[4]
        max_zoom = data[5]
        # flags and reserved carry no meaning yet; refusing anything else is what lets them gain one
        if data[6] != 0 or data[7] != 0:
            raise TavError("flags and reserved must be zero")
        if max_zoom > MAX_ZOOM or min_zoom > max_zoom:
            raise TavError(f"implausible zoom range {min_zoom}..{max_zoom}")
        crs = int.from_bytes(data[8:12], "little", signed=True)
        if crs == 0:
            raise TavError("the file does not say which tile scheme it describes")

        reader = BitReader(data[HEADER_SIZE:])
        first_child: List[int] = [-1]
        depth: List[int] = [-1]

        # Depth first, each node written into a slot its parent reserved, so a
        # node's four children stay consecutive even though their own subtrees
        # are appended in between.
        # slot, children done, first child, level
        stack: List[Tuple[int, int, int, int]] = [(0, -1, -1, 0)]
        while stack:
            slot, done, base, level = stack.pop()
            if done >= 0:
                if done == 4:
                    continue
                stack.append((slot, done + 1, base, level))
                stack.append((base + done, -1, -1, level + 1))
                continue

            code = reader.read(2)
            if code == CODE_ABSENT:
                first_child[slot] = -1
                depth[slot] = -1
            elif code == CODE_LEAF:
                m = reader.read(5)
                # A leaf claims presence from its own level down to m, so anything above the node
                # is the only thing it can mean: below would be a second way of writing an absent
                # subtree, and past max_zoom would contradict the header.
                if m < level or m > max_zoom:
                    raise TavError(f"leaf at level {level} claims depth {m}")
                first_child[slot] = -1
                depth[slot] = m
            elif code == CODE_MIXED:
                base = len(first_child)
                first_child.extend([-1] * 4)
                depth.extend([-1] * 4)
                first_child[slot] = base
                depth[slot] = -1
                stack.append((slot, 0, base, level))
            else:
                raise TavError("reserved node code 11")

        return cls(first_child, depth, min_zoom, max_zoom, crs)

    def is_available(self, x: int, y: int, zoom: int) -> bool:
        """Does the source have this tile? Coordinates are the source's own.

        A pointer chase of at most `zoom` steps.
        """
        node = self._locate(x, y, zoom)
        if node < 0:
            return False
        # A node with children is a tile that exists, with more below it; a
        # childless one is a uniform subtree, present down to its depth.
        return self._first_child[node] >= 0 or self._depth[node] >= zoom

    def deepest_zoom_at(self, x: int, y: int, zoom: int) -> int:
        """Deepest zoom the source reaches anywhere inside this tile, -1 if it has nothing.

        A renderer that has to pick a fallback level gets this out of the same
        walk as `is_available`, as long as the walk lands on a uniform node —
        which it does for any tile at or below the depth where coverage stops
        varying. Where it lands on a mixed node this has to sum up the subtree
        below it, so keep the query tile small if the answer is on a hot path.
        """
        node = self._locate(x, y, zoom)
        if node < 0:
            return -1
        if self._first_child[node] < 0:
            return self._depth[node]
        return self._deepest_below(node, zoom)

    def _locate(self, x: int, y: int, zoom: int) -> int:
        """Index of the node the walk for this tile lands on, or -1."""
        if zoom < 0 or zoom > self.max_zoom:
            return -1
        side = 1 << zoom
        if not (0 <= x < side and 0 <= y < side):
            return -1

        index = 0
        for level in range(zoom):
            child = self._first_child[index]
            if child < 0:
                return index if self._depth[index] >= 0 else -1
            shift = zoom - level - 1
            index = child + ((((y >> shift) & 1) << 1) | ((x >> shift) & 1))
        return index if self._first_child[index] >= 0 or self._depth[index] >= 0 else -1

    def _deepest_below(self, index: int, level: int) -> int:
        deepest = level
        stack = [(index, level)]
        while stack:
            node, node_level = stack.pop()
            child = self._first_child[node]
            if child < 0:
                deepest = max(deepest, self._depth[node])
            else:
                stack.extend((child + i, node_level + 1) for i in range(4))
        return deepest

    @property
    def node_count(self) -> int:
        return len(self._first_child)

    def tile_count(self) -> int:
        """How many tiles the file says exist. Walks nodes, not tiles."""
        total = 0
        stack = [(0, 0)]
        while stack:
            node, level = stack.pop()
            child = self._first_child[node]
            if child < 0:
                depth = self._depth[node]
                if depth >= 0:
                    total += sum(1 << (2 * (zoom - level)) for zoom in range(level, depth + 1))
                continue
            total += 1
            stack.extend((child + i, level + 1) for i in range(4))
        return total

    def tiles(self) -> Iterable[Tuple[int, int, int]]:
        """Every present tile as (zoom, x, y). Only sane for small files."""
        stack = [(0, 0, 0, 0)]  # node, level, x, y
        while stack:
            node, level, x, y = stack.pop()
            child = self._first_child[node]
            if child < 0:
                depth = self._depth[node]
                if depth < 0:
                    continue
                for zoom in range(level, depth + 1):
                    span = 1 << (zoom - level)
                    for dy in range(span):
                        for dx in range(span):
                            yield zoom, x * span + dx, y * span + dy
                continue
            yield level, x, y
            for i in range(4):
                stack.append((child + i, level + 1, x * 2 + (i & 1), y * 2 + (i >> 1)))


# --------------------------------------------------------------------------
# writing
# --------------------------------------------------------------------------


class _Node:
    __slots__ = ("children", "mask", "full", "deepest")

    def __init__(self) -> None:
        self.children: Optional[List[Optional["_Node"]]] = None
        self.mask = 0  # zooms this node declares fully covered under itself
        self.full = 0  # zooms fully covered under it, once children are folded in
        self.deepest = -1  # deepest zoom with any coverage in this subtree

    def child(self, i: int) -> "_Node":
        if self.children is None:
            self.children = [None, None, None, None]
        node = self.children[i]
        if node is None:
            node = _Node()
            self.children[i] = node
        return node


def _msb(mask: int) -> int:
    return mask.bit_length() - 1


def _contiguous_end(mask: int, level: int) -> int:
    """Deepest M with every zoom from `level` to M set in `mask`; level-1 if none."""
    end = level - 1
    while (mask >> (end + 1)) & 1:
        end += 1
    return end


class TavTree:
    """Builds a TAV file from statements about what a source has.

    Coverage goes in as subtrees rather than single tiles, because that is the
    shape the sources come in — a PMTiles run, a quadtree derived extract — and
    because feeding in 130 million individual tiles would not fit in memory.
    """

    def __init__(self) -> None:
        self._root = _Node()
        self.warnings: List[str] = []

    def add_subtree(self, level: int, x: int, y: int, covered_zoom: int) -> None:
        """States that every tile at `covered_zoom` below tile level/x/y exists.

        `covered_zoom` must be at or below `level`. Coverage of the zooms in
        between is a separate statement — pass them too, since TAV can only
        describe a source whose zooms run without gaps.
        """
        if level < 0 or covered_zoom < level:
            raise ValueError(f"covered zoom {covered_zoom} is above node zoom {level}")
        if covered_zoom > MAX_ZOOM:
            raise ValueError(f"zoom {covered_zoom} is deeper than the format allows ({MAX_ZOOM})")
        side = 1 << level
        if not (0 <= x < side and 0 <= y < side):
            raise ValueError(f"tile {level}/{x}/{y} is outside the pyramid")

        node = self._root
        for step in range(level):
            shift = level - step - 1
            node = node.child(((((y >> shift) & 1) << 1) | ((x >> shift) & 1)))
        node.mask |= 1 << covered_zoom

    def add_tile(self, zoom: int, x: int, y: int) -> None:
        """States that this one tile exists."""
        self.add_subtree(zoom, x, y, zoom)

    def add_pyramid(self, level: int, x: int, y: int, covered_zoom: int) -> None:
        """States that every tile from `level` down to `covered_zoom` below level/x/y exists."""
        for zoom in range(level, covered_zoom + 1):
            self.add_subtree(level, x, y, zoom)

    # -- analysis ----------------------------------------------------------

    def _analyze(self, node: _Node, level: int, inherited: int) -> None:
        below = ~((1 << level) - 1)
        effective = (inherited | node.mask) & below
        node.mask = effective
        if node.children is None:
            node.full = effective
            node.deepest = _msb(effective)
            return

        folded = ~0
        deepest = _msb(effective)
        for i in range(4):
            child = node.children[i]
            if child is None:
                # Nothing said about this quadrant beyond what covers all of us.
                folded &= effective
                continue
            self._analyze(child, level + 1, effective)
            folded &= child.full
            deepest = max(deepest, child.deepest)
        node.full = effective | folded
        node.deepest = deepest

    def _emit(self, node: Optional[_Node], level: int, inherited: int, writer: BitWriter) -> None:
        if node is None:
            full = inherited & ~((1 << level) - 1)
            deepest = _msb(full)
            children = None
        else:
            full = node.full
            deepest = node.deepest
            children = node.children

        if deepest < level or not (full >> level) & 1:
            if deepest >= level:
                self.warnings.append(
                    f"zoom {level} is missing above coverage at zoom {deepest}; "
                    "TAV cannot describe a hole above data, dropping the deeper zooms"
                )
            writer.write(CODE_ABSENT, 2)
            return

        end = _contiguous_end(full, level)
        if children is None or end >= deepest:
            if end < deepest:
                self.warnings.append(
                    f"zooms below {end} are not covered everywhere under zoom {level}, "
                    f"but zoom {deepest} has data; dropping the zooms past {end}"
                )
            writer.write(CODE_LEAF, 2)
            writer.write(end, 5)
            return

        writer.write(CODE_MIXED, 2)
        for i in range(4):
            self._emit(children[i], level + 1, node.mask, writer)

    def encode(
        self,
        min_zoom: Optional[int] = None,
        max_zoom: Optional[int] = None,
        crs: int = CRS_EPSG3857,
    ) -> bytes:
        """Serialises the tree. The zoom bounds default to what it actually holds.

        `crs` names the tile scheme the tiles were indexed in; a reader checks it against the
        layer it is asked about, since the same x/y/zoom mean different ground under another one.
        """
        self.warnings = []
        self._analyze(self._root, 0, 0)

        shallowest = self._shallowest()
        deepest = max(self._root.deepest, 0)
        if min_zoom is None:
            min_zoom = shallowest if shallowest >= 0 else 0
        if max_zoom is None:
            max_zoom = deepest
        if not 0 <= min_zoom <= max_zoom <= MAX_ZOOM:
            raise ValueError(f"implausible zoom range {min_zoom}..{max_zoom}")
        if crs == 0:
            raise ValueError("a file has to say which tile scheme it describes")

        writer = BitWriter()
        self._emit(self._root, 0, 0, writer)
        header = bytes([*MAGIC, min_zoom, max_zoom, 0, 0]) + int(crs).to_bytes(4, "little", signed=True)
        return header + writer.bytes()

    def _shallowest(self) -> int:
        best = -1
        stack = [self._root]
        while stack:
            node = stack.pop()
            if node.mask:
                low = (node.mask & -node.mask).bit_length() - 1
                best = low if best < 0 else min(best, low)
            if node.children:
                stack.extend(c for c in node.children if c is not None)
        return best


# --------------------------------------------------------------------------
# command line
# --------------------------------------------------------------------------


def _load(path: str) -> bytes:
    with open(path, "rb") as handle:
        data = handle.read()
    if data[:2] == b"\x1f\x8b":
        data = gzip.decompress(data)
    return data


def _cmd_info(args: argparse.Namespace) -> int:
    index = TavIndex.parse(_load(args.file))
    print(f"zoom range   {index.min_zoom}..{index.max_zoom}")
    print(f"nodes        {index.node_count}")
    print(f"tiles        {index.tile_count()}")
    if args.per_zoom:
        counts: dict = {}
        for zoom, _, _ in index.tiles():
            counts[zoom] = counts.get(zoom, 0) + 1
        for zoom in sorted(counts):
            print(f"  z{zoom:<9} {counts[zoom]}")
    return 0


def _cmd_lookup(args: argparse.Namespace) -> int:
    index = TavIndex.parse(_load(args.file))
    available = index.is_available(args.x, args.y, args.zoom)
    deepest = index.deepest_zoom_at(args.x, args.y, args.zoom)
    print(f"{args.zoom}/{args.x}/{args.y}: {'available' if available else 'not available'}")
    if deepest >= 0:
        print(f"deepest zoom here: {deepest}")
    return 0 if available else 1


def _cmd_self_test(_: argparse.Namespace) -> int:
    # The canonical vector from SPEC.md: three z1 quadrants to z2, the
    # north-east one to z5, the south-west one empty.
    tree = TavTree()
    tree.add_tile(0, 0, 0)
    tree.add_pyramid(1, 0, 0, 2)
    tree.add_pyramid(1, 1, 0, 5)
    tree.add_pyramid(1, 1, 1, 2)
    data = tree.encode(min_zoom=0, max_zoom=5, crs=CRS_EPSG3857)
    expected = "5441563100050000" "110f0000" "91251100"
    assert data.hex() == expected, f"{data.hex()} != {expected}"

    index = TavIndex.parse(data)
    assert index.is_available(0, 0, 0)
    assert index.is_available(3, 3, 2)
    assert index.is_available(31, 7, 5), "north-east goes to z5"
    assert not index.is_available(0, 0, 5), "north-west stops at z2"
    assert not index.is_available(0, 1, 1), "south-west is empty"
    assert not index.is_available(0, 2, 2), "south-west is empty at every zoom"
    assert index.deepest_zoom_at(1, 0, 1) == 5
    assert index.deepest_zoom_at(0, 0, 0) == 5
    assert index.deepest_zoom_at(0, 0, 1) == 2
    assert index.deepest_zoom_at(0, 1, 1) == -1

    # Round trip: every tile the index reports must come back out of a rebuild.
    rebuilt = TavTree()
    for zoom, x, y in index.tiles():
        rebuilt.add_tile(zoom, x, y)
    assert rebuilt.encode(min_zoom=0, max_zoom=5, crs=CRS_EPSG3857) == data

    print("self test passed")
    return 0


def main(argv: Optional[List[str]] = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    sub = parser.add_subparsers(dest="command", required=True)

    info = sub.add_parser("info", help="header and node count of a TAV file")
    info.add_argument("file")
    info.add_argument("--per-zoom", action="store_true", help="count tiles per zoom (enumerates every tile)")
    info.set_defaults(func=_cmd_info)

    lookup = sub.add_parser("lookup", help="ask whether one tile exists")
    lookup.add_argument("file")
    lookup.add_argument("zoom", type=int)
    lookup.add_argument("x", type=int)
    lookup.add_argument("y", type=int)
    lookup.set_defaults(func=_cmd_lookup)

    check = sub.add_parser("self-test", help="check this implementation against the spec vector")
    check.set_defaults(func=_cmd_self_test)

    args = parser.parse_args(argv)
    return args.func(args)


if __name__ == "__main__":
    sys.exit(main())
