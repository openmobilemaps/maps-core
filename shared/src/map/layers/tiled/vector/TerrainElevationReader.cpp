#include "TerrainElevationAccess.h"
#include "Tiled2dMapElevationProvider.h"
#include <cmath>
#include <limits>

namespace {
class Reader final : public TerrainElevationReader {
    // Retain providers, not their tiles. Their live tile set remains layer-owned.
    const std::vector<std::shared_ptr<Tiled2dMapElevationProvider>> providers;
  public:
    explicit Reader(std::vector<std::shared_ptr<Tiled2dMapElevationProvider>> providers)
        : providers(std::move(providers)) {}
    std::vector<double> sample(const std::vector<Coord> &coordinates) const override {
        std::vector<double> values(coordinates.size(), std::numeric_limits<double>::quiet_NaN());
        for (const auto &provider : providers) {
            const auto heights = provider->sampleElevations(coordinates);
            for (size_t i = 0; i < values.size(); ++i)
                if (!std::isfinite(values[i]) && std::isfinite(heights[i])) values[i] = heights[i];
        }
        return values;
    }
};
}

std::shared_ptr<TerrainElevationReader>
makeTerrainElevationReader(const std::vector<std::shared_ptr<Tiled2dMapElevationProvider>> &providers) {
    return std::make_shared<Reader>(providers);
}
