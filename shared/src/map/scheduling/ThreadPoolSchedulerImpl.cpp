//
//  ThreadPoolSchedulerImpl.cpp
//  
//
//  Created by Stefan Mitterrutzner on 07.02.23.
//

#include "ThreadPoolSchedulerImpl.h"
#include "Logger.h"
#include <algorithm>
#include <chrono>
#include <cassert>
#include <cmath>

#ifdef __linux__
#include <sys/prctl.h>
#include <sys/resource.h>
#elif defined(__EMSCRIPTEN__)
#include <emscripten/threading.h>
#else
#include <pthread.h>
#include <pthread/qos.h>
#include <sys/sysctl.h>
#endif

void ThreadPoolSchedulerImpl::setCurrentThreadName(const std::string& name) {
#ifdef __linux__
    // Linux and Android use prctl to set thread name
    if (prctl(PR_SET_NAME, name.c_str()) == -1) {
        LogError <<= "Couldn't set thread name: " + name;
    }
#elif defined(__EMSCRIPTEN__)
    // WEB_EXTRAS
    // NOTE: hard-coded wasm solution
    emscripten_set_thread_name(pthread_self(), name.c_str());
#else
    // iOS and macOS use pthread_setname_np
    pthread_setname_np(name.c_str());
#endif
}

void ThreadPoolSchedulerImpl::setCurrentThreadBackgroundPriority() {
#ifdef __linux__
    setpriority(PRIO_PROCESS, 0, 10);
#elif defined(__EMSCRIPTEN__)
#else
    pthread_set_qos_class_self_np(QOS_CLASS_UTILITY, 0);
#endif
}

void ThreadPoolSchedulerImpl::setCurrentThreadForegroundPriority() {
#ifdef __linux__
    setpriority(PRIO_PROCESS, 0, 0);
#elif defined(__EMSCRIPTEN__)
#else
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INITIATED, 0);
#endif
}

bool ThreadPoolSchedulerImpl::isLowPowerModeEnabled() {
#ifdef __linux__
    return false;
#elif defined(__EMSCRIPTEN__)
    return false;
#else
    int value = 0;
    size_t size = sizeof(value);
    if (sysctlbyname("kern.lowpowermode", &value, &size, nullptr, 0) == 0) {
        return value != 0;
    }
    return false;
#endif
}

bool ThreadPoolSchedulerImpl::defaultQueuesEmpty() const {
    return std::all_of(defaultQueues.begin(), defaultQueues.end(), [](const auto &queue) { return queue.empty(); });
}

std::shared_ptr<TaskInterface> ThreadPoolSchedulerImpl::popNextDefaultTask() {
    for (auto &queue : defaultQueues) {
        if (!queue.empty()) {
            auto task = std::move(queue.front());
            queue.pop_front();
            return task;
        }
    }
    return nullptr;
}

std::shared_ptr<SchedulerInterface> ThreadPoolScheduler::create() {
    return std::make_shared<ThreadPoolSchedulerImpl>();
}

ThreadPoolSchedulerImpl::ThreadPoolSchedulerImpl()
        : separateGraphicsQueue(false), nextWakeup(std::chrono::system_clock::now() + std::chrono::seconds(1)) {
#ifdef __EMSCRIPTEN__
    unsigned int maxNumThreads = 2;
#else
    unsigned int maxNumThreads = DEFAULT_NUM_THREADS;
#endif
    threads.reserve(maxNumThreads + 1);
    for (std::size_t i = 0u; i < maxNumThreads; ++i) {
        threads.emplace_back(makeSchedulerThread(i, TaskPriority::NORMAL));
    }
    threads.emplace_back(makeDelayedTasksThread());
}

void ThreadPoolSchedulerImpl::addTask(const std::shared_ptr<TaskInterface> & task) {
    assert(task);
    auto const &config = task->getConfig();
    if (config.delay != 0) {
        std::lock_guard<std::mutex> lock(delayedTasksMutex);
        delayedTasks.push_back({task,  std::chrono::system_clock::now() + std::chrono::milliseconds(config.delay)});
        if (!paused) {
            delayedTasksCv.notify_one();
        }
    } else {
        addTaskIgnoringDelay(task);
    }
}

void ThreadPoolSchedulerImpl::addTaskIgnoringDelay(const std::shared_ptr<TaskInterface> & task) {
    auto const &config = task->getConfig();

    if (separateGraphicsQueue && config.executionEnvironment == ExecutionEnvironment::GRAPHICS) {
        std::lock_guard<std::mutex> lock(graphicsMutex);
        graphicsQueue.push_back(task);
        if (auto strongCallback = graphicsCallbacks.lock()) {
            strongCallback->requestGraphicsTaskExecution();
        }
    } else {
        std::lock_guard<std::mutex> lock(defaultMutex);
        defaultQueues[static_cast<size_t>(config.priority)].push_back(task);
        if (!paused) {
            defaultCv.notify_one();
        }
    }
}

void ThreadPoolSchedulerImpl::addTasks(const std::vector<std::shared_ptr<TaskInterface>> & tasks) {
    for (auto const &task : tasks) {
        addTask(task);
    }
}

void ThreadPoolSchedulerImpl::removeTask(const std::string & id) {
    {
        std::lock_guard<std::mutex> lock(defaultMutex);
        for (auto &queue : defaultQueues) {
            auto it = std::find_if(queue.begin(), queue.end(),
                                   [&](const std::shared_ptr<TaskInterface> &task) { return task->getConfig().id == id; });
            if (it != queue.end()) {
                queue.erase(it);
                return;
            }
        }
    }
    if (separateGraphicsQueue) {
        std::lock_guard<std::mutex> lock(graphicsMutex);
        auto it = std::find_if(graphicsQueue.begin(), graphicsQueue.end(),
                               [&](const std::shared_ptr<TaskInterface> &task) { return task->getConfig().id == id; });
        if (it != graphicsQueue.end()) {
            graphicsQueue.erase(it);
            return;
        }
    }
}

void ThreadPoolSchedulerImpl::clear() {
    {
        std::lock_guard<std::mutex> lock(defaultMutex);
        for (auto &queue : defaultQueues) queue.clear();
    }
    {
        std::lock_guard<std::mutex> lock(graphicsMutex);
        graphicsQueue.clear();
    }
}

void ThreadPoolSchedulerImpl::pause() {
    paused = true;
}

void ThreadPoolSchedulerImpl::resume() {
    paused = false;
    defaultCv.notify_all();
    delayedTasksCv.notify_all();
}


void ThreadPoolSchedulerImpl::destroy() {
    terminated = true;

    {
        std::lock_guard<std::mutex> lock(graphicsMutex);
        graphicsQueue.clear();
    }
    {
        std::lock_guard<std::mutex> lock(defaultMutex);
        for (auto &queue : defaultQueues) queue.clear();
    }
    {
        std::unique_lock<std::mutex> lock(delayedTasksMutex);
        nextWakeup = std::chrono::system_clock::now();
    }

    defaultCv.notify_all();
    delayedTasksCv.notify_all();

    for (auto& thread : threads) {
        if (std::this_thread::get_id() != thread.get_id()) {
            thread.join();
        }
    }
}

std::thread ThreadPoolSchedulerImpl::makeSchedulerThread(size_t index, TaskPriority priority) {
    return std::thread([this, index, priority] {
        ThreadPoolSchedulerImpl::setCurrentThreadName(std::string{"MapSDK_"} + std::to_string(index) + "_" + std::string(toString(priority)));
        ThreadPoolSchedulerImpl::setCurrentThreadBackgroundPriority();
        bool runningAtForegroundPriority = false;

        while (true) {
            std::unique_lock<std::mutex> lock(defaultMutex);

            defaultCv.wait(lock, [this] { return !defaultQueuesEmpty() || terminated; });

            if (terminated) {
                return;
            }
            if (paused) {
                continue;
            }

            while (!defaultQueuesEmpty() && !paused) {
                auto task = popNextDefaultTask();
                lock.unlock();
                if (task) {
                    const bool wantsForeground =
                        task->getConfig().priority == TaskPriority::HIGH && !isLowPowerModeEnabled();
                    if (wantsForeground != runningAtForegroundPriority) {
                        wantsForeground ? setCurrentThreadForegroundPriority() : setCurrentThreadBackgroundPriority();
                        runningAtForegroundPriority = wantsForeground;
                    }
                    task->run();
                }
                lock.lock();
            }
        }
    });
}

bool ThreadPoolSchedulerImpl::hasSeparateGraphicsInvocation() {
    return separateGraphicsQueue;
}

bool ThreadPoolSchedulerImpl::runGraphicsTasks() {
    bool noTasksLeft;
    auto start = std::chrono::steady_clock::now();
    int i;
    for (i = 1; i <= MAX_NUM_GRAPHICS_TASKS; i++) {
        {
            if (terminated) {
                return false;
            }
            std::unique_lock<std::mutex> lock(graphicsMutex);
            if (graphicsQueue.empty()) {
                noTasksLeft = true;
                break;
            } else {
                auto task = std::move(graphicsQueue.front());
                graphicsQueue.pop_front();
                lock.unlock();
                if (task) task->run();
                noTasksLeft = graphicsQueue.empty();
            }
        }
        const auto elapsedMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        const auto estimatedNextTaskMs = elapsedMs / i;
        if (elapsedMs + estimatedNextTaskMs >= MAX_TIME_GRAPHICS_TASKS_MS) {
            {
                if (terminated) {
                    return false;
                }
                std::unique_lock<std::mutex> lock(graphicsMutex);
                noTasksLeft = graphicsQueue.empty();
            }
            break;
        }
    }
    return !noTasksLeft && !terminated;
}

std::thread ThreadPoolSchedulerImpl::makeDelayedTasksThread() {
    return std::thread([this] {
        ThreadPoolSchedulerImpl::setCurrentThreadName(std::string{"MapSDK_delayed_tasks"});

        while (true) {
            std::unique_lock<std::mutex> lock(delayedTasksMutex);
            delayedTasksCv.wait_until(lock, nextWakeup);

            if (terminated) {
                return;
            }

            auto now = std::chrono::system_clock::now();
            nextWakeup = TimeStamp::max();

            if (paused) {
                continue;
            }

            for (auto it = delayedTasks.begin(); it != delayedTasks.end() && !paused;) {
                // lets schedule this task
                if(it->second <= now) {
                    addTaskIgnoringDelay(it->first);
                    it = delayedTasks.erase(it);
                } else {
                    nextWakeup = std::min(nextWakeup, it->second);
                    it++;
                }
            }
        }
    });
}

void ThreadPoolSchedulerImpl::setSchedulerGraphicsTaskCallbacks(const /*not-null*/ std::shared_ptr<SchedulerGraphicsTaskCallbacks> & callbacks) {
    graphicsCallbacks = callbacks;
    separateGraphicsQueue = callbacks != nullptr;
}
 
