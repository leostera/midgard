defmodule Midgard.CLI.Binary do
  @moduledoc """
  Runs the `midgard` binary a project pins (RFD0010). Every task but
  `mix midgard.new` is this: find the binary, downloading it the first time,
  and run one of its commands in the project with stdio passed through.
  """

  @version Mix.Project.config()[:version]

  @doc "The MAJOR.MINOR of this archive, which projects without a pin run."
  def default_pin do
    [major, minor | _] = String.split(@version, ".")
    "#{major}.#{minor}"
  end

  @doc "The project in the current directory, from its `midgard.exs`."
  def project! do
    case Midgard.Project.load(File.cwd!(), default_pin()) do
      {:ok, project} -> project
      {:error, message} -> Mix.raise(message)
    end
  end

  @doc "The binary `project` pins, downloaded when it isn't cached yet."
  def find!(%Midgard.Project{midgard: pin}) do
    # Progress, not output: stdout stays the binary's, or the path.
    report = fn line ->
      line = IO.chardata_to_string(line)
      unicode? = :io.getopts(:standard_error)[:encoding] == :unicode
      IO.puts(:stderr, if(unicode?, do: line, else: String.replace(line, "✓", "+")))
    end

    case :midgard_bin.find(pin, report) do
      {:ok, path} -> List.to_string(path)
      {:error, message} -> Mix.raise(message)
    end
  end

  @doc """
  Runs `midgard COMMAND` with `args`, and exits with its status when it
  fails. With `packs: true`, the project's worker flags and this Mix's
  environment and toolchain come first, so the binary packs what this Mix
  built; a flag in `args` wins over the same one from the project. With
  `follows: true`, the binary exits when this Mix does, however it exits.
  With `compile: true`, the project compiles first.
  """
  def run!(command, args, options \\ []) do
    project = project!()
    binary = find!(project)
    flags = if options[:packs], do: pack_flags(project), else: []
    switches = if options[:follows], do: ["--exit-on-stdin-close"], else: []
    arguments = arguments(command, switches, flags, args)

    # Compiling prunes the code path down to the project's, this archive's
    # included, so everything the run needs is loaded before it.
    if options[:compile], do: Mix.Task.run("compile")

    case :midgard_bin.run(String.to_charlist(binary), arguments, String.to_charlist(File.cwd!())) do
      0 -> :ok
      status -> exit({:shutdown, status})
    end
  end

  @doc false
  def pack_flags(project) do
    Midgard.Project.flags(project) ++
      ["--env", Atom.to_string(Mix.env())] ++
      Enum.map(:midgard_bin.toolchain(), &List.to_string/1)
  end

  @doc false
  # `switches` take no value; `flags` are flag and value pairs.
  def arguments(command, switches, flags, args) do
    given = MapSet.new(args, &(&1 |> String.split("=", parts: 2) |> hd()))
    switches = Enum.reject(switches, &MapSet.member?(given, &1))

    flags =
      flags
      |> Enum.chunk_every(2)
      |> Enum.reject(fn [flag, _value] -> MapSet.member?(given, flag) end)
      |> Enum.concat()

    Enum.map([command | switches ++ flags ++ args], &String.to_charlist/1)
  end
end
