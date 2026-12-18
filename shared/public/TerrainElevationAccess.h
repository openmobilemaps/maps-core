#pragma once

#include "Coord.h"
#include "Vec2F.h"
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

class Tiled2dMapElevationProvider;
class MapCamera3dInterface;

// Live, CPU-only access to currently loaded DEM data. Implementations must be
// thread-safe: planning and frame clearance checks may sample concurrently.
// Missing heights are NaN; sampling never loads or retains additional tiles.
class TerrainElevationReader {
  public:
    virtual ~TerrainElevationReader() = default;
    virtual std::vector<double> sample(const std::vector<Coord> &coordinates) const = 0;
};

// Internal C++ bridge. Call these methods on the camera's owning thread only.
class TerrainElevationAccess {
  public:
    virtual ~TerrainElevationAccess() = default;
    static std::shared_ptr<TerrainElevationAccess> fromCamera3dInterface(const std::shared_ptr<MapCamera3dInterface> &camera);
    virtual uint64_t terrainElevationRevision() = 0;
    virtual std::shared_ptr<TerrainElevationReader> terrainElevationReader() const = 0;
    virtual std::optional<Coord> terrainFromScreenPosition(const Vec2F &screenPosition, bool includeAboveEye) = 0;
};

std::shared_ptr<TerrainElevationReader>
makeTerrainElevationReader(const std::vector<std::shared_ptr<Tiled2dMapElevationProvider>> &providers);
