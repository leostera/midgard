defmodule Mix.Tasks.Midgard.Build do
  use Mix.Task

  @shortdoc "Compiles the project and packs it into an artifact"
  @moduledoc """
  Compiles the project, then runs `midgard pack` on it: writes
  `APP.midgard/`, the artifact `mix midgard.deploy` uploads, and checks it by
  loading it into libbeam.

  Arguments go to `midgard pack`, as in `mix midgard.build --output DIR`;
  `mix midgard.build --help` lists them.
  """

  @impl true
  def run(args), do: Midgard.CLI.Binary.run!("pack", args, packs: true, compile: true)
end
