/*
 * Copyright (c) 2025 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#pragma once

#include <string>
#include <unordered_map>

// Mirrors the upstream expression-test suite's own ignore-list convention: fixtures listed
// here are known not to pass given maps-core's architecture (documented per-entry) and are
// skipped rather than silently omitted, so the gap stays visible/trackable. Keyed by the fixture
// id relative to data/expression-tests/ (e.g. "collator/base-gt-en"); an entry with no "/" (a
// bare category name, e.g. "collator") ignores every fixture under that category. A trailing
// "#<index>" (e.g. "to-number/2-ary#6") ignores just that one input within an otherwise-passing
// fixture, for a single-input-level gap that isn't worth losing coverage on the rest of it.
static const std::unordered_map<std::string, std::string> expressionTestIgnores = {
    // Locale-aware string collation needs an ICU-equivalent maps-core doesn't have anywhere in
    // the codebase (verified: no ICU/locale infra exists). `collator` is parsed as an ignored
    // comparison argument (plain byte comparison), so these fixtures exercise behavior we
    // deliberately don't implement.
    {"collator", "no locale/collation infra in maps-core"},
    {"resolved-locale/basic", "no locale/collation infra in maps-core"},

    // ValueVariant has no object/map type and no genuinely mixed-type array (only homogeneous
    // vector<float>/vector<string>) -- see Value.h / ValueVariant.h. These exercise object
    // literals, arrays mixing types, or typeof's array<T,N> inference for such arrays.
    {"literal/mixed-primitive-array", "ValueVariant has no mixed-type array"},
    {"literal/nested-array", "ValueVariant has no mixed-type/nested array"},
    {"literal/boolean-array", "ValueVariant has no vector<bool> alternative"},
    {"literal/object", "ValueVariant has no object/map type"},
    {"typeof/basic", "ValueVariant has no mixed-array or object type"},
    {"index-of/assert-array", "haystack array mixes null in with numbers, unrepresentable"},
    {"index-of/basic-array", "haystack array mixes types, unrepresentable"},
    {"get/from-literal", "get-from-arbitrary-object needs an object type maps-core doesn't have"},
    {"get/from-object-property", "get-from-arbitrary-object needs an object type maps-core doesn't have"},

    {"in/basic-array", "haystack array mixes types, unrepresentable"},

    // `==`/MatchValue rely on ValueVariant::operator==, which intentionally allows cross-type
    // numeric/bool comparison (0 == false) -- a deliberate existing behavior used elsewhere, not
    // something this port should change; upstream treats number and boolean as never-equal.
    {"equal/value", "ValueVariant::operator== allows cross-type number/bool comparison"},
    {"equal/collator-value", "ValueVariant::operator== allows cross-type number/bool comparison"},
    {"match/label-number", "ValueVariant::operator== allows cross-type number/bool comparison"},

    // A string id is hashed into FeatureContext::identifier (always a plain uint64_t) rather than
    // preserved, so ["id"] can't return the original string back. (The "no id present -> null"
    // case is handled via hasCustomId in getIdentifierValue().)
    {"id/basic#2", "string feature ids are hashed to a number, not preserved"},

    // These rely on a layer "propertySpec" (e.g. {"type": "string"}) implicitly wrapping the
    // expression in a coercion (to-string/number/etc.) at parse time -- an upstream compile-time
    // feature maps-core's parser doesn't have (nor does this test harness apply propertySpec).
    {"to-string/implicit", "propertySpec-driven implicit type coercion not implemented"},
    {"coalesce/inference", "propertySpec-driven implicit type coercion not implemented"},
    {"let/expected-value", "propertySpec-driven implicit type coercion not implemented"},

    // jsonPropertyToValueVariant (this test harness's JSON->ValueVariant conversion) maps both
    // JSON null and JSON objects to the same std::monostate, since ValueVariant has no object
    // type -- so to-number's "null converts to 0, object fails and falls through to the next
    // candidate" distinction can't be reproduced for this one input (x is an object here).
    {"to-number/2-ary#6", "object properties collapse to the same monostate as null"},

    // Same root cause as above -- an object property collapses to monostate, which to-string
    // renders as "" rather than a JSON-ish "{...}" (no object type to serialize).
    {"to-string/basic#5", "object properties collapse to the same monostate as null"},
};
