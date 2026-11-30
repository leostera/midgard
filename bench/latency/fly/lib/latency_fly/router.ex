defmodule LatencyFly.Router do
  use Plug.Router

  plug(:match)
  plug(:dispatch)

  get "/healthz" do
    send_resp(conn, 200, "ok\n")
  end

  get "/hello" do
    conn = Plug.Conn.fetch_query_params(conn)
    name = Map.get(conn.query_params, "name", "world")
    send_resp(conn, 200, "Hello, #{name}!\n")
  end

  post "/json" do
    case Plug.Conn.read_body(conn) do
      {:ok, body, conn} ->
        case Jason.decode(body) do
          {:ok, %{"name" => name}} when is_binary(name) ->
            send_resp(conn, 200, Jason.encode!(%{"greeting" => "Hello, #{name}!\n"}))

          _ ->
            send_resp(conn, 400, "Invalid JSON\n")
        end

      {:more, _body, conn} ->
        send_resp(conn, 413, "Request body too large\n")

      {:error, _reason} ->
        send_resp(conn, 400, "Invalid request body\n")
    end
  end

  post "/echo" do
    case Plug.Conn.read_body(conn) do
      {:ok, body, conn} -> send_resp(conn, 200, body)
      {:more, _body, conn} -> send_resp(conn, 413, "Request body too large\n")
      {:error, _reason} -> send_resp(conn, 400, "Invalid request body\n")
    end
  end

  match _ do
    send_resp(conn, 404, "Not found\n")
  end
end
