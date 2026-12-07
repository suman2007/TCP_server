#pragma once

#include <condition_variable>
#include <deque>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <vector>

namespace tcp {

// Fixed number of worker threads pulling tasks from a queue.
// If max_queue is non-zero, try_post() refuses tasks once that many are waiting.
class ThreadPool {
public:
    explicit ThreadPool(std::size_t threads, std::size_t max_queue = 0);
    ~ThreadPool();

    ThreadPool(const ThreadPool&) = delete;
    ThreadPool& operator=(const ThreadPool&) = delete;

    // Returns false if the queue is full or the pool has been shut down.
    bool try_post(std::function<void()> task);

    // Like try_post(), but returns a future and throws if the task can't be queued.
    template <class F, class... Args>
    auto submit(F f, Args... args) -> std::future<decltype(f(args...))> {
        using R = decltype(f(args...));
        auto task = std::make_shared<std::packaged_task<R()>>(
            [f, args...]() mutable { return f(args...); });
        std::future<R> result = task->get_future();
        if (!try_post([task] { (*task)(); }))
            throw std::runtime_error("thread pool is stopped or full");
        return result;
    }

    // Finishes the tasks already queued, then joins the threads. Safe to call twice.
    void shutdown();

    std::size_t thread_count() const { return workers_.size(); }
    std::size_t pending() const;

private:
    void worker_loop();

    std::vector<std::thread> workers_;
    std::deque<std::function<void()>> queue_;
    mutable std::mutex mutex_;
    std::condition_variable cv_;
    std::size_t max_queue_;
    bool stopping_ = false;
};

}  // namespace tcp
