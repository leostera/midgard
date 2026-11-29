// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Leandro Ostera <leandro@ostera.io>
// Replays fuzz inputs through a libFuzzer harness without libFuzzer: each
// argument is a file whose bytes go to LLVMFuzzerTestOneInput once. The
// harness aborts on a finding, so exiting 0 means every input passed.
// Fuzzing itself links the harness with -fsanitize=fuzzer instead.
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <iterator>
#include <vector>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size);

// Harnesses with a custom mutator call libFuzzer's; replay never mutates.
extern "C" std::size_t LLVMFuzzerMutate(std::uint8_t*, std::size_t size, std::size_t, unsigned) { return size; }

int main(int argc, char** argv) {
    if (argc < 2) {
        std::cerr << "usage: " << argv[0] << " INPUT...\n";
        return 2;
    }
    for (int i = 1; i < argc; ++i) {
        std::ifstream input(argv[i], std::ios::binary);
        if (!input) {
            std::cerr << "cannot read " << argv[i] << '\n';
            return 2;
        }
        const std::vector<std::uint8_t> bytes{std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
        LLVMFuzzerTestOneInput(bytes.data(), bytes.size());
    }
    return 0;
}
