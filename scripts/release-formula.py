#!/usr/bin/env python3
"""Write the Homebrew formula for a release from its archives.

    scripts/release-formula.py VERSION DIRECTORY > Formula/midgard.rb

DIRECTORY holds the release's midgard-vVERSION-TARGET.tar.gz archives; the
formula pins each one's SHA-256. The release workflow runs this and commits
the result to Formula/midgard.rb.
"""
import hashlib
import pathlib
import re
import sys

version, directory = sys.argv[1], pathlib.Path(sys.argv[2])
# Releases are MAJOR.MINOR.0: we don't release patch versions (RELEASING.md).
if not re.fullmatch(r"[0-9]+\.[0-9]+\.0", version):
    raise SystemExit(f"expected a release version, MAJOR.MINOR.0, not {version!r}")

targets = [
    "aarch64-apple-darwin",
    "x86_64-apple-darwin",
    "x86_64-unknown-linux-gnu",
    "aarch64-unknown-linux-gnu",
]
stanzas = {}
for target in targets:
    name = f"midgard-v{version}-{target}.tar.gz"
    checksum = hashlib.sha256((directory / name).read_bytes()).hexdigest()
    url = f"https://github.com/leostera/midgard/releases/download/v{version}/{name}"
    stanzas[target] = f'url "{url}"\n      sha256 "{checksum}"'

print(f'''class Midgard < Formula
  desc "Develop, pack and serve Elixir, Erlang and Gleam workers"
  homepage "https://midgard.leostera.dev"
  license all_of: ["MIT", "Apache-2.0"]
  head "https://github.com/leostera/midgard.git", branch: "main"

  depends_on "rust" => :build if build.head?

  on_macos do
    on_arm do
      {stanzas["aarch64-apple-darwin"]}
    end
    on_intel do
      {stanzas["x86_64-apple-darwin"]}
    end
  end

  on_linux do
    on_intel do
      {stanzas["x86_64-unknown-linux-gnu"]}
    end
    on_arm do
      {stanzas["aarch64-unknown-linux-gnu"]}
    end
  end

  def install
    if build.head?
      system "cargo", "install", "--locked", "--path", "runtime/crates/midgard", "--root", prefix
    else
      bin.install "midgard"
    end
  end

  def caveats
    <<~EOS
      `midgard dev` and `midgard pack` build your project with its own tools
      and read OTP from the `erl` on your PATH. They need OTP 29.
    EOS
  end

  test do
    assert_match(/^midgard \\d+\\.\\d+\\.\\d+/, shell_output("#{{bin}}/midgard --version"))
  end
end
''', end="")
