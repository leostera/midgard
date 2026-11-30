defmodule LatencyFly.MixProject do
  use Mix.Project

  def project do
    [
      app: :latency_fly,
      version: "0.1.0",
      elixir: "~> 1.18",
      start_permanent: Mix.env() == :prod,
      deps: deps(),
      releases: [latency_fly: [include_erts: false, include_executables_for: [:unix]]]
    ]
  end

  def application do
    [
      extra_applications: [:logger],
      mod: {LatencyFly.Application, []}
    ]
  end

  defp deps do
    [
      {:jason, "~> 1.4"},
      {:bandit, "~> 1.12"}
    ]
  end
end
