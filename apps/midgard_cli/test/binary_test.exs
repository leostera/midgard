defmodule Midgard.CLI.BinaryTest do
  use ExUnit.Case, async: true

  alias Midgard.CLI.Binary

  test "puts the project's flags first, and lets a flag in the arguments win" do
    flags = ~w(--app hello --entry Hello --env dev)
    args = ~w(--entry=Other --listen 127.0.0.1:0)

    assert Binary.arguments("dev", ["--exit-on-stdin-close"], flags, args) ==
             Enum.map(
               ~w(dev --exit-on-stdin-close --app hello --env dev --entry=Other --listen 127.0.0.1:0),
               &String.to_charlist/1
             )

    assert Binary.arguments("dev", ["--exit-on-stdin-close"], [], ["--exit-on-stdin-close"]) ==
             [~c"dev", ~c"--exit-on-stdin-close"]
  end

  test "packs against this Mix's environment and toolchain" do
    flags = Binary.pack_flags(%Midgard.Project{midgard: "0.6", app: :hello})
    assert ["--app", "hello", "--env", "test", "--otp-root", otp, "--elixir-root", elixir] = flags
    assert File.dir?(Path.join(otp, "lib"))
    assert File.dir?(Path.join(elixir, "lib/elixir/ebin"))
  end

  test "pins the archive's own MAJOR.MINOR" do
    assert Binary.default_pin() =~ ~r/\A\d+\.\d+\z/
  end
end
