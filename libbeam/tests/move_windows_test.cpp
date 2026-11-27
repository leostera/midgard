// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Leandro Ostera <leandro@ostera.io>
// The loader's fused register-window moves keep every operand in place.
#include <libbeam/engine.hpp>
#include "test_process.hpp"
#include <chrono>
#include <fstream>
#include <gtest/gtest.h>
#include <iterator>
#include <stdexcept>
#include <string>

namespace {
using namespace libbeam;
std::string fixture_path;

template<class T> T take(Result<T> result) {
    if (const auto* error = std::get_if<Error>(&result)) throw std::runtime_error(error->message);
    return std::get<T>(std::move(result));
}

// move_windows:run/1 reverses 2, 3, 4 and 5 arguments through Y registers,
// exercising move_window2..5 and move_src_window2..4. The expected bytes are
// what OTP returns for the same module.
TEST(MoveWindows, FusedMovesMatchOtp) {
    auto engine = take(Engine::create());
    {
        auto isolate = take(engine.create_isolate());
        std::ifstream input(fixture_path, std::ios::binary);
        ASSERT_TRUE(input) << fixture_path;
        const Bytes beam{std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
        ASSERT_FALSE(isolate.load_module({beam.data(), beam.size()}));
        auto call = take(isolate.start("move_windows", "run", {}));
        const auto out = take(call.wait_until(std::chrono::steady_clock::now() + std::chrono::seconds(30)));
        const Bytes expected{2, 1, 3, 2, 1, 4, 3, 2, 1, 5, 4, 3, 2, 1};
        EXPECT_EQ(out, expected);
        auto reclamation = take(isolate.stop());
        EXPECT_FALSE(reclamation.wait_until(std::chrono::steady_clock::now() + std::chrono::seconds(30)));
    } // shutdown needs every handle released
    EXPECT_FALSE(engine.shutdown(std::chrono::steady_clock::now() + std::chrono::seconds(30)));
}
} // namespace

int main(int argc, char** argv) {
    testing::InitGoogleTest(&argc, argv);
    if (argc != 2) return 2;
    fixture_path = libbeam_test::runfile(argv[1]);
    return RUN_ALL_TESTS();
}
