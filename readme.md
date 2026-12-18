<h1 align="center">Open Mobile Maps</h1>
<br />
<div align="center">
  <img width="200" height="45" src="logo.svg" />
  <br />
  <br />
  The lightweight and modern Map SDK for Android (8.0+, OpenGl ES 3.2) and iOS (14+)
  <br />
  <br />
  <a href="https://openmobilemaps.io/">openmobilemaps.io</a>
</div>
<br />

<div align="center">
    <!-- SPM -->
    <a href="https://github.com/apple/swift-package-manager">
      <img alt="Swift Package Manager"
      src="https://img.shields.io/badge/SPM-%E2%9C%93-brightgreen.svg?style=flat">
    </a>
    <!-- License -->
    <a href="https://github.com/openmobilemaps/maps-core/blob/master/LICENSE">
      <img alt="License: MPL 2.0"
      src="https://img.shields.io/badge/License-MPL%202.0-brightgreen.svg">
    </a>
    <!-- iOS Build -->
    <a href="https://github.com/openmobilemaps/maps-core/actions/workflows/ios.yml">
      <img alt="Build status: iOS"
      src="https://github.com/openmobilemaps/maps-core/actions/workflows/ios.yml/badge.svg">
    </a>
    <!-- android Build -->
    <a href="https://github.com/openmobilemaps/maps-core/actions/workflows/android.yml">
      <img alt="Build status: android"
      src="https://github.com/openmobilemaps/maps-core/actions/workflows/android.yml/badge.svg">
    </a>
</div>


## Features
* Multi-platform graphics engine based on OpenGL for Android and Metal for iOS
* Touch and gesture handling
* Tiled Map Layers
* Vector Layers
* Polygon Layers
* Icon Layers

...and more to come! See our roadmap at [openmobilemaps.io](https://openmobilemaps.io)

## Getting started

Get started using Open Mobiles Maps by integrating a map into an Android or iOS project.

[Readme Android](./android/)

[Readme iOS](./ios/)

Standalone `LineLayer` lines automatically follow the active terrain on 3D maps.
Coordinate altitude is an offset above the terrain in meters; use zero to drape a
line on the surface. Lines subdivide to the loaded DEM resolution and refresh as
terrain tiles change. Without terrain coverage, supplied altitudes are preserved.
2D rendering is unchanged.

## Command-line rendering

Use `omm-render` for offscreen rendering. Choose Metal or OpenGL according to the task, not
just the host OS; the executable path selects the backend.

- [Renderer selection for agents](../.github/copilot-instructions.md#choosing-a-renderer)
- [Native macOS/Metal CLI](./ios/cli/README.md)
- [Linux/OpenGL CLI and macOS Docker wrapper](./jvm/readme.md)

## Architecture

[Architecture](./docs/architecture.md) describes, how C++ is used to shared most of the codebase between the two platforms.

## Visual testing

[Agent-Assisted Visual Testing with MapRenderCLI](./docs/map-render-cli-visual-testing.md)
describes how agents should generate and visually validate review images without
maintaining fixed scenarios or automated golden-image tests.

## Testing
This project is tested with BrowserStack.

## License
This project is licensed under the terms of the MPL 2 license. See the [LICENSE](LICENSE) file.
