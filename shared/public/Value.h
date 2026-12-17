/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#pragma once

#include "UnitBezier.h"
#include "Color.h"
#include <functional>
#include <unordered_set>
#include <unordered_map>
#include <set>
#include <map>
#include <vector>
#include <tuple>
#include <type_traits>
#include <typeindex>
#include <vtzero/vector_tile.hpp>
#include <cmath>
#include <variant>
#include <limits>
#include <cctype>
#include <algorithm>
#include "HashedTuple.h"
#include "Vec2F.h"
#include "Anchor.h"
#include "TextJustify.h"
#include "FormattedStringEntry.h"
#include "LineCapType.h"
#include "LineJoinType.h"
#include "TextTransform.h"
#include "TextSymbolPlacement.h"
#include <sstream>
#include "ColorUtil.h"
#include <string>
#include "VectorLayerFeatureInfo.h"
#include "SymbolAlignment.h"
#include "IconTextFit.h"
#include "BlendMode.h"
#include "SymbolZOrder.h"
#include "ValueVariant.h"
#include "Tiled2dMapVectorStateManager.h"
#include "ValueKeys.h"
#include "VectorSet.h"
#include "InternedString.h"
#include "ZoomRange.h"
#include "SpriteIconId.h"
#include <iomanip>
#include <memory>
#include <utility>
#include <optional>

#include "Logger.h"

namespace std {
    template <>
    struct hash<Color> {
        size_t operator()(const Color &c) const {
            return std::hash<std::tuple<float, float, float, float>>()({c.r, c.g, c.b, c.a});
        }
    };

    template <>
    struct hash<std::vector<float>> {
        size_t operator()(const std::vector<float> &vector) const {
            size_t hash = 0;
            for(auto const &val: vector) {
                std::hash_combine(hash, std::hash<float>{}(val));
            }
            return hash;
        }
    };

    template <>
    struct hash<std::vector<std::string>> {
        size_t operator()(const std::vector<std::string> &vector) const {
            size_t hash = 0;
            for(auto const &val: vector) {
                std::hash_combine(hash, std::hash<std::string>{}(val));
            }
            return hash;
        }
    };

    template <>
    struct hash<std::vector<FormattedStringEntry>> {
        size_t operator()(const std::vector<FormattedStringEntry> &vector) const {
            size_t hash = 0;
            for(auto const &val: vector) {
                std::hash_combine(hash, std::hash<std::string>{}(val.text));
                std::hash_combine(hash, std::hash<float>{}(val.scale));
            }
            return hash;
        }
    };
}

struct property_value_mapping : vtzero::property_value_mapping {
    using float_type = double;
    using uint_type = int64_t;
};

class FeatureContext {
public:
    using keyType = InternedString;
    using valueType = ValueVariant;
    using mapType = std::vector<std::pair<keyType, valueType>>;

    mapType propertiesMap;

public:
    uint64_t identifier;
    vtzero::GeomType geomType;
    bool hasCustomId = false;

    FeatureContext() {}

    FeatureContext(const FeatureContext &other)
        : propertiesMap(other.propertiesMap)
        , geomType(other.geomType)
        , identifier(other.identifier)
        , hasCustomId(other.hasCustomId) {}

    FeatureContext(FeatureContext &&other)
        : propertiesMap(std::move(other.propertiesMap))
        , geomType(other.geomType)
        , identifier(other.identifier)
        , hasCustomId(other.hasCustomId) {}

    FeatureContext(vtzero::GeomType geomType,
                   mapType propertiesMap,
                   uint64_t identifier)
        : propertiesMap(std::move(propertiesMap))
        , geomType(geomType)
        , identifier(identifier)
        , hasCustomId(true)
    {}

    FeatureContext(vtzero::GeomType geomType,
                   mapType propertiesMap,
                   const std::string &stringIdentifier)
        : propertiesMap(std::move(propertiesMap))
        , geomType(geomType)
    {
        size_t hash = 0;
        std::hash_combine(hash, std::hash<std::string>{}(stringIdentifier));
        identifier = hash;
        hasCustomId = true;
    }

    // Convenience construction from vtzero::feature.
    // NOTE: key stings are indexed for the vtzero::layer and can be used to avoid re-hashing. See Tiled2dMapVectorSource.
    FeatureContext(StringInterner &stringTable, vtzero::feature const &feature)
    {
        geomType = feature.geometry_type();

        feature.for_each_property([this, &stringTable] (const vtzero::property& p) {
            auto key = stringTable.add(std::string{p.key()});
            this->propertiesMap.push_back(std::make_pair(key, vtzero::convert_property_value<ValueVariant, property_value_mapping>(p.value())));
            return true;
        });

        if (feature.has_id()) {
            identifier = feature.id();
            hasCustomId = true;
        } else {
            size_t hash = 0;
            for(auto const &[key, val]: propertiesMap) {
                std::hash_combine(hash, std::hash<valueType>{}(val));
            }
            identifier = hash;
        }
    };

    // identifier and $type are derived from the identifier/geomType members instead of being
    // materialised as propertiesMap entries, saving two ~40-byte entries per feature.
    static const char *typeStringForGeomType(vtzero::GeomType geomType) {
        switch (geomType) {
            case vtzero::GeomType::LINESTRING: return "LineString";
            case vtzero::GeomType::POINT: return "Point";
            case vtzero::GeomType::POLYGON: return "Polygon";
            case vtzero::GeomType::UNKNOWN: return "Unknown";
        }
        return "Unknown";
    }

    // vtzero::GeomType has exactly 4 possible values (0-3, see vtzero/types.hpp), so there are
    // only 4 possible $type strings in the whole process -- build each exactly once instead of
    // constructing a fresh ValueVariant on every lookup, and let getValue() return a reference
    // straight into this table. Function-local statics are thread-safe to initialize (C++11
    // "magic statics"), and never mutated afterwards, so concurrent reads need no locking.
    static const ValueVariant &typeValueForGeomType(vtzero::GeomType geomType) {
        static const ValueVariant values[] = {
            ValueVariant(std::string(typeStringForGeomType(vtzero::GeomType::UNKNOWN))),
            ValueVariant(std::string(typeStringForGeomType(vtzero::GeomType::POINT))),
            ValueVariant(std::string(typeStringForGeomType(vtzero::GeomType::LINESTRING))),
            ValueVariant(std::string(typeStringForGeomType(vtzero::GeomType::POLYGON))),
        };
        const auto index = static_cast<size_t>(geomType);
        return index < (sizeof(values) / sizeof(values[0])) ? values[index] : values[0];
    }

    // IDENTIFIER_KEY is the one synthetic key getValue() genuinely can't serve by reference --
    // unlike $type, identifiers aren't drawn from a small fixed set, so there's nothing shared to
    // reference. Callers that may see it special-case it at the call site (mirroring how ZOOM is
    // already special-cased in GetPropertyValue::evaluate) via getIdentifierValue() instead of
    // going through getValue(). Cheap either way: a fresh int64_t wrap, no heap allocation.
    ValueVariant getIdentifierValue() const {
        if (!hasCustomId) {
            return ValueVariant(std::monostate{});
        }
        return int64_t(identifier);
    }

    bool contains(InternedString key) const {
        if (key == ValueKeys::IDENTIFIER_KEY || key == ValueKeys::TYPE_KEY) {
            return true;
        }

        for(const auto& p : propertiesMap) {
            if(p.first == key) {
                return true;
            }
        }

        return false;
    }

    const ValueVariant &getValue(InternedString key) const {
        if (key == ValueKeys::TYPE_KEY) {
            return typeValueForGeomType(geomType);
        }

        for(const auto& p : propertiesMap) {
            if(p.first == key) {
                return p.second;
            }
        }

        static const ValueVariant emptyValue = std::monostate();
        return emptyValue;
    }

    ValueVariant firstStringProperty(const std::vector<InternedString> &keys) const {
        for (const auto key : keys) {
            const auto *text = std::get_if<std::string>(&getValue(key));
            if (text && !text->empty()) return *text;
        }
        return std::monostate{};
    }

    VectorLayerFeatureInfo getFeatureInfo(const StringInterner &stringTable) const {
        std::string identifier = std::to_string(this->identifier);
        std::unordered_map<std::string, VectorLayerFeatureInfoValue> properties;
        properties.insert({ValueKeys::IDENTIFIER_KEY_STR, VectorLayerFeatureInfoValue(std::nullopt, std::nullopt, int64_t(this->identifier), std::nullopt, std::nullopt, std::nullopt, std::nullopt)});
        properties.insert({ValueKeys::TYPE_KEY_STR, VectorLayerFeatureInfoValue(std::string(typeStringForGeomType(geomType)), std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt)});
        for(const auto &[key, val]: propertiesMap) {
            properties.insert({
                stringTable.get(key),
                std::visit(overloaded {
                    [](const std::string &val){
                        return VectorLayerFeatureInfoValue(val, std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt);
                    },
                    [](double val){
                        return VectorLayerFeatureInfoValue(std::nullopt, val, std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt);
                    },
                    [](int64_t val){
                        return VectorLayerFeatureInfoValue(std::nullopt, std::nullopt, val, std::nullopt, std::nullopt, std::nullopt, std::nullopt);
                    },
                    [](bool val){
                        return VectorLayerFeatureInfoValue(std::nullopt, std::nullopt, std::nullopt, val, std::nullopt, std::nullopt, std::nullopt);
                    },
                    [](const Color &val){
                        return VectorLayerFeatureInfoValue(std::nullopt, std::nullopt, std::nullopt, std::nullopt, val, std::nullopt, std::nullopt);
                    },
                    [](const std::vector<float> &val){
                        return VectorLayerFeatureInfoValue(std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt, val, std::nullopt);
                    },
                    [](const std::vector<std::string> &val){
                        return VectorLayerFeatureInfoValue(std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt,  std::nullopt, val);
                    },
                    [](const std::vector<FormattedStringEntry> &val){
                        std::vector<std::string> strings;
                        for (const auto &string: val) {
                            strings.push_back(string.text);
                        }
                        return VectorLayerFeatureInfoValue( std::nullopt,  std::nullopt,  std::nullopt,  std::nullopt,  std::nullopt,  std::nullopt,  strings);
                    },
                    [](const std::monostate &val) {
                        return VectorLayerFeatureInfoValue( std::nullopt,  std::nullopt,  std::nullopt,  std::nullopt,  std::nullopt,  std::nullopt,  std::nullopt);
                    }
                }, val)
            });
        }
        return VectorLayerFeatureInfo(identifier, properties);
    }

    bool operator==(const FeatureContext &o) const { return propertiesMap == o.propertiesMap; }
};


// The Evaluation Context is needed to evaluate Value properties.
// Please note that all members are only references; therefore, they have to be kept alive
// as long as the evaluation context is used.
class EvaluationContext {
public:
    double lineProgress = 0.0;
    const std::optional<double> zoomLevel;
    const double dpFactor;
    const FeatureContext* const feature;
    const Tiled2dMapVectorStateManager* const featureStateManager;

    EvaluationContext(const EvaluationContext &context, const Tiled2dMapVectorStateManager *state)
        : lineProgress(context.lineProgress), zoomLevel(context.zoomLevel), dpFactor(context.dpFactor), feature(context.feature), featureStateManager(state) {}

    EvaluationContext(const double zoomLevel,
                      const double dpFactor,
                      // XXX: reference to shared ptr is effectively equivalent to raw pointer
                      const std::shared_ptr<FeatureContext> &feature,
                      const std::shared_ptr<Tiled2dMapVectorStateManager> &featureStateManager) :
        zoomLevel(zoomLevel), dpFactor(dpFactor), feature(feature.get()), featureStateManager(featureStateManager.get()) {}
    
    // Evaluation context without zoomLevel
    // Zoom-dependent expressions will evaluate to invalid ValueVariant (i.e. std::monostate{})
    EvaluationContext(const double dpFactor,
                      const FeatureContext* feature,
                      Tiled2dMapVectorStateManager *featureStateManager) :
        zoomLevel(std::nullopt), dpFactor(dpFactor), feature(feature), featureStateManager(featureStateManager) {}
};


class UsedKeysCollection {
public:
    VectorSet<InternedString> usedKeys;
    VectorSet<InternedString> featureStateKeys;
    VectorSet<InternedString> globalStateKeys;
    VectorSet<std::string> propertyPrefixes;

    UsedKeysCollection() {};

    UsedKeysCollection(VectorSet<InternedString> &&usedKeys) : usedKeys(std::move(usedKeys)) {};

    UsedKeysCollection(VectorSet<InternedString> &&usedKeys,
                       VectorSet<InternedString> &&featureStateKeys,
                       VectorSet<InternedString> &&globalStateKeys)
            : usedKeys(std::move(usedKeys)),
              featureStateKeys(std::move(featureStateKeys)),
              globalStateKeys(std::move(globalStateKeys)) {};

    void includeOther(const UsedKeysCollection &other) {
        usedKeys.insertSet(other.usedKeys);
        featureStateKeys.insertSet(other.featureStateKeys);
        globalStateKeys.insertSet(other.globalStateKeys);
        propertyPrefixes.insertSet(other.propertyPrefixes);
    };

    bool isStateDependant() const {
        return !(featureStateKeys.empty() && globalStateKeys.empty());
    };

    bool containsUsedKey(InternedString key) const {
        return usedKeys.contains(key);
    }

    bool empty() const {
        return usedKeys.empty() && propertyPrefixes.empty() && featureStateKeys.empty() && globalStateKeys.empty();
    }

    bool onlyGlobalStateDependant() {
        return usedKeys.empty() && propertyPrefixes.empty() && featureStateKeys.empty() && !globalStateKeys.empty();
    }

    size_t size() const {
        return usedKeys.size() + propertyPrefixes.size() + featureStateKeys.size() + globalStateKeys.size();
    }

    bool covers(const UsedKeysCollection &other) {
        return usedKeys.covers(other.usedKeys) && propertyPrefixes.covers(other.propertyPrefixes) &&
               featureStateKeys.covers(other.featureStateKeys) &&
               globalStateKeys.covers(other.globalStateKeys);
    }

    size_t getHash(const EvaluationContext &context) const {
        size_t hash = 0;
        if (context.feature) {
            for (const auto &[propertyKey, propertyValue] : context.feature->propertiesMap) {
                if (containsUsedKey(propertyKey)) {
                    std::hash_combine(hash, std::hash<FeatureContext::valueType>{}(propertyValue));
                }
            }
            // Tile style groups must remain distinct when a later cascade selects a different suffix.
            for (const auto &prefix : propertyPrefixes) {
                if (prefix.empty() || !context.featureStateManager) {
                    for (const auto &[key, value] : context.feature->propertiesMap) {
                        std::hash_combine(hash, key.id());
                        std::hash_combine(hash, std::hash<ValueVariant>{}(value));
                    }
                    continue;
                }
                context.featureStateManager->getStringInterner().visitPrefixedProperties(
                    context.feature->propertiesMap, prefix, [&](InternedString key, const ValueVariant &value) {
                        std::hash_combine(hash, key.id());
                        std::hash_combine(hash, std::hash<ValueVariant>{}(value));
                    });
            }
            // identifier is not an entry in propertiesMap (see FeatureContext::getValue); $type
            // is handled by getValue() itself via its shared per-geomType table
            if (containsUsedKey(ValueKeys::IDENTIFIER_KEY)) {
                std::hash_combine(hash, std::hash<FeatureContext::valueType>{}(context.feature->getIdentifierValue()));
            }
            if (containsUsedKey(ValueKeys::TYPE_KEY)) {
                std::hash_combine(hash, std::hash<FeatureContext::valueType>{}(context.feature->getValue(ValueKeys::TYPE_KEY)));
            }
        }

        if (context.featureStateManager) {
            if (context.feature) {
                const auto &state = context.featureStateManager->getFeatureState(context.feature->identifier);

                for (const auto &featureStateKey: featureStateKeys) {
                    const auto &value = state.find(featureStateKey);
                    if (value != state.end()) {
                        std::hash_combine(hash, std::hash<ValueVariant>{}(value->second));
                    }
                }
            }
            for (const auto &globalStateKey: globalStateKeys) {
                const auto &value = context.featureStateManager->getGlobalState(globalStateKey);
                std::hash_combine(hash, std::hash<ValueVariant>{}(value));
            }
        }
        
        return hash;
    };
};


class Value {
public:
    Value() {};
    virtual ~Value() = default;

    virtual std::unique_ptr<Value> clone() = 0;

    virtual UsedKeysCollection getUsedKeys() const { return UsedKeysCollection(); };

    ValueVariant evaluate(const EvaluationContext &context) const {
        return evaluate(context, typeid(ValueVariant));
    }

    // Forward expectedType to result branches. Operands use their own expected type.
    virtual ValueVariant evaluate(const EvaluationContext &context, std::type_index expectedType) const = 0;

    virtual bool isEqual(const std::shared_ptr<Value> &other) const = 0;

    template<typename T>
    std::optional<T> evaluate(const EvaluationContext &context) const {
        auto value = evaluate(context, typeid(T));
        if (auto result = std::get_if<T>(&value)) {
            return std::move(*result);
        }

        if constexpr (std::is_same_v<T, std::string>) {
            if (auto entries = std::get_if<std::vector<FormattedStringEntry>>(&value)) {
                std::string concatenated;
                for (const auto &entry : *entries) {
                    concatenated += entry.text;
                }
                return concatenated;
            }
        } else if constexpr (std::is_same_v<T, Color>) {
            if (auto string = std::get_if<std::string>(&value)) {
                return ColorUtil::fromString(*string);
            }
        } else if constexpr (std::is_same_v<T, double>) {
            if (auto integer = std::get_if<int64_t>(&value)) {
                return static_cast<double>(*integer);
            }
        } else if constexpr (std::is_same_v<T, int64_t>) {
            if (auto number = std::get_if<double>(&value)) {
                return static_cast<int64_t>(*number);
            }
        }

        return std::nullopt;
    }

    template<typename T>
    T evaluateOr(const EvaluationContext &context, const T &alternative) const {
        return evaluate<T>(context).value_or(alternative);
    }

    virtual void evaluateZoomRange(ZoomRange& zoomRange) {
        // implement in subclasses if needed.
    }

    std::optional<::Anchor> anchorFromString(const std::string &value) const {
        if (value == "center") {
            return Anchor::CENTER;

        } else if (value == "left") {
            return Anchor::LEFT;

        } else if (value == "right") {
            return Anchor::RIGHT;

        } else if (value == "top") {
            return Anchor::TOP;

        } else if (value == "bottom") {
            return Anchor::BOTTOM;

        } else if (value == "top-left") {
            return Anchor::TOP_LEFT;

        } else if (value == "top-right") {
            return Anchor::TOP_RIGHT;

        } else if (value == "bottom-left") {
            return Anchor::BOTTOM_LEFT;

        } else if (value == "bottom-right") {
            return Anchor::BOTTOM_RIGHT;
        }

        return std::nullopt;
    }

    std::optional<::BlendMode> blendModeFromString(const std::string &value) const {
        if (value == "multiply") {
            return BlendMode::MULTIPLY;
        } else  if (value == "normal") {
            return BlendMode::NORMAL;
        } else if (value == "screen") {
            return BlendMode::SCREEN;
        } else if (value == "darken") {
            return BlendMode::DARKEN;
        } else if (value == "lighten") {
            return BlendMode::LIGHTEN;
        }
        return std::nullopt;
    }

    std::optional<::SymbolZOrder> symbolZOrderFromString(const std::string &value) const {
        if (value == "source") {
            return SymbolZOrder::SOURCE;
        } else if (value == "viewport-y") {
            return SymbolZOrder::VIEWPORT_Y;
        } else if (value == "auto") {
            return SymbolZOrder::AUTO;
        }
        return std::nullopt;
    }


    std::optional<::SymbolAlignment> alignmentFromString(const std::string &value) const {
        if (value == "auto") {
            return SymbolAlignment::AUTO;
        } else if (value == "map") {
            return SymbolAlignment::MAP;
        } else if (value == "viewport") {
            return SymbolAlignment::VIEWPORT;
        }
        return std::nullopt;
    }

    std::optional<::IconTextFit> iconTextFitFromString(const std::string &value) const {
        if (value == "none") {
            return IconTextFit::NONE;
        } else if (value == "width") {
            return IconTextFit::WIDTH;
        } else if (value == "height") {
            return IconTextFit::HEIGHT;
        } else if (value == "both") {
            return IconTextFit::BOTH;
        }
        return std::nullopt;
    }


    std::optional<::TextJustify> justifyFromString(const std::string &value) const {
        if (value == "auto") {
            return TextJustify::AUTO;
        } else if (value == "center") {
            return TextJustify::CENTER;
        } else if (value == "left") {
            return TextJustify::LEFT;
        } else if (value == "right") {
            return TextJustify::RIGHT;
        }
        return std::nullopt;
    }

    std::optional<::TextSymbolPlacement> textSymbolPlacementFromString(const std::string &value) const {
        if(value == "point") { return TextSymbolPlacement::POINT; }
        if(value == "line") { return TextSymbolPlacement::LINE; }
        if(value == "line-center") { return TextSymbolPlacement::LINE_CENTER; }
        return std::nullopt;
    }

    std::optional<LineCapType> capTypeFromString(const std::string &value) const {
        if (value == "butt") {
            return LineCapType::BUTT;

        } else if (value == "round") {
            return LineCapType::ROUND;

        } else if (value == "square") {
            return LineCapType::SQUARE;
        }

        return std::nullopt;
    }

    std::optional<LineJoinType> joinTypeFromString(const std::string &value) const {
        if (value == "miter") {
            return LineJoinType::MITER;
        } else if (value == "round") {
            return LineJoinType::ROUND;
        } else if (value == "bevel") {
            return LineJoinType::BEVEL;
        }

        return std::nullopt;
    }

    std::optional<TextTransform> textTransformFromString(const std::string &value) const {
        if (value == "none") {
            return TextTransform::NONE;
        } else if (value == "uppercase") {
            return TextTransform::UPPERCASE;
        }
        return std::nullopt;
    }
    
    virtual bool isGettingPropertyValues() {
        return false;
    }
};

// XXX(matzf): moved out of class scope. Template specialization in class scope _should_ be allowed in C++ since Defect Report CWG 727. But GCC still rejects it (https://gcc.gnu.org/bugzilla/show_bug.cgi?id=85282).
template<>
inline Vec2F Value::evaluateOr(const EvaluationContext &context, const Vec2F &alternative) const {
    auto const &value = evaluateOr(context, std::vector<float>{ alternative.x, alternative.y });
    return Vec2F(value[0], value[1]);
}

template<>
inline BlendMode Value::evaluateOr(const EvaluationContext &context, const BlendMode &alternative) const {
    auto const &value = evaluateOr(context, std::string(""));
    auto blendMode = blendModeFromString(value);
    if (blendMode) {
        return *blendMode;
    }
    return alternative;
}

template<>
inline SymbolZOrder Value::evaluateOr(const EvaluationContext &context, const SymbolZOrder &alternative) const {
    auto const &value = evaluateOr(context, std::string(""));
    auto symbolZOrder = symbolZOrderFromString(value);
    if (symbolZOrder) {
        return *symbolZOrder;
    }
    return alternative;
}

template<>
inline Anchor Value::evaluateOr(const EvaluationContext &context, const Anchor &alternative) const {
    auto const &value = evaluateOr(context, std::string(""));
    auto anchor = anchorFromString(value);
    if (anchor) {
        return *anchor;
    }
    return alternative;
}

template<>
inline SymbolAlignment Value::evaluateOr(const EvaluationContext &context, const SymbolAlignment &alternative) const {
    auto const &value = evaluateOr(context, std::string(""));
    auto alignment = alignmentFromString(value);
    if (alignment) {
        return *alignment;
    }
    return alternative;
}

template <>
inline SpriteIconId Value::evaluateOr(const EvaluationContext &context, const SpriteIconId &alternative) const {
    auto const &value = evaluateOr(context, std::string(""));
    return SpriteIconId(value);
}

template<>
inline IconTextFit Value::evaluateOr(const EvaluationContext &context, const IconTextFit &alternative) const {
    auto const &value = evaluateOr(context, std::string(""));
    auto textFit = iconTextFitFromString(value);
    if (textFit) {
        return *textFit;
    }
    return alternative;
}

template<>
inline TextJustify Value::evaluateOr(const EvaluationContext &context, const TextJustify &alternative) const {
    auto const &value = evaluateOr(context, std::string(""));
    auto anchor = justifyFromString(value);
    if (anchor) {
        return *anchor;
    }
    return alternative;
}

template<>
inline TextSymbolPlacement Value::evaluateOr(const EvaluationContext &context, const TextSymbolPlacement &alternative) const {
    auto const &value = evaluateOr(context, std::string(""));
    auto placement = textSymbolPlacementFromString(value);
    if (placement) {
        return *placement;
    }
    return alternative;
}


template<>
inline LineCapType Value::evaluateOr(const EvaluationContext &context, const LineCapType &alternative) const {
    auto const &value = evaluateOr(context, std::string(""));
    auto type = capTypeFromString(value);
    if (type) {
        return *type;
    }
    return alternative;
}

template<>
inline LineJoinType Value::evaluateOr(const EvaluationContext &context, const LineJoinType &alternative) const {
    auto const &value = evaluateOr(context, std::string(""));
    auto type = joinTypeFromString(value);
    if (type) {
        return *type;
    }
    return alternative;
}

template<>
inline TextTransform Value::evaluateOr(const EvaluationContext &context, const TextTransform &alternative) const {
    auto const &value = evaluateOr(context, std::string(""));
    auto type = textTransformFromString(value);
    if (type) {
        return *type;
    }
    return alternative;
}

template<>
inline std::vector<Anchor> Value::evaluateOr(const EvaluationContext &context, const std::vector<Anchor> &alternative) const {
    auto const &values = evaluateOr(context, std::vector<std::string>());
    std::vector<Anchor> result;
    for (auto const &value: values) {
        auto anchor = anchorFromString(value);
        if (anchor) {
            result.push_back(*anchor);
        }
    }
    if (!result.empty()) {
        return result;
    }
    return alternative;
}

class GetPropertyValue : public Value {
public:
    GetPropertyValue(InternedString key) : key(key) {};

    std::unique_ptr<Value> clone() override {
        return std::make_unique<GetPropertyValue>(key);
    }

    UsedKeysCollection getUsedKeys() const override {
        return UsedKeysCollection({ key });
    }

    using Value::evaluate;
    ValueVariant evaluate(const EvaluationContext &context, std::type_index) const override {
        if (key == ValueKeys::ZOOM) {
            return context.zoomLevel ? *context.zoomLevel : ValueVariant(std::monostate{});
        }
        if (key == ValueKeys::IDENTIFIER_KEY) {
            return context.feature->getIdentifierValue();
        }

        return context.feature->getValue(key);
    };

    bool isEqual(const std::shared_ptr<Value> &other) const override {
        if (auto casted = std::dynamic_pointer_cast<GetPropertyValue>(other)) {
            return casted->key == key;
        }
        return false;
    };

    virtual void evaluateZoomRange(ZoomRange& zoomRange) override {
        if(key == ValueKeys::ZOOM) {
            zoomRange.setFullRange();
        }
    }

    InternedString getKey() const {
        return key;
    }

private:
    const InternedString key;
};

// MaybeGetPropertyValue is roughly equivalent to
//   if [ has key ] {
//      [ get key ]
//   } else {
//      [ literal key ]
//   }
//
// Does _not_ lookup "zoom".
// This functionality serves as shorthand syntax for property lookups in logical operators.
class MaybeGetPropertyValue : public Value {
public:
    MaybeGetPropertyValue(InternedString key, std::string keyString)
        : key(key)
        , keyString(keyString){}

    std::unique_ptr<Value> clone() override {
        return std::make_unique<MaybeGetPropertyValue>(key, keyString);
    }

    UsedKeysCollection getUsedKeys() const override {
        return UsedKeysCollection({ key });
    }

    using Value::evaluate;
    ValueVariant evaluate(const EvaluationContext &context, std::type_index) const override {
        const auto lookupResult = key == ValueKeys::IDENTIFIER_KEY
            ? context.feature->getIdentifierValue()
            : context.feature->getValue(key);
        if(!std::holds_alternative<std::monostate>(lookupResult)) {
            return lookupResult;
        }
        return keyString;
    }

    bool isEqual(const std::shared_ptr<Value> &other) const override {
        if (auto casted = std::dynamic_pointer_cast<MaybeGetPropertyValue>(other)) {
            return casted->key == key;
        }
        return false;
    };


private:
    const InternedString key;
    const std::string keyString;
};

class FeatureStateValue : public Value {
public:
    FeatureStateValue(InternedString key) : key(key) {};

    std::unique_ptr<Value> clone() override {
        return std::make_unique<FeatureStateValue>(key);
    }

    UsedKeysCollection getUsedKeys() const override {
        return UsedKeysCollection({}, {key}, {});
    }

    using Value::evaluate;
    ValueVariant evaluate(const EvaluationContext &context, std::type_index) const override {
        if (!context.featureStateManager) {
            return std::monostate();
        }
        const auto& stateMap = context.featureStateManager->getFeatureState(context.feature->identifier);
        const auto& result = stateMap.find(key);
        if (result != stateMap.end()) {
            if(!std::holds_alternative<std::monostate>(result->second)) {
                return result->second;
            }
        }
        return std::monostate();
    };

    bool isEqual(const std::shared_ptr<Value> &other) const override {
        if (auto casted = std::dynamic_pointer_cast<FeatureStateValue>(other)) {
            return casted->key == key;
        }
        return false;
    };
private:
    InternedString key;
};

class CachedGetFirstValue : public Value {
public:
    explicit CachedGetFirstValue(PrefixedPropertyKeys lookup) : lookup(std::move(lookup)) {}

    std::unique_ptr<Value> clone() override { return std::make_unique<CachedGetFirstValue>(lookup); }

    UsedKeysCollection getUsedKeys() const override {
        UsedKeysCollection keys({}, {}, {lookup.suffixesStateKey});
        keys.propertyPrefixes.insert(lookup.prefix);
        if (std::string_view(ValueKeys::TYPE_KEY_STR).starts_with(lookup.prefix)) keys.usedKeys.insert(ValueKeys::TYPE_KEY);
        return keys;
    }

    using Value::evaluate;
    ValueVariant evaluate(const EvaluationContext &context, std::type_index) const override {
        if (!context.feature || !context.featureStateManager) return std::monostate{};
        const auto keys = context.featureStateManager->getPrefixedKeys(lookup);
        return context.feature->firstStringProperty(*keys);
    }

    bool isEqual(const std::shared_ptr<Value> &other) const override {
        const auto value = std::dynamic_pointer_cast<CachedGetFirstValue>(other);
        return value && lookup == value->lookup;
    }

private:
    PrefixedPropertyKeys lookup;
};

class GlobalStateValue : public Value {
public:
    GlobalStateValue(InternedString key) : key(key) {};

    InternedString getKey() const { return key; }

    std::unique_ptr<Value> clone() override {
        return std::make_unique<GlobalStateValue>(key);
    }

    UsedKeysCollection getUsedKeys() const override {
        return UsedKeysCollection({}, {}, {key});
    }

    using Value::evaluate;
    ValueVariant evaluate(const EvaluationContext &context, std::type_index) const override {
        if (context.featureStateManager) {
            return context.featureStateManager->getGlobalState(key);
        }
        return std::monostate();
    };

    bool isEqual(const std::shared_ptr<Value> &other) const override {
        if (auto casted = std::dynamic_pointer_cast<GlobalStateValue>(other)) {
            return casted->key == key;
        }
        return false;
    };

private:
    InternedString key;
};

class ToStringValue: public Value {
    const std::shared_ptr<Value> value;

public:
    ToStringValue(const std::shared_ptr<Value> value): value(value) {}

    std::unique_ptr<Value> clone() override {
        return std::make_unique<ToStringValue>(value->clone());
    }

    UsedKeysCollection getUsedKeys() const override {
        return value->getUsedKeys();
    }

    using Value::evaluate;
    ValueVariant evaluate(const EvaluationContext &context, std::type_index) const override {
        return std::visit(valueVariantToStringVisitor, value->evaluate(context));
    };

    bool isEqual(const std::shared_ptr<Value> &other) const override {
        if (auto casted = std::dynamic_pointer_cast<ToStringValue>(other)) {
            return value && casted->value && casted->value->isEqual(value);
        }
        return false;
    };

    virtual void evaluateZoomRange(ZoomRange& zoomRange) override {
        value->evaluateZoomRange(zoomRange);
    }
};

class StaticValue : public Value {
public:
    StaticValue(const ValueVariant value) : value(value) {};

    std::unique_ptr<Value> clone() override {
        return std::make_unique<StaticValue>(value);
    }

    UsedKeysCollection getUsedKeys() const override {
          return UsedKeysCollection();
    }

    using Value::evaluate;
    ValueVariant evaluate(const EvaluationContext &context, std::type_index) const override {
          return value;
    }

    const ValueVariant &getStaticValue() const { return value; }

    bool isStaticNumber() {
        return std::holds_alternative<double>(value) ||
               std::holds_alternative<int64_t>(value);
    }

    double getStaticDouble() {
        if(std::holds_alternative<double>(value)) {
            return std::get<double>(value);
        }

        if(std::holds_alternative<int64_t>(value)) {
            return std::get<int64_t>(value);
        }

        // should be checked by isStaticNumber
        assert(false);
        return 0;
    }

    bool isEqual(const std::shared_ptr<Value> &other) const override {
        if (auto casted = std::dynamic_pointer_cast<StaticValue>(other)) {
            return casted->value == value;
        }
        return false;
    };
private:
    const ValueVariant value;
};

// StringInterpolationValue builds a string value from literal string "parts" and property lookups:
//   parts[0] + ["get" keys[0]] + parts[1] + ["get" keys[1]] + ... + parts[N] + ["get" keys[N]] + parts[N+1]
// corresponding to string interpolation expressions like "part0{key0}part1{key1}part2..."
class StringInterpolationValue : public Value {
public:
    StringInterpolationValue(std::vector<InternedString> keys_, std::vector<std::string> parts_)
        : keys(std::move(keys_))
        , parts(std::move(parts_)) {
        assert(parts.size() == keys.size() + 1);

        for (const auto &key : keys) {
            toStringExprs.emplace_back(std::make_shared<GetPropertyValue>(key));
        }
    }

    std::unique_ptr<Value> clone() override {
        return std::make_unique<StringInterpolationValue>(keys, parts);
    }

    UsedKeysCollection getUsedKeys() const override {
        VectorSet<InternedString> usedKeys;
        for(const auto &key : keys) {
          usedKeys.insert(key);
        }
        return usedKeys;
    }

    using Value::evaluate;
    ValueVariant evaluate(const EvaluationContext &context, std::type_index) const override {
        if (toStringExprs.size() == 1 && parts.front().empty() && parts.back().empty()) {
            return toStringExprs.front().evaluate(context);
        }
        std::string result = parts.front();
        for (size_t i = 0; i < toStringExprs.size(); ++i) {
            result += toStringExprs[i].evaluateOr(context, std::string{});
            result += parts[i + 1];
        }
        return result;
    }

    bool isEqual(const std::shared_ptr<Value> &other) const override {
        if (auto casted = std::dynamic_pointer_cast<StringInterpolationValue>(other)) {
            return casted->keys == keys && casted->parts == parts;
        }
        return false;
    }

private:
    const std::vector<InternedString> keys;
    const std::vector<std::string> parts;
    std::vector<ToStringValue> toStringExprs;
};

class LineProgressValue : public Value {
public:
    std::unique_ptr<Value> clone() override { return std::make_unique<LineProgressValue>(); }
    UsedKeysCollection getUsedKeys() const override { return {}; }
    using Value::evaluate;
    ValueVariant evaluate(const EvaluationContext &context, std::type_index) const override { return context.lineProgress; }
    bool isEqual(const std::shared_ptr<Value> &other) const override {
        return std::dynamic_pointer_cast<LineProgressValue>(other) != nullptr;
    }
};

class ZoomValue: public Value {
    std::unique_ptr<Value> clone() override {
        return std::make_unique<ZoomValue>();
    }

    UsedKeysCollection getUsedKeys() const override {
          return UsedKeysCollection({ ValueKeys::ZOOM });
    }

    using Value::evaluate;
    ValueVariant evaluate(const EvaluationContext &context, std::type_index) const override {
        return context.zoomLevel ? *context.zoomLevel : ValueVariant(std::monostate{});
    };

    bool isEqual(const std::shared_ptr<Value> &other) const override {
        return std::dynamic_pointer_cast<ZoomValue>(other) != nullptr;
    };

    void evaluateZoomRange(ZoomRange& zoomRange) override {
        zoomRange.setFullRange();
    }
};

class HasPropertyValue : public Value {
public:
    HasPropertyValue(InternedString key) : key(key) {};

    std::unique_ptr<Value> clone() override {
        return std::make_unique<HasPropertyValue>(key);
    }

    UsedKeysCollection getUsedKeys() const override {
        return UsedKeysCollection({ key });
    }

    using Value::evaluate;
    ValueVariant evaluate(const EvaluationContext &context, std::type_index) const override {
        return context.feature->contains(key);
    };

    bool isEqual(const std::shared_ptr<Value> &other) const override {
        if (auto casted = std::dynamic_pointer_cast<HasPropertyValue>(other)) {
            return casted->key == key;
        }
        return false;
    };
private:
    InternedString key;
};

class HasNotPropertyValue : public Value {
public:
    HasNotPropertyValue(InternedString key) : key(key) {};

    std::unique_ptr<Value> clone() override {
        return std::make_unique<HasNotPropertyValue>(key);
    }

    UsedKeysCollection getUsedKeys() const override {
        return UsedKeysCollection({ key });
    }

    using Value::evaluate;
    ValueVariant evaluate(const EvaluationContext &context, std::type_index) const override {
        return !context.feature->contains(key);
    };

    bool isEqual(const std::shared_ptr<Value> &other) const override {
        if (auto casted = std::dynamic_pointer_cast<HasNotPropertyValue>(other)) {
            return casted->key == key;
        }
        return false;
    };
private:
    InternedString key;
};


class ScaleValue : public Value {
public:
    ScaleValue(const std::shared_ptr<Value> value, const double scale) : value(value), scale(scale) {};

    std::unique_ptr<Value> clone() override {
        return std::make_unique<ScaleValue>(value->clone(), scale);
    }

    UsedKeysCollection getUsedKeys() const override { return value->getUsedKeys(); }

    using Value::evaluate;
    ValueVariant evaluate(const EvaluationContext &context, std::type_index) const override {
        return std::visit(overloaded {
            [](const std::string &val){
                return 0.0;
            },
            [&](double val){
                return val * scale;
            },
            [&](int64_t val){
                return (double)val * scale;
            },
            [](bool val){
                return 0.0;
            },
            [](Color val){
                return 0.0;
            },
            [](const std::vector<float> &val){
                return 0.0;
            },
            [](const std::vector<std::string> &val){
                return 0.0;
            },
            [](const std::vector<FormattedStringEntry> &val){
                return 0.0;
            },
            [](const std::monostate &val){
                return 0.0;
            }
        }, value->evaluate(context));
    };

    bool isEqual(const std::shared_ptr<Value> &other) const override {
        if (auto casted = std::dynamic_pointer_cast<ScaleValue>(other)) {
            return value && casted->value && casted->value->isEqual(value) && scale == casted->scale;
        }
        return false;
    };

    virtual void evaluateZoomRange(ZoomRange& zoomRange) override {
        value->evaluateZoomRange(zoomRange);
    }

private:
    const std::shared_ptr<Value> value;
    const double scale;
};


inline std::optional<Color> tryConvertToColor(const ValueVariant &v) {
    return std::visit(overloaded {
        [](const Color &val) -> std::optional<Color> { return val; },
        [](const std::string &val) -> std::optional<Color> { return ColorUtil::fromString(val); },
        [](const std::vector<float> &val) -> std::optional<Color> {
            if (val.size() == 3) { return ColorUtil::c((int) val[0], (int) val[1], (int) val[2], 1.0f); }
            if (val.size() == 4) { return ColorUtil::c((int) val[0], (int) val[1], (int) val[2], val[3]); }
            return std::nullopt;
        },
        [](const auto &val) -> std::optional<Color> { return std::nullopt; }
    }, v);
}

// Keep the original expressions for untyped evaluation. Only all-literal color ramps use this table.
inline std::vector<Color> prepareLiteralColorStops(const std::vector<std::pair<double, std::shared_ptr<Value>>> &steps) {
    std::vector<Color> colors;
    for (const auto &step : steps) {
        const auto *literal = dynamic_cast<const StaticValue *>(step.second.get());
        if (!literal) {
            return {};
        }
        const auto &value = literal->getStaticValue();
        if (const auto *color = std::get_if<Color>(&value)) {
            colors.push_back(*color);
        } else if (const auto *text = std::get_if<std::string>(&value)) {
            auto parsed = ColorUtil::fromString(*text);
            if (!parsed) {
                return {};
            }
            colors.push_back(*parsed);
        } else {
            return {};
        }
    }
    return colors;
}

inline Color interpolateColor(double factor, const Color &base, const Color &top) {
    return Color(base.r + (top.r - base.r) * factor,
                 base.g + (top.g - base.g) * factor,
                 base.b + (top.b - base.b) * factor,
                 base.a + (top.a - base.a) * factor);
}

inline std::optional<Color> interpolateColor(double factor, const ValueVariant &base, const ValueVariant &top,
                                            std::type_index expectedType) {
    const bool hasColor = std::holds_alternative<Color>(base) || std::holds_alternative<Color>(top);
    const bool hasColorString = expectedType == typeid(Color) &&
        (std::holds_alternative<std::string>(base) || std::holds_alternative<std::string>(top));
    if (!hasColor && !hasColorString) {
        return std::nullopt;
    }
    const auto baseColor = tryConvertToColor(base);
    if (!baseColor) {
        return std::nullopt;
    }
    const auto topColor = tryConvertToColor(top);
    if (!topColor) {
        return std::nullopt;
    }
    return interpolateColor(factor, *baseColor, *topColor);
}

// Coerces a needle to its string form for a string-haystack search: string passthrough,
// bool/number stringified (matching valueVariantToStringVisitor). Anything else (array/object/
// Color/etc.) has no defined string search form, so ok is set false. Shared by IndexOfValue and
// InFilter/NotInFilter's string-haystack branch.
inline std::string stringifyForSearch(const ValueVariant &v, bool &ok) {
    ok = true;
    return std::visit(overloaded {
        [](const std::string &val) { return val; },
        [](double val) { return valueVariantToStringVisitor(val); },
        [](int64_t val) { return valueVariantToStringVisitor(val); },
        [](bool val) { return valueVariantToStringVisitor(val); },
        [&](const auto &val) { ok = false; return std::string(""); }
    }, v);
}

class ExponentialInterpolation {
public:
    static double interpolationFactor(const double &base, const double &rangeFactor, const double &x, const double &a) {
        double progress = std::max(0.0, x - a);
        if(base == 1.0) {
            return rangeFactor * progress;
        } else {
            return rangeFactor * (std::pow(base, progress) - 1);
        }
    }

    static double rangeFactor(const double &base, const double &b, const double &a) {
        double range = b - a;

        if(base == 1.0) {
            return 1.0 / range;
        } else {
            return 1.0 / (std::pow(base, range) - 1.0);
        }
    }
};

class InterpolatedValue : public Value {
public:
    // compareValue defaults to zoom for backward compatibility with call sites that don't
    // interpolate over a property (e.g. InterpolatedTransposedMatchValue's internal helpers).
    InterpolatedValue(double interpolationBase, const std::vector<std::pair<double, std::shared_ptr<Value>>> &steps)
    : InterpolatedValue(interpolationBase, std::make_shared<ZoomValue>(), steps) {}

    InterpolatedValue(double interpolationBase, const std::shared_ptr<Value> &compareValue, const std::vector<std::pair<double, std::shared_ptr<Value>>> &steps)
    : interpolationBase(interpolationBase), compareValue(compareValue),
      isZoomAxis(std::dynamic_pointer_cast<ZoomValue>(compareValue) != nullptr), steps(steps), literalColors(prepareLiteralColorStops(steps)) {
        precomputeRanges();
        checkSpecialCase();
    }

    std::unique_ptr<Value> clone() override {
        std::vector<std::pair<double, std::shared_ptr<Value>>> clonedSteps;
        if (isFast) {
            clonedSteps.reserve(fastSteps.size());
            for (const auto &[step, value] : fastSteps) {
                clonedSteps.emplace_back(step, std::make_shared<StaticValue>(value));
            }
        } else {
            clonedSteps.reserve(steps.size());
            for (const auto &[step, value] : steps) {
                clonedSteps.emplace_back(step, value->clone());
            }
        }
        return std::make_unique<InterpolatedValue>(interpolationBase, compareValue->clone(), std::move(clonedSteps));
    }

    UsedKeysCollection getUsedKeys() const override {
        UsedKeysCollection usedKeys = compareValue->getUsedKeys();
        for (auto const &step: steps) {
            auto const stepKeys = step.second->getUsedKeys();
            usedKeys.includeOther(stepKeys);
        }
        return usedKeys;
    }

    // Only the zoom axis has well-defined min/max bounds worth reporting to ZoomRange -- a
    // property-driven interpolate's step values (e.g. 0..100) aren't zoom levels.
    bool isZoomBased() const {
        return isZoomAxis;
    }

    using Value::evaluate;
    ValueVariant evaluate(const EvaluationContext &context, std::type_index expectedType) const override {
        double inputValue;
        // Zoom is by far the most common axis and is evaluated per feature per frame during
        // rendering -- read context.zoomLevel directly rather than going through a virtual
        // compareValue->evaluate() call + ValueVariant unwrap for it.
        if (isZoomAxis) {
            if (!context.zoomLevel) {
                return ValueVariant(std::monostate{});
            }
            inputValue = *context.zoomLevel;
        } else {
            auto const compareVal = compareValue->evaluate(context);
            if (std::holds_alternative<double>(compareVal)) {
                inputValue = std::get<double>(compareVal);
            } else if (std::holds_alternative<int64_t>(compareVal)) {
                inputValue = (double) std::get<int64_t>(compareVal);
            } else {
                return ValueVariant(std::monostate{});
            }
        }

        if(isFast) {
            int maxStepInd = (int)fastSteps.size() - 1;
            for (int i = 0; i < maxStepInd; i++) {
                const auto &nextStep = fastSteps[i + 1];
                double nS = nextStep.first;

                if (nS >= inputValue) {
                    const auto &prevStep = fastSteps[i];
                    auto f = ExponentialInterpolation::interpolationFactor(interpolationBase, rangeFactors[i], inputValue, prevStep.first);
                    return prevStep.second + (nextStep.second - prevStep.second) * f;
                }
            }

            return fastSteps[maxStepInd].second;
        }

        int maxStepInd = (int)steps.size() - 1;
        for (int i = 0; i < maxStepInd; i++) {
            const auto &nextStep = steps[i + 1];
            double nS = nextStep.first;

            if (nS >= inputValue) {
                const auto &prevStep = steps[i];
                double pS = prevStep.first;
                const auto factor = ExponentialInterpolation::interpolationFactor(interpolationBase, rangeFactors[i], inputValue, pS);
                if (!literalColors.empty() && expectedType == typeid(Color)) {
                    return interpolateColor(factor, literalColors[i], literalColors[i + 1]);
                }
                const ValueVariant &pV = prevStep.second->evaluate(context, expectedType);
                const ValueVariant &nV = nextStep.second->evaluate(context, expectedType);
                return interpolate(factor, pV, nV, expectedType);
            }
        }

        if (!literalColors.empty() && expectedType == typeid(Color)) {
            return literalColors[maxStepInd];
        }
        return steps[maxStepInd].second->evaluate(context, expectedType);
    }

    virtual void evaluateZoomRange(ZoomRange& zoomRange) override {
        compareValue->evaluateZoomRange(zoomRange);

        bool const isZoomAxis = isZoomBased();
        double min = std::numeric_limits<double>::infinity();
        double max = -std::numeric_limits<double>::infinity();

        if(isFast) {
            if (isZoomAxis) {
                for(const auto& s : fastSteps) {
                    min = std::min(s.first, min);
                    max = std::max(s.first, max);
                }
            }
        } else {
            for(const auto& s : steps) {
                s.second->evaluateZoomRange(zoomRange);

                if (isZoomAxis) {
                    min = std::min(s.first, min);
                    max = std::max(s.first, max);
                }
            }
        }

        if (isZoomAxis) {
            zoomRange.merge(min, max);
        }
    }

    bool isEqual(const std::shared_ptr<Value> &other) const override {
        if (auto casted = std::dynamic_pointer_cast<InterpolatedValue>(other)) {
            if (casted->interpolationBase != interpolationBase) {
                return false;
            }

            if (!compareValue->isEqual(casted->compareValue)) {
                return false;
            }

            if (isFast != casted->isFast) {
                return false;
            }

            if (isFast) {
                if (fastSteps.size() != casted->fastSteps.size()) {
                    return false;
                }

                for (size_t i = 0; i < fastSteps.size(); ++i) {
                    if (fastSteps[i].first != casted->fastSteps[i].first ||
                        fastSteps[i].second != casted->fastSteps[i].second) {
                        return false;
                    }
                }

                return true;
            }

            if (casted->steps.size() != steps.size()) {
                return false;
            }

            for (int i = 0; i < steps.size(); i++) {
                if (casted->steps[i].first != steps[i].first) {
                    return false;
                }
                if ((casted->steps[i].second && steps[i].second) &&
                    !casted->steps[i].second->isEqual(steps[i].second)) {
                    return false;
                }
            }

            return true;
        }

        return false;
    }

    ValueVariant interpolate(const double &interpolationFactor, const ValueVariant &yBase, const ValueVariant &yTop,
                             std::type_index expectedType = typeid(ValueVariant)) const {

        auto yBaseIndex = yBase.index();
        auto yTopIndex = yTop.index();

        if (yBaseIndex == 2 && yTopIndex == yBaseIndex) {
            int64_t base = std::get<2>(yBase);
            int64_t top = std::get<2>(yTop);

            return base + (top - base) * interpolationFactor;
        }

        if (yBaseIndex == 1 && yTopIndex == yBaseIndex) {
            double base = std::get<1>(yBase);
            double top = std::get<1>(yTop);

            return base + (top - base) * interpolationFactor;
        }

        if (yBaseIndex == 2 && yTopIndex == 1) {
            double base = (double)std::get<2>(yBase);
            double top = std::get<1>(yTop);

            return base + (top - base) * interpolationFactor;
        }

        if (yBaseIndex == 1 && yTopIndex == 2) {
            double base = std::get<1>(yBase);
            double top = (double)std::get<2>(yTop);

            return base + (top - base) * interpolationFactor;
        }

        if (yBaseIndex == 5 && yTopIndex == yBaseIndex) {
            const std::vector<float> &base = std::get<5>(yBase);
            const std::vector<float> &top = std::get<5>(yTop);

            assert(base.size() == top.size());
            std::vector<float> result(base.size(), 0.0);
            for (size_t i = 0; i != base.size(); i++) {
                result[i] = base[i] + (top[i] - base[i]) * interpolationFactor;
            }
            return result;
        }

        if (auto color = interpolateColor(interpolationFactor, yBase, yTop, expectedType)) {
            return *color;
        }

        if (interpolationFactor < 0.5) {
            return yBase;
        } else {
            return yTop;
        }
    }

    void checkSpecialCase() {
        bool allStaticDoubles = true;
        for(const auto &step : steps) {
            const auto& staticVal = std::dynamic_pointer_cast<StaticValue>(step.second);
            if(staticVal) {
                if(!staticVal->isStaticNumber()) {
                    allStaticDoubles = false;
                    break;
                }
            } else {
                allStaticDoubles = false;
                break;
            }
        }

        isFast = allStaticDoubles;

        if(isFast) {
            for(const auto &step : steps) {
                const auto& staticVal = std::dynamic_pointer_cast<StaticValue>(step.second);
                if(staticVal) {
                    fastSteps.emplace_back(step.first, staticVal->getStaticDouble());
                }
            }

            steps.clear();
        }
    }

    void precomputeRanges() {
        int maxStepInd = (int)steps.size() - 1;
        for (int i = 0; i < maxStepInd; i++) {
            rangeFactors.push_back(ExponentialInterpolation::rangeFactor(interpolationBase, steps[i + 1].first, steps[i].first));
        }
    }

private:
    double interpolationBase;
    std::shared_ptr<Value> compareValue;
    const bool isZoomAxis;
    std::vector<std::pair<double, std::shared_ptr<Value>>> steps;
    const std::vector<Color> literalColors;
    std::vector<std::pair<double, double>> fastSteps;
    std::vector<double> rangeFactors;
    bool isFast;
};

class BezierInterpolatedValue : public Value {
public:
    BezierInterpolatedValue(double x1, double y1, double x2, double y2, const std::vector<std::pair<double, std::shared_ptr<Value>>> &steps)
            : BezierInterpolatedValue(UnitBezier(x1, y1, x2, y2), std::make_shared<ZoomValue>(), steps) {}

    BezierInterpolatedValue(const UnitBezier &bezier, const std::vector<std::pair<double, std::shared_ptr<Value>>> &steps)
            : BezierInterpolatedValue(bezier, std::make_shared<ZoomValue>(), steps) {}

    BezierInterpolatedValue(const UnitBezier &bezier, const std::shared_ptr<Value> &compareValue, const std::vector<std::pair<double, std::shared_ptr<Value>>> &steps)
            : bezier(bezier), compareValue(compareValue),
              isZoomAxis(std::dynamic_pointer_cast<ZoomValue>(compareValue) != nullptr), steps(steps), literalColors(prepareLiteralColorStops(steps)) {}

    std::unique_ptr<Value> clone() override {
        std::vector<std::pair<double, std::shared_ptr<Value>>> clonedSteps;
        for (const auto &[step, value] : steps) {
            clonedSteps.emplace_back(step, value->clone());
        }
        return std::make_unique<BezierInterpolatedValue>(bezier, compareValue->clone(), std::move(clonedSteps));
    }

    UsedKeysCollection getUsedKeys() const override {
        UsedKeysCollection usedKeys = compareValue->getUsedKeys();
        for (auto const &step: steps) {
            auto const stepKeys = step.second->getUsedKeys();
            usedKeys.includeOther(stepKeys);
        }
        return usedKeys;
    }

    bool isZoomBased() const {
        return isZoomAxis;
    }

    using Value::evaluate;
    ValueVariant evaluate(const EvaluationContext &context, std::type_index expectedType) const override {
        double inputValue;
        if (isZoomAxis) {
            if (!context.zoomLevel) {
                return ValueVariant(std::monostate{});
            }
            inputValue = *context.zoomLevel;
        } else {
            auto const compareVal = compareValue->evaluate(context);
            if (std::holds_alternative<double>(compareVal)) {
                inputValue = std::get<double>(compareVal);
            } else if (std::holds_alternative<int64_t>(compareVal)) {
                inputValue = (double) std::get<int64_t>(compareVal);
            } else {
                return ValueVariant(std::monostate{});
            }
        }

        int maxStepInd = (int)steps.size() - 1;
        for (int i = 0; i < maxStepInd; i++) {
            const auto &nextStep = steps[i + 1];
            double nS = nextStep.first;
            if (nS >= inputValue) {
                const auto &prevStep = steps[i];
                double pS = prevStep.first;
                const auto factor = bezier.solve(1.0 - (nS - inputValue) / (nS - pS), 1e-6);
                if (!literalColors.empty() && expectedType == typeid(Color)) {
                    return interpolateColor(factor, literalColors[i], literalColors[i + 1]);
                }
                ValueVariant pV = prevStep.second->evaluate(context, expectedType);
                ValueVariant nV = nextStep.second->evaluate(context, expectedType);
                return interpolate(factor, pV, nV, expectedType);
            }
        }

        int index = (steps.size() > 0 && inputValue <= steps[0].first) ? 0 : maxStepInd;
        if (!literalColors.empty() && expectedType == typeid(Color)) {
            return literalColors[index];
        }
        return steps[index].second->evaluate(context, expectedType);
    }

    virtual void evaluateZoomRange(ZoomRange& zoomRange) override {
        compareValue->evaluateZoomRange(zoomRange);

        bool const isZoomAxis = isZoomBased();
        double min = std::numeric_limits<double>::infinity();
        double max = -std::numeric_limits<double>::infinity();

        for(const auto& s : steps) {
            s.second->evaluateZoomRange(zoomRange);

            if (isZoomAxis) {
                min = std::min(s.first, min);
                max = std::max(s.first, max);
            }
        }

        if (isZoomAxis) {
            zoomRange.merge(min, max);
        }
    }

    bool isEqual(const std::shared_ptr<Value> &other) const override {
        if (auto casted = std::dynamic_pointer_cast<BezierInterpolatedValue>(other)) {
            if (casted->bezier != bezier) {
                return false;
            }

            if (!compareValue->isEqual(casted->compareValue)) {
                return false;
            }

            if (casted->steps.size() != steps.size()) {
                return false;
            }

            for (int i = 0; i < steps.size(); i++) {
                if (casted->steps[i].first != steps[i].first) {
                    return false;
                }
                if ((casted->steps[i].second && steps[i].second) && !casted->steps[i].second->isEqual(steps[i].second)) {
                    return false;
                }
            }

            return true;
        }

        return false;
    }

    ValueVariant interpolate(const double &interpolationFactor, const ValueVariant &yBase, const ValueVariant &yTop,
                             std::type_index expectedType = typeid(ValueVariant)) const {

        if (std::holds_alternative<int64_t>(yBase) && std::holds_alternative<int64_t>(yTop)) {
            return std::get<int64_t>(yBase) + (std::get<int64_t>(yTop) - std::get<int64_t>(yBase)) * interpolationFactor;
        }

        if ((std::holds_alternative<double>(yBase) || std::holds_alternative<int64_t>(yBase)) &&
            (std::holds_alternative<double>(yTop) || std::holds_alternative<int64_t>(yTop))) {
            double base = std::holds_alternative<double>(yBase) ? std::get<double>(yBase) : (double) std::get<int64_t>(yBase);
            double top = std::holds_alternative<double>(yTop) ? std::get<double>(yTop) : (double) std::get<int64_t>(yTop);
            return base + (top - base) * interpolationFactor;
        }

        if (auto color = interpolateColor(interpolationFactor, yBase, yTop, expectedType)) {
            return *color;
        }

        return interpolationFactor < 0.5 ? yBase : yTop;
    }


private:
    const UnitBezier bezier;
    const std::shared_ptr<Value> compareValue;
    const bool isZoomAxis;
    const std::vector<std::pair<double, std::shared_ptr<Value>>> steps;
    const std::vector<Color> literalColors;
};

enum class PropertyCompareType {
    EQUAL,
    NOTEQUAL,
    LESS,
    LESSEQUAL,
    GREATER,
    GREATEREQUAL
};

class ValueVariantCompareHelper {
public:
    static bool compare(const ValueVariant &lhs, const ValueVariant &rhs, PropertyCompareType type) {

        if (std::holds_alternative<int64_t>(lhs) &&
            std::holds_alternative<double>(rhs)) {
            double lhsDouble = (double)std::get<int64_t>(lhs);
            double rhsDouble = std::get<double>(rhs);
            switch (type) {
                case PropertyCompareType::EQUAL:
                    return lhsDouble == rhsDouble;
                case PropertyCompareType::NOTEQUAL:
                    return lhsDouble != rhsDouble;
                case PropertyCompareType::LESS:
                    return lhsDouble < rhsDouble;
                case PropertyCompareType::LESSEQUAL:
                    return lhsDouble <= rhsDouble;
                case PropertyCompareType::GREATER:
                    return lhsDouble > rhsDouble;
                case PropertyCompareType::GREATEREQUAL:
                    return lhsDouble >= rhsDouble;
            }
        }

        if (std::holds_alternative<double>(lhs) &&
            std::holds_alternative<int64_t>(rhs)) {
            double lhsDouble = std::get<double>(lhs);
            double rhsDouble = (double) std::get<int64_t>(rhs);
            switch (type) {
                case PropertyCompareType::EQUAL:
                    return lhsDouble == rhsDouble;
                case PropertyCompareType::NOTEQUAL:
                    return lhsDouble != rhsDouble;
                case PropertyCompareType::LESS:
                    return lhsDouble < rhsDouble;
                case PropertyCompareType::LESSEQUAL:
                    return lhsDouble <= rhsDouble;
                case PropertyCompareType::GREATER:
                    return lhsDouble > rhsDouble;
                case PropertyCompareType::GREATEREQUAL:
                    return lhsDouble >= rhsDouble;
            }
        }

        switch (type) {
            case PropertyCompareType::EQUAL:
                return lhs == rhs;
            case PropertyCompareType::NOTEQUAL:
                return lhs != rhs;
            case PropertyCompareType::LESS:
                return lhs < rhs;
            case PropertyCompareType::LESSEQUAL:
                return lhs <= rhs;
            case PropertyCompareType::GREATER:
                return lhs > rhs;
            case PropertyCompareType::GREATEREQUAL:
                return lhs >= rhs;
        }

        return false;

    }
};

class StepValue : public Value {
public:
    StepValue(const std::shared_ptr<Value> compareValue,
              const std::vector<std::pair<std::shared_ptr<Value>, std::shared_ptr<Value>>> stops,
              std::shared_ptr<Value> defaultValue) : compareValue(compareValue), stops(stops), defaultValue(defaultValue) {
        if (dynamic_cast<const ZoomValue *>(compareValue.get())) {
            zoomThresholds.reserve(stops.size());
            for (const auto &stop : stops) {
                auto *literal = dynamic_cast<StaticValue *>(stop.first.get());
                if (!literal || !literal->isStaticNumber()) {
                    zoomThresholds.clear();
                    break;
                }
                const double threshold = literal->getStaticDouble();
                if (std::isnan(threshold) || (!zoomThresholds.empty() && threshold < zoomThresholds.back())) {
                    zoomThresholds.clear();
                    break;
                }
                zoomThresholds.push_back(threshold);
            }
        }
    }

    std::unique_ptr<Value> clone() override {
        std::vector<std::pair<std::shared_ptr<Value>, std::shared_ptr<Value>>> clonedStops;
        for (const auto &[v1, v2] : stops) {
            clonedStops.emplace_back(v1->clone(), v2->clone());
        }
        return std::make_unique<StepValue>(compareValue->clone(), std::move(clonedStops), defaultValue->clone());
    }

    UsedKeysCollection getUsedKeys() const override {
        UsedKeysCollection usedKeys;
        
        auto const compareValueKeys = compareValue->getUsedKeys();
        usedKeys.includeOther(compareValueKeys);

        auto const defaultValueKeys = defaultValue->getUsedKeys();
        usedKeys.includeOther(defaultValueKeys);

        for (auto const &stop: stops) {
            auto const setKeys = stop.second->getUsedKeys();
            usedKeys.includeOther(setKeys);
        }
        return usedKeys;
    }

    using Value::evaluate;
    ValueVariant evaluate(const EvaluationContext &context, std::type_index expectedType) const override {
        if (!zoomThresholds.empty() && context.zoomLevel) {
            const auto next = std::upper_bound(zoomThresholds.begin(), zoomThresholds.end(), *context.zoomLevel);
            const auto index = next - zoomThresholds.begin();
            const auto &output = index == 0 ? defaultValue : stops[index - 1].second;
            return output->evaluate(context, expectedType);
        }
        const auto &compareValue_ = compareValue->evaluate(context);

        for (auto it = stops.begin(); it != stops.end(); it++) {
            if (ValueVariantCompareHelper::compare((*it).first->evaluate(context), compareValue_, PropertyCompareType::GREATER)) {
                if (it != stops.begin()) {
                    return (*std::prev(it)).second->evaluate(context, expectedType);
                } else {
                    return defaultValue->evaluate(context, expectedType);
                }
            }
        }
        return (*stops.rbegin()).second->evaluate(context, expectedType);
    }
    
    bool isEqual(const std::shared_ptr<Value>& other) const override {
        if (auto casted = std::dynamic_pointer_cast<StepValue>(other)) {
            // Compare the compareValue member
            if (!compareValue->isEqual(casted->compareValue)) {
                return false;
            }

            // Compare the stops member
            if (stops.size() != casted->stops.size()) {
                return false;
            }

            for (size_t i = 0; i < stops.size(); ++i) {
                const auto &thisStop = stops[i];
                const auto &otherStop = casted->stops[i];

                // Compare the first value in the pair
                if (thisStop.first && otherStop.first && !thisStop.first->isEqual(otherStop.first)) {
                    return false;
                }

                // Compare the second value in the pair
                if (thisStop.second && otherStop.second && !thisStop.second->isEqual(otherStop.second)) {
                    return false;
                }
            }

            // Compare the defaultValue member
            if (!defaultValue->isEqual(casted->defaultValue)) {
                return false;
            }

            return true; // All members are equal
        }

        return false; // Not the same type or nullptr
    }

    virtual void evaluateZoomRange(ZoomRange& zoomRange) override {
        compareValue->evaluateZoomRange(zoomRange);

        for(const auto& s : stops) {
            s.first->evaluateZoomRange(zoomRange);
            s.second->evaluateZoomRange(zoomRange);
        }
    }

private:
    std::vector<double> zoomThresholds;
    const std::shared_ptr<Value> compareValue;
    std::vector<std::pair<std::shared_ptr<Value>, std::shared_ptr<Value>>> stops;
    std::shared_ptr<Value> defaultValue;
};

class CaseValue : public Value {
public:
    CaseValue(const std::vector<std::pair<std::shared_ptr<Value>, std::shared_ptr<Value>>> cases, std::shared_ptr<Value> defaultValue) : cases(cases), defaultValue(defaultValue) {}

    std::unique_ptr<Value> clone() override {
        std::vector<std::pair<std::shared_ptr<Value>, std::shared_ptr<Value>>> clonedCases;
        for (const auto &[v1, v2] : cases) {
            clonedCases.emplace_back(v1->clone(), v2->clone());
        }
        return std::make_unique<CaseValue>(std::move(clonedCases), defaultValue->clone());
    }

    UsedKeysCollection getUsedKeys() const override {
        UsedKeysCollection usedKeys;

        auto const defaultValueKeys = defaultValue->getUsedKeys();
        usedKeys.includeOther(defaultValueKeys);

        for (auto const &[condition, value]: cases) {
            if (condition) {
                auto const conditionKeys = condition->getUsedKeys();
                usedKeys.includeOther(conditionKeys);
            }

            auto const valueKeys = value->getUsedKeys();
            usedKeys.includeOther(valueKeys);
        }
        return usedKeys;
    }

    using Value::evaluate;
    ValueVariant evaluate(const EvaluationContext &context, std::type_index expectedType) const override {
        for (auto const &[condition, value]: cases) {
            if (condition && condition->evaluateOr(context, false)) {
                return value->evaluate(context, expectedType);
            }
        }
        return defaultValue->evaluate(context, expectedType);
    }

    bool isEqual(const std::shared_ptr<Value>& other) const override {
        if (auto casted = std::dynamic_pointer_cast<CaseValue>(other)) {
            // Compare the cases member
            if (cases.size() != casted->cases.size()) {
                return false;
            }

            for (size_t i = 0; i < cases.size(); ++i) {
                const auto &thisCase = cases[i];
                const auto &otherCase = casted->cases[i];

                // Compare the first value in the pair (condition)
                if (thisCase.first && otherCase.first && !thisCase.first->isEqual(otherCase.first)) {
                    return false;
                }

                // Compare the second value in the pair (value)
                if (!thisCase.second->isEqual(otherCase.second)) {
                    return false;
                }
            }

            // Compare the defaultValue member
            if (!defaultValue->isEqual(casted->defaultValue)) {
                return false;
            }

            return true; // All members are equal
        }

        return false; // Not the same type or nullptr
    }

    virtual void evaluateZoomRange(ZoomRange& zoomRange) override {
        defaultValue->evaluateZoomRange(zoomRange);

        for(const auto& s : cases) {
            s.first->evaluateZoomRange(zoomRange);
            s.second->evaluateZoomRange(zoomRange);
        }
    }

private:
    const std::vector<std::pair<std::shared_ptr<Value>, std::shared_ptr<Value>>> cases;
    const std::shared_ptr<Value> defaultValue;
};


class ToNumberValue: public Value {
    const std::vector<std::shared_ptr<Value>> candidates;

    // std::nullopt means the value could not be interpreted as a number at all (try the next
    // fallback candidate); monostate (null/missing property) is a defined, always-successful
    // conversion to 0, distinct from a genuinely unconvertible type.
    static std::optional<double> tryConvert(const ValueVariant &v) {
        return std::visit(overloaded {
            [](const std::string &val) -> std::optional<double> {
                try {
                    size_t pos = 0;
                    double d = std::stod(val, &pos);
                    if (pos != val.size()) { return std::nullopt; }
                    return d;
                } catch (...) {
                    return std::nullopt;
                }
            },
            [](double val) -> std::optional<double> { return val; },
            [](int64_t val) -> std::optional<double> { return (double) val; },
            [](bool val) -> std::optional<double> { return val ? 1.0 : 0.0; },
            [](const std::monostate &) -> std::optional<double> { return 0.0; },
            [](const auto &) -> std::optional<double> { return std::nullopt; }
        }, v);
    }

public:
    ToNumberValue(const std::shared_ptr<Value> value): candidates({value}) {}
    ToNumberValue(const std::vector<std::shared_ptr<Value>> &candidates): candidates(candidates) {}

    std::unique_ptr<Value> clone() override {
        std::vector<std::shared_ptr<Value>> cloned;
        for (const auto &c: candidates) { cloned.push_back(c->clone()); }
        return std::make_unique<ToNumberValue>(cloned);
    }

    UsedKeysCollection getUsedKeys() const override {
        UsedKeysCollection usedKeys;
        for (const auto &c: candidates) { usedKeys.includeOther(c->getUsedKeys()); }
        return usedKeys;
    }

    using Value::evaluate;
    ValueVariant evaluate(const EvaluationContext &context, std::type_index) const override {
        for (const auto &c: candidates) {
            if (auto converted = tryConvert(c->evaluate(context))) {
                return *converted;
            }
        }
        return 0.0;
    };

    bool isEqual(const std::shared_ptr<Value>& other) const override {
        if (auto casted = std::dynamic_pointer_cast<ToNumberValue>(other)) {
            if (candidates.size() != casted->candidates.size()) { return false; }
            for (size_t i = 0; i < candidates.size(); i++) {
                if (!candidates[i]->isEqual(casted->candidates[i])) { return false; }
            }
            return true;
        }
        return false;
    }

    virtual void evaluateZoomRange(ZoomRange& zoomRange) override {
        for (const auto &c: candidates) { c->evaluateZoomRange(zoomRange); }
    }
};

class ToBooleanValue: public Value {
    const std::shared_ptr<Value> value;

public:
    ToBooleanValue(const std::shared_ptr<Value> value): value(value) {}

    std::unique_ptr<Value> clone() override {
        return std::make_unique<ToBooleanValue>(value->clone());
    }

    UsedKeysCollection getUsedKeys() const override {
        return value->getUsedKeys();
    }

    using Value::evaluate;
    ValueVariant evaluate(const EvaluationContext &context, std::type_index) const override {
        return std::visit(overloaded {
                [](const std::string &val){
                    return !val.empty();
                },
                [](double val){
                    return val != 0.0 && !std::isnan(val);
                },
                [](int64_t val){
                    return val != 0 && !std::isnan(val);
                },
                [](bool val){
                    return val;
                },
                [](const Color &val){
                    return true;
                },
                [](const std::vector<float> &val){
                    return true;
                },
                [](const std::vector<std::string> &val){
                    return true;
                },
                [](const std::vector<FormattedStringEntry> &val){
                    return true;
                },
                [](const std::monostate &val) {
                    return false;
                }
        }, value->evaluate(context));
    };

    bool isEqual(const std::shared_ptr<Value>& other) const override {
        if (auto casted = std::dynamic_pointer_cast<ToBooleanValue>(other)) {
            // Compare the value member
            if (value && casted->value && !value->isEqual(casted->value)) {
                return false;
            }
            return true; // All members are equal
        }
        return false; // Not the same type or nullptr
    }

    virtual void evaluateZoomRange(ZoomRange& zoomRange) override {
        value->evaluateZoomRange(zoomRange);
    }
};

class BooleanValue: public Value {
    const std::vector<std::shared_ptr<Value>> values;

public:
    BooleanValue(const std::shared_ptr<Value> value): values({value }) {}

    BooleanValue(const std::vector<std::shared_ptr<Value>> values): values(values) {}

    std::unique_ptr<Value> clone() override {
        std::vector<std::shared_ptr<Value>> clonedValues;
        for (const auto &value: values) {
            clonedValues.push_back(value->clone());
        }
        return std::make_unique<BooleanValue>(clonedValues);
    }

    UsedKeysCollection getUsedKeys() const override {
        UsedKeysCollection usedKeys;
        for (const auto &value: values) {
            const auto valueKeys = value->getUsedKeys();
            usedKeys.includeOther(valueKeys);
        }
        return usedKeys;
    }

    using Value::evaluate;
    ValueVariant evaluate(const EvaluationContext &context, std::type_index) const override {
        for (const auto &value: values) {
            auto variant = value->evaluate(context);
            if (std::holds_alternative<bool>(variant)) {
                return std::get<bool>(variant);
            }
        }
        return false;
    };

    bool isEqual(const std::shared_ptr<Value>& other) const override {
        if (auto casted = std::dynamic_pointer_cast<BooleanValue>(other)) {
            // Compare the value members
            for (const auto &value: values) {
                bool found = false;
                for (auto const &castedValue: casted->values) {
                    if (value && castedValue && value->isEqual(castedValue)) {
                        found = true;
                        break;
                    }
                }
                if (!found) {
                    return false;
                }
            }
            return true; // All members are equal
        }
        return false; // Not the same type or nullptr
    }

    virtual void evaluateZoomRange(ZoomRange& zoomRange) override {
        for(const auto& v : values) {
            v->evaluateZoomRange(zoomRange);
        }
    }
};


class InterpolatedTransposedMatchValue;
class StepTransposedMatchValue;
struct TransposedMatchHelpers;

class MatchValue: public Value {
    friend struct TransposedMatchHelpers;

    const std::shared_ptr<Value> compareValue;
    std::vector<std::pair<ValueVariant, std::shared_ptr<Value>>> valueMapping;
    const std::shared_ptr<Value> defaultValue;

    using StringIndex = std::unordered_map<std::string, size_t>;
    std::shared_ptr<const StringIndex> stringIndex;

    void indexStringLabels() {
        // Small matches are cheaper to scan. Mixed labels retain ValueVariant comparison semantics.
        if (valueMapping.size() < 16 || !std::all_of(valueMapping.begin(), valueMapping.end(), [](const auto &entry) {
            return std::holds_alternative<std::string>(entry.first);
        })) {
            return;
        }
        auto index = std::make_shared<StringIndex>();
        index->reserve(valueMapping.size());
        for (size_t i = 0; i < valueMapping.size(); ++i) {
            index->try_emplace(std::get<std::string>(valueMapping[i].first), i);
        }
        stringIndex = std::move(index);
    }

public:
    MatchValue(const std::shared_ptr<Value> compareValue,
               const std::map<std::set<ValueVariant>, std::shared_ptr<Value>> mapping,
               const std::shared_ptr<Value> defaultValue): compareValue(compareValue), defaultValue(defaultValue) {
        for (auto const &[keys, value]: mapping) {
            for(auto const& key : keys) {
                valueMapping.emplace_back(std::make_pair(key, value));
            }
        }
        indexStringLabels();
    }

    MatchValue(const std::shared_ptr<Value> compareValue,
               const std::vector<std::pair<ValueVariant, std::shared_ptr<Value>>> &mapping,
               const std::shared_ptr<Value> defaultValue)
            : compareValue(compareValue), valueMapping(mapping), defaultValue(defaultValue) {
        indexStringLabels();
    }


    std::unique_ptr<Value> clone() override {
        std::vector<std::pair<ValueVariant, std::shared_ptr<Value>>> clonedMapping;
        for (const auto &[variant, value] : valueMapping) {
            clonedMapping.emplace_back(variant, value->clone());
        }
        return std::make_unique<MatchValue>(compareValue->clone(), std::move(clonedMapping), defaultValue->clone());
    }

    UsedKeysCollection getUsedKeys() const override {
        UsedKeysCollection usedKeys;

        auto const compareValueKeys = compareValue->getUsedKeys();
        usedKeys.includeOther(compareValueKeys);

        auto const defaultValueKeys = defaultValue->getUsedKeys();
        usedKeys.includeOther(defaultValueKeys);

        for (auto const &i: valueMapping) {
            auto const valueKeys = i.second->getUsedKeys();
            usedKeys.includeOther(valueKeys);
        }

        return usedKeys;
    }

    using Value::evaluate;
    ValueVariant evaluate(const EvaluationContext &context, std::type_index expectedType) const override {
        const auto &value = compareValue->evaluate(context);

        if (stringIndex) {
            if (const auto *label = std::get_if<std::string>(&value)) {
                auto it = stringIndex->find(*label);
                if (it != stringIndex->end()) {
                    return valueMapping[it->second].second->evaluate(context, expectedType);
                }
            }
            return defaultValue->evaluate(context, expectedType);
        }
        for(const auto& i : valueMapping) {
            if(i.first == value) {
                return i.second->evaluate(context, expectedType);
            }
        }

        return defaultValue->evaluate(context, expectedType);
    };

    bool isEqual(const std::shared_ptr<Value>& other) const override {
        if (auto casted = std::dynamic_pointer_cast<MatchValue>(other)) {
            // Compare the compareValue member
            if (!compareValue->isEqual(casted->compareValue)) {
                return false;
            }
            // Compare the valueMapping member
            if (valueMapping.size() != casted->valueMapping.size()) {
                return false;
            }

            for (size_t i = 0; i < valueMapping.size(); ++i) {
                const auto &thisPair = valueMapping[i];
                const auto &otherPair = casted->valueMapping[i];
                // Compare the first value in the pair (ValueVariant)
                if (thisPair.first != otherPair.first) {
                    return false;
                }
                // Compare the second value in the pair (Value)
                if (thisPair.second && otherPair.second && !thisPair.second->isEqual(otherPair.second)) {
                    return false;
                }
            }
            // Compare the defaultValue member
            if (!defaultValue->isEqual(casted->defaultValue)) {
                return false;
            }
            return true; // All members are equal
        }
        return false; // Not the same type or nullptr
    };

    virtual void evaluateZoomRange(ZoomRange& zoomRange) override {
        compareValue->evaluateZoomRange(zoomRange);

        for(const auto& s : valueMapping) {
            s.second->evaluateZoomRange(zoomRange);
        }
    }
};


struct TransposedMatchHelpers {
    static std::optional<ValueVariant> staticOutput(const std::shared_ptr<Value> &value) {
        const auto staticVal = std::dynamic_pointer_cast<StaticValue>(value);
        if (!staticVal) {
            return std::nullopt;
        }
        return staticVal->evaluate(EvaluationContext(0, 0, nullptr, nullptr));
    }

    static bool matchHasStaticOutputs(const MatchValue &match) {
        if (!staticOutput(match.defaultValue)) {
            return false;
        }
        for (const auto &[_, branchValue] : match.valueMapping) {
            if (!staticOutput(branchValue)) {
                return false;
            }
        }
        return true;
    }

    static std::optional<InternedString> matchPropertyKey(const MatchValue &match) {
        const auto getProperty = std::dynamic_pointer_cast<GetPropertyValue>(match.compareValue);
        if (!getProperty || getProperty->getKey() == ValueKeys::ZOOM) {
            return std::nullopt;
        }
        return getProperty->getKey();
    }

    static void addBranchKey(std::vector<ValueVariant> &keys, const ValueVariant &branchKey) {
        for (const auto &existing : keys) {
            if (existing == branchKey) {
                return;
            }
        }
        keys.push_back(branchKey);
    }

    static void addBranchKeysFromMatch(std::vector<ValueVariant> &keys, const MatchValue &match) {
        for (const auto &[branchKey, _] : match.valueMapping) {
            addBranchKey(keys, branchKey);
        }
    }

    static std::vector<ValueVariant> collectMentionedBranchKeys(const std::vector<const MatchValue *> &matches) {
        std::vector<ValueVariant> keys;
        for (const MatchValue *match : matches) {
            if (match) {
                addBranchKeysFromMatch(keys, *match);
            }
        }
        return keys;
    }

    static std::optional<ValueVariant> outputForBranchKey(const MatchValue &match, const ValueVariant &branchKey) {
        for (const auto &[key, branchValue] : match.valueMapping) {
            if (key == branchKey) {
                return staticOutput(branchValue);
            }
        }
        return staticOutput(match.defaultValue);
    }

    static std::optional<ValueVariant> matchDefaultOutput(const MatchValue &match) {
        return staticOutput(match.defaultValue);
    }
};


class InterpolatedTransposedMatchValue : public Value {
    struct Stop {
        double zoom;
        std::shared_ptr<MatchValue> match;
        std::shared_ptr<StaticValue> literal;
    };

    static std::shared_ptr<InterpolatedValue> buildInterpolator(
        double interpolationBase,
        const std::vector<Stop> &stops,
        const std::function<std::optional<ValueVariant>(const MatchValue &)> &resolveMatchOutput) {
        std::vector<std::pair<double, std::shared_ptr<Value>>> interpSteps;
        interpSteps.reserve(stops.size());

        for (const auto &stop : stops) {
            if (stop.literal) {
                interpSteps.emplace_back(stop.zoom, stop.literal);
                continue;
            }

            const auto output = resolveMatchOutput(*stop.match);
            if (!output) {
                return nullptr;
            }
            interpSteps.emplace_back(stop.zoom, std::make_shared<StaticValue>(*output));
        }

        return std::make_shared<InterpolatedValue>(interpolationBase, interpSteps);
    }

public:
    static std::shared_ptr<Value> tryCreate(double interpolationBase,
                                            const std::vector<std::pair<double, std::shared_ptr<Value>>> &steps) {
        if (steps.empty()) {
            return nullptr;
        }

        std::vector<Stop> parsedStops;
        parsedStops.reserve(steps.size());
        std::optional<InternedString> propertyKey;
        bool hasMatchStop = false;

        for (const auto &[zoom, stepValue] : steps) {
            if (const auto literal = std::dynamic_pointer_cast<StaticValue>(stepValue)) {
                parsedStops.push_back({ zoom, nullptr, literal });
                continue;
            }

            const auto match = std::dynamic_pointer_cast<MatchValue>(stepValue);
            if (!match || !TransposedMatchHelpers::matchHasStaticOutputs(*match)) {
                return nullptr;
            }

            const auto stepKey = TransposedMatchHelpers::matchPropertyKey(*match);
            if (!stepKey) {
                return nullptr;
            }

            if (!propertyKey) {
                propertyKey = *stepKey;
            } else if (*propertyKey != *stepKey) {
                return nullptr;
            }

            hasMatchStop = true;
            parsedStops.push_back({ zoom, match, nullptr });
        }

        if (!hasMatchStop || !propertyKey) {
            return nullptr;
        }

        std::vector<const MatchValue *> matchSources;
        for (const auto &stop : parsedStops) {
            if (stop.match) {
                matchSources.push_back(stop.match.get());
            }
        }
        const auto branchKeys = TransposedMatchHelpers::collectMentionedBranchKeys(matchSources);

        auto defaultInterpolator = buildInterpolator(interpolationBase, parsedStops, [](const MatchValue &match) {
            return TransposedMatchHelpers::matchDefaultOutput(match);
        });
        if (!defaultInterpolator) {
            return nullptr;
        }

        std::vector<std::pair<ValueVariant, std::shared_ptr<InterpolatedValue>>> branchInterpolators;
        branchInterpolators.reserve(branchKeys.size());

        for (const auto &branchKey : branchKeys) {
            auto interpolator = buildInterpolator(interpolationBase, parsedStops, [&branchKey](const MatchValue &match) {
                return TransposedMatchHelpers::outputForBranchKey(match, branchKey);
            });
            if (!interpolator) {
                return nullptr;
            }

            branchInterpolators.emplace_back(branchKey, std::move(interpolator));
        }

        return std::make_shared<InterpolatedTransposedMatchValue>(*propertyKey,
                                                                  std::move(defaultInterpolator),
                                                                  std::move(branchInterpolators));
    }

    InterpolatedTransposedMatchValue(InternedString propertyKey,
                                     std::shared_ptr<InterpolatedValue> defaultInterpolator,
                                     std::vector<std::pair<ValueVariant, std::shared_ptr<InterpolatedValue>>> branchInterpolators)
        : propertyKey(propertyKey)
        , defaultInterpolator(std::move(defaultInterpolator))
        , branchInterpolators(std::move(branchInterpolators)) {}

    std::unique_ptr<Value> clone() override {
        std::vector<std::pair<ValueVariant, std::shared_ptr<InterpolatedValue>>> clonedBranchInterpolators;
        clonedBranchInterpolators.reserve(branchInterpolators.size());
        for (const auto &[key, interpolator] : branchInterpolators) {
            std::shared_ptr<Value> cloned(interpolator->clone());
            clonedBranchInterpolators.emplace_back(key, std::dynamic_pointer_cast<InterpolatedValue>(cloned));
        }

        std::shared_ptr<Value> clonedDefault(defaultInterpolator->clone());
        return std::make_unique<InterpolatedTransposedMatchValue>(propertyKey,
                                                                  std::dynamic_pointer_cast<InterpolatedValue>(clonedDefault),
                                                                  std::move(clonedBranchInterpolators));
    }

    UsedKeysCollection getUsedKeys() const override {
        UsedKeysCollection usedKeys = UsedKeysCollection({ ValueKeys::ZOOM });
        usedKeys.includeOther(UsedKeysCollection({ propertyKey }));
        return usedKeys;
    }

    using Value::evaluate;
    ValueVariant evaluate(const EvaluationContext &context, std::type_index expectedType) const override {
        if (!context.zoomLevel || !context.feature) {
            return ValueVariant(std::monostate{});
        }

        const ValueVariant propertyValue = propertyKey == ValueKeys::IDENTIFIER_KEY
            ? context.feature->getIdentifierValue()
            : context.feature->getValue(propertyKey);

        for (const auto &[key, interpolator] : branchInterpolators) {
            if (key == propertyValue) {
                return interpolator->evaluate(context, expectedType);
            }
        }

        return defaultInterpolator->evaluate(context, expectedType);
    }

    void evaluateZoomRange(ZoomRange& zoomRange) override {
        defaultInterpolator->evaluateZoomRange(zoomRange);
    }

    bool isEqual(const std::shared_ptr<Value> &other) const override {
        const auto casted = std::dynamic_pointer_cast<InterpolatedTransposedMatchValue>(other);
        if (!casted) {
            return false;
        }

        if (propertyKey != casted->propertyKey) {
            return false;
        }

        if (!defaultInterpolator->isEqual(casted->defaultInterpolator)) {
            return false;
        }

        if (branchInterpolators.size() != casted->branchInterpolators.size()) {
            return false;
        }

        for (size_t i = 0; i < branchInterpolators.size(); ++i) {
            if (branchInterpolators[i].first != casted->branchInterpolators[i].first) {
                return false;
            }
            if (!branchInterpolators[i].second->isEqual(casted->branchInterpolators[i].second)) {
                return false;
            }
        }

        return true;
    }

private:
    InternedString propertyKey;
    std::shared_ptr<InterpolatedValue> defaultInterpolator;
    std::vector<std::pair<ValueVariant, std::shared_ptr<InterpolatedValue>>> branchInterpolators;
};


class StepTransposedMatchValue : public Value {
    struct StepStop {
        double threshold;
        std::shared_ptr<MatchValue> match;
        std::shared_ptr<StaticValue> literal;
    };

    static std::shared_ptr<StepValue> buildStepValue(
        const std::optional<ValueVariant> &defaultOutput,
        const std::vector<StepStop> &stops,
        const std::function<std::optional<ValueVariant>(const MatchValue &)> &resolveMatchOutput) {
        if (!defaultOutput) {
            return nullptr;
        }

        std::vector<std::pair<std::shared_ptr<Value>, std::shared_ptr<Value>>> stepStops;
        stepStops.reserve(stops.size());

        for (const auto &stop : stops) {
            const auto threshold = std::make_shared<StaticValue>(stop.threshold);
            if (stop.literal) {
                stepStops.emplace_back(threshold, stop.literal);
                continue;
            }

            const auto output = resolveMatchOutput(*stop.match);
            if (!output) {
                return nullptr;
            }
            stepStops.emplace_back(threshold, std::make_shared<StaticValue>(*output));
        }

        return std::make_shared<StepValue>(std::make_shared<ZoomValue>(),
                                           stepStops,
                                           std::make_shared<StaticValue>(*defaultOutput));
    }

public:
    static std::shared_ptr<Value> tryCreate(const std::shared_ptr<Value> &compareValue,
                                            const std::shared_ptr<Value> &defaultValue,
                                            const std::vector<std::pair<std::shared_ptr<Value>, std::shared_ptr<Value>>> &stops) {
        if (!std::dynamic_pointer_cast<ZoomValue>(compareValue) || stops.empty()) {
            return nullptr;
        }

        std::shared_ptr<StaticValue> defaultLiteral;
        std::shared_ptr<MatchValue> defaultMatch;
        if (const auto literal = std::dynamic_pointer_cast<StaticValue>(defaultValue)) {
            defaultLiteral = literal;
        } else if (const auto match = std::dynamic_pointer_cast<MatchValue>(defaultValue)) {
            if (!TransposedMatchHelpers::matchHasStaticOutputs(*match)) {
                return nullptr;
            }
            defaultMatch = match;
        } else {
            return nullptr;
        }

        std::vector<StepStop> parsedStops;
        parsedStops.reserve(stops.size());
        std::optional<InternedString> propertyKey;
        bool hasMatchStop = defaultMatch != nullptr;

        if (defaultMatch) {
            const auto defaultKey = TransposedMatchHelpers::matchPropertyKey(*defaultMatch);
            if (!defaultKey) {
                return nullptr;
            }
            propertyKey = *defaultKey;
        }

        for (const auto &[thresholdValue, stopValue] : stops) {
            const auto thresholdStatic = std::dynamic_pointer_cast<StaticValue>(thresholdValue);
            if (!thresholdStatic || !thresholdStatic->isStaticNumber()) {
                return nullptr;
            }

            if (const auto literal = std::dynamic_pointer_cast<StaticValue>(stopValue)) {
                parsedStops.push_back({ thresholdStatic->getStaticDouble(), nullptr, literal });
                continue;
            }

            const auto match = std::dynamic_pointer_cast<MatchValue>(stopValue);
            if (!match || !TransposedMatchHelpers::matchHasStaticOutputs(*match)) {
                return nullptr;
            }

            const auto stepKey = TransposedMatchHelpers::matchPropertyKey(*match);
            if (!stepKey) {
                return nullptr;
            }

            if (!propertyKey) {
                propertyKey = *stepKey;
            } else if (*propertyKey != *stepKey) {
                return nullptr;
            }

            hasMatchStop = true;
            parsedStops.push_back({ thresholdStatic->getStaticDouble(), match, nullptr });
        }

        if (!hasMatchStop || !propertyKey) {
            return nullptr;
        }

        std::vector<const MatchValue *> matchSources;
        if (defaultMatch) {
            matchSources.push_back(defaultMatch.get());
        }
        for (const auto &stop : parsedStops) {
            if (stop.match) {
                matchSources.push_back(stop.match.get());
            }
        }
        const auto branchKeys = TransposedMatchHelpers::collectMentionedBranchKeys(matchSources);

        std::optional<ValueVariant> defaultStepOutput;
        if (defaultLiteral) {
            defaultStepOutput = TransposedMatchHelpers::staticOutput(defaultLiteral);
        } else {
            defaultStepOutput = TransposedMatchHelpers::matchDefaultOutput(*defaultMatch);
        }

        auto defaultStepper = buildStepValue(defaultStepOutput, parsedStops, [](const MatchValue &match) {
            return TransposedMatchHelpers::matchDefaultOutput(match);
        });
        if (!defaultStepper) {
            return nullptr;
        }

        std::vector<std::pair<ValueVariant, std::shared_ptr<StepValue>>> branchSteppers;
        branchSteppers.reserve(branchKeys.size());

        for (const auto &branchKey : branchKeys) {
            std::optional<ValueVariant> branchDefaultOutput;
            if (defaultLiteral) {
                branchDefaultOutput = TransposedMatchHelpers::staticOutput(defaultLiteral);
            } else {
                branchDefaultOutput = TransposedMatchHelpers::outputForBranchKey(*defaultMatch, branchKey);
            }

            auto stepper = buildStepValue(branchDefaultOutput, parsedStops, [&branchKey](const MatchValue &match) {
                return TransposedMatchHelpers::outputForBranchKey(match, branchKey);
            });
            if (!stepper) {
                return nullptr;
            }

            branchSteppers.emplace_back(branchKey, std::move(stepper));
        }

        return std::make_shared<StepTransposedMatchValue>(*propertyKey,
                                                          std::move(defaultStepper),
                                                          std::move(branchSteppers));
    }

    StepTransposedMatchValue(InternedString propertyKey,
                             std::shared_ptr<StepValue> defaultStepper,
                             std::vector<std::pair<ValueVariant, std::shared_ptr<StepValue>>> branchSteppers)
        : propertyKey(propertyKey)
        , defaultStepper(std::move(defaultStepper))
        , branchSteppers(std::move(branchSteppers)) {}

    std::unique_ptr<Value> clone() override {
        std::vector<std::pair<ValueVariant, std::shared_ptr<StepValue>>> clonedBranchSteppers;
        clonedBranchSteppers.reserve(branchSteppers.size());
        for (const auto &[key, stepper] : branchSteppers) {
            std::shared_ptr<Value> cloned(stepper->clone());
            clonedBranchSteppers.emplace_back(key, std::dynamic_pointer_cast<StepValue>(cloned));
        }

        std::shared_ptr<Value> clonedDefault(defaultStepper->clone());
        return std::make_unique<StepTransposedMatchValue>(propertyKey,
                                                          std::dynamic_pointer_cast<StepValue>(clonedDefault),
                                                          std::move(clonedBranchSteppers));
    }

    UsedKeysCollection getUsedKeys() const override {
        UsedKeysCollection usedKeys = UsedKeysCollection({ ValueKeys::ZOOM });
        usedKeys.includeOther(UsedKeysCollection({ propertyKey }));
        return usedKeys;
    }

    using Value::evaluate;
    ValueVariant evaluate(const EvaluationContext &context, std::type_index expectedType) const override {
        if (!context.zoomLevel || !context.feature) {
            return ValueVariant(std::monostate{});
        }

        const ValueVariant propertyValue = propertyKey == ValueKeys::IDENTIFIER_KEY
            ? context.feature->getIdentifierValue()
            : context.feature->getValue(propertyKey);

        for (const auto &[key, stepper] : branchSteppers) {
            if (key == propertyValue) {
                return stepper->evaluate(context, expectedType);
            }
        }

        return defaultStepper->evaluate(context, expectedType);
    }

    void evaluateZoomRange(ZoomRange& zoomRange) override {
        defaultStepper->evaluateZoomRange(zoomRange);
    }

    bool isEqual(const std::shared_ptr<Value> &other) const override {
        const auto casted = std::dynamic_pointer_cast<StepTransposedMatchValue>(other);
        if (!casted) {
            return false;
        }

        if (propertyKey != casted->propertyKey) {
            return false;
        }

        if (!defaultStepper->isEqual(casted->defaultStepper)) {
            return false;
        }

        if (branchSteppers.size() != casted->branchSteppers.size()) {
            return false;
        }

        for (size_t i = 0; i < branchSteppers.size(); ++i) {
            if (branchSteppers[i].first != casted->branchSteppers[i].first) {
                return false;
            }
            if (!branchSteppers[i].second->isEqual(casted->branchSteppers[i].second)) {
                return false;
            }
        }

        return true;
    }

private:
    InternedString propertyKey;
    std::shared_ptr<StepValue> defaultStepper;
    std::vector<std::pair<ValueVariant, std::shared_ptr<StepValue>>> branchSteppers;
};


class PropertyFilter : public Value {
private:
    std::shared_ptr<Value> defaultValue;
    std::vector<std::pair<ValueVariant, std::shared_ptr<Value>>> valueMapping;
    const InternedString key;

public:
    PropertyFilter(const std::map<std::set<ValueVariant>, std::shared_ptr<Value>> mapping,
                const std::shared_ptr<Value> defaultValue, InternedString key): defaultValue(defaultValue), key(key) {
        for (auto const &entry: mapping) {
            for(auto const& v : entry.first) {
                valueMapping.emplace_back(std::make_pair(v, entry.second));
            }
        }
    }

    PropertyFilter(const std::vector<std::pair<ValueVariant, std::shared_ptr<Value>>> &mapping,
                const std::shared_ptr<Value> defaultValue, InternedString key)
                : defaultValue(defaultValue), valueMapping(mapping), key(key) {}

    std::unique_ptr<Value> clone() override {
        std::vector<std::pair<ValueVariant , std::shared_ptr<Value>>> clonedMapping;
        for (const auto &[variant, value] : valueMapping) {
            clonedMapping.emplace_back(variant, value->clone());
        }
        return std::make_unique<PropertyFilter>(std::move(clonedMapping), defaultValue->clone(), key);
    }

    UsedKeysCollection getUsedKeys() const override {
        return UsedKeysCollection({ key });
    }

    using Value::evaluate;
    ValueVariant evaluate(const EvaluationContext &context, std::type_index expectedType) const override {
        const auto p = key == ValueKeys::IDENTIFIER_KEY
            ? context.feature->getIdentifierValue()
            : context.feature->getValue(key);

        if(!std::holds_alternative<std::monostate>(p)) {
            for(const auto& m : valueMapping) {
                if(m.first == p && m.second) {
                    return m.second->evaluate(context, expectedType);
                }
            }
        }

        return defaultValue->evaluate(context, expectedType);
    };

    bool isEqual(const std::shared_ptr<Value>& other) const override {
        if (auto casted = std::dynamic_pointer_cast<PropertyFilter>(other)) {
            // Compare the defaultValue member
            if (!defaultValue->isEqual(casted->defaultValue)) {
                return false;
            }

            // Compare the valueMapping member
            if (valueMapping.size() != casted->valueMapping.size()) {
                return false;
            }

            for (size_t i = 0; i < valueMapping.size(); ++i) {
                const auto &thisPair = valueMapping[i];
                const auto &otherPair = casted->valueMapping[i];

                // Compare the first value in the pair (ValueVariant)
                if (thisPair.first != otherPair.first) {
                    return false;
                }

                // Compare the second value in the pair (Value)
                if (thisPair.second && otherPair.second && !thisPair.second->isEqual(otherPair.second)) {
                    return false;
                }
            }

            // Compare the key member
            if (key != casted->key) {
                return false;
            }

            return true; // All members are equal
        }

        return false; // Not the same type or nullptr
    };

    virtual void evaluateZoomRange(ZoomRange& zoomRange) override {
        defaultValue->evaluateZoomRange(zoomRange);

        for(const auto& s : valueMapping) {
            s.second->evaluateZoomRange(zoomRange);
        }
    }
};

enum class LogOpType {
    AND,
    OR,
    NOT
};

class LogOpValue : public Value {
public:
    LogOpValue(const LogOpType &logOpType, const std::shared_ptr<Value> &lhs, const std::shared_ptr<Value> &rhs = nullptr) : logOpType(logOpType), lhs(lhs), rhs(rhs) {}

    std::unique_ptr<Value> clone() override {
        switch (logOpType) {
            case LogOpType::AND:
            case LogOpType::OR:
                return std::make_unique<LogOpValue>(logOpType, lhs->clone(), rhs->clone());
            case LogOpType::NOT:
                return std::make_unique<LogOpValue>(logOpType, lhs->clone());
            default:
#if __cplusplus >= 202302L
                std::unreachable();
#else
                __builtin_unreachable();
#endif
        }
    }

    UsedKeysCollection getUsedKeys() const override {
        UsedKeysCollection usedKeys;

        auto const lhsKeys = lhs->getUsedKeys();
        usedKeys.includeOther(lhsKeys);

        if (rhs) {
            auto const rhsKeys = rhs->getUsedKeys();
            usedKeys.includeOther(rhsKeys);
        }

        return usedKeys;
    }

    using Value::evaluate;
    ValueVariant evaluate(const EvaluationContext &context, std::type_index) const override {
        switch (logOpType) {
            case LogOpType::AND:
                return lhs->evaluateOr(context, false) && rhs && rhs->evaluateOr(context, false);
            case LogOpType::OR:
                return lhs->evaluateOr(context, false) || (rhs && rhs->evaluateOr(context, false));
            case LogOpType::NOT:
                return !lhs->evaluateOr(context, false);
            default:
#if __cplusplus >= 202302L
                std::unreachable();
#else
                __builtin_unreachable();
#endif
        }
    };

    bool isEqual(const std::shared_ptr<Value>& other) const override {
        if (auto casted = std::dynamic_pointer_cast<LogOpValue>(other)) {
            // Compare the logOpType member
            if (logOpType != casted->logOpType) {
                return false;
            }

            if (lhs && casted->lhs && !lhs->isEqual(casted->lhs)) {
                return false;
            }

            if (rhs && casted->rhs && !rhs->isEqual(casted->rhs)) {
                return false;
            }

            return true; // All members are equal
        }

        return false; // Not the same type or nullptr
    };

    virtual void evaluateZoomRange(ZoomRange& zoomRange) override {
        lhs->evaluateZoomRange(zoomRange);

        if(rhs) {
            rhs->evaluateZoomRange(zoomRange);
        }
    }

private:
    const LogOpType logOpType;
    const std::shared_ptr<Value> lhs;
    const std::shared_ptr<Value> rhs;
};

class AllValue: public Value {
public:
    AllValue(const std::vector<std::shared_ptr<Value>> values) : values(values) {}

    std::unique_ptr<Value> clone() override {
        std::vector<std::shared_ptr<Value>> clonedValues;
        for (const auto &value : values) {
            clonedValues.push_back(value->clone());
        }
        return std::make_unique<AllValue>(std::move(clonedValues));
    }

    UsedKeysCollection getUsedKeys() const override {
        UsedKeysCollection usedKeys;
        for (auto const &value: values) {
            auto const setKeys = value->getUsedKeys();
            usedKeys.includeOther(setKeys);
        }
        return usedKeys;
    }

    using Value::evaluate;
    ValueVariant evaluate(const EvaluationContext &context, std::type_index) const override {
        for (auto const &value: values) {
            if (!value->evaluateOr(context, false)) {
                return false;
            }
        }
        return true;
    };

    bool isEqual(const std::shared_ptr<Value>& other) const override {
        if (auto casted = std::dynamic_pointer_cast<AllValue>(other)) {
            // Compare the sizes of the values vectors
            if (values.size() != casted->values.size()) {
                return false;
            }

            // Compare each value in the values vectors
            for (size_t i = 0; i < values.size(); ++i) {
                if (values[i] && casted->values[i] && !values[i]->isEqual(casted->values[i])) {
                    return false;
                }
            }
            return true; // All values are equal
        }

        return false; // Not the same type or nullptr
    };

    virtual void evaluateZoomRange(ZoomRange& zoomRange) override {
        for(const auto &v : values) {
            v->evaluateZoomRange(zoomRange);
        }
    }

private:
    const std::vector<std::shared_ptr<Value>> values;
};

class AnyValue: public Value {
public:
    AnyValue(const std::vector<std::shared_ptr<Value>> values) : values(values) {}

    std::unique_ptr<Value> clone() override {
        std::vector<std::shared_ptr<Value>> clonedValues;
        for (const auto &value : values) {
            clonedValues.push_back(value->clone());
        }
        return std::make_unique<AnyValue>(std::move(clonedValues));
    }

    UsedKeysCollection getUsedKeys() const override {
        UsedKeysCollection usedKeys;
        for (auto const &value: values) {
            auto const setKeys = value->getUsedKeys();
            usedKeys.includeOther(setKeys);
        }
        return usedKeys;
    }

    using Value::evaluate;
    ValueVariant evaluate(const EvaluationContext &context, std::type_index) const override {
        for (auto const &value: values) {
            if (value->evaluateOr(context, false)) {
                return true;
            }
        }
        return false;
    };

    bool isEqual(const std::shared_ptr<Value>& other) const override {
        if (auto casted = std::dynamic_pointer_cast<AnyValue>(other)) {
            // Compare the sizes of the values vectors
            if (values.size() != casted->values.size()) {
                return false;
            }
            
            // Compare each value in the values vectors
            for (size_t i = 0; i < values.size(); ++i) {
                if (values[i] && casted->values[i] && !values[i]->isEqual(casted->values[i])) {
                    return false;
                }
            }
            return true; // All values are equal
        }
        
        return false; // Not the same type or nullptr
    }

    virtual void evaluateZoomRange(ZoomRange& zoomRange) override {
        for(const auto &v : values) {
            v->evaluateZoomRange(zoomRange);
        }
    }

private:
    const std::vector<std::shared_ptr<Value>> values;
};

class PropertyCompareValue: public Value {
public:
    PropertyCompareValue(const std::shared_ptr<Value> lhs, const std::shared_ptr<Value> rhs, const PropertyCompareType type) : lhs(lhs), rhs( rhs), type(type) {
        assert(lhs);
        assert(rhs);
    }

    std::unique_ptr<Value> clone() override {
        return std::make_unique<PropertyCompareValue>(lhs->clone(), rhs->clone(), type);
    }

    UsedKeysCollection getUsedKeys() const override {
        UsedKeysCollection usedKeys;

        auto const lhsKeys = lhs->getUsedKeys();
        usedKeys.includeOther(lhsKeys);

        auto const rhsKeys = rhs->getUsedKeys();
        usedKeys.includeOther(rhsKeys);

        return usedKeys;
    }

 using Value::evaluate;
 ValueVariant evaluate(const EvaluationContext &context, std::type_index) const override {
     auto const &lhsValue = lhs->evaluate(context);
     auto const &rhsValue = rhs->evaluate(context);

     // Do not try to compare not existent values. Parent value will handle default case.
     if (std::holds_alternative<std::monostate>(lhsValue) || std::holds_alternative<std::monostate>(rhsValue)) {
         switch (type) {
             case PropertyCompareType::EQUAL:
                 return lhsValue == rhsValue;
             case PropertyCompareType::NOTEQUAL:
                 return lhsValue != rhsValue;
             case PropertyCompareType::LESS:
                 return std::monostate();
             case PropertyCompareType::LESSEQUAL:
                 return std::monostate();
             case PropertyCompareType::GREATER:
                 return std::monostate();
             case PropertyCompareType::GREATEREQUAL:
                 return std::monostate();
         }
     }

     if (std::holds_alternative<Color>(lhsValue) && std::holds_alternative<std::string>(rhsValue)) {
         auto lhsColor = std::get<Color>(lhsValue);
         if (auto rhsColor = ColorUtil::fromString(std::get<std::string>(rhsValue))) {
             return lhsColor == *rhsColor;
         }
     }
     
     if (std::holds_alternative<std::string>(lhsValue) && std::holds_alternative<Color>(rhsValue)) {
         auto rhsColor = std::get<Color>(rhsValue);
         if (auto lhsColor = ColorUtil::fromString(std::get<std::string>(lhsValue))) {
             return *lhsColor == rhsColor;
         }
     }
     
     return ValueVariantCompareHelper::compare(lhsValue, rhsValue, type);
 };

    bool isEqual(const std::shared_ptr<Value>& other) const override {
        if (auto casted = std::dynamic_pointer_cast<PropertyCompareValue>(other)) {
            if (lhs && casted->lhs && !lhs->isEqual(casted->lhs)) {
                return false;
            }

            if (rhs && casted->rhs && !rhs->isEqual(casted->rhs)) {
                return false;
            }

            // Compare the comparison type
            if (type != casted->type) {
                return false;
            }

            return true; // All values and types are equal
        }

        return false; // Not the same type or nullptr
    }

    virtual void evaluateZoomRange(ZoomRange& zoomRange) override {
        lhs->evaluateZoomRange(zoomRange);
        rhs->evaluateZoomRange(zoomRange);
    }

private:
    const std::shared_ptr<Value> lhs;
    const std::shared_ptr<Value> rhs;
    const PropertyCompareType type;
};

class InFilter : public Value {
private:
    const std::unordered_set<ValueVariant> values;
    const std::shared_ptr<Value> dynamicValues;
    const std::shared_ptr<Value> key;
public:
    InFilter(const std::shared_ptr<Value> key, const std::unordered_set<ValueVariant> values, const std::shared_ptr<Value> dynamicValues)
            : values(values), key(key), dynamicValues(dynamicValues) {
    }

    std::unique_ptr<Value> clone() override {
        return std::make_unique<InFilter>(key, values, dynamicValues);
    }

    UsedKeysCollection getUsedKeys() const override {
        UsedKeysCollection usedKeys = key->getUsedKeys();
        if (dynamicValues) {
            auto const setKeys = dynamicValues->getUsedKeys();
            usedKeys.includeOther(setKeys);
        }
        return usedKeys;
    }

    using Value::evaluate;
    ValueVariant evaluate(const EvaluationContext &context, std::type_index) const override {
        auto const &value = key->evaluate(context);
        if (values.count(value) != 0) {
            return true;
        }

        if (dynamicValues) {
            auto const &dynamicVariants = dynamicValues->evaluate(context);

            if (std::holds_alternative<std::vector<std::string>>(dynamicVariants)) {
                if (std::holds_alternative<std::string>(value)) {
                    const auto& stringValue = std::get<std::string>(value);
                    const auto& strings = std::get<std::vector<std::string>>(dynamicVariants);
                    for (auto const &string: strings) {
                        if (string == stringValue) {
                            return true;
                        }
                    }
                }
            } else if (std::holds_alternative<std::string>(dynamicVariants)) {
                // needle is coerced to a string (bool/number stringified) for the substring search
                bool ok = false;
                auto const needleStr = stringifyForSearch(value, ok);
                if (ok && std::get<std::string>(dynamicVariants).find(needleStr) != std::string::npos) {
                    return true;
                }
            } else if (std::holds_alternative<std::vector<float>>(dynamicVariants)) {
                if (std::holds_alternative<double>(value) || std::holds_alternative<int64_t>(value)) {
                    double const doubleValue = std::holds_alternative<double>(value)
                            ? std::get<double>(value) : (double) std::get<int64_t>(value);

                    const auto& floats = std::get<std::vector<float>>(dynamicVariants);
                    for (auto const &f: floats) {
                        if (f == doubleValue) {
                            return true;
                        }
                    }
                }
            }
        }

        return false;
    };


    bool isEqual(const std::shared_ptr<Value>& other) const override {
        if (auto casted = std::dynamic_pointer_cast<InFilter>(other)) {
            // Compare the key
            if (key != casted->key) {
                return false;
            }

            // Compare the values
            if (values != casted->values) {
                return false;
            }

            if (dynamicValues != casted->dynamicValues) {
                return false;
            }

            return true; // Key and values are equal
        }

        return false; // Not the same type or nullptr
    }

    virtual void evaluateZoomRange(ZoomRange& zoomRange) override {
        dynamicValues->evaluateZoomRange(zoomRange);
    }
};

class NotInFilter : public Value {
private:
    const std::unordered_set<ValueVariant> values;
    const std::shared_ptr<Value> dynamicValues;
    const std::shared_ptr<Value> key;
public:
    NotInFilter(const std::shared_ptr<Value> key, const std::unordered_set<ValueVariant> values, const std::shared_ptr<Value> dynamicValues)
            : values(values), key(key), dynamicValues(dynamicValues) {}

    std::unique_ptr<Value> clone() override {
        return std::make_unique<NotInFilter>(key, values, dynamicValues);
    }

    UsedKeysCollection getUsedKeys() const override {
        UsedKeysCollection usedKeys = key->getUsedKeys();
        if (dynamicValues) {
            auto const setKeys = dynamicValues->getUsedKeys();
            usedKeys.includeOther(setKeys);
        }
        return usedKeys;
    }

    using Value::evaluate;
    ValueVariant evaluate(const EvaluationContext &context, std::type_index) const override {
        auto const &value = key->evaluate(context);
        if (values.count(value) != 0) {
            return false;
        }

        if (dynamicValues) {
            auto const dynamicVariants = dynamicValues->evaluate(context);

            if (std::holds_alternative<std::vector<std::string>>(dynamicVariants)) {
                if (std::holds_alternative<std::string>(value)) {
                    const auto &stringValue = std::get<std::string>(value);
                    const auto &strings = std::get<std::vector<std::string>>(dynamicVariants);
                    for (auto const &string: strings) {
                        if (string == stringValue) {
                            return false;
                        }
                    }
                }
            } else if (std::holds_alternative<std::string>(dynamicVariants)) {
                // needle is coerced to a string (bool/number stringified) for the substring search
                bool ok = false;
                auto const needleStr = stringifyForSearch(value, ok);
                if (ok && std::get<std::string>(dynamicVariants).find(needleStr) != std::string::npos) {
                    return false;
                }
            } else if (std::holds_alternative<std::vector<float>>(dynamicVariants)) {
                if (std::holds_alternative<double>(value) || std::holds_alternative<int64_t>(value)) {
                    double const doubleValue = std::holds_alternative<double>(value)
                            ? std::get<double>(value) : (double) std::get<int64_t>(value);

                    const auto& floats = std::get<std::vector<float>>(dynamicVariants);
                    for (auto const &f: floats) {
                        if (f == doubleValue) {
                            return false;
                        }
                    }
                }
            }
        }

        return true;
    };


    bool isEqual(const std::shared_ptr<Value>& other) const override {
        if (auto casted = std::dynamic_pointer_cast<NotInFilter>(other)) {
            // Compare the key
            if (key != casted->key) {
                return false;
            }
            // Compare the values
            if (values != casted->values) {
                return false;
            }

            if (dynamicValues != casted->dynamicValues) {
                return false;
            }

            return true; // Key and values are equal
        }
        return false; // Not the same type or nullptr
    }

    virtual void evaluateZoomRange(ZoomRange& zoomRange) override {
        dynamicValues->evaluateZoomRange(zoomRange);
    }
};

struct FormatValueWrapper {
    FormatValueWrapper(const std::shared_ptr<Value> value, float scale) : value(value), scale(scale) {}
    std::shared_ptr<Value> value;
    float scale;
};

class FormatValue : public Value {
public:
    FormatValue(const std::vector<FormatValueWrapper> values) : values(values) {};

    std::unique_ptr<Value> clone() override {
        std::vector<FormatValueWrapper> clonedValues;
        for (const auto &value : values) {
            clonedValues.emplace_back(value.value->clone(), value.scale);
        }
        return std::make_unique<FormatValue>(std::move(values));
    }

    UsedKeysCollection getUsedKeys() const override {
        UsedKeysCollection usedKeys;
        for (auto const &wrapper: values) {
            auto const setKeys = wrapper.value->getUsedKeys();
            usedKeys.includeOther(setKeys);
        }
        return usedKeys;
    }

    using Value::evaluate;
    ValueVariant evaluate(const EvaluationContext &context, std::type_index) const override {
        std::vector<FormattedStringEntry> result;
        result.reserve(values.size());
        for (const auto &wrapper : values) {
            result.emplace_back(std::visit(valueVariantToStringVisitor, wrapper.value->evaluate(context)), wrapper.scale);
        }
        return result;
    };

    bool isEqual(const std::shared_ptr<Value>& other) const override {
        if (auto casted = std::dynamic_pointer_cast<FormatValue>(other)) {
            // Compare the values
            if (values.size() != casted->values.size()) {
                return false;
            }

            for (size_t i = 0; i < values.size(); i++) {
                const FormatValueWrapper& thisWrapper = values[i];
                const FormatValueWrapper& otherWrapper = casted->values[i];

                if (thisWrapper.value && otherWrapper.value && !thisWrapper.value->isEqual(otherWrapper.value)) {
                    return false;
                }
                if (thisWrapper.scale != otherWrapper.scale) {
                    return false;
                }
            }

            return true; // Values are equal
        }

        return false; // Not the same type or nullptr
    }

    virtual void evaluateZoomRange(ZoomRange& zoomRange) override {
        for(const auto& f : values) {
            f.value->evaluateZoomRange(zoomRange);
        }
    }

private:
    const std::vector<FormatValueWrapper> values;
};

class NumberFormatValue : public Value {
public:
    NumberFormatValue(const std::shared_ptr<Value> &value, int minFractionDigits = 0, int maxFactionDigits = 0)
            : value(value), minFractionDigits(minFractionDigits), maxFractionDigits(maxFactionDigits) {}

    std::unique_ptr<Value> clone() override {
        return std::make_unique<NumberFormatValue>(value->clone(), minFractionDigits, maxFractionDigits);
    }

    UsedKeysCollection getUsedKeys() const override {
        return value->getUsedKeys();
    }

    using Value::evaluate;
    ValueVariant evaluate(const EvaluationContext &context, std::type_index) const override {
        auto valueVariant = value->evaluate(context);

        std::optional<double> numberValue = std::nullopt;
        if (std::holds_alternative<double>(valueVariant)) {
            numberValue = std::get<double>(valueVariant);
        } else if (std::holds_alternative<int64_t>(valueVariant)) {
            numberValue = std::get<int64_t>(valueVariant);
        } else if (std::holds_alternative<std::string>(valueVariant)) {
            // try to parse the string
            try {
                numberValue = std::stod(std::get<std::string>(valueVariant));
            } catch (const std::invalid_argument &e) {
                return std::monostate();
            }
        }

        if (!numberValue.has_value()) {
            return std::monostate();
        }

        double factor = std::pow(10, maxFractionDigits);
        double roundedVal = std::round(*numberValue * factor) / factor;

        std::stringstream resultStream;
        resultStream << std::fixed << std::setprecision(maxFractionDigits) << roundedVal;
        std::string result = resultStream.str();
        size_t decimalPointPos = result.find('.');
        if (decimalPointPos != std::string::npos) {
            while (result.back() == '0' || result.length() - decimalPointPos - 1 > maxFractionDigits) {
                result.pop_back();
            }
        }
        if (maxFractionDigits == 0) {
            if (result.back() == '.') {
                result.pop_back();
            }
        } else if (minFractionDigits > 0) {
            if (decimalPointPos == std::string::npos) {
                decimalPointPos = result.length();
                result += '.';
            }

            size_t fractionDigits = result.length() - decimalPointPos - 1;
            size_t zerosToAdd = minFractionDigits - fractionDigits;

            if (zerosToAdd > 0) {
                result.append(zerosToAdd, '0');
            }
        }

        return result;
    }

    bool isEqual(const std::shared_ptr<Value> &other) const override {
        if (auto casted = std::dynamic_pointer_cast<NumberFormatValue>(other)) {
            if (value && casted->value && !value->isEqual(casted->value)) {
                return false;
            }
            if (minFractionDigits != casted->minFractionDigits || maxFractionDigits != casted->maxFractionDigits) {
                return false;
            }
            return true;
        }
        return false;
    }

    virtual void evaluateZoomRange(ZoomRange& zoomRange) override {
        value->evaluateZoomRange(zoomRange);
    }

private:
    const std::shared_ptr<Value> value;
    int minFractionDigits = 0;
    int maxFractionDigits = 0;
};

enum class MathOperation {
    MINUS,
    PLUS,
    MULTIPLY,
    DIVIDE,
    MODULO,
    POWER,
    ABS,
    ACOS,
    ASIN,
    ATAN,
    CEIL,
    COS,
    FLOOR,
    LN,
    LOG2,
    LOG10,
    ROUND,
    SIN,
    SQRT,
    TAN
};

class MathValue: public Value {
public:
    MathValue(const std::shared_ptr<Value> lhs, const std::shared_ptr<Value> rhs, const MathOperation operation) : lhs(lhs), rhs( rhs), operation(operation) {
        assert(lhs);
    }

    std::unique_ptr<Value> clone() override {
        return std::make_unique<MathValue>(lhs->clone(), rhs ? rhs->clone() : nullptr, operation);
    }

    UsedKeysCollection getUsedKeys() const override {
        UsedKeysCollection usedKeys;

        auto const lhsKeys = lhs->getUsedKeys();
        usedKeys.includeOther(lhsKeys);

        if (rhs) {
            auto const rhsKeys = rhs->getUsedKeys();
            usedKeys.includeOther(rhsKeys);
        }

        return usedKeys;
    }

    using Value::evaluate;
    ValueVariant evaluate(const EvaluationContext &context, std::type_index) const override {

        auto const lhsValue = lhs->evaluateOr(context, (double) 0.0);
        auto const rhsValue = rhs ? rhs->evaluateOr(context, (double) 0.0) : 0;
        switch (operation) {
            case MathOperation::MINUS:
                if (!rhs) { return 0.0 - lhsValue; }
                return lhsValue - rhsValue;
            case MathOperation::PLUS:
                return lhsValue + rhsValue;
            case MathOperation::MULTIPLY:
                return lhsValue * rhsValue;
            case MathOperation::DIVIDE:
                return lhsValue / rhsValue;
            case MathOperation::MODULO:
                return std::fmod(lhsValue, rhsValue);
            case MathOperation::POWER:
                return std::pow(lhsValue,  rhsValue);
            case MathOperation::ABS:
                return std::abs(lhsValue);
            case MathOperation::ACOS:
                return std::acos(lhsValue);
            case MathOperation::ASIN:
                return std::asin(lhsValue);
            case MathOperation::ATAN:
                return std::atan(lhsValue);
            case MathOperation::CEIL:
                return std::ceil(lhsValue);
            case MathOperation::COS:
                return std::cos(lhsValue);
            case MathOperation::FLOOR:
                return std::floor(lhsValue);
            case MathOperation::LN:
                return std::log(lhsValue);
            case MathOperation::LOG2:
                return std::log2(lhsValue);
            case MathOperation::LOG10:
                return std::log10(lhsValue);
            case MathOperation::ROUND:
                return std::round(lhsValue);
            case MathOperation::SIN:
                return std::sin(lhsValue);
            case MathOperation::SQRT:
                return std::sqrt(lhsValue);
            case MathOperation::TAN:
                return std::tan(lhsValue);
            default:
#if __cplusplus >= 202302L
                std::unreachable();
#else
                __builtin_unreachable();
#endif
        }
    };

    bool isEqual(const std::shared_ptr<Value>& other) const override {
        if (auto casted = std::dynamic_pointer_cast<MathValue>(other)) {
            // Compare the values
            if (lhs && casted->lhs && !lhs->isEqual(casted->lhs)) {
                return false;
            }
            if (rhs && casted->rhs && !rhs->isEqual(casted->rhs)) {
                return false;
            }
            if (operation != casted->operation) {
                return false;
            }

            return true; // Values are equal
        }

        return false; // Not the same type or nullptr
    }

    virtual void evaluateZoomRange(ZoomRange& zoomRange) override {
        lhs->evaluateZoomRange(zoomRange);
        rhs->evaluateZoomRange(zoomRange);
    }


private:
    const std::shared_ptr<Value> lhs;
    const std::shared_ptr<Value> rhs;
    const MathOperation operation;

    std::optional<ValueVariant> staticValue;
};

class LengthValue: public Value {
    const std::shared_ptr<Value> value;

public:
    LengthValue(const std::shared_ptr<Value> value): value(value) {}

    std::unique_ptr<Value> clone() override {
        return std::make_unique<LengthValue>(value->clone());
    }

    UsedKeysCollection getUsedKeys() const override {
        return value->getUsedKeys();
    }

    using Value::evaluate;
    ValueVariant evaluate(const EvaluationContext &context, std::type_index) const override {
        return std::visit(overloaded {
            [](const std::string &val){
                return (int64_t) val.size();
            },
            [](double val){
                return (int64_t) 0;
            },
            [](int64_t val){
                return (int64_t) 0;
            },
            [](bool val){
                return (int64_t) 0;
            },
            [](const Color &val){
                return (int64_t) 0;
            },
            [](const std::vector<float> &val){
                return (int64_t) val.size();
            },
            [](const std::vector<std::string> &val){
                return (int64_t) val.size();
            },
            [](const std::vector<FormattedStringEntry> &val){
                return (int64_t) val.size();
            },
            [](const std::monostate &val) {
                return (int64_t)0;
            }
        }, value->evaluate(context));
    };

    bool isEqual(const std::shared_ptr<Value>& other) const override {
        if (auto casted = std::dynamic_pointer_cast<LengthValue>(other)) {
            // Compare the value member
            if (value && casted->value && !value->isEqual(casted->value)) {
                return false;
            }

            return true; // Values are equal
        }

        return false; // Not the same type or nullptr
    }

    virtual void evaluateZoomRange(ZoomRange& zoomRange) override {
        value->evaluateZoomRange(zoomRange);
    }
};

class CoalesceValue : public Value {
private:
    const std::vector<std::shared_ptr<Value>> values;
public:
    CoalesceValue(const std::vector<std::shared_ptr<Value>> &values): values(values){}

    std::unique_ptr<Value> clone() override {
        std::vector<std::shared_ptr<Value>> clonedValues;
        for (const auto &value: values) {
            clonedValues.push_back(value->clone());
        }
        return std::make_unique<CoalesceValue>(clonedValues);
    }

    UsedKeysCollection getUsedKeys() const override {
        UsedKeysCollection usedKeys;
        for (const auto &value: values) {
            const auto valueKeys = value->getUsedKeys();
            usedKeys.includeOther(valueKeys);
        }
        return usedKeys;
    }


    using Value::evaluate;
    ValueVariant evaluate(const EvaluationContext &context, std::type_index expectedType) const override {
        for (const auto &value: values) {
            auto result = value->evaluate(context, expectedType);
            if (!std::holds_alternative<std::monostate>(result)) {
                return result;
            }
        }
        return std::monostate();
    };


    bool isEqual(const std::shared_ptr<Value>& other) const override {
        if (auto casted = std::dynamic_pointer_cast<CoalesceValue>(other)) {
            // Compare the value members
            for (const auto &value: values) {
                bool found = false;
                for (auto const &castedValue: casted->values) {
                    if (value && castedValue && value->isEqual(castedValue)) {
                        found = true;
                        break;
                    }
                }
                if (!found) {
                    return false;
                }
            }
            return true; // All members are equal
        }
        return false; // Not the same type or nullptr
    }

    virtual void evaluateZoomRange(ZoomRange& zoomRange) override {
        for(const auto& s : values) {
            s->evaluateZoomRange(zoomRange);
        }
    }
};

enum class MinMaxOperation {
    MIN,
    MAX
};

class MinMaxValue : public Value {
private:
    const std::vector<std::shared_ptr<Value>> values;
    const MinMaxOperation operation;
public:
    MinMaxValue(const std::vector<std::shared_ptr<Value>> &values, const MinMaxOperation operation): values(values), operation(operation) {}

    std::unique_ptr<Value> clone() override {
        std::vector<std::shared_ptr<Value>> clonedValues;
        for (const auto &value: values) {
            clonedValues.push_back(value->clone());
        }
        return std::make_unique<MinMaxValue>(clonedValues, operation);
    }

    UsedKeysCollection getUsedKeys() const override {
        UsedKeysCollection usedKeys;
        for (const auto &value: values) {
            usedKeys.includeOther(value->getUsedKeys());
        }
        return usedKeys;
    }

    using Value::evaluate;
    ValueVariant evaluate(const EvaluationContext &context, std::type_index) const override {
        double result = operation == MinMaxOperation::MIN ? std::numeric_limits<double>::infinity()
                                                            : -std::numeric_limits<double>::infinity();
        for (const auto &value: values) {
            auto const v = value->evaluateOr(context, 0.0);
            result = operation == MinMaxOperation::MIN ? std::fmin(result, v) : std::fmax(result, v);
        }
        return result;
    };

    bool isEqual(const std::shared_ptr<Value>& other) const override {
        if (auto casted = std::dynamic_pointer_cast<MinMaxValue>(other)) {
            if (operation != casted->operation) {
                return false;
            }
            for (const auto &value: values) {
                bool found = false;
                for (auto const &castedValue: casted->values) {
                    if (value && castedValue && value->isEqual(castedValue)) {
                        found = true;
                        break;
                    }
                }
                if (!found) {
                    return false;
                }
            }
            return true;
        }
        return false;
    }

    virtual void evaluateZoomRange(ZoomRange& zoomRange) override {
        for(const auto& s : values) {
            s->evaluateZoomRange(zoomRange);
        }
    }
};

class CaseTransformValue : public Value {
private:
    const std::shared_ptr<Value> value;
    const bool upper;
public:
    CaseTransformValue(const std::shared_ptr<Value> value, const bool upper): value(value), upper(upper) {}

    std::unique_ptr<Value> clone() override {
        return std::make_unique<CaseTransformValue>(value->clone(), upper);
    }

    UsedKeysCollection getUsedKeys() const override {
        return value->getUsedKeys();
    }

    using Value::evaluate;
    ValueVariant evaluate(const EvaluationContext &context, std::type_index) const override {
        auto str = value->evaluateOr(context, std::string(""));
        std::transform(str.begin(), str.end(), str.begin(), [this](unsigned char c) {
            return upper ? std::toupper(c) : std::tolower(c);
        });
        return str;
    };

    bool isEqual(const std::shared_ptr<Value>& other) const override {
        if (auto casted = std::dynamic_pointer_cast<CaseTransformValue>(other)) {
            if (upper != casted->upper) { return false; }
            return value && casted->value && value->isEqual(casted->value);
        }
        return false;
    }

    virtual void evaluateZoomRange(ZoomRange& zoomRange) override {
        value->evaluateZoomRange(zoomRange);
    }
};

class SplitValue : public Value {
private:
    const std::shared_ptr<Value> value;
    const std::shared_ptr<Value> separator;
public:
    SplitValue(const std::shared_ptr<Value> value, const std::shared_ptr<Value> separator): value(value), separator(separator) {}

    std::unique_ptr<Value> clone() override {
        return std::make_unique<SplitValue>(value->clone(), separator->clone());
    }

    UsedKeysCollection getUsedKeys() const override {
        UsedKeysCollection usedKeys;
        usedKeys.includeOther(value->getUsedKeys());
        usedKeys.includeOther(separator->getUsedKeys());
        return usedKeys;
    }

    using Value::evaluate;
    ValueVariant evaluate(const EvaluationContext &context, std::type_index) const override {
        auto const str = value->evaluateOr(context, std::string(""));
        auto const sep = separator->evaluateOr(context, std::string(""));

        std::vector<std::string> result;
        if (sep.empty()) {
            for (char c : str) {
                result.push_back(std::string(1, c));
            }
            return result;
        }

        size_t pos = 0;
        while (true) {
            auto next = str.find(sep, pos);
            if (next == std::string::npos) {
                result.push_back(str.substr(pos));
                break;
            }
            result.push_back(str.substr(pos, next - pos));
            pos = next + sep.size();
        }
        return result;
    };

    bool isEqual(const std::shared_ptr<Value>& other) const override {
        if (auto casted = std::dynamic_pointer_cast<SplitValue>(other)) {
            return value && casted->value && value->isEqual(casted->value) &&
                   separator && casted->separator && separator->isEqual(casted->separator);
        }
        return false;
    }

    virtual void evaluateZoomRange(ZoomRange& zoomRange) override {
        value->evaluateZoomRange(zoomRange);
        separator->evaluateZoomRange(zoomRange);
    }
};

class JoinValue : public Value {
private:
    const std::shared_ptr<Value> value;
    const std::shared_ptr<Value> separator;
public:
    JoinValue(const std::shared_ptr<Value> value, const std::shared_ptr<Value> separator): value(value), separator(separator) {}

    std::unique_ptr<Value> clone() override {
        return std::make_unique<JoinValue>(value->clone(), separator->clone());
    }

    UsedKeysCollection getUsedKeys() const override {
        UsedKeysCollection usedKeys;
        usedKeys.includeOther(value->getUsedKeys());
        usedKeys.includeOther(separator->getUsedKeys());
        return usedKeys;
    }

    using Value::evaluate;
    ValueVariant evaluate(const EvaluationContext &context, std::type_index) const override {
        auto const items = value->evaluateOr(context, std::vector<std::string>{});
        auto const sep = separator->evaluateOr(context, std::string(""));

        std::string result;
        for (size_t i = 0; i < items.size(); i++) {
            if (i != 0) { result += sep; }
            result += items[i];
        }
        return result;
    };

    bool isEqual(const std::shared_ptr<Value>& other) const override {
        if (auto casted = std::dynamic_pointer_cast<JoinValue>(other)) {
            return value && casted->value && value->isEqual(casted->value) &&
                   separator && casted->separator && separator->isEqual(casted->separator);
        }
        return false;
    }

    virtual void evaluateZoomRange(ZoomRange& zoomRange) override {
        value->evaluateZoomRange(zoomRange);
        separator->evaluateZoomRange(zoomRange);
    }
};

class SliceValue : public Value {
private:
    const std::shared_ptr<Value> value;
    const std::shared_ptr<Value> from;
    const std::shared_ptr<Value> to;

    static int64_t normalizeIndex(int64_t idx, int64_t length) {
        if (idx < 0) { idx += length; }
        return std::clamp<int64_t>(idx, 0, length);
    }
public:
    SliceValue(const std::shared_ptr<Value> value, const std::shared_ptr<Value> from, const std::shared_ptr<Value> to): value(value), from(from), to(to) {}

    std::unique_ptr<Value> clone() override {
        return std::make_unique<SliceValue>(value->clone(), from->clone(), to ? to->clone() : nullptr);
    }

    UsedKeysCollection getUsedKeys() const override {
        UsedKeysCollection usedKeys;
        usedKeys.includeOther(value->getUsedKeys());
        usedKeys.includeOther(from->getUsedKeys());
        if (to) { usedKeys.includeOther(to->getUsedKeys()); }
        return usedKeys;
    }

    using Value::evaluate;
    ValueVariant evaluate(const EvaluationContext &context, std::type_index) const override {
        auto const evaluated = value->evaluate(context);
        auto const fromIdx = (int64_t) from->evaluateOr(context, 0.0);

        return std::visit(overloaded {
            [&](const std::string &val) -> ValueVariant {
                int64_t length = (int64_t) val.size();
                int64_t f = normalizeIndex(fromIdx, length);
                int64_t t = to ? normalizeIndex((int64_t) to->evaluateOr(context, 0.0), length) : length;
                if (f >= t) { return std::string(""); }
                return val.substr(f, t - f);
            },
            [&](const std::vector<float> &val) -> ValueVariant {
                int64_t length = (int64_t) val.size();
                int64_t f = normalizeIndex(fromIdx, length);
                int64_t t = to ? normalizeIndex((int64_t) to->evaluateOr(context, 0.0), length) : length;
                if (f >= t) { return std::vector<float>{}; }
                return std::vector<float>(val.begin() + f, val.begin() + t);
            },
            [&](const std::vector<std::string> &val) -> ValueVariant {
                int64_t length = (int64_t) val.size();
                int64_t f = normalizeIndex(fromIdx, length);
                int64_t t = to ? normalizeIndex((int64_t) to->evaluateOr(context, 0.0), length) : length;
                if (f >= t) { return std::vector<std::string>{}; }
                return std::vector<std::string>(val.begin() + f, val.begin() + t);
            },
            [](const auto &val) -> ValueVariant {
                return std::monostate();
            }
        }, evaluated);
    };

    bool isEqual(const std::shared_ptr<Value>& other) const override {
        if (auto casted = std::dynamic_pointer_cast<SliceValue>(other)) {
            if (!(value && casted->value && value->isEqual(casted->value))) { return false; }
            if (!(from && casted->from && from->isEqual(casted->from))) { return false; }
            if (to && casted->to) { return to->isEqual(casted->to); }
            return to == nullptr && casted->to == nullptr;
        }
        return false;
    }

    virtual void evaluateZoomRange(ZoomRange& zoomRange) override {
        value->evaluateZoomRange(zoomRange);
        from->evaluateZoomRange(zoomRange);
        if (to) { to->evaluateZoomRange(zoomRange); }
    }
};

class AtValue : public Value {
private:
    const std::shared_ptr<Value> index;
    const std::shared_ptr<Value> array;
public:
    AtValue(const std::shared_ptr<Value> index, const std::shared_ptr<Value> array): index(index), array(array) {}

    std::unique_ptr<Value> clone() override {
        return std::make_unique<AtValue>(index->clone(), array->clone());
    }

    UsedKeysCollection getUsedKeys() const override {
        UsedKeysCollection usedKeys;
        usedKeys.includeOther(index->getUsedKeys());
        usedKeys.includeOther(array->getUsedKeys());
        return usedKeys;
    }

    using Value::evaluate;
    ValueVariant evaluate(const EvaluationContext &context, std::type_index) const override {
        auto const idxValue = index->evaluate(context);
        double idxDouble;
        if (std::holds_alternative<int64_t>(idxValue)) {
            idxDouble = (double) std::get<int64_t>(idxValue);
        } else if (std::holds_alternative<double>(idxValue)) {
            idxDouble = std::get<double>(idxValue);
        } else {
            return std::monostate();
        }
        // non-integer index -> invalid, matches upstream's "must be an integer" rejection
        if (idxDouble != std::floor(idxDouble)) {
            return std::monostate();
        }
        int64_t idx = (int64_t) idxDouble;

        return std::visit(overloaded {
            [&](const std::vector<float> &val) -> ValueVariant {
                if (idx < 0 || idx >= (int64_t) val.size()) { return std::monostate(); }
                return (double) val[idx];
            },
            [&](const std::vector<std::string> &val) -> ValueVariant {
                if (idx < 0 || idx >= (int64_t) val.size()) { return std::monostate(); }
                return val[idx];
            },
            [](const auto &val) -> ValueVariant {
                return std::monostate();
            }
        }, array->evaluate(context));
    };

    bool isEqual(const std::shared_ptr<Value>& other) const override {
        if (auto casted = std::dynamic_pointer_cast<AtValue>(other)) {
            return index && casted->index && index->isEqual(casted->index) &&
                   array && casted->array && array->isEqual(casted->array);
        }
        return false;
    }

    virtual void evaluateZoomRange(ZoomRange& zoomRange) override {
        index->evaluateZoomRange(zoomRange);
        array->evaluateZoomRange(zoomRange);
    }
};

class IndexOfValue : public Value {
private:
    const std::shared_ptr<Value> needle;
    const std::shared_ptr<Value> haystack;
    const std::shared_ptr<Value> fromIndex;
public:
    IndexOfValue(const std::shared_ptr<Value> needle, const std::shared_ptr<Value> haystack, const std::shared_ptr<Value> fromIndex)
        : needle(needle), haystack(haystack), fromIndex(fromIndex) {}

    std::unique_ptr<Value> clone() override {
        return std::make_unique<IndexOfValue>(needle->clone(), haystack->clone(), fromIndex ? fromIndex->clone() : nullptr);
    }

    UsedKeysCollection getUsedKeys() const override {
        UsedKeysCollection usedKeys;
        usedKeys.includeOther(needle->getUsedKeys());
        usedKeys.includeOther(haystack->getUsedKeys());
        if (fromIndex) { usedKeys.includeOther(fromIndex->getUsedKeys()); }
        return usedKeys;
    }

    using Value::evaluate;
    ValueVariant evaluate(const EvaluationContext &context, std::type_index) const override {
        auto const needleValue = needle->evaluate(context);
        int64_t from = fromIndex ? std::max<int64_t>(0, (int64_t) fromIndex->evaluateOr(context, 0.0)) : 0;

        return std::visit(overloaded {
            [&](const std::string &val) -> ValueVariant {
                bool ok = false;
                auto needleStr = stringifyForSearch(needleValue, ok);
                if (!ok || from > (int64_t) val.size()) { return (int64_t) -1; }
                auto pos = val.find(needleStr, from);
                return pos == std::string::npos ? (int64_t) -1 : (int64_t) pos;
            },
            [&](const std::vector<float> &val) -> ValueVariant {
                double needleNum;
                if (std::holds_alternative<int64_t>(needleValue)) {
                    needleNum = (double) std::get<int64_t>(needleValue);
                } else if (std::holds_alternative<double>(needleValue)) {
                    needleNum = std::get<double>(needleValue);
                } else {
                    return (int64_t) -1;
                }
                for (int64_t i = from; i < (int64_t) val.size(); i++) {
                    if (val[i] == needleNum) { return i; }
                }
                return (int64_t) -1;
            },
            [&](const std::vector<std::string> &val) -> ValueVariant {
                if (!std::holds_alternative<std::string>(needleValue)) { return (int64_t) -1; }
                auto const &needleStr = std::get<std::string>(needleValue);
                for (int64_t i = from; i < (int64_t) val.size(); i++) {
                    if (val[i] == needleStr) { return i; }
                }
                return (int64_t) -1;
            },
            [](const auto &val) -> ValueVariant {
                return (int64_t) -1;
            }
        }, haystack->evaluate(context));
    };

    bool isEqual(const std::shared_ptr<Value>& other) const override {
        if (auto casted = std::dynamic_pointer_cast<IndexOfValue>(other)) {
            return needle && casted->needle && needle->isEqual(casted->needle) &&
                   haystack && casted->haystack && haystack->isEqual(casted->haystack);
        }
        return false;
    }

    virtual void evaluateZoomRange(ZoomRange& zoomRange) override {
        needle->evaluateZoomRange(zoomRange);
        haystack->evaluateZoomRange(zoomRange);
        if (fromIndex) { fromIndex->evaluateZoomRange(zoomRange); }
    }
};

// Runtime type-assertion helper shared by number/string/array: returns the first candidate
// whose evaluated ValueVariant matches `matches`, else std::monostate() (upstream errors instead —
// maps-core's convention is to degrade silently rather than surface typed error messages).
class TypeAssertValue : public Value {
private:
    const std::vector<std::shared_ptr<Value>> candidates;
    const std::function<bool(const ValueVariant&)> matches;
    const std::string debugName;
public:
    TypeAssertValue(const std::vector<std::shared_ptr<Value>> &candidates, std::function<bool(const ValueVariant&)> matches, std::string debugName)
        : candidates(candidates), matches(std::move(matches)), debugName(std::move(debugName)) {}

    std::unique_ptr<Value> clone() override {
        std::vector<std::shared_ptr<Value>> cloned;
        for (const auto &c: candidates) { cloned.push_back(c->clone()); }
        return std::make_unique<TypeAssertValue>(cloned, matches, debugName);
    }

    UsedKeysCollection getUsedKeys() const override {
        UsedKeysCollection usedKeys;
        for (const auto &c: candidates) { usedKeys.includeOther(c->getUsedKeys()); }
        return usedKeys;
    }

    using Value::evaluate;
    ValueVariant evaluate(const EvaluationContext &context, std::type_index) const override {
        for (const auto &c: candidates) {
            auto v = c->evaluate(context);
            if (matches(v)) { return v; }
        }
        return std::monostate();
    };

    bool isEqual(const std::shared_ptr<Value>& other) const override {
        if (auto casted = std::dynamic_pointer_cast<TypeAssertValue>(other)) {
            if (debugName != casted->debugName || candidates.size() != casted->candidates.size()) { return false; }
            for (size_t i = 0; i < candidates.size(); i++) {
                if (!candidates[i]->isEqual(casted->candidates[i])) { return false; }
            }
            return true;
        }
        return false;
    }

    virtual void evaluateZoomRange(ZoomRange& zoomRange) override {
        for (const auto &c: candidates) { c->evaluateZoomRange(zoomRange); }
    }
};

class RgbaValue : public Value {
private:
    const std::shared_ptr<Value> r, g, b, a;
public:
    RgbaValue(const std::shared_ptr<Value> r, const std::shared_ptr<Value> g, const std::shared_ptr<Value> b, const std::shared_ptr<Value> a)
        : r(r), g(g), b(b), a(a) {}

    std::unique_ptr<Value> clone() override {
        return std::make_unique<RgbaValue>(r->clone(), g->clone(), b->clone(), a ? a->clone() : nullptr);
    }

    UsedKeysCollection getUsedKeys() const override {
        UsedKeysCollection usedKeys;
        usedKeys.includeOther(r->getUsedKeys());
        usedKeys.includeOther(g->getUsedKeys());
        usedKeys.includeOther(b->getUsedKeys());
        if (a) { usedKeys.includeOther(a->getUsedKeys()); }
        return usedKeys;
    }

    using Value::evaluate;
    ValueVariant evaluate(const EvaluationContext &context, std::type_index) const override {
        // maps-core convention: clamp instead of erroring on out-of-range channels (unlike upstream)
        double rv = std::clamp(r->evaluateOr(context, 0.0), 0.0, 255.0);
        double gv = std::clamp(g->evaluateOr(context, 0.0), 0.0, 255.0);
        double bv = std::clamp(b->evaluateOr(context, 0.0), 0.0, 255.0);
        double av = a ? std::clamp(a->evaluateOr(context, 1.0), 0.0, 1.0) : 1.0;
        return ColorUtil::c((int) rv, (int) gv, (int) bv, (float) av);
    };

    bool isEqual(const std::shared_ptr<Value>& other) const override {
        if (auto casted = std::dynamic_pointer_cast<RgbaValue>(other)) {
            return r->isEqual(casted->r) && g->isEqual(casted->g) && b->isEqual(casted->b) &&
                   ((a == nullptr && casted->a == nullptr) || (a && casted->a && a->isEqual(casted->a)));
        }
        return false;
    }

    virtual void evaluateZoomRange(ZoomRange& zoomRange) override {
        r->evaluateZoomRange(zoomRange);
        g->evaluateZoomRange(zoomRange);
        b->evaluateZoomRange(zoomRange);
        if (a) { a->evaluateZoomRange(zoomRange); }
    }
};

class ToRgbaValue : public Value {
private:
    const std::shared_ptr<Value> value;
public:
    ToRgbaValue(const std::shared_ptr<Value> value): value(value) {}

    std::unique_ptr<Value> clone() override {
        return std::make_unique<ToRgbaValue>(value->clone());
    }

    UsedKeysCollection getUsedKeys() const override {
        return value->getUsedKeys();
    }

    using Value::evaluate;
    ValueVariant evaluate(const EvaluationContext &context, std::type_index) const override {
        const auto color = tryConvertToColor(value->evaluate(context, typeid(Color))).value_or(Color(0, 0, 0, 0));
        return std::vector<float>{ color.r * 255.0f, color.g * 255.0f, color.b * 255.0f, color.a };
    };

    bool isEqual(const std::shared_ptr<Value>& other) const override {
        if (auto casted = std::dynamic_pointer_cast<ToRgbaValue>(other)) {
            return value->isEqual(casted->value);
        }
        return false;
    }

    virtual void evaluateZoomRange(ZoomRange& zoomRange) override {
        value->evaluateZoomRange(zoomRange);
    }
};

class ToColorValue : public Value {
private:
    const std::vector<std::shared_ptr<Value>> candidates;
public:
    ToColorValue(const std::vector<std::shared_ptr<Value>> &candidates): candidates(candidates) {}

    std::unique_ptr<Value> clone() override {
        std::vector<std::shared_ptr<Value>> cloned;
        for (const auto &c: candidates) { cloned.push_back(c->clone()); }
        return std::make_unique<ToColorValue>(cloned);
    }

    UsedKeysCollection getUsedKeys() const override {
        UsedKeysCollection usedKeys;
        for (const auto &c: candidates) { usedKeys.includeOther(c->getUsedKeys()); }
        return usedKeys;
    }

    using Value::evaluate;
    ValueVariant evaluate(const EvaluationContext &context, std::type_index) const override {
        for (const auto &c: candidates) {
            if (auto color = tryConvertToColor(c->evaluate(context, typeid(Color)))) {
                return *color;
            }
        }
        return std::monostate();
    };

    bool isEqual(const std::shared_ptr<Value>& other) const override {
        if (auto casted = std::dynamic_pointer_cast<ToColorValue>(other)) {
            if (candidates.size() != casted->candidates.size()) { return false; }
            for (size_t i = 0; i < candidates.size(); i++) {
                if (!candidates[i]->isEqual(casted->candidates[i])) { return false; }
            }
            return true;
        }
        return false;
    }

    virtual void evaluateZoomRange(ZoomRange& zoomRange) override {
        for (const auto &c: candidates) { c->evaluateZoomRange(zoomRange); }
    }
};

class TypeOfValue : public Value {
private:
    const std::shared_ptr<Value> value;
public:
    TypeOfValue(const std::shared_ptr<Value> value): value(value) {}

    std::unique_ptr<Value> clone() override {
        return std::make_unique<TypeOfValue>(value->clone());
    }

    UsedKeysCollection getUsedKeys() const override {
        return value->getUsedKeys();
    }

    using Value::evaluate;
    ValueVariant evaluate(const EvaluationContext &context, std::type_index) const override {
        return std::visit(overloaded {
            [](const std::string &val) { return std::string("string"); },
            [](double val) { return std::string("number"); },
            [](int64_t val) { return std::string("number"); },
            [](bool val) { return std::string("boolean"); },
            [](const Color &val) { return std::string("color"); },
            [](const std::vector<float> &val) { return std::string("array<number, " + std::to_string(val.size()) + ">"); },
            [](const std::vector<std::string> &val) { return std::string("array<string, " + std::to_string(val.size()) + ">"); },
            [](const std::vector<FormattedStringEntry> &val) { return std::string("formatted"); },
            [](const std::monostate &val) { return std::string("null"); }
        }, value->evaluate(context));
    };

    bool isEqual(const std::shared_ptr<Value>& other) const override {
        if (auto casted = std::dynamic_pointer_cast<TypeOfValue>(other)) {
            return value->isEqual(casted->value);
        }
        return false;
    }

    virtual void evaluateZoomRange(ZoomRange& zoomRange) override {
        value->evaluateZoomRange(zoomRange);
    }
};

class ArrayValue : public Value {
private:
    const std::vector<std::shared_ptr<Value>> values;
public:
    ArrayValue(const std::vector<std::shared_ptr<Value>> &values): values(values){}

    std::unique_ptr<Value> clone() override {
        std::vector<std::shared_ptr<Value>> clonedValues;
        for (const auto &value: values) {
            clonedValues.push_back(value->clone());
        }
        return std::make_unique<ArrayValue>(clonedValues);
    }

    UsedKeysCollection getUsedKeys() const override {
        UsedKeysCollection usedKeys;
        for (const auto &value: values) {
            const auto valueKeys = value->getUsedKeys();
            usedKeys.includeOther(valueKeys);
        }
        return usedKeys;
    }

    using Value::evaluate;
    ValueVariant evaluate(const EvaluationContext &context, std::type_index) const override {
        std::vector<std::string> stringValues;
        std::vector<float> floatValues;

        for (const auto &value: values) {
            auto v = value->evaluate(context);

            if(std::holds_alternative<int64_t>(v)) {
                floatValues.push_back(std::get<int64_t>(v));
            } else if(std::holds_alternative<double>(v)) {
                floatValues.push_back(std::get<double>(v));
            } else if(std::holds_alternative<std::string>(v)) {
                stringValues.push_back(std::get<std::string>(v));
            }
        }

        if(floatValues.size() == values.size()) {
            return floatValues;
        }

        if(stringValues.size() == values.size()) {
            return stringValues;
        }

        return std::monostate();
    };

    bool isEqual(const std::shared_ptr<Value>& other) const override {
        if (auto casted = std::dynamic_pointer_cast<ArrayValue>(other)) {
            // Compare the value members
            for (const auto &value: values) {
                bool found = false;
                for (auto const &castedValue: casted->values) {
                    if (value && castedValue && value->isEqual(castedValue)) {
                        found = true;
                        break;
                    }
                }
                if (!found) {
                    return false;
                }
            }
            return true; // All members are equal
        }
        return false; // Not the same type or nullptr
    }

    virtual void evaluateZoomRange(ZoomRange& zoomRange) override {
        for(const auto& s : values) {
            s->evaluateZoomRange(zoomRange);
        }
    }
};
