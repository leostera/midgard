defmodule Midgard.CLI.MixProject do
  use Mix.Project

  def project do
    [
      app: :midgard_cli,
      version: "0.4.0",
      elixir: "~> 1.19",
      description: "Create, serve and deploy Midgard workers from Mix",
      package: [
        licenses: ["MIT"],
        links: %{"GitHub" => "https://github.com/leostera/midgard"},
        files: ["lib", "src", "mix.exs", "README.md", "LICENSE"]
      ],
      deps: []
    ]
  end

  def application, do: [extra_applications: [:crypto, :inets, :ssl, :public_key]]
end
