#include "effects/custom_image_loader.hpp"
#include <exception>
#include <system_error>
#include <utility>

namespace glowbox {
CustomImageLoader::CustomImageLoader(std::function<void()> changed, Build build)
    : changed_(std::move(changed)), build_(build) {}

CustomImageLoader::~CustomImageLoader() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stopping_ = true;
    }
    wake_.notify_one();
    if (worker_.joinable()) worker_.join();
}

void CustomImageLoader::queue_locked() {
    if (!worker_.joinable()) {
        try {
            worker_ = std::thread(&CustomImageLoader::run, this);
        } catch (const std::system_error &) {
            failed_ = true;
            return;
        }
    }
    pending_ = true;
    wake_.notify_one();
}

void CustomImageLoader::select(bool enabled, int mode, const std::string &file, const std::string &folder,
                               bool symbol_materials) {
    const std::string &path = mode == 1 ? folder : file;
    const int selected = enabled && !path.empty() ? mode : -1;
    std::lock_guard<std::mutex> lock(mutex_);
    const bool wants_symbols = selected >= 0 && symbol_materials;
    if (selected == mode_ && (selected < 0 || (path == path_ && wants_symbols == symbol_materials_))) return;
    ++selection_;
    mode_ = selected;
    path_ = selected < 0 ? std::string{} : path;
    symbol_materials_ = wants_symbols;
    atlas_.reset();
    failed_ = false;
    pending_ = false;
    if (selected >= 0) queue_locked();
}

void CustomImageLoader::poll() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (mode_ >= 0 && !loading_ && !pending_) queue_locked();
}

std::shared_ptr<const CustomImageAtlasData> CustomImageLoader::snapshot() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return atlas_;
}

std::string CustomImageLoader::error() const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (failed_) return "Could not load images. Check the selected files.";
    return atlas_ ? atlas_->error : std::string{};
}

void CustomImageLoader::run() {
    std::unique_lock<std::mutex> lock(mutex_);
    while (true) {
        wake_.wait(lock, [&] { return stopping_ || pending_; });
        if (stopping_) return;
        pending_ = false;
        loading_ = true;
        const auto selection = selection_;
        const auto revision = revision_ + 1;
        const auto previous = atlas_;
        const bool symbol_materials = symbol_materials_;
        bool failed = false;
        std::shared_ptr<CustomImageAtlasData> result;
        try {
            const int mode = mode_;
            const auto path = path_;
            lock.unlock();
            const std::string empty;
            const auto &file = mode == 0 ? path : empty;
            const auto &folder = mode == 1 ? path : empty;
            if (!previous || previous->signature != compute_custom_image_signature(mode, file, folder) ||
                (previous->valid() &&
                 ((symbol_materials && previous->symbol_material_pixels.empty()) ||
                  (!symbol_materials && !previous->symbol_material_pixels.empty())))) {
                if (build_ == static_cast<Build>(&build_custom_image_atlas))
                    result = build_custom_image_atlas_with_symbols(mode, file, folder, revision, symbol_materials, [this, selection] {
                        std::lock_guard<std::mutex> guard(mutex_);
                        return stopping_ || selection != selection_;
                    });
                else
                    result = build_(mode, file, folder, revision);
            }
        } catch (const std::exception &) {
            failed = true;
        }
        if (!lock.owns_lock()) lock.lock();
        loading_ = false;
        if (stopping_) return;
        if (selection != selection_) continue;
        const bool notify = result || failed != failed_;
        failed_ = failed;
        if (result) {
            atlas_ = std::move(result);
            revision_ = revision;
        }
        if (notify) {
            lock.unlock();
            changed_();
            lock.lock();
        }
    }
}
}
