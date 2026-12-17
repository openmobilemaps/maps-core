# TAV tools

Python 3.8+, standard library only.

| | |
|---|---|
| `pmtiles_to_tav.py` | builds a [TAV file](../SPEC.md) from one or more PMTiles archives |
| `tav.py` | the Python reference codec, and a CLI for looking at a file |
| `test_tools.py` | tests for both |
| `inspect.html` | opens a TAV file in a browser and draws it: header, coverage map, per-zoom counts |

## Converting

```sh
python3 pmtiles_to_tav.py terrain.pmtiles -o terrain.tav --gzip --verify
```

Several archives merge into one file, which is how a set published as a grid of regional archives
becomes a single sidecar the client loads once:

```sh
python3 pmtiles_to_tav.py 'tiles/*.pmtiles' -o world.tav --gzip
python3 pmtiles_to_tav.py https://example.org/terrain.pmtiles -o terrain.tav
```

Only the directories are read, never the tile data, and over HTTP only the ranges holding them are
fetched. Runs of Hilbert-ordered tile ids collapse straight into quadtree nodes — a whole zoom of an
archive is one statement, not 4^z of them — so a hundred million tiles stay a few thousand
statements and the conversion is quick.

Useful flags:

- `--max-zoom N` drops everything deeper than N, for building a file for a client that will not go
  that far anyway.
- `--min-zoom N` sets the header's `minZoom`; it does not drop anything.
- `--verify` checks the result against the archives it came from: every sampled tile they have must
  be in the file, and it reports how many of the sampled tiles they do *not* have the file claims
  anyway.
- `--gzip` writes the file gzipped, which is how it should be served.

### Sources that do not start at zoom 0

The format cannot describe a hole above data — every present tile's ancestors are present too — so
an archive published from z8 needs the levels above it filled in. The converter does that along the
ancestor chain of the tiles that exist, so the over-claim is a handful of tiles rather than the
world at z0–z7, and says so on stderr. The header's `minZoom` records where the real data starts.

## Looking at a file

```sh
python3 tav.py info terrain.tav              # zoom range, node count, tile count
python3 tav.py lookup terrain.tav 14 8582 5750
```

Both commands take gzipped files as they are.

## Using the codec

```python
from tav import TavIndex, TavTree

tree = TavTree()
tree.add_pyramid(0, 0, 0, 12)   # the world, down to z12
tree.add_pyramid(2, 3, 2, 17)   # one z2 tile, down to z17
data = tree.encode()

index = TavIndex.parse(data)    # raises TavError on anything malformed
index.is_available(8582, 5750, 14)
index.deepest_zoom_at(8582, 5750, 14)
```

## Testing

```sh
python3 test_tools.py
```

The archive tests build real PMTiles archives with the reference `pmtiles` package
(`pip install pmtiles`) and compare, tile by tile over the whole pyramid, what the archive holds
against what the TAV file answers. Without that package they are skipped and the rest still runs.
Both scripts also carry a `--self-test` / `self-test` of their own for a quick check.
