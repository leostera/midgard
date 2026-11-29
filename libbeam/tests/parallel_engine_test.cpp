// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Leandro Ostera <leandro@ostera.io>
// An Engine runs different Isolates in parallel, each on one worker at a time.
#include <libbeam/engine.hpp>
#include "test_process.hpp"
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <fstream>
#include <gtest/gtest.h>
#include <iterator>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {
using namespace libbeam;
using Clock = std::chrono::steady_clock;
std::string fixture_path;

Deadline deadline() { return Clock::now() + std::chrono::seconds(60); }
template<class T> T take(Result<T> result) {
    if (const auto* error = std::get_if<Error>(&result)) throw std::runtime_error(error->message);
    return std::get<T>(std::move(result));
}
Bytes bytes(const std::string& text) { return {text.begin(), text.end()}; }
std::string text(const Bytes& bytes) { return {bytes.begin(), bytes.end()}; }
ByteView view(const Bytes& bytes) { return {bytes.data(), bytes.size()}; }

Engine engine_with(unsigned workers) {
    ResourceLimits limits;
    limits.invocation_work_limit = 1'000'000'000'000ull; // spin is long on purpose
    EngineOptions options;
    options.worker_threads = workers;
    return take(Engine::create(limits, options));
}
Isolate isolate(Engine& engine) {
    auto result = take(engine.create_isolate());
    std::ifstream input(fixture_path, std::ios::binary);
    if (!input) throw std::runtime_error("cannot open " + fixture_path);
    const Bytes beam{std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
    if (auto error = result.load_module(view(beam))) throw std::runtime_error(error->message);
    return result;
}
std::string wait(Call call) { return text(take(call.wait_until(deadline()))); }
std::string start(Isolate& isolate, const char* function) {
    return wait(take(isolate.start("parallel_work", function, {})));
}
void reclaim(Isolate& isolate) {
    auto reclamation = take(isolate.stop());
    if (auto error = reclamation.wait_until(deadline())) throw std::runtime_error(error->message);
}

// Wall time for `count` round trips between two threads that wake each other
// through a condition variable: what this machine charges for the two wakeups
// a blocking call needs, with no engine in between.
Clock::duration wakeup_round_trips(int count) {
    std::mutex mutex;
    std::condition_variable woken;
    int sent = 0, answered = 0;
    std::thread peer([&] {
        std::unique_lock<std::mutex> lock(mutex);
        while (answered < count) {
            woken.wait(lock, [&] { return sent > answered; });
            ++answered;
            woken.notify_all();
        }
    });
    const auto began = Clock::now();
    {
        std::unique_lock<std::mutex> lock(mutex);
        for (int i = 0; i < count; ++i) {
            ++sent;
            woken.notify_all();
            woken.wait(lock, [&] { return answered == sent; });
        }
    }
    const auto elapsed = Clock::now() - began;
    peer.join();
    return elapsed;
}

// Wall time for `count` Isolates to each spin `iterations` at the same time.
Clock::duration spin_together(unsigned workers, unsigned count, const std::string& iterations) {
    auto engine = engine_with(workers);
    std::vector<Isolate> isolates;
    for (unsigned i = 0; i < count; ++i) {
        isolates.push_back(isolate(engine));
        EXPECT_EQ(start(isolates.back(), "noop"), "");
    }
    const auto input = bytes(iterations);
    const auto began = Clock::now();
    std::vector<Call> calls;
    for (auto& each : isolates) calls.push_back(take(each.call("parallel_work", "spin", view(input))));
    std::string first;
    for (auto& call : calls) {
        const auto result = wait(std::move(call));
        if (first.empty()) first = result;
        EXPECT_EQ(result, first); // the same work gives the same answer everywhere
    }
    const auto elapsed = Clock::now() - began;
    for (auto& each : isolates) reclaim(each);
    isolates.clear();
    EXPECT_FALSE(engine.shutdown(deadline()));
    return elapsed;
}

#if defined(__SANITIZE_THREAD__)
constexpr bool sanitized = true;
#elif defined(__has_feature)
#if __has_feature(thread_sanitizer)
constexpr bool sanitized = true;
#else
constexpr bool sanitized = false;
#endif
#else
constexpr bool sanitized = false;
#endif

TEST(ParallelEngine, IsolatesRunOnSeveralCoresAtOnce) {
    constexpr unsigned count = 4;
    if (std::thread::hardware_concurrency() < count) { GTEST_SKIP() << "needs " << count << " cores"; }
    if (sanitized) { // still races the workers, but timing means nothing
        spin_together(count, count, "20000");
        return;
    }
    const std::string iterations = "1000000";
    const auto alone = spin_together(count, 1, iterations);
    const auto parallel = spin_together(count, count, iterations);
    const auto serial = spin_together(1, count, iterations);
    const auto ms = [](Clock::duration d) { return std::chrono::duration_cast<std::chrono::milliseconds>(d).count(); };
    std::printf("spin: alone %lld ms, %u in parallel %lld ms, %u on one worker %lld ms\n",
                (long long)ms(alone), count, (long long)ms(parallel), count, (long long)ms(serial));
    // Four Isolates on four workers take about as long as one; on one worker,
    // about four times as long. The bounds leave room for a loaded machine.
    EXPECT_LT(parallel, alone * 2) << "parallel did not overlap";
    EXPECT_GT(serial, parallel * 2) << "one worker should serialize";
}

// Several clients on other workers flood one counter through a binding.
// Mailboxes stay modest: freeing is linear in a domain's live blocks.
std::string flood(unsigned workers, unsigned clients, unsigned messages) {
    auto engine = engine_with(workers);
    auto service = isolate(engine);
    EXPECT_FALSE(service.expose("counter"));
    std::vector<Isolate> senders;
    for (unsigned i = 0; i < clients; ++i) {
        senders.push_back(isolate(engine));
        EXPECT_FALSE(senders.back().bind("counter", service, "counter"));
    }
    EXPECT_EQ(start(service, "start_counter"), "");
    for (auto& sender : senders) EXPECT_EQ(start(sender, "noop"), "");
    std::vector<Call> calls;
    for (unsigned i = 0; i < clients; ++i) {
        const auto input = bytes(std::string(1, char('a' + i)) + std::to_string(messages));
        calls.push_back(take(senders[i].call("parallel_work", "flood", view(input))));
    }
    const auto began = Clock::now();
    for (auto& call : calls) EXPECT_EQ(wait(std::move(call)), "sent");
    const auto sent = Clock::now();
    const auto report = wait(take(service.call("parallel_work", "report", {})));
    const auto ms = [](Clock::duration d) { return (long long)std::chrono::duration_cast<std::chrono::milliseconds>(d).count(); };
    std::printf("flood: %u workers, %u x %u messages: sent in %lld ms, counted in %lld ms more\n",
                workers, clients, messages, ms(sent - began), ms(Clock::now() - sent));
    for (auto& sender : senders) reclaim(sender);
    reclaim(service);
    senders.clear();
    { auto released = std::move(service); }
    EXPECT_FALSE(engine.shutdown(deadline()));
    return report;
}

TEST(ParallelEngine, MessagesThroughABindingKeepTheirOrder) {
    EXPECT_EQ(flood(4, 4, 1000), "4000:in_order");
}

TEST(ParallelEngine, OneWorkerStillRunsEverything) {
    EXPECT_EQ(flood(1, 4, 1000), "4000:in_order");
}

TEST(ParallelEngine, StoppingATargetWhileOthersSendToIt) {
    auto engine = engine_with(4);
    auto service = isolate(engine);
    ASSERT_FALSE(service.expose("counter"));
    std::vector<Isolate> senders;
    for (unsigned i = 0; i < 4; ++i) {
        senders.push_back(isolate(engine));
        ASSERT_FALSE(senders.back().bind("counter", service, "counter"));
    }
    EXPECT_EQ(start(service, "start_counter"), "");
    for (auto& sender : senders) EXPECT_EQ(start(sender, "noop"), "");
    std::vector<Call> calls;
    for (unsigned i = 0; i < senders.size(); ++i) {
        const auto input = bytes(std::string(1, char('a' + i)) + "2000000");
        calls.push_back(take(senders[i].call("parallel_work", "flood", view(input))));
    }
    reclaim(service); // mid-flood: later sends see an unregistered name
    for (auto& call : calls) EXPECT_EQ(wait(std::move(call)), "stopped");
    for (auto& sender : senders) reclaim(sender);
    senders.clear();
    { auto released = std::move(service); }
    EXPECT_FALSE(engine.shutdown(deadline()));
}

TEST(ParallelEngine, HostControlIsNotStarvedByABusyIsolate) {
    auto engine = engine_with(2);
    auto busy = isolate(engine);
    EXPECT_EQ(start(busy, "noop"), "");
    auto spinning = take(busy.call("parallel_work", "spin", view(bytes("50000000"))));
    // Host operations on the busy Isolate wait at most a slice for its lock.
    const auto began = Clock::now();
    for (int i = 0; i < 100; ++i) ASSERT_FALSE(take(busy.resource_usage()).closed);
    EXPECT_LT(Clock::now() - began, std::chrono::seconds(1));
    reclaim(busy); // cancels the spin
    { auto released_call = std::move(spinning); auto released = std::move(busy); }
    EXPECT_FALSE(engine.shutdown(deadline()));
}

// A host blocked in wait_until is woken by the completion, not by a poll: a
// no-op call settles in microseconds, so 200 of them take far less than the
// 200 ms that one poll a millisecond would cost.
TEST(ParallelEngine, BlockingWaitWakesOnCompletion) {
    if (sanitized) { GTEST_SKIP() << "timing under a sanitizer is meaningless"; }
    for (unsigned workers : {1u, 4u}) {
        auto engine = engine_with(workers);
        {
            auto one = isolate(engine);
            EXPECT_EQ(start(one, "noop"), "");
            // A wait that polled would cost its interval on every call: 200 ms
            // more at 1 ms, 2 s at 10 ms. The budget is 50 ms, or on a machine
            // where waking a thread is slow (a shared CI host) eight times
            // what 200 wakeup round trips cost there.
            const auto budget = std::max<Clock::duration>(std::chrono::milliseconds(50), 8 * wakeup_round_trips(200));
            const auto began = Clock::now();
            for (int i = 0; i < 200; ++i) EXPECT_EQ(wait(take(one.call("parallel_work", "noop", {}))), "");
            const auto elapsed = Clock::now() - began;
            EXPECT_LT(elapsed, budget) << workers << " workers";
            reclaim(one);
        }
        EXPECT_FALSE(engine.shutdown(deadline()));
    }
}

// A receive timeout fires at its deadline: workers sleep until the earliest
// deadline instead of polling, and on Darwin the timekeeper's timer opts out
// of coalescing, which otherwise adds milliseconds to a 20 ms sleep.
TEST(ParallelEngine, TimersFireOnTime) {
    if (sanitized) { GTEST_SKIP() << "timing under a sanitizer is meaningless"; }
    for (unsigned workers : {1u, 4u}) {
        auto engine = engine_with(workers);
        {
            auto one = isolate(engine);
            EXPECT_EQ(start(one, "noop"), "");
            std::vector<long> late;
            for (int i = 0; i < 10; ++i) {
                const auto slept = std::stol(wait(take(one.call("parallel_work", "nap", view(bytes("20"))))));
                EXPECT_GE(slept, 20000);
                late.push_back(slept - 20000);
            }
            std::sort(late.begin(), late.end());
            EXPECT_LT(late[5], 1000) << "median lateness (us), " << workers << " workers";
            reclaim(one);
        }
        EXPECT_FALSE(engine.shutdown(deadline()));
    }
}

TEST(ParallelEngine, WorkerCountIsChecked) {
    ResourceLimits limits;
    EngineOptions options;
    options.worker_threads = 257;
    EXPECT_TRUE(std::holds_alternative<Error>(Engine::create(limits, options)));
}
} // namespace

int main(int argc, char** argv) {
    testing::InitGoogleTest(&argc, argv);
    if (argc != 2) return 2;
    fixture_path = libbeam_test::runfile(argv[1]);
    return RUN_ALL_TESTS();
}
