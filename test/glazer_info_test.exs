defmodule GlazerInfoTest do
  use ExUnit.Case, async: true

  test "info/0 returns a map with required keys" do
    info = Glazer.info()

    assert is_map(info)
    assert Map.has_key?(info, :app_version)
    assert Map.has_key?(info, :version)
    assert Map.has_key?(info, :pgo)
    assert Map.has_key?(info, :optimization)
    assert Map.has_key?(info, :regex_engine)
    assert Map.has_key?(info, :jq_support)
  end

  test "info/0 app_version is a binary" do
    info = Glazer.info()
    assert is_binary(info.app_version)
    assert byte_size(info.app_version) > 0
  end

  test "info/0 version is a binary" do
    info = Glazer.info()
    assert is_binary(info.version)
    assert byte_size(info.version) > 0
  end

  test "info/0 pgo is a boolean" do
    info = Glazer.info()
    assert is_boolean(info.pgo)
  end

  test "info/0 optimization is a valid level" do
    info = Glazer.info()
    assert is_binary(info.optimization)
    assert info.optimization in ~w(none O0 O1 O2 O3)
  end

  test "info/0 regex_engine has correct format" do
    info = Glazer.info()
    regex_engine = info.regex_engine

    case regex_engine do
      {:pcre2, linking} ->
        assert linking in [:static, :dynamic]

      {:srell, linking} ->
        assert linking == :static

      _ ->
        flunk("regex_engine must be {:pcre2, :static|:dynamic} or {:srell, :static}, got: #{inspect(regex_engine)}")
    end
  end

  test "info/0 jq_support is a boolean" do
    info = Glazer.info()
    assert is_boolean(info.jq_support)
  end

  test "Erlang and Elixir info/0 return same data" do
    erlang_info = :glazer.info()
    elixir_info = Glazer.info()

    assert erlang_info == elixir_info
  end
end
