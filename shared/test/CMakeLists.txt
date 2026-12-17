cmake_minimum_required(VERSION 3.24.0)
project(mapscore_shared_test
  LANGUAGES CXX
)

include(../../cxx.cmake)
include(../../catch2.cmake)

###
# mapscore library built specifically for testing
###
include(../../maps-core.cmake)
add_library_mapscore(mapscore STATIC WITHOUT_GL)
target_compile_definitions(mapscore PRIVATE CATCH_TESTING=1)

###
# mapscore tests
###
add_library(mapscore_testobjs OBJECT
  "TestActor.cpp"
  "TestVectorReadyManager.cpp"
  "TestScopedMapLifecycle.cpp"
  "TestLayerGroup.cpp"
  "TestBackgroundGridRange.cpp"
  "TestBackgroundGridCost.cpp"
  "TestCoordinateConversionCache.cpp"
  "TestCamera3dConfigFactory.cpp"
  "TestCameraDepthRange.cpp"
  "TestCollisionUtil.cpp"
  "TestCirclePointOwnership.cpp"
  "TestSymbolTileHandoff.cpp"
  "TestSymbolDepthSnapshot.cpp"
  "TestSymbolIconPlacement.cpp"
  "TestDefaultAnimator.cpp"
  "TestExpressionSuite.cpp"
  "TestGeoJsonParser.cpp"
  "TestGeobufParser.cpp"
  "TestGeometryHandler.cpp"
  "TestFillExtrusion.cpp"
  "TestFillExtrusionBenchmark.cpp"
  "TestInternedString.cpp"
  "TestLineTerrain.cpp"
  "TestLineWidthTerrain.cpp"
  "TestLineWidthBenchmark.cpp"
  "TestLineOffset.cpp"
  "TestMapPitchedLabelProjection.cpp"
  "TestSymbolTerrainElevation.cpp"
  "TestVerticalLine.cpp"
  "TestLineGradient.cpp"
  "TestVectorLineTerrain.cpp"
  "TestGlyphPbf.cpp"
  "TestMapScene.cpp"
  "TestMapCameraOrbit.cpp"
  "TestMapTerrain.cpp"
  "TestMeshShading.cpp"
  "TestTerrainMesh.cpp"
  "TestOwnedBytes.cpp"
  "TestReleasableAllocator.cpp"
  "TestRenderObject.cpp"
  "TestStyleParser.cpp"
  "TestVectorLayerLoading.cpp"
  "TestSymbolAnimationCoordinatorMap.cpp"
  "TestSymbolLinePlacement.cpp"
  "TestTavIndex.cpp"
  "TestTileSource.cpp"
  "TestTileGeometryCache.cpp"
  "TestTriangleMeshProjection.cpp"
  "TestTriangleMeshVisibility.cpp"
  "TestTwoFingerTiltGesture.cpp"
  "TestValueEvaluate.cpp"
  "TestVectorSet.cpp"
  "helper/TestData.cpp"
  "helper/TestLocalDataProvider.h"
)
# Use mapscore _private_ include to allow testing functionality declared in internal headers.
# Use regex to reconstruct -I vs -isystem for external libs. Not nice, but cant find other cmake way.
target_include_directories(mapscore_testobjs SYSTEM PRIVATE
  "$<FILTER:$<TARGET_PROPERTY:mapscore,INCLUDE_DIRECTORIES>,INCLUDE,../external>"
)
target_include_directories(mapscore_testobjs PRIVATE
  "$<FILTER:$<TARGET_PROPERTY:mapscore,INCLUDE_DIRECTORIES>,EXCLUDE,../external>"
)
cmake_path(SET TESTDATA_DIR "data/")
cmake_path(ABSOLUTE_PATH TESTDATA_DIR NORMALIZE)
target_compile_definitions(mapscore_testobjs PRIVATE 
  OPENMOBILEMAPS_TESTDATA_DIR=${TESTDATA_DIR}
)
openmobilemaps__target_default_compile_options(mapscore_testobjs)
target_compile_options(mapscore_testobjs BEFORE PRIVATE -Wall)
target_compile_options(mapscore_testobjs PRIVATE -Wno-deprecated-declarations)
target_link_libraries(mapscore_testobjs PUBLIC mapscore Catch2::Catch2)

# Check the satellite-module include boundary without MapCore's private paths.
add_library(mapscore_line_header_check OBJECT "TestLineTerrainHeaders.cpp")
target_link_libraries(mapscore_line_header_check PRIVATE mapscore)
openmobilemaps__target_default_compile_options(mapscore_line_header_check)
add_dependencies(mapscore_testobjs mapscore_line_header_check)

###
# mapscore Catch2 executable
###
add_executable(mapscore_tests $<TARGET_OBJECTS:mapscore_testobjs>)
target_link_libraries(mapscore_tests mapscore_testobjs Catch2::Catch2WithMain)
set_target_properties(mapscore_tests PROPERTIES OUTPUT_NAME tests)
