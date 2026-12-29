#include "files.hpp"

#include "text.hpp"

#include <uv.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <exception>
#include <utility>

namespace lucid::files {
namespace {

constexpr std::string_view kTemporary = ".lucid-";
constexpr std::size_t kChunk = 4 << 20;  // between two looks at `stop`

// Works without a loop: calls without a callback run right here. Paths are UTF-8 on every platform.
struct Call {
    uv_fs_t request{};
    ~Call() { uv_fs_req_cleanup(&request); }
    uv_stat_t &stat() { return request.statbuf; }
};

std::string describe(ssize_t code) { return uv_strerror(static_cast<int>(code)); }

int stat_of(const std::string &path, uv_stat_t &out, bool follow = true) {
    Call call;
    const int code = follow ? uv_fs_stat(nullptr, &call.request, path.c_str(), nullptr) : uv_fs_lstat(nullptr, &call.request, path.c_str(), nullptr);
    out = call.stat();
    return code;
}

bool is_folder(const uv_stat_t &stat) { return (stat.st_mode & S_IFMT) == S_IFDIR; }

double seconds(const uv_timespec_t &time) { return static_cast<double>(time.tv_sec) + static_cast<double>(time.tv_nsec) * 1e-9; }

struct File {
    uv_file handle = -1;
    ~File() { close(); }
    int open(const std::string &path, int flags, int mode = 0644) {
        Call call;
        handle = uv_fs_open(nullptr, &call.request, path.c_str(), flags, mode, nullptr);
        return handle;
    }
    int close() {
        if (handle < 0) return 0;
        Call call;
        return uv_fs_close(nullptr, &call.request, std::exchange(handle, -1), nullptr);
    }
    int write(std::string_view data) const {
        while (!data.empty()) {
            const uv_buf_t buffer = uv_buf_init(const_cast<char *>(data.data()), static_cast<unsigned>(std::min(data.size(), kChunk)));
            Call call;
            const int code = uv_fs_write(nullptr, &call.request, handle, &buffer, 1, -1, nullptr);
            if (code < 0) return code;
            data.remove_prefix(static_cast<std::size_t>(code));
        }
        return 0;
    }
};

int remove_file(const std::string &path) {
    Call call;
    return uv_fs_unlink(nullptr, &call.request, path.c_str(), nullptr);
}

int remove_folder(const std::string &path) {
    Call call;
    return uv_fs_rmdir(nullptr, &call.request, path.c_str(), nullptr);
}

int rename(const std::string &from, const std::string &to) {
    Call call;
    return uv_fs_rename(nullptr, &call.request, from.c_str(), to.c_str(), nullptr);
}

// Windows does not replace a file while somebody has it open, like a virus scanner for a moment.
int replace(const std::string &from, const std::string &to) {
    int code = rename(from, to);
#if defined(_WIN32)
    for (int i = 0; i < 5 && (code == UV_EPERM || code == UV_EACCES || code == UV_EBUSY); ++i) {
        uv_sleep(5);
        code = rename(from, to);
    }
#endif
    return code;
}

struct Name {
    std::string name;
    uv_dirent_type_t type;
};

int names_of(const std::string &path, std::vector<Name> &out) {
    Call call;
    const int code = uv_fs_scandir(nullptr, &call.request, path.c_str(), 0, nullptr);
    uv_dirent_t entry;
    while (code >= 0 && uv_fs_scandir_next(&call.request, &entry) != UV_EOF) out.push_back({entry.name, entry.type});
    return code < 0 ? code : 0;
}

// Links are removed, never followed.
int remove_all(const std::string &path) {
    uv_stat_t stat;
    int code = stat_of(path, stat, false);
    if (code < 0) return code;
    if (!is_folder(stat)) return remove_file(path);
    std::vector<Name> names;
    code = names_of(path, names);
    for (const Name &entry : names) {
        if (code < 0) return code;
        code = remove_all(path + "/" + entry.name);
    }
    return code < 0 ? code : remove_folder(path);
}

std::vector<std::string_view> parts_of(std::string_view path) {
    std::vector<std::string_view> parts;
    while (!path.empty()) {
        const std::size_t slash = path.find('/');
        parts.push_back(path.substr(0, slash));
        path.remove_prefix(slash == std::string_view::npos ? path.size() : slash + 1);
    }
    return parts;
}

// Windows opens a device instead of a file for these, also with an extension.
bool is_device(std::string_view name) {
    name = name.substr(0, name.find('.'));
    while (!name.empty() && name.back() == ' ') name.remove_suffix(1);
    for (const std::string_view device : {"con", "prn", "aux", "nul", "conin$", "conout$"}) {
        if (same_text(name, device)) return true;
    }
    if (name.size() < 4 || !(same_text(name.substr(0, 3), "com") || same_text(name.substr(0, 3), "lpt"))) return false;
    const std::string_view number = name.substr(3);
    return (number.size() == 1 && number[0] >= '0' && number[0] <= '9') || number == "\u00B9" || number == "\u00B2" || number == "\u00B3";
}

// What a double click or the system would run. Nothing of the game needs to write it.
bool is_program(std::string_view name) {
    const std::size_t dot = name.rfind('.');
    if (dot == std::string_view::npos) return false;
    static constexpr std::string_view kExtensions[] = {"exe", "dll", "so", "dylib", "com", "bat", "cmd", "scr", "pif", "msi", "msp", "cpl", "ocx", "sys", "drv",
                                                       "ps1", "psm1", "vbs", "vbe", "jse", "wsf", "wsh", "hta", "lnk", "url", "reg", "inf", "jar", "sh", "msc", "chm", "jnlp", "xll", "scf", "gadget", "application",
                                                       "bash", "desktop", "app", "command", "appimage"};
    return std::any_of(std::begin(kExtensions), std::end(kExtensions), [&](std::string_view extension) { return same_text(name.substr(dot + 1), extension); });
}

// One is the other or a folder on the way to it. Both have lower case names.
bool overlap(const std::string &a, const std::string &b) {
    const std::string &shorter = a.size() < b.size() ? a : b, &longer = a.size() < b.size() ? b : a;
    return longer.compare(0, shorter.size(), shorter) == 0 && (longer.size() == shorter.size() || shorter.empty() || longer[shorter.size()] == '/');
}

}  // namespace

std::string game_folder() {
    std::string path = module_folder();
    for (const std::string_view name : {"/bin/", "/lua/"}) {
        if (path.size() <= name.size() || !same_text(std::string_view(path).substr(path.size() - name.size()), name)) return {};
        path.resize(path.size() - name.size() + 1);
    }
    return path;
}

std::string check_path(std::string_view path) {
    if (path.size() > 1024) return "the path is too long";
    if (!is_utf8(path)) return "the path is not UTF-8";
    if (path.empty()) return {};
    if (path.front() == '/' || path.back() == '/') return "the path starts or ends with a slash";
    for (const std::string_view part : parts_of(path)) {
        if (part.empty()) return "the path has an empty name";
        if (part.size() > 255) return "the path has a name that is too long";
        for (const char c : part) {
            if (static_cast<unsigned char>(c) < 0x20 || c == 0x7F || std::strchr("\\:*?\"<>|", c) != nullptr) return "the path has an invalid character";
        }
        // also `.` and `..`. Windows drops these characters and would open another file
        if (part.back() == '.' || part.back() == ' ') return "the path has a name that ends with a dot or a space";
        if (is_device(part)) return "the path has a name that Windows reserves";
    }
    return {};
}

std::string check_read(std::string_view path, Scope scope) {
    if (std::string error = check_path(path); !error.empty()) return error;
    if (scope == Scope::OnlyData && !same_text(path.substr(0, path.find('/')), "data")) return "only files in data/ can be read";
    return {};
}

std::string check_write(std::string_view path, Scope scope) {
    if (std::string error = check_path(path); !error.empty()) return error;
    const std::vector<std::string_view> parts = parts_of(path);
    if (parts.empty()) return "the game folder itself can't be changed";
    if (scope != Scope::Everything && (parts.size() < 2 || !same_text(parts[0], "data"))) return "only files in data/ can be changed";
    for (const std::string_view part : parts) {
        if (is_temporary(part)) return "the name is reserved";
    }
    if (is_program(parts.back())) return "programs can't be written";
    return {};
}

bool is_temporary(std::string_view name) { return name.size() >= kTemporary.size() && same_text(name.substr(0, kTemporary.size()), kTemporary); }

std::optional<std::string> Files::find(std::string_view path) const {
    std::string found = root_;
    uv_stat_t stat;
    if (path.empty()) return stat_of(found, stat) == 0 ? std::optional(found) : std::nullopt;
    // usually the name is right or in lower case
    if (std::string whole = root_ + std::string(path); stat_of(whole, stat) == 0) return whole;
    bool first = true;
    for (const std::string_view part : parts_of(path)) {
        if (!first) found += '/';
        first = false;
        if (stat_of(found + std::string(part), stat) == 0) {
            found += part;
            continue;
        }
        if (const std::string lower = lower_text(part); stat_of(found + lower, stat) == 0) {
            found += lower;
            continue;
        }
        std::vector<Name> names;
        names_of(found, names);
        const auto same = std::find_if(names.begin(), names.end(), [&](const Name &entry) { return same_text(entry.name, part); });
        if (same == names.end()) return std::nullopt;
        found += same->name;
    }
    return found;
}

// What exists keeps its name, the rest is made lower case. Empty if the folder is missing.
std::string Files::create_path(std::string_view path) const {
    if (auto found = find(path)) return *found;
    const std::size_t slash = path.rfind('/');
    const auto folder = find(slash == std::string_view::npos ? std::string_view() : path.substr(0, slash));
    if (!folder) return {};
    // the root ends with a slash
    return slash == std::string_view::npos ? *folder + lower_text(path) : *folder + "/" + lower_text(path.substr(slash + 1));
}

// --- order

Files::Turn Files::enter(const Request &request) {
    const bool writes = request.operation != Operation::Read && request.operation != Operation::Stat && request.operation != Operation::List;
    std::lock_guard<std::mutex> lock(mutex_);
    waiting_.push_back({next_, lower_text(request.path), lower_text(request.target), writes});
    return next_++;
}

void Files::wait_for(Turn turn) {
    std::unique_lock<std::mutex> lock(mutex_);
    left_.wait(lock, [&] {
        const auto own = std::find_if(waiting_.begin(), waiting_.end(), [&](const Waiting &entry) { return entry.turn == turn; });
        return std::none_of(waiting_.begin(), own, [&](const Waiting &earlier) {
            if (!earlier.writes && !own->writes) return false;
            const auto touches = [&](const std::string &path) { return overlap(path, earlier.path) || (!earlier.target.empty() && overlap(path, earlier.target)); };
            return touches(own->path) || (!own->target.empty() && touches(own->target));
        });
    });
}

void Files::leave(Turn turn) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        waiting_.remove_if([&](const Waiting &entry) { return entry.turn == turn; });
    }
    left_.notify_all();
}

std::size_t Files::expected(const Request &request) const {
    uv_stat_t stat;
    if (!check_read(request.path, scope_).empty()) return 0;
    const auto path = find(request.path);
    if (!path || stat_of(*path, stat) != 0 || stat.st_size <= request.offset) return 0;
    return static_cast<std::size_t>(std::min<std::uint64_t>(stat.st_size - request.offset, request.length));
}

Reply Files::run(const Request &request, Turn turn, const Workers::Stop *stop) noexcept {
    struct Leave {
        Files *files;
        Turn turn;
        ~Leave() { files->leave(turn); }
    } leave_after{this, turn};
    Reply reply;
    try {
        wait_for(turn);
        const bool looks = request.operation == Operation::Read || request.operation == Operation::Stat || request.operation == Operation::List;
        reply.error = looks ? check_read(request.path, scope_) : check_write(request.path, scope_);
        if (reply.error.empty() && request.operation == Operation::Rename) reply.error = check_write(request.target, scope_);
        if (reply.error.empty()) process(request, stop, reply);
    } catch (const std::exception &) {
        reply = Reply{};
        reply.error = "out of memory";
    }
    return reply;
}

// --- operations

void Files::process(const Request &request, const Workers::Stop *stop, Reply &reply) const {
    if (request.operation == Operation::Write) return write(request, reply);
    if (request.operation == Operation::Append) return append(request, reply);
    if (request.operation == Operation::MakeFolder) {
        // with the folders on the way to it
        for (std::size_t end = request.path.find('/'); reply.error.empty(); end = request.path.find('/', end + 1)) {
            const std::string_view part = std::string_view(request.path).substr(0, end);
            const std::string path = create_path(part);
            uv_stat_t stat;
            if (stat_of(path, stat) < 0) {
                Call call;
                const int code = uv_fs_mkdir(nullptr, &call.request, path.c_str(), 0755, nullptr);
                // another program may have been quicker
                if (code < 0 && code != UV_EEXIST) reply.error = describe(code);
            } else if (!is_folder(stat)) {
                reply.error = describe(UV_ENOTDIR);
            }
            if (end == std::string::npos) return;
        }
        return;
    }

    const auto path = find(request.path);
    if (!path) {
        reply.error = describe(UV_ENOENT);
        return;
    }
    int code = 0;
    switch (request.operation) {
    case Operation::Read: return read(request, stop, reply);
    case Operation::Remove: {
        uv_stat_t stat;
        code = stat_of(*path, stat, false);
        if (code == 0) code = is_folder(stat) ? remove_folder(*path) : remove_file(*path);
        break;
    }
    case Operation::RemoveAll: code = remove_all(*path); break;
    case Operation::Rename: {
        const std::string target = create_path(request.target);
        code = target.empty() ? UV_ENOENT : rename(*path, target);
        break;
    }
    case Operation::Stat: {
        uv_stat_t stat;
        code = stat_of(*path, stat);
        reply.folder = is_folder(stat);
        reply.size = reply.folder ? 0 : stat.st_size;
        reply.modified = seconds(stat.st_mtim);
        reply.created = seconds(stat.st_birthtim);
        reply.accessed = seconds(stat.st_atim);
        break;
    }
    case Operation::List: {
        std::vector<Name> names;
        code = names_of(*path, names);
        for (Name &entry : names) {
            if (is_temporary(entry.name)) continue;
            bool folder = entry.type == UV_DIRENT_DIR;
            if (entry.type != UV_DIRENT_DIR && entry.type != UV_DIRENT_FILE) {  // a link, or the file system does not tell
                uv_stat_t stat;
                if (stat_of(*path + "/" + entry.name, stat) < 0) continue;
                folder = is_folder(stat);
            }
            reply.entries.push_back({std::move(entry.name), folder});
        }
        break;
    }
    default: break;
    }
    if (code < 0) reply.error = describe(code);
}

void Files::read(const Request &request, const Workers::Stop *stop, Reply &reply) const {
    const auto path = find(request.path);
    File file;
    // a pipe without a writer would block
    int code = file.open(*path, UV_FS_O_RDONLY | UV_FS_O_NONBLOCK);
    Call stat;
    if (code >= 0) code = uv_fs_fstat(nullptr, &stat.request, file.handle, nullptr);
    if (code >= 0 && (stat.stat().st_mode & S_IFMT) != S_IFREG) code = is_folder(stat.stat()) ? UV_EISDIR : UV_EINVAL;
    if (code < 0) {
        reply.error = describe(code);
        return;
    }
    reply.size = stat.stat().st_size;
    const std::uint64_t left = reply.size > request.offset ? reply.size - request.offset : 0, length = std::min(left, request.length);
    if (length > kMaxRead) {
        reply.error = "the file is too large for one read";
        return;
    }
    reply.data.resize(static_cast<std::size_t>(length));
    std::size_t done = 0;
    while (done < reply.data.size()) {
        if (stop != nullptr && *stop) {
            reply.error = "stopped";
            break;
        }
        const uv_buf_t buffer = uv_buf_init(reply.data.data() + done, static_cast<unsigned>(std::min(reply.data.size() - done, kChunk)));
        Call call;
        code = uv_fs_read(nullptr, &call.request, file.handle, &buffer, 1, static_cast<std::int64_t>(request.offset + done), nullptr);
        if (code < 0) reply.error = describe(code);
        if (code <= 0) break;  // the file got shorter
        done += static_cast<std::size_t>(code);
    }
    reply.data.resize(reply.error.empty() ? done : 0);
}

// Into a new file that takes the place of the old one: nobody ever sees a half written file.
void Files::write(const Request &request, Reply &reply) const {
    const std::string path = create_path(request.path);
    if (path.empty()) {
        reply.error = describe(UV_ENOENT);
        return;
    }
    uv_stat_t stat;
    const bool exists = stat_of(path, stat, false) == 0;
    if (exists && is_folder(stat)) {
        reply.error = describe(UV_EISDIR);
        return;
    }

    int code = 0;
    const auto write_into = [&](const std::string &to, int flags, int mode) {
        File file;
        code = file.open(to, UV_FS_O_WRONLY | UV_FS_O_CREAT | flags, mode);
        if (code >= 0) code = file.write(request.data);
        const int closed = file.close();
        if (code >= 0) code = closed;
    };
    // a link stays one, its file is written
    if (!exists || (stat.st_mode & S_IFMT) == S_IFREG) {
        std::uint64_t number = 0;
        uv_random(nullptr, nullptr, &number, sizeof(number), 0, nullptr);
        const std::string temporary = path.substr(0, path.rfind('/') + 1) + std::string(kTemporary) + std::to_string(number);
        write_into(temporary, UV_FS_O_EXCL, exists ? static_cast<int>(stat.st_mode & 0777) : 0644);
        if (code >= 0) code = replace(temporary, path);
        if (code >= 0) return;
        remove_file(temporary);
        // still open, but maybe it can be written
        if (!exists || (code != UV_EPERM && code != UV_EACCES && code != UV_EBUSY)) {
            reply.error = describe(code);
            return;
        }
    }
    write_into(path, UV_FS_O_TRUNC, 0644);
    if (code < 0) reply.error = describe(code);
}

void Files::append(const Request &request, Reply &reply) const {
    const std::string path = create_path(request.path);
    File file;
    int code = path.empty() ? UV_ENOENT : file.open(path, UV_FS_O_WRONLY | UV_FS_O_CREAT | UV_FS_O_APPEND);
    if (code >= 0) code = file.write(request.data);
    const int closed = file.close();
    if (code >= 0) code = closed;
    if (code < 0) reply.error = describe(code);
}

}  // namespace lucid::files
