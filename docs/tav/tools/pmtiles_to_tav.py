#!/usr/bin/env python3
"""Builds a TAV tile availability file from one or more PMTiles archives.

    python3 pmtiles_to_tav.py terrain.pmtiles -o terrain.tav
    python3 pmtiles_to_tav.py tiles/*.pmtiles -o world.tav --gzip --verify
    python3 pmtiles_to_tav.py https://example.org/terrain.pmtiles -o terrain.tav

Several archives merge into one file, which is how a set published as a grid of
regional archives becomes a single sidecar the client loads once.

Only the directories are read, never the tile data, and over HTTP only the
ranges holding them are fetched. What comes out states which tiles exist and
nothing else; see ../SPEC.md.

Requires nothing outside the standard library. PMTiles archives whose internal
compression is brotli or zstd need the matching module (`brotli`, or Python
3.14 for `compression.zstd`); gzip and uncompressed archives always work.
"""

from __future__ import annotations

import argparse
import glob
import gzip
import os
import random
import struct
import sys
import time
import urllib.request
from typing import Dict, Iterator, List, Optional, Sequence, Set, Tuple

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from tav import CRS_EPSG3857, MAX_ZOOM, TavIndex, TavTree  # noqa: E402

PMTILES_MAGIC = b"PMTiles"
HEADER_SIZE = 127

COMPRESSION_UNKNOWN = 0
COMPRESSION_NONE = 1
COMPRESSION_GZIP = 2
COMPRESSION_BROTLI = 3
COMPRESSION_ZSTD = 4


# --------------------------------------------------------------------------
# reading bytes, locally or over HTTP
# --------------------------------------------------------------------------


USER_AGENT = "tav-tools/1 (+https://github.com/UbiqueInnovation/openmobilemaps)"


class ByteSource:
    """Random access to an archive, wherever it lives."""

    def read(self, offset: int, length: int) -> bytes:
        raise NotImplementedError

    def close(self) -> None:
        pass


class FileSource(ByteSource):
    def __init__(self, path: str) -> None:
        self._handle = open(path, "rb")

    def read(self, offset: int, length: int) -> bytes:
        self._handle.seek(offset)
        data = self._handle.read(length)
        if len(data) != length:
            raise ValueError(f"archive ends before offset {offset + length}")
        return data

    def close(self) -> None:
        self._handle.close()


class HttpSource(ByteSource):
    """Range requests. A directory read is one request, so this stays cheap."""

    def __init__(self, url: str) -> None:
        self._url = url
        self.request_count = 0
        self.byte_count = 0

    def read(self, offset: int, length: int) -> bytes:
        request = urllib.request.Request(
            self._url,
            headers={
                "Range": f"bytes={offset}-{offset + length - 1}",
                # Some CDNs reject urllib's default agent outright; download.mapterhorn.com,
                # which the examples use, answers 403 without this.
                "User-Agent": USER_AGENT,
            },
        )
        with urllib.request.urlopen(request) as response:
            if response.status not in (200, 206):
                raise ValueError(f"{self._url} answered {response.status} to a range request")
            data = response.read()
        if len(data) != length:
            raise ValueError(f"{self._url} returned {len(data)} bytes for a {length} byte range")
        self.request_count += 1
        self.byte_count += length
        return data


def open_source(location: str) -> ByteSource:
    if location.startswith("http://") or location.startswith("https://"):
        return HttpSource(location)
    return FileSource(location)


def decompress(data: bytes, compression: int, what: str) -> bytes:
    if compression in (COMPRESSION_NONE, COMPRESSION_UNKNOWN):
        return data
    if compression == COMPRESSION_GZIP:
        return gzip.decompress(data)
    if compression == COMPRESSION_BROTLI:
        try:
            import brotli  # type: ignore
        except ImportError as error:  # pragma: no cover - depends on the environment
            raise ValueError(f"{what} is brotli compressed; pip install brotli") from error
        return brotli.decompress(data)
    if compression == COMPRESSION_ZSTD:
        try:
            from compression import zstd  # type: ignore
        except ImportError as error:  # pragma: no cover - depends on the environment
            raise ValueError(f"{what} is zstd compressed; needs Python 3.14 or newer") from error
        return zstd.decompress(data)
    raise ValueError(f"{what} uses unknown compression {compression}")


# --------------------------------------------------------------------------
# PMTiles v3 structures
# --------------------------------------------------------------------------


class PmTilesHeader:
    __slots__ = (
        "root_offset",
        "root_length",
        "leaf_offset",
        "leaf_length",
        "internal_compression",
        "min_zoom",
        "max_zoom",
        "addressed_tiles",
    )

    @classmethod
    def parse(cls, data: bytes) -> "PmTilesHeader":
        if len(data) < HEADER_SIZE or data[:7] != PMTILES_MAGIC:
            raise ValueError("not a PMTiles archive")
        if data[7] != 3:
            raise ValueError(f"PMTiles version {data[7]} is not supported, only version 3 is")
        header = cls()
        header.root_offset, header.root_length = struct.unpack_from("<QQ", data, 8)
        header.leaf_offset, header.leaf_length = struct.unpack_from("<QQ", data, 40)
        header.addressed_tiles = struct.unpack_from("<Q", data, 72)[0]
        header.internal_compression = data[97]
        header.min_zoom = data[100]
        header.max_zoom = data[101]
        return header


def read_varint(data: bytes, pos: int) -> Tuple[int, int]:
    value = 0
    shift = 0
    while True:
        if pos >= len(data):
            raise ValueError("directory ends inside a varint")
        byte = data[pos]
        pos += 1
        value |= (byte & 0x7F) << shift
        if byte < 0x80:
            return value, pos
        shift += 7
        if shift > 63:
            raise ValueError("varint is too long to be a PMTiles field")


class Entry:
    __slots__ = ("tile_id", "run_length", "offset", "length")

    def __init__(self, tile_id: int, run_length: int, offset: int, length: int) -> None:
        self.tile_id = tile_id
        self.run_length = run_length
        self.offset = offset
        self.length = length


def deserialize_directory(data: bytes) -> List[Entry]:
    """Columnar directory: ids as deltas, then runs, then lengths, then offsets."""
    pos = 0
    count, pos = read_varint(data, pos)

    ids: List[int] = []
    last = 0
    for _ in range(count):
        delta, pos = read_varint(data, pos)
        last += delta
        ids.append(last)

    runs: List[int] = []
    for _ in range(count):
        value, pos = read_varint(data, pos)
        runs.append(value)

    lengths: List[int] = []
    for _ in range(count):
        value, pos = read_varint(data, pos)
        lengths.append(value)

    offsets: List[int] = []
    for i in range(count):
        value, pos = read_varint(data, pos)
        # Zero means "directly after the entry before me", which is how a
        # clustered archive avoids storing an offset per tile.
        if value == 0 and i > 0:
            offsets.append(offsets[i - 1] + lengths[i - 1])
        else:
            offsets.append(value - 1)

    return [Entry(ids[i], runs[i], offsets[i], lengths[i]) for i in range(count)]


def iter_entries(source: ByteSource, header: PmTilesHeader) -> Iterator[Entry]:
    """Every tile entry in the archive, following leaf directories as they turn up."""
    root = deserialize_directory(
        decompress(
            source.read(header.root_offset, header.root_length),
            header.internal_compression,
            "the root directory",
        )
    )
    pending = [root]
    while pending:
        directory = pending.pop()
        for entry in directory:
            if entry.run_length == 0:
                leaf = deserialize_directory(
                    decompress(
                        source.read(header.leaf_offset + entry.offset, entry.length),
                        header.internal_compression,
                        "a leaf directory",
                    )
                )
                pending.append(leaf)
            else:
                yield entry


# --------------------------------------------------------------------------
# tile ids
# --------------------------------------------------------------------------


def zoom_of(tile_id: int) -> Tuple[int, int, int]:
    """(zoom, first id of that zoom, tile count at that zoom) for a PMTiles tile id."""
    zoom = 0
    base = 0
    count = 1
    while tile_id >= base + count:
        base += count
        count *= 4
        zoom += 1
        if zoom > 32:
            raise ValueError(f"tile id {tile_id} is past any usable zoom")
    return zoom, base, count


def hilbert_to_xy(zoom: int, position: int) -> Tuple[int, int]:
    """Position along the Hilbert curve at `zoom` to tile coordinates.

    PMTiles orders tiles this way, which is what lets a run of consecutive ids
    collapse into whole quadtree nodes: the curve visits one quadrant fully
    before moving to the next, at every level.
    """
    side = 1 << zoom
    x = y = 0
    step = 1
    remaining = position
    while step < side:
        rx = 1 & (remaining >> 1)
        ry = 1 & (remaining ^ rx)
        if ry == 0:
            if rx == 1:
                x = step - 1 - x
                y = step - 1 - y
            x, y = y, x
        x += step * rx
        y += step * ry
        remaining >>= 2
        step <<= 1
    return x, y


def xy_to_hilbert(zoom: int, x: int, y: int) -> int:
    side = 1 << zoom
    position = 0
    step = side >> 1
    while step > 0:
        rx = 1 if (x & step) > 0 else 0
        ry = 1 if (y & step) > 0 else 0
        position += step * step * ((3 * rx) ^ ry)
        if ry == 0:
            if rx == 1:
                x = step - 1 - x
                y = step - 1 - y
            x, y = y, x
        step >>= 1
    return position


def tile_id_of(zoom: int, x: int, y: int) -> int:
    base = ((1 << (2 * zoom)) - 1) // 3
    return base + xy_to_hilbert(zoom, x, y)


# --------------------------------------------------------------------------
# archive -> statements about coverage
# --------------------------------------------------------------------------


class Coverage:
    """What the archives said, kept independent of how TAV will encode it.

    A statement is "every tile at zoom Z below the tile at level/x/y exists".
    Runs of Hilbert-ordered ids collapse into a handful of these, so a hundred
    million tiles stay a few thousand statements — and they double as the
    reference answer when verifying the file that comes out.
    """

    def __init__(self) -> None:
        self.statements: Dict[Tuple[int, int, int], int] = {}
        self.zooms: Set[int] = set()

    def add(self, level: int, x: int, y: int, zoom: int) -> None:
        key = (level, x, y)
        self.statements[key] = self.statements.get(key, 0) | (1 << zoom)
        self.zooms.add(zoom)

    def add_run(self, tile_id: int, run_length: int) -> None:
        """Splits a run of tile ids into the largest quadtree nodes that fit inside it."""
        remaining = run_length
        while remaining > 0:
            zoom, base, count = zoom_of(tile_id)
            start = tile_id - base
            end = min(start + remaining, count)
            consumed = end - start
            position = start
            while position < end:
                # The largest aligned block of 4^k ids starting here, which is
                # exactly the subtree of one tile k levels up.
                levels_up = 0
                while (
                    levels_up < zoom
                    and position % (1 << (2 * (levels_up + 1))) == 0
                    and position + (1 << (2 * (levels_up + 1))) <= end
                ):
                    levels_up += 1
                block = 1 << (2 * levels_up)
                node_zoom = zoom - levels_up
                x, y = hilbert_to_xy(node_zoom, position >> (2 * levels_up))
                self.add(node_zoom, x, y, zoom)
                position += block
            tile_id += consumed
            remaining -= consumed

    def truncate(self, max_zoom: int) -> None:
        """Drops everything deeper than `max_zoom`."""
        keep = (1 << (max_zoom + 1)) - 1
        for key in list(self.statements):
            if key[0] > max_zoom:
                del self.statements[key]
                continue
            mask = self.statements[key] & keep
            if mask:
                self.statements[key] = mask
            else:
                del self.statements[key]
        self.zooms = {zoom for zoom in self.zooms if zoom <= max_zoom}

    def copy(self) -> "Coverage":
        other = Coverage()
        other.statements = dict(self.statements)
        other.zooms = set(self.zooms)
        return other

    def missing_zooms(self) -> Set[int]:
        """Zooms from 0 down to the deepest one that the archives have no tile at."""
        if not self.zooms:
            return set()
        return set(range(0, max(self.zooms) + 1)) - self.zooms

    def complete_pyramid(self) -> None:
        """Adds the tiles that a present tile implies exist.

        TAV can only describe a source where a tile's ancestors exist too: a
        node says "present from here down to M", which has no way to leave a
        hole above the data. An archive that starts at zoom 6, or that skips a
        zoom in the middle, needs the levels above filled in before it can be
        written at all. This fills them along the ancestor chain only, so a
        regional source claims a handful of shallow tiles rather than the world.
        """
        for (level, x, y), mask in list(self.statements.items()):
            deepest = mask.bit_length() - 1
            filled = ((1 << (deepest + 1)) - 1) & ~((1 << level) - 1)
            if filled != mask:
                self.statements[(level, x, y)] = filled
            for zoom in range(level):
                shift = level - zoom
                key = (zoom, x >> shift, y >> shift)
                before = self.statements.get(key, 0)
                if not (before >> zoom) & 1:
                    self.statements[key] = before | (1 << zoom)

    def contains(self, zoom: int, x: int, y: int) -> bool:
        """Answers from the statements alone, so it can check the encoded file."""
        for level in range(zoom + 1):
            shift = zoom - level
            mask = self.statements.get((level, x >> shift, y >> shift))
            if mask is not None and (mask >> zoom) & 1:
                return True
        return False

    def sample_tiles(self, count: int, rng: random.Random) -> List[Tuple[int, int, int]]:
        """Random tiles known to exist, one drawn from each of `count` statements."""
        keys = list(self.statements)
        if not keys:
            return []
        tiles = []
        for _ in range(count):
            level, x, y = rng.choice(keys)
            mask = self.statements[(level, x, y)]
            zooms = [z for z in range(level, MAX_ZOOM + 1) if (mask >> z) & 1]
            zoom = rng.choice(zooms)
            span = 1 << (zoom - level)
            tiles.append((zoom, x * span + rng.randrange(span), y * span + rng.randrange(span)))
        return tiles


def read_archive(location: str, coverage: Coverage, verbose: bool) -> PmTilesHeader:
    source = open_source(location)
    try:
        header = PmTilesHeader.parse(source.read(0, HEADER_SIZE))
        entries = 0
        for entry in iter_entries(source, header):
            coverage.add_run(entry.tile_id, entry.run_length)
            entries += 1
        if verbose:
            requests = f", {source.request_count} range requests" if isinstance(source, HttpSource) else ""
            print(
                f"  {os.path.basename(location)}: z{header.min_zoom}-{header.max_zoom}, "
                f"{entries} entries, {header.addressed_tiles} addressed tiles{requests}",
                file=sys.stderr,
            )
        return header
    finally:
        source.close()


# --------------------------------------------------------------------------
# conversion
# --------------------------------------------------------------------------


def build(coverage: Coverage, min_zoom: Optional[int], max_zoom: Optional[int]) -> Tuple[bytes, List[str]]:
    tree = TavTree()
    for (level, x, y), mask in coverage.statements.items():
        for zoom in range(level, MAX_ZOOM + 1):
            if (mask >> zoom) & 1:
                tree.add_subtree(level, x, y, zoom)
    # PMTiles tile ids are web mercator by definition, so that is the scheme the file describes.
    data = tree.encode(min_zoom=min_zoom, max_zoom=max_zoom, crs=CRS_EPSG3857)
    return data, tree.warnings


def verify(data: bytes, coverage: Coverage, samples: int, seed: int) -> Tuple[List[str], int, int]:
    """Checks the encoded file against what the archives actually held.

    Missing a tile the archives have is a failure: the client would never ask
    for it. Claiming one they do not is only a cost — a request that 404s — and
    some of it is unavoidable, since filling the levels above the data is what
    makes the source describable at all. So the two directions are reported
    apart: problems, then how many of the sampled absent tiles got claimed.
    """
    index = TavIndex.parse(data)
    rng = random.Random(seed)
    problems: List[str] = []
    probed = 0
    overclaimed = 0

    for zoom, x, y in coverage.sample_tiles(samples, rng):
        if not index.is_available(x, y, zoom):
            problems.append(f"{zoom}/{x}/{y} exists in the archives but the file says it does not")
            if len(problems) > 20:
                return problems, probed, overclaimed

    for _ in range(samples):
        zoom = rng.randint(0, index.max_zoom)
        side = 1 << zoom
        x = rng.randrange(side)
        y = rng.randrange(side)
        if coverage.contains(zoom, x, y):
            if not index.is_available(x, y, zoom):
                problems.append(f"{zoom}/{x}/{y} exists in the archives but the file says it does not")
                if len(problems) > 20:
                    return problems, probed, overclaimed
        else:
            probed += 1
            if index.is_available(x, y, zoom):
                overclaimed += 1

    return problems, probed, overclaimed


def expand_inputs(patterns: Sequence[str]) -> List[str]:
    inputs: List[str] = []
    for pattern in patterns:
        if pattern.startswith("http://") or pattern.startswith("https://"):
            inputs.append(pattern)
            continue
        matches = sorted(glob.glob(pattern))
        if not matches:
            if not os.path.exists(pattern):
                raise SystemExit(f"no such archive: {pattern}")
            matches = [pattern]
        inputs.extend(matches)
    return inputs


def convert(args: argparse.Namespace) -> int:
    inputs = expand_inputs(args.inputs)
    coverage = Coverage()
    started = time.time()

    archive_min = None
    archive_max = None
    for location in inputs:
        header = read_archive(location, coverage, not args.quiet)
        archive_min = header.min_zoom if archive_min is None else min(archive_min, header.min_zoom)
        archive_max = header.max_zoom if archive_max is None else max(archive_max, header.max_zoom)

    if not coverage.statements:
        raise SystemExit("the archives hold no tiles")

    if args.max_zoom is not None:
        if args.max_zoom > MAX_ZOOM:
            raise SystemExit(f"zoom {args.max_zoom} is deeper than TAV allows ({MAX_ZOOM})")
        coverage.truncate(args.max_zoom)
        if not coverage.statements:
            raise SystemExit(f"the archives hold nothing at zoom {args.max_zoom} or above it")

    archive_zooms = sorted(coverage.zooms)
    min_zoom = args.min_zoom if args.min_zoom is not None else archive_zooms[0]
    max_zoom = archive_zooms[-1]
    if max_zoom > MAX_ZOOM:
        raise SystemExit(f"zoom {max_zoom} is deeper than TAV allows ({MAX_ZOOM}); pass --max-zoom")

    original = coverage.copy() if args.verify else None
    missing = coverage.missing_zooms()
    coverage.complete_pyramid()
    if missing and not args.quiet:
        listed = ", ".join(f"z{zoom}" for zoom in sorted(missing))
        print(
            f"note: the archives have no tiles at {listed}, so those zooms were filled in "
            "along the ancestors of the tiles that do exist. TAV cannot describe a hole "
            f"above data; the header records minZoom {min_zoom} for readers that care.",
            file=sys.stderr,
        )

    data, warnings = build(coverage, min_zoom, max_zoom)
    for warning in dict.fromkeys(warnings):
        print(f"warning: {warning}", file=sys.stderr)

    if original is not None:
        problems, probed, overclaimed = verify(data, original, args.verify_samples, args.seed)
        if problems:
            for problem in problems:
                print(f"verify: {problem}", file=sys.stderr)
            raise SystemExit("the file does not match the archives it came from")
        if not args.quiet:
            share = f"{100.0 * overclaimed / probed:.2f}%" if probed else "n/a"
            print(
                f"verify: every sampled tile the archives have is in the file; "
                f"of {probed} sampled tiles they do not have, the file claims {overclaimed} ({share})",
                file=sys.stderr,
            )

    payload = gzip.compress(data, 9) if args.gzip else data
    if args.output == "-":
        sys.stdout.buffer.write(payload)
    else:
        with open(args.output, "wb") as handle:
            handle.write(payload)

    if not args.quiet:
        index = TavIndex.parse(data)
        elapsed = time.time() - started
        print(
            f"{len(inputs)} archive(s), {index.tile_count()} tiles, z{min_zoom}-{max_zoom}\n"
            f"{index.node_count} nodes, {len(data)} bytes"
            + (f" ({len(payload)} gzipped)" if args.gzip else "")
            + f", {elapsed:.1f}s",
            file=sys.stderr,
        )
        if archive_max is not None and archive_max != max_zoom:
            print(
                f"note: the archives declare z{archive_min}-{archive_max} in their headers",
                file=sys.stderr,
            )
    return 0


def self_test(_: argparse.Namespace) -> int:
    # The tile ids PMTiles assigns to the first two zooms, from the spec.
    assert zoom_of(0)[0] == 0
    assert [hilbert_to_xy(1, i) for i in range(4)] == [(0, 0), (0, 1), (1, 1), (1, 0)]
    assert tile_id_of(0, 0, 0) == 0
    assert [tile_id_of(1, *xy) for xy in [(0, 0), (0, 1), (1, 1), (1, 0)]] == [1, 2, 3, 4]

    # Round trip, and the property the run decomposition rests on: four
    # consecutive ids that start on a multiple of four are one tile's children.
    rng = random.Random(7)
    for zoom in range(0, 12):
        side = 1 << zoom
        for _ in range(200):
            x = rng.randrange(side)
            y = rng.randrange(side)
            position = xy_to_hilbert(zoom, x, y)
            assert hilbert_to_xy(zoom, position) == (x, y)
            if zoom:
                assert hilbert_to_xy(zoom - 1, position >> 2) == (x >> 1, y >> 1)

    # A run covering a whole zoom collapses to the root, and the encoded file
    # agrees with the statements about every tile in it.
    coverage = Coverage()
    for zoom in range(0, 4):
        base = ((1 << (2 * zoom)) - 1) // 3
        coverage.add_run(base, 1 << (2 * zoom))
    assert coverage.statements == {(0, 0, 0): 0b1111}, coverage.statements

    # A single deep tile plus its ancestors: the file must answer for both.
    coverage = Coverage()
    for zoom in range(0, 4):
        coverage.add_run(tile_id_of(zoom, 3 >> (3 - zoom), 5 >> (3 - zoom)), 1)
    original = coverage.copy()
    coverage.complete_pyramid()
    data, _ = build(coverage, 0, 3)
    index = TavIndex.parse(data)
    assert index.is_available(3, 5, 3)
    assert index.is_available(0, 0, 0)
    assert not index.is_available(2, 5, 3)
    problems, _, overclaimed = verify(data, original, 500, 1)
    assert not problems, problems
    assert overclaimed == 0, "a chain of ancestors needs nothing invented"

    # An archive that starts below zoom 0 gets the levels above it filled in.
    coverage = Coverage()
    coverage.add_run(tile_id_of(2, 1, 2), 1)
    assert coverage.missing_zooms() == {0, 1}
    coverage.complete_pyramid()
    data, _ = build(coverage, 2, 2)
    index = TavIndex.parse(data)
    assert index.is_available(1, 2, 2)
    assert index.is_available(0, 1, 1), "the ancestor is claimed so the tile is reachable"
    assert not index.is_available(1, 1, 1), "but only along the ancestor chain"

    print("self test passed")
    return 0


def main(argv: Optional[List[str]] = None) -> int:
    parser = argparse.ArgumentParser(
        description=__doc__.splitlines()[0],
        formatter_class=argparse.RawDescriptionHelpFormatter,
        epilog="\n".join(__doc__.splitlines()[1:]),
    )
    parser.add_argument("inputs", nargs="*", help="PMTiles archives: paths, globs or https URLs")
    parser.add_argument("-o", "--output", default="-", help="where to write the TAV file, - for stdout")
    parser.add_argument("--min-zoom", type=int, default=None, help="override the header's minZoom")
    parser.add_argument("--max-zoom", type=int, default=None, help="drop every tile deeper than this")
    parser.add_argument("--gzip", action="store_true", help="gzip the output, as it should be served")
    parser.add_argument("--verify", action="store_true", help="check the file against the archives")
    parser.add_argument("--verify-samples", type=int, default=20000, help="tiles to check with --verify")
    parser.add_argument("--seed", type=int, default=0, help="seed for the verification sampling")
    parser.add_argument("-q", "--quiet", action="store_true", help="no progress on stderr")
    parser.add_argument("--self-test", action="store_true", help="check the tile id maths and exit")
    args = parser.parse_args(argv)

    if args.self_test:
        return self_test(args)
    if not args.inputs:
        parser.error("give at least one PMTiles archive, or --self-test")
    return convert(args)


if __name__ == "__main__":
    sys.exit(main())
