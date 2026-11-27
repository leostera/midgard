defmodule Libbeam.Isolate do
  @moduledoc "A handle scoped to its owning Engine process; never survives a Port restart."
  @enforce_keys [:engine, :id]
  defstruct [:engine, :id]

  def load_modules(isolate, beams, options \\ []),
    do: Libbeam.Engine.load_modules(isolate, beams, options)

  def call(isolate, module, function, input),
    do: Libbeam.Engine.call(isolate, module, function, input)

  def stop(isolate), do: Libbeam.Engine.stop_isolate(isolate)

  def advance_time(isolate, milliseconds),
    do: Libbeam.Engine.advance_time(isolate, milliseconds)

  @doc "Before the first call, lets other Isolates bind to the process registered as `name`."
  def expose(isolate, name), do: Libbeam.Engine.expose(isolate, name)

  @doc """
  Before the first call, makes `send(local, msg)` in `isolate` deliver to the
  process `target` exposes as `exposed`.

  The message is copied into `target`, data only: atoms, numbers, binaries,
  lists, tuples and maps of up to 32 keys. A PID, reference, fun or port
  raises `badarg` in the sender, as does a target with no process under that
  name, or one that has stopped. Replies go through a binding the other way.
  `target` pays for what it receives, and drops what it has no memory for.
  """
  def bind(isolate, local, target, exposed \\ nil),
    do: Libbeam.Engine.bind(isolate, local, target, exposed || local)
end
