# SDF glyph-range PBF support

## Goal

Render labels from a style's `glyphs` endpoint without shipping a prebuilt font atlas.

Success means:

- read the root-level `glyphs` URL template;
- request only the 256-code-point ranges needed by visible tile labels;
- understand the SDF glyph-range PBF format;
- render its single-channel SDF bitmaps on Android/OpenGL, iOS/Metal, JVM, and Web;
- keep the existing MSDF PNG + JSON `FontLoaderInterface` path working when the style has no `glyphs` property.

This is glyph coverage parity, not full text-layout parity. Complex shaping, bidi, vertical writing, grapheme clusters, and color emoji are separate work.

## Protocol origin and ecosystem

The format originated with Mapbox and is also implemented by MapLibre and common glyph servers. It has no separate formal standards name; "SDF glyph-range PBF" describes the wire format without tying the implementation to one renderer.

The style `glyphs` value is a URL template containing `{fontstack}` and `{range}`. `text-font` entries are joined with commas to form the font stack. A requested range always contains 256 Unicode code points, for example `0-255` or `256-511`; ranges are chosen at runtime from the label text.

The response is protobuf, not a custom atlas format. It contains one or more font stacks, each with glyph records:

| Field | Type | Meaning |
| --- | --- | --- |
| `id` | `uint32` | Unicode code point |
| `bitmap` | `bytes` | 8-bit single-channel SDF, including a 3-pixel border |
| `width`, `height` | `uint32` | glyph size without the border |
| `left`, `top` | `sint32` | bearing; `top` is measured from the font ascender, so it is negative and an empty glyph carries `-ascender` |
| `advance` | `uint32` | horizontal advance |

MapLibre first collects glyph dependencies from tile labels, coalesces concurrent requests by `(font stack, range)`, caches decoded ranges, and then packs only the required glyph bitmaps into a runtime atlas. Its shader samples a scalar SDF; this is different from our current RGB median MSDF shader.

References:

- [MapLibre glyph style specification](https://maplibre.org/maplibre-style-spec/glyphs/)
- [MapLibre GL JS range loading and cache](https://github.com/maplibre/maplibre-gl-js/blob/main/src/render/glyph_manager.ts)
- [MapLibre GL JS PBF parser](https://github.com/maplibre/maplibre-gl-js/blob/main/src/style/parse_glyph_pbf.ts)
- [MapLibre Native PBF parser](https://github.com/maplibre/maplibre-native/blob/main/src/mbgl/text/glyph_pbf.cpp)
- [MapLibre Native runtime glyph atlas](https://github.com/maplibre/maplibre-native/blob/main/src/mbgl/gfx/dynamic_texture_atlas.cpp)
- [Protocol definition used by the ecosystem](https://github.com/mapbox/node-fontnik/blob/master/proto/glyphs.proto)

## Previous OpenMobileMaps path

`FontLoaderInterface::loadFont(Font)` synchronously returns one complete `FontData` and one texture. Platform loaders read `<font>.json` plus `<font>.png`. `FontProviderManager` caches that result by font name, and every label linearly searches `FontData::glyphs`; missing glyphs are silently omitted.

The limitations relevant to this feature are:

1. `VectorMapDescription` does not retain the style's `glyphs` property.
2. Font loading is keyed only by a single font name, with no requested code points or ranges.
3. A text render object uses exactly one font texture.
4. The shaders assume an RGB MSDF with its edge at `0.5`; MapLibre PBFs contain a scalar SDF with different sampling constants.
5. `TextHelper::splitWstring` drops characters outside the BMP, including emoji.

## Implemented first version

The root `glyphs` template now selects a shared range-backed font provider. For each label it:

1. joins `text-font` entries into the MapLibre font stack;
2. decodes the label as UTF-8 code points, including non-BMP characters;
3. requests missing 256-code-point ranges asynchronously and resumes symbol construction after they finish;
4. parses and validates the response with the existing `protozero` dependency;
5. caches decoded ranges by `(font stack, range)`;
6. adds glyphs to a shared append-only atlas page per font stack, and converts their metrics to the existing 24-em `FontData` model.

`FontData` expects metrics relative to the top of the line box, so the ascender line is
used as that top: a glyph bearing is `top + border` and `FontWrapper::base` is the
ascender, read back from a glyph without a bitmap (usually the space). The PBF carries no
descender, so the line height adds a quarter em.

The atlas uses stable UVs and uploads only newly packed regions, so symbol groups share one texture instead of duplicating common glyphs. A second page is allocated only when the current page is full. The provider retains the four most recently used atlas pages globally; evicted textures stay alive while visible symbol groups still reference them. Decoded PBF ranges remain cached by the provider.

MapLibre's scalar SDF has its edge at byte 192. Atlas construction subtracts 64 and copies the result into RGB, moving that edge to byte 128. The existing median-RGB shader therefore renders both legacy MSDF atlases and downloaded glyphs unchanged on OpenGL and Metal. RGBA costs more memory than a single-channel texture, but avoids a second shader and texture format.

`FontLoaderInterface` remains the legacy application-supplied PNG/JSON API. If `glyphs` is absent, its behavior is unchanged. Raw atlas creation and regional uploads use `GraphicsObjectFactoryInterface`.
An empty `glyphs` value is treated as absent. If a configured endpoint fails before any requested range loads, the symbol group falls back to `FontLoaderInterface`; partial remote results remain remote to avoid mixing font metrics.

### Error and cache behavior

- malformed records, invalid metrics, out-of-range IDs, and invalid bitmap lengths are skipped;
- failed range requests are not cached and may be retried by later symbol groups;
- a missing range omits only its unavailable glyphs while icons and other text in the group remain available;
- successful empty ranges are cached;
- concurrent requests for the same `(font stack, range)` share one in-flight load;
- range-cache mutations are locked because loader futures complete outside the provider actor;
- one cache is shared by all symbol sources in a vector layer and is released with the layer.

Offscreen readiness includes pending symbol groups, so snapshot renderers wait for glyph futures and atlas setup instead of capturing a partially labelled frame.

## Verification

- the PBF parser, UTF-8 range selection, and non-blocking range preload have focused generated-message tests;
- style parsing verifies URL parameter replacement while preserving `{fontstack}` and `{range}`;
- all shared C++ tests pass;
- Android native builds pass for all four configured ABIs;
- the Swift `omm-render` product builds and renders downloaded Latin, Greek, Cyrillic, Hebrew, Arabic, Devanagari, and CJK glyph ranges without a bundled atlas.

## Explicitly deferred

- HarfBuzz shaping, bidi reordering, vertical writing, and MapLibre's local CJK rasterizer.
- Atlas eviction and compaction.
- A single-channel texture format; RGBA conversion keeps every backend on its existing path.
- Persistent disk caching beyond the application's existing loader cache.
