defmodule UnisonBeamPoC do
  @moduledoc false

  defmodule Artifact do
    @enforce_keys [:entry_hash, :functions, :objects, :manifest]
    defstruct [:entry_hash, :functions, :objects, :manifest]
  end

  defmodule Delta do
    @enforce_keys [:manifest, :new_objects, :reused_hashes, :changed_names]
    defstruct [:manifest, :new_objects, :reused_hashes, :changed_names]
  end

  def build!(definitions, entry_name, additional_roots \\ []) do
    roots = Enum.uniq([entry_name | additional_roots])

    unless is_map(definitions) and Enum.all?(roots, &is_binary/1) and
             Enum.all?(roots, &Map.has_key?(definitions, &1)) do
      raise ArgumentError, "all roots must name functions in the definition map"
    end

    compiled =
      roots
      |> Enum.sort()
      |> Enum.reduce(%{}, fn name, compiled ->
        compile_function!(name, definitions, compiled, MapSet.new())
      end)

    functions = Map.new(compiled, fn {name, info} -> {name, info.hash} end)
    objects = Map.new(compiled, fn {_name, info} -> {info.hash, info.beam} end)
    entry_hash = Map.fetch!(functions, entry_name)

    manifest = %{
      format: "midgard.function-poc",
      format_version: 1,
      entrypoint: entry_hash,
      roots: Map.new(roots, fn name -> {name, Map.fetch!(functions, name)} end),
      functions: functions,
      closure: objects |> Map.keys() |> Enum.sort(),
      dependencies: Map.new(compiled, fn {_name, info} -> {info.hash, info.dependencies} end),
      beam_sha256:
        Map.new(objects, fn {hash, beam} ->
          {hash, :crypto.hash(:sha256, beam) |> Base.encode16(case: :lower)}
        end),
      compiler: System.otp_release()
    }

    artifact = %Artifact{
      entry_hash: entry_hash,
      functions: functions,
      objects: objects,
      manifest: manifest
    }

    validate!(artifact)
  end

  def validate!(%Artifact{} = artifact) do
    closure = Map.keys(artifact.objects) |> Enum.sort()
    manifest = artifact.manifest

    valid_references =
      manifest.closure == closure and manifest.entrypoint == artifact.entry_hash and
        manifest.functions == artifact.functions and
        Map.keys(manifest.dependencies) |> Enum.sort() == closure and
        Map.keys(manifest.beam_sha256) |> Enum.sort() == closure and
        artifact.entry_hash in closure and
        Enum.all?(Map.values(artifact.functions), &(&1 in closure)) and
        Enum.all?(manifest.roots, fn {name, hash} -> artifact.functions[name] == hash end) and
        Enum.all?(Map.values(manifest.dependencies), fn hashes ->
          Enum.all?(hashes, &(&1 in closure))
        end)

    valid_beams =
      Enum.all?(artifact.objects, fn {hash, beam} ->
        digest = :crypto.hash(:sha256, beam) |> Base.encode16(case: :lower)

        case :beam_lib.chunks(beam, [:exports]) do
          {:ok, {module, chunks}} ->
            module == module_name(hash) and {:run, 1} in chunks[:exports] and
              manifest.beam_sha256[hash] == digest

          _ ->
            false
        end
      end)

    if valid_references and valid_beams,
      do: artifact,
      else: raise(ArgumentError, "invalid function artifact")
  end

  def delta(previous, current) do
    validate!(current)
    if previous, do: validate!(previous)

    previous_objects = if previous, do: previous.objects, else: %{}

    new_objects =
      Map.reject(current.objects, fn {hash, beam} -> Map.get(previous_objects, hash) == beam end)

    reused_hashes =
      Enum.filter(Map.keys(current.objects), fn hash ->
        Map.get(previous_objects, hash) == Map.fetch!(current.objects, hash)
      end)
      |> Enum.sort()

    previous_functions = if previous, do: previous.functions, else: %{}

    all_names =
      (Map.keys(previous_functions) ++ Map.keys(current.functions)) |> Enum.uniq() |> Enum.sort()

    changed_names =
      Enum.filter(all_names, fn name ->
        Map.get(previous_functions, name) != Map.get(current.functions, name)
      end)

    %Delta{
      manifest: current.manifest,
      new_objects: new_objects,
      reused_hashes: reused_hashes,
      changed_names: changed_names
    }
  end

  def invoke!(%Artifact{} = artifact) do
    {:ok, engine} = Libbeam.Engine.start()

    case Libbeam.Engine.create_isolate(engine) do
      {:ok, isolate} ->
        invoke_in_isolate!(engine, isolate, artifact)

      {:error, error} ->
        _ = Libbeam.Engine.shutdown(engine)
        raise error
    end
  end

  def module_name(hash) do
    String.to_atom("midgard_fn_" <> hash)
  end

  defp invoke_in_isolate!(engine, isolate, artifact) do
    try do
      beams =
        artifact.objects
        |> Enum.sort_by(&elem(&1, 0))
        |> Enum.map(&elem(&1, 1))

      :ok = Libbeam.Isolate.load_modules(isolate, beams)

      {:ok, result} =
        Libbeam.Isolate.call(
          isolate,
          Atom.to_string(module_name(artifact.entry_hash)),
          "run",
          <<>>
        )

      result
    after
      _ = Libbeam.Isolate.stop(isolate)
      _ = Libbeam.Engine.shutdown(engine)
    end
  end

  defp compile_function!(name, definitions, compiled, visiting) do
    case Map.fetch(compiled, name) do
      {:ok, _info} ->
        compiled

      :error ->
        if MapSet.member?(visiting, name),
          do: raise(ArgumentError, "recursive definitions are outside this PoC")

        body =
          case Map.fetch(definitions, name) do
            {:ok, value} -> value
            :error -> raise ArgumentError, "missing function definition: #{name}"
          end

        visiting = MapSet.put(visiting, name)

        {normalized_body, expression, dependencies, compiled} =
          resolve_body!(body, definitions, compiled, visiting)

        identity = {:midgard_function_v1, 1, normalized_body}
        encoded = :erlang.term_to_binary(identity, [:deterministic])
        hash = :crypto.hash(:sha256, encoded) |> Base.encode16(case: :lower)
        module = module_name(hash)
        beam = compile_beam!(module, expression)

        info = %{hash: hash, module: module, beam: beam, dependencies: dependencies}
        Map.put(compiled, name, info)
    end
  end

  defp resolve_body!({:literal, bytes}, _definitions, compiled, _visiting)
       when is_binary(bytes) do
    {{:literal, bytes}, :erl_parse.abstract(bytes), [], compiled}
  end

  defp resolve_body!({:call, dependency_name}, definitions, compiled, visiting)
       when is_binary(dependency_name) do
    compiled = compile_function!(dependency_name, definitions, compiled, visiting)
    dependency = Map.fetch!(compiled, dependency_name)

    expression =
      {:call, 1, {:remote, 1, {:atom, 1, dependency.module}, {:atom, 1, :run}},
       [{:var, 1, :Input}]}

    {{:call, dependency.hash}, expression, [dependency.hash], compiled}
  end

  defp resolve_body!(body, _definitions, _compiled, _visiting) do
    raise ArgumentError, "unsupported function body: #{inspect(body)}"
  end

  defp compile_beam!(module, body) do
    forms = [
      {:attribute, 1, :module, module},
      {:attribute, 1, :export, [run: 1]},
      {:function, 1, :run, 1, [{:clause, 1, [{:var, 1, :Input}], [], [body]}]}
    ]

    case :compile.forms(forms, [:binary, :deterministic, :no_debug_info]) do
      {:ok, ^module, beam} -> beam
      {:ok, ^module, beam, _warnings} -> beam
      {:error, errors, _warnings} -> raise "BEAM compilation failed: #{inspect(errors)}"
      other -> raise "unexpected compiler result: #{inspect(other)}"
    end
  end
end

alias UnisonBeamPoC, as: POC

revision_one = %{
  "message" => {:literal, "hello from revision one"},
  "main" => {:call, "message"},
  "health" => {:literal, "ok"},
  "health_alias" => {:literal, "ok"}
}

revision_two = %{
  "message" => {:literal, "hello from revision two"},
  "main" => {:call, "message"},
  "health" => {:literal, "ok"},
  "health_alias" => {:literal, "ok"}
}

roots = ["health", "health_alias"]
v1 = POC.build!(revision_one, "main", roots)
v1_repeat = POC.build!(revision_one, "main", roots)
v2 = POC.build!(revision_two, "main", roots)
delta = POC.delta(v1, v2)

unless v1.entry_hash == v1_repeat.entry_hash and v1.objects == v1_repeat.objects do
  raise "same definitions did not produce identical identities and BEAM bytes"
end

for {invalid_definitions, entry_name} <- [
      {%{"cycle" => {:call, "cycle"}}, "cycle"},
      {%{"main" => {:call, "missing"}}, "main"}
    ] do
  try do
    POC.build!(invalid_definitions, entry_name)
    raise "invalid definition graph was accepted"
  rescue
    ArgumentError -> :ok
  end
end

health_hash = Map.fetch!(v1.functions, "health")

unless Map.fetch!(v1.functions, "health_alias") == health_hash and
         Map.fetch!(v2.functions, "health") == health_hash and
         Map.fetch!(v1.objects, health_hash) == Map.fetch!(v2.objects, health_hash) and
         delta.changed_names == ["main", "message"] and map_size(delta.new_objects) == 2 and
         length(delta.reused_hashes) == 1 do
  raise "unexpected content-addressed delta: #{inspect(delta)}"
end

result_v1 = POC.invoke!(v1)
result_v2 = POC.invoke!(v2)

unless result_v1 == "hello from revision one" and result_v2 == "hello from revision two" do
  raise "unexpected Isolate results: #{inspect({result_v1, result_v2})}"
end

IO.puts("v1 main=#{v1.entry_hash} -> #{result_v1}")
IO.puts("v2 main=#{v2.entry_hash} -> #{result_v2}")
IO.puts("changed names: #{Enum.join(delta.changed_names, ", ")}")

delta_bytes =
  Enum.reduce(delta.new_objects, 0, fn {_hash, beam}, total -> total + byte_size(beam) end)

full_v2_bytes = Enum.reduce(v2.objects, 0, fn {_hash, beam}, total -> total + byte_size(beam) end)
IO.puts("v2 closure: #{map_size(v2.objects)} objects, #{full_v2_bytes} bytes")

IO.puts(
  "delta objects: #{map_size(delta.new_objects)} new, #{length(delta.reused_hashes)} reused, #{delta_bytes} bytes"
)
