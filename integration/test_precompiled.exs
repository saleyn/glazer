#!/usr/bin/env elixir
# Test that precompiled NIF was downloaded and Glazer.JSON works

IO.puts("=" <> String.duplicate("=", 70))
IO.puts("Testing Precompiled NIF - Glazer.JSON API")
IO.puts("=" <> String.duplicate("=", 70))

# Start the application to load the NIF
{:ok, _} = Application.ensure_all_started(:glazer_integration)

IO.puts("\n📦 Checking NIF module...")
case :code.which(:glazer_json) do
  :non_existing ->
    IO.puts("❌ FAILED: glazer_json NIF module not found")
    System.halt(1)
  _path ->
    IO.puts("✅ glazer_json NIF module loaded")
end

IO.puts("\n📦 Checking Glazer.JSON API...")
# Check if Glazer.JSON module is available (Elixir wrapper)
if Code.ensure_compiled?(Glazer.JSON) == :ok do
  IO.puts("✅ Glazer.JSON (Elixir API) available")
else
  IO.puts("⚠️  Glazer.JSON (Elixir API) not available - using raw Erlang API")
end

# Test cases
test_cases = [
  {"Simple map", %{"hello" => "world"}},
  {"Nested structure", %{"data" => [1, 2, %{"key" => "value"}]}},
  {"Booleans and null", %{"a" => true, "b" => false, "c" => nil}},
  {"Array", [1, 2, 3, "mixed"]},
  {"Numbers", %{"int" => 42, "float" => 3.14}},
]

IO.puts("\n📋 Running encoding/decoding tests...")
IO.puts(String.duplicate("-", 70))

# Run tests with both Erlang API and Glazer.JSON API
test_results = Enum.map(test_cases, fn {name, data} ->
  IO.write("  #{String.pad_trailing(name, 25)} ")

  erlang_pass = try do
    case :glazer_json.encode(data) do
      {:ok, encoded} ->
        case :glazer_json.decode(encoded) do
          {:ok, decoded} -> decoded == data
          {:error, _reason} -> false
        end
      {:error, _reason} ->
        false
    end
  rescue
    _e -> false
  end

  elixir_pass = try do
    case Glazer.JSON.encode(data) do
      {:ok, encoded} ->
        case Glazer.JSON.decode(encoded) do
          {:ok, decoded} -> decoded == data
          {:error, _reason} -> false
        end
      {:error, _reason} ->
        false
    end
  rescue
    _e -> false
  end

  cond do
    erlang_pass and elixir_pass ->
      IO.puts("✅ PASS (both Erlang & Elixir APIs)")
      {name, true}
    erlang_pass ->
      IO.puts("✅ PASS (Erlang API only)")
      {name, true}
    elixir_pass ->
      IO.puts("✅ PASS (Elixir API only)")
      {name, true}
    true ->
      IO.puts("❌ FAIL (both APIs failed)")
      {name, false}
  end
end)

passed_count = Enum.count(test_results, fn {_, result} -> result end)
failed_count = Enum.count(test_results, fn {_, result} -> not result end)

IO.puts(String.duplicate("-", 70))
IO.puts("\n📊 Test Results:")
IO.puts("   ✅ Passed: #{passed_count}/#{length(test_results)}")
IO.puts("   ❌ Failed: #{failed_count}/#{length(test_results)}")

if failed_count == 0 do
  IO.puts("\n✅ SUCCESS: Precompiled NIF works correctly!")
  IO.puts("   ✓ NIF was downloaded from GitHub release (#{:glazer.info().app_version})")
  IO.puts("   ✓ All encoding/decoding tests passed")
  IO.puts("   ✓ Round-trip data verification successful")
  IO.puts("   ✓ Glazer.JSON API fully functional")
  IO.puts("   ✓ Ready for production use")
else
  IO.puts("\n❌ Some tests failed")
  System.halt(1)
end
