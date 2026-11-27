defmodule Libbeam.Engine do
  @moduledoc """
  Owns one native Port and one libbeam Engine. Calls are correlated and replied
  to from Port messages; guest execution never blocks this GenServer.

  A host exit invalidates all Isolate handles and fails outstanding requests.
  The executable is supplied explicitly for development; native distribution
  and ABI version pinning must precede publishing this package.
  """
  use GenServer
  alias Libbeam.{Error, Isolate, PortProtocol}

  @handshake <<1, 0::64, 0>>
  @handshake_reply <<1, 0::64, 0, "libbeam-port-v3">>

  def start_link(options \\ []) do
    GenServer.start_link(__MODULE__, options, Keyword.take(options, [:name]))
  end

  def start(options \\ []) do
    GenServer.start(__MODULE__, options, Keyword.take(options, [:name]))
  end

  @doc """
  Creates an Isolate. Besides resource limits, `options` can name what it
  shares with other Isolates of this Engine, as a manifest would:

    * `expose: [:my_service]` lets other Isolates bind to the process this one
      registers as `:my_service`;
    * `bindings: [my_service: service]` makes `send(:my_service, msg)` here
      deliver to the process `service` exposes as `:my_service`. Use
      `{service, :other_name}` when the names differ.

  Messages carry data only; see `Libbeam.Isolate.bind/4`.
  """
  def create_isolate(engine, options \\ []) do
    {names, limits} = Keyword.split(options, [:expose, :bindings])

    with {:ok, exposes, bindings} <- parse_names(engine, names),
         {:ok, payload} <- invalid(PortProtocol.create_payload(limits)),
         {:ok, isolate} <- request(engine, :create, payload, :create) do
      case configure(isolate, exposes, bindings) do
        :ok ->
          {:ok, isolate}

        error ->
          _ = stop_isolate(isolate)
          error
      end
    end
  end

  def expose(%Isolate{engine: engine, id: id}, name) do
    with {:ok, payload} <- invalid(PortProtocol.expose_payload(id, name)),
         do: request(engine, :expose, payload, :unit)
  end

  def bind(
        %Isolate{engine: engine, id: id},
        local,
        %Isolate{engine: target_engine, id: target},
        exposed
      ) do
    if same_engine?(engine, target_engine) do
      with {:ok, payload} <- invalid(PortProtocol.bind_payload(id, local, target, exposed)),
           do: request(engine, :bind, payload, :unit)
    else
      {:error,
       Error.exception(
         code: :invalid_argument,
         message: "bind needs an Isolate of the same Engine"
       )}
    end
  end

  defp parse_names(engine, names) do
    exposes = Keyword.get(names, :expose, [])
    bindings = Keyword.get(names, :bindings, [])

    bindings =
      if Keyword.keyword?(bindings),
        do:
          Enum.map(bindings, fn
            {local, %Isolate{} = target} ->
              {local, target, local}

            {local, {%Isolate{} = target, exposed}} when is_atom(exposed) ->
              {local, target, exposed}

            _ ->
              :error
          end),
        else: [:error]

    cond do
      not (is_list(exposes) and Enum.all?(exposes, &is_atom/1)) ->
        {:error,
         Error.exception(code: :invalid_argument, message: "expose takes a list of atoms")}

      :error in bindings ->
        {:error,
         Error.exception(
           code: :invalid_argument,
           message: "bindings takes name: isolate or name: {isolate, exposed_name}"
         )}

      not Enum.all?(bindings, fn {_, target, _} -> same_engine?(engine, target.engine) end) ->
        {:error,
         Error.exception(
           code: :invalid_argument,
           message: "bind needs an Isolate of the same Engine"
         )}

      true ->
        {:ok, exposes, bindings}
    end
  end

  defp configure(isolate, exposes, bindings) do
    with :ok <- each(exposes, &expose(isolate, &1)),
         do:
           each(bindings, fn {local, target, exposed} -> bind(isolate, local, target, exposed) end)
  end

  defp each(items, fun) do
    Enum.reduce_while(items, :ok, fn item, :ok ->
      case fun.(item) do
        :ok -> {:cont, :ok}
        error -> {:halt, error}
      end
    end)
  end

  defp same_engine?(engine, engine), do: true
  defp same_engine?(a, b), do: GenServer.whereis(a) == GenServer.whereis(b)

  defp invalid({:error, message}),
    do: {:error, Error.exception(code: :invalid_argument, message: message)}

  defp invalid(ok), do: ok

  def load_modules(%Isolate{engine: engine, id: id}, beams, options \\ []) do
    case PortProtocol.load_payload(id, beams, options) do
      {:ok, bytes} -> request(engine, :load, bytes, :unit)
      {:error, message} -> {:error, Error.exception(code: :invalid_argument, message: message)}
    end
  end

  def call(%Isolate{engine: engine, id: id}, module, function, input) do
    case PortProtocol.call_payload(id, module, function, input) do
      {:ok, bytes} -> request(engine, :call, bytes, :bytes)
      {:error, message} -> {:error, Error.exception(code: :invalid_argument, message: message)}
    end
  end

  def stop_isolate(%Isolate{engine: engine, id: id}) do
    request(engine, :stop, <<id::64>>, :unit)
  end

  def advance_time(%Isolate{engine: engine, id: id}, milliseconds) do
    case PortProtocol.advance_time_payload(id, milliseconds) do
      {:ok, payload} -> request(engine, :advance_time, payload, :unit)
      {:error, message} -> {:error, Error.exception(code: :invalid_argument, message: message)}
    end
  end

  def shutdown(engine) do
    request(engine, :shutdown, <<>>, :shutdown)
  end

  @impl true
  def init(options) do
    Process.flag(:trap_exit, true)
    executable = Keyword.get(options, :executable, default_executable())

    if is_binary(executable) and File.regular?(executable) do
      try do
        port =
          Port.open(
            {:spawn_executable, String.to_charlist(executable)},
            [:binary, {:packet, 4}, :exit_status]
          )

        if Port.command(port, @handshake) do
          receive do
            {^port, {:data, @handshake_reply}} ->
              {:ok, %{port: port, pending: %{}, next_id: 1}}

            {^port, {:data, _}} ->
              Port.close(port)
              {:stop, :incompatible_native_host}

            {^port, {:exit_status, status}} ->
              {:stop, {:native_host_exited, status}}
          after
            5_000 ->
              Port.close(port)
              {:stop, :native_host_handshake_timeout}
          end
        else
          Port.close(port)
          {:stop, :native_host_unavailable}
        end
      rescue
        error -> {:stop, {:native_host_unavailable, Exception.message(error)}}
      end
    else
      {:stop, :native_host_executable_missing}
    end
  end

  @impl true
  def handle_call({:request, operation, payload, kind}, from, state) do
    id = state.next_id

    case PortProtocol.encode(id, operation, payload) do
      {:ok, bytes} ->
        if Port.command(state.port, bytes) do
          {:noreply,
           %{state | next_id: id + 1, pending: Map.put(state.pending, id, {from, kind})}}
        else
          {:stop, :native_host_unavailable, {:error, closed()}, state}
        end

      {:error, reason} ->
        {:reply, {:error, Error.exception(code: :invalid_argument, message: reason)}, state}
    end
  end

  @impl true
  def handle_info({port, {:data, frame}}, %{port: port} = state) do
    case PortProtocol.decode(frame) do
      {:ok, id, result} ->
        case Map.pop(state.pending, id) do
          {nil, _} ->
            {:stop, :unexpected_native_response, state}

          {{from, kind}, pending} ->
            GenServer.reply(from, reply(kind, result, self()))

            if kind == :shutdown and match?({:ok, _}, result),
              do: {:stop, :normal, %{state | pending: pending}},
              else: {:noreply, %{state | pending: pending}}
        end

      {:error, _} ->
        {:stop, :invalid_native_response, state}
    end
  end

  def handle_info({port, {:exit_status, status}}, %{port: port} = state),
    do: {:stop, {:native_host_exited, status}, state}

  def handle_info({:EXIT, port, reason}, %{port: port} = state),
    do: {:stop, {:native_host_exited, reason}, state}

  @impl true
  def terminate(_reason, state) do
    Enum.each(state.pending, fn {_id, {from, _kind}} ->
      GenServer.reply(from, {:error, closed()})
    end)

    if Port.info(state.port), do: Port.close(state.port)
    :ok
  end

  defp reply(_, {:error, error}, _engine), do: {:error, error}
  defp reply(:create, {:ok, <<id::64>>}, engine), do: {:ok, %Isolate{engine: engine, id: id}}
  defp reply(:bytes, {:ok, bytes}, _engine), do: {:ok, bytes}
  defp reply(kind, {:ok, <<>>}, _engine) when kind in [:load, :unit, :shutdown], do: :ok
  defp reply(_, {:ok, _}, _engine), do: {:error, closed()}

  defp request(engine, operation, payload, kind) do
    GenServer.call(engine, {:request, operation, payload, kind}, :infinity)
  catch
    :exit, _ -> {:error, closed()}
  end

  defp closed,
    do: Error.exception(code: :closed, message: "native host closed; Isolate handles are invalid")

  defp default_executable,
    do: Application.app_dir(:libbeam_elixir, "priv/libbeam_host")
end
