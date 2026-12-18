#pragma once

#include "TestScheduler.h"

class LoadingTestScheduler : public TestScheduler {
public:
    std::vector<int64_t> retries;
    void addTask(const std::shared_ptr<TaskInterface> &task) override {
        if (task->getConfig().delay > 0) retries.push_back(task->getConfig().delay);
        TestScheduler::addTask(task);
    }
};
