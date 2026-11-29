// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Leandro Ostera <leandro@ostera.io>
//
// EngineOptions::settled (RFD0004) with several workers finishing calls at
// once. The host polls while holding its own mutex, and the callback takes
// that mutex: if libbeam ever called it under an Isolate's lock, a worker
// would hold that lock waiting for the host's mutex while the host held its
// mutex waiting for the Isolate's lock, and the watchdog would fire.
#include <libbeam/engine.hpp>

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <list>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "CHECK %s:%d: %s\n", __FILE__, __LINE__, #x); std::exit(1); } } while (0)

namespace {
struct Host {
    std::mutex mutex;
    std::condition_variable woken;
    unsigned notifications = 0;
};
void settled(void* context) {
    auto* host = static_cast<Host*>(context);
    std::lock_guard<std::mutex> lock(host->mutex);
    ++host->notifications;
    host->woken.notify_all();
}
std::vector<std::uint8_t> read(const char* path) {
    std::ifstream file(path, std::ios::binary);
    CHECK(file.good());
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}
libbeam::ByteView view(const std::string& text) {
    return {reinterpret_cast<const std::uint8_t*>(text.data()), text.size()};
}
struct Pending {
    libbeam::Call call;
    std::string expected;
};
} // namespace

int main(int argc, char** argv) {
    using namespace libbeam;
    CHECK(argc == 2);
    const auto beam = read(argv[1]);

    std::mutex watch;
    std::condition_variable done;
    bool finished = false;
    std::thread watchdog([&] {
        std::unique_lock<std::mutex> lock(watch);
        if (!done.wait_for(lock, std::chrono::seconds(120), [&] { return finished; })) {
            std::fprintf(stderr, "watchdog: the host stopped hearing about settled calls\n");
            std::abort();
        }
    });

    Host host;
    EngineOptions options;
    options.worker_threads = 4;
    options.settled = settled;
    options.settled_context = &host;
    auto created = Engine::create({}, options);
    CHECK(std::holds_alternative<Engine>(created));
    auto& engine = std::get<Engine>(created);

    EngineOptions orphan;
    orphan.settled_context = &host;
    auto refused = Engine::create({}, orphan);
    CHECK(std::holds_alternative<Error>(refused) && std::get<Error>(refused).code == ErrorCode::invalid_argument);

    constexpr unsigned isolates = 8, rounds = 40;
    std::vector<Isolate> worlds;
    for (unsigned i = 0; i < isolates; ++i) {
        auto isolate = engine.create_isolate();
        CHECK(std::holds_alternative<Isolate>(isolate));
        worlds.push_back(std::move(std::get<Isolate>(isolate)));
        CHECK(!worlds.back().load_module({beam.data(), beam.size()}));
    }
    for (unsigned round = 0; round < rounds; ++round) {
        std::list<Pending> pending; // Call moves, but has no move assignment
        for (unsigned i = 0; i < isolates; ++i) {
            auto payload = std::to_string(round) + ":" + std::to_string(i);
            auto call = round ? worlds[i].call("async_slice", "identity", view(payload))
                              : worlds[i].start("async_slice", "identity", view(payload));
            CHECK(std::holds_alternative<Call>(call));
            pending.push_back({std::move(std::get<Call>(call)), payload});
        }
        std::unique_lock<std::mutex> lock(host.mutex);
        while (!pending.empty()) {
            const auto seen = host.notifications;
            for (auto it = pending.begin(); it != pending.end();) {
                auto outcome = it->call.wait_until(Deadline::min());
                if (auto* error = std::get_if<Error>(&outcome)) {
                    CHECK(error->code == ErrorCode::timeout);
                    ++it;
                    continue;
                }
                const auto& bytes = std::get<Bytes>(outcome);
                CHECK(std::string(bytes.begin(), bytes.end()) == it->expected);
                it = pending.erase(it);
            }
            if (pending.empty()) break;
            CHECK(host.woken.wait_for(lock, std::chrono::seconds(10), [&] { return host.notifications != seen; }));
        }
    }

    std::vector<Reclamation> reclamations;
    for (auto& world : worlds) {
        auto stopped = world.stop();
        CHECK(std::holds_alternative<Reclamation>(stopped));
        reclamations.push_back(std::move(std::get<Reclamation>(stopped)));
    }
    for (auto& reclamation : reclamations)
        CHECK(!reclamation.wait_until(std::chrono::steady_clock::now() + std::chrono::seconds(30)));
    reclamations.clear();
    worlds.clear();
    CHECK(!engine.shutdown(std::chrono::steady_clock::now() + std::chrono::seconds(30)));
    {
        std::lock_guard<std::mutex> lock(host.mutex);
        CHECK(host.notifications > 0);
        std::printf("api_settled_test: %u calls, %u notifications\n", isolates * rounds, host.notifications);
    }
    {
        std::lock_guard<std::mutex> lock(watch);
        finished = true;
    }
    done.notify_one();
    watchdog.join();
    return 0;
}
