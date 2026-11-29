// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Leandro Ostera <leandro@ostera.io>
//
// Funs nested inside a literal are callable. Consolidated protocols keep their
// implementations as external funs in a literal map and call the one they look
// up (Elixir 1.21), so no instruction makes those funs and none is a literal
// operand on its own: the instruction that reads the map must retain them all.
#include <libbeam/engine.hpp>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <string>
#include <variant>
#include <vector>

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "CHECK %s:%d: %s\n", __FILE__, __LINE__, #x); std::exit(1); } } while (0)

namespace {
std::vector<std::uint8_t> read(const char* path) {
    std::ifstream file(path, std::ios::binary);
    CHECK(file.good());
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}
libbeam::ByteView view(const std::string& text) {
    return {reinterpret_cast<const std::uint8_t*>(text.data()), text.size()};
}
libbeam::Deadline in(std::chrono::seconds seconds) { return std::chrono::steady_clock::now() + seconds; }
struct Case {
    const char* function;
    std::string payload, expected;
};
} // namespace

int main(int argc, char** argv) {
    using namespace libbeam;
    CHECK(argc == 3);
    const auto dispatch = read(argv[1]), implementations = read(argv[2]);

    auto created = Engine::create();
    CHECK(std::holds_alternative<Engine>(created));
    auto& engine = std::get<Engine>(created);
    std::size_t calls = 0;
    {
    auto isolate = engine.create_isolate();
    CHECK(std::holds_alternative<Isolate>(isolate));
    auto& world = std::get<Isolate>(isolate);
    CHECK(!world.load_modules({{implementations.data(), implementations.size()}, {dispatch.data(), dispatch.size()}}));

    const Case cases[] = {
        {"map", "e:map", "e:map"},       {"map", "r:map", "pam:r"},     {"tuple", "1:tuple", "1:tuple"},
        {"tuple", "2:tuple", "elput:2"}, {"list", "1:list", "1:list"}, {"list", "2:list", "tsil:2"},
    };
    bool started = false;
    for (unsigned round = 0; round < 3; ++round) {
        for (const auto& c : cases) {
            auto call = started ? world.call("literal_dispatch", c.function, view(c.payload))
                                : world.start("literal_dispatch", c.function, view(c.payload));
            started = true;
            CHECK(std::holds_alternative<Call>(call));
            auto outcome = std::get<Call>(call).wait_until(in(std::chrono::seconds(30)));
            if (auto* error = std::get_if<Error>(&outcome)) {
                std::fprintf(stderr, "literal_dispatch:%s(%s): %s\n", c.function, c.payload.c_str(), error->message.c_str());
                return 1;
            }
            const auto& bytes = std::get<Bytes>(outcome);
            CHECK(std::string(bytes.begin(), bytes.end()) == c.expected);
            ++calls;
        }
    }

    auto stopped = world.stop();
    CHECK(std::holds_alternative<Reclamation>(stopped));
    CHECK(!std::get<Reclamation>(stopped).wait_until(in(std::chrono::seconds(30))));
    } // Handles first: shutdown refuses while any are alive.
    CHECK(!engine.shutdown(in(std::chrono::seconds(30))));
    std::printf("api_literal_funs_test: %zu calls through nested literal funs\n", calls);
    return 0;
}
