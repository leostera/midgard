// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Leandro Ostera <leandro@ostera.io>
#pragma once
#include <atomic>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <random>
#include <stdexcept>
#include <string>

namespace libbeam_test {
// A fresh directory under Bazel's TEST_TMPDIR, as mkdtemp makes, portably:
// create_directory fails on an existing path.
inline std::filesystem::path make_unique_directory(const std::string& prefix) {
    const char* temporary = std::getenv("TEST_TMPDIR");
    if (!temporary) throw std::runtime_error("Bazel TEST_TMPDIR is missing");
    static std::atomic<unsigned> created{0};
    std::random_device random;
    for (unsigned attempt = 0; attempt < 100; ++attempt) {
        const auto candidate = std::filesystem::path(temporary) /
            (prefix + "-" + std::to_string(random()) + "-" + std::to_string(created++));
        std::error_code error;
        if (std::filesystem::create_directory(candidate, error)) return candidate;
    }
    throw std::runtime_error("Cannot create test directory");
}

class TestDirectory {
public:
    TestDirectory() : root_(make_unique_directory("fixture")) {}
    ~TestDirectory() {
        std::error_code error;
        std::filesystem::remove_all(root_, error);
    }
    TestDirectory(const TestDirectory&) = delete;
    TestDirectory& operator=(const TestDirectory&) = delete;
    const std::filesystem::path& root() const { return root_; }
    std::filesystem::path write(const std::string& name, const std::string& contents) const {
        const std::filesystem::path relative(name);
        if (relative.empty() || relative.has_root_path()) throw std::invalid_argument("Invalid fixture path");
        for (const auto& part : relative) if (part == "..") throw std::invalid_argument("Escaping fixture path");
        auto path = root_ / relative;
        std::filesystem::create_directories(path.parent_path());
        std::ofstream stream(path, std::ios::binary);
        stream << contents;
        stream.close();
        if (!stream) throw std::runtime_error("Cannot write fixture " + path.string());
        return path;
    }
private:
    std::filesystem::path root_;
};
}  // namespace libbeam_test
