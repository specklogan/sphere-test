#pragma once

#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

// Fixed-size worker pool. Jobs still queued at destruction are dropped; running ones finish first.
class JobSystem {
public:
    explicit JobSystem(unsigned threadCount);
    ~JobSystem();
    // Drops queued jobs, waits for running ones and joins the workers. Idempotent; the destructor calls it.
    void shutdown();
    JobSystem(const JobSystem&) = delete;
    JobSystem& operator=(const JobSystem&) = delete;

    void submit(std::function<void()> job);
    unsigned threadCount() const { return static_cast<unsigned>(threads_.size()); }

private:
    void workerLoop();

    std::mutex mutex_;
    std::condition_variable wake_;
    std::deque<std::function<void()>> queue_;
    bool stopping_ = false;
    std::vector<std::thread> threads_;
};
