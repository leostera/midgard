defmodule Mix.Tasks.Midgard.Login do
  use Mix.Task
  alias Midgard.CLI.Credentials

  @shortdoc "Sign in to Midgard with browser authorization"
  @endpoint "https://midgard.leostera.dev"
  @callback_timeout 5 * 60_000

  @impl true
  def run(args) do
    {options, positional, invalid} = OptionParser.parse(args, strict: [endpoint: :string])

    if positional != [] or invalid != [] do
      Mix.raise("Usage: mix midgard.login [--endpoint https://midgard.leostera.dev]")
    end

    endpoint =
      String.trim_trailing(
        options[:endpoint] || System.get_env("MIDGARD_ENDPOINT") || @endpoint,
        "/"
      )

    state = :crypto.strong_rand_bytes(32) |> Base.encode16(case: :lower)
    verifier = :crypto.strong_rand_bytes(32) |> Base.encode16(case: :lower)
    challenge = :crypto.hash(:sha256, verifier) |> Base.encode16(case: :lower)
    {listener, port, callback_ref} = start_callback_server(state)
    callback = "http://127.0.0.1:#{port}/callback"
    name = machine_name()

    url =
      endpoint <>
        "/dashboard/machines?" <>
        URI.encode_query(%{
          "redirect_uri" => callback,
          "state" => state,
          "code_challenge" => challenge,
          "name" => name
        })

    Mix.shell().info("Opening Midgard in your browser to authorize #{name}…")

    try do
      open_browser(url)
      Mix.shell().info("Waiting for authorization (expires in 5 minutes)…")
      code = await_callback(callback_ref)

      case post(endpoint <> "/api/machines/exchange", %{
             "code" => code,
             "state" => state,
             "verifier" => verifier
           }) do
        {:ok, %{"token" => token, "email" => email}} when is_binary(token) ->
          credentials = %{"endpoint" => endpoint, "token" => token, "email" => email}

          case Credentials.write(credentials) do
            :ok ->
              Mix.shell().info(
                "Signed in as #{email}. Credentials saved to #{Credentials.path()}."
              )

            {:error, reason} ->
              Mix.raise("Could not save credentials: #{inspect(reason)}")
          end

        error ->
          Mix.raise("Could not finish sign-in: #{inspect(error)}")
      end
    after
      :gen_tcp.close(listener)
    end
  end

  defp start_callback_server(state) do
    options = [:binary, packet: :raw, active: false, reuseaddr: true, ip: {127, 0, 0, 1}]

    case :gen_tcp.listen(0, options) do
      {:ok, listener} ->
        {:ok, {_address, port}} = :inet.sockname(listener)
        parent = self()
        ref = make_ref()
        spawn(fn -> accept_callback(listener, parent, ref, state) end)
        {listener, port, ref}

      {:error, reason} ->
        Mix.raise("Could not start local sign-in listener: #{inspect(reason)}")
    end
  end

  defp accept_callback(listener, parent, ref, expected_state) do
    result =
      case :gen_tcp.accept(listener, @callback_timeout) do
        {:ok, socket} ->
          response = read_callback(socket, expected_state)
          :gen_tcp.close(socket)
          response

        {:error, reason} ->
          {:error, reason}
      end

    :gen_tcp.close(listener)
    send(parent, {ref, result})
  end

  defp read_callback(socket, expected_state) do
    case :gen_tcp.recv(socket, 0, 10_000) do
      {:ok, request} ->
        [request_line | _] = String.split(request, "\r\n")
        ["GET", target | _] = String.split(request_line, " ")
        uri = URI.parse(target)
        params = URI.decode_query(uri.query || "")

        if uri.path == "/callback" and params["state"] == expected_state and
             is_binary(params["code"]) do
          send_callback_response(
            socket,
            "Midgard is connected. You can close this tab and return to the terminal."
          )

          {:ok, params["code"]}
        else
          send_callback_response(
            socket,
            "The sign-in response was invalid. Return to the terminal and try again."
          )

          {:error, :invalid_callback}
        end

      {:error, reason} ->
        {:error, reason}
    end
  rescue
    _ ->
      send_callback_response(
        socket,
        "The sign-in response was invalid. Return to the terminal and try again."
      )

      {:error, :invalid_callback}
  end

  defp send_callback_response(socket, message) do
    body = "<!doctype html><meta charset=utf-8><title>Midgard</title><p>#{message}</p>"

    response =
      "HTTP/1.1 200 OK\r\ncontent-type: text/html; charset=utf-8\r\nconnection: close\r\ncontent-length: #{byte_size(body)}\r\n\r\n#{body}"

    :gen_tcp.send(socket, response)
  end

  defp await_callback(ref) do
    receive do
      {^ref, {:ok, code}} -> code
      {^ref, {:error, reason}} -> Mix.raise("Sign-in callback failed: #{inspect(reason)}")
    after
      @callback_timeout -> Mix.raise("Sign-in timed out. Run mix midgard.login to try again.")
    end
  end

  defp machine_name do
    hostname =
      case :inet.gethostname() do
        {:ok, name} -> List.to_string(name)
        _ -> "this machine"
      end

    String.slice(hostname, 0, 80)
  end

  defp open_browser(url) do
    {command, args} =
      case :os.type() do
        {:unix, :darwin} -> {"open", [url]}
        {:unix, _} -> {"xdg-open", [url]}
        {:win32, _} -> {"cmd", ["/c", "start", "", url]}
      end

    case System.cmd(command, args, stderr_to_stdout: true) do
      {_output, 0} ->
        :ok

      {output, _status} ->
        Mix.raise("Could not open browser. Visit this URL to continue: #{url}\n#{output}")
    end
  rescue
    error ->
      Mix.raise(
        "Could not open browser. Visit this URL to continue: #{url}\n#{Exception.message(error)}"
      )
  end

  defp post(url, payload) do
    Application.ensure_all_started(:ssl)
    Application.ensure_all_started(:inets)
    uri = URI.parse(url)
    headers = [{~c"content-type", ~c"application/json"}]
    body = :json.encode(payload)

    options = [
      timeout: 15_000,
      ssl: [
        verify: :verify_peer,
        cacerts: :public_key.cacerts_get(),
        server_name_indication: String.to_charlist(uri.host)
      ]
    ]

    case :httpc.request(
           :post,
           {String.to_charlist(url), headers, ~c"application/json", body},
           options,
           body_format: :binary
         ) do
      {:ok, {{_, status, _}, _, response}} when status in 200..299 ->
        {:ok, :json.decode(response)}

      {:ok, {{_, status, _}, _, response}} ->
        {:error, "HTTP #{status}: #{String.slice(response, 0, 200)}"}

      {:error, reason} ->
        {:error, reason}
    end
  rescue
    error -> {:error, Exception.message(error)}
  end
end
