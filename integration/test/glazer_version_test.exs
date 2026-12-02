defmodule GlazerVersionTest do
  # Checks that a NIF was built or downloaded and loads. The version comparison
  # against the latest GitHub release is informational only: it logs a warning
  # on mismatch (e.g. a release was deleted or is lagging behind Hex) instead of
  # failing the build.
  use ExUnit.Case

  @repo System.get_env("REPO", "saleyn/glazer")

  test "a NIF is loaded" do
    %{app_version: app_version1} = :glazer.info()
    assert to_string(app_version1) != ""
  end

  test "loaded NIF version matches the latest GitHub release (warning only)" do
    %{app_version: app_version} = :glazer.info()
    app_version = to_string(app_version)

    case latest_release_version() do
      {:ok, expected} when expected == app_version ->
        :ok

      {:ok, expected} ->
        warn("loaded NIF is #{app_version}, but the latest GitHub release is #{expected}")

      {:error, reason} ->
        warn("could not check the latest GitHub release: #{reason}")
    end
  end

  defp warn(message) do
    IO.puts(:stderr, "\nWARNING: #{message}")
  end

  defp latest_release_version do
    url = "https://api.github.com/repos/#{@repo}/releases/latest"

    headers =
      case System.get_env("GITHUB_TOKEN") do
        token when token in [nil, ""] -> []
        token -> ["-H", "Authorization: Bearer #{token}"]
      end

    case System.cmd("curl", ["-fsSL" | headers] ++ [url], stderr_to_stdout: true) do
      {body, 0} ->
        %{"tag_name" => tag} = Jason.decode!(body)
        {:ok, String.trim_leading(tag, "v")}

      {output, code} ->
        {:error, "curl exit #{code}: #{String.trim(output)}"}
    end
  end
end
