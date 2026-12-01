defmodule HolaMundo.Midgard do
  use Midgard.Project

  def project do
    [workers: [hola_mundo: [entry: HolaMundo]]]
  end
end
