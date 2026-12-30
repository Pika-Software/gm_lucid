#include "runtime.hpp"

#include "net.hpp"
#include "server.hpp"
#include "udp.hpp"
#include "watch.hpp"

#include "http.hpp"
#include "text.hpp"

#if !defined(_WIN32)
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#endif

#include <cerrno>
#include <cstdio>
#include <cstring>

#include <chrono>
#include <future>
#include <system_error>
#include <tuple>
#include <utility>

namespace lucid {

struct Runtime::Socket {
    enum class State : std::uint8_t { Listening, Connecting, Open, Lingering, Closed };

    union {
        uv_stream_t stream;
        uv_tcp_t tcp;
        uv_pipe_t pipe;
    };
    bool local = false;  // `pipe`
    uv_timer_t timer{};
    uv_connect_t connecting{};
    uv_shutdown_t shutdown{};
    int handles = 0;

    Runtime *runtime = nullptr;
    Id id = 0;
    State state = State::Open;
    std::shared_ptr<Link> link;

    bool ended = false;     // the peer sent everything
    bool flushed = false;   // our side is shut down
    std::size_t queued = static_cast<std::size_t>(-1);  // lingering: unsent bytes at the last look

    // listener
    Id server = 0;          // connection: its listener
    std::size_t limit = 0;
    std::size_t clients = 0;

    // connecting
    std::vector<sockaddr_storage> addresses;
    std::size_t next_address = 0;
    bool retrying = false;  // the handle closes to be opened again for the next address
    std::string last_error;

    Socket() : stream() {}
    static void accept(uv_stream_t *stream, int status) {
        auto *server = static_cast<Socket *>(stream->data);
        server->runtime->on_connection(server, status);
    }
};

namespace {

// Whether this is a socket that nobody listens at any more.
bool is_left_over([[maybe_unused]] const std::string &path) {
#if defined(_WIN32)
    return false;  // named pipes end with their program
#else
    struct stat entry{};
    if (lstat(path.c_str(), &entry) != 0 || !S_ISSOCK(entry.st_mode)) return false;
    sockaddr_un address{};
    if (path.size() >= sizeof(address.sun_path)) return false;
    address.sun_family = AF_UNIX;
    std::memcpy(address.sun_path, path.data(), path.size());
    // of the wrong kind: a program that listens is another error and does not notice
    const int probe = socket(AF_UNIX, SOCK_DGRAM, 0);
    if (probe < 0) return false;
    fcntl(probe, F_SETFD, FD_CLOEXEC);
    const bool refused = ::connect(probe, reinterpret_cast<const sockaddr *>(&address), sizeof(address)) != 0 && errno == ECONNREFUSED;
    ::close(probe);
    return refused;
#endif
}

struct Write {
    uv_write_t request{};
    std::string data;
    std::shared_ptr<Link> link;
};

}  // namespace

Runtime::Runtime() : read_buffer_(64 * 1024) {
    if (const int status = uv_loop_init(&loop_); status != 0) {
        error_ = "event loop: " + describe(status);
        return;
    }
    wake_.data = this;
    if (const int status = uv_async_init(&loop_, &wake_, [](uv_async_t *handle) {
            static_cast<Runtime *>(handle->data)->run_tasks();
        });
        status != 0) {
        error_ = "event loop: " + describe(status);
        uv_loop_close(&loop_);
        return;
    }

    // libuv writes without MSG_NOSIGNAL and the game does not ignore SIGPIPE: a peer that goes away would kill the process
    try {
        thread_ = quiet_thread([this] { uv_run(&loop_, UV_RUN_DEFAULT); });
        loop_ready_ = true;
    } catch (const std::system_error &failure) {
        error_ = std::string("event loop thread: ") + failure.what();
    }

    if (!loop_ready_) {
        uv_close(reinterpret_cast<uv_handle_t *>(&wake_), nullptr);
        uv_run(&loop_, UV_RUN_DEFAULT);
        uv_loop_close(&loop_);
    }
}

Runtime::~Runtime() {
    scenes_.clear();
    while (!lights_.empty()) close_light(lights_.begin()->first);  // ends its jobs
    workers_.reset();  // jobs emit events, the loop still has to be there
    file_workers_.reset();  // everything is written
    if (!loop_ready_) return;
    post([this] { stop_loop(); });
    thread_.join();
    uv_loop_close(&loop_);
}

void Runtime::stop_loop() {
    resolver_.reset();  // its threads look at `stopping_`
    stopping_ = true;
    std::vector<Socket *> open;
    for (const auto &entry : sockets_) open.push_back(entry.second);
    for (Socket *socket : open) finish(socket, {});
    http_.reset();
    server_.reset();
    watches_.reset();
    udp_.reset();
    uv_close(reinterpret_cast<uv_handle_t *>(&wake_), nullptr);
}

void Runtime::post(Task task) {
    {
        std::lock_guard<std::mutex> lock(tasks_mutex_);
        tasks_.push_back(std::move(task));
    }
    uv_async_send(&wake_);
}

void Runtime::run_tasks() {
    std::vector<Task> tasks;
    {
        std::lock_guard<std::mutex> lock(tasks_mutex_);
        tasks.swap(tasks_);
    }
    for (Task &task : tasks) task();
}

void Runtime::emit(Event event) {
    if (stopping_) return;
    std::lock_guard<std::mutex> lock(events_mutex_);
    events_.push_back(std::move(event));
    event_count_.store(events_.size(), std::memory_order_release);
}

std::optional<Event> Runtime::poll() {
    // called every tick, usually with nothing to do
    while (event_count_.load(std::memory_order_acquire) != 0) {
        Event event;
        {
            std::lock_guard<std::mutex> lock(events_mutex_);
            event = std::move(events_.front());
            events_.pop_front();
            event_count_.store(events_.size(), std::memory_order_release);
        }

        if (event.type == Event::Type::Close || event.type == Event::Type::Result) {
            results_ -= event.held;
            lookups_.erase(event.id);
            if (known_.erase(event.id) == 0) continue;
            if (event.shape != nullptr && !keep_shape(event.id, event.shape)) {
                event.shape = nullptr;
                event.failed = true;
                event.data = "physics: too many shapes";
            }
            on_audio(event);
            return event;
        }
        if (event.type == Event::Type::Accept) {
            if (usable(event.id) == nullptr) {  // the listener was closed meanwhile
                const Id peer = event.peer;
                post([this, peer] { end_socket(peer, true); });
                continue;
            }
            known_.emplace(event.peer, Known{event.link, true});
            return event;
        }
        if (event.type == Event::Type::Request) {
            if (usable(event.id) == nullptr) {  // the server was closed meanwhile
                post([this, peer = event.peer] { end_socket(peer, true); });
                continue;
            }
            Known known{event.link};
            known.asks = true;
            known.socket = event.request->socket;
            known_.emplace(event.peer, std::move(known));
            return event;
        }
        if (event.type == Event::Type::Data || event.type == Event::Type::Message || event.type == Event::Type::Datagram) {
            const std::size_t size = event.weight();
            const std::size_t left = event.link->unread.fetch_sub(size) - size;
            if (left <= kMaxUnread / 2 && event.link->paused.exchange(false)) {
                const Id id = event.id;
                post([this, id] {
                    if (http_ != nullptr && http_->resume(id)) return;
                    if (server_ != nullptr && server_->resume(id)) return;
                    if (Socket *socket = find(id)) start_reading(socket);
                });
            }
        }
        if (usable(event.id) == nullptr) continue;
        // 101 is only answered to a WebSocket
        if (event.type == Event::Type::Connect || (event.type == Event::Type::Response && event.port == 101)) known_[event.id].open = true;
        return event;
    }
    return std::nullopt;
}

// --- calls of the Lua thread

ListenResult Runtime::listen(ListenOptions options) {
    // binding is quick, the caller wants to know at once if the port is taken
    std::promise<ListenResult> promise;
    auto future = promise.get_future();
    const Id id = next_id_++;
    auto link = std::make_shared<Link>();

    post([this, id, link, options = std::move(options), &promise] {
        ListenResult result;
        sockaddr_storage address{};
        int status = to_address(options.host, options.port, address);
        Socket *socket = nullptr;
        if (status == 0) {
            socket = open_socket(id, link);
            socket->state = Socket::State::Listening;
            socket->limit = options.limit;
            status = uv_tcp_bind(&socket->tcp, reinterpret_cast<const sockaddr *>(&address), 0);
        }
        if (status == 0) {
            status = uv_listen(&socket->stream, options.backlog, Socket::accept);
        }
        if (status == 0) {
            sockaddr_storage bound{};
            int size = sizeof(bound);
            uv_tcp_getsockname(&socket->tcp, reinterpret_cast<sockaddr *>(&bound), &size);
            result.id = id;
            result.port = from_address(bound).second;
        } else {
            result.error = describe(status);
            if (socket != nullptr) finish(socket, {});
        }
        promise.set_value(std::move(result));
    });

    ListenResult result = future.get();
    if (result.id != 0) known_.emplace(id, Known{std::move(link)});
    return result;
}

ListenResult Runtime::listen_unix(const std::string &path, std::size_t limit) {
    ListenResult result;
    const std::string name = local_name(path, true, result.error);
    if (!result.error.empty()) return result;
    std::promise<ListenResult> promise;
    auto future = promise.get_future();
    const Id id = next_id_++;
    auto link = std::make_shared<Link>();
    post([this, id, link, limit, &name, &promise] {
        ListenResult opened;
        // somebody who ended without closing left the file
        if (is_left_over(name)) std::remove(name.c_str());
        Socket *socket = open_socket(id, link, true);
        socket->state = Socket::State::Listening;
        socket->limit = limit;
        int status = uv_pipe_bind2(&socket->pipe, name.data(), name.size(), UV_PIPE_NO_TRUNCATE);
        if (status == 0) status = uv_listen(&socket->stream, 128, Socket::accept);
        if (status == 0) {
            opened.id = id;
        } else {
            opened.error = describe(status);
            finish(socket, {});
        }
        promise.set_value(std::move(opened));
    });
    result = future.get();
    if (result.id != 0) known_.emplace(id, Known{std::move(link)});
    return result;
}

Id Runtime::connect_unix(const std::string &path, std::uint64_t timeout_ms) {
    std::string error;
    std::string name = local_name(path, false, error);
    const Id id = next_id_++;
    auto link = std::make_shared<Link>();
    known_.emplace(id, Known{link});
    post([this, id, link, timeout_ms, name = std::move(name), error = std::move(error)] {
        Socket *socket = open_socket(id, link, true);
        socket->state = Socket::State::Connecting;
        if (!error.empty()) {
            finish(socket, error);
            return;
        }
        uv_timer_start(&socket->timer, [](uv_timer_t *timer) {
            auto *late = static_cast<Socket *>(timer->data);
            late->runtime->finish(late, describe(UV_ETIMEDOUT));
        }, timeout_ms, 0);
        const int status = uv_pipe_connect2(&socket->connecting, &socket->pipe, name.data(), name.size(), UV_PIPE_NO_TRUNCATE, [](uv_connect_t *request, int code) {
            auto *owner = static_cast<Socket *>(request->handle->data);
            if (owner->state != Socket::State::Connecting) return;
            if (code != 0) owner->runtime->finish(owner, describe(code));
            else owner->runtime->connected(owner);
        });
        if (status != 0) finish(socket, describe(status));
    });
    return id;
}

std::string Runtime::local_name(const std::string &path, bool listens, std::string &error) const {
    if (files_ == nullptr) {
        error = "there is no game folder";
        return {};
    }
    error = listens ? files::check_write(path, scope_) : files::check_read(path, scope_);
    if (!error.empty()) return {};
#if defined(_WIN32)
    // libuv has named pipes there, they are not files
    return "\\\\.\\pipe\\garrysmod\\" + lower_text(path);
#else
    std::string name = listens ? files_->create_path(path) : files_->find(path).value_or("");
    if (name.empty()) error = listens ? "no such folder" : "no such socket";
    else if (name.size() > 100) error = "the path is too long for a socket";
    return name;
#endif
}

Id Runtime::connect(std::string host, int port, std::uint64_t timeout_ms) {
    const Id id = next_id_++;
    auto link = std::make_shared<Link>();
    known_.emplace(id, Known{link});

    post([this, id, link, host = std::move(host), port, timeout_ms] {
        Socket *socket = open_socket(id, link);
        socket->state = Socket::State::Connecting;
        uv_timer_start(&socket->timer, [](uv_timer_t *timer) {
            auto *late = static_cast<Socket *>(timer->data);
            late->runtime->finish(late, describe(UV_ETIMEDOUT));
        }, timeout_ms, 0);

        sockaddr_storage address{};
        if (to_address(host, port, address) == 0) {
            socket->addresses.push_back(address);
            connect_next(socket, {});
            return;
        }

        resolver().lookup(host, port, 0, false, [this, id](dns::Reply reply) {
            // on a thread of the resolver
            post([this, id, found = std::move(reply)]() mutable {
                // the socket can be closed while the name was looked up
                Socket *waiting = find(id);
                if (waiting == nullptr || waiting->state != Socket::State::Connecting) return;
                waiting->addresses = std::move(found.addresses);
                connect_next(waiting, std::move(found.error));
            });
        });
    });
    return id;
}

bool Runtime::send(Id id, std::string data) {
    const Known *known = usable(id);
    if (known == nullptr || !known->open) return false;
    if (data.empty()) return true;

    known->link->unsent += data.size();
    post([this, id, link = known->link, data = std::move(data)]() mutable {
        Socket *socket = find(id);
        if (socket == nullptr || socket->state != Socket::State::Open) {
            link->unsent -= data.size();
            return;
        }
        auto *write = new Write;
        write->request.data = write;
        write->data = std::move(data);
        write->link = std::move(link);
        const uv_buf_t buffer = uv_buf_init(write->data.data(), static_cast<unsigned int>(write->data.size()));
        const int status = uv_write(&write->request, &socket->stream, &buffer, 1, [](uv_write_t *request, int code) {
            std::unique_ptr<Write> done(static_cast<Write *>(request->data));
            done->link->unsent -= done->data.size();
            auto *owner = static_cast<Socket *>(request->handle->data);
            if (code != 0 && code != UV_ECANCELED) owner->runtime->finish(owner, describe(code));
        });
        if (status != 0) {
            write->link->unsent -= write->data.size();
            delete write;
            finish(socket, describe(status));
        }
    });
    return true;
}

bool Runtime::close(Id id, bool abort) {
    if (usable(id) == nullptr) return false;
    if (scenes_.contains(id)) return close_audio(id);
    if (members_.contains(id)) {
        // a trace is over soon anyway
        if (audio::Engine *engine = find_audio(Part::Voice, id)) engine->stop(id, 0);
        return true;
    }
    known_[id].closing = true;
    post([this, id, abort] { end_socket(id, abort); });
    return true;
}

std::optional<std::size_t> Runtime::unsent(Id id) const {
    const Known *known = usable(id);
    if (known == nullptr || known->link == nullptr) return std::nullopt;
    return known->link->unsent.load();
}

Id Runtime::request(HttpRequest request) {
    if (limits_.network) request.restricted = true;
    const Id id = next_id_++;
    auto link = std::make_shared<Link>();
    Known &known = known_.emplace(id, Known{link}).first->second;
    if (request.stream) known.upload = request.body_size.value_or(UINT64_MAX);
    post([this, id, link, request = std::move(request)]() mutable {
        if (stopping_) return;
        if (http_ == nullptr) http_ = std::make_unique<Http>(&loop_, [this](Event event) { emit(std::move(event)); });
        http_->start(id, std::move(request), std::move(link));
    });
    return id;
}

bool Runtime::send_body(Id id, std::string data) {
    if (usable(id) == nullptr) return false;
    Known &known = known_[id];
    if (!known.upload || *known.upload < data.size()) return false;
    if (data.empty()) return true;
    *known.upload -= data.size();
    known.link->unsent += data.size();
    post([this, id, link = known.link, data = std::move(data)]() mutable {
        const std::size_t size = data.size();
        if (server_ != nullptr && server_->send_body(id, data)) return;
        if (http_ == nullptr || !http_->send_body(id, std::move(data))) link->unsent -= size;
    });
    return true;
}

bool Runtime::end_body(Id id) {
    if (usable(id) == nullptr || !known_[id].upload) return false;
    known_[id].upload.reset();
    post([this, id] {
        if (server_ != nullptr && server_->end_body(id)) return;
        if (http_ != nullptr) http_->end_body(id);
    });
    return true;
}

bool Runtime::pause(Id id, bool on) {
    const Known *known = usable(id);
    if (known == nullptr || known->link == nullptr) return false;
    if (known->link->held.exchange(on) && !on) {
        post([this, id] {
            if (server_ != nullptr && server_->resume(id)) return;
            if (http_ != nullptr) http_->resume(id);
        });
    }
    return true;
}

bool Runtime::send_message(Id id, std::string data, bool binary) {
    const Known *known = usable(id);
    if (known == nullptr || !known->open) return false;
    known->link->unsent += data.size();
    post([this, id, binary, link = known->link, data = std::move(data)]() mutable {
        // what is not sent any more is not counted either
        const std::size_t size = data.size();
        if (server_ != nullptr && server_->send(id, data, binary)) return;
        if (http_ == nullptr || !http_->send(id, std::move(data), binary)) link->unsent -= size;
    });
    return true;
}

bool Runtime::close_socket(Id id, int code, std::string reason) {
    const Known *known = usable(id);
    if (known == nullptr || !known->open) return false;
    post([this, id, code, reason = std::move(reason)] {
        if (server_ != nullptr && server_->close(id, code, reason)) return;
        if (http_ != nullptr) http_->close(id, code, reason);
    });
    return true;
}

ListenResult Runtime::serve(ServeOptions options) {
    std::promise<ListenResult> promise;
    auto future = promise.get_future();
    const Id id = next_id_++;
    post([this, id, options = std::move(options), &promise] {
        if (server_ == nullptr) server_ = std::make_unique<HttpServer>(&loop_, [this](Event event) { emit(std::move(event)); }, [this] { return next_id_++; });
        ListenResult result;
        if (const int status = server_->listen(id, options, result.port); status == 0) result.id = id;
        else result.error = describe(status);
        promise.set_value(std::move(result));
    });
    ListenResult result = future.get();
    if (result.id != 0) known_.emplace(id, Known{});
    return result;
}

void Runtime::configure(Id id, ServeOptions options) {
    post([this, id, options = std::move(options)] {
        if (server_ != nullptr) server_->configure(id, options);
    });
}

bool Runtime::respond(Id id, Response response) {
    if (usable(id) == nullptr || !known_[id].asks) return false;
    Known &known = known_[id];
    known.asks = false;
    if (!response.body) known.upload = response.size.value_or(UINT64_MAX);
    post([this, id, response = std::move(response)]() mutable { server_->respond(id, std::move(response)); });
    return true;
}

bool Runtime::accept(Id id, Response response, bool compression, std::uint64_t max_size) {
    if (usable(id) == nullptr || !known_[id].asks || !known_[id].socket) return false;
    Known &known = known_[id];
    known.asks = false;
    known.open = true;
    post([this, id, compression, max_size, response = std::move(response)]() mutable { server_->accept(id, std::move(response), compression, max_size); });
    return true;
}

// also a job without any data costs something
constexpr std::size_t kJobSize = 16 * 1024;

bool Runtime::fits(std::size_t input) const {
    const std::size_t used = waiting_.load() + results_.load();
    // one job is always possible, else a large one would wait forever
    return used == 0 || (used < limits_.memory && input + kJobSize <= limits_.memory - used);
}

Id Runtime::start(std::size_t input, std::function<void(Event &event, const Workers::Stop &stop)> body) {
    if (workers_ == nullptr) workers_ = std::make_unique<Workers>();
    const Id id = next_id_++;
    const std::size_t size = input + kJobSize;
    waiting_ += size;
    try {
        workers_->run([this, id, size, body = std::move(body)](const Workers::Stop &stop) {
            // small input can have a large output: wait until Lua took what is there
            while (results_.load() >= limits_.memory && !stop.load()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            Event event{Event::Type::Result};
            event.id = id;
            body(event, stop);
            event.held = event.data.size() + (event.sound == nullptr ? 0 : event.sound->size()) + (event.shape == nullptr ? 0 : event.shape->size()) + kJobSize;
            results_ += event.held;
            waiting_ -= size;
            emit(std::move(event));
        });
    } catch (...) {
        waiting_ -= size;
        throw;
    }
    known_.emplace(id, Known{});
    return id;
}

Id Runtime::run(codec::Job job, std::string_view data, std::string_view extra) {
    if (!fits(data.size() + extra.size())) return 0;
    // std::function wants to copy, the strings are too large for that
    struct Input {
        codec::Job job;
        std::string data, extra;
    };
    auto input = std::make_shared<Input>(Input{job, std::string(data), std::string(extra)});
    return start(data.size() + extra.size(), [input = std::move(input)](Event &event, const Workers::Stop &stop) {
        input->job.data = input->data;
        input->job.extra = input->extra;
        input->job.stop = &stop;
        codec::Result result = codec::process(input->job);
        event.failed = !result.error.empty();
        event.data = std::move(event.failed ? result.error : result.output);
        event.consumed = result.consumed;
    });
}

Id Runtime::run_crypto(const crypto::Job &job) {
    // what the job will need counts as well: many small requests could take all memory
    const double needs = job.operation->memory(job.values);
    const std::size_t size = job.input.size() + (needs <= static_cast<double>(limits_.crypto_memory) ? static_cast<std::size_t>(needs) : 0);
    if (!fits(size)) return 0;
    struct Input {
        crypto::Job job;
        std::string data;
        Input(const crypto::Job &from) : job(from), data(from.input) {}
        ~Input() { crypto::wipe(data.data(), data.size()); }
        Input(const Input &) = delete;
        Input &operator=(const Input &) = delete;
    };
    auto input = std::make_shared<Input>(job);
    input->job.input = input->data;
    input->job.memory = limits_.crypto_memory;
    input->job.time_ms = limits_.crypto_time_ms;
    return start(size, [input = std::move(input)](Event &event, const Workers::Stop &stop) {
        input->job.stop = &stop;
        crypto::Result result = crypto::process(input->job);
        event.status = result.status;
        event.data = std::move(result.output);
    });
}

namespace {

template <typename Job>
void run_numbers(Event &event, const Job &job, int (*body)(const Job &, double *)) {
    static thread_local std::vector<double> numbers(noise::kMost);
    const int count = body(job, numbers.data());
    event.failed = count < 0;
    if (event.failed) event.data = count == noise::kTooFar ? "too far" : "broken";
    else event.data.assign(reinterpret_cast<const char *>(numbers.data()), static_cast<std::size_t>(count) * sizeof(double));
}

}  // namespace

Id Runtime::run_noise(const noise::Grid &grid) {
    if (!fits(0)) return 0;
    return start(0, [grid](Event &event, const Workers::Stop &) { run_numbers(event, grid, noise::fill); });
}

Id Runtime::run_noise(const noise::Points &points) {
    if (!fits(0)) return 0;
    return start(0, [points](Event &event, const Workers::Stop &) { run_numbers(event, points, noise::scatter); });
}

Id Runtime::run_image(std::string_view data, std::string_view options) {
    if (!fits(data.size() + options.size())) return 0;
    struct Input {
        std::string data, options;
    };
    auto input = std::make_shared<Input>(Input{std::string(data), std::string(options)});
    return start(data.size() + options.size(), [this, input = std::move(input)](Event &event, const Workers::Stop &stop) {
        image::Job job{input->data, input->options};
        job.limit = std::min(job.limit, limits_.output);
        job.stop = &stop;
        image::Result result = image::convert(job);
        event.failed = !result.error.empty();
        event.data = std::move(event.failed ? result.error : result.output);
    });
}

Id Runtime::run_shader(std::string_view request) {
    if (!fits(request.size())) return 0;
    return start(request.size(), [request = std::make_shared<std::string>(request)](Event &event, const Workers::Stop &stop) {
        shader::Result result = shader::compile(*request, stop);
        event.failed = result.failed;
        event.data = std::move(result.failed ? result.messages : result.output);
        if (!result.failed) event.messages = std::move(result.messages);
    });
}

void Runtime::set_root(std::string root, files::Scope scope) {
    root_ = std::move(root);
    scope_ = scope;
    files_ = std::make_unique<files::Files>(root_, scope);
}

files::Reply Runtime::file(const files::Request &request) { return files_->run(request, files_->enter(request)); }

Id Runtime::start_file(files::Request request) {
    // These threads can't wait for poll() like the others: the Lua thread itself waits for them if it wants the same file.
    // So what a read will bring is counted before.
    std::size_t input = request.data.size();
    if (request.operation == files::Operation::Read && limits_.memory != Limits{}.memory) input += files_->expected(request);
    if (!fits(input)) return 0;
    const std::size_t size = input + kJobSize;
    if (file_workers_ == nullptr) file_workers_ = std::make_unique<Workers>(2, true);
    const Id id = next_id_++;
    const auto turn = files_->enter(request);
    const auto shared = std::make_shared<files::Request>(std::move(request));
    waiting_ += size;
    try {
        file_workers_->run([this, id, turn, size, shared](const Workers::Stop &stop) {
            files::Reply reply = files_->run(*shared, turn, &stop);
            Event event{Event::Type::Result};
            event.id = id;
            event.failed = !reply.error.empty();
            event.data = std::move(event.failed ? reply.error : reply.data);
            event.consumed = static_cast<std::size_t>(reply.size);
            event.held = event.data.size() + kJobSize;
            results_ += event.held;
            waiting_ -= size;
            emit(std::move(event));
        });
    } catch (...) {
        files_->give_up(turn);
        waiting_ -= size;
        throw;
    }
    known_.emplace(id, Known{});
    return id;
}

Id Runtime::watch(const std::vector<std::string> &folders) {
    const Id id = next_id_++;
    known_.emplace(id, Known{});
    post([this, id, folders] {
        if (stopping_) return;
        std::vector<std::string> found;
        std::string error;
        for (const std::string &folder : folders) {
            if (error = files::check_path(folder); !error.empty()) break;
            if (auto path = files_->find(folder)) found.push_back(std::move(*path));
        }
        if (error.empty() && found.empty()) error = "no such folder";
        if (!error.empty()) {
            Event event{Event::Type::Close};
            event.id = id;
            event.data = error;
            emit(std::move(event));
            return;
        }
        if (watches_ == nullptr) watches_ = std::make_unique<Watches>(&loop_, [this](Event event) { emit(std::move(event)); });
        watches_->start(id, found);
    });
    return id;
}

const Runtime::Known *Runtime::usable(Id id) const {
    const auto found = known_.find(id);
    return found == known_.end() || found->second.closing ? nullptr : &found->second;
}

// --- loop thread

Runtime::Socket *Runtime::open_socket(Id id, std::shared_ptr<Link> link, bool local) {
    auto *socket = new Socket;
    socket->runtime = this;
    socket->id = id;
    socket->link = std::move(link);
    socket->local = local;
    socket->timer.data = socket;
    if (local) uv_pipe_init(&loop_, &socket->pipe, 0);
    else uv_tcp_init(&loop_, &socket->tcp);
    socket->stream.data = socket;
    uv_timer_init(&loop_, &socket->timer);
    sockets_.emplace(id, socket);
    return socket;
}

Runtime::Socket *Runtime::find(Id id) {
    const auto found = sockets_.find(id);
    return found == sockets_.end() ? nullptr : found->second;
}

void Runtime::on_connection(Socket *server, int status) {
    // a failed accept ( out of descriptors ) concerns one connection, the listener stays
    if (status != 0) return;

    const Id id = next_id_++;
    Socket *socket = open_socket(id, std::make_shared<Link>(), server->local);
    if (uv_accept(&server->stream, &socket->stream) != 0 ||
        server->clients >= server->limit) {
        finish(socket, {});
        return;
    }

    server->clients += 1;
    socket->server = server->id;
    if (!socket->local) uv_tcp_nodelay(&socket->tcp, 1);

    auto [address, port] = socket->local ? std::pair<std::string, int>() : peer_of(&socket->tcp);
    Event event{Event::Type::Accept};
    event.id = server->id;
    event.peer = id;
    event.port = port;
    event.data = std::move(address);
    event.link = socket->link;
    emit(std::move(event));
    start_reading(socket);
}

void Runtime::start_reading(Socket *socket) {
    if (socket->ended || (socket->state != Socket::State::Open && socket->state != Socket::State::Lingering)) return;
    uv_read_start(&socket->stream, [](uv_handle_t *handle, std::size_t, uv_buf_t *buffer) {
        // reads are handled one after another, so all sockets share one buffer
        auto &shared = static_cast<Socket *>(handle->data)->runtime->read_buffer_;
        *buffer = uv_buf_init(shared.data(), static_cast<unsigned int>(shared.size()));
    }, [](uv_stream_t *stream, ssize_t size, const uv_buf_t *buffer) {
        auto *owner = static_cast<Socket *>(stream->data);
        owner->runtime->on_read(owner, size, buffer);
    });
}

void Runtime::on_read(Socket *socket, ssize_t size, const uv_buf_t *buffer) {
    if (size == 0) return;
    const bool lingering = socket->state == Socket::State::Lingering;

    if (size == UV_EOF) {
        socket->ended = true;
        uv_read_stop(&socket->stream);
        if (lingering) {
            try_finish_linger(socket);
        } else {
            Event event{Event::Type::End};
            event.id = socket->id;
            emit(std::move(event));
        }
        return;
    }
    if (size < 0) {
        finish(socket, lingering ? std::string() : describe(static_cast<int>(size)));
        return;
    }
    if (lingering) return;

    Event event{Event::Type::Data};
    event.id = socket->id;
    event.data.assign(buffer->base, static_cast<std::size_t>(size));
    event.link = socket->link;

    // A sender faster than Lua must wait. Pause before the event is visible: poll() resumes only what it sees paused.
    const std::size_t unread = socket->link->unread.fetch_add(static_cast<std::size_t>(size)) + static_cast<std::size_t>(size);
    if (unread >= kMaxUnread) {
        uv_read_stop(&socket->stream);
        socket->link->paused = true;
    }
    emit(std::move(event));
}

void Runtime::connect_next(Socket *socket, std::string error) {
    if (socket->next_address >= socket->addresses.size()) {
        finish(socket, std::move(error));
        return;
    }

    if (socket->next_address != 0 && !socket->retrying) {
        // a handle can't connect twice, open it again
        socket->retrying = true;
        socket->last_error = std::move(error);
        uv_close(reinterpret_cast<uv_handle_t *>(&socket->stream), [](uv_handle_t *handle) {
            auto *closed = static_cast<Socket *>(handle->data);
            Runtime *runtime = closed->runtime;
            if (closed->state == Socket::State::Closed) {  // finish() ran while the handle closed
                closed->retrying = false;
                if (--closed->handles == 0) delete closed;
                return;
            }
            uv_tcp_init(&runtime->loop_, &closed->tcp);
            runtime->connect_next(closed, std::move(closed->last_error));
        });
        return;
    }
    socket->retrying = false;

    const sockaddr_storage &address = socket->addresses[socket->next_address++];
    const int status = uv_tcp_connect(&socket->connecting, &socket->tcp, reinterpret_cast<const sockaddr *>(&address), [](uv_connect_t *request, int code) {
        auto *owner = static_cast<Socket *>(request->handle->data);
        if (owner->state != Socket::State::Connecting) return;  // closed meanwhile
        if (code != 0) {
            owner->runtime->connect_next(owner, describe(code));
            return;
        }
        owner->runtime->connected(owner);
    });
    if (status != 0) connect_next(socket, describe(status));
}

void Runtime::connected(Socket *socket) {
    uv_timer_stop(&socket->timer);
    socket->state = Socket::State::Open;
    Event event{Event::Type::Connect};
    event.id = socket->id;
    if (!socket->local) {
        uv_tcp_nodelay(&socket->tcp, 1);
        std::tie(event.data, event.port) = peer_of(&socket->tcp);
    }
    emit(std::move(event));
    start_reading(socket);
}

void Runtime::end_socket(Id id, bool abort) {
    if (http_ != nullptr && http_->cancel(id)) return;
    if (server_ != nullptr && server_->cancel(id)) return;
    if (watches_ != nullptr && watches_->stop(id)) return;
    if (udp_ != nullptr && udp_->stop(id)) return;
    Socket *socket = find(id);
    if (socket == nullptr || socket->state == Socket::State::Lingering) return;
    if (abort || socket->state != Socket::State::Open) {
        finish(socket, {});
        return;
    }

    // Closing with unread input would reset the connection and the peer could lose the answer: send everything, tell the
    // peer that we are done, then read and drop until it closes too or the time is over.
    socket->state = Socket::State::Lingering;
    socket->shutdown.data = socket;
    const int status = uv_shutdown(&socket->shutdown, &socket->stream, [](uv_shutdown_t *request, int code) {
        auto *owner = static_cast<Socket *>(request->data);
        if (code == UV_ECANCELED) return;
        owner->flushed = true;
        owner->runtime->try_finish_linger(owner);
    });
    if (status != 0) {
        finish(socket, {});
        return;
    }
    start_reading(socket);
    uv_timer_start(&socket->timer, [](uv_timer_t *timer) {
        auto *late = static_cast<Socket *>(timer->data);
        // a slow peer that still takes data gets more time
        const std::size_t queued = uv_stream_get_write_queue_size(&late->stream);
        if (!late->flushed && queued != 0 && queued < late->queued) {
            late->queued = queued;
            return;
        }
        late->runtime->finish(late, {});
    }, kLingerMs, kLingerMs);
}

void Runtime::try_finish_linger(Socket *socket) {
    if (socket->state == Socket::State::Lingering && socket->flushed && socket->ended) finish(socket, {});
}

void Runtime::finish(Socket *socket, std::string error) {
    if (socket->state == Socket::State::Closed) return;
    socket->state = Socket::State::Closed;
    sockets_.erase(socket->id);

    if (socket->server != 0) {
        if (Socket *server = find(socket->server)) server->clients -= 1;
    }
    Event event{Event::Type::Close};
    event.id = socket->id;
    event.data = std::move(error);
    emit(std::move(event));

    const auto closed = [](uv_handle_t *handle) {
        auto *owner = static_cast<Socket *>(handle->data);
        if (--owner->handles == 0) delete owner;
    };
    socket->handles = 2;
    uv_close(reinterpret_cast<uv_handle_t *>(&socket->timer), closed);
    // while retrying the handle already closes, its callback counts it
    if (!socket->retrying) uv_close(reinterpret_cast<uv_handle_t *>(&socket->stream), closed);
}

}  // namespace lucid
