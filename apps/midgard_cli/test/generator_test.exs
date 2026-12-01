defmodule Midgard.CLI.GeneratorTest do
  use ExUnit.Case, async: true

  test "creates a complete worker project without overwriting existing files" do
    destination =
      Path.join(
        Path.expand(System.tmp_dir!()),
        "midgard-new-#{System.unique_integer([:positive])}"
      )

    root = Midgard.CLI.Generator.default_root()

    try do
      assert {:ok, ^destination} = Midgard.CLI.Generator.generate("my_worker", destination, root)

      pin = Midgard.CLI.Binary.default_pin()

      assert {:ok, %Midgard.Project{midgard: ^pin, app: :my_worker, entry: MyWorker}} =
               Midgard.Project.load(destination, "0.0")

      refute File.exists?(Path.join(destination, "midgard.config.exs"))
      mix = File.read!(Path.join(destination, "mix.exs"))
      refute mix =~ "packer"
      assert mix =~ ~s(elixir: "~> 1.21.0-dev")
      worker = File.read!(Path.join(destination, "lib/my_worker.ex"))
      assert worker =~ "Midgard.Worker"
      assert worker =~ ~s|def handle_request(%Midgard.Request{method: "GET", path: "/"}) do|
      assert worker =~ ~s({200, "Hello Joe!"})

      assert File.read!(Path.join(destination, "lib/my_worker/greeting.ex")) =~
               "defmodule MyWorker.Greeting"

      assert File.regular?(Path.join(destination, "test/my_worker_test.exs"))
      assert {:error, reason} = Midgard.CLI.Generator.generate("my_worker", destination, root)
      assert reason =~ "already exists"
    after
      File.rm_rf!(destination)
    end
  end

  test "Git archive generator pins the SDK to the archive's revision" do
    revision = String.duplicate("a", 40)

    destination =
      Path.join(
        Path.expand(System.tmp_dir!()),
        "midgard-git-new-#{System.unique_integer([:positive])}"
      )

    try do
      assert {:ok, ^destination} =
               Midgard.CLI.Generator.generate_from_git("git_worker", destination, revision)

      mix = File.read!(Path.join(destination, "mix.exs"))
      assert length(String.split(mix, ~s(ref: "#{revision}"))) == 2
      assert mix =~ ~s(subdir: "apps/midgard")
      refute mix =~ "packer"
      refute mix =~ ":midgard_cli"

      assert {:error, _} =
               Midgard.CLI.Generator.generate_from_git("bad", "/tmp/unused", "not-a-sha")
    after
      File.rm_rf!(destination)
    end
  end

  test "Hex archive generator pins the SDK at the archive's MAJOR.MINOR" do
    destination =
      Path.join(
        Path.expand(System.tmp_dir!()),
        "midgard-hex-new-#{System.unique_integer([:positive])}"
      )

    try do
      assert {:ok, ^destination} =
               Midgard.CLI.Generator.generate_from_hex("hex_worker", destination)

      pin = Midgard.CLI.Binary.default_pin()
      mix = File.read!(Path.join(destination, "mix.exs"))
      assert mix =~ ~s({:midgard, "~> #{pin}"})
      refute mix =~ "packer"
      refute mix =~ ":midgard_cli"
      assert File.read!(Path.join(destination, "midgard.exs")) =~ ~s(midgard: "#{pin}")
    after
      File.rm_rf!(destination)
    end
  end

  test "rejects unsafe names and a missing checkout" do
    root = Midgard.CLI.Generator.default_root()
    assert {:error, _} = Midgard.CLI.Generator.generate("../bad", "/tmp/nope", root)
    assert {:error, _} = Midgard.CLI.Generator.generate("good", "/tmp/nope", "/missing")
  end
end
