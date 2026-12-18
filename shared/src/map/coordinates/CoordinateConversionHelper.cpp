/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#include "CoordinateConversionHelper.h"
#include "CoordinateConverterInterface.h"
#include "CoordinateSystemIdentifiers.h"
#include "DefaultSystemToRenderConverter.h"
#include "EPSG2056ToEPGS21781Converter.h"
#include "EPSG2056ToEPSG4326Converter.h"
#include "EPSG21781ToEPGS2056Converter.h"
#include "EPSG3857ToEPSG4326Converter.h"
#include "EPSG3857ToEPSG2056Converter.h"
#include "EPSG4326ToEPSG2056Converter.h"
#include "EPSG4326ToEPSG3857Converter.h"
#include "EPSG4326ToEPSG4326System2DConverter.h"
#include "EPSG4326System2DToEPSG4326Converter.h"
#include "EPSG4326ToUnitSphereConverter.h"
#include "UnitSphereToEPSG4326Converter.h"
#include "EPSG3857ToUnitSphereConverter.h"
#include "UnitSphereToEPSG3857Converter.h"
#include <vector>

namespace {

class ComposedCoordinateConverter : public CoordinateConverterInterface {
  public:
    ComposedCoordinateConverter(std::vector<std::shared_ptr<CoordinateConverterInterface>> steps)
        : steps(std::move(steps)), from(this->steps.front()->getFrom()), to(this->steps.back()->getTo()) {}

    Coord convert(const Coord &coordinate) override {
        Coord intermediate = coordinate;
        for (const auto &step : steps) {
            intermediate = step->convert(intermediate);
        }
        return intermediate;
    }

    int32_t getFrom() override { return from; }
    int32_t getTo() override { return to; }

  private:
    std::vector<std::shared_ptr<CoordinateConverterInterface>> steps;
    int32_t from;
    int32_t to;
};

} // namespace

/**
 * This instance is independent of the map and does not know about the rendering system.
 * It can not be used to convert coordinates into rendering space.
 */
std::shared_ptr<CoordinateConversionHelperInterface> CoordinateConversionHelperInterface::independentInstance() {
    static std::shared_ptr<CoordinateConversionHelperInterface> singleton;
    if (singleton)
        return singleton;
    singleton = std::make_shared<CoordinateConversionHelper>();
    return singleton;
}

CoordinateConversionHelper::CoordinateConversionHelper(MapCoordinateSystem mapCoordinateSystem, bool enforceLtrTtb)
    : enforceLtrTtb(enforceLtrTtb) {
    auto rsc = std::make_shared<DefaultSystemToRenderConverter>(mapCoordinateSystem, enforceLtrTtb);
    atomicConverters[{rsc->getFrom(), rsc->getTo()}] = rsc;
    addDefaultConverters();
}

/**
 * This instance is independent of the map and does not know about the rendering system.
 * It can not be used to convert coordinates into rendering space.
 */
CoordinateConversionHelper::CoordinateConversionHelper() { addDefaultConverters(); }

void CoordinateConversionHelper::addDefaultConverters() {
    auto add = [this](std::shared_ptr<CoordinateConverterInterface> converter) {
        atomicConverters[{converter->getFrom(), converter->getTo()}] = std::move(converter);
    };
    add(std::make_shared<EPSG4326ToEPSG3857Converter>());
    add(std::make_shared<EPSG3857ToEPSG4326Converter>());
    add(std::make_shared<EPSG3857ToEPSG2056Converter>());
    add(std::make_shared<EPSG2056ToEPSG4326Converter>());
    add(std::make_shared<EPSG4326ToEPSG2056Converter>());
    add(std::make_shared<EPSG4326ToEPSG4326System2DConverter>());
    add(std::make_shared<EPSG4326System2DToEPSG4326Converter>());
    add(std::make_shared<EPSG2056ToEPGS21781Converter>());
    add(std::make_shared<EPSG21781ToEPGS2056Converter>());
    add(std::make_shared<EPSG4326ToUnitSphereConverter>());
    add(std::make_shared<UnitSphereToEPSG4326Converter>());
    add(std::make_shared<EPSG3857ToUnitSphereConverter>());
    add(std::make_shared<UnitSphereToEPSG3857Converter>());
    rebuildComposedConverters();
}

void CoordinateConversionHelper::registerConverter(const std::shared_ptr<CoordinateConverterInterface> &converter) {
    std::lock_guard<std::recursive_mutex> lock(converterMutex);
    atomicConverters[{converter->getFrom(), converter->getTo()}] = converter;
    rebuildComposedConverters();
}

Coord CoordinateConversionHelper::convert(const int32_t to, const Coord &coordinate) {
    if (coordinate.systemIdentifier == to) {
        return coordinate;
    }

    std::shared_ptr<CoordinateConverterInterface> converter;
    {
        std::lock_guard<std::recursive_mutex> lock(converterMutex);
        if (lastConverter && coordinate.systemIdentifier == lastFrom && to == lastTo) {
            converter = lastConverter;
        } else {
            auto c = fromToConverterMap.find({coordinate.systemIdentifier, to});
            if (c != fromToConverterMap.end()) {
                lastFrom = coordinate.systemIdentifier;
                lastTo = to;
                lastConverter = c->second;
                converter = c->second;
            }
        }
    }
    // Keep the selected converter alive while allowing registration and other maps
    // to proceed independently of the conversion itself.
    if (converter) {
        return converter->convert(coordinate);
    }

    abort();
}

RectCoord CoordinateConversionHelper::convertRect(const int32_t to, const RectCoord &rect) {
    return RectCoord(convert(to, rect.topLeft), convert(to, rect.bottomRight));
}

RectCoord CoordinateConversionHelper::convertRectToRenderSystem(const RectCoord &rect) {
    auto topLeft = convertToRenderSystem(rect.topLeft);
    auto bottomRight = convertToRenderSystem(rect.bottomRight);
    return RectCoord(topLeft, bottomRight);
}

Coord CoordinateConversionHelper::convertToRenderSystem(const Coord &coordinate) {
    if (coordinate.systemIdentifier == CoordinateSystemIdentifiers::RENDERSYSTEM()) {
        return coordinate;
    }
    return convert(CoordinateSystemIdentifiers::RENDERSYSTEM(), coordinate);
}

QuadCoord CoordinateConversionHelper::convertQuad(const int32_t to, const QuadCoord &quad) {
    Coord topLeft = convert(to, quad.topLeft);
    Coord topRight = convert(to, quad.topRight);
    Coord bottomRight = convert(to, quad.bottomRight);
    Coord bottomLeft = convert(to, quad.bottomLeft);
    if (enforceLtrTtb) {
    bool ltr = topRight.x > topLeft.x;
    bool ttb = bottomLeft.y > topLeft.y;
    if (ltr) {
        if (ttb) {
            return QuadCoord(topLeft, topRight, bottomRight, bottomLeft);
        } else {
            return QuadCoord(bottomLeft, bottomRight, topRight, topLeft);
        }
    } else {
        if (ttb) {
            return QuadCoord(topRight, topLeft, bottomLeft, bottomRight);
        } else {
            return QuadCoord(bottomRight, bottomLeft, topLeft, topRight);
        }
    }
    } else {
        return QuadCoord(topLeft, topRight, bottomRight, bottomLeft);
    }
}

QuadCoord CoordinateConversionHelper::convertQuadToRenderSystem(const QuadCoord &quad) {
    return convertQuad(CoordinateSystemIdentifiers::RENDERSYSTEM(), quad);
}

void CoordinateConversionHelper::rebuildComposedConverters() {
    lastConverter.reset();
    fromToConverterMap = atomicConverters;

    std::vector<std::shared_ptr<CoordinateConverterInterface>> atomics;
    atomics.reserve(atomicConverters.size());
    for (const auto &entry : atomicConverters) {
        atomics.push_back(entry.second);
    }

    auto tryAdd = [&](std::vector<std::shared_ptr<CoordinateConverterInterface>> steps) {
        const int32_t from = steps.front()->getFrom();
        const int32_t to = steps.back()->getTo();
        if (from == to || fromToConverterMap.count({from, to}) != 0) {
            return;
        }
        fromToConverterMap[{from, to}] = std::make_shared<ComposedCoordinateConverter>(std::move(steps));
    };

    for (const auto &a : atomics) {
        for (const auto &b : atomics) {
            if (a->getTo() == b->getFrom()) {
                tryAdd({a, b});
            }
        }
    }

    for (const auto &a : atomics) {
        for (const auto &b : atomics) {
            for (const auto &c : atomics) {
                if (a->getTo() == b->getFrom() && b->getTo() == c->getFrom()) {
                    tryAdd({a, b, c});
                }
            }
        }
    }

    for (const auto &a : atomics) {
        for (const auto &b : atomics) {
            for (const auto &c : atomics) {
                for (const auto &d : atomics) {
                    if (a->getTo() == b->getFrom() && b->getTo() == c->getFrom() && c->getTo() == d->getFrom()) {
                        tryAdd({a, b, c, d});
                    }
                }
            }
        }
    }
}
