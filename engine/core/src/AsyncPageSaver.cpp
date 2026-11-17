#include "whale/terrain/AsyncPageSaver.h"

#include <algorithm>
#include <utility>

namespace whale::terrain {

AsyncPageSaver::AsyncPageSaver(PageProvider& provider, u32 max_pending)
    : provider_(provider), max_pending_(std::max(1u, max_pending)) {
    worker_ = std::make_unique<std::thread>([this] { worker_loop(); });
}

AsyncPageSaver::~AsyncPageSaver() {
    {
        std::lock_guard lock(mutex_);
        stopping_ = true;
    }
    work_cv_.notify_all();
    if (worker_ != nullptr && worker_->joinable()) {
        worker_->join();
    }
}

bool AsyncPageSaver::enqueue(const PageKey& key, std::span<const u8> bytes) {
    SaveJob job;
    job.key = key;
    job.bytes.assign(bytes.begin(), bytes.end());
    {
        std::lock_guard lock(mutex_);
        if (stopping_ || jobs_.size() + active_ >= max_pending_) {
            ++stats_.dropped;
            return false;
        }
        jobs_.push_back(std::move(job));
        ++stats_.queued;
    }
    work_cv_.notify_one();
    return true;
}

u32 AsyncPageSaver::drain(PageSaveCompletion* out, u32 limit) {
    if (out == nullptr || limit == 0u) {
        return 0u;
    }
    std::lock_guard lock(mutex_);
    u32 count = 0;
    while (count < limit && !completions_.empty()) {
        out[count++] = completions_.front();
        completions_.pop_front();
    }
    return count;
}

void AsyncPageSaver::wait_idle() {
    std::unique_lock lock(mutex_);
    idle_cv_.wait(lock, [this] { return jobs_.empty() && active_ == 0u; });
}

PageSaveStats AsyncPageSaver::stats() const {
    std::lock_guard lock(mutex_);
    PageSaveStats result = stats_;
    result.pending = static_cast<u32>(jobs_.size() + active_);
    return result;
}

void AsyncPageSaver::worker_loop() {
    for (;;) {
        SaveJob job;
        {
            std::unique_lock lock(mutex_);
            work_cv_.wait(lock, [this] { return stopping_ || !jobs_.empty(); });
            if (stopping_ && jobs_.empty()) {
                return;
            }
            job = std::move(jobs_.front());
            jobs_.pop_front();
            ++active_;
        }
        const bool written = provider_.write_page(job.key, job.bytes);
        {
            std::lock_guard lock(mutex_);
            --active_;
            if (written) {
                ++stats_.completed;
            } else {
                ++stats_.failed;
            }
            completions_.push_back(PageSaveCompletion{job.key, written});
            if (jobs_.empty() && active_ == 0u) {
                idle_cv_.notify_all();
            }
        }
    }
}

} // namespace whale::terrain
