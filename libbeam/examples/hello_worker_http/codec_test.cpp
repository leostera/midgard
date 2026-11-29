// SPDX-License-Identifier: Apache-2.0
// Run the bridge's codec self-check as a test. This does not start an
// Isolate or claim that the full closure is admitted.
#include <cerrno>
#include <cstring>
#include <iostream>
#include <unistd.h>

int main(int argc, char** argv) {
    if (argc != 2) {
        std::cerr << "usage: codec_test BRIDGE\n";
        return 2;
    }
    ::execl(argv[1], "bridge", "--self-check", static_cast<char*>(nullptr));
    std::cerr << "could not run bridge codec check: " << std::strerror(errno) << '\n';
    return 1;
}
