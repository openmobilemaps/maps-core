# Vertical line ribbons

A line style layer can turn its stroke upright on the globe:

```json
{
  "id": "canton-borders",
  "type": "line",
  "source": "basemap",
  "source-layer": "boundaries",
  "filter": ["==", "adminLevel", 4],
  "layout": { "line-vertical": true },
  "paint": {
    "line-color": "#235e45",
    "line-width": 28,
    "line-anchor": -1
  }
}
```

`layout.line-vertical` is a layer-wide boolean, defaulting to `false`.
In 3D it places the ribbon's width along the sphere's outward radial direction
(local up), independently of terrain slope. It also works without a terrain
source. In 2D the line remains horizontal. Expressions are supported for the
paint properties; the orientation layout option takes a literal boolean.

`paint.line-anchor` is a dimensionless number, defaulting to `0`, and supports
style expressions. It specifies which position across the stroke's total outer
width is anchored to the path:

- `0`: center.
- `-1`: bottom edge for vertical ribbons, left edge for horizontal lines.
- `1`: top edge for vertical ribbons, right edge for horizontal lines.
- Intermediate values and values beyond either edge, such as `0.4` and `1.7`,
  are allowed without clamping.

The ribbon shifts by `-line-anchor * outerWidth / 2` along its width axis.
For casing lines, outer width is `line-gap-width + 2 * line-width`.
`paint.line-vertical-fade` controls a directional fade from the bottom edge to
the top edge of a vertical ribbon. It defaults to `0` (uniform opacity); `1`
enables the full quadratic falloff, with intermediate strengths supported.
Values are clamped to `[0, 1]`, and style expressions are supported. The fade
multiplies the normal color/opacity/blur result, preserving other styling.
It has no effect on horizontal or 2D lines.

Blur and antialiasing extend beyond the painted edges without shifting the anchor.
The anchor is independent of device pixel density and uses the current zoom's
width. Existing `line-offset` keeps its signed lateral pixel displacement on the
terrain, including for vertical ribbons; it does not become a height offset.

Vertical ribbons retain lengthwise subdivision so their centerline follows the
terrain. They never prepare or activate the width-refined draped mesh. Both
Metal and OpenGL sample elevation at the centerline (after any lateral offset),
then add the upright stroke and anchor shift. Raised edges and cap extensions
are not sampled against terrain or projected back onto the sphere. With a
centered anchor, the lower half can be hidden inside the terrain; use `-1` to
make the painted ribbon rise from it.

Vertical ribbons render both front and back faces. Each backend disables face
culling for that draw and restores it before rendering subsequent objects.
When tile masking is enabled, vertical ribbons are masked at the centerline in
map coordinates. Each segment belongs to one tile, so the ground stencil cannot
cut off its raised edge and buffered neighbors do not blend it twice.

Color, opacity, blur, dashes, dots, gaps, gradients and trimming use the existing
line styling pipeline and its existing source requirements. Round and square
caps extend in the local tangent/up plane. At bends, adjacent vertical strips
share their radial edge; horizontal miter/bevel/round join shapes therefore do
not create protrusions in height. Width remains in the renderer's existing
perspective-scaled style units; this option does not introduce a metre-based
wall height or a volumetric solid. As with any thin ribbon, it appears thin when
viewed edge-on. These JSON options apply to vector-style line layers; standalone
native `LineStyle` records are unchanged.

The iOS and Android sample menus include **Ridian Elevated 3D Vertical Lines
(70°)** (Android prefixes the title with `3D -`). Both reuse the original
Ridian elevated sample camera and terrain and merge the shared
[`layers.json`](../../example/resources/styles/ridian-vertical-lines/layers.json)
into the hosted style. That file makes `boundaries_region` (`adminLevel = 4`)
an orange, bottom-anchored curtain fading upward. Two styled copies add a soft
orange ground glow and a thin pale-orange core, approximating the reference's
bright ridge line. All three use `line-cap: "butt"` for flat ends. Change the
curtain's width stops to adjust its visible height; `line-blur` controls symmetric
edge softness, while `line-vertical-fade` controls the upward fade.

The sample overrides the three layers' zoom range to `0..30` and explicitly
enables overzoom on their shared source, so their visibility does not stop at
the source's maximum data zoom (currently 14) or the default layer maximum (24).
The sample patch loader supports top-level layer fields and an `overlays` list;
each overlay inherits the patched layer's source, filter, and zoom range. The
original elevated sample remains available for comparison. A missing target layer is reported as a style-loading error.
