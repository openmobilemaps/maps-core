#pragma once

#include "TouchHandlerInterface.h"
#include <limits>

// Internal C++ ordering for camera input, below the full public int32 layer
// range. Custom handlers can implement this capability without changing bindings.
class TouchHandlerInternalAccess {
public:
    enum class Priority { nativeCamera, xrCamera };
    virtual ~TouchHandlerInternalAccess() = default;
    virtual void insertInternalListener(const std::shared_ptr<TouchInterface> &listener, Priority priority) = 0;

    static int64_t index(Priority priority) {
        return int64_t(std::numeric_limits<int32_t>::min()) - (priority == Priority::nativeCamera ? 2 : 1);
    }

    static void insert(const std::shared_ptr<TouchHandlerInterface> &handler,
                       const std::shared_ptr<TouchInterface> &listener, Priority priority);
};
