// Tests of files and watches without Lua. Usage: files_test [name]
#include "../src/core/runtime.hpp"
#include "../src/core/text.hpp"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <set>

#if defined(_WIN32)
#include <windows.h>
#endif

using namespace lucid;
using files::Operation;
using files::Request;
namespace fs = std::filesystem;

namespace {

int failures = 0;

#define CHECK(condition)                                                  \
    do {                                                                  \
        if (!(condition)) {                                               \
            std::printf("  %s:%d: %s\n", __FILE__, __LINE__, #condition); \
            ++failures;                                                   \
        }                                                                 \
    } while (0)

// An empty game folder with a data/, gone at the end.
struct Game {
    fs::path top, root;
    Runtime runtime;
    Game() {
        top = fs::temp_directory_path() / ("lucid-files-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        root = top / "garrysmod";
        fs::create_directories(root / "data");
        runtime.set_root(root.generic_string() + "/");
    }
    ~Game() {
        std::error_code ignored;
        fs::remove_all(top, ignored);
    }
    files::Reply run(Operation operation, std::string path, std::string data = {}) {
        Request request;
        request.operation = operation;
        request.path = std::move(path);
        (operation == Operation::Rename ? request.target : request.data) = std::move(data);
        return runtime.file(request);
    }
    std::string error(Operation operation, std::string path, std::string data = {}) { return run(operation, std::move(path), std::move(data)).error; }
    Id start(Operation operation, std::string path, std::string data = {}) {
        Request request;
        request.operation = operation;
        request.path = std::move(path);
        request.data = std::move(data);
        return runtime.start_file(std::move(request));
    }
    // The next event, or one of type Data after the time.
    Event next(int ms = 3000) {
        const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
        while (std::chrono::steady_clock::now() < end) {
            if (auto event = runtime.poll()) return std::move(*event);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return Event{Event::Type::Data};
    }
    void put(const std::string &path, const std::string &data) {
        fs::create_directories((root / path).parent_path());
        std::ofstream(root / path, std::ios::binary) << data;
    }
    std::string get(const std::string &path) {
        std::ifstream file(root / path, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(file), {});
    }
    int count(const std::string &path) {
        return static_cast<int>(std::distance(fs::directory_iterator(root / path), fs::directory_iterator()));
    }
};

void test_paths() {
    for (const char *path : {"..", "../x", "data/../../x", "data/..", ".", "data/./x", "/etc/passwd", "data//x", "data/", "data\\..\\x", "C:/x", "c:x",
                             "data/x:stream", "data/x.", "data/x ", "data/...", "data/con", "data/CON.txt", "data/nul .txt", "data/com1", "data/lpt9.dat",
                             "data/COM\xC2\xB9", "data/a*", "data/a?", "data/\x01", "data/\x7F", "data/\xFF", "data/\xC0\xAF"}) {
        if (files::check_path(path).empty()) std::printf("  allowed: %s\n", path), ++failures;
    }
    CHECK(!files::check_path(std::string("data/x\0y", 8)).empty());
    CHECK(!files::check_path(std::string(2000, 'x')).empty());
    CHECK(!files::check_path(std::string(256, 'x')).empty());
    for (const char *path : {"", "data", "data/x", "cfg/server.cfg", "data/.hidden", "data/a..b", "data/com10", "data/console.txt", "data/\xD1\x84"}) CHECK(files::check_path(path).empty());

    for (const char *path : {"", "data", "DATA", "lua/x.lua", "cfg/autoexec.cfg", "database/x", "data2/x", "data/x.dll", "data/x.EXE", "data/x.so", "data/a.txt.bat",
                             "data/.lucid-1", "data/.LUCID-x/y"}) {
        if (files::check_write(path).empty()) std::printf("  writable: %s\n", path), ++failures;
    }
    for (const char *path : {"data/x", "Data/x.txt", "data/a/b.lua", "data/so", "data/x.dll.txt"}) CHECK(files::check_write(path).empty());

    // every operation asks
    Game game;
    game.put("lua/a.txt", "keep");
    game.put("data/a.txt", "a");
    for (const Operation operation : {Operation::Write, Operation::Append, Operation::Remove, Operation::RemoveAll, Operation::MakeFolder}) {
        CHECK(!game.error(operation, "lua/a.txt").empty());
        CHECK(!game.error(operation, "data/../lua/a.txt").empty());
        CHECK(!game.error(operation, "data").empty());
    }
    CHECK(!game.error(Operation::Rename, "lua/a.txt", "data/b.txt").empty());
    CHECK(!game.error(Operation::Rename, "data/a.txt", "lua/b.txt").empty());
    CHECK(!game.error(Operation::Rename, "data/a.txt", "data/a.exe").empty());
    for (const Operation operation : {Operation::Read, Operation::Stat, Operation::List}) CHECK(!game.error(operation, "../garrysmod/lua/a.txt").empty());
    CHECK(game.get("lua/a.txt") == "keep");
    CHECK(game.get("data/a.txt") == "a");
}

// The main menu
void test_everywhere() {
    Game game;
    game.runtime.set_root(game.root.generic_string() + "/", files::Scope::Everything);
    game.put("lua/menu/a.lua", "old");
    CHECK(game.error(Operation::Write, "lua/menu/a.lua", "new").empty() && game.get("lua/menu/a.lua") == "new");
    CHECK(game.error(Operation::Write, "Top.txt", "1").empty() && game.get("top.txt") == "1");
    CHECK(game.error(Operation::MakeFolder, "addons/x/lua").empty() && fs::is_directory(game.root / "addons/x/lua"));
    CHECK(game.error(Operation::Rename, "top.txt", "cfg.txt").empty() && game.error(Operation::Append, "cfg.txt", "2").empty() && game.get("cfg.txt") == "12");
    CHECK(game.error(Operation::RemoveAll, "addons").empty() && game.error(Operation::Remove, "cfg.txt").empty());
    for (const char *path : {"", "..", "../x", "lua/../../x", "/etc/x", "lua/bin/gmsv_x_linux64.dll", "x.exe", "bin/x.so"}) {
        CHECK(!game.error(Operation::Write, path, "x").empty());
        CHECK(!game.error(Operation::RemoveAll, path).empty());
        CHECK(!game.error(Operation::Rename, "lua/menu/a.lua", path).empty());
    }
    CHECK(fs::exists(game.root / "lua/menu/a.lua") && !fs::exists(game.top / "x"));
}

// A client
void test_only_data() {
    Game game;
    Limits limits;
    limits.memory = 4 * 1024 * 1024;
    game.runtime.set_limits(limits);
    game.runtime.set_root(game.root.generic_string() + "/", files::Scope::OnlyData);
    game.put("cfg/server.cfg", "secret");
    CHECK(game.error(Operation::Write, "data/a.txt", "1").empty() && game.run(Operation::Read, "DATA/a.txt").data == "1");
    CHECK(game.run(Operation::List, "data").error.empty());
    for (const char *path : {"", "cfg", "cfg/server.cfg", "data/../cfg/server.cfg", "database/x", "lua"}) {
        for (const Operation operation : {Operation::Read, Operation::Stat, Operation::List, Operation::Write, Operation::RemoveAll}) {
            CHECK(!game.error(operation, path).empty());
        }
    }
    // reads count before they are done
    game.put("data/large.bin", std::string(1024 * 1024, 'x'));
    int taken = 0;
    for (int i = 0; i < 100; ++i) {
        files::Request request;
        request.operation = Operation::Read;
        request.path = "data/large.bin";
        if (game.runtime.start_file(request) != 0) ++taken;
    }
    CHECK(taken >= 3 && taken <= 4);
    // the same file at once, nobody polled yet
    CHECK(game.run(Operation::Read, "data/large.bin").data.size() == 1024 * 1024);
    for (int left = taken; left != 0;) {
        const auto event = game.runtime.poll();
        if (!event) continue;
        CHECK(!event->failed && event->data.size() == 1024 * 1024);
        --left;
    }
    CHECK(game.runtime.start_file({}) != 0);
}

void test_basic() {
    Game game;
    const std::string bytes("a\0\r\n\xFF", 5);
    CHECK(game.error(Operation::Write, "data/x.bin", bytes).empty());
    CHECK(game.run(Operation::Read, "data/x.bin").data == bytes);
    CHECK(game.error(Operation::Append, "data/x.bin", "more").empty());
    CHECK(game.get("data/x.bin") == bytes + "more");
    CHECK(game.error(Operation::Append, "data/new.txt", "new").empty());
    CHECK(game.error(Operation::Write, "data/x.bin", "").empty());
    const auto empty = game.run(Operation::Read, "data/x.bin");
    CHECK(empty.error.empty() && empty.data.empty() && empty.size == 0);
    CHECK(game.count("data") == 2);  // nothing temporary is left

    Request part;
    part.path = "data/new.txt";
    part.offset = 1;
    part.length = 1;
    CHECK(game.runtime.file(part).data == "e" && game.runtime.file(part).size == 3);
    part.length = 100;
    CHECK(game.runtime.file(part).data == "ew");
    part.offset = 100;
    CHECK(game.runtime.file(part).error.empty() && game.runtime.file(part).data.empty());

    CHECK(!game.error(Operation::Read, "data/missing").empty());
    CHECK(!game.error(Operation::Read, "data").empty());
    CHECK(!game.error(Operation::Write, "data/no/file.txt", "x").empty());
    CHECK(!game.error(Operation::Append, "data/no/file.txt", "x").empty());
    CHECK(game.error(Operation::MakeFolder, "data/a/b/c").empty());
    CHECK(game.error(Operation::MakeFolder, "data/a/b/c").empty());
    CHECK(!game.error(Operation::MakeFolder, "data/new.txt/x").empty());
    CHECK(!game.error(Operation::MakeFolder, "data/new.txt").empty());
    CHECK(!game.error(Operation::Write, "data/a", "x").empty());
    CHECK(game.error(Operation::Write, "data/a/b/f.txt", "x").empty());

    auto stat = game.run(Operation::Stat, "data/a");
    CHECK(stat.error.empty() && stat.folder && stat.size == 0);
    stat = game.run(Operation::Stat, "data/new.txt");
    CHECK(!stat.folder && stat.size == 3 && stat.modified > 1.7e9);
    const auto list = game.run(Operation::List, "data/a/b");
    CHECK(list.entries.size() == 2);
    for (const auto &entry : list.entries) CHECK(entry.folder == (entry.name == "c"));
    CHECK(game.run(Operation::List, "").entries.size() == 1);
    CHECK(!game.error(Operation::List, "data/new.txt").empty());

    CHECK(game.error(Operation::Rename, "data/new.txt", "data/a/moved.txt").empty());
    CHECK(game.get("data/a/moved.txt") == "new");
    CHECK(game.error(Operation::Rename, "data/a/moved.txt", "data/x.bin").empty());  // replaces
    CHECK(game.get("data/x.bin") == "new");
    CHECK(!game.error(Operation::Rename, "data/missing", "data/y").empty());
    CHECK(!game.error(Operation::Remove, "data/a").empty());  // not empty
    CHECK(game.error(Operation::RemoveAll, "data/a").empty());
    CHECK(game.error(Operation::Remove, "data/x.bin").empty());
    CHECK(game.count("data") == 0);
}

void test_case() {
    Game game;
    CHECK(game.error(Operation::Write, "data/Mixed.TXT", "1").empty());
    CHECK(fs::exists(game.root / "data/mixed.txt"));
    CHECK(fs::directory_iterator(game.root / "data")->path().filename() == "mixed.txt");
    CHECK(game.run(Operation::Read, "DATA/miXed.txt").data == "1");
    // somebody else made these
    game.put("data/Folder/File.Txt", "2");
    CHECK(game.run(Operation::Read, "data/folder/file.txt").data == "2");
    CHECK(game.run(Operation::Read, "data/FOLDER/File.Txt").data == "2");
    CHECK(game.error(Operation::Write, "data/folder/FILE.txt", "3").empty());
    CHECK(game.get("data/Folder/File.Txt") == "3" && game.count("data/Folder") == 1);
    CHECK(game.error(Operation::MakeFolder, "data/folder/New").empty());
    CHECK(fs::exists(game.root / "data/Folder/new"));
    CHECK(game.error(Operation::Write, "data/\xD1\x84.txt", "4").empty());
    CHECK(game.run(Operation::Read, "data/\xD1\x84.txt").data == "4");
    CHECK(game.run(Operation::List, "data").entries.size() == 3);
}

void test_links() {
    Game game;
    game.put("../outside/keep.txt", "keep");
    std::error_code error;
    fs::create_directory_symlink(game.top / "outside", game.root / "data/link", error);
    if (error) {
        std::printf("  no links here\n");
        return;
    }
    // the owner of the server made it, so it works
    CHECK(game.run(Operation::Read, "data/link/keep.txt").data == "keep");
    CHECK(game.run(Operation::List, "data").entries.at(0).folder);
    CHECK(game.error(Operation::MakeFolder, "data/a").empty());
    fs::create_directory_symlink(game.top / "outside", game.root / "data/a/link");
    fs::create_symlink(game.top / "outside/keep.txt", game.root / "data/file");
    CHECK(game.error(Operation::Write, "data/file", "new").empty());
    CHECK(fs::is_symlink(game.root / "data/file") && game.get("../outside/keep.txt") == "new");
    // but nothing behind it is deleted
    CHECK(game.error(Operation::RemoveAll, "data/a").empty());
    CHECK(game.error(Operation::RemoveAll, "data/link").empty());
    CHECK(game.error(Operation::Remove, "data/file").empty());
    CHECK(game.get("../outside/keep.txt") == "new");
    CHECK(game.count("data") == 0);
}

// Everything on one file happens in the order it was started, whatever thread does it.
void test_order() {
    Game game;
    std::string expected;
    game.start(Operation::Write, "data/log.txt", "");
    for (int i = 0; i < 300; ++i) {
        const std::string line = std::to_string(i) + "\n";
        expected += line;
        game.start(Operation::Append, i % 2 == 0 ? "data/log.txt" : "data/LOG.txt", line);
        if (i % 50 == 0) CHECK(game.run(Operation::Read, "data/log.txt").data == expected);
    }
    const Id last = game.start(Operation::Read, "data/log.txt");
    for (int i = 0; i < 302; ++i) {
        const Event event = game.next();
        CHECK(event.type == Event::Type::Result && !event.failed);
        if (event.id == last) CHECK(event.data == expected && event.consumed == expected.size());
    }
    // folders count too
    game.runtime.start_file({Operation::MakeFolder, "data/f", {}, {}, 0, 0});
    game.start(Operation::Write, "data/f/a", std::string(1 << 20, 'x'));
    game.runtime.start_file({Operation::Rename, "data/f", "data/g", {}, 0, 0});
    CHECK(game.run(Operation::Read, "data/g/a").data.size() == 1 << 20);
}

// Nobody sees a half written file, and the end of the game loses nothing.
void test_complete() {
    Game game;
    const std::string a(3 << 20, 'a'), b(2 << 20, 'b');
    CHECK(game.error(Operation::Write, "data/big", a).empty());
#if !defined(_WIN32)  // there a file that is open is written in place
    std::atomic<bool> done{false};
    int seen = 0;
    std::thread reader([&] {
        while (!done) {
            const std::string data = game.get("data/big");
            if (data != a && data != b) std::printf("  half a file: %zu\n", data.size()), ++failures;
            ++seen;
        }
    });
    for (int i = 0; i < 20; ++i) game.error(Operation::Write, "data/big", i % 2 == 0 ? b : a);
    done = true;
    reader.join();
    CHECK(seen > 0);
#endif

    {
        Runtime other;
        other.set_root(game.root.generic_string() + "/");
        for (int i = 0; i < 50; ++i) other.start_file({Operation::Write, "data/end" + std::to_string(i), {}, std::string(100000, 'e'), 0, 0});
    }
    for (int i = 0; i < 50; ++i) CHECK(game.get("data/end" + std::to_string(i)).size() == 100000);
}

// There a folder that is watched can't be removed or replaced, it stays until the watch ends.
bool is_wine() {
#if defined(_WIN32)
    return GetProcAddress(GetModuleHandleA("ntdll.dll"), "wine_get_version") != nullptr;
#else
    return false;
#endif
}

// macOS also tells what happened shortly before the watch, and it comes late.
void settle(Game &game) {
#if defined(__APPLE__)
    while (game.next(1000).type == Event::Type::Change) {}
#endif
    CHECK(game.next(100).type == Event::Type::Data);
}

void test_watch() {
    Game game;
    fs::create_directories(game.root / "lua/one");
    fs::create_directories(game.root / "lua/two");
    const Id id = game.runtime.watch({"lua/One", "lua/two", "lua/missing"});
    settle(game);
    game.put("lua/one/a.lua", "1");
    game.put("lua/two/b.lua", "2");
    std::set<std::string> names;
    for (Event event = game.next(500); event.type == Event::Type::Change; event = game.next(200)) {
        CHECK(event.id == id);
        names.insert(event.data);
    }
    CHECK(names == std::set<std::string>({"a.lua", "b.lua"}));
    if (names.size() != 2) for (const std::string &name : names) std::printf("  changed: '%s'\n", name.c_str());
    for (int i = 0; i < 100; ++i) game.put("lua/one/a.lua", std::to_string(i));
    int changes = 0;
    while (game.next(200).type == Event::Type::Change) ++changes;
    CHECK(changes > 0 && changes < 50);

    Event event;
    if (!is_wine()) {
        fs::remove_all(game.root / "lua/two");
        fs::create_directories(game.root / "lua/two");
        event = game.next();
        while (event.type == Event::Type::Change) event = game.next();
        CHECK(event.type == Event::Type::Close && event.id == id && !event.data.empty());
        game.put("lua/one/a.lua", "after");
        CHECK(game.next(150).type == Event::Type::Data);
    }

    // the end with open ones
    for (int i = 0; i < 20; ++i) game.runtime.watch({"data", "lua/one"});
}

// Our own files come complete.
void test_watch_own() {
    Game game;
    fs::create_directories(game.root / "lua/one");
    const Id data = game.runtime.watch({"data"});
    settle(game);
    game.start(Operation::Write, "data/own.txt", "x");
    bool changed = false;
    for (Event event = game.next(500); event.type != Event::Type::Data; event = game.next(200)) {
        if (event.type != Event::Type::Change || event.id != data) continue;
        changed = true;
        CHECK(event.data == "own.txt");
    }
    CHECK(changed);
    CHECK(game.runtime.close(data, true));
    Event event = game.next();
    CHECK(event.type == Event::Type::Close && event.id == data && event.data.empty());
    CHECK(!game.runtime.close(data, true));

    for (const char *path : {"missing", "../x", "/tmp"}) {
        const Id bad = game.runtime.watch({path});
        event = game.next();
        CHECK(event.type == Event::Type::Close && event.id == bad && !event.data.empty());
    }
}

const std::pair<const char *, void (*)()> kTests[] = {
    {"paths", test_paths}, {"everywhere", test_everywhere}, {"only_data", test_only_data}, {"basic", test_basic}, {"case", test_case},   {"links", test_links},
    {"order", test_order}, {"complete", test_complete}, {"watch", test_watch}, {"watch_own", test_watch_own},
};

}  // namespace

int main(int argc, char **argv) {
    for (const auto &[name, test] : kTests) {
        if (argc > 1 && std::strcmp(argv[1], name) != 0) continue;
        const int before = failures;
        test();
        std::printf("%s: %s\n", name, failures == before ? "ok" : "FAILED");
        std::fflush(stdout);
    }
    return failures == 0 ? 0 : 1;
}
