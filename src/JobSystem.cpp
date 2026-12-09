#include "JobSystem.h"

JobSystem::JobSystem(unsigned threadCount) {
    if (threadCount == 0) threadCount = 1;
    for (unsigned i = 0; i < threadCount; ++i) threads_.emplace_back([this] { workerLoop(); });
}

JobSystem::~JobSystem() { shutdown(); }

void JobSystem::shutdown() {
    {
        std::lock_guard lock(mutex_);
        stopping_ = true;
        queue_.clear();
    }
    wake_.notify_all();
    for (std::thread& t : threads_)
        if (t.joinable()) t.join();
    threads_.clear();
}

void JobSystem::submit(std::function<void()> job) {
    {
        std::lock_guard lock(mutex_);
        queue_.push_back(std::move(job));
    }
    wake_.notify_one();
}

void JobSystem::workerLoop() {
    for (;;) {
        std::function<void()> job;
        {
            std::unique_lock lock(mutex_);
            wake_.wait(lock, [this] { return stopping_ || !queue_.empty(); });
            if (stopping_) return;
            job = std::move(queue_.front());
            queue_.pop_front();
        }
        job();
    }
}
