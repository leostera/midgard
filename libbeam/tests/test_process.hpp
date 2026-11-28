// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Leandro Ostera <leandro@ostera.io>
#pragma once
#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <filesystem>
#include <string>
#include <utility>
#include <variant>
#include <vector>
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <fstream>
#include <thread>
#include <windows.h>
#else
#include <poll.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;
#endif

namespace libbeam_test {
struct Exited { int code; };
struct Signaled { int signal; };
struct ProcessResult {
    std::variant<Exited, Signaled> termination;
    std::string standard_output;
    std::string standard_error;
    // Combined diagnostic text, not a claim about cross-stream ordering.
    std::string output;
    bool exited(int code) const {
        const auto* exit = std::get_if<Exited>(&termination);
        return exit && exit->code == code;
    }
};

inline std::string runfile(const std::string& relative) {
    const char* directory = std::getenv("TEST_SRCDIR");
    const char* workspace = std::getenv("TEST_WORKSPACE");
    if (!directory || !workspace) throw std::runtime_error("Bazel runfiles environment is missing");
    const std::string path = std::string(directory) + "/" + workspace + "/" + relative;
#if defined(_WIN32)
    // A cc_binary's runfile is its .exe.
    std::error_code error;
    if (!relative.empty() && !std::filesystem::exists(path, error) && std::filesystem::exists(path + ".exe", error))
        return path + ".exe";
#endif
    return path;
}

#if !defined(_WIN32)
namespace detail {
inline void checked(int error) {
    if (error) throw std::runtime_error(std::strerror(error));
}
struct Pipe {
    int descriptors[2];
    Pipe() { if (pipe(descriptors)) checked(errno); }
    Pipe(const Pipe&) = delete;
    Pipe& operator=(const Pipe&) = delete;
    void close_end(unsigned index) {
        if (descriptors[index] >= 0) { close(descriptors[index]); descriptors[index] = -1; }
    }
    ~Pipe() { close_end(0); close_end(1); }
};
struct Actions {
    posix_spawn_file_actions_t value;
    Actions() { checked(posix_spawn_file_actions_init(&value)); }
    ~Actions() { posix_spawn_file_actions_destroy(&value); }
    Actions(const Actions&) = delete;
    Actions& operator=(const Actions&) = delete;
};
struct Child {
    pid_t pid = -1;
    Child() = default;
    Child(const Child&) = delete;
    Child& operator=(const Child&) = delete;
    ~Child() {
        // Exception paths must not leave a child blocked on a full pipe.
        if (pid > 0) {
            kill(pid, SIGKILL);
            while (waitpid(pid, nullptr, 0) < 0 && errno == EINTR) {}
        }
    }
    int wait() {
        int status;
        pid_t waited;
        do { waited = waitpid(pid, &status, 0); } while (waited < 0 && errno == EINTR);
        const int error = errno;
        if (waited == pid || (waited < 0 && error == ECHILD)) pid = -1;
        if (waited < 0) checked(error);
        return status;
    }
};
}  // namespace detail

// Spawn only the actual program under test. Bazel owns the overall timeout.
// Drain both pipes concurrently: waiting for stdout EOF before reading stderr
// deadlocks when a child fills stderr while still holding stdout open.
inline ProcessResult run(const std::string& executable, std::vector<std::string> arguments = {}) {
    arguments.insert(arguments.begin(), executable);
    std::vector<char*> argv;
    for (auto& argument : arguments) argv.push_back(argument.data());
    argv.push_back(nullptr);
    detail::Pipe out, err;
    detail::Actions actions;
    detail::checked(posix_spawn_file_actions_adddup2(&actions.value, out.descriptors[1], STDOUT_FILENO));
    detail::checked(posix_spawn_file_actions_adddup2(&actions.value, err.descriptors[1], STDERR_FILENO));
    for (auto* pipe : {&out, &err}) for (int descriptor : pipe->descriptors)
        detail::checked(posix_spawn_file_actions_addclose(&actions.value, descriptor));
    detail::Child child;
    pid_t spawned;
    detail::checked(posix_spawn(&spawned, executable.c_str(), &actions.value, nullptr, argv.data(), environ));
    child.pid = spawned;
    out.close_end(1);
    err.close_end(1);
    std::string streams[2];
    pollfd readers[2]{{out.descriptors[0], POLLIN, 0}, {err.descriptors[0], POLLIN, 0}};
    unsigned remaining = 2;
    while (remaining) {
        int ready;
        do { ready = poll(readers, 2, -1); } while (ready < 0 && errno == EINTR);
        if (ready < 0) detail::checked(errno);
        for (unsigned i = 0; i < 2; ++i) {
            if (!readers[i].revents) continue;
            char buffer[4096];
            ssize_t count;
            do { count = read(readers[i].fd, buffer, sizeof(buffer)); } while (count < 0 && errno == EINTR);
            if (count < 0) detail::checked(errno);
            if (count > 0) streams[i].append(buffer, static_cast<size_t>(count));
            else { readers[i].fd = -1; --remaining; }
        }
    }
    const int status = child.wait();
    ProcessResult result{Exited{0}, std::move(streams[0]), std::move(streams[1]), {}};
    result.output = result.standard_output + result.standard_error;
    if (WIFEXITED(status)) result.termination = Exited{WEXITSTATUS(status)};
    else if (WIFSIGNALED(status)) result.termination = Signaled{WTERMSIG(status)};
    else throw std::runtime_error("Child did not terminate");
    return result;
}
#else
namespace detail {
[[noreturn]] inline void fail(const char* what) {
    throw std::runtime_error(std::string(what) + " failed: " + std::to_string(GetLastError()));
}
inline std::wstring widen(const std::string& text) {
    if (text.empty()) return {};
    const int size = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    if (size <= 0) fail("MultiByteToWideChar");
    std::wstring wide(static_cast<std::size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), wide.data(), size);
    return wide;
}
// The MSVC runtime's argv rules: backslashes double only before a quote.
inline void append_argument(std::wstring& line, const std::wstring& argument) {
    if (!line.empty()) line += L' ';
    if (!argument.empty() && argument.find_first_of(L" \t\n\v\"") == std::wstring::npos) { line += argument; return; }
    line += L'"';
    for (auto it = argument.begin();; ++it) {
        std::size_t slashes = 0;
        while (it != argument.end() && *it == L'\\') { ++it; ++slashes; }
        if (it == argument.end()) { line.append(slashes * 2, L'\\'); break; }
        if (*it == L'"') { line.append(slashes * 2 + 1, L'\\'); line += L'"'; }
        else { line.append(slashes, L'\\'); line += *it; }
    }
    line += L'"';
}
// Tools from @libbeam_host are bash launchers on Windows (bazel/host_tools.bzl).
inline bool is_native_executable(const std::string& path) {
    std::ifstream file(path, std::ios::binary);
    char magic[2] = {0, 0};
    file.read(magic, 2);
    return file.gcount() == 2 && magic[0] == 'M' && magic[1] == 'Z';
}
struct Handle {
    HANDLE value = nullptr;
    Handle() = default;
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    ~Handle() { close(); }
    void close() { if (value && value != INVALID_HANDLE_VALUE) CloseHandle(value); value = nullptr; }
};
inline void make_pipe(Handle& read_end, Handle& write_end) {
    SECURITY_ATTRIBUTES inherit{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    if (!CreatePipe(&read_end.value, &write_end.value, &inherit, 0)) fail("CreatePipe");
    if (!SetHandleInformation(read_end.value, HANDLE_FLAG_INHERIT, 0)) fail("SetHandleInformation");
}
// The CRT's text mode writes "\n" as "\r\n"; OTP and POSIX write "\n".
// Children's output is compared as text, so it is read back the same way.
inline std::string text(std::string bytes) {
    std::string lines;
    lines.reserve(bytes.size());
    for (size_t i = 0; i < bytes.size(); ++i)
        if (!(bytes[i] == '\r' && i + 1 < bytes.size() && bytes[i + 1] == '\n')) lines += bytes[i];
    return lines;
}
inline std::string drain(HANDLE pipe) {
    std::string text;
    char buffer[4096];
    DWORD count = 0;
    while (ReadFile(pipe, buffer, sizeof(buffer), &count, nullptr) && count) text.append(buffer, count);
    return text;
}
}  // namespace detail

// Spawn only the actual program under test. Bazel owns the overall timeout.
// Both pipes drain concurrently, as on POSIX.
inline ProcessResult run(const std::string& executable, std::vector<std::string> arguments = {}) {
    std::string program = executable;
    std::error_code missing;
    if (!std::filesystem::is_regular_file(executable, missing))  // as posix_spawn's ENOENT
        throw std::runtime_error("cannot execute " + executable + ": no such file");
    if (!detail::is_native_executable(executable)) {
        const char* shell = std::getenv("BAZEL_SH");
        program = shell ? shell : "C:/Program Files/Git/usr/bin/bash.exe";
        arguments.insert(arguments.begin(), executable);
    }
    std::wstring line;
    detail::append_argument(line, detail::widen(program));
    for (const auto& argument : arguments) detail::append_argument(line, detail::widen(argument));
    detail::Handle out_read, out_write, err_read, err_write, input;
    detail::make_pipe(out_read, out_write);
    detail::make_pipe(err_read, err_write);
    SECURITY_ATTRIBUTES inherit{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    input.value = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit, OPEN_EXISTING, 0, nullptr);
    if (input.value == INVALID_HANDLE_VALUE) detail::fail("CreateFileW(NUL)");
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdInput = input.value;
    startup.hStdOutput = out_write.value;
    startup.hStdError = err_write.value;
    PROCESS_INFORMATION process{};
    const auto application = detail::widen(program);
    if (!CreateProcessW(application.c_str(), line.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &startup, &process))
        detail::fail("CreateProcessW");
    detail::Handle child, thread;
    child.value = process.hProcess;
    thread.value = process.hThread;
    out_write.close();
    err_write.close();
    input.close();
    std::string error_text;
    std::thread error_reader([&] { error_text = detail::drain(err_read.value); });
    std::string output_text = detail::drain(out_read.value);
    error_reader.join();
    if (WaitForSingleObject(child.value, INFINITE) != WAIT_OBJECT_0) detail::fail("WaitForSingleObject");
    DWORD code = 0;
    if (!GetExitCodeProcess(child.value, &code)) detail::fail("GetExitCodeProcess");
    ProcessResult result{Exited{static_cast<int>(code)}, detail::text(std::move(output_text)),
                         detail::text(std::move(error_text)), {}};
    result.output = result.standard_output + result.standard_error;
    return result;
}
#endif
}  // namespace libbeam_test
