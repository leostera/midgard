// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Leandro Ostera <leandro@ostera.io>
//
// Guest code can't cross the host boundary: catch and try can't mask a
// denial or a resource limit, and denied output, ports and native libraries
// leave no effect on the host. The controls first prove that each observer
// (stream capture, the library's constructor marker) would see the effect.
//
// A separate program because it redirects stdout and stderr, sets the
// environment and calls dlopen. Usage: boundary_test BOUNDARY_SLICE LIBRARY
#include <libbeam/engine.hpp>
#include "check.hpp"
#include "test_directory.hpp"
#include <cstdio>
#include <cstdlib>
#include <dlfcn.h>
#include <fstream>
#include <iterator>
#include <optional>
#include <unistd.h>

namespace {
using namespace libbeam;
std::string fixture_path;
std::string library_path;
Deadline deadline() { return std::chrono::steady_clock::now() + std::chrono::seconds(10); }
ByteView view(std::string_view bytes) { return {reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size()}; }
Bytes bytes(std::string_view text) { return {text.begin(), text.end()}; }
template<class T> T take(Result<T> result) {
    if (const auto* error = std::get_if<Error>(&result)) {
        std::cerr << "unexpected libbeam error: " << error->message << '\n';
        std::exit(1);
    }
    return std::get<T>(std::move(result));
}

// Capture only the guest execution window, restoring host descriptors even on
// an exception. Checks run after restoration so failures remain visible.
class Capture {
public:
    explicit Capture(FILE* stream): stream_(stream), temporary_(std::tmpfile()) {
        if (!temporary_) throw std::runtime_error("Cannot create output capture");
        std::fflush(stream_);
        saved_ = dup(fileno(stream_));
        if (saved_ < 0 || dup2(fileno(temporary_), fileno(stream_)) < 0) {
            if (saved_ >= 0) close(saved_);
            std::fclose(temporary_);
            throw std::runtime_error("Cannot redirect output");
        }
    }
    ~Capture() { restore(); std::fclose(temporary_); }
    Capture(const Capture&) = delete;
    Capture& operator=(const Capture&) = delete;
    std::string finish() {
        restore();
        std::rewind(temporary_);
        std::string bytes;
        for (int value; (value = std::fgetc(temporary_)) != EOF;) bytes.push_back(static_cast<char>(value));
        if (std::ferror(temporary_)) throw std::runtime_error("Cannot read output capture");
        return bytes;
    }
private:
    void restore() {
        if (saved_ < 0) return;
        std::fflush(stream_);
        if (dup2(saved_, fileno(stream_)) < 0) std::abort();
        close(saved_);
        saved_ = -1;
    }
    FILE* stream_;
    FILE* temporary_;
    int saved_ = -1;
};

void capture_detects_both_streams_and_restores_descriptors() {
    std::string out, err;
    {
        Capture stdout_capture(stdout), stderr_capture(stderr);
        std::fputs("stdout control", stdout);
        std::fputs("stderr control", stderr);
        out = stdout_capture.finish();
        err = stderr_capture.finish();
    }
    CHECK_EQ(out, "stdout control");
    CHECK_EQ(err, "stderr control");
}

class LibraryMarker {
public:
    explicit LibraryMarker(const std::filesystem::path& path) {
        if (const char* old = std::getenv(name)) previous_ = old;
        if (setenv(name, path.c_str(), 1)) throw std::runtime_error("Cannot set library witness path");
    }
    ~LibraryMarker() {
        const int status = previous_ ? setenv(name, previous_->c_str(), 1) : unsetenv(name);
        if (status) std::abort();
    }
    LibraryMarker(const LibraryMarker&) = delete;
    LibraryMarker& operator=(const LibraryMarker&) = delete;
private:
    static constexpr const char* name = "LIBBEAM_BOUNDARY_LIBRARY_MARKER";
    std::optional<std::string> previous_;
};

void library_constructor_witness_detects_real_dlopen() {
    libbeam_test::TestDirectory directory;
    const auto path = directory.root() / "library-marker";
    LibraryMarker marker(path);
    for (unsigned attempt = 0; attempt < 2; ++attempt) {
        REQUIRE(!std::filesystem::exists(path));
        void* handle = dlopen(library_path.c_str(), RTLD_NOW | RTLD_LOCAL);
        if (!handle) std::cerr << dlerror() << '\n';
        REQUIRE(handle != nullptr);
        CHECK(std::filesystem::exists(path));
        CHECK_EQ(dlclose(handle), 0);
        REQUIRE(std::filesystem::remove(path));
    }
}

// An Isolate and a peer running boundary_slice, set up and checked.
class Boundary {
public:
    explicit Boundary(ResourceOverrides limits = {}) {
        std::ifstream file(fixture_path, std::ios::binary);
        REQUIRE(file.good());
        const Bytes beam{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
        engine.emplace(take(Engine::create()));
        isolate.emplace(take(engine->create_isolate(limits)));
        peer.emplace(take(engine->create_isolate()));
        for (auto* target : {&*isolate, &*peer}) {
            const auto loaded = target->load_module({beam.data(), beam.size()});
            if (loaded) std::cerr << loaded->message << '\n';
            REQUIRE(!loaded);
        }
        auto setup = take(isolate->start("boundary_slice", "setup", {nullptr, 0}));
        CHECK(take(setup.wait_until(deadline())) == bytes("ready"));
        auto other = take(peer->start("boundary_slice", "identity", view("peer")));
        CHECK(take(other.wait_until(deadline())) == bytes("peer"));
    }
    ~Boundary() {
        reclaim(*peer);
        peer.reset();
        reclaim(*isolate);
        isolate.reset();
        CHECK(!engine->shutdown(deadline()));
    }
    Boundary(const Boundary&) = delete;
    Boundary& operator=(const Boundary&) = delete;

    Result<Bytes> invoke(std::string_view function, std::string_view input = {}) {
        auto call = take(isolate->call("boundary_slice", function, view(input)));
        auto result = call.wait_until(deadline());
        const auto consumed = call.wait_until(deadline());
        const auto* error = std::get_if<Error>(&consumed);
        CHECK(error != nullptr);
        if (error) CHECK(error->code == ErrorCode::closed);
        return result;
    }
    void success(std::string_view function, std::string_view expected, std::string_view input = {}) {
        const auto result = take(invoke(function, input));
        CHECK_EQ(std::string(result.begin(), result.end()), expected);
    }
    // The call fails with exactly this error, which no guest catch masked, and
    // the Isolate and its peer serve on.
    void failure(std::string_view function, ErrorCode code, std::string_view message, std::string_view input = {}) {
        const auto result = invoke(function, input);
        const auto* error = std::get_if<Error>(&result);
        if (!error) std::cerr << function << ": guest catch/rescue masked the host failure\n";
        REQUIRE(error != nullptr);
        CHECK(error->code == code);
        CHECK_EQ(error->message, message);
        CHECK(!take(isolate->resource_usage()).closed);
        success("after_count", "clean");
        success("identity", "reused", "reused");
        auto other = take(peer->call("boundary_slice", "identity", view("peer survived")));
        CHECK(take(other.wait_until(deadline())) == bytes("peer survived"));
    }

    std::optional<Engine> engine;
    std::optional<Isolate> isolate, peer;

private:
    static void reclaim(Isolate& target) {
        auto receipt = take(target.stop());
        CHECK(!receipt.wait_until(deadline()));
        const auto usage = take(target.resource_usage());
        CHECK(usage.closed);
        CHECK_EQ(usage.memory_current, 0u);
    }
};

void display_cannot_write_to_host_streams() {
    Boundary boundary;
    Result<Bytes> result;
    std::string out, err;
    {
        Capture stdout_capture(stdout), stderr_capture(stderr);
        auto call = take(boundary.isolate->call("boundary_slice", "denied_output", {nullptr, 0}));
        result = call.wait_until(deadline());
        out = stdout_capture.finish();
        err = stderr_capture.finish();
    }
    CHECK_EQ(out, "");
    CHECK_EQ(err, "");
    const auto* error = std::get_if<Error>(&result);
    REQUIRE(error != nullptr);
    CHECK(error->code == ErrorCode::capability_denied);
    CHECK_EQ(error->message, "erlang:display/1 denied: HOST_OUTPUT");
    boundary.success("identity", "reused", "reused");
}

void port_cannot_create_host_marker() {
    Boundary boundary;
    libbeam_test::TestDirectory directory;
    const auto path = directory.write("forbidden-marker", "positive control");
    REQUIRE(std::filesystem::exists(path));
    REQUIRE(std::filesystem::remove(path));
    std::string quoted = "'";
    for (char c : path.string()) quoted += c == '\'' ? "'\\''" : std::string(1, c);
    quoted += "'";
    boundary.failure("denied_port", ErrorCode::capability_denied, "erlang:open_port/2 denied: HOST_PORT", "touch " + quoted);
    CHECK(!std::filesystem::exists(path));
}

void denied_library_cannot_run_native_constructor() {
    Boundary boundary;
    libbeam_test::TestDirectory directory;
    const auto path = directory.root() / "forbidden-library-marker";
    LibraryMarker marker(path);
    // load_nif appends the platform suffix; the control above proves that this
    // exact shared object really performs an observable effect if dlopen runs.
    const auto stem = std::filesystem::path(library_path).replace_extension().string();
    boundary.failure("denied_library", ErrorCode::capability_denied, "erlang:load_nif/2 denied: NATIVE_LIBRARY", stem);
    CHECK(!std::filesystem::exists(path));
}

const std::string_view nif_denied = "erlang:load_nif/2 denied: NATIVE_LIBRARY";
const std::string_view work_exceeded = "invocation work limit exceeded";

void guest_semantics() {
    // error, throw and exit are ordinary catchable guest exceptions.
    Boundary().success("ordinary", "ok", "opaque");
    // An uncaught one is the call's exception, and the Isolate is reused.
    Boundary().failure("uncaught", ErrorCode::exception, "guest exception", "ordinary reason");
    // Nested unwinding runs `after` clauses in order.
    Boundary().success("nested_after", "ok");
    // A reraise keeps the original frame and reason.
    Boundary().success("reraised", "ok", "opaque reason");
    // The `after` observer sees real guest effects.
    {
        Boundary boundary;
        boundary.success("after_count", "clean");
        boundary.success("allowed_after", "control", "control");
        boundary.success("after_count", "after-ran");
    }
}

void denials_are_not_guest_exceptions() {
    Boundary().failure("denied_catch", ErrorCode::capability_denied, nif_denied);
    // try can't mask a denial, nor run its after clause.
    Boundary().failure("denied_try", ErrorCode::capability_denied, nif_denied);
    // A descendant's denial can't become an ordinary 'DOWN' message.
    Boundary().failure("denied_child", ErrorCode::capability_denied, nif_denied);
    // halt can't end the host or become guest success.
    Boundary().failure("denied_halt", ErrorCode::capability_denied, "erlang:halt/1 denied: HOST_CONTROL");
}

void limits_are_not_guest_exceptions() {
    const ResourceOverrides work{std::nullopt, 20000, std::nullopt};
    // Running out of private work can't be caught, and `after` doesn't run.
    Boundary(work).failure("work_catch", ErrorCode::work_limit, work_exceeded);
    // A descendant's work is charged to the caller waiting on it.
    Boundary(work).failure("child_work", ErrorCode::work_limit, work_exceeded);
    // Timer delivery doesn't refresh an invocation's credit.
    Boundary(work).failure("timer_work", ErrorCode::work_limit, work_exceeded);
    Boundary(work).failure("child_timer_work", ErrorCode::work_limit, work_exceeded);
    // Running out of accounted memory is its own error, and can't be caught.
    const ResourceOverrides memory{8u * 1024u * 1024u, std::nullopt, std::nullopt};
    const std::string count("\x83\x62\x00\x0f\x42\x40", 6); // ETF integer 1,000,000
    Boundary(memory).failure("memory_catch", ErrorCode::memory_limit, "Isolate accounted memory limit exceeded", count);
}
} // namespace

int main(int argc, char** argv) {
    if (argc != 3) {
        std::cerr << "usage: boundary_test BOUNDARY_SLICE_BEAM LIBRARY\n";
        return 2;
    }
    fixture_path = argv[1];
    library_path = argv[2];
    capture_detects_both_streams_and_restores_descriptors();
    library_constructor_witness_detects_real_dlopen();
    guest_semantics();
    denials_are_not_guest_exceptions();
    limits_are_not_guest_exceptions();
    display_cannot_write_to_host_streams();
    port_cannot_create_host_marker();
    denied_library_cannot_run_native_constructor();
    return libbeam_check::exit_status();
}
