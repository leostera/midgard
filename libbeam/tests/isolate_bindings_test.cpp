// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Leandro Ostera <leandro@ostera.io>
#include <libbeam/engine.hpp>
#include "test_process.hpp"
#include <fstream>
#include <gtest/gtest.h>
#include <iterator>
#include <stdexcept>
#include <string>

namespace {
using namespace libbeam;
std::string service_path, client_path;

Deadline deadline() { return std::chrono::steady_clock::now() + std::chrono::seconds(10); }
template<class T> T take(Result<T> result) {
    if (const auto* error = std::get_if<Error>(&result)) throw std::runtime_error(error->message);
    return std::get<T>(std::move(result));
}
Bytes read_beam(const std::string& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) throw std::runtime_error("cannot open " + path);
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}
Bytes bytes(const std::string& text) { return {text.begin(), text.end()}; }
std::string text(const Bytes& bytes) { return {bytes.begin(), bytes.end()}; }
ByteView view(const Bytes& bytes) { return {bytes.data(), bytes.size()}; }

void load(Isolate& isolate, const std::string& path) {
    const auto beam = read_beam(path);
    if (auto error = isolate.load_module(view(beam))) throw std::runtime_error(error->message);
}
std::string start(Isolate& isolate, const char* module, const char* function) {
    return text(take(take(isolate.start(module, function, {})).wait_until(deadline())));
}
std::string call(Isolate& isolate, const char* module, const char* function, const Bytes& input = {}) {
    return text(take(take(isolate.call(module, function, view(input))).wait_until(deadline())));
}
void reclaim(Isolate& isolate) {
    auto reclamation = take(isolate.stop());
    if (auto error = reclamation.wait_until(deadline())) throw std::runtime_error(error->message);
    EXPECT_EQ(take(isolate.resource_usage()).memory_current, 0u);
}
void expect_error(const Status& status, ErrorCode code) {
    ASSERT_TRUE(status.has_value());
    EXPECT_EQ(status->code, code) << status->message;
}

// A service Isolate exposing my_service, and a client binding it.
struct Pair {
    Engine engine = take(Engine::create());
    Isolate service, client;
    explicit Pair(ResourceOverrides service_options = {})
        : service(take(engine.create_isolate(service_options))), client(take(engine.create_isolate())) {
        load(service, service_path);
        load(client, client_path);
        EXPECT_FALSE(service.expose("my_service"));
        EXPECT_FALSE(client.bind("my_service", service, "my_service"));
    }
    void start_both(const char* service_start = "start") {
        EXPECT_EQ(start(service, "binding_service", service_start), "");
        EXPECT_EQ(start(client, "binding_client", "noop"), "");
    }
    ~Pair() {
        reclaim(client);
        reclaim(service);
    }
};
}

TEST(IsolateBindings, DeliversDataToTheBoundName) {
    Pair pair;
    pair.start_both();
    // Large enough to live off-heap in the sender, so the target needs its own copy.
    const auto payload = bytes(std::string(8192, 'x'));
    EXPECT_EQ(call(pair.client, "binding_client", "send", payload), "sent");
    EXPECT_EQ(call(pair.service, "binding_service", "check", payload), "ok");
}

TEST(IsolateBindings, TheReceiverPaysForItsMailbox) {
    Pair pair;
    pair.start_both();
    const auto service_before = take(pair.service.resource_usage()).memory_current;
    EXPECT_EQ(call(pair.client, "binding_client", "send", bytes(std::string(60000, 'y'))), "sent");
    EXPECT_GE(take(pair.service.resource_usage()).memory_current, service_before + 60000);
}

TEST(IsolateBindings, OnlyDataAndBoundNamesCross) {
    Pair pair;
    pair.start_both();
    EXPECT_EQ(call(pair.client, "binding_client", "send_pid"), "badarg");
    EXPECT_EQ(call(pair.client, "binding_client", "missing"), "badarg");
    EXPECT_EQ(call(pair.client, "binding_client", "register_bound"), "badarg");
}

TEST(IsolateBindings, RepliesTravelThroughABindingBack) {
    Pair pair;
    EXPECT_FALSE(pair.client.expose("client_inbox"));
    EXPECT_FALSE(pair.service.bind("client_inbox", pair.client, "client_inbox"));
    pair.start_both();
    EXPECT_EQ(call(pair.client, "binding_client", "ping", bytes("hi")), "pong:hi");
}

TEST(IsolateBindings, AnUnregisteredOrStoppedTargetIsAnUnregisteredName) {
    {
        Pair pair;
        pair.start_both("start_idle");
        EXPECT_EQ(call(pair.client, "binding_client", "send", bytes("early")), "badarg");
    }
    auto engine = take(Engine::create());
    auto service = take(engine.create_isolate());
    auto client = take(engine.create_isolate());
    load(service, service_path);
    load(client, client_path);
    ASSERT_FALSE(service.expose("my_service"));
    ASSERT_FALSE(client.bind("my_service", service, "my_service"));
    EXPECT_EQ(start(service, "binding_service", "start"), "");
    EXPECT_EQ(start(client, "binding_client", "noop"), "");
    reclaim(service);
    EXPECT_EQ(call(client, "binding_client", "send", bytes("late")), "badarg");
    reclaim(client);
}

TEST(IsolateBindings, RunawayWorkKillsOnlyTheReceivingProcess) {
    ResourceOverrides small;
    small.invocation_work_limit = 200'000;
    Pair pair(small);
    pair.start_both();
    EXPECT_EQ(call(pair.client, "binding_client", "burn"), "sent");
    // The delivery's own budget runs out; the server dies, its Isolate serves on.
    std::string state = "alive";
    for (int attempt = 0; attempt < 1000 && state == "alive"; ++attempt)
        state = call(pair.service, "binding_service", "alive");
    EXPECT_EQ(state, "gone");
    EXPECT_EQ(call(pair.client, "binding_client", "noop"), "");
}

TEST(IsolateBindings, NamesAreConfiguredBeforeStart) {
    auto engine = take(Engine::create());
    auto other_engine = take(Engine::create());
    auto service = take(engine.create_isolate());
    auto client = take(engine.create_isolate());
    auto stranger = take(other_engine.create_isolate());
    load(service, service_path);
    load(client, client_path);

    expect_error(client.bind("my_service", service, "my_service"), ErrorCode::invalid_argument); // not exposed
    ASSERT_FALSE(service.expose("my_service"));
    expect_error(service.expose("my_service"), ErrorCode::invalid_state);
    expect_error(client.bind("my_service", client, "my_service"), ErrorCode::invalid_argument); // itself
    expect_error(stranger.bind("my_service", service, "my_service"), ErrorCode::invalid_argument); // other Engine
    ASSERT_FALSE(client.bind("my_service", service, "my_service"));
    expect_error(client.bind("my_service", service, "my_service"), ErrorCode::invalid_state);

    EXPECT_EQ(start(service, "binding_service", "start"), "");
    EXPECT_EQ(start(client, "binding_client", "noop"), "");
    expect_error(service.expose("later"), ErrorCode::invalid_state);
    expect_error(client.bind("other", service, "my_service"), ErrorCode::invalid_state);
    reclaim(client);
    reclaim(service);
    reclaim(stranger);
}

TEST(IsolateBindings, BindingsInBothDirectionsDoNotKeepEachOtherAlive) {
    auto engine = take(Engine::create());
    {
        auto first = take(engine.create_isolate());
        auto second = take(engine.create_isolate());
        ASSERT_FALSE(first.expose("a"));
        ASSERT_FALSE(second.expose("b"));
        ASSERT_FALSE(first.bind("b", second, "b"));
        ASSERT_FALSE(second.bind("a", first, "a"));
        reclaim(first);
        reclaim(second);
    }
    EXPECT_FALSE(engine.shutdown(deadline()));
}

int main(int argc, char** argv) {
    testing::InitGoogleTest(&argc, argv);
    if (argc != 3) return 2;
    service_path = libbeam_test::runfile(argv[1]);
    client_path = libbeam_test::runfile(argv[2]);
    return RUN_ALL_TESTS();
}
