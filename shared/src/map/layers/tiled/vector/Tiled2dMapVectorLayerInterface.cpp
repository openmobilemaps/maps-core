/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#include <Tiled2dMapVectorLayerInterface.h>

#include "Tiled2dMapVectorLayer.h"

#include "Tiled2dMapVectorLayerParserHelper.h"

std::shared_ptr <Tiled2dMapVectorLayerInterface>
Tiled2dMapVectorLayerInterface::createFromStyleJson(const std::string &layerName,
                                                    const std::string &path,
                                                    const std::vector <std::shared_ptr<::LoaderInterface>> &loaders,
                                                    const std::shared_ptr<::FontLoaderInterface> &fontLoader) {
    return createExplicitly(layerName, path, std::nullopt, loaders, fontLoader, nullptr, std::nullopt, nullptr, std::nullopt);
}


std::shared_ptr<Tiled2dMapVectorLayerInterface>
Tiled2dMapVectorLayerInterface::createExplicitly(const std::string &layerName,
                                                 const std::optional<std::string> &styleJson,
                                                 std::optional<bool> localStyleJson,
                                                 const std::vector<std::shared_ptr<::LoaderInterface>> &loaders,
                                                 const std::shared_ptr<::FontLoaderInterface> &fontLoader,
                                                 const std::shared_ptr<Tiled2dMapVectorLayerLocalDataProviderInterface> &localDataProvider,
                                                 const std::optional<::Tiled2dMapZoomInfoOverrides> &zoomInfoOverrides,
                                                 const std::shared_ptr<Tiled2dMapVectorLayerSymbolDelegateInterface> &symbolDelegate, const std::optional<std::unordered_map<std::string, std::string>> & sourceUrlParams) {

    const auto urlParams = sourceUrlParams.value_or(std::unordered_map<std::string, std::string>());

    if (!styleJson && !localDataProvider) return nullptr;
    const bool local = localStyleJson.value_or(false);
    if (local || localDataProvider) {
        auto stringTable = std::make_shared<StringInterner>(ValueKeys::newStringInterner());
        try {
            auto provided = localDataProvider ? localDataProvider->getStyleJson() : std::nullopt;
            if (!provided && local) provided = styleJson;
            if (provided) {
                const auto result = Tiled2dMapVectorLayerParserHelper::parseStyleJsonFromString(
                    layerName, *provided, localDataProvider, loaders, stringTable, urlParams);
                if (result.status == LoaderStatus::OK && result.mapDescription) {
                    return std::make_shared<Tiled2dMapVectorLayer>(layerName, result.mapDescription, stringTable, loaders,
                                                                  fontLoader, zoomInfoOverrides, symbolDelegate, localDataProvider, urlParams);
                }
            }
        } catch (...) {
            // The loading task retries the provider and reports failures to the app.
        }
    }
    return std::make_shared<Tiled2dMapVectorLayer>(layerName, local ? std::nullopt : styleJson,
                                                  local ? styleJson : std::nullopt, loaders, fontLoader,
                                                  zoomInfoOverrides, symbolDelegate, urlParams, localDataProvider);
}
