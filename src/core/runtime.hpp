#pragma once

#include "audio.hpp"
#include "codec.hpp"
#include "crypto.hpp"
#include "dns.hpp"
#include "files.hpp"
#include "image.hpp"
#include "noise.hpp"
#include "physics.hpp"
#include "shader.hpp"
#include "threads.hpp"

#include <uv.h>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

// The core knows nothing about Lua. One Runtime belongs to one Lua state: the server and the menu can live in one process
// and share this library, so nothing here is global.
namespace lucid {

using Id = std::uint32_t;

// What both threads know about a socket. Everything else about it belongs to the loop thread.
struct Link {
    std::atomic<std::size_t> unread{0};  // received, not polled yet
    std::atomic<std::size_t> unsent{0};  // given to send(), not written yet
    std::atomic<bool> paused{false};     // reading stopped because of `unread`
    std::atomic<bool> held{false};       // Lua wants no more of an HTTP body for now
};

// A request that a server of ours got.
struct Incoming {
    std::string method, target;
    std::string headers;  // lines
    std::string body;
    std::string address, local_address;
    int port = 0, local_port = 0;
    bool socket = false;  // asks for a WebSocket, which Runtime::accept can open
};

// Its answer.
struct Response {
    int status = 200;
    std::vector<std::pair<std::string, std::string>> headers;
    std::optional<std::string> body;    // nothing: Runtime::send_body and end_body follow
    std::optional<std::uint64_t> size;  // of what follows then, sent in chunks if it is not known
};

struct ServeOptions {
    std::string host;
    int port = 0;
    std::size_t limit = 1024;              // open connections, idle ones make room for new ones
    std::size_t max_body = 8 * 1024 * 1024;
    std::size_t max_head = 64 * 1024;      // url and headers
    std::uint64_t header_timeout_ms = 15000;
    std::uint64_t body_timeout_ms = 30000;  // without any new byte
    std::uint64_t write_timeout_ms = 30000;  // the same for the answer
    std::uint64_t keep_alive_timeout_ms = 60000;
    std::uint64_t keep_alive_count = UINT64_MAX;  // requests of one connection
};

struct Event {
    enum class Type : std::uint8_t { Connect, Accept, Data, End, Close, Response, Result, Message, Change, Request, Ready, Datagram };

    Type type;
    Id id = 0;                   // Request: the server
    Id peer = 0;                 // Accept: id of the new connection, Request: its id
    int port = 0;                // Connect, Accept, Datagram, Response: status, Close of a WebSocket: code or 0
    std::string data{};          // Data: bytes, Connect / Accept: address, Close: error or empty, Response: header lines, Result: output or error, Change: name or empty,
                                 // Ready of a scene: name of the output
    std::shared_ptr<Link> link{};  // Accept, Data, Message
    std::string url{};           // Response: after redirects, Close of a WebSocket: reason
    std::string address{};       // Response: IP that answered, Datagram: of the sender
    bool failed = false;         // Result
    std::size_t consumed = 0;    // Result of codec
    std::optional<std::string> messages{};  // Result of a shader that compiled
    std::optional<int> status{};  // Result of crypto, `data` is empty if it is not 0
    std::shared_ptr<dns::Reply> dns{};  // Result of query_dns and lookup_dns
    audio::SoundPtr sound{};     // Result of decode_audio
    std::optional<audio::Trace> trace{};  // Result of trace_audio
    physics::ShapePtr shape{};   // Result of build_shape
    std::size_t held = 0;        // Result of a job: its share of Limits::memory
    bool binary = false;         // Message
    std::shared_ptr<Incoming> request{};  // Request

    // what it adds to Link::unread, also empty messages take memory
    std::size_t weight() const { return data.size() + (type == Type::Message || type == Type::Datagram ? 64 : 0); }
};

// One HTTP exchange. Answers: Response, any number of Data, Close ( without error: the body is complete ).
// Asks for a compressed body and decodes it, unless `headers` has an own Accept-Encoding or a Range.
struct HttpRequest {
    std::string url;
    std::string method = "GET";
    std::vector<std::pair<std::string, std::string>> headers;  // sent as given, nothing else identifies us
    std::optional<std::string> body;
    // The body comes later, by Runtime::send_body. Sent in chunks if `body_size` is not known before. No redirect with 307 or
    // 308 can be followed then: the body is gone.
    bool stream = false;
    std::optional<std::uint64_t> body_size;
    std::uint64_t timeout_ms = 0;  // everything together, 0 is no limit ( event streams )
    std::uint64_t connect_timeout_ms = 30000;
    int redirects = 0;             // how many are followed
    std::uint64_t max_size = 256 * 1024 * 1024;  // of the decoded body, 0 is no limit
    int ip_version = 0;            // 4, 6 or 0 for both
    std::vector<std::string> connect;  // "host:port:address:port", where to connect instead. Host header and TLS keep the name
    std::string dns;               // "address[:port],..." instead of the servers of the system
    std::string ca;                // PEM, only for the tests: Lua always gets the certificates of the system
    std::string proxy;             // the environment is never used
    bool http1 = false;            // never HTTP/2, which else is used if the server has it ( https only )
    bool public_only = false;      // refuses every address that is not on the public internet
    // Set by Limits::network: public addresses and a few ports of this computer and the home network ( is_local_port ),
    // DNS of the system, no proxy and no `connect`.
    bool restricted = false;
    // A WebSocket: ws:// or wss://, no method, body, timeout and redirects. `connect_timeout_ms` is for the whole handshake,
    // `max_size` for one message. Answers: Response ( 101 ), any number of Message, Close.
    bool websocket = false;
    bool compression = false;      // offers permessage-deflate
};

struct ListenOptions {
    std::string host;
    int port = 0;
    int backlog = 128;
    std::size_t limit = 1024;  // open connections, more are closed at once
};

struct UdpOptions {
    std::string host;
    int port = 0;
    bool reuse = false;      // others can have the same port, for multicast
    bool broadcast = false;  // sending to broadcast addresses is allowed
    std::vector<std::string> groups;  // multicast addresses
};

struct ListenResult {
    Id id = 0;
    int port = 0;
    std::string error;
};

// For a client: any server can run Lua there. The defaults are no limits.
struct Limits {
    std::size_t output = static_cast<std::size_t>(-1);  // the most that one job may decode, whatever Lua asks for
    std::size_t memory = static_cast<std::size_t>(-1);  // jobs that wait and results that nobody polled yet
    std::uint32_t dictionary = static_cast<std::uint32_t>(-1);  // of the LZMA encoder, it takes 11 times as much memory
    std::uint64_t crypto_memory = std::uint64_t{2} << 30;  // the most that Argon2 or scrypt may take
    std::uint64_t crypto_time_ms = 0;                      // and for how long, 0 is no limit
    bool network = false;  // makes every request HttpRequest::restricted, DNS without own servers and without addresses at home
    std::size_t lookups = 65536;  // DNS questions without an answer
    // Sounds: scenes at once with their voices, traces that run, meshes, triangles and bytes of decoded sounds.
    std::size_t scenes = 64, voices = 65536, traces = 1u << 20, meshes = 1u << 20;
    std::size_t triangles = static_cast<std::size_t>(-1), sounds = static_cast<std::size_t>(-1);
    // Physics: worlds at once, bodies that all of them can have together, bytes of shapes that are in use.
    std::size_t worlds = 64, bodies = 1u << 19, shapes = static_cast<std::size_t>(-1);
    std::size_t lights = 16;  // scenes for baked light
};

class Http;
class HttpServer;
class Watches;
class Udp;

class Runtime {
public:
    static constexpr std::size_t kMaxUnread = 4 * 1024 * 1024;
    static constexpr std::uint64_t kLingerMs = 2000;
    static constexpr int kStuckLooks = 5;  // each kLingerMs: Windows tells about sent data only every few hundred KiB

    Runtime();
    ~Runtime();
    Runtime(const Runtime &) = delete;
    Runtime &operator=(const Runtime &) = delete;

    // Everything below is called by the thread of the Lua state only.

    const std::string &error() const { return error_; }

    // Before anything else.
    void set_limits(const Limits &limits) { limits_ = limits; }
    const Limits &limits() const { return limits_; }

    ListenResult listen(ListenOptions options);
    Id connect(std::string host, int port, std::uint64_t timeout_ms);
    // Sockets with a path in the game folder, on Windows a named pipe with that name. The path of a listener has to be one that
    // can be written, connect() takes every one that can be read. All other functions and events are the ones of TCP.
    ListenResult listen_unix(const std::string &path, std::size_t limit);
    Id connect_unix(const std::string &path, std::uint64_t timeout_ms);
    // `false` if the socket is not connected ( yet ) or closing.
    bool send(Id id, std::string data);
    // Sends what is queued, then closes. `abort` drops it. Both are answered by one Close event.
    // Also ends scenes and voices.
    bool close(Id id, bool abort);
    std::optional<std::size_t> unsent(Id id) const;

    // `close` cancels.
    Id request(HttpRequest request);
    // Of a request with `stream`, from the start on. `false` if it ended or this is more than `body_size`.
    bool send_body(Id id, std::string data);
    bool end_body(Id id);
    // Stops reading the body until `pause` is false. A bit more can still come.
    bool pause(Id id, bool on);
    // Of a WebSocket, `false` if it is not open. Messages still come until the Close event.
    bool send_message(Id id, std::string data, bool binary);
    bool close_socket(Id id, int code, std::string reason);

    // An HTTP server: every request is a Request event and ends with a Close event. `close` stops it, requests that run go on.
    ListenResult serve(ServeOptions options);
    void configure(Id id, ServeOptions options);
    // Once for every request, `false` if it is gone or was answered. Then send_body(), end_body(), unsent() and close() work.
    bool respond(Id id, Response response);
    // Turns the request into a WebSocket: Message events, send_message() and close_socket(). `false` also if it did not ask for one.
    bool accept(Id id, Response response, bool compression, std::uint64_t max_size);

    // UDP: Datagram events, `close` ends it.
    static constexpr std::size_t kMaxDatagram = 65507;
    ListenResult open_udp(UdpOptions options);
    // `address` is an IP. `false` if the socket is gone, the data too long or too much waits already.
    bool send_to(Id id, const std::string &address, int port, std::string data);

    // DNS, answered by one Result event. 0 if there are too many. `servers` like in HttpRequest::dns.
    Id query_dns(std::string name, int type, std::string servers);
    Id lookup_dns(std::string host, int family);

    // Runs the job on another thread, answered by one Result event. The views of `job` are not used, but the strings.
    // Throws std::system_error if there is no thread. 0 if Limits::memory is used up: poll, then try again.
    Id run(codec::Job job, std::string_view data, std::string_view extra);
    // Of crypto::Job only the operation, the input and the values are used.
    Id run_crypto(const crypto::Job &job);
    // `options` is the JSON of image::Job.
    Id run_image(std::string_view data, std::string_view options);
    Id run_shader(std::string_view request);
    // The result has the numbers as doubles.
    Id run_noise(const noise::Grid &grid);
    Id run_noise(const noise::Points &points);

    // Nothing if the module is not in a game.
    bool has_files() const { return !root_.empty(); }
    // Before anything else.
    void set_root(std::string root, files::Scope scope = files::Scope::WriteData);
    files::Scope scope() const { return scope_; }
    // Right now, after what was started before on the same files.
    files::Reply file(const files::Request &request);
    // On another thread, answered by one Result event. 0 like run().
    Id start_file(files::Request request);
    // Paths like the ones of files, those that do not exist are skipped. `close` ends it.
    Id watch(const std::vector<std::string> &folders);

    // A scene for sounds: a Ready event, then a Close event if it fails or after close_audio(). 0 if there are too many.
    Id open_audio(const audio::Settings &settings);
    // Its voices, traces and meshes end with it, those with events by a Close event.
    bool close_audio(Id scene);
    // Answered by one Result event, after that its id is the sound. 0 like run().
    Id decode_audio(std::string_view data);
    // `data` of the job is copied. Answered by one Result event with the file. 0 like run().
    Id encode_audio(audio::EncodeJob job);
    const audio::Sound *find_sound(Id sound) const;
    // A sound of interleaved samples in this byte order, usable at once. 0 if there is no memory left for sounds.
    Id create_sound(std::string_view samples, std::uint32_t rate, std::uint32_t channels);
    // Voices that play it go on.
    bool free_sound(Id sound);
    // A voice, a Close event tells its end. 0 if there are too many or no such sound or scene.
    Id play_audio(Id scene, Id sound, const audio::VoiceSettings &settings);
    // Answered by one Result event.
    Id trace_audio(Id scene, const audio::Vector &from, const audio::Vector &to);
    Id add_mesh(Id scene, audio::Mesh mesh);
    bool remove_mesh(Id mesh);
    // Nothing if it does not exist any more. `id` is one of a scene, voice or mesh.
    enum class Part : std::uint8_t { Scene, Voice, Trace, Mesh };
    audio::Engine *find_audio(Part part, Id id) const;

    // Answered by one Result event, after that its id is the shape. 0 like run().
    Id build_shape(physics::ShapeJob job);
    // Right now. 0 and what is wrong if it fails.
    Id make_shape(const physics::ShapeJob &job, std::string &error);
    physics::ShapePtr find_shape(Id shape) const;
    // Bodies that have it keep it.
    bool free_shape(Id shape);
    // 0 if there are too many worlds or bodies.
    Id open_world(const physics::WorldSettings &settings);
    bool close_world(Id world);
    physics::World *find_world(Id world) const;

    // Scenes for baked light, 0 if there are too many. Changes and questions are jobs that are answered by one Result event, 0 like run() or
    // without such a scene. A question that has to see a change must wait for its answer.
    Id open_light();
    bool close_light(Id scene);
    Id change_light(Id scene, std::string_view records);
    Id bake_light(Id scene, std::string_view samples);

    std::optional<Event> poll();

private:
    struct Socket;
    struct Known {
        std::shared_ptr<Link> link;
        bool open = false;     // Lua saw it connected
        bool closing = false;  // only its Close event is still of interest
        bool asks = false;     // a request without an answer
        bool socket = false;   // which wants to be a WebSocket
        std::optional<std::uint64_t> upload{};  // how much of a body can still be sent
    };

    struct Scene {
        std::shared_ptr<audio::Engine> engine;  // nothing: it closes
    };
    struct Member {
        Id scene = 0;
        Part part = Part::Voice;
        std::size_t triangles = 0;
    };

    using Task = std::function<void()>;

    const Known *usable(Id id) const;
    // Whether there is room for a job with this input.
    bool fits(std::size_t input) const;
    // What the system calls a socket with this path.
    std::string local_name(const std::string &path, bool listens, std::string &error) const;
    Id add_member(Id scene, Part part, std::size_t triangles = 0);
    void remove_member(Id id);
    // The event of something with sound is about to be given to Lua.
    void on_audio(Event &event);
    // Takes a new shape and counts it, `false` if there is no room.
    bool keep_shape(Id id, physics::ShapePtr shape);
    // `body` fills the Result event.
    Id start(std::size_t input, std::function<void(Event &event, const Workers::Stop &stop)> body);
    void post(Task task);
    void emit(Event event);
    void run_tasks();
    void stop_loop();

    // loop thread
    Socket *open_socket(Id id, std::shared_ptr<Link> link, bool local = false);
    Socket *find(Id id);
    void start_reading(Socket *socket);
    void on_connection(Socket *server, int status);
    void on_read(Socket *socket, ssize_t size, const uv_buf_t *buffer);
    void connect_next(Socket *socket, std::string error);
    void connected(Socket *socket);
    dns::Resolver &resolver();
    void finish(Socket *socket, std::string error);
    void try_finish_linger(Socket *socket);
    void end_socket(Id id, bool abort);

    uv_loop_t loop_{};
    uv_async_t wake_{};
    std::thread thread_;
    bool loop_ready_ = false;
    std::string error_;
    std::atomic<Id> next_id_{1};
    Limits limits_;
    std::atomic<std::size_t> waiting_{0};  // Limits::memory: input of jobs that are not done
    std::atomic<std::size_t> results_{0};  // and output that was not polled

    std::mutex tasks_mutex_;
    std::vector<Task> tasks_;

    std::mutex events_mutex_;
    std::deque<Event> events_;
    std::atomic<std::size_t> event_count_{0};

    // Lua thread: the ids Lua heard of. poll() drops the events of all others.
    std::unordered_map<Id, Known> known_;
    std::unique_ptr<Workers> workers_;
    std::unordered_map<Id, Scene> scenes_;
    std::unordered_map<Id, Member> members_;
    std::array<std::size_t, 4> member_count_{};
    std::size_t triangles_ = 0;
    std::unordered_map<Id, audio::SoundPtr> sounds_;
    std::size_t sound_size_ = 0;

    // Shapes of worlds that close go too, so this has to be there longer. Shared with the shapes.
    std::shared_ptr<std::atomic<std::size_t>> shape_size_ = std::make_shared<std::atomic<std::size_t>>(0);
    std::unordered_map<Id, physics::ShapePtr> shapes_;
    struct Place {
        std::unique_ptr<physics::World> world;
        std::size_t bodies = 0;  // its share of Limits::bodies
    };
    std::unique_ptr<physics::Engine> physics_;  // before the worlds, they need it to the end
    std::unordered_map<Id, Place> worlds_;
    std::size_t world_bodies_ = 0;

    struct LightScene;
    std::unordered_map<Id, std::shared_ptr<LightScene>> lights_;

    // loop thread
    std::unordered_map<Id, Socket *> sockets_;
    std::vector<char> read_buffer_;
    std::unique_ptr<Http> http_;
    std::unique_ptr<HttpServer> server_;
    std::unique_ptr<Watches> watches_;
    std::unique_ptr<Udp> udp_;
    std::unique_ptr<dns::Resolver> resolver_;
    // Lua thread
    std::unordered_set<Id> lookups_;
    std::string root_;
    files::Scope scope_ = files::Scope::WriteData;
    std::unique_ptr<files::Files> files_;
    std::unique_ptr<Workers> file_workers_;  // own ones: a slow disk may not hold up compression
    bool stopping_ = false;
};

}  // namespace lucid
