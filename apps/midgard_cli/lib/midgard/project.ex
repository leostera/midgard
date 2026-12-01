defmodule Midgard.Project do
  @moduledoc """
  A project's `midgard.exs`: which `midgard` binary its tasks run, and which
  worker it holds.

      defmodule HelloWorker.Midgard do
        use Midgard.Project

        def project do
          [
            midgard: "0.6",
            workers: [hello_worker: [entry: HelloWorker]]
          ]
        end
      end

  `midgard:` pins the binary, by MAJOR.MINOR. Everyone who runs
  `mix midgard.dev` in the project gets that version, whatever version of
  this archive they installed. It defaults to the archive's own version.

  `workers:` names the application to pack and, optionally, its entry module
  (`entry:`, an Elixir alias or an Erlang module), its entry `function:` and
  its `protocol:` (`"midgard.bytes.v1"` or `"raw.bytes.v1"`). Each defaults as
  `midgard pack` defaults it: the application's own module, `__midgard_call__`
  for Elixir modules and `handle` otherwise, and `"midgard.bytes.v1"`.

  The module lives in the archive, not in the SDK, so it never ships inside
  a worker.
  """

  @callback project() :: keyword()

  defmacro __using__(_options) do
    quote do
      @behaviour Midgard.Project
    end
  end

  @file_name "midgard.exs"
  @protocols ["midgard.bytes.v1", "raw.bytes.v1"]
  @worker_keys [:entry, :function, :protocol]

  @enforce_keys [:midgard]
  defstruct [:midgard, :app, :entry, :function, :protocol]

  @type t :: %__MODULE__{
          midgard: String.t(),
          app: atom() | nil,
          entry: atom() | nil,
          function: atom() | nil,
          protocol: String.t() | nil
        }

  @doc """
  Reads `midgard.exs` in `root`. Without one, the project runs `default`, the
  archive's own MAJOR.MINOR, with every worker setting defaulted.
  """
  @spec load(Path.t(), String.t()) :: {:ok, t()} | {:error, String.t()}
  def load(root, default) do
    path = Path.join(root, @file_name)

    cond do
      File.regular?(path) -> read(path, default)
      File.regular?(Path.join(root, "midgard.config.exs")) -> {:error, replaced()}
      true -> {:ok, %__MODULE__{midgard: default}}
    end
  end

  @doc "The flags that tell `midgard dev`, `pack` and `deploy` which worker to pack."
  @spec flags(t()) :: [String.t()]
  def flags(%__MODULE__{} = project) do
    [
      {"--app", project.app && Atom.to_string(project.app)},
      {"--entry", project.entry && module_name(project.entry)},
      {"--function", project.function && Atom.to_string(project.function)},
      {"--protocol", project.protocol}
    ]
    |> Enum.flat_map(fn
      {_flag, nil} -> []
      {flag, value} -> [flag, value]
    end)
  end

  defp module_name(module) do
    case Atom.to_string(module) do
      "Elixir." <> alias -> alias
      erlang -> erlang
    end
  end

  defp read(path, default) do
    with {:ok, module} <- compile(path),
         {:ok, config} <- call(module, path) do
      parse(config, path, default)
    end
  end

  defp compile(path) do
    # Two tasks in one `mix do` each read the file; the second replaces the
    # module the first defined, which is expected.
    previous = Code.get_compiler_option(:ignore_module_conflict)
    Code.put_compiler_option(:ignore_module_conflict, true)

    try do
      modules = for {module, _bytecode} <- Code.compile_file(path), project?(module), do: module

      case modules do
        [module] ->
          {:ok, module}

        [] ->
          {:error, "#{path} must define a module that does `use Midgard.Project`"}

        _ ->
          {:error,
           "#{path} must define one module that does `use Midgard.Project`, not #{length(modules)}"}
      end
    rescue
      error -> {:error, "#{path} doesn't compile: #{Exception.message(error)}"}
    after
      Code.put_compiler_option(:ignore_module_conflict, previous)
    end
  end

  defp project?(module) do
    behaviours =
      module.module_info(:attributes) |> Keyword.get_values(:behaviour) |> List.flatten()

    Midgard.Project in behaviours
  end

  defp call(module, path) do
    {:ok, module.project()}
  rescue
    error ->
      {:error, "#{inspect(module)}.project/0 in #{path} failed: #{Exception.message(error)}"}
  end

  defp parse(config, path, default) do
    with :ok <- keyword(config, path, "project/0 must return a keyword list"),
         :ok <- known(config, [:midgard, :workers], path, "project/0"),
         {:ok, version} <- version(Keyword.get(config, :midgard, default), path),
         {:ok, worker} <- workers(Keyword.get(config, :workers), path) do
      {:ok, struct!(__MODULE__, [midgard: version] ++ worker)}
    end
  end

  defp version(version, path) do
    if is_binary(version) and version =~ ~r/\A\d+\.\d+\z/,
      do: {:ok, version},
      else:
        {:error,
         "#{path}: midgard: must be a MAJOR.MINOR version such as \"0.6\", not #{inspect(version)}"}
  end

  defp workers(nil, _path), do: {:ok, []}

  defp workers([{app, settings}], path) when is_atom(app) do
    with :ok <- keyword(settings, path, "the #{app} worker's settings must be a keyword list"),
         :ok <- known(settings, @worker_keys, path, "the #{app} worker") do
      Enum.reduce_while(settings, {:ok, [app: app]}, fn {key, value}, {:ok, acc} ->
        case setting(key, value) do
          :ok ->
            {:cont, {:ok, Keyword.put(acc, key, value)}}

          {:error, expected} ->
            {:halt,
             {:error,
              "#{path}: the #{app} worker's #{key}: must be #{expected}, not #{inspect(value)}"}}
        end
      end)
    end
  end

  defp workers(workers, path) when is_list(workers) and length(workers) > 1,
    do: {:error, "#{path}: workers: holds one worker for now, not #{length(workers)}"}

  defp workers(workers, path),
    do:
      {:error,
       "#{path}: workers: must look like [hello_worker: [entry: HelloWorker]], not #{inspect(workers)}"}

  defp setting(:entry, module) when is_atom(module) and module not in [nil, true, false], do: :ok
  defp setting(:entry, _), do: {:error, "a module"}
  defp setting(:function, name) when is_atom(name) and name not in [nil, true, false], do: :ok
  defp setting(:function, _), do: {:error, "a function name, such as :handle"}
  defp setting(:protocol, protocol) when protocol in @protocols, do: :ok
  defp setting(:protocol, _), do: {:error, Enum.map_join(@protocols, " or ", &inspect/1)}

  defp keyword(value, path, message) do
    if Keyword.keyword?(value),
      do: :ok,
      else: {:error, "#{path}: #{message}, not #{inspect(value)}"}
  end

  defp known(keyword, known, path, owner) do
    case Keyword.keys(keyword) -- known do
      [] ->
        :ok

      unknown ->
        {:error,
         "#{path}: #{owner} doesn't take #{Enum.map_join(unknown, ", ", &inspect/1)}; it takes #{Enum.map_join(known, ", ", &inspect/1)}"}
    end
  end

  defp replaced do
    """
    midgard.config.exs is replaced by midgard.exs. Write midgard.exs instead, with your entry module:

        defmodule MyWorker.Midgard do
          use Midgard.Project

          def project do
            [workers: [my_worker: [entry: MyWorker]]]
          end
        end

    then delete midgard.config.exs.\
    """
  end
end
