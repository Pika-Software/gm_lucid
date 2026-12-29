#pragma once

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

namespace lucid {

// Starts a thread that never gets signals: the handlers of the game must run in the threads of the game, and a socket whose
// peer went away must not end the process with SIGPIPE ( the threads that libuv starts from ours inherit it ).
std::thread quiet_thread(std::function<void()> body);

// Threads for work that would stop the game. Separate from the pool of libuv, where a long job would hold up DNS.
class Workers {
public:
    // Set when nobody waits for the result anymore, long jobs look at it.
    using Stop = std::atomic<bool>;
    using Job = std::function<void(const Stop &stop)>;

    // `limit` 0: what the processor allows. With `finish` the end waits for all jobs, else what did not start is dropped.
    explicit Workers(std::size_t limit = 0, bool finish = false);
    ~Workers();
    Workers(const Workers &) = delete;
    Workers &operator=(const Workers &) = delete;

    // Threads start when they are needed. Throws std::system_error if there is none and none can start.
    void run(Job job);

private:
    void work();

    const std::size_t limit_;
    const bool finish_;
    std::mutex mutex_;
    std::condition_variable wake_;
    std::deque<Job> jobs_;
    std::vector<std::thread> threads_;
    std::size_t idle_ = 0;
    Stop stop_{false};
};

}  // namespace lucid
