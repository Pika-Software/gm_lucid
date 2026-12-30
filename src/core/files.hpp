#pragma once

#include "threads.hpp"

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <list>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// Files of the game folder ( garrysmod/ ). Lua never names a file outside of it, and can only change data/.
namespace lucid::files {

// The game folder as this module sees it: it is loaded from <game>/lua/bin. Empty if it is somewhere else.
std::string game_folder();
// The folder of this module with the last slash, empty if it is unknown.
std::string module_folder();

enum class Operation : std::uint8_t { Read, Write, Append, Remove, RemoveAll, Rename, MakeFolder, Stat, List };

// Paths use `/`, start at the game folder and match names in any case, like the engine does. What is created gets lower case
// names: the engine does not find others.
struct Request {
    Operation operation = Operation::Read;
    std::string path;
    std::string target;                     // Rename, what is there is replaced
    std::string data;                       // Write, Append
    std::uint64_t offset = 0;               // Read
    std::uint64_t length = UINT64_MAX;      // Read, the end of the file is no error
};

struct Entry {
    std::string name;
    bool folder = false;
};

struct Reply {
    std::string error;                      // empty if it worked
    std::string data;                       // Read
    std::uint64_t size = 0;                 // Read, Stat: of the whole file
    bool folder = false;                    // Stat
    double modified = 0, created = 0, accessed = 0;  // Stat, seconds
    std::vector<Entry> entries;             // List
};

// Returns the error for a path that is not allowed, or nothing. Looks only at the text.
std::string check_path(std::string_view path);

enum class Scope : std::uint8_t {
    OnlyData,    // a client: nothing outside of data/ can be read or changed
    WriteData,   // a server: everything can be read, data/ can be changed
    Everything,  // the main menu
};
std::string check_read(std::string_view path, Scope scope);
// Never programs.
std::string check_write(std::string_view path, Scope scope = Scope::WriteData);

// Files of ours that are not complete yet, nobody should hear of them.
bool is_temporary(std::string_view name);

class Files {
public:
    // The most that one read returns: strings of LuaJIT end at 2 GiB.
    static constexpr std::uint64_t kMaxRead = 1024 * 1024 * 1024;

    explicit Files(std::string root, Scope scope = Scope::WriteData) : root_(std::move(root)), scope_(scope) {}

    // The full path of something that exists.
    std::optional<std::string> find(std::string_view path) const;
    // The full path of something that may not exist yet, empty if its folder does not.
    std::string create_path(std::string_view path) const;

    // How much a read would return if it ran now.
    std::size_t expected(const Request &request) const;

    // The place of an operation in the order of all operations. Taken by the thread that wants it, given to run().
    using Turn = std::uint64_t;
    Turn enter(const Request &request);
    // Waits for all earlier operations that touch the same files, then does it. Reads end early after `stop`.
    Reply run(const Request &request, Turn turn, const Workers::Stop *stop = nullptr) noexcept;

    // Instead of run().
    void give_up(Turn turn) { leave(turn); }

private:
    struct Waiting {
        Turn turn;
        std::string path, target;
        bool writes;
    };

    void wait_for(Turn turn);
    void leave(Turn turn);

    void process(const Request &request, const Workers::Stop *stop, Reply &reply) const;
    void read(const Request &request, const Workers::Stop *stop, Reply &reply) const;
    void write(const Request &request, Reply &reply) const;
    void append(const Request &request, Reply &reply) const;

    const std::string root_;  // ends with a slash
    const Scope scope_;
    std::mutex mutex_;
    std::condition_variable left_;
    std::list<Waiting> waiting_;
    Turn next_ = 1;
};

}  // namespace lucid::files
