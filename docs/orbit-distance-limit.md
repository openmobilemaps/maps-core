# Orbit camera distance limit

Maps whose rendering layers do not require depth keep the orbit eye at least
1.05 Earth radii from its focus (about 6,697 km). Closer zoom narrows the field
of view instead of moving the camera closer, preserving their existing appearance.

Depth-rendered maps remove that minimum: zoom brings the camera closer with a
constant field of view. Depth usage is declared by rendering layers, independently
of elevation providers or whether tiles have loaded. Displaced raster and terrain
outline layers declare depth usage on attachment. Vector layers declare it for
terrain rendering or any style layer whose `VectorLayerDescription::requiresDepth()`
returns true. Geometry such as extrusions must override that method even when
rendered on flat ground. The default for ordinary vector geometry is false.

C++ rendering layers register their identity with
`MapCamera3d::setDepthRenderingRequired(owner, required)` and clear it on removal.
Multiple layers are tracked independently; repeated declarations are idempotent.
Vector style replacement and individual/batched description updates refresh the
requirement. Visibility and zoom filters do not toggle the camera policy.
Removing the final depth requirement restores the original framing. Elevation
providers used only for height queries or clearance do not change this policy.
There is no new Djinni API or user-facing camera override.

Transitions invalidate the matrix cache and are picked up by regular camera
updates without an extra frame request. The next regular update sends a bounds
notification with the refreshed matrices so tile selectors follow the new eye and
field of view. Repeated declarations are coalesced; layer attachment and style
updates do not synchronously invoke camera listeners. Pose cameras and automatic
near/far depth remain unchanged.

With depth rendering and an elevation provider, the orbit focus rests on the
terrain: the camera lifts the focus to the DEM elevation under it (or keeps a
higher explicit focus altitude), so zoom measures the distance to the visible
ground rather than to sea level. The style zoom therefore matches the scale on
screen, also in the mountains. The lift only affects the matrices; the stored
focus coordinate, `captureOrbitState` and the public API keep the caller's
altitude. The first elevation sample is applied at once; later changes (panning
over ridges, finer DEM tiles arriving) are smoothed with a 0.2 s time constant,
and the camera keeps requesting frames until the height has settled. While the
DEM under a new focus is still missing, the last height is kept.

A pitched view can still put higher terrain under the eye than under the focus.
The orbit clearance then pushes the eye back along the view ray until it sits
exactly the minimum clearance above the terrain: it brackets that crossing on
the ray and bisects it to 5 cm. Every requested distance below the crossing
resolves to the same eye, so zooming further in holds the view still instead of
moving the eye up and down. The focus stays framed; the view only moves further
away.

The camera remembers the eye position and the terrain elevation under the eye it
last published to its listeners. Whenever a regular update computes different
values without camera input, because DEM data arrived, the clearance moved the
eye, or a provider or depth requirement was removed, it notifies its listeners on
the next update, as the pose clamp does. The tile selection therefore follows the
corrected eye and the current terrain instead of the position the zoom alone
would give, until the next user interaction publishes fresh values anyway.

With the camera this close, the tile level of detail has to follow the eye rather
than the focus. In orbit mode the camera reports the terrain elevation under the
eye as the focus altitude of the listener notification, and the displaced terrain
tile selection derives the level of a tile from the eye's real height above that
terrain, its real distance to the focus and the distance from the eye's ground
point to the tile. Over Grindelwald at zoom 1500 and pitch 60 this loads z20
imagery under the camera and z17 at the far end of the view instead of z19
around the focus and z18 under the camera.

The tiles around the eye's ground point stay alive for turning (the near-camera
radius, now taken from the eye's height above the terrain rather than above sea
level). Orbit tiles in that ring that the view cannot see, tested against a 100 m
band around the terrain height under the eye, are kept three levels coarser, and
side and back tiles get the same azimuth penalty as in pose mode. Over Grindelwald
at zoom 1500 this reduces the loaded set from about 5600 to 2450 tiles (z20 from
2276 to 732) with an unchanged image.

Close, steep terrain views can still expose limitations of terrain selection.
Previously observed missing foreground terrain and outline artifacts at 85
degrees are not fixed by this policy.

Regression tests tagged `[camera][orbit]` cover depth without elevation,
elevation without depth, multiple owners, removal and reattachment, style changes,
zoom/FOV, depth ordering, and unchanged Pose/globe-scale matrices.
