defmodule Mix.Tasks.Midgard.Logout do
  use Mix.Task

  @shortdoc "Revokes this machine's sign-in and forgets it"
  @moduledoc """
  Runs `midgard logout`: asks the hosted platform to revoke the saved
  sign-in, then forgets it.
  """

  @impl true
  def run(args), do: Midgard.CLI.Binary.run!("logout", args)
end
