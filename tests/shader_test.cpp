// Tests of the shader compiler without Lua. Usage: shader_test [name], shader_test --fuzz <seconds> [seed] [files],
// or for modules/shadercompiler/test/native.mjs: shader_test --serve
#include "../src/core/runtime.hpp"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

#if defined(_WIN32)
#include <fcntl.h>
#include <io.h>
#endif

using namespace lucid;
using namespace std::string_literals;
using Clock = std::chrono::steady_clock;

namespace {

int failures = 0;

#define CHECK(condition)                                                  \
    do {                                                                  \
        if (!(condition)) {                                               \
            std::printf("  %s:%d: %s\n", __FILE__, __LINE__, #condition); \
            ++failures;                                                   \
        }                                                                 \
    } while (0)

std::string u32(std::size_t value) {
    std::string out(4, '\0');
    for (int i = 0; i < 4; ++i) out[static_cast<std::size_t>(i)] = static_cast<char>(value >> (8 * i));
    return out;
}

struct Request {
    std::string profile = "ps_3_0", source, entry = "main", defines{};
    std::map<std::string, std::string> files{};
    int target = 0;

    std::string pack() const {
        std::string out = u32(static_cast<std::size_t>(target)) + profile + '\0' + entry + '\0' + defines + '\0' + u32(files.size());
        for (const auto &[name, data] : files) out += name + '\0' + u32(data.size()) + data;
        return out + u32(source.size()) + source;
    }
};

const std::atomic<bool> go{false};

shader::Result compile(const Request &request) { return shader::compile(request.pack(), go); }

bool contains(const std::string &text, const char *part) { return text.find(part) != std::string::npos; }

const std::string kTint =
    "#include \"tint.h\"\nsampler s : register( s0 );\nfloat4 main( float2 uv : TEXCOORD0 ) : COLOR { return tex2D( s, uv ) * TINT; }\n";

std::string pixel(const std::string &body) {
    return "float4 c : register( c0 );\nsampler s : register( s0 );\nfloat4 main( float2 uv : TEXCOORD0 ) : COLOR\n{\n" + body + "\n}\n";
}

void compiles() {
    Request request;
    request.source = kTint;
    request.files["tint.h"] = "#define TINT float4( 1, 0.5, 0.25, 1 )\n";
    shader::Result result = compile(request);
    CHECK(!result.failed);
    CHECK(result.output.substr(0, 4) == "\x00\x03\xff\xff"s);

    request.profile = "ps_2_b";  // Direct3D 9 knows 2.1 only
    result = compile(request);
    CHECK(!result.failed);
    CHECK(result.output.substr(0, 4) == "\x01\x02\xff\xff"s);

    request.target = 1;
    request.profile = "ps_3_0";
    result = compile(request);
    CHECK(!result.failed && contains(result.output, "ps_3_0"));

    request = Request{};
    request.profile = "vs_3_0";
    request.source = "float4 main( float4 p : POSITION ) : POSITION { return p; }";
    result = compile(request);
    CHECK(!result.failed);
    CHECK(result.output.substr(0, 4) == "\x00\x03\xfe\xff"s);
}

void reports() {
    Request request;
    request.source = kTint;
    shader::Result result = compile(request);
    CHECK(result.failed && contains(result.messages, "tint.h"));
    request.files["tint.h"] = "";
    request.defines = "TINT=float4(1,1,1,1)";
    CHECK(!compile(request).failed);
    CHECK(compile(Request{"ps_3_0", kTint}).failed);  // files and macros of one job are gone with it

    request.source = "float4 main( : COLOR { }";
    result = compile(request);
    CHECK(result.failed && contains(result.messages, "shader.hlsl"));

    result = compile(Request{"ps_3_0", pixel("[BRANCH] if ( uv.x > 0.5 ) discard; return c;")});
    CHECK(!result.failed && contains(result.messages, "BRANCH"));
    // crashed vkd3d
    result = compile(Request{"ps_3_0", pixel("if ( c.x > s ) return c; return s + 1;")});
    CHECK(result.failed && contains(result.messages, "shader.hlsl"));
    CHECK(compile(Request{"ps_9_9", pixel("return c;")}).failed);
    CHECK(compile(Request{"", pixel("return c;")}).failed);
}

// every cut of a request, and sizes that lie
void malformed() {
    Request request;
    request.source = kTint;
    request.files["tint.h"] = "#define TINT 1\n";
    const std::string whole = request.pack();
    for (std::size_t size = 0; size < whole.size(); ++size) CHECK(shader::compile(std::string_view(whole).substr(0, size), go).failed);
    for (std::size_t i = 0; i + 4 <= whole.size(); ++i) {
        std::string changed = whole;
        changed.replace(i, 4, "\xff\xff\xff\xff");
        shader::compile(changed, go);
    }
}

// None of these may end the process. The stack is the one of a thread, which is where shaders are compiled.
void hostile() {
    const auto repeat = [](const std::string &text, int count) {
        std::string out;
        for (int i = 0; i < count; ++i) out += text;
        return out;
    };
    std::vector<std::pair<std::string, std::string>> cases;
    for (const int depth : {100, 1000, 5000, 100000}) {
        const std::string n = std::to_string(depth);
        cases.emplace_back("parentheses " + n, pixel("return " + repeat("(", depth) + "c" + repeat(")", depth) + ";"));
        cases.emplace_back("unary " + n, pixel("return " + repeat("-", 1) + repeat(" -", depth) + "c;"));
        cases.emplace_back("blocks " + n, pixel(repeat("{", depth) + repeat("}", depth) + "return c;"));
        cases.emplace_back("ifs " + n, pixel("float4 r = c;" + repeat("if ( r.x > uv.x ) { r += c;", depth) + repeat("}", depth) + "return r;"));
        cases.emplace_back("loops " + n, pixel("float4 r = c;" + repeat("for ( int i = 0; i < 2; i++ ) {", depth) + "r += c;" + repeat("}", depth) + "return r;"));
        cases.emplace_back("sum " + n, pixel("return c" + repeat(" + c * uv.x", depth) + ";"));
        cases.emplace_back("ternary " + n, pixel("return " + repeat("uv.x > 0.5 ? c : ", depth) + "c;"));
        cases.emplace_back("calls " + n, pixel("return " + repeat("abs( ", depth) + "c" + repeat(" )", depth) + ";"));
        cases.emplace_back("preprocessor " + n, repeat("#if 1\n", depth) + repeat("#endif\n", depth) + pixel("return c;"));
        cases.emplace_back("preprocessor parentheses " + n, "#if " + repeat("(", depth) + "1" + repeat(")", depth) + "\n#endif\n" + pixel("return c;"));
    }
    for (const int depth : {1000, 20000}) {
        std::string types = "struct S0 { float4 a; };\n";
        for (int i = 1; i <= depth; ++i) types += "struct S" + std::to_string(i) + " { S" + std::to_string(i - 1) + " a; };\n";
        cases.emplace_back("structs " + std::to_string(depth), types + pixel("S" + std::to_string(depth) + " x = ( S" + std::to_string(depth) + " )0; return c;"));
    }
    cases.emplace_back("macro recursion", "#define A B\n#define B A\n" + pixel("return A;"));
    std::string bomb = "#define M0 c + c\n";
    for (int i = 1; i < 40; ++i) bomb += "#define M" + std::to_string(i) + " M" + std::to_string(i - 1) + " + M" + std::to_string(i - 1) + "\n";
    cases.emplace_back("function recursion", "float4 f( float4 x ) { return f( x ); }\n" + pixel("return f( c );"));
    cases.emplace_back("huge array", pixel("float4 a[ 2000000000 ]; a[ 1 ] = c; return a[ 1 ];"));
    cases.emplace_back("zero bytes", std::string(1000, '\0'));

    // each has a second, then its runtime ends and has to stop it soon
    std::atomic<std::size_t> next{0};
    std::atomic<int> late{0}, wrong{0};
    std::mutex print;
    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t) {
        threads.emplace_back([&] {
            for (std::size_t at = next++; at < cases.size() * 2; at = next++) {
                const auto &[name, source] = cases[at / 2];
                const char *profile = at % 2 == 0 ? "ps_3_0" : "ps_2_0";
                bool stopped = true;
                auto end = Clock::now() + std::chrono::seconds(1);
                {
                    Runtime runtime;
                    const Id id = runtime.run_shader(Request{profile, source}.pack());
                    while (stopped && Clock::now() < end) {
                        if (const auto event = runtime.poll()) {
                            if (event->id != id || event->type != Event::Type::Result) ++wrong;
                            stopped = false;
                        }
                        std::this_thread::sleep_for(std::chrono::microseconds(200));
                    }
                    end = Clock::now();
                }
                const double seconds = std::chrono::duration<double>(Clock::now() - end).count();
                if (seconds > 2) ++late;
                const std::lock_guard<std::mutex> lock(print);
                if (stopped) std::printf("    %s %s: stopped, which took %.3f s\n", name.c_str(), profile, seconds);
            }
        });
    }
    for (std::thread &thread : threads) thread.join();
    CHECK(late == 0);
    CHECK(wrong == 0);
    // the end of a runtime does not wait for them
    for (const std::string &source : {bomb + pixel("return M39;"),
                                      pixel("float4 r = 0; [unroll( 1024 )] for ( int i = 0; i < 1024; i++ ) [unroll( 1024 )] for ( int j = 0; j < 1024; j++ ) r += c * i * j; return r;")}) {
        const auto start = Clock::now();
        {
            Runtime runtime;
            runtime.run_shader(Request{"ps_3_0", source}.pack());
            std::this_thread::sleep_for(std::chrono::milliseconds(300));
        }
        const double seconds = std::chrono::duration<double>(Clock::now() - start).count();
        CHECK(seconds < 5);
    }
}

void parallel() {
    std::vector<std::string> requests;
    std::vector<shader::Result> expected;
    for (int i = 0; i < 24; ++i) {
        Request request{i % 3 == 0 ? "ps_2_b" : "ps_3_0", pixel("float4 r = c * " + std::to_string(i) + "; for ( int i = 0; i < " + std::to_string(i % 7 + 1) + "; i++ ) r += tex2D( s, uv * i ); return " + (i % 5 == 4 ? "nothing" : "r") + ";")};
        requests.push_back(request.pack());
        expected.push_back(shader::compile(requests.back(), go));
    }
    std::vector<std::thread> threads;
    std::atomic<int> different{0};
    for (int t = 0; t < 8; ++t) {
        threads.emplace_back([&, t] {
            for (std::size_t i = 0; i < 240; ++i) {
                const std::size_t at = (i * 7 + static_cast<std::size_t>(t)) % requests.size();
                const shader::Result result = shader::compile(requests[at], go);
                if (result.failed != expected[at].failed || result.output != expected[at].output || result.messages != expected[at].messages) ++different;
            }
        });
    }
    for (std::thread &thread : threads) thread.join();
    CHECK(different == 0);
}

std::string read_file(const std::string &path) {
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

int fuzz(double seconds, std::vector<std::string> corpus, unsigned seed) {
    corpus.push_back(pixel("float4 r = c; [loop] for ( int i = 0; i < 9; i++ ) { if ( r.x > uv.y ) break; r += tex2Dlod( s, float4( uv, 0, i ) ); } return r;"));
    corpus.push_back("struct A { float4 p : POSITION; float2 t[ 2 ] : TEXCOORD0; };\nfloat4x4 m;\nA main( float4 p : POSITION, uniform float k ) { A a = ( A )0; a.p = mul( p, m ); a.t[ 1 ] = sincos( p.x, a.p.x, a.p.y ); return a; }");
    std::mt19937 random(seed);
    const auto below = [&](std::size_t limit) { return limit == 0 ? 0 : random() % limit; };
    static const char *const words[] = {"(", ")", "{", "}", "[", "]", ";", ",", "float4", "int", "0", "-1", "4294967295", "1e38", "struct", "uniform", "static const",
                                        "for ( int i = 0; i < 3; i++ )", "if ( 1 )", "return", "discard", "#if", "#endif", "#define X X", "##", "mul( ", "tex2D( ", "matrix<float, 4, 4>",
                                        "[ 5 ]", ".xyzw", "._m00_m11", " ? ", " : ", "break;", "continue;", "row_major", "register( c0 )", "\"", "/*", "typedef", "vector<int, 9>", "%", "<<", "= {", "technique"};
    static const char *const profiles[] = {"ps_3_0", "ps_2_0", "ps_2_b", "vs_3_0", "vs_2_0", "ps_1_1", "vs_1_1", "ps_4_0", "vs_5_0", "cs_5_0", "fx_2_0", "fx_4_0", "fx_5_0", "gs_4_0", "tx_1_0", "ps_6_0"};
    const auto end = Clock::now() + std::chrono::duration<double>(seconds);
    std::size_t count = 0, good = 0;
    while (Clock::now() < end) {
        std::string source = corpus[below(corpus.size())];
        for (std::size_t n = below(6); n > 0; --n) {
            const std::size_t at = below(source.size() + 1);
            switch (below(6)) {
            case 0: source.insert(at, words[below(std::size(words))]); break;
            case 1: source.erase(at, below(12)); break;
            case 2: source.insert(at, source.substr(below(source.size() + 1), below(60))); break;
            case 3: if (at < source.size()) source[at] = static_cast<char>(random()); break;
            case 4: source.replace(at, below(8), words[below(std::size(words))]); break;
            default: {
                const std::string &other = corpus[below(corpus.size())];
                source.insert(at, other.substr(below(other.size() + 1), below(200)));
            }
            }
        }
        Request request{profiles[below(4) != 0 ? below(5) : below(std::size(profiles))], source};
        request.target = static_cast<int>(below(2));
        const std::string packed = request.pack();
        if (FILE *file = std::fopen(("fuzz-" + std::to_string(seed) + ".bin").c_str(), "wb")) {  // what was running when it crashed
            std::fwrite(packed.data(), 1, packed.size(), file);
            std::fclose(file);
        }
        const auto start = Clock::now();
        good += shader::compile(packed, go).failed ? 0 : 1;
        const double took = std::chrono::duration<double>(Clock::now() - start).count();
        if (took > 5) std::printf("slow, %.1f s:\n%s\n", took, source.c_str());
        ++count;
    }
    std::remove(("fuzz-" + std::to_string(seed) + ".bin").c_str());
    std::printf("seed %u: %zu shaders, %zu compiled\n", seed, count, good);
    return 0;
}

int serve() {
#if defined(_WIN32)
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    unsigned char head[4];
    while (std::fread(head, 1, 4, stdin) == 4) {
        std::string request(head[0] | head[1] << 8 | head[2] << 16 | static_cast<std::size_t>(head[3]) << 24, '\0');
        if (std::fread(request.data(), 1, request.size(), stdin) != request.size()) return 1;
        const auto start = Clock::now();
        const shader::Result result = shader::compile(request, go);
        const auto took = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - start).count();
        const std::string answer = u32(result.failed ? 1 : 0) + u32(static_cast<std::size_t>(took)) + u32(result.output.size()) + result.output + u32(result.messages.size()) + result.messages;
        std::fwrite(answer.data(), 1, answer.size(), stdout);
        std::fflush(stdout);
    }
    return 0;
}

}  // namespace

int main(int argc, char **argv) {
    if (!shader::available()) {
        std::printf("the library is missing\n");
        return 1;
    }
    if (argc > 1 && std::strcmp(argv[1], "--serve") == 0) return serve();
    if (argc > 2 && std::strcmp(argv[1], "--run") == 0) {
        const shader::Result result = shader::compile(read_file(argv[2]), go);
        std::printf("%s, %zu bytes\n%s\n", result.failed ? "failed" : "ok", result.output.size(), result.messages.c_str());
        return 0;
    }
    if (argc > 2 && std::strcmp(argv[1], "--fuzz") == 0) {
        std::vector<std::string> corpus;
        for (int i = 4; i < argc; ++i) corpus.push_back(read_file(argv[i]));
        return fuzz(std::stod(argv[2]), corpus, argc > 3 ? static_cast<unsigned>(std::stoul(argv[3])) : 1);
    }
    const std::pair<const char *, void (*)()> tests[] = {
        {"compiles", compiles}, {"reports", reports}, {"malformed", malformed}, {"parallel", parallel}, {"hostile", hostile}};
    for (const auto &[name, test] : tests) {
        if (argc > 1 && std::strcmp(argv[1], name) != 0) continue;
        const int before = failures;
        test();
        std::printf("%s: %s\n", name, failures == before ? "ok" : "FAILED");
        std::fflush(stdout);
    }
    return failures == 0 ? 0 : 1;
}
