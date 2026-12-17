#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
sdk_dir="$PWD"
test_dir=$(mktemp -d /private/tmp/quad-geometry-tests.XXXXXX)
trap 'rm -rf "$test_dir"' EXIT
mkdir "$test_dir/MapCoreSharedModule"

# Use the real Djinni value types and Swift geometry sources without compiling shaders.
for record in MCVec3D MCQuad3dD MCRectD; do
    cp "$sdk_dir/bridging/ios/$record.h" "$test_dir/MapCoreSharedModule/"
    xcrun clang++ -fobjc-arc -std=c++20 -c "$sdk_dir/bridging/ios/$record.mm" -o "$test_dir/$record.o"
done
cat > "$test_dir/MapCoreSharedModule/module.modulemap" <<'MODULE'
module MapCoreSharedModule {
    header "MCVec3D.h"
    header "MCQuad3dD.h"
    header "MCRectD.h"
    export *
}
MODULE
xcrun swiftc -O -enable-testing -emit-library -emit-module -module-name MapCore \
    -module-cache-path "$test_dir/modules" -I "$test_dir" \
    -emit-module-path "$test_dir/MapCore.swiftmodule" \
    "$sdk_dir/ios/graphics/Model/Vertex3DTexture.swift" \
    "$sdk_dir/ios/graphics/Model/Quad/Quad2dGeometry.swift" \
    "$sdk_dir/ios/graphics/Model/Quad/Quad2dIndexBuffers.swift" \
    "$sdk_dir/ios/graphics/Helpers/MCVec3D+Float.swift" \
    "$sdk_dir/ios/graphics/Helpers/MCRectD+Float.swift" \
    "$test_dir/MCVec3D.o" "$test_dir/MCQuad3dD.o" "$test_dir/MCRectD.o" -lc++ \
    -o "$test_dir/libMapCore.dylib"
cat > "$test_dir/TestMain.swift" <<'SWIFT'
import XCTest
@main enum TestMain {
    static func main() {
        let suite = XCTestSuite(name: "Quad geometry and shared indices")
        suite.addTest(Quad2dGeometryTests.defaultTestSuite)
        suite.addTest(Quad2dIndexBuffersTests.defaultTestSuite)
        suite.run()
        guard let result = suite.testRun, result.executionCount == 5, result.hasSucceeded else { exit(1) }
    }
}
SWIFT
xctest_developer="$(xcode-select -p)/Platforms/MacOSX.platform/Developer"
xctest_frameworks="$xctest_developer/Library/Frameworks"
xcrun swiftc -O -parse-as-library -module-cache-path "$test_dir/modules" \
    -I "$test_dir" -L "$test_dir" -lMapCore -F "$xctest_frameworks" \
    -I "$xctest_developer/usr/lib" -L "$xctest_developer/usr/lib" \
    -Xlinker -rpath -Xlinker "$test_dir" \
    -Xlinker -rpath -Xlinker "$xctest_frameworks" \
    -Xlinker -rpath -Xlinker "$xctest_developer/usr/lib" \
    "$sdk_dir/iosTests/Quad2dGeometryTests.swift" "$sdk_dir/iosTests/Quad2dIndexBuffersTests.swift" \
    "$test_dir/TestMain.swift" -o "$test_dir/tests"
"$test_dir/tests"
