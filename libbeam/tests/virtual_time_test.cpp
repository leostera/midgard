// SPDX-License-Identifier: Apache-2.0
#include <libbeam/engine.hpp>
#include "test_process.hpp"
#include <fstream>
#include <gtest/gtest.h>
#include <iterator>
#include <stdexcept>

namespace {
using namespace libbeam;
std::string fixture_path;
Deadline deadline() { return std::chrono::steady_clock::now() + std::chrono::seconds(5); }
template<class T> T take(Result<T> result) {
    if (const auto* error = std::get_if<Error>(&result)) throw std::runtime_error(error->message);
    return std::get<T>(std::move(result));
}
Bytes read_beam(const char* path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) throw std::runtime_error("cannot open virtual clock fixture");
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}
Bytes invoke(Isolate& isolate, const char* function, bool start = false) {
    const Bytes input{131, 106}; // ETF version and NIL_EXT
    auto call = start
        ? take(isolate.start("virtual_clock", function, {input.data(), input.size()}))
        : take(isolate.call("virtual_clock", function, {input.data(), input.size()}));
    return take(call.wait_until(deadline()));
}
void reclaim(Isolate& isolate) {
    auto reclamation = take(isolate.stop());
    const auto result = reclamation.wait_until(deadline());
    if (result) throw std::runtime_error(result->message);
}
}

TEST(VirtualTime, ClockReadsAndAdvancementAreRepeatable) {
    const auto beam = read_beam(fixture_path.c_str());
    auto engine = take(Engine::create());
    {
        ResourceOverrides options;
        options.virtual_time = VirtualTimeOptions{946684800000};
        auto isolate = take(engine.create_isolate(options));
        ASSERT_FALSE(isolate.load_module({beam.data(), beam.size()}));
        EXPECT_EQ(invoke(isolate, "entry", true), (Bytes{'o', 'k'}));
        ASSERT_FALSE(isolate.advance_time(std::chrono::milliseconds(1500)));
        EXPECT_EQ(invoke(isolate, "advanced"), (Bytes{'o', 'k'}));
        EXPECT_EQ(invoke(isolate, "due_timeout"), (Bytes{'o', 'k'}));
        reclaim(isolate);
    }
    EXPECT_FALSE(engine.shutdown(deadline()));
}

TEST(VirtualTime, AutoAdvanceResolvesReceiveTimeoutsAtTheirVirtualDeadline) {
    const auto beam = read_beam(fixture_path.c_str());
    auto engine = take(Engine::create());
    {
        ResourceOverrides options;
        options.virtual_time = VirtualTimeOptions{946684800000, true};
        auto isolate = take(engine.create_isolate(options));
        ASSERT_FALSE(isolate.load_module({beam.data(), beam.size()}));
        EXPECT_EQ(invoke(isolate, "auto_timeout", true), (Bytes{'o', 'k'}));
        reclaim(isolate);
    }
    EXPECT_FALSE(engine.shutdown(deadline()));
}

TEST(VirtualTime, AdvanceRequiresOptInAndNonNegativeDelta) {
    auto engine = take(Engine::create());
    {
        auto isolate = take(engine.create_isolate());
        auto unsupported = isolate.advance_time(std::chrono::milliseconds(1));
        ASSERT_TRUE(unsupported);
        EXPECT_EQ(unsupported->code, ErrorCode::invalid_state);
        auto negative = isolate.advance_time(std::chrono::milliseconds(-1));
        ASSERT_TRUE(negative);
        EXPECT_EQ(negative->code, ErrorCode::invalid_argument);
        reclaim(isolate);
    }
    EXPECT_FALSE(engine.shutdown(deadline()));
}

int main(int argc, char** argv) {
    testing::InitGoogleTest(&argc, argv);
    if (argc != 2) return 2;
    fixture_path = libbeam_test::runfile(argv[1]);
    return RUN_ALL_TESTS();
}
