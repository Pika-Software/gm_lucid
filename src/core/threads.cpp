#include "threads.hpp"

#include <algorithm>
#include <system_error>
#include <utility>

#if !defined(_WIN32)
#include <pthread.h>
#include <signal.h>
#endif

namespace lucid {

std::thread quiet_thread(std::function<void()> body) {
#if !defined(_WIN32)
    struct Blocked {
        sigset_t previous;
        Blocked() {
            sigset_t all;
            sigfillset(&all);
            pthread_sigmask(SIG_SETMASK, &all, &previous);
        }
        ~Blocked() { pthread_sigmask(SIG_SETMASK, &previous, nullptr); }
    } blocked;  // a new thread inherits the mask
#endif
    return std::thread(std::move(body));
}

// the game needs its main thread, its renderer and sounds
Workers::Workers(std::size_t limit, bool finish)
    : limit_(limit != 0 ? limit : std::clamp<std::size_t>(std::thread::hardware_concurrency(), 3, 6) - 2), finish_(finish) {}

Workers::~Workers() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stop_ = true;
        if (!finish_) jobs_.clear();
    }
    wake_.notify_all();
    for (std::thread &thread : threads_) thread.join();
}

void Workers::run(Job job) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (jobs_.size() >= idle_ && threads_.size() < limit_) {
        try {
            threads_.push_back(quiet_thread([this] { work(); }));
        } catch (const std::system_error &) {
            if (threads_.empty()) throw;
        }
    }
    jobs_.push_back(std::move(job));
    wake_.notify_one();
}

void Workers::work() {
    std::unique_lock<std::mutex> lock(mutex_);
    for (;;) {
        ++idle_;
        wake_.wait(lock, [this] { return stop_ || !jobs_.empty(); });
        --idle_;
        if (jobs_.empty()) return;
        {
            const Job job = std::move(jobs_.front());
            jobs_.pop_front();
            lock.unlock();
            job(stop_);
        }  // what the job holds is freed without the lock
        lock.lock();
    }
}

}  // namespace lucid
