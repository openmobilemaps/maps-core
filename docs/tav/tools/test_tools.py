#!/usr/bin/env python3
"""Tests for the Python codec and the PMTiles converter.

    python3 test_tools.py

The archive tests build real PMTiles archives with the reference `pmtiles`
package (`pip install pmtiles`) and then compare, tile by tile over the whole
pyramid, what the archive holds against what the TAV file answers. Without that
package installed they are skipped and the rest still runs.
"""

from __future__ import annotations

import os
import random
import sys
import tempfile
from typing import Iterable, List, Set, Tuple

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import pmtiles_to_tav as converter  # noqa: E402
from tav import CRS_EPSG3857, TavError, TavIndex, TavTree  # noqa: E402

Tile = Tuple[int, int, int]

failures: List[str] = []


def check(condition: bool, what: str) -> None:
    if not condition:
        failures.append(what)
        print(f"FAIL {what}")


# --------------------------------------------------------------------------
# the codec
# --------------------------------------------------------------------------


def test_spec_vector() -> None:
    """The vector in ../SPEC.md, which the C++ test in maps-core asserts too."""
    tree = TavTree()
    tree.add_tile(0, 0, 0)
    tree.add_pyramid(1, 0, 0, 2)
    tree.add_pyramid(1, 1, 0, 5)
    tree.add_pyramid(1, 1, 1, 2)
    data = tree.encode(min_zoom=0, max_zoom=5, crs=CRS_EPSG3857)
    check(
        data.hex() == "5441563100050000110f000091251100",
        f"spec vector mismatch, got {data.hex()}",
    )

    index = TavIndex.parse(data)
    check(index.min_zoom == 0 and index.max_zoom == 5, "header zoom range survives the round trip")
    check(index.node_count == 5, f"root plus four children, got {index.node_count}")
    check(index.is_available(0, 0, 0), "the root tile exists")
    check(index.is_available(31, 7, 5), "the north-east quadrant reaches z5")
    check(not index.is_available(0, 0, 5), "the north-west one stops at z2")
    check(not index.is_available(0, 1, 1), "the south-west one is empty")
    check(index.deepest_zoom_at(1, 0, 1) == 5, "deepest zoom in the north-east is 5")
    check(index.deepest_zoom_at(0, 1, 1) == -1, "deepest zoom where nothing exists is -1")
    # z0, two quadrants holding 1 + 4 tiles each, and one holding 1 + 4 + 16 + 64 + 256.
    check(index.tile_count() == 352, f"352 tiles in the vector, got {index.tile_count()}")
    check(index.tile_count() == len(list(index.tiles())), "the count matches an enumeration")


def test_rejects_broken_files() -> None:
    tree = TavTree()
    tree.add_pyramid(0, 0, 0, 4)
    good = bytearray(tree.encode())

    def rejects(data: bytes, why: str) -> None:
        try:
            TavIndex.parse(bytes(data))
        except TavError:
            return
        failures.append(why)
        print(f"FAIL {why}")

    bad_magic = bytearray(good)
    bad_magic[0] = ord("X")
    rejects(bad_magic, "a file with the wrong magic is rejected")
    rejects(good[:5], "a truncated header is rejected")

    deep = bytearray(good)
    deep[5] = 40
    rejects(deep, "a maxZoom past 30 is rejected")

    inverted = bytearray(good)
    inverted[4] = 6
    inverted[5] = 4
    rejects(inverted, "a minZoom past maxZoom is rejected")

    # 10 promises four children that never arrive, 11 is reserved.
    rejects(bytes(good[:8]) + b"\x80", "a body that ends mid-node is rejected")
    rejects(bytes(good[:8]) + b"\xc0", "the reserved node code is rejected")


def test_random_trees() -> None:
    """Build a random tile set, encode it, and check every tile in the pyramid."""
    rng = random.Random(11)
    for case in range(20):
        max_zoom = rng.randint(1, 6)
        tiles: Set[Tile] = set()
        for _ in range(rng.randint(1, 40)):
            zoom = rng.randint(0, max_zoom)
            side = 1 << zoom
            x, y = rng.randrange(side), rng.randrange(side)
            for level in range(zoom + 1):  # a tile implies its ancestors
                shift = zoom - level
                tiles.add((level, x >> shift, y >> shift))

        tree = TavTree()
        for zoom, x, y in tiles:
            tree.add_tile(zoom, x, y)
        index = TavIndex.parse(tree.encode())

        wrong = [
            (zoom, x, y)
            for zoom in range(max_zoom + 1)
            for x in range(1 << zoom)
            for y in range(1 << zoom)
            if index.is_available(x, y, zoom) != ((zoom, x, y) in tiles)
        ]
        check(not wrong, f"random tree {case}: {len(wrong)} tiles disagree, e.g. {wrong[:3]}")
        check(sorted(index.tiles()) == sorted(tiles), f"random tree {case} enumerates the same tiles")


def test_out_of_range() -> None:
    tree = TavTree()
    tree.add_pyramid(0, 0, 0, 3)
    index = TavIndex.parse(tree.encode())
    check(not index.is_available(-1, 0, 2), "negative x is not available")
    check(not index.is_available(0, -1, 2), "negative y is not available")
    check(not index.is_available(4, 0, 2), "x past the edge of z2 is not available")
    check(not index.is_available(0, 0, 4), "a zoom past maxZoom is not available")


# --------------------------------------------------------------------------
# the converter
# --------------------------------------------------------------------------


def test_tile_ids() -> None:
    check(converter.tile_id_of(0, 0, 0) == 0, "z0 is tile id 0")
    check(
        [converter.tile_id_of(1, *xy) for xy in ((0, 0), (0, 1), (1, 1), (1, 0))] == [1, 2, 3, 4],
        "z1 tile ids follow the Hilbert curve",
    )
    rng = random.Random(3)
    for zoom in range(1, 14):
        side = 1 << zoom
        for _ in range(100):
            x, y = rng.randrange(side), rng.randrange(side)
            position = converter.xy_to_hilbert(zoom, x, y)
            check(converter.hilbert_to_xy(zoom, position) == (x, y), "Hilbert round trip")
            check(
                converter.hilbert_to_xy(zoom - 1, position >> 2) == (x >> 1, y >> 1),
                "four consecutive ids on a multiple of four are one tile's children",
            )


def test_run_decomposition() -> None:
    coverage = converter.Coverage()
    for zoom in range(0, 4):
        base = ((1 << (2 * zoom)) - 1) // 3
        coverage.add_run(base, 1 << (2 * zoom))
    check(
        coverage.statements == {(0, 0, 0): 0b1111},
        f"whole zooms collapse onto the root, got {coverage.statements}",
    )


def _write_archive(path: str, tiles: Iterable[Tile], min_zoom: int, max_zoom: int, compression) -> None:
    from pmtiles.tile import Compression, TileType, zxy_to_tileid
    from pmtiles.writer import Writer

    with open(path, "wb") as handle:
        writer = Writer(handle)
        for zoom, x, y in sorted(tiles, key=lambda t: zxy_to_tileid(*t)):
            writer.write_tile(zxy_to_tileid(zoom, x, y), b"tile")
        writer.finalize(
            {
                "tile_type": TileType.PNG,
                "tile_compression": Compression.NONE,
                "min_zoom": min_zoom,
                "max_zoom": max_zoom,
                "min_lon_e7": -1800000000,
                "min_lat_e7": -850000000,
                "max_lon_e7": 1800000000,
                "max_lat_e7": 850000000,
                "center_zoom": min_zoom,
                "center_lon_e7": 0,
                "center_lat_e7": 0,
                "internal_compression": compression,
            },
            {"name": "test"},
        )


def _check_archive(label: str, tiles: Set[Tile], min_zoom: int, max_zoom: int, compression) -> None:
    with tempfile.TemporaryDirectory() as directory:
        path = os.path.join(directory, "archive.pmtiles")
        _write_archive(path, tiles, min_zoom, max_zoom, compression)

        coverage = converter.Coverage()
        converter.read_archive(path, coverage, False)
        original = coverage.copy()
        coverage.complete_pyramid()
        data, warnings = converter.build(coverage, min_zoom, max_zoom)
        index = TavIndex.parse(data)

    # Everything the archive holds, plus the ancestors the format forces us to claim.
    expected = set(tiles)
    for zoom, x, y in tiles:
        for level in range(zoom):
            shift = zoom - level
            expected.add((level, x >> shift, y >> shift))

    wrong = [
        (zoom, x, y)
        for zoom in range(max_zoom + 1)
        for x in range(1 << zoom)
        for y in range(1 << zoom)
        if index.is_available(x, y, zoom) != ((zoom, x, y) in expected)
    ]
    check(not warnings, f"{label}: encoded without warnings, got {warnings[:1]}")
    check(not wrong, f"{label}: {len(wrong)} tiles disagree with the archive, e.g. {wrong[:3]}")

    problems, _, _ = converter.verify(data, original, 2000, 5)
    check(not problems, f"{label}: verification found {problems[:2]}")


def test_archives() -> None:
    try:
        from pmtiles.tile import Compression
    except ImportError:
        print("skipping the archive tests: pip install pmtiles to run them")
        return

    full = {(z, x, y) for z in range(6) for x in range(1 << z) for y in range(1 << z)}
    _check_archive("a full pyramid to z5", full, 0, 5, Compression.GZIP)

    # The shape the format exists for: the world shallow, one region deep.
    mixed = {(z, x, y) for z in range(4) for x in range(1 << z) for y in range(1 << z)}
    for zoom in range(4, 8):
        span = 1 << (zoom - 2)
        for x in range(2 * span, 3 * span):
            for y in range(span, 2 * span):
                mixed.add((zoom, x, y))
    _check_archive("the world to z3 with a region to z7", mixed, 0, 7, Compression.GZIP)
    _check_archive("the same, with uncompressed directories", mixed, 0, 7, Compression.NONE)

    # Scattered deep tiles with their ancestors: the branchy, expensive case.
    rng = random.Random(4)
    scattered: Set[Tile] = set()
    for _ in range(120):
        x, y = rng.randrange(64), rng.randrange(64)
        for level in range(7):
            scattered.add((level, x >> (6 - level), y >> (6 - level)))
    _check_archive("scattered deep tiles", scattered, 0, 6, Compression.GZIP)

    # An archive that starts below zoom 0, where the levels above get filled in.
    regional = {(z, x, y) for z in range(2, 5) for x in range(1 << z) for y in range(1 << z)}
    _check_archive("an archive starting at z2", regional, 2, 4, Compression.GZIP)


def main() -> int:
    for name, test in sorted(globals().items()):
        if name.startswith("test_") and callable(test):
            test()
    if failures:
        print(f"\n{len(failures)} check(s) failed")
        return 1
    print("all checks passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
