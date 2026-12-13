// ep::ThreadPool: a fixed set of worker threads and an optionally bounded task queue.
//
// - submit() returns a std::future; an exception thrown by the task is rethrown by future.get().
// - A bounded queue (max_queued > 0) gives backpressure: submit() waits for room, try_submit()
//   returns std::nullopt instead, so memory use stays bounded under overload.
// - shutdown() (also run by the destructor) stops accepting work, finishes everything already
//   queued, and joins the workers. Submitting after shutdown throws.
#pragma once

#include <condition_variable>
#include <cstddef>
#include <deque>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

namespace ep {

class ThreadPool {
public:
    explicit ThreadPool(std::size_t threads, std::size_t max_queued = 0) : max_queued_(max_queued) {
        if (threads == 0) {
            throw std::invalid_argument("ThreadPool needs at least one thread");
        }
        workers_.reserve(threads);
        for (std::size_t i = 0; i < threads; ++i) {
            workers_.emplace_back([this] { run(); });
        }
    }

    ThreadPool(const ThreadPool&) = delete;
    ThreadPool& operator=(const ThreadPool&) = delete;

    ~ThreadPool() { shutdown(); }

    template <typename F, typename... Args>
    auto submit(F&& f, Args&&... args) -> std::future<std::invoke_result_t<F, Args...>> {
        auto [task, future] = package(std::forward<F>(f), std::forward<Args>(args)...);
        {
            std::unique_lock lock(mutex_);
            not_full_.wait(lock, [this] { return stopping_ || !full(); });
            if (stopping_) {
                throw std::runtime_error("ThreadPool: submit after shutdown");
            }
            queue_.push_back(std::move(task));
        }
        not_empty_.notify_one();
        return std::move(future);
    }

    // Like submit(), but returns std::nullopt instead of waiting when the queue is full.
    template <typename F, typename... Args>
    auto try_submit(F&& f, Args&&... args) -> std::optional<std::future<std::invoke_result_t<F, Args...>>> {
        auto [task, future] = package(std::forward<F>(f), std::forward<Args>(args)...);
        {
            std::lock_guard lock(mutex_);
            if (stopping_) {
                throw std::runtime_error("ThreadPool: submit after shutdown");
            }
            if (full()) {
                return std::nullopt;
            }
            queue_.push_back(std::move(task));
        }
        not_empty_.notify_one();
        return std::move(future);
    }

    // Finishes queued tasks, then joins the workers. Safe to call more than once.
    void shutdown() {
        {
            std::lock_guard lock(mutex_);
            if (stopping_ && workers_.empty()) {
                return;
            }
            stopping_ = true;
        }
        not_empty_.notify_all();
        not_full_.notify_all();
        for (auto& worker : workers_) {
            if (worker.joinable()) {
                worker.join();
            }
        }
        workers_.clear();
    }

    std::size_t pending() const {
        std::lock_guard lock(mutex_);
        return queue_.size();
    }

private:
    template <typename F, typename... Args>
    static auto package(F&& f, Args&&... args) {
        using R = std::invoke_result_t<F, Args...>;
        // packaged_task is move-only and std::function needs a copyable target, hence shared_ptr.
        auto task = std::make_shared<std::packaged_task<R()>>(
            [fn = std::forward<F>(f), ... a = std::forward<Args>(args)]() mutable { return std::invoke(fn, a...); });
        std::future<R> future = task->get_future();
        return std::pair{std::function<void()>([task] { (*task)(); }), std::move(future)};
    }

    bool full() const { return max_queued_ != 0 && queue_.size() >= max_queued_; }

    void run() {
        for (;;) {
            std::function<void()> task;
            {
                std::unique_lock lock(mutex_);
                not_empty_.wait(lock, [this] { return stopping_ || !queue_.empty(); });
                if (queue_.empty()) {
                    return;                      // stopping and nothing left to do
                }
                task = std::move(queue_.front());
                queue_.pop_front();
            }
            not_full_.notify_one();
            task();                              // packaged_task stores any exception in the future
        }
    }

    const std::size_t max_queued_;
    mutable std::mutex mutex_;
    std::condition_variable not_empty_;
    std::condition_variable not_full_;
    std::deque<std::function<void()>> queue_;
    bool stopping_ = false;
    std::vector<std::thread> workers_;
};

}  // namespace ep
