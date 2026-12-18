#pragma once

#include "MapUpdateAccess.h"
#include <atomic>
#include <chrono>
#include <map>
#include <mutex>
#include <optional>
#include <vector>

// Callback snapshots permit reentrant registration/removal without holding the
// registry mutex during client code. Removed entries in a snapshot are skipped.
class MapUpdateDispatcher {
    struct Entry {
        std::weak_ptr<MapUpdateListener> listener;
        std::atomic<bool> active{true};
        explicit Entry(const std::shared_ptr<MapUpdateListener> &value) : listener(value) {}
    };
    std::mutex mutex;
    std::map<uint64_t, std::shared_ptr<Entry>> entries;
    uint64_t nextToken = 0;
    bool destroyed = false;
    std::optional<std::chrono::steady_clock::time_point> previous;
public:
    uint64_t add(const std::shared_ptr<MapUpdateListener> &listener) {
        std::lock_guard<std::mutex> lock(mutex);
        if (destroyed) return 0;
        const auto token = ++nextToken;
        entries.emplace(token, std::make_shared<Entry>(listener));
        return token;
    }
    void remove(uint64_t token) {
        std::lock_guard<std::mutex> lock(mutex);
        if (auto it = entries.find(token); it != entries.end()) {
            it->second->active = false;
            entries.erase(it);
        }
    }
    void resetClock() {
        std::lock_guard<std::mutex> lock(mutex);
        previous.reset();
    }
    bool update() {
        std::vector<std::shared_ptr<Entry>> snapshot;
        double elapsed = 0;
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (destroyed) return false;
            const auto now = std::chrono::steady_clock::now();
            if (previous) elapsed = std::chrono::duration<double>(now - *previous).count();
            previous = now;
            for (auto it = entries.begin(); it != entries.end();) {
                if (it->second->listener.expired()) it = entries.erase(it);
                else { snapshot.push_back(it->second); ++it; }
            }
        }
        bool needsFrame = false;
        for (const auto &entry : snapshot) {
            if (!entry->active) continue;
            if (auto listener = entry->listener.lock()) needsFrame = listener->onMapUpdate(elapsed) || needsFrame;
        }
        return needsFrame;
    }
    void destroy() {
        std::vector<std::shared_ptr<MapUpdateListener>> listeners;
        {
            std::lock_guard<std::mutex> lock(mutex);
            destroyed = true;
            for (auto &[token, entry] : entries) {
                entry->active = false;
                if (auto listener = entry->listener.lock()) listeners.push_back(std::move(listener));
            }
            entries.clear();
            previous.reset();
        }
        for (const auto &listener : listeners) listener->onMapDestroyed();
    }
};
