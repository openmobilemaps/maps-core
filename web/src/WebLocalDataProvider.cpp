#include "WebLocalDataProviderInterface.h"
#include "WebLocalDataProvider.h"
#include "Tiled2dMapVectorLayerLocalDataProviderInterface.h"
#include "SchedulerInterface.h"
#include "LambdaTask.h"
#include "TaskConfig.h"

#include <emscripten/threading.h>

#include <memory>
#include <stdexcept>


class WebLocalDataProviderWrapper : public Tiled2dMapVectorLayerLocalDataProviderInterface {
public:
    WebLocalDataProviderWrapper(std::shared_ptr<WebLocalDataProviderInterface> impl, std::shared_ptr<SchedulerInterface> scheduler)
    : impl(impl)
    , scheduler(scheduler)
    {}

    virtual std::optional<std::string> getStyleJson() override {
        if (pthread_self() == emscripten_main_runtime_thread_id()) {
            return impl->getStyleJson();
        } else {
            std::shared_ptr<SchedulerInterface> scheduler = this->scheduler.lock();
            if (!scheduler) {
                return std::nullopt;
            }
            auto promise = std::make_shared<djinni::Promise<std::optional<std::string>>>();
            auto future = promise->getFuture();
            scheduler->addTask(std::make_shared<LambdaTask>(
                TaskConfig("WebLocalDataProviderWrapper_getJsonOnMainThread", 0, TaskPriority::NORMAL, ExecutionEnvironment::GRAPHICS),
                [impl = this->impl, promise] mutable {
                    promise->setValue(impl->getStyleJson());
                }));
            return future.get();
        }
    };

    virtual ::djinni::Future<::TextureLoaderResult> loadSpriteAsync(const std::string & spriteId, const std::string & url, int32_t scale) override {
        return callAsyncOnMainThread<TextureLoaderResult>([impl = this->impl, spriteId, url, scale]() { return impl->loadSpriteAsync(spriteId, url, scale); });
    }

    virtual ::djinni::Future<::DataLoaderResult> loadSpriteJsonAsync(const std::string & spriteId, const std::string & url, int32_t scale) override {
        return callAsyncOnMainThread<DataLoaderResult>([impl = this->impl, spriteId, url, scale]() { return impl->loadSpriteJsonAsync(spriteId, url, scale); });
    }

    virtual ::djinni::Future<::DataLoaderResult> loadGeojson(const std::string & sourceName, const std::string & url) override {
        return callAsyncOnMainThread<DataLoaderResult>([impl = this->impl, sourceName, url]() { return impl->loadGeojson(sourceName, url); });
    }

    template <typename T, typename Fun> ::djinni::Future<T> callAsyncOnMainThread(Fun fun) {
        auto promise = std::make_shared<djinni::Promise<T>>();
        
        std::shared_ptr<SchedulerInterface> scheduler = this->scheduler.lock();
        if (!scheduler) {
            return promise->reject(std::runtime_error("no scheduler"));
        }
        auto future = promise->getFuture();
        scheduler->addTask(std::make_shared<LambdaTask>(
            TaskConfig("WebLocalDataProviderWrapper_callAsyncOnMainThread", 0, TaskPriority::NORMAL, ExecutionEnvironment::GRAPHICS),
            [fun, promise] {
                auto intermediateFuture = fun();
                intermediateFuture.then([promise](auto result) {
                    promise->setValue(result.get());
                });
            }));
        return future;
    }
    
private:
    std::shared_ptr<WebLocalDataProviderInterface> impl;
    std::weak_ptr<SchedulerInterface> scheduler;
};

/*not-null*/ std::shared_ptr<::Tiled2dMapVectorLayerLocalDataProviderInterface> WebLocalDataProvider::asLocalDataProviderInterface(const /*not-null*/ std::shared_ptr<WebLocalDataProviderInterface> & localDataProvider, const /*not-null*/ std::shared_ptr<::SchedulerInterface> & scheduler) {
    return std::make_shared<WebLocalDataProviderWrapper>(localDataProvider, scheduler);
}
