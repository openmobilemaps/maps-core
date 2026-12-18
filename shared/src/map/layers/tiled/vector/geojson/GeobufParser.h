/*
 * Copyright (c) 2026 Ubique Innovation AG <https://www.ubique.ch>
 * SPDX-License-Identifier: MPL-2.0
 */
#pragma once

#include "GeoJsonTypes.h"
#include "StringInterner.h"
#include <cstddef>
#include <span>

class GeobufParser {
public:
    /** Decode Geobuf directly into map geometry; repeated numeric fields must be packed.
     * Throws on malformed or unsupported data. */
    static std::shared_ptr<GeoJson> getGeoJson(std::span<const std::byte> data, StringInterner &stringTable);
};
