#pragma once

#include "runtime.hpp"

#include <set>

namespace lucid {

// Folders that somebody wants to hear about, used by the loop thread of one Runtime only.
class Watches {
public:
    using Emit = std::function<void(Event)>;

    // Many changes of one file come as one, this long after the first.
    static constexpr std::uint64_t kDelayMs = 10;
    // More names than this at once are reported as one unknown change.
    static constexpr std::size_t kMaxNames = 4096;

    Watches(uv_loop_t *loop, Emit emit);
    ~Watches();
    Watches(const Watches &) = delete;
    Watches &operator=(const Watches &) = delete;

    // Full paths of folders. Answers: any number of Change, Close as soon as one of them is gone or can't be watched.
    void start(Id id, const std::vector<std::string> &folders);
    bool stop(Id id);

private:
    struct Folder;
    struct Watch;

    void change(Watch *watch, const char *name);
    void report(Watch *watch);
    void finish(Watch *watch, std::string error);

    uv_loop_t *loop_;
    Emit emit_;
    std::unordered_map<Id, std::unique_ptr<Watch>> watches_;
};

}  // namespace lucid
