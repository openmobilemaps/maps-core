/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#include "Tiled2dMapVectorStyleParser.h"

#include "Logger.h"
#include "Value.h"
#include "ValueKeys.h"

#include <atomic>
#include <cstring>
#include <mutex>

const std::string Tiled2dMapVectorStyleParser::literalExpression = "literal";
const std::string Tiled2dMapVectorStyleParser::getExpression = "get";
const std::string Tiled2dMapVectorStyleParser::hasExpression = "has";
const std::string Tiled2dMapVectorStyleParser::hasNotExpression = "!has";
const std::string Tiled2dMapVectorStyleParser::inExpression = "in";
const std::string Tiled2dMapVectorStyleParser::notInExpression = "!in";
const std::unordered_set<std::string> Tiled2dMapVectorStyleParser::compareExpression = { "==", "!=", "<", "<=", ">", ">="};
const std::unordered_set<std::string> Tiled2dMapVectorStyleParser::mathExpression = { "-", "+", "/", "*", "%", "^"};
const std::string Tiled2dMapVectorStyleParser::allExpression = "all";
const std::string Tiled2dMapVectorStyleParser::anyExpression = "any";
const std::string Tiled2dMapVectorStyleParser::caseExpression = "case";
const std::string Tiled2dMapVectorStyleParser::matchExpression = "match";
const std::string Tiled2dMapVectorStyleParser::toStringExpression = "to-string";
const std::string Tiled2dMapVectorStyleParser::toBooleanExpression = "to-boolean";
const std::string Tiled2dMapVectorStyleParser::toNumberExpression = "to-number";
const std::string Tiled2dMapVectorStyleParser::stopsExpression = "stops";
const std::string Tiled2dMapVectorStyleParser::stepExpression = "step";
const std::string Tiled2dMapVectorStyleParser::interpolateExpression = "interpolate";
const std::string Tiled2dMapVectorStyleParser::formatExpression = "format";
const std::string Tiled2dMapVectorStyleParser::numberFormatExpression = "number-format";
const std::string Tiled2dMapVectorStyleParser::concatExpression = "concat";
const std::string Tiled2dMapVectorStyleParser::lengthExpression = "length";
const std::string Tiled2dMapVectorStyleParser::notExpression = "!";
const std::string Tiled2dMapVectorStyleParser::zoomExpression = "zoom";
const std::string Tiled2dMapVectorStyleParser::booleanExpression = "boolean";
const std::string Tiled2dMapVectorStyleParser::featureStateExpression = "feature-state";
const std::string Tiled2dMapVectorStyleParser::globalStateExpression = "global-state";
const std::string Tiled2dMapVectorStyleParser::coalesceExpression = "coalesce";
const std::unordered_set<std::string> Tiled2dMapVectorStyleParser::unaryMathExpression = {
    "abs", "acos", "asin", "atan", "ceil", "cos", "floor", "ln", "log10", "log2", "round", "sin", "sqrt", "tan"};
const std::string Tiled2dMapVectorStyleParser::minExpression = "min";
const std::string Tiled2dMapVectorStyleParser::maxExpression = "max";
const std::string Tiled2dMapVectorStyleParser::upcaseExpression = "upcase";
const std::string Tiled2dMapVectorStyleParser::downcaseExpression = "downcase";
const std::string Tiled2dMapVectorStyleParser::splitExpression = "split";
const std::string Tiled2dMapVectorStyleParser::joinExpression = "join";
const std::string Tiled2dMapVectorStyleParser::sliceExpression = "slice";
const std::string Tiled2dMapVectorStyleParser::atExpression = "at";
const std::string Tiled2dMapVectorStyleParser::indexOfExpression = "index-of";
const std::string Tiled2dMapVectorStyleParser::arrayExpression = "array";
const std::string Tiled2dMapVectorStyleParser::numberExpression = "number";
const std::string Tiled2dMapVectorStyleParser::stringExpression = "string";
const std::string Tiled2dMapVectorStyleParser::letExpression = "let";
const std::string Tiled2dMapVectorStyleParser::varExpression = "var";
const std::string Tiled2dMapVectorStyleParser::rgbExpression = "rgb";
const std::string Tiled2dMapVectorStyleParser::rgbaExpression = "rgba";
const std::string Tiled2dMapVectorStyleParser::toRgbaExpression = "to-rgba";
const std::string Tiled2dMapVectorStyleParser::toColorExpression = "to-color";
const std::string Tiled2dMapVectorStyleParser::idExpression = "id";
const std::string Tiled2dMapVectorStyleParser::typeofExpression = "typeof";
const std::string Tiled2dMapVectorStyleParser::resolvedLocaleExpression = "resolved-locale";
const std::string Tiled2dMapVectorStyleParser::isSupportedScriptExpression = "is-supported-script";
const std::string Tiled2dMapVectorStyleParser::piExpression = "pi";
const std::string Tiled2dMapVectorStyleParser::eExpression = "e";
const std::string Tiled2dMapVectorStyleParser::ln2Expression = "ln2";

namespace {

class StaticStringValue final : public StaticValue {
public:
    explicit StaticStringValue(const std::string &text) : StaticValue(text) {}

    std::unique_ptr<Value> clone() override {
        return std::make_unique<StaticStringValue>(std::get<std::string>(getStaticValue()));
    }

    using StaticValue::evaluate;
    ValueVariant evaluate(const EvaluationContext &, std::type_index expectedType) const override {
        if (expectedType == typeid(Color)) {
            std::call_once(parseColor, [this] {
                color = ColorUtil::fromString(std::get<std::string>(getStaticValue()));
            });
            if (color) {
                return *color;
            }
        }
        // A failed conversion is still a non-null string when a parent such as coalesce selects its result.
        return getStaticValue();
    }

private:
    mutable std::once_flag parseColor;
    mutable std::optional<Color> color;
};

// Binary concat additionally accepts a string prefix and a string array. For scalar
// operands, preserve the formatted text entries used by existing symbol styles.
class BinaryConcatValue final : public Value {
public:
    BinaryConcatValue(std::shared_ptr<Value> left, std::shared_ptr<Value> right)
        : left(std::move(left)), right(std::move(right)) {}

    std::unique_ptr<Value> clone() override {
        return std::make_unique<BinaryConcatValue>(left->clone(), right->clone());
    }

    UsedKeysCollection getUsedKeys() const override {
        auto keys = left->getUsedKeys();
        keys.includeOther(right->getUsedKeys());
        return keys;
    }

    ValueVariant evaluate(const EvaluationContext &context, std::type_index) const override {
        const auto prefix = left->evaluate(context);
        auto suffix = right->evaluate(context);
        if (std::holds_alternative<std::string>(prefix) ||
            std::holds_alternative<std::vector<FormattedStringEntry>>(prefix)) {
            if (auto *strings = std::get_if<std::vector<std::string>>(&suffix)) {
                const auto text = std::visit(valueVariantToStringVisitor, prefix);
                for (auto &item : *strings) item.insert(0, text);
                return suffix;
            }
            // Empty JSON array literals are represented as an untyped numeric array.
            if (const auto *numbers = std::get_if<std::vector<float>>(&suffix); numbers && numbers->empty()) {
                return std::vector<std::string>{};
            }
        }
        return std::vector<FormattedStringEntry>{{std::visit(valueVariantToStringVisitor, prefix), 1.0},
                                                 {std::visit(valueVariantToStringVisitor, suffix), 1.0}};
    }

    void evaluateZoomRange(ZoomRange &range) override {
        left->evaluateZoomRange(range);
        right->evaluateZoomRange(range);
    }

    bool isEqual(const std::shared_ptr<Value> &other) const override {
        const auto value = std::dynamic_pointer_cast<BinaryConcatValue>(other);
        return value && left->isEqual(value->left) && right->isEqual(value->right);
    }

    std::optional<std::string> staticPrefix() const {
        if (const auto prefix = std::dynamic_pointer_cast<StaticValue>(left)) {
            if (const auto *text = std::get_if<std::string>(&prefix->getStaticValue())) return *text;
        }
        return std::nullopt;
    }

    std::optional<PrefixedPropertyKeys> cachedLookup() const {
        const auto prefix = staticPrefix();
        const auto suffixes = std::dynamic_pointer_cast<GlobalStateValue>(right);
        if (prefix && suffixes) return PrefixedPropertyKeys{*prefix, suffixes->getKey()};
        return std::nullopt;
    }

private:
    std::shared_ptr<Value> left;
    std::shared_ptr<Value> right;
};

class GetFirstValue final : public Value {
public:
    GetFirstValue(std::shared_ptr<Value> names, std::shared_ptr<const StringInterner> table,
                  std::optional<std::vector<InternedString>> literalKeys)
        : names(std::move(names)), table(std::move(table)), literalKeys(std::move(literalKeys)) {}

    std::unique_ptr<Value> clone() override {
        return std::make_unique<GetFirstValue>(names->clone(), table, literalKeys);
    }

    UsedKeysCollection getUsedKeys() const override {
        if (literalKeys) {
            UsedKeysCollection keys;
            for (const auto key : *literalKeys) keys.usedKeys.insert(key);
            return keys;
        }
        auto keys = names->getUsedKeys();
        std::string prefix;
        if (const auto concat = std::dynamic_pointer_cast<BinaryConcatValue>(names)) {
            if (auto p = concat->staticPrefix()) prefix = std::move(*p);
        }
        // Without a static prefix, runtime key lists can select any property (including $type),
        // so getHash covers all properties and prevents style grouping across features.
        keys.propertyPrefixes.insert(prefix);
        if (std::string_view(ValueKeys::TYPE_KEY_STR).starts_with(prefix)) {
            keys.usedKeys.insert(ValueKeys::TYPE_KEY);
        }
        return keys;
    }

    ValueVariant evaluate(const EvaluationContext &context, std::type_index) const override {
        if (!context.feature) return std::monostate{};
        if (literalKeys) return context.feature->firstStringProperty(*literalKeys);
        const auto *strings = context.featureStateManager ? &context.featureStateManager->getStringInterner() : table.get();
        if (!strings) {
            if (!loggedMissingTable.exchange(true, std::memory_order_relaxed)) {
                LogDebug <<= "get-first: missing string table (borrowed parser table without featureStateManager)";
            }
            return std::monostate{};
        }
        const auto candidates = names->evaluate<std::vector<std::string>>(context);
        if (!candidates) return std::monostate{};
        for (const auto &name : *candidates) {
            if (const auto key = strings->find(name)) {
                const auto *text = std::get_if<std::string>(&context.feature->getValue(*key));
                if (text && !text->empty()) return *text;
            }
        }
        return std::monostate{};
    }

    void evaluateZoomRange(ZoomRange &range) override { names->evaluateZoomRange(range); }

    bool isEqual(const std::shared_ptr<Value> &other) const override {
        const auto value = std::dynamic_pointer_cast<GetFirstValue>(other);
        return value && names->isEqual(value->names);
    }

private:
    std::shared_ptr<Value> names;
    std::shared_ptr<const StringInterner> table;
    std::optional<std::vector<InternedString>> literalKeys;
    mutable std::atomic<bool> loggedMissingTable{false};
};


} // namespace

static std::string toLower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c){ return std::tolower(c); });
    return s;
};

static bool isExpression(const nlohmann::json &json, const std::string expression) {
    return json.is_string() && toLower(json) == expression;
}

static bool isExpression(const nlohmann::json &json, const std::unordered_set<std::string> &expression) {
    return json.is_string() && expression.count(toLower(json)) != 0;
}

// Find first occurrence starting from pos of character ch where ch is not preceded by a backslash.
static size_t findNotEscaped(const std::string &s, char ch, size_t pos) {
    size_t p = s.find(ch, pos);
    while(p != std::string::npos && p > 0 && s[p-1] == '\\') {
      p = s.find(ch, p+1);
    }
    return p;
}

/**
 * Try to parse as string interpolation expression of the form
 *    "stuff{property-name}more stuff {another property name} { bla } and some literal \{ braces \}"
 *
 * @returns StringInterpolationValue or nullptr
 */
static std::shared_ptr<Value> tryParseStringInterpolationValue(const nlohmann::json &json, StringInterner &stringTable) {
    if(!json.is_string()) {
      return nullptr;
    }

    const std::string &s = json.get_ref<const std::string&>();

    // "parts" are the string snippets between interpolation expressions.
    // "keys" are the property keys refernced in the curly braces.
    // There are always keys.size()+1 part, even if some of the parts are empty strings.
    //   part0 {key0} part1 {key1} part2
    std::vector<std::string> parts;
    std::vector<InternedString> keys;

    std::string::size_type partBegin = 0;
    auto exprBegin = findNotEscaped(s, '{', partBegin);
    auto exprLast = findNotEscaped(s, '}', exprBegin);

    while (exprBegin != std::string::npos && exprLast != std::string::npos) {
        parts.push_back(s.substr(partBegin, exprBegin - partBegin));

        auto keyBegin = exprBegin + 1;
        auto keyEnd = exprLast; // one after last char of key substring
        assert(keyBegin <= keyEnd);
        // trim left
        while (keyBegin < keyEnd && std::isspace(s[keyBegin])) {
            keyBegin++;
        };
        // trim right
        while (keyBegin < keyEnd && std::isspace(s[keyEnd-1])) {
            keyEnd--;
        };
        keys.push_back(stringTable.add(s.substr(keyBegin, keyEnd - keyBegin)));

        partBegin = exprLast + 1;
        exprBegin = findNotEscaped(s, '{', partBegin);
        exprLast = findNotEscaped(s, '}', exprBegin);
    }

    if (keys.empty()) {
        return nullptr;
    }
    // Add the last string part.
    parts.push_back(s.substr(partBegin, s.length() - partBegin));
    return std::make_shared<StringInterpolationValue>(keys, parts);
}

static PropertyCompareType getCompareOperator(const nlohmann::json &string) {
    if (string == "==") {
        return PropertyCompareType::EQUAL;
    } else if (string == "!=") {
        return PropertyCompareType::NOTEQUAL;
    } else if (string == "<") {
        return PropertyCompareType::LESS;
    } else if (string == "<=") {
        return PropertyCompareType::LESSEQUAL;
    } else if (string == ">") {
        return PropertyCompareType::GREATER;
    } else if (string == ">=") {
        return PropertyCompareType::GREATEREQUAL;
    }
    assert(false);
    return PropertyCompareType::EQUAL;
}

static MathOperation getMathOperation(const nlohmann::json &string) {
    if (string == "+") {
        return MathOperation::PLUS;
    } else if (string == "-") {
        return MathOperation::MINUS;
    } else if (string == "*") {
        return MathOperation::MULTIPLY;
    } else if (string == "/") {
        return MathOperation::DIVIDE;
    } else if (string == "%") {
        return MathOperation::MODULO;
    } else if (string == "^") {
        return MathOperation::POWER;
    }
    assert(false);
    return MathOperation::PLUS;
}

static MathOperation getUnaryMathOperation(const nlohmann::json &string) {
    if (string == "abs") { return MathOperation::ABS; }
    if (string == "acos") { return MathOperation::ACOS; }
    if (string == "asin") { return MathOperation::ASIN; }
    if (string == "atan") { return MathOperation::ATAN; }
    if (string == "ceil") { return MathOperation::CEIL; }
    if (string == "cos") { return MathOperation::COS; }
    if (string == "floor") { return MathOperation::FLOOR; }
    if (string == "ln") { return MathOperation::LN; }
    if (string == "log10") { return MathOperation::LOG10; }
    if (string == "log2") { return MathOperation::LOG2; }
    if (string == "round") { return MathOperation::ROUND; }
    if (string == "sin") { return MathOperation::SIN; }
    if (string == "sqrt") { return MathOperation::SQRT; }
    if (string == "tan") { return MathOperation::TAN; }
    assert(false);
    return MathOperation::ABS;
}

namespace {
bool usesLineProgress(const nlohmann::json &value) {
    if (!value.is_array() || value.empty() || value[0] == "literal") return false;
    if (value[0] == "line-progress") return true;
    return std::any_of(value.begin(), value.end(), usesLineProgress);
}
}

std::shared_ptr<Value> Tiled2dMapVectorStyleParser::parseValue(nlohmann::json json) {
    if (!allowLineProgress && usesLineProgress(json)) {
        LogError <<= "line-progress is only supported inside line-gradient";
        return nullptr;
    }
    return parseValueUnchecked(std::move(json));
}

std::shared_ptr<Value> Tiled2dMapVectorStyleParser::parseValueUnchecked(nlohmann::json json) {
    if (json.is_array()) {
        // Example: [ "literal", 3 ]
        if (json.size() == 1 && json[0] == "line-progress") {
            if (!allowLineProgress) {
                LogError <<= "line-progress is only supported inside line-gradient";
                return nullptr;
            }
            return std::make_shared<LineProgressValue>();
        } else if (json[0] == literalExpression) {
            if (json[1].is_string()) {
                return std::make_shared<StaticStringValue>(json[1].get_ref<const std::string &>());
            }
            return std::make_shared<StaticValue>(getVariant(json[1]));

        } else if (json[0] == "get-first") {
            if (json.size() == 2) {
                if (auto names = parseValueUnchecked(json[1])) {
                    // Intern a global key list once per state change, including the common prefixed form.
                    if (auto global = std::dynamic_pointer_cast<GlobalStateValue>(names)) {
                        return std::make_shared<CachedGetFirstValue>(PrefixedPropertyKeys{"", global->getKey()});
                    }
                    if (auto concat = std::dynamic_pointer_cast<BinaryConcatValue>(names)) {
                        if (auto lookup = concat->cachedLookup()) return std::make_shared<CachedGetFirstValue>(*lookup);
                    }
                    std::optional<std::vector<InternedString>> literalKeys;
                    if (auto literal = std::dynamic_pointer_cast<StaticValue>(names)) {
                        literalKeys.emplace();
                        if (const auto *keys = std::get_if<std::vector<std::string>>(&literal->getStaticValue())) {
                            stringTable.add(keys->begin(), keys->end(), std::back_inserter(*literalKeys));
                        }
                    }
                    return std::make_shared<GetFirstValue>(std::move(names), ownedStringTable, std::move(literalKeys));
                }
            }
            LogError <<= "get-first expects one expression producing an array of string keys";
            return std::make_shared<StaticValue>(std::monostate{});

            // Example: [ "get", "class" ]
        } else if (isExpression(json[0], getExpression) && json.size() == 2 && json[1].is_string()) {
            InternedString key = (json[1].is_array() && json[1][0] == "geometry-type")
                                     ? ValueKeys::TYPE_KEY
                                     : stringTable.add(json[1].get<std::string>());

            return std::make_shared<GetPropertyValue>(key);

            // Example: [ "feature-state", "hover" ]
        } else if (isExpression(json[0], featureStateExpression) && json.size() == 2 && json[1].is_string()) {
            auto key = json[1].get<std::string>();
            return std::make_shared<FeatureStateValue>(stringTable.add(key));

            // Example: [ "global-state",  "hover" ]
        } else if (isExpression(json[0], globalStateExpression) && json.size() == 2 && json[1].is_string()) {
            auto key = json[1].get<std::string>();
            return std::make_shared<GlobalStateValue>(stringTable.add(key));

            // Example: [ "has",  "ref" ]
            //          [ "!has", "ref"]
        } else if ((isExpression(json[0], hasExpression) || isExpression(json[0], hasNotExpression)) && json.size() == 2 && json[1].is_string()) {
            if (isExpression(json[0], hasExpression)) {
                return std::make_shared<HasPropertyValue>(stringTable.add(json[1].get<std::string>()));
            }
            else {
                return std::make_shared<HasNotPropertyValue>(stringTable.add(json[1].get<std::string>()));
            }

            // Example: [ "in", "admin_level", 2, 4 ]
            //          [ "in", ["get", "subclass"], ["literal", ["allotments", "forest", "glacier", "golf_course", "park"]]]
        } else if ((isExpression(json[0], inExpression) || isExpression(json[0], notInExpression))) {
            std::unordered_set<ValueVariant> values;
            std::shared_ptr<Value> dynamicValues;


            if (json[2].is_array()){
                if (json[2][0] == literalExpression && json[2][1].is_array()) {
                    for (auto it = json[2][1].begin(); it != json[2][1].end(); it++) {
                        values.insert(getVariant(*it));
                    }
                    // Example:  ["in", ["get", "plz"], ["global-state", "favoritesPlz"]],
                } else if ((json[2][0] == globalStateExpression
                        || json[2][0] == featureStateExpression
                        || json[2][0] == getExpression)
                        && json[2][1].is_string()) {
                    dynamicValues = parseValueUnchecked(json[2]);
                    // Example: ["in", ["get", "i"], ["array", ["get", "arr"]]]
                    //          ["in", ["get", "substr"], ["string", ["get", "str"]]]
                } else if (json[2][0] == arrayExpression || json[2][0] == stringExpression) {
                    dynamicValues = parseValueUnchecked(json[2]);
                } else {
                    for (auto it = json[2].begin(); it != json[2].end(); it++) {
                        values.insert(getVariant(*it));
                    }
                }
            } else {
                for (auto it = json.begin() + 2; it != json.end(); it++) {
                    values.insert(getVariant(*it));
                }
            }

            std::shared_ptr<Value> key = (json[1].is_string())
                    ? std::make_shared<MaybeGetPropertyValue>(stringTable.add(json[1]), json[1])
                    : parseValueUnchecked(json[1]);

            if (isExpression(json[0], inExpression)) {
                return std::make_shared<InFilter>(key, values, dynamicValues);
            } else {
                return std::make_shared<NotInFilter>(key, values, dynamicValues);
            }

        // Example: [ "!=", "intermittent", 1 ]
        //          ["!=",["get","brunnel"],"tunnel"]
        } else if (isExpression(json[0], compareExpression)) {
            // MaybeGetProperty implements deprecated [ OPERATOR, key, value ] as shorthand for [ OPERATOR, ["get" key], value ]
            // A JSON null operand is a literal null to compare against, not "no value" -- parseValueUnchecked(null)
            // returns nullptr for that latter meaning elsewhere, so it needs to be special-cased here.
            auto lhs = json[1].is_null() ? std::make_shared<StaticValue>(std::monostate())
                     : (json[1].is_string()) ? std::make_shared<MaybeGetPropertyValue>(stringTable.add(json[1]), json[1])
                                             : parseValueUnchecked(json[1]);
            // Also support rhs for MaybeGetProperty
            auto rhs = json[2].is_null() ? std::make_shared<StaticValue>(std::monostate())
                     : (json[2].is_string()) ? std::make_shared<MaybeGetPropertyValue>(stringTable.add(json[2]), json[2])
                                             : parseValueUnchecked(json[2]);
            if (lhs && rhs) {
                return std::make_shared<PropertyCompareValue>(lhs, rhs, getCompareOperator(json[0]));
            }
        }

        // Example: ["all", [ "in", "admin_level", 2, 4 ], [ "!=", "maritime", 1] ]
        else if (isExpression(json[0], allExpression)) {
            std::vector<std::shared_ptr<Value>> values;
            for (auto it = json.begin() + 1; it != json.end(); it++) {
                auto const &v = parseValueUnchecked(*it);
                if (v != nullptr) {
                    values.push_back(v);
                }
            }
            // AllValue::evaluate() vacuously returns true over an empty vector, matching the spec's
            // zero-argument ["all"] -- no need to reject it here.
            return std::make_shared<AllValue>(values);
        }

        // Example: ["any", [ "in", "admin_level", 2, 4 ], [ "!=", "maritime", 1] ]
        else if (isExpression(json[0], anyExpression)) {
            std::vector<std::shared_ptr<Value>> values;
            for (auto it = json.begin() + 1; it != json.end(); it++) {
                auto const &v = parseValueUnchecked(*it);
                if (v != nullptr) {
                    values.push_back(v);
                }
            }
            return std::make_shared<AnyValue>(values);
        }

        // Example: ["case", [ "has", "name" ], 1,0 ]
        else if (isExpression(json[0], caseExpression)){
            std::vector<std::pair<std::shared_ptr<Value>, std::shared_ptr<Value>>> cases;

            for (auto it = json.begin() + 1; (it + 1) != json.end(); it += 2) {
                auto const &condition = parseValueUnchecked(*it);
                auto const &value = parseValueUnchecked(*(it + 1));
                cases.push_back({condition, value});
            }

            std::shared_ptr<Value> defaultValue = parseValueUnchecked(*std::prev(json.end()));

            return std::make_shared<CaseValue>(cases, defaultValue);
        }

        // Example: ["match", [ "to-string", [ "get", "width" ] ], "10", 6, "9",  5, ["8","7","6"], 4, 3]
        else if (isExpression(json[0], matchExpression)){
            std::shared_ptr<Value> compareValue = parseValueUnchecked(json[1]);

            std::map<std::set<ValueVariant>, std::shared_ptr<Value>> mapping;

            auto const countElements = json.size() - 3;
            for (int i = 0; i != countElements; i += 2) {
                std::set<ValueVariant> values;
                if (json[2 + i].is_array()) {
                    for(auto const value: json[2 + i]) {
                        values.insert(getVariant(value));
                    }
                } else {
                    values.insert(getVariant(json[2 + i]));
                }

                mapping.insert({values, parseValueUnchecked(json[2 + i + 1])});
            }

            std::shared_ptr<Value> defaultValue = parseValueUnchecked(json[countElements + 2]);

            return std::make_shared<MatchValue>(compareValue, mapping, defaultValue);
        }

        // Example: [ "to-string", [ "get", "width" ] ]
        else if (isExpression(json[0], toStringExpression)) {
            auto toStringValue = std::make_shared<ToStringValue>(parseValueUnchecked(json[1]));
            return toStringValue;
        }

        // Example: ["to-number",["get","rank"]]
        //          ["to-number",["get","x"],["get","y"]] -- y is a fallback tried if x isn't numeric
        else if (isExpression(json[0], toNumberExpression) && json.size() >= 2) {
            std::vector<std::shared_ptr<Value>> candidates;
            for (auto it = json.begin() + 1; it != json.end(); it++) {
                candidates.push_back(parseValueUnchecked(*it));
            }
            return std::make_shared<ToNumberValue>(candidates);
        }

        // Example: ["to-boolean",["get","rank"]]
        else if (isExpression(json[0], toBooleanExpression)) {
            auto toBooleanValue = std::make_shared<ToBooleanValue>(parseValueUnchecked(json[1]));
            return toBooleanValue;
        }

        // Example: [ "interpolate", ["linear"], [ "zoom" ], 13, 0.3, 15, [ "match", [ "get", "class" ], "river", 0.1, 0.3 ] ]
        //          [ "interpolate", ["linear"], [ "get", "x" ], 0, 100, 10, 200 ]
        else if (isExpression(json[0], interpolateExpression) && (json[1][0] == "exponential" || json[1][0] == "linear")){
            double interpolationBase = 1.0;
            if (json[1][0] == "exponential" && json[1][1].is_number()) {
                interpolationBase = json[1][1].get<float>();
            }
            // [ "zoom" ] compare-value can only occur here or in step
            std::shared_ptr<Value> compareValue = (json[2].is_array() && isExpression(json[2][0], zoomExpression))
                    ? std::make_shared<ZoomValue>()
                    : parseValueUnchecked(json[2]);

            std::vector<std::pair<double, std::shared_ptr<Value>>> steps;

            auto const countElements = json.size() - 3;
            for (int i = 0; i != countElements; i += 2) {
                steps.push_back({json[3 + i].get<double>(), parseValueUnchecked(json[3 + i + 1])});
            }

            if (std::dynamic_pointer_cast<ZoomValue>(compareValue)) {
                if (auto specialized = InterpolatedTransposedMatchValue::tryCreate(interpolationBase, steps)) {
                    return specialized;
                }
            }

            return std::make_shared<InterpolatedValue>(interpolationBase, compareValue, steps);
        }

        // Example: [ "interpolate", ["cubic-bezier", 0.42, 0, 0.58, 1], [ "zoom" ], 13, 0.3, 15, 0.8 ]
        else if (isExpression(json[0], interpolateExpression) && json[1][0] == "cubic-bezier" && json[1].size() == 5) {
            std::shared_ptr<Value> compareValue = (json[2].is_array() && isExpression(json[2][0], zoomExpression))
                    ? std::make_shared<ZoomValue>()
                    : parseValueUnchecked(json[2]);

            std::vector<std::pair<double, std::shared_ptr<Value>>> steps;

            auto const countElements = json.size() - 3;
            for (int i = 0; i != countElements; i += 2) {
                steps.push_back({json[3 + i].get<double>(), parseValueUnchecked(json[3 + i + 1])});
            }

            return std::make_shared<BezierInterpolatedValue>(UnitBezier(json[1][1].get<double>(), json[1][2].get<double>(), json[1][3].get<double>(), json[1][4].get<double>()), compareValue, steps);
        }

        // Example: ["format",["get","name:latin"],{},"\n",{},["get","ele"],{"font-scale":0.75}]
        // OR [ "format",["get", "name:latin"], "\n", ["get", "ele"], {"font-scale": 0.75} ]
        else if (isExpression(json[0], formatExpression)) {
            std::vector<FormatValueWrapper> values;

            for (auto it = json.begin() + 1; it != json.end(); it += 1) {
                auto const &value = parseValueUnchecked(*it);
                float scale = 1.0;
                if (it + 1 != json.end() && (it + 1)->is_object()) {
                    for (auto const &[key, value] : (it + 1)->items()) {
                        if (key == "font-scale") {
                            scale = value.get<float>();
                        }
                    }
                    it += 1;
                }


                values.push_back({value, scale});
            }

            return std::make_shared<FormatValue>(values);
        }

        // Example: ["number-format",["get","temperature"], { "min-fraction-digits": 1, "max-fraction-digits": 1}]
        else if (isExpression(json[0], numberFormatExpression)) {
            const auto &value = parseValueUnchecked(json[1]);
            int minFractionDigits = 0;
            int maxFractionDigits = 0;
            if (json[2].is_object()) {
                minFractionDigits = json[2].value("min-fraction-digits", 0);
                maxFractionDigits = json[2].value("max-fraction-digits", 0);
            }
            return std::make_shared<NumberFormatValue>(value, minFractionDigits, maxFractionDigits);
        }
        else if (isExpression(json[0], concatExpression)) {
            if (json.size() == 3) {
                auto left = parseValueUnchecked(json[1]);
                auto right = parseValueUnchecked(json[2]);
                // Null operands stringify to an empty string.
                if (!left) left = std::make_shared<StaticValue>(std::monostate{});
                if (!right) right = std::make_shared<StaticValue>(std::monostate{});
                return std::make_shared<BinaryConcatValue>(std::move(left), std::move(right));
            }
            std::vector<FormatValueWrapper> values;

            for (auto it = json.begin() + 1; it != json.end(); it += 1) {
                auto const &value = parseValueUnchecked(*it);
                values.push_back({value, 1.0});
            }

            return std::make_shared<FormatValue>(values);
        }

        // Example: ["length",["to-string",["get","ele"]]]
        else if (isExpression(json[0], lengthExpression)) {
            return std::make_shared<LengthValue>(parseValueUnchecked(json[1]));
        }

        // Example: ["!",["has","population"]]
        else if (isExpression(json[0], notExpression)) {
            return std::make_shared<LogOpValue>(LogOpType::NOT, parseValueUnchecked(json[1]));
        }

        // Example: ["step",["zoom"],"circle_black_4",6,"circle_black_4",8,"circle_black_6",10,"circle_black_8",12,"circle_black_10"]
        else if (isExpression(json[0], stepExpression)) {

            std::shared_ptr<Value> compareValue;
            // [ "zoom" ] expression can only occur here or in interpolate
            if (json[1].is_array() && isExpression(json[1][0], zoomExpression)) {
                compareValue = std::make_shared<ZoomValue>();
            } else {
                compareValue = parseValueUnchecked(json[1]);
            }
            std::vector<std::pair<std::shared_ptr<Value>, std::shared_ptr<Value>>> stops;
            std::shared_ptr<Value> defaultValue = parseValueUnchecked(json[2]);

            for (auto it = json.begin() + 3; (it + 1) < json.end(); it += 2) {
                auto const v = parseValueUnchecked(*it);
                auto const value = parseValueUnchecked(*(it + 1));
                stops.push_back({v, value});
            }

            if (auto specialized = StepTransposedMatchValue::tryCreate(compareValue, defaultValue, stops)) {
                return specialized;
            }

            return std::make_shared<StepValue>(compareValue, stops, defaultValue);
        }

        // Example: ["geometry-type"]
        else if (!json[0].is_null() && json[0].is_primitive() && json.size() == 1 && json[0] == "geometry-type") {
            return std::make_shared<GetPropertyValue>(ValueKeys::TYPE_KEY);
        }

        // Example: ["%",["to-number",["get","ele"]],100]
        else if (isExpression(json[0], mathExpression)) {
            auto const operation = getMathOperation(json[0]);
            size_t const operandCount = json.size() - 1;
            if (operandCount == 0) {
                // Identity element for +/*; -,/,%,^ have no 0-arity identity.
                if (operation == MathOperation::PLUS) { return std::make_shared<StaticValue>(0.0); }
                if (operation == MathOperation::MULTIPLY) { return std::make_shared<StaticValue>(1.0); }
                return nullptr;
            }
            if (operandCount == 1) {
                if (operation == MathOperation::MINUS) {
                    return std::make_shared<MathValue>(parseValueUnchecked(json[1]), nullptr, MathOperation::MINUS);
                }
                return parseValueUnchecked(json[1]);
            }
            // Left-associative fold for variadic +/-/*, e.g. ["+", a, b, c] -> (a + b) + c.
            std::shared_ptr<Value> acc = parseValueUnchecked(json[1]);
            for (size_t i = 2; i < json.size(); i++) {
                acc = std::make_shared<MathValue>(acc, parseValueUnchecked(json[i]), operation);
            }
            return acc;
        }

        // Example: ["boolean", ["feature-state", "hover"], false]
        else if (isExpression(json[0], booleanExpression)) {
            std::vector<std::shared_ptr<Value>> values;
            for (auto it = json.begin() + 1; it != json.end(); it += 1) {
                values.push_back(parseValueUnchecked(*it));
            }
            return std::make_shared<BooleanValue>(values);
        }

        // Example: [ "coalesce", ["get", "name_de"], ["get", "name_en"], ["get", "name"]]
        else if (isExpression(json[0], coalesceExpression)) {
            std::vector<std::shared_ptr<Value>> values;
            for (auto it = json.begin() + 1; it != json.end(); it += 1) {
                values.push_back(parseValueUnchecked(*it));
            }
            return std::make_shared<CoalesceValue>(values);
        }

        // Example: ["abs", ["get", "x"]]
        else if (isExpression(json[0], unaryMathExpression) && json.size() == 2) {
            return std::make_shared<MathValue>(parseValueUnchecked(json[1]), nullptr, getUnaryMathOperation(json[0]));
        }

        // Example: ["pi"]
        else if (isExpression(json[0], piExpression) && json.size() == 1) {
            return std::make_shared<StaticValue>(std::acos(-1.0));
        }

        // Example: ["e"]
        else if (isExpression(json[0], eExpression) && json.size() == 1) {
            return std::make_shared<StaticValue>(std::exp(1.0));
        }

        // Example: ["ln2"]
        else if (isExpression(json[0], ln2Expression) && json.size() == 1) {
            return std::make_shared<StaticValue>(std::log(2.0));
        }

        // Example: ["min", 0, -1, 10]
        else if (isExpression(json[0], minExpression) || isExpression(json[0], maxExpression)) {
            std::vector<std::shared_ptr<Value>> values;
            for (auto it = json.begin() + 1; it != json.end(); it++) {
                values.push_back(parseValueUnchecked(*it));
            }
            return std::make_shared<MinMaxValue>(values, isExpression(json[0], minExpression) ? MinMaxOperation::MIN : MinMaxOperation::MAX);
        }

        // Example: ["upcase", "string"]
        else if (isExpression(json[0], upcaseExpression) && json.size() == 2) {
            return std::make_shared<CaseTransformValue>(parseValueUnchecked(json[1]), true);
        }

        // Example: ["downcase", "StRiNg"]
        else if (isExpression(json[0], downcaseExpression) && json.size() == 2) {
            return std::make_shared<CaseTransformValue>(parseValueUnchecked(json[1]), false);
        }

        // Example: ["split", "1+2+3", "+"]
        else if (isExpression(json[0], splitExpression) && json.size() == 3) {
            return std::make_shared<SplitValue>(parseValueUnchecked(json[1]), parseValueUnchecked(json[2]));
        }

        // Example: ["join", ["get", "haystack"], "+"]
        else if (isExpression(json[0], joinExpression) && json.size() == 3) {
            return std::make_shared<JoinValue>(parseValueUnchecked(json[1]), parseValueUnchecked(json[2]));
        }

        // Example: ["slice", ["get", "val"], 1, 3]
        else if (isExpression(json[0], sliceExpression) && (json.size() == 3 || json.size() == 4)) {
            return std::make_shared<SliceValue>(parseValueUnchecked(json[1]), parseValueUnchecked(json[2]), json.size() == 4 ? parseValueUnchecked(json[3]) : nullptr);
        }

        // Example: ["at", 1, ["get", "arr"]]
        else if (isExpression(json[0], atExpression) && json.size() == 3) {
            return std::make_shared<AtValue>(parseValueUnchecked(json[1]), parseValueUnchecked(json[2]));
        }

        // Example: ["index-of", ["get", "needle"], ["get", "hay"]]
        else if (isExpression(json[0], indexOfExpression) && (json.size() == 3 || json.size() == 4)) {
            return std::make_shared<IndexOfValue>(parseValueUnchecked(json[1]), parseValueUnchecked(json[2]), json.size() == 4 ? parseValueUnchecked(json[3]) : nullptr);
        }

        // Example: ["array", ["literal", [1, 2, 3]]]
        //          ["array", "number", ["get", "x"]]
        //          ["array", "number", 2, ["get", "x"]]
        else if (isExpression(json[0], arrayExpression)) {
            size_t idx = 1;
            std::optional<std::string> itemType;
            std::optional<size_t> length;
            if (idx < json.size() && json[idx].is_string()) {
                auto const t = json[idx].get<std::string>();
                if (t == "string" || t == "number" || t == "boolean") {
                    itemType = t;
                    idx++;
                    if (idx < json.size() && json[idx].is_number()) {
                        length = json[idx].get<size_t>();
                        idx++;
                    } else if (idx < json.size() && json[idx].is_null()) {
                        idx++;
                    }
                }
            }
            std::vector<std::shared_ptr<Value>> candidates;
            for (; idx < json.size(); idx++) {
                candidates.push_back(parseValueUnchecked(json[idx]));
            }
            if (candidates.empty()) {
                return nullptr;
            }
            return std::make_shared<TypeAssertValue>(candidates, [itemType, length](const ValueVariant &v) {
                size_t size;
                if (std::holds_alternative<std::vector<float>>(v)) {
                    // An empty array is always represented as an empty vector<float> (see
                    // getVariant), regardless of the JSON's element type, so it can't be told
                    // apart from an empty array<number> -- accept it for any item type.
                    size = std::get<std::vector<float>>(v).size();
                    if (size > 0 && itemType && *itemType != "number") { return false; }
                } else if (std::holds_alternative<std::vector<std::string>>(v)) {
                    if (itemType && *itemType != "string") { return false; }
                    size = std::get<std::vector<std::string>>(v).size();
                } else {
                    return false;
                }
                return !length || *length == size;
            }, "array");
        }

        // Example: ["number", ["get", "x"], -1]
        else if (isExpression(json[0], numberExpression)) {
            std::vector<std::shared_ptr<Value>> candidates;
            for (auto it = json.begin() + 1; it != json.end(); it++) {
                candidates.push_back(parseValueUnchecked(*it));
            }
            if (candidates.empty()) {
                return nullptr;
            }
            return std::make_shared<TypeAssertValue>(candidates, [](const ValueVariant &v) {
                return std::holds_alternative<double>(v) || std::holds_alternative<int64_t>(v);
            }, "number");
        }

        // Example: ["string", ["get", "x"], "default"]
        else if (isExpression(json[0], stringExpression)) {
            std::vector<std::shared_ptr<Value>> candidates;
            for (auto it = json.begin() + 1; it != json.end(); it++) {
                candidates.push_back(parseValueUnchecked(*it));
            }
            if (candidates.empty()) {
                return nullptr;
            }
            return std::make_shared<TypeAssertValue>(candidates, [](const ValueVariant &v) {
                return std::holds_alternative<std::string>(v);
            }, "string");
        }

        // Example: ["let", "a", 1, "b", 2, ["+", ["var", "a"], ["var", "b"]]]
        else if (isExpression(json[0], letExpression) && json.size() >= 4 && json.size() % 2 == 0) {
            std::unordered_map<std::string, std::shared_ptr<Value>> scope;
            size_t const countBindings = (json.size() - 2) / 2;
            for (size_t i = 0; i < countBindings; i++) {
                auto const name = json[1 + i * 2].get<std::string>();
                letBindings.push_back(scope);
                auto const boundValue = parseValueUnchecked(json[1 + i * 2 + 1]);
                letBindings.pop_back();
                scope[name] = boundValue;
            }
            letBindings.push_back(scope);
            auto const body = parseValueUnchecked(json[json.size() - 1]);
            letBindings.pop_back();
            return body;
        }

        // Example: ["var", "a"]
        else if (isExpression(json[0], varExpression) && json.size() == 2 && json[1].is_string()) {
            auto const name = json[1].get<std::string>();
            for (auto it = letBindings.rbegin(); it != letBindings.rend(); ++it) {
                auto const found = it->find(name);
                if (found != it->end()) {
                    return found->second;
                }
            }
            return nullptr;
        }

        // Example: ["rgb", 0, 0, 255]
        else if (isExpression(json[0], rgbExpression) && json.size() == 4) {
            return std::make_shared<RgbaValue>(parseValueUnchecked(json[1]), parseValueUnchecked(json[2]), parseValueUnchecked(json[3]), nullptr);
        }

        // Example: ["rgba", 0, 0, 255, 1]
        else if (isExpression(json[0], rgbaExpression) && json.size() == 5) {
            return std::make_shared<RgbaValue>(parseValueUnchecked(json[1]), parseValueUnchecked(json[2]), parseValueUnchecked(json[3]), parseValueUnchecked(json[4]));
        }

        // Example: ["to-rgba", ["rgba", 0, 128, 255, 0.5]]
        else if (isExpression(json[0], toRgbaExpression) && json.size() == 2) {
            return std::make_shared<ToRgbaValue>(parseValueUnchecked(json[1]));
        }

        // Example: ["to-color", ["get", "x"], ["get", "y"]]
        else if (isExpression(json[0], toColorExpression)) {
            std::vector<std::shared_ptr<Value>> candidates;
            for (auto it = json.begin() + 1; it != json.end(); it++) {
                candidates.push_back(parseValueUnchecked(*it));
            }
            if (candidates.empty()) {
                return nullptr;
            }
            return std::make_shared<ToColorValue>(candidates);
        }

        // Example: ["id"]
        else if (isExpression(json[0], idExpression) && json.size() == 1) {
            return std::make_shared<GetPropertyValue>(ValueKeys::IDENTIFIER_KEY);
        }

        // Example: ["typeof", ["get", "x"]]
        else if (isExpression(json[0], typeofExpression) && json.size() == 2) {
            return std::make_shared<TypeOfValue>(parseValueUnchecked(json[1]));
        }

        // Example: ["resolved-locale", ["collator", {}]] -- no locale infra available, stub to "".
        else if (isExpression(json[0], resolvedLocaleExpression)) {
            return std::make_shared<StaticValue>(std::string(""));
        }

        // Example: ["is-supported-script", ["get", "x"]] -- stub, always true (matches the plain
        // expression-test harness behavior upstream when no script-detection callback is wired in).
        else if (isExpression(json[0], isSupportedScriptExpression)) {
            return std::make_shared<StaticValue>(true);
        }

        // Example: [0.3, 1.0, 5.0]
        else if (!json[0].is_null()) {
            bool allPrimitive = true;
            for(auto& i : json) {
                if(!i.is_primitive()) {
                    allPrimitive = false;
                    break;
                }
            }

            if(allPrimitive) {
                return std::make_shared<StaticValue>(getVariant(json));
            } else {
                std::vector<std::shared_ptr<Value>> values;
                for(auto& i : json) {
                    values.push_back(parseValueUnchecked(i));
                }

                return std::make_shared<ArrayValue>(values);
            }
        }
    }
    // Example: { "stops": [ [ 12, "rgba(240, 60, 60, 1)" ], [ 15, "rgba(240, 80, 85, 1)"] ] }
    else if (json.is_object() && json[stopsExpression].is_array()) {
        std::vector<std::pair<double, std::shared_ptr<Value>>> steps;

        for (auto const stop: json[stopsExpression]) {
            if (!stop[0].is_number()) {
                LogError <<= "Tiled2dMapVectorStyleParser not handled: " + json.dump();
                return nullptr;
            }
            steps.push_back({stop[0].get<double>(), parseValueUnchecked(stop[1])});
        }

        return std::make_shared<InterpolatedValue>(1.0, steps);

    } else if (!json.is_null() && json.is_primitive()) {
        if (auto stringInterpolationValue = tryParseStringInterpolationValue(json, stringTable)) {
            return stringInterpolationValue;
        } else if (json.is_string()) {
            return std::make_shared<StaticStringValue>(json.get_ref<const std::string &>());
        } else {
            return std::make_shared<StaticValue>(getVariant(json));
        }
    }

    if (!json.is_null()) {
        LogError <<= "Tiled2dMapVectorStyleParser not handled: " + json.dump();
    }
    return nullptr;
}

ValueVariant Tiled2dMapVectorStyleParser::getVariant(const nlohmann::json &json) {
    if (json.is_number_float()) {
        return json.get<float>();
    } else if (json.is_number_integer()) {
        return json.get<int64_t>();
    } else if (json.is_boolean()) {
        return json.get<bool>();
    } else if (json.is_array() && json.empty()) {
        return std::vector<float>{};
    } else if (json.is_array() && json[0].is_number()) {
        auto floatVector = std::vector<float>();
        floatVector.reserve(json.size());
        for (auto const &el : json) {
            if (el.is_number()) {
                floatVector.push_back(el.get<float>());
            }
        }
        return floatVector;
    } else if (json.is_array() && json[0].is_string()) {
        auto stringVector = std::vector<std::string>();
        stringVector.reserve(json.size());
        for (auto const &el : json) {
            if (el.is_string()) {
                stringVector.push_back(el.get<std::string>());
            }
        }
        return stringVector;
    } else if (json.is_array() && json[0] == "literal") {
        return getVariant(json[1]);
    }

    if (json.is_string()) {
        return json.get<std::string>();
    }

    LogError <<= "Tiled2dMapVectorStyleParser variant not handled: " + json.dump();
    return "";
}
