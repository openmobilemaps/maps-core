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

#include "InternedString.h"
#include "StringInterner.h"
#include "ValueVariant.h"
#include "VectorLayerFeatureInfoValue.h"
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <mutex>
#include <variant>
#include <atomic>
#include <memory>

struct PrefixedPropertyKeys {
    std::string prefix;
    InternedString suffixesStateKey;

    bool operator==(const PrefixedPropertyKeys &) const = default;
};

class Tiled2dMapVectorStateManager {

private:
    StringInterner &stringTable;
public:
    using FeatureState = std::unordered_map<InternedString, ValueVariant>;

    Tiled2dMapVectorStateManager(StringInterner &stringTable) : stringTable(stringTable) {};

    void setFeatureState(const std::string & identifier, const std::unordered_map<std::string, VectorLayerFeatureInfoValue> & properties) {
        uint64_t intIdentifier = 0;
        try {
            intIdentifier = std::stoull(identifier);
        } catch (const std::invalid_argument &e) {
            return;
        } catch (const std::out_of_range &e) {
            return;
        }

        FeatureState convertedProperties;
        convertedProperties.reserve(properties.size());
        std::transform(properties.begin(), properties.end(),
                       std::inserter(convertedProperties, convertedProperties.end()),
                       [&](const auto& entry) {
            return std::make_pair(stringTable.add(entry.first), convertToValueVariant(entry.second));
        });

        std::lock_guard<std::mutex> lock(mutex);

        featureStates.erase(std::remove_if(featureStates.begin(), featureStates.end(),
                                           [intIdentifier](const auto& item) {
            return item.first == intIdentifier;
        }), featureStates.end());

        if (!convertedProperties.empty()) {
            featureStates.emplace_back(intIdentifier, std::move(convertedProperties));
            hasNoValues = false;
        } else {
            hasNoValues = featureStates.empty() && globalState.empty();
        }

        currentState++;
    }

    FeatureState getFeatureState(uint64_t identifier) const {
       // XXX: dangerous optimisation -- hasNoValues can be modified
        if (hasNoValues) {
            return emptyState;
        }
        std::lock_guard<std::mutex> lock(mutex);
        auto it = std::find_if(featureStates.begin(), featureStates.end(),
                               [identifier](const auto& item) {
            return item.first == identifier;
        });

        if (it != featureStates.end()) {
            return it->second;
        }

        return emptyState;
    }

    bool empty() const {
        return hasNoValues;
    }

    std::unordered_set<InternedString> setGlobalState(const std::unordered_map<std::string, VectorLayerFeatureInfoValue> &properties) {
        FeatureState next;
        next.reserve(properties.size());
        for (const auto &[name, value] : properties) {
            next.emplace(stringTable.add(name), convertToValueVariant(value));
        }

        std::lock_guard<std::mutex> lock(mutex);
        std::unordered_set<InternedString> changed;
        for (const auto &[key, value] : next) {
            const auto previous = globalState.find(key);
            if (previous == globalState.end() || previous->second != value) changed.insert(key);
        }
        for (const auto &[key, value] : globalState) {
            if (!next.contains(key)) changed.insert(key);
        }
        if (!changed.empty()) {
            globalState.swap(next);
            prefixedKeysCache.clear();
            hasNoValues = globalState.empty() && featureStates.empty();
            ++currentState;
        }
        return changed;
    }

    ValueVariant getGlobalState(InternedString key) const {
        // XXX: dangerous optimisation -- hasNoValues can be modified
        if (hasNoValues) {
            return std::monostate();
        }

        std::lock_guard<std::mutex> lock(mutex);

        const auto &entry = globalState.find(key);
        if (entry != globalState.end()) {
            return entry->second;
        }
        return std::monostate();
    }

    const StringInterner &getStringInterner() const { return stringTable; }

    // Resolve the short list once per state update. Symbol groups can read it concurrently.
    std::shared_ptr<const std::vector<InternedString>> getPrefixedKeys(const PrefixedPropertyKeys &lookup) const {
        std::lock_guard lock(mutex);
        for (const auto &[cachedLookup, keys] : prefixedKeysCache) {
            if (cachedLookup == lookup) return keys;
        }

        auto keys = std::make_shared<std::vector<InternedString>>();
        const auto it = globalState.find(lookup.suffixesStateKey);
        if (it != globalState.end()) {
            if (const auto *suffixes = std::get_if<std::vector<std::string>>(&it->second)) {
                keys->reserve(suffixes->size());
                for (const auto &suffix : *suffixes) {
                    keys->push_back(stringTable.add(lookup.prefix + suffix));
                }
            }
        }
        prefixedKeysCache.emplace_back(lookup, keys);
        return keys;
    }

    int32_t getCurrentState() const {
        return currentState;
    }

    std::shared_ptr<Tiled2dMapVectorStateManager> snapshot(uint64_t identifier) const {
        auto copy = std::make_shared<Tiled2dMapVectorStateManager>(stringTable);
        std::lock_guard<std::mutex> lock(mutex);
        copy->globalState = globalState;
        for (const auto &entry : featureStates) {
            if (entry.first == identifier) copy->featureStates.push_back(entry);
        }
        copy->hasNoValues = copy->featureStates.empty() && copy->globalState.empty();
        copy->currentState = currentState.load();
        return copy;
    }

    void copyGlobalStateFrom(const Tiled2dMapVectorStateManager &other) {
        if (this == &other) return;
        std::scoped_lock lock(mutex, other.mutex);
        // Match the type-sensitive comparison in setGlobalState (e.g. true and 1 differ).
        if (globalState.size() == other.globalState.size() && std::all_of(globalState.begin(), globalState.end(),
                [&](const auto &entry) {
                    const auto value = other.globalState.find(entry.first);
                    return value != other.globalState.end() && std::operator==(entry.second, value->second);
                })) return;
        globalState = other.globalState;
        prefixedKeysCache.clear();
        hasNoValues = featureStates.empty() && globalState.empty();
        ++currentState;
    }

private:
    mutable std::vector<std::pair<PrefixedPropertyKeys, std::shared_ptr<const std::vector<InternedString>>>> prefixedKeysCache;
    std::unordered_map<InternedString, ValueVariant> globalState;
    std::vector<std::pair<uint64_t, FeatureState>> featureStates;
    mutable std::mutex mutex;
    FeatureState emptyState;

    std::atomic<int32_t> currentState = 0;

    std::atomic_bool hasNoValues = true;

public:
    static ValueVariant convertToValueVariant(const VectorLayerFeatureInfoValue &valueInfo) {
        if (valueInfo.stringVal) { return *valueInfo.stringVal; }
        else if (valueInfo.doubleVal) { return *valueInfo.doubleVal; }
        else if (valueInfo.intVal) { return *valueInfo.intVal; }
        else if (valueInfo.boolVal) { return *valueInfo.boolVal; }
        else if (valueInfo.colorVal) { return *valueInfo.colorVal; }
        else if (valueInfo.listFloatVal) { return *valueInfo.listFloatVal; }
        else if (valueInfo.listStringVal) { return *valueInfo.listStringVal; }
        else { return std::monostate(); }
    }
};
