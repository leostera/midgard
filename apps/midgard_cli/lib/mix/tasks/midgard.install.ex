defmodule Mix.Tasks.Midgard.Install do
  use Mix.Task

  @shortdoc "Downloads the midgard binary this project pins"
  @moduledoc """
  Downloads the `midgard` binary that the project's `midgard.exs` pins, or
  this archive's version outside a project, and prints its path. The other
  tasks download it the first time they need it; this does it ahead of time,
  as for a CI image.

      $ mix midgard.install
      ✓ midgard 0.6.0 (aarch64-apple-darwin) 1.9 MB 0.8s
      /Users/joe/Library/Caches/midgard/bin/0.6.0/midgard

  `MIDGARD_BIN`, when set, names the binary instead. Releases come from
  `MIDGARD_RELEASES_URL`, when set, instead of GitHub.
  """

  @impl true
  def run([]) do
    project = Midgard.CLI.Binary.project!()
    Mix.shell().info(Midgard.CLI.Binary.find!(project))
  end

  def run(_args), do: Mix.raise("Usage: mix midgard.install")
end
