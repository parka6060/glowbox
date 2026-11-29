#pragma once
#include "effects/custom_image_atlas.hpp"
#include <condition_variable>
#include <functional>
#include <mutex>
#include <thread>

namespace glowbox {
// One loader per Atmosphere source. Render and Move only borrow completed snapshots.
class CustomImageLoader {
public:
    using Build = decltype(&build_custom_image_atlas);
    explicit CustomImageLoader(std::function<void()> changed, Build build = build_custom_image_atlas);
    ~CustomImageLoader();
    void select(bool enabled, int mode, const std::string &file, const std::string &folder,
                bool symbol_materials = false);
    void poll();
    std::shared_ptr<const CustomImageAtlasData> snapshot() const;
    std::string error() const;

private:
    void queue_locked();
    void run();
    mutable std::mutex mutex_;
    std::condition_variable wake_;
    std::function<void()> changed_;
    Build build_;
    std::thread worker_;
    int mode_ = -1;
    std::string path_;
    bool symbol_materials_ = false;
    uint64_t selection_ = 0;
    uint64_t revision_ = 0;
    bool pending_ = false;
    bool loading_ = false;
    bool stopping_ = false;
    bool failed_ = false;
    std::shared_ptr<const CustomImageAtlasData> atlas_;
};
}
