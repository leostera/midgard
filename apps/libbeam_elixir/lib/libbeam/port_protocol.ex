defmodule Libbeam.PortProtocol do
  @moduledoc false
  @version 1
  @max_frame 32 * 1024 * 1024
  @operations %{
    create: 1,
    load: 2,
    call: 3,
    stop: 4,
    shutdown: 5,
    advance_time: 6,
    expose: 7,
    bind: 8
  }

  def encode(id, operation, payload)
      when is_integer(id) and id in 1..18_446_744_073_709_551_615 and is_binary(payload) do
    case Map.fetch(@operations, operation) do
      {:ok, opcode} when byte_size(payload) + 10 <= @max_frame ->
        {:ok, <<@version, id::64, opcode, payload::binary>>}

      {:ok, _} ->
        {:error, "Port request exceeds 32 MiB"}

      :error ->
        {:error, "unknown Port operation"}
    end
  end

  def encode(_, _, _), do: {:error, "invalid Port request"}

  def decode(<<@version, id::64, 0, payload::binary>>), do: {:ok, id, {:ok, payload}}

  def decode(<<@version, id::64, 1, code::16, length::16, message::binary-size(length)>>),
    do: {:ok, id, {:error, %Libbeam.Error{code: code, message: message}}}

  def decode(_), do: {:error, "invalid Port response"}

  def create_payload(options) when is_list(options) do
    if Keyword.keyword?(options) and
         Keyword.keys(options) -- [:memory_limit_bytes, :invocation_work_limit, :virtual_time] ==
           [] do
      memory = Keyword.get(options, :memory_limit_bytes, 0)
      work = Keyword.get(options, :invocation_work_limit, 0)

      with true <- valid_uint64?(memory) and valid_uint64?(work),
           {:ok, virtual_time} <- parse_virtual_time(Keyword.get(options, :virtual_time)) do
        {flags, epoch_ms} = virtual_time
        {:ok, <<memory::64, work::64, flags, epoch_ms::64>>}
      else
        _ -> {:error, "invalid Isolate options"}
      end
    else
      {:error, "invalid Isolate options"}
    end
  end

  def create_payload(_), do: {:error, "invalid Isolate options"}

  def advance_time_payload(isolate_id, milliseconds)
      when is_integer(isolate_id) and isolate_id in 1..18_446_744_073_709_551_615 and
             is_integer(milliseconds) and milliseconds in 0..18_446_744_073_709_551_615,
      do: {:ok, <<isolate_id::64, milliseconds::64>>}

  def advance_time_payload(_, _), do: {:error, "invalid virtual-time advance"}

  defp parse_virtual_time(nil), do: {:ok, {0, 0}}

  defp parse_virtual_time(options) when is_list(options) do
    if Keyword.keyword?(options) and Keyword.keys(options) -- [:epoch_ms, :auto_advance] == [] do
      epoch_ms = Keyword.get(options, :epoch_ms, 0)
      auto_advance = Keyword.get(options, :auto_advance, false)

      if valid_uint64?(epoch_ms) and is_boolean(auto_advance),
        do: {:ok, {if(auto_advance, do: 3, else: 1), epoch_ms}},
        else: {:error, "invalid virtual time options"}
    else
      {:error, "invalid virtual time options"}
    end
  end

  defp parse_virtual_time(_), do: {:error, "virtual_time must be a keyword list"}

  defp valid_uint64?(value),
    do: is_integer(value) and value >= 0 and value <= 18_446_744_073_709_551_615

  def expose_payload(isolate_id, name) when is_atom(name) do
    with {:ok, name} <- name_bytes(name),
         true <- valid_id?(isolate_id) do
      {:ok, <<isolate_id::64, byte_size(name)::16, name::binary>>}
    else
      _ -> {:error, "invalid exposed name"}
    end
  end

  def expose_payload(_, _), do: {:error, "invalid exposed name"}

  def bind_payload(isolate_id, local, target_id, exposed)
      when is_atom(local) and is_atom(exposed) do
    with {:ok, local} <- name_bytes(local),
         {:ok, exposed} <- name_bytes(exposed),
         true <- valid_id?(isolate_id) and valid_id?(target_id) do
      {:ok,
       <<isolate_id::64, target_id::64, byte_size(local)::16, local::binary,
         byte_size(exposed)::16, exposed::binary>>}
    else
      _ -> {:error, "invalid binding"}
    end
  end

  def bind_payload(_, _, _, _), do: {:error, "invalid binding"}

  defp name_bytes(name) when name not in [nil, true, false, :undefined] do
    name = Atom.to_string(name)
    if byte_size(name) in 1..1020, do: {:ok, name}, else: :error
  end

  defp name_bytes(_), do: :error

  defp valid_id?(id), do: is_integer(id) and id in 1..18_446_744_073_709_551_615

  def load_payload(isolate_id, beams, options)
      when is_integer(isolate_id) and isolate_id in 1..18_446_744_073_709_551_615 and
             is_list(beams) and is_list(options) do
    if Keyword.keyword?(options) and
         Keyword.keys(options) -- [:defer_denied_nif] == [] and
         Keyword.get(options, :defer_denied_nif, false) in [true, false] and
         length(beams) in 1..512 and Enum.all?(beams, &is_binary/1) do
      policy = if Keyword.get(options, :defer_denied_nif, false), do: 1, else: 0

      payload = [
        <<isolate_id::64, length(beams)::32, policy>>,
        Enum.map(beams, &<<byte_size(&1)::32, &1::binary>>)
      ]

      if IO.iodata_length(payload) + 10 <= @max_frame,
        do: {:ok, IO.iodata_to_binary(payload)},
        else: {:error, "module group exceeds Port frame bound"}
    else
      {:error, "expected 1..512 BEAM binaries and a boolean on_load policy"}
    end
  end

  def load_payload(_, _, _), do: {:error, "invalid module group"}

  def call_payload(isolate_id, module, function, input)
      when is_integer(isolate_id) and isolate_id in 1..18_446_744_073_709_551_615 and
             is_binary(module) and
             is_binary(function) and is_binary(input) and byte_size(module) in 1..255 and
             byte_size(function) in 1..255 and byte_size(input) <= 65_536 do
    {:ok,
     <<isolate_id::64, byte_size(module)::16, module::binary, byte_size(function)::16,
       function::binary, byte_size(input)::32, input::binary>>}
  end

  def call_payload(_, _, _, _), do: {:error, "invalid module, function or call bytes"}
end
