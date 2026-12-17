//
//  ThreadPoolSchedulerImpl.hpp
//  
//
//  Created by Stefan Mitterrutzner on 07.02.23.
//

#pragma once

#include "ThreadPoolScheduler.h"
#include "SchedulerInterface.h"
#include "TaskInterface.h"
#include "TaskConfig.h"
#include "SchedulerGraphicsTaskCallbacks.h"
#include <array>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <deque>
#include <chrono>
#include <thread>

class ThreadPoolSchedulerImpl: public SchedulerInterface {
public:
    ThreadPoolSchedulerImpl();

    virtual void addTask(const std::shared_ptr<TaskInterface> & task) override;

    virtual void addTasks(const std::vector<std::shared_ptr<TaskInterface>> & tasks) override;

    virtual void removeTask(const std::string & id) override;

    virtual void setSchedulerGraphicsTaskCallbacks(const /*not-null*/ std::shared_ptr<SchedulerGraphicsTaskCallbacks> & callbacks) override;

    virtual void clear() override;

    virtual void pause() override;

    virtual void resume() override;

    void destroy() override;

    bool hasSeparateGraphicsInvocation() override;

    bool runGraphicsTasks() override;

    void addTaskIgnoringDelay(const std::shared_ptr<TaskInterface> & task);

    static void setCurrentThreadName(const std::string& name);

    static void setCurrentThreadBackgroundPriority();

    static void setCurrentThreadForegroundPriority();

    static bool isLowPowerModeEnabled();

private:
    std::thread makeSchedulerThread(size_t index, TaskPriority priority);
    std::thread makeDelayedTasksThread();

    bool defaultQueuesEmpty() const;
    std::shared_ptr<TaskInterface> popNextDefaultTask();

    std::mutex defaultMutex;
    std::array<std::deque<std::shared_ptr<TaskInterface>>, 3> defaultQueues;
    std::condition_variable defaultCv;

    bool separateGraphicsQueue;
    static const uint8_t MAX_NUM_GRAPHICS_TASKS = 128;
    static const uint64_t MAX_TIME_GRAPHICS_TASKS_MS = 6;
    std::mutex graphicsMutex;

    std::deque<std::shared_ptr<TaskInterface>> graphicsQueue;
    static const uint8_t DEFAULT_NUM_THREADS = 4;
    std::vector<std::thread> threads;

    using TimeStamp = std::chrono::time_point<std::chrono::system_clock>;
    std::mutex delayedTasksMutex;
    TimeStamp nextWakeup;
    std::condition_variable delayedTasksCv;
    //contains the tasks and the timestamp at which they were added to the list
    std::vector<std::pair<std::shared_ptr<TaskInterface>, TimeStamp>> delayedTasks;

    std::atomic_bool paused{false};
    std::atomic_bool terminated{false};

    std::weak_ptr<SchedulerGraphicsTaskCallbacks> graphicsCallbacks;
};
