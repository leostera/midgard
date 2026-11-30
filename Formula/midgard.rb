class Midgard < Formula
  desc "Develop, pack and serve Elixir, Erlang and Gleam workers"
  homepage "https://midgard.leostera.dev"
  license all_of: ["MIT", "Apache-2.0"]
  head "https://github.com/leostera/midgard.git", branch: "main"

  depends_on "rust" => :build if build.head?

  on_macos do
    on_arm do
      url "https://github.com/leostera/midgard/releases/download/v0.5.0/midgard-v0.5.0-aarch64-apple-darwin.tar.gz"
      sha256 "c3c50ef047a66a327714fc6339b55c78f69783334de015c118654fbd1898ed70"
    end
    on_intel do
      url "https://github.com/leostera/midgard/releases/download/v0.5.0/midgard-v0.5.0-x86_64-apple-darwin.tar.gz"
      sha256 "047412a84c922304a3c5a92890c2b1962f29f232d7b00355a1773453d131de00"
    end
  end

  on_linux do
    on_intel do
      url "https://github.com/leostera/midgard/releases/download/v0.5.0/midgard-v0.5.0-x86_64-unknown-linux-gnu.tar.gz"
      sha256 "b048d7d760a3163d31c03c3a9b6d66c5882dabcdc1e4c848037cceb6a2d5f46c"
    end
    on_arm do
      url "https://github.com/leostera/midgard/releases/download/v0.5.0/midgard-v0.5.0-aarch64-unknown-linux-gnu.tar.gz"
      sha256 "85bf797d7b7684aba275c1bb77716fbc09646393d887dc61263dc95f663edf60"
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
    assert_match(/^midgard \d+\.\d+\.\d+/, shell_output("#{bin}/midgard --version"))
  end
end
