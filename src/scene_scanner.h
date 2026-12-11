#pragma once
#include <atomic>
#include <memory>
#include <stdexcept>
#include <thread>
#include "game_reader.h"

namespace rainbow {
class SceneScanner {
    HANDLE stop_ = nullptr;
    std::thread worker_;
    std::atomic<float> distance_{200.0f};
    std::shared_ptr<const Scene> latest_ = std::make_shared<Scene>();
public:
    SceneScanner() = default;
    SceneScanner(const SceneScanner&) = delete;
    SceneScanner& operator=(const SceneScanner&) = delete;
    ~SceneScanner() { Stop(); }
    void SetDistance(float value) { distance_.store(value,std::memory_order_relaxed); }
    std::shared_ptr<const Scene> Latest() const {
        return std::atomic_load_explicit(&latest_,std::memory_order_acquire);
    }
    void Start() {
        if (worker_.joinable()) return;
        stop_=CreateEventW(nullptr,TRUE,FALSE,nullptr);
        if (!stop_) throw std::runtime_error("Scanner stop event unavailable");
        try {
            worker_=std::thread([this] {
                GameReader reader;
                uint64_t sequence=0;
                while (WaitForSingleObject(stop_,0)!=WAIT_OBJECT_0) {
                    const auto startedAt=GetTickCount64();
                    auto scene=std::make_shared<Scene>();
                    try {
                        *scene=reader.Capture(distance_.load(std::memory_order_relaxed));
                    } catch (const std::exception&) {
                        scene->valid=false;
                        scene->state="读取失败，下一轮重试";
                    }
                    scene->capturedAt=startedAt;
                    scene->sequence=++sequence;
                    std::shared_ptr<const Scene> published=std::move(scene);
                    std::atomic_store_explicit(&latest_,std::move(published),std::memory_order_release);
                    if (WaitForSingleObject(stop_,8)==WAIT_OBJECT_0) break;
                }
            });
        } catch (...) {
            CloseHandle(stop_);stop_=nullptr;throw;
        }
    }
    void Stop() {
        if (stop_) SetEvent(stop_);
        if (worker_.joinable()) worker_.join();
        if (stop_) { CloseHandle(stop_);stop_=nullptr; }
    }
};
inline bool SceneIsFresh(const Scene& scene,uint64_t now) {
    return scene.sequence>0 && now>=scene.capturedAt && now-scene.capturedAt<=250;
}
}
