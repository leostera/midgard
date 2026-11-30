defmodule LatencyFly.Application do
  use Application

  @impl true
  def start(_type, _args) do
    port = System.get_env("PORT", "8080") |> String.to_integer()

    children = [
      {Bandit, plug: LatencyFly.Router, scheme: :http, port: port, ip: {0, 0, 0, 0}}
    ]

    Supervisor.start_link(children, strategy: :one_for_one, name: LatencyFly.Supervisor)
  end
end
