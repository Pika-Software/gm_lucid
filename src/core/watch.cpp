#include "watch.hpp"

#include "files.hpp"

#include <array>

namespace lucid {
namespace {

template <typename Handle>
void drop(Handle *handle) {
    if (handle == nullptr) return;
    handle->data = nullptr;
    uv_close(reinterpret_cast<uv_handle_t *>(handle), [](uv_handle_t *closed) { delete reinterpret_cast<Handle *>(closed); });
}

// Tells one folder from another one with the same name. Linux uses numbers of files again, so the time of creation counts too.
// Windows does not, and Wine has a wrong time there.
using Identity = std::array<std::uint64_t, 4>;

Identity identity(const std::string &path) {
    uv_fs_t request;
    const int code = uv_fs_stat(nullptr, &request, path.c_str(), nullptr);
    const uv_stat_t &stat = request.statbuf;
    Identity found{stat.st_dev, stat.st_ino, 0, 0};
#if !defined(_WIN32)
    found[2] = static_cast<std::uint64_t>(stat.st_birthtim.tv_sec);
    found[3] = static_cast<std::uint64_t>(stat.st_birthtim.tv_nsec);
#endif
    uv_fs_req_cleanup(&request);
    return code == 0 ? found : Identity{};
}

}  // namespace

struct Watches::Folder {
    std::string path;
    Identity identity{};
    uv_fs_event_t *event = nullptr;
    ~Folder() { drop(event); }
};

struct Watches::Watch {
    Watches *owner = nullptr;
    Id id = 0;
    std::vector<std::unique_ptr<Folder>> folders;
    std::set<std::string> names;
    std::string error;
    bool lost = false;     // changes without a name
    bool waiting = false;  // for the timer
    uv_timer_t *timer = nullptr;
    ~Watch() { drop(timer); }
};

Watches::Watches(uv_loop_t *loop, Emit emit) : loop_(loop), emit_(std::move(emit)) {}

Watches::~Watches() = default;

void Watches::start(Id id, const std::vector<std::string> &folders) {
    auto owned = std::make_unique<Watch>();
    Watch *watch = owned.get();
    watch->owner = this;
    watch->id = id;
    watch->timer = new uv_timer_t;
    uv_timer_init(loop_, watch->timer);
    watch->timer->data = watch;
    watches_.emplace(id, std::move(owned));

    for (const std::string &path : folders) {
        auto folder = std::make_unique<Folder>();
        folder->path = path;
        folder->event = new uv_fs_event_t;
        uv_fs_event_init(loop_, folder->event);
        folder->event->data = watch;
        // first who it is: if it is replaced in between, the next change tells
        folder->identity = identity(path);
        const int code = uv_fs_event_start(folder->event, [](uv_fs_event_t *event, const char *name, int, int status) {
            auto *changed = static_cast<Watch *>(event->data);
            if (changed == nullptr) return;
            if (status < 0) changed->error = uv_strerror(status);
            changed->owner->change(changed, status < 0 ? nullptr : name);
        }, path.c_str(), 0);
        watch->folders.push_back(std::move(folder));
        if (code < 0) {
            finish(watch, uv_strerror(code));
            return;
        }
    }
}

bool Watches::stop(Id id) {
    const auto found = watches_.find(id);
    if (found == watches_.end()) return false;
    finish(found->second.get(), {});
    return true;
}

void Watches::change(Watch *watch, const char *name) {
    if (name == nullptr || *name == '\0') watch->lost = true;
    else if (files::is_temporary(name)) return;
    else watch->names.emplace(name);
    if (watch->names.size() > kMaxNames) {
        watch->names.clear();
        watch->lost = true;
    }
    if (watch->waiting) return;
    watch->waiting = true;
    uv_timer_start(watch->timer, [](uv_timer_t *timer) {
        if (timer->data != nullptr) static_cast<Watch *>(timer->data)->owner->report(static_cast<Watch *>(timer->data));
    }, kDelayMs, 0);
}

void Watches::report(Watch *watch) {
    watch->waiting = false;
    if (std::exchange(watch->lost, false)) watch->names.emplace();
    for (const std::string &name : std::exchange(watch->names, {})) {
        Event event{Event::Type::Change};
        event.id = watch->id;
        event.data = name;
        emit_(std::move(event));
    }
    if (!watch->error.empty()) {
        finish(watch, std::move(watch->error));
        return;
    }
    // a deleted folder is silent for ever, also if there is a new one with its name
    for (const auto &folder : watch->folders) {
        if (identity(folder->path) == folder->identity) continue;
        finish(watch, "the folder is gone");
        return;
    }
}

void Watches::finish(Watch *watch, std::string error) {
    Event event{Event::Type::Close};
    event.id = watch->id;
    event.data = std::move(error);
    watches_.erase(watch->id);
    emit_(std::move(event));
}

}  // namespace lucid
