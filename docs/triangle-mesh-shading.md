# Per-mesh shading

`TriangleMeshLayerInterface::setShadingParameters(identifier, parameters)` changes a
single mesh's lighting without reloading its geometry. Each identifier keeps its
own settings, including when configured before `add` or while an asset loads.
Position and geometry updates retain the settings. `remove` and `clear` discard
the overrides. `getShadingParameters(identifier)` returns the override or
`MeshShadingParameters::DEFAULT_PARAMETERS`.

Both Metal and OpenGL use three independent shader parameters:

| Parameter | Default | Effect |
| --- | --- | --- |
| `ambientStrength` | 0.68 | Fill light on nonmetallic surfaces. Higher values flatten the diffuse shading. |
| `specularStrength` | 0.14 | Highlight intensity. Zero disables the highlight. |
| `shininess` | 64 | Highlight sharpness. Higher values make a smaller highlight. |

The texture API accepts only `base_color` and `normal`. Missing base color uses
white; missing normal maps use the mesh's geometric normals. Diffuse strength is
the complement of ambient strength. Specular highlights are white and follow the
view direction. The light direction is configured separately with `setSunPosition`.

The former metallic, roughness and ambient-occlusion texture kinds are removed;
clients must remove bindings for those channels. `metallicAmbientStrength` was
removed with the metallic texture input. Both sample apps use base color only.

Strengths must be finite in [0, 1], and shininess must be finite in [1, 1024].
Invalid layer updates leave the previous settings intact.

```swift
let glossy = MCMeshShadingParameters(
    ambientStrength: 0.68,
    specularStrength: 0.25,
    shininess: 96
)
meshLayer.setShadingParameters("start-pin", parameters: glossy)
```

```kotlin
meshLayer.setShadingParameters(
    "start-pin",
    MeshShadingParameters.DEFAULT_PARAMETERS.copy(specularStrength = 0.25)
)
```

```javascript
meshLayer.setShadingParameters("start-pin", {
    ambientStrength: 0.68,
    specularStrength: 0.25,
    shininess: 96,
});
```

```cpp
auto matte = MeshShadingParameters::DEFAULT_PARAMETERS;
matte.specularStrength = 0.0;
meshLayer->setShadingParameters("selected-pin", matte);
```

The default response now uses directional diffuse shading and a view-dependent
specular highlight. Existing callers receive these defaults automatically;
previously the shader used near-uniform wrapped lighting without specularity.
The layer's light direction remains unchanged.

Run the native regression tests from the repository root:

```sh
cmake -S maps-core/shared/test -B build-shading -DCMAKE_BUILD_TYPE=Release
cmake --build build-shading --target mapscore_tests --parallel 4
./build-shading/tests '[triangle-mesh]'
```

In the iOS sample, open **OBJ Mesh (swisstopo T-741)** and orbit the aircraft to
check diffuse shading and the highlight. The layer's `setShadingParameters` API
can be used to compare independent matte (`specularStrength = 0`) and glossy
meshes. Bind a normal map through `setTextureMap` to check surface-normal detail.
