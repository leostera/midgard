defmodule Mix.Tasks.Midgard.Dev do
  use Mix.Task

  @shortdoc "Serves the worker and reloads it on every save"
  @moduledoc """
  Runs `midgard dev` in the project. It builds the project with
  `mix compile`, serves the worker on http://127.0.0.1:8080, and builds,
  packs and reloads it whenever a source file changes. A failed build keeps
  the last good version serving.

  Arguments go to `midgard dev`, as in `mix midgard.dev --listen 127.0.0.1:4000`;
  `mix midgard.dev --help` lists them.
  """

  @impl true
  def run(args), do: Midgard.CLI.Binary.run!("dev", args, packs: true, follows: true)
end
