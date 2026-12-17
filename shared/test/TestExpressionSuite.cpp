/*
 * Copyright (c) 2025 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

// Runs maps-core's expression parser/evaluator against the expression-test fixtures in
// data/expression-tests/ (see data/expression-tests/LICENSE for provenance/attribution).

#include "Value.h"
#include "Tiled2dMapVectorStyleParser.h"
#include "ValueKeys.h"
#include "FeatureInfoValueFactory.h"
#include "json.h"
#include "helper/TestData.h"
#include "helper/ExpressionTestIgnores.h"

#include <catch2/benchmark/catch_benchmark.hpp>
#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <fstream>
#include <cmath>
#include <cstdint>

namespace {

ValueVariant jsonPropertyToValueVariant(const nlohmann::json &json) {
    if (json.is_null()) {
        return std::monostate();
    }
    if (json.is_boolean()) {
        return json.get<bool>();
    }
    if (json.is_number_integer()) {
        return json.get<int64_t>();
    }
    if (json.is_number_float()) {
        return json.get<double>();
    }
    if (json.is_string()) {
        return json.get<std::string>();
    }
    if (json.is_array()) {
        bool allNumbers = true;
        bool allStrings = true;
        for (auto const &el: json) {
            if (!el.is_number()) { allNumbers = false; }
            if (!el.is_string()) { allStrings = false; }
        }
        if (json.empty() || allNumbers) {
            std::vector<float> values;
            for (auto const &el: json) { values.push_back(el.get<float>()); }
            return values;
        }
        if (allStrings) {
            std::vector<std::string> values;
            for (auto const &el: json) { values.push_back(el.get<std::string>()); }
            return values;
        }
        // Genuinely mixed-type array -- ValueVariant has no representation for this.
        return std::monostate();
    }
    // Objects have no ValueVariant representation.
    return std::monostate();
}

std::unordered_map<std::string, VectorLayerFeatureInfoValue> readGlobalState(const nlohmann::json &globals) {
    std::unordered_map<std::string, VectorLayerFeatureInfoValue> state;
    REQUIRE(globals.is_object());
    for (const auto &[key, value] : globals.items()) {
        if (value.is_string()) {
            state.emplace(key, FeatureInfoValueFactory::createString(value.get<std::string>()));
        } else if (value.is_boolean()) {
            state.emplace(key, FeatureInfoValueFactory::createBool(value.get<bool>()));
        } else if (value.is_number_integer()) {
            state.emplace(key, FeatureInfoValueFactory::createInt(value.get<int64_t>()));
        } else if (value.is_number_float()) {
            state.emplace(key, FeatureInfoValueFactory::createDouble(value.get<double>()));
        } else if (value.is_array() && (value.empty() || value.front().is_string())) {
            state.emplace(key, FeatureInfoValueFactory::createListString(value.get<std::vector<std::string>>()));
        } else if (value.is_array()) {
            state.emplace(key, FeatureInfoValueFactory::createListFloat(value.get<std::vector<float>>()));
        } else if (!value.is_null()) {
            FAIL("Unsupported global state for " << key << ": " << value.dump());
        }
    }
    return state;
}

nlohmann::json valueVariantToJson(const ValueVariant &value) {
    return std::visit(overloaded{
        [](const std::string &val) { return nlohmann::json(val); },
        [](double val) { return nlohmann::json(val); },
        [](int64_t val) { return nlohmann::json(val); },
        [](bool val) { return nlohmann::json(val); },
        [](const Color &val) { return nlohmann::json::array({val.r, val.g, val.b, val.a}); },
        [](const std::vector<float> &val) { return nlohmann::json(val); },
        [](const std::vector<std::string> &val) { return nlohmann::json(val); },
        [](const std::vector<FormattedStringEntry> &val) {
            std::string text;
            for (auto const &entry: val) { text += entry.text; }
            return nlohmann::json(text);
        },
        [](const std::monostate &) { return nlohmann::json(nullptr); }
    }, value);
}

const std::string *findIgnoreReason(const std::string &id) {
    if (auto it = expressionTestIgnores.find(id); it != expressionTestIgnores.end()) {
        return &it->second;
    }
    auto const category = id.substr(0, id.find('/'));
    if (auto it = expressionTestIgnores.find(category); it != expressionTestIgnores.end()) {
        return &it->second;
    }
    return nullptr;
}

bool jsonApproxEqual(const nlohmann::json &actual, const nlohmann::json &expected) {
    if (actual.is_number() && expected.is_number()) {
        // Fixture "outputs" are rounded to ~6 significant figures (unlike the full-precision
        // "serialized" field), so large magnitudes need a relative tolerance, not just absolute.
        double const a = actual.get<double>();
        double const b = expected.get<double>();
        double const tol = std::max(1e-6, 1e-4 * std::max(std::fabs(a), std::fabs(b)));
        return std::fabs(a - b) <= tol;
    }
    if (actual.is_array() && expected.is_array()) {
        if (actual.size() != expected.size()) { return false; }
        for (size_t i = 0; i < actual.size(); i++) {
            if (!jsonApproxEqual(actual[i], expected[i])) { return false; }
        }
        return true;
    }
    return actual == expected;
}

vtzero::GeomType geomTypeFromString(const std::string &type) {
    if (type == "Point" || type == "MultiPoint") { return vtzero::GeomType::POINT; }
    if (type == "LineString" || type == "MultiLineString") { return vtzero::GeomType::LINESTRING; }
    if (type == "Polygon" || type == "MultiPolygon") { return vtzero::GeomType::POLYGON; }
    return vtzero::GeomType::UNKNOWN;
}

std::shared_ptr<FeatureContext> buildFeatureContext(StringInterner &stringTable, const nlohmann::json &featureJson) {
    vtzero::GeomType geomType = vtzero::GeomType::UNKNOWN;
    if (featureJson.contains("geometry") && featureJson["geometry"].contains("type")) {
        geomType = geomTypeFromString(featureJson["geometry"]["type"].get<std::string>());
    }

    FeatureContext::mapType properties;
    if (featureJson.contains("properties")) {
        for (auto const &[key, value]: featureJson["properties"].items()) {
            properties.push_back({stringTable.add(key), jsonPropertyToValueVariant(value)});
        }
    }

    if (featureJson.contains("id")) {
        auto const &idJson = featureJson["id"];
        if (idJson.is_string()) {
            return std::make_shared<FeatureContext>(geomType, properties, idJson.get<std::string>());
        }
        if (idJson.is_number()) {
            return std::make_shared<FeatureContext>(geomType, properties, idJson.get<uint64_t>());
        }
    }
    // No "id" in the fixture -- leave hasCustomId false (["id"] should evaluate to null), unlike
    // the FeatureContext(geomType, properties, uint64_t) constructor which always sets it true.
    auto featureContext = std::make_shared<FeatureContext>();
    featureContext->geomType = geomType;
    featureContext->propertiesMap = properties;
    featureContext->identifier = 0;
    return featureContext;
}

} // namespace

TEST_CASE("Style groups distinguish features that a later language cascade can select", "[language-cascade]") {
    auto strings = ValueKeys::newStringInterner();
    Tiled2dMapVectorStyleParser parser(strings);
    auto expression = parser.parseValue(nlohmann::json::parse(R"(["get-first", ["concat", "name_", ["global-state", "languages"]]])"));
    REQUIRE(expression);
    const auto cloned = expression->clone();
    REQUIRE(cloned);
    const auto keys = cloned->getUsedKeys();
    const auto feature = [&](std::string french, int64_t rank) {
        return FeatureContext(vtzero::GeomType::POINT, {
            {strings.add("name_de"), std::string("Bahnhof")}, {strings.add("name_fr"), std::move(french)},
            {strings.add("rank"), rank}}, 0);
    };
    const auto first = feature("Gare de l'Est", 1);
    const auto second = feature("Gare du Nord", 1);
    const auto otherRank = feature("Gare de l'Est", 2);
    Tiled2dMapVectorStateManager state(strings);
    const auto hash = [&](const FeatureContext &place) {
        return keys.getHash(EvaluationContext(1.0, &place, &state));
    };
    for (const auto &languages : {std::vector<std::string>{"de", "fr"}, std::vector<std::string>{"fr", "de"}}) {
        state.setGlobalState({{"languages", FeatureInfoValueFactory::createListString(languages)}});
        CHECK(hash(first) != hash(second));
        CHECK(hash(first) == hash(otherRank));
    }
}

TEST_CASE("Style groups distinguish properties selected by dynamic keys", "[get-first]") {
    auto strings = ValueKeys::newStringInterner();
    Tiled2dMapVectorStyleParser parser(strings);
    auto expression = parser.parseValue(nlohmann::json::parse(R"(["get-first", ["get", "keys"]])"));
    REQUIRE(expression);
    const auto keys = expression->getUsedKeys();
    const auto feature = [&](std::string title) {
        return FeatureContext(vtzero::GeomType::POINT, {
            {strings.add("keys"), std::vector<std::string>{"title"}},
            {strings.add("title"), std::move(title)}}, 0);
    };
    Tiled2dMapVectorStateManager state(strings);
    const auto first = feature("Station");
    const auto second = feature("Museum");
    CHECK(keys.getHash(EvaluationContext(1.0, &first, &state)) !=
          keys.getHash(EvaluationContext(1.0, &second, &state)));

    auto prefixed = parser.parseValue(nlohmann::json::parse(R"(["get-first", ["concat", "name_", ["get", "langs"]]])"));
    REQUIRE(prefixed);
    const auto prefixedKeys = prefixed->getUsedKeys();
    CHECK_FALSE(prefixedKeys.containsUsedKey(ValueKeys::TYPE_KEY));
    const auto place = [&](std::string french, int64_t rank) {
        return FeatureContext(vtzero::GeomType::POINT, {
            {strings.add("langs"), std::vector<std::string>{"fr"}},
            {strings.add("name_fr"), std::move(french)},
            {strings.add("rank"), rank}}, 0);
    };
    const auto a = place("Genève", 1);
    const auto b = place("Lausanne", 1);
    const auto sameNameOtherRank = place("Genève", 2);
    CHECK(prefixedKeys.getHash(EvaluationContext(1.0, &a, &state)) !=
          prefixedKeys.getHash(EvaluationContext(1.0, &b, &state)));
    CHECK(prefixedKeys.getHash(EvaluationContext(1.0, &a, &state)) ==
          prefixedKeys.getHash(EvaluationContext(1.0, &sameNameOtherRank, &state)));
}

TEST_CASE("Computed key lookup retains the style's string table", "[get-first]") {
    std::unique_ptr<Value> field;
    FeatureContext feature;
    {
        auto table = std::make_shared<StringInterner>(ValueKeys::newStringInterner());
        Tiled2dMapVectorStyleParser parser(table);
        auto expression = parser.parseValue(nlohmann::json::parse(R"(["get-first", ["get", "keys"]])"));
        REQUIRE(expression);
        field = expression->clone();
        feature.propertiesMap = {{table->add("keys"), std::vector<std::string>{"title"}},
                                 {table->add("title"), std::string("Station")}};
    }
    REQUIRE(field->evaluate<std::string>(EvaluationContext(1.0, &feature, nullptr)) == "Station");
}

TEST_CASE("Language cascade lookup cost for 1024 labels", "[!benchmark][language-cascade-benchmark]") {
    auto strings = ValueKeys::newStringInterner();
    Tiled2dMapVectorStyleParser parser(strings);
    const auto fixed = parser.parseValue(nlohmann::json::parse(
        R"(["coalesce", ["get", "name_de"], ["get", "name_fr"], ["get", "name"]])"));
    const auto dynamic = parser.parseValue(nlohmann::json::parse(
        R"(["coalesce", ["get-first", ["concat", "name_", ["global-state", "languages"]]], ["get", "name"]])"));
    REQUIRE(fixed);
    REQUIRE(dynamic);
    Tiled2dMapVectorStateManager state(strings);
    state.setGlobalState({{"languages", FeatureInfoValueFactory::createListString({"de", "fr"})}});
    std::vector<FeatureContext> features;
    for (int i = 0; i < 1024; ++i) {
        FeatureContext::mapType properties{
            {strings.add("class"), "place"}, {strings.add("rank"), int64_t(i % 5)},
            {strings.add("name"), std::string("Local ") + std::to_string(i)}};
        if (i % 3 != 0) properties.emplace_back(strings.add("name_fr"), std::string("Français ") + std::to_string(i));
        if (i % 3 == 2) properties.emplace_back(strings.add("name_de"), std::string("Deutsch ") + std::to_string(i));
        features.emplace_back(vtzero::GeomType::POINT, std::move(properties), uint64_t(i));
    }

    const auto labels = [&](const Value &field) {
        size_t length = 0;
        for (const auto &feature : features) {
            const EvaluationContext context(1.0, &feature, &state);
            length += std::get<std::string>(field.evaluate(context)).size();
        }
        return length;
    };
    REQUIRE(labels(*fixed) == labels(*dynamic));
    BENCHMARK("Fixed coalesce") { return labels(*fixed); };
    BENCHMARK("Global-state cascade") { return labels(*dynamic); };
    const auto fixedKeys = fixed->getUsedKeys();
    const auto dynamicKeys = dynamic->getUsedKeys();
    const auto groupHashes = [&](const UsedKeysCollection &keys) {
        size_t combined = 0;
        for (const auto &feature : features) {
            std::hash_combine(combined, keys.getHash(EvaluationContext(1.0, &feature, &state)));
        }
        return combined;
    };
    BENCHMARK("Fixed coalesce group hashes") { return groupHashes(fixedKeys); };
    BENCHMARK("Global-state cascade group hashes") { return groupHashes(dynamicKeys); };
}

TEST_CASE("Expression suite") {
    static const auto rootPath = std::filesystem::path(TestData::resolve("expression-tests"));
    REQUIRE(std::filesystem::exists(rootPath));

    // Catch2 re-enters this test for each section. Discover the fixture names once.
    static const auto fixtures = [] {
        std::vector<std::string> names;
        for (auto const &entry: std::filesystem::recursive_directory_iterator(rootPath)) {
            if (entry.path().filename() == "test.json") {
                names.push_back(entry.path().parent_path().lexically_relative(rootPath).generic_string());
            }
        }
        return names;
    }();
    REQUIRE(!fixtures.empty());

    for (auto const &relative: fixtures) {
        DYNAMIC_SECTION(relative) {
            if (auto const *reason = findIgnoreReason(relative)) {
                SUCCEED("ignored: " << *reason);
                continue;
            }

            std::ifstream file(rootPath / relative / "test.json");
            REQUIRE(file.is_open());
            nlohmann::json doc;
            file >> doc;

            if (!doc.contains("expression") || !doc.contains("expected") || !doc["expected"].contains("compiled")) {
                continue;
            }
            if (doc["expected"]["compiled"].value("result", "") != "success") {
                // Pure compile-time type-check fixture -- no runtime meaning, maps-core has no
                // type checker to test.
                continue;
            }

            StringInterner stringTable = ValueKeys::newStringInterner();
            Tiled2dMapVectorStyleParser parser(stringTable);
            auto const value = parser.parseValue(doc["expression"]);
            if (!value) {
                FAIL("expression kind not implemented: " << doc["expression"].dump()
                     << " -- add \"" << relative << "\" to expressionTestIgnores if this is a deliberate gap");
            }

            const auto propertySpec = doc.value("propertySpec", nlohmann::json::object());
            const bool expectsColor = propertySpec.is_object() && propertySpec.value("type", "") == "color";
            auto const inputs = doc.value("inputs", nlohmann::json::array());
            auto const expectedOutputs = doc["expected"].value("outputs", nlohmann::json::array());

            const auto state = std::make_shared<Tiled2dMapVectorStateManager>(stringTable);
            for (size_t i = 0; i < inputs.size() && i < expectedOutputs.size(); i++) {
                auto const &input = inputs[i];
                auto const &evalCtxJson = input[0];
                auto const &featureJson = input[1];
                auto const &expected = expectedOutputs[i];

                if (expected.is_object() && expected.contains("error")) {
                    // maps-core degrades silently rather than producing a matching error string.
                    continue;
                }

                if (auto const *reason = findIgnoreReason(relative + "#" + std::to_string(i))) {
                    SUCCEED("ignored: " << *reason);
                    continue;
                }

                auto const featureContext = buildFeatureContext(stringTable, featureJson);

                if (evalCtxJson.contains("globalState")) {
                    state->setGlobalState(readGlobalState(evalCtxJson.at("globalState")));
                } else {
                    state->setGlobalState({});
                }
                const auto context = evalCtxJson.contains("zoom")
                    ? EvaluationContext(evalCtxJson["zoom"].get<double>(), 1.0, featureContext, state)
                    : EvaluationContext(1.0, featureContext.get(), state.get());
                const auto result = [&]() -> ValueVariant {
                    if (expectsColor) {
                        if (auto color = value->evaluate<Color>(context)) {
                            return *color;
                        }
                        return std::monostate();
                    }
                    return value->evaluate(context);
                }();

                INFO("expression: " << doc["expression"].dump());
                INFO("input #" << i << ": " << input.dump());
                INFO("actual: " << valueVariantToJson(result).dump() << " expected: " << expected.dump());
                CHECK(jsonApproxEqual(valueVariantToJson(result), expected));
            }
        }
    }
}
