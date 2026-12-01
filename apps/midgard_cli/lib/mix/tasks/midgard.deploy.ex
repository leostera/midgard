defmodule Mix.Tasks.Midgard.Deploy do
  use Mix.Task

  @shortdoc "Deploys the worker and prints its URL"
  @moduledoc """
  Runs `midgard deploy` in the project. It builds, packs and checks the
  worker, uploads it to the hosted platform, and prints its URL. Nothing is
  uploaded unless the worker loads and answers in libbeam first.

  Arguments go to `midgard deploy`, as in
  `mix midgard.deploy --endpoint http://127.0.0.1:4000`;
  `mix midgard.deploy --help` lists them.
  """

  @impl true
  def run(args), do: Midgard.CLI.Binary.run!("deploy", args, packs: true)
end
