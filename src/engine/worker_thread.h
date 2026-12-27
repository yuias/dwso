#ifndef DWSO_ENGINE_WORKER_THREAD_H_
#define DWSO_ENGINE_WORKER_THREAD_H_

#include <asio/associated_executor.hpp>
#include <asio/async_result.hpp>
#include <asio/awaitable.hpp>
#include <asio/executor_work_guard.hpp>
#include <asio/post.hpp>
#include <asio/use_awaitable.hpp>
#include <condition_variable>
#include <cstddef>
#include <deque>
#include <memory>
#include <type_traits>
#include <utility>

#include "base/mutex.h"
#include "base/thread.h"
#include "base/thread_check.h"

namespace dwso {

// A thread that runs one job after the other. The constructor, the destructor and the methods are used on the engine
// thread only.
//
// A job is a function object that owns all of its data, and that does not throw: an exception on the thread ends the
// program. It is destroyed on the thread.
//
// The destructor finishes the jobs that are queued and joins the thread. A coroutine that waits for one of them is
// resumed the next time its executor runs; if the execution context is destroyed without running again, the coroutine
// is destroyed with it. This object has to be destroyed before the execution context.
class WorkerThread {
public:
    // `stack_bytes` as for Thread.
    explicit WorkerThread(size_t stack_bytes = 0) : thread_(stack_bytes, [this] { work(); }) {}

    ~WorkerThread() {
        owner_.check();
        {
            const MutexLock lock(mutex_);
            stopping_ = true;
        }
        changed_.notify_one();
        thread_.join();
    }

    WorkerThread(const WorkerThread&) = delete;
    WorkerThread& operator=(const WorkerThread&) = delete;

    // Runs the job and resumes the coroutine with its result, on the executor of the coroutine, which does not run out
    // of work meanwhile. A job cannot be cancelled: the coroutine waits for it also then.
    template <class F>
    asio::awaitable<std::invoke_result_t<F&>> run(F job) {
        owner_.check();
        using Result = std::invoke_result_t<F&>;
        using Signature = typename Completion<Result>::Signature;
        co_return co_await asio::async_initiate<const asio::use_awaitable_t<>&, Signature>(
                [this](auto done, F moved) {
                    auto executor = asio::get_associated_executor(done);
                    this->add([job_to_run = std::move(moved), handler = std::move(done),
                               work = asio::make_work_guard(executor)]() mutable {
                        // The handler owns the coroutine, so it goes back to its thread and is not destroyed here.
                        if constexpr (std::is_void_v<Result>) {
                            job_to_run();
                            asio::post(work.get_executor(), std::move(handler));
                        } else {
                            asio::post(work.get_executor(),
                                       [done = std::move(handler), result = job_to_run()]() mutable {
                                           std::move(done)(std::move(result));
                                       });
                        }
                    });
                },
                asio::use_awaitable, std::move(job));
    }

    // Queues a job that nobody waits for.
    template <class F>
    void post(F job) {
        owner_.check();
        add(std::move(job));
    }

private:
    template <class Result>
    struct Completion {
        using Signature = void(Result);
    };

    struct Job {
        virtual ~Job() = default;
        virtual void run() noexcept = 0;
    };

    template <class F>
    struct JobOf final : Job {
        explicit JobOf(F function_to_call) : function(std::move(function_to_call)) {}
        void run() noexcept override { function(); }
        F function;
    };

    template <class F>
    void add(F function) {
        {
            const MutexLock lock(mutex_);
            jobs_.push_back(std::make_unique<JobOf<F>>(std::move(function)));
        }
        changed_.notify_one();
    }

    // On the thread itself.
    void work() {
        for (;;) {
            std::unique_ptr<Job> job;
            {
                const MutexLock lock(mutex_);
                while (jobs_.empty() && !stopping_) changed_.wait(mutex_);
                if (jobs_.empty()) return;
                job = std::move(jobs_.front());
                jobs_.pop_front();
            }
            job->run();
        }
    }

    Mutex mutex_;
    std::condition_variable_any changed_;
    std::deque<std::unique_ptr<Job>> jobs_ DWSO_GUARDED_BY(mutex_);
    bool stopping_ DWSO_GUARDED_BY(mutex_) = false;
    ThreadCheck owner_;
    Thread thread_;  // the last member, so that the others are there when it starts
};

template <>
struct WorkerThread::Completion<void> {
    using Signature = void();
};

}  // namespace dwso

#endif  // DWSO_ENGINE_WORKER_THREAD_H_
