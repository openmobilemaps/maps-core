# Java bindings for off-screen use of openmobilemaps

This directory contains a java library to use the OpenGL-variant of the
openmobilemaps in a non-android Java environment.
For now, this only explicitly supports offscreen rendering via
[OSMesa](https://docs.mesa3d.org/osmesa.html).
Currently, this can be built and run on Linux on amd64 and arm64. Supporting
other platforms should be doable but will require further tweaks.

## Dependencies

### Build

Build tools:
- maven
- JDK 21
- cmake, make/ninja
- C++ compiler with C++23 support

Libraries:
- OpenGL ES
- OSMesa

On Ubuntu 24.04, install the build dependencies with:
```
apt install --no-install-recommends maven cmake make clang-19 libgl-dev libgles-dev libosmesa6-dev openjdk-21-jdk-headless
```

### Runtime

The java library has the following runtime dependencies:
- OpenGL ES
- OSMesa

On current Debian derivatives, this can be obtained by installing the following packages:
```
apt install --no-install-recommends libosmesa6 libgl1
```


## How to build

Make sure you have all submodules initialized and updated. To do this, use

```
git submodule init
git submodule update
```


To build the Java library and run tests
```
mvn clean install
```

Some helpful maven build options:

    * `-DskipTests` to skip running tests
    * `-Dopenmobilemaps.cxxCompiler=...` to specify a C++ compiler. Empty value defaults to CMake auto detection.
    * By default, the maven build creates both a debug and a release build of the native library.
        * `-Dopenmobilemaps.skipNativeDebugBuild` to skip the debug build
        * `-Dopenmobilemaps.skipNativeReleaseBuild` to skip the release build

## omm-render (OpenGL)

The Maven package also produces `target/maps-core-4.0.0-SNAPSHOT-cli.jar`: a runnable,
Linux-only OpenGL/OSMesa renderer for PNG comparison with the Metal
`.build/debug/omm-render` (build from the repository root with `swift build --product omm-render`).
It accepts ordered vector, line, raster, elevated-raster, and MapsXR mountain shadow layers.

All variants use the command name `omm-render`; the path selects the backend:

| Environment | Command from the repository root | Backend |
|---|---|---|
| Linux | `maps-core/jvm/omm-render` | OpenGL/OSMesa |
| macOS via Docker | `maps-core/jvm/scripts/omm-render-docker` | Linux OpenGL/OSMesa |
| Native macOS | `.build/debug/omm-render` | Metal |

See the [Metal CLI documentation](../ios/cli/README.md) for the native macOS build.

```sh
mvn package
./omm-render \
  --style https://example.com/style.json \
  --bounds 7.99,46.35,8.15,46.45 \
  --output map-opengl.png
```

For a local style or layer definition, pass its JSON file path. HTTP(S) resources referenced by a
style or raster layer are loaded over the network. Text styles additionally need pre-generated
MSDF font resources (`<font>.json` and `<font>.png`); provide their directory with `--font-dir`.
Use `--is3d` for globe/displaced terrain and `--output-mode sampling` for raster source-texel
diagnostics. Run `./omm-render --help` for all options. Depth output and movie export
are not implemented.

The [MapsXR mountain shadow raster mode](../../maps-xr/docs/mountain-shadow.md) needs `is3d`, follows the
`elevated-raster` layer it lies on and darkens the layers listed before it. Horizon and elevation use independent zoom ranges through the shared terrain height field:
`{"type": "mountain-shadow", "url": ".../horizon/{z}/{x}/{y}.webp", "minZoom": 0, "maxZoom": 12, "azimuths": 36, "time": "2026-09-27T15:30:00Z"}`
(WebP or PNG tiles; `maxZoom` and `azimuths` describe the tile set, 11 and 16 for `horizon/v2`). On the flat OSMesa terrain
the shadows fall on the globe at sea level.
The native library links the MapsXR shared code and its JNI bindings alongside map core.

### Shared rendering corpus

The Linux and Metal CLIs are driven by the same Python runner. From the repository root:

```sh
python3 tests/_scripts/rendering_corpus.py --backend opengl
```

The runner builds automatically: Maven on Linux, or the Docker wrapper on macOS.
Use `--backend both` on macOS to also run Metal. Add `--update-golden` to replace
references and regenerate the gallery automatically.

`_test.json` discovery and `$matrix` expansion happen in Python. Test definitions
use JSON5 for comments; install `tests/_scripts/requirements.txt` before running
the corpus. Styles and layer descriptions remain strict JSON. The CLI receives
one resolved `--config <json>` per image plus explicit `--style` or `--layer`,
`--fixtures <directory>`, and `--output` arguments. Configuration supports dimensions,
`pixelsPerInch`, fractional `timeout`, bounds and padding, camera center/zoom/bearing,
3D pitch/displacement, and global/feature state. CLI flags override configuration
values independently of argument order. `--ppi` overrides the configured density.

`--fixtures` disables network loaders and resolves `fixture://` assets locally.
Fonts, sprite sheets, and GeoJSON use the same fixture layout as the corpus.
Without this option, existing HTTP(S) loading remains available. The runner writes
resolved temporary configurations beside the output so Docker can access them
through the same mounted artifact directory.

The JVM corpus no longer has a separate JUnit discovery/rendering implementation.
Renderer unit tests remain JUnit tests. Use the Python runner's `--update-golden`
for platform-specific corpus references (broader references are split without overlaps); Maven's `-DupdateGolden=true` updates only renderer-unit
references. See [the corpus documentation](../../tests/README.md) for layout and
backend limitations.

### Launcher script

`omm-render` is a lightweight shell wrapper around the shaded JAR. It forwards all arguments
unchanged, so the command syntax matches the macOS CLI:

```sh
./omm-render --help
```

The wrapper and JAR are Linux-only and require Java 21 or later plus the runtime libraries listed
above. They can be invoked inside the Linux Docker container used for the renderer.

### Run through Docker

On macOS and Linux, `scripts/omm-render-docker` builds a Linux renderer image matching the host's native
architecture and then forwards the normal `omm-render` arguments to it. Apple Silicon uses
Linux/arm64 and Intel hosts use Linux/amd64 by default. This keeps the OpenGL/OSMesa implementation
identical across supported hosts and requires a running Docker daemon:

```sh
cd /path/containing/render-inputs-and-outputs
/path/to/openmobilemaps/maps-core/jvm/scripts/omm-render-docker \
  --style style.json \
  --bounds 7.99,46.35,8.15,46.45 \
  --output map-opengl.png
```

The first invocation builds the native C++ library and can take a long time. Docker reuses
downloaded Maven dependencies, the native/Java build directory, and a `ccache` compiler cache for
the selected architecture. Unchanged invocations reuse the finished image; source changes retain
incremental compiler state where the Maven/CMake build permits it. Use `--docker-build false` for
repeated renders when the source has not changed. The default, `--docker-build auto`, performs a
normal cache-aware Docker build. Use `--docker-build true` to bypass cached Docker layers. Maven,
CMake target, and compiler caches remain available; delete the corresponding Docker cache volumes
explicitly when a fully clean native build is required.

The Docker renderer builds and packages only the `RelWithDebInfo` native library. A regular Maven
build outside this Docker workflow continues to build both `RelWithDebInfo` and `Debug`.

Use `--docker-platform linux/amd64` or `--docker-platform linux/arm64` to override automatic
selection. This is useful for cross-architecture diagnostics; the default avoids emulation. Images
and native build caches are kept separate by architecture.

The wrapper mounts the current working directory at the same absolute path inside the container,
so relative and absolute paths below it work unchanged. Inputs or outputs elsewhere need an
additional `--docker-mount /absolute/path` before the first rendering option. Output files are
written with the current macOS user and group IDs instead of being owned by root.

For automated agents, the recommended flow is:

1. Ensure Docker Desktop is running and the required submodules are initialized with
   `git submodule update --init external/djinni external/earcut external/protozero external/vtzero`.
2. Run the wrapper from the common parent directory of all local inputs and outputs.
3. Let the wrapper perform its normal cached build after source changes.
4. Add `--docker-build false` only for subsequent renders of the same source revision.

Run `scripts/omm-render-docker --wrapper-help` for Docker-specific options. Normal `--help`
is forwarded to the Linux `omm-render`.
