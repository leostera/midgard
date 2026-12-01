defmodule MidgardBinTest do
  # Changes HOME, MIDGARD_BIN and MIDGARD_RELEASES_URL, which the whole VM shares.
  use ExUnit.Case, async: false

  @canonical Path.expand("../../../packages/rebar3_midgard/src/midgard_bin.erl", __DIR__)

  test "is the same module rebar3_midgard carries" do
    if File.regular?(@canonical) do
      assert File.read!(Path.expand("../src/midgard_bin.erl", __DIR__)) == File.read!(@canonical),
             "edit packages/rebar3_midgard/src/midgard_bin.erl, then copy it to apps/midgard_cli/src/"
    end
  end

  test "pins name one release" do
    assert :midgard_bin.release("0.6") == {:ok, ~c"0.6.0"}
    assert :midgard_bin.release("0.6.0") == {:ok, ~c"0.6.0"}
    assert {:error, message} = :midgard_bin.release("0.6.1")
    assert message =~ "releases are MAJOR.MINOR"
    assert {:error, _} = :midgard_bin.release("latest")
  end

  test "knows the release targets" do
    target = fn os, architecture, processor ->
      :midgard_bin.target(os, String.to_charlist(architecture), String.to_charlist(processor))
    end

    assert target.({:unix, :darwin}, "aarch64-apple-darwin24.1.0", "") ==
             {:ok, ~c"aarch64-apple-darwin"}

    assert target.({:unix, :darwin}, "x86_64-apple-darwin21.0.0", "") ==
             {:ok, ~c"x86_64-apple-darwin"}

    assert target.({:unix, :linux}, "x86_64-pc-linux-gnu", "") ==
             {:ok, ~c"x86_64-unknown-linux-gnu"}

    assert target.({:unix, :linux}, "aarch64-unknown-linux-gnu", "") ==
             {:ok, ~c"aarch64-unknown-linux-gnu"}

    assert target.({:win32, :nt}, "win32", "AMD64") == {:ok, ~c"x86_64-pc-windows-msvc"}
    assert {:error, message} = target.({:unix, :linux}, "x86_64-alpine-linux-musl", "")
    assert message =~ "no download for x86_64-alpine-linux-musl"
    assert message =~ "MIDGARD_BIN"
    assert {:error, _} = target.({:unix, :freebsd}, "amd64-portbld-freebsd14.1", "")
  end

  test "reads sha256sum's format" do
    sums =
      "#{String.duplicate("A", 64)}  midgard-v0.6.0-x.tar.gz\r\n#{String.duplicate("b", 64)} *other.zip\n"

    assert :midgard_bin.checksum(sums, ~c"midgard-v0.6.0-x.tar.gz") ==
             {:ok, String.duplicate("a", 64) |> String.to_charlist()}

    assert :midgard_bin.checksum(sums, ~c"other.zip") ==
             {:ok, String.duplicate("b", 64) |> String.to_charlist()}

    assert :midgard_bin.checksum(sums, ~c"missing") == :error
  end

  describe "downloads" do
    @describetag :unix

    setup do
      root = Path.join(System.tmp_dir!(), "midgard-bin-#{System.unique_integer([:positive])}")
      File.mkdir_p!(Path.join(root, "home"))

      saved =
        for name <- ~w(HOME XDG_CACHE_HOME MIDGARD_BIN MIDGARD_RELEASES_URL),
            do: {name, System.get_env(name)}

      System.put_env("HOME", Path.join(root, "home"))
      System.put_env("XDG_CACHE_HOME", Path.join(root, "home/.cache"))
      System.delete_env("MIDGARD_BIN")

      on_exit(fn ->
        for {name, value} <- saved,
            do: if(value, do: System.put_env(name, value), else: System.delete_env(name))

        File.rm_rf!(root)
      end)

      %{root: root}
    end

    test "installs a release whose archive matches its checksum, once", %{root: root} do
      release(root, "6.6.0", says: "midgard 6.6.0")
      lines = collect()

      assert {:ok, binary} = :midgard_bin.find("6.6", lines.report)

      assert to_string(binary) ==
               Path.join([to_string(:midgard_bin.cache_dir()), "6.6.0", "midgard"])

      assert [line] = lines.taken.()
      assert line =~ ~r/\A✓ midgard 6\.6\.0 \(\S+\) \d+\.\d kB \d+\.\ds\z/

      assert {:ok, ^binary} = :midgard_bin.find("6.6", lines.report)
      assert lines.taken.() == [], "the second find is the cached binary"
      assert File.ls!(Path.dirname(to_string(binary))) |> Enum.sort() == ["LICENSE", "midgard"]
    end

    test "installs nothing that doesn't match the release", %{root: root} do
      release(root, "6.7.0", says: "midgard 6.7.0", checksum: String.duplicate("0", 64))
      assert {:error, message} = :midgard_bin.find("6.7", collect().report)
      assert message =~ "doesn't match midgard 6.7.0's SHA256SUMS"
      assert message =~ "nothing was installed"

      release(root, "6.8.0", says: "midgard 6.9.0")
      assert {:error, message} = :midgard_bin.find("6.8", collect().report)
      assert message =~ "the midgard 6.8.0 download says it is 6.9.0"

      assert File.ls!(to_string(:midgard_bin.cache_dir())) == [],
             "no staged copies are left behind"

      assert {:error, message} = :midgard_bin.find("6.9", collect().report)
      assert message =~ "midgard 6.9.0 isn't released"
    end

    test "runs MIDGARD_BIN when it's set, without downloading", %{root: root} do
      script = Path.join(root, "midgard")

      File.write!(
        script,
        "#!/bin/sh\nprintf '%s\\n' \"$PWD\" \"$@\" > #{Path.join(root, "ran")}\nexit 3\n"
      )

      File.chmod!(script, 0o755)
      System.put_env("MIDGARD_BIN", script)
      System.put_env("MIDGARD_RELEASES_URL", "http://127.0.0.1:9")

      assert {:ok, binary} = :midgard_bin.find("6.6", collect().report)
      assert to_string(binary) == script

      assert :midgard_bin.run(
               binary,
               [~c"dev", ~c"--listen", ~c"127.0.0.1:0"],
               String.to_charlist(root)
             ) == 3

      [directory | args] =
        root |> Path.join("ran") |> File.read!() |> String.split("\n", trim: true)

      assert Path.basename(directory) == Path.basename(root),
             "it runs in the directory it's given"

      assert args == ["dev", "--listen", "127.0.0.1:0"]
    end
  end

  # A release on 127.0.0.1, as GitHub lays one out: vVERSION/SHA256SUMS and
  # an archive per target holding a stand-in binary that prints `says`.
  defp release(root, version, options) do
    releases = Path.join(root, "releases")
    directory = Path.join(releases, "v#{version}")
    staging = Path.join(root, "staging-#{version}")
    File.mkdir_p!(directory)
    File.mkdir_p!(staging)
    File.write!(Path.join(staging, "midgard"), "#!/bin/sh\necho '#{options[:says]}'\n")
    File.chmod!(Path.join(staging, "midgard"), 0o755)
    File.write!(Path.join(staging, "LICENSE"), "MIT\n")

    {:ok, target} = :midgard_bin.target()
    name = :midgard_bin.archive_name(String.to_charlist(version), target) |> to_string()
    archive = Path.join(directory, name)

    files =
      for file <- ["midgard", "LICENSE"],
          do: {String.to_charlist(file), String.to_charlist(Path.join(staging, file))}

    :ok = :erl_tar.create(String.to_charlist(archive), files, [:compressed])

    checksum =
      options[:checksum] ||
        Base.encode16(:crypto.hash(:sha256, File.read!(archive)), case: :lower)

    File.write!(Path.join(directory, "SHA256SUMS"), "#{checksum}  #{name}\n")
    System.put_env("MIDGARD_RELEASES_URL", serve(releases))
  end

  defp serve(directory) do
    :inets.start()

    {:ok, server} =
      :inets.start(:httpd,
        port: 0,
        bind_address: {127, 0, 0, 1},
        server_name: ~c"127.0.0.1",
        server_root: String.to_charlist(directory),
        document_root: String.to_charlist(directory)
      )

    on_exit(fn -> :inets.stop(:httpd, server) end)
    "http://127.0.0.1:#{:httpd.info(server)[:port]}"
  end

  defp collect do
    {:ok, agent} = Agent.start_link(fn -> [] end)

    %{
      report: fn line -> Agent.update(agent, &[IO.chardata_to_string(line) | &1]) end,
      taken: fn -> Agent.get_and_update(agent, &{Enum.reverse(&1), []}) end
    }
  end
end
