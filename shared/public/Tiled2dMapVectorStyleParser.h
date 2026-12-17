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

#include "Value.h"

#include "json.h"

#include <memory>
#include <string>
#include <unordered_set>
#include <unordered_map>
#include <vector>

class Tiled2dMapVectorStyleParser {
  private:
    std::shared_ptr<StringInterner> ownedStringTable;
    StringInterner &stringTable;
    bool allowLineProgress;
    std::shared_ptr<Value> parseValueUnchecked(nlohmann::json json);
    std::vector<std::unordered_map<std::string, std::shared_ptr<Value>>> letBindings;

  public:
    static const std::string literalExpression;
    static const std::string getExpression;
    static const std::string hasExpression;
    static const std::string hasNotExpression;
    static const std::string inExpression;
    static const std::string notInExpression;
    static const std::unordered_set<std::string> compareExpression;
    static const std::unordered_set<std::string> mathExpression;
    static const std::string allExpression;
    static const std::string anyExpression;
    static const std::string caseExpression;
    static const std::string matchExpression;
    static const std::string toStringExpression;
    static const std::string toBooleanExpression;
    static const std::string toNumberExpression;
    static const std::string stopsExpression;
    static const std::string stepExpression;
    static const std::string interpolateExpression;
    static const std::string formatExpression;
    static const std::string numberFormatExpression;
    static const std::string concatExpression;
    static const std::string lengthExpression;
    static const std::string notExpression;
    static const std::string zoomExpression;
    static const std::string booleanExpression;
    static const std::string featureStateExpression;
    static const std::string globalStateExpression;
    static const std::string coalesceExpression;
    static const std::unordered_set<std::string> unaryMathExpression;
    static const std::string minExpression;
    static const std::string maxExpression;
    static const std::string upcaseExpression;
    static const std::string downcaseExpression;
    static const std::string splitExpression;
    static const std::string joinExpression;
    static const std::string sliceExpression;
    static const std::string atExpression;
    static const std::string indexOfExpression;
    static const std::string arrayExpression;
    static const std::string numberExpression;
    static const std::string stringExpression;
    static const std::string letExpression;
    static const std::string varExpression;
    static const std::string rgbExpression;
    static const std::string rgbaExpression;
    static const std::string toRgbaExpression;
    static const std::string toColorExpression;
    static const std::string idExpression;
    static const std::string typeofExpression;
    static const std::string resolvedLocaleExpression;
    static const std::string isSupportedScriptExpression;
    static const std::string piExpression;
    static const std::string eExpression;
    static const std::string ln2Expression;

    Tiled2dMapVectorStyleParser(const std::shared_ptr<StringInterner> &table, bool allowLineProgress = false)
        : ownedStringTable(table), stringTable(*table), allowLineProgress(allowLineProgress) {}

    // For a borrowed table, dynamic property lookups use the evaluation context's table.
    Tiled2dMapVectorStyleParser(StringInterner &stringTable, bool allowLineProgress = false)
        : stringTable(stringTable), allowLineProgress(allowLineProgress) {}

    std::shared_ptr<Value> parseValue(nlohmann::json json);
    ValueVariant getVariant(const nlohmann::json &json);
};
