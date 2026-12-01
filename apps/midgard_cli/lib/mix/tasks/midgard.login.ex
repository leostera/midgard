defmodule Mix.Tasks.Midgard.Login do
  use Mix.Task

  @shortdoc "Signs this machine in to the hosted platform"
  @moduledoc """
  Runs `midgard login`: opens the browser, where you authorize this machine,
  and saves the sign-in for `mix midgard.deploy`. `--no-browser` prints the
  URL instead.
  """

  @impl true
  def run(args), do: Midgard.CLI.Binary.run!("login", args)
end
