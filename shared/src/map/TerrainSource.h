#pragma once

#include "TerrainSourceInterface.h"
#include "RasterDemEncoding.h"

class Tiled2dMapLayer;

class TerrainSource final : public TerrainSourceInterface {
public:
    TerrainSource(std::shared_ptr<Tiled2dMapLayerConfig> config,
                  std::vector<std::shared_ptr<LoaderInterface>> loaders,
                  RasterDemEncoding encoding, double exaggeration, std::optional<std::string> availabilityUrl);

    std::shared_ptr<Tiled2dMapLayer> createAttachment() const;

private:
    const std::shared_ptr<Tiled2dMapLayerConfig> config;
    const std::vector<std::shared_ptr<LoaderInterface>> loaders;
    const RasterDemEncoding encoding;
    const double exaggeration;
    const std::optional<std::string> availabilityUrl;
};
