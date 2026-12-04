defmodule Glazer.JSON.RPCTest do
  use ExUnit.Case, async: false

  alias Glazer.JSON.RPC

  test "schema_name and schema are the envelope schema" do
    assert RPC.schema_name() == "jsonrpc-2.0"
    assert %{"$id" => "jsonrpc-2.0"} = RPC.schema()
  end

  test "register_method stores the params schema under {:json_rpc, name}" do
    schema = %{
      "type" => "object",
      "required" => ["a"],
      "properties" => %{"a" => %{"type" => "integer"}}
    }

    assert {:ok, 1} = RPC.register_method("ex_test_sum", schema)
    assert :ok = :glazer_schema.validate({:json_rpc, "ex_test_sum"}, %{"a" => 1})
    assert {:error, _} = :glazer_schema.validate({:json_rpc, "ex_test_sum"}, %{"a" => "x"})
    assert {:error, message} = RPC.register_method("ex_test_bad", %{"type" => "bogus"})
    assert is_binary(message)
  end

  test "register is idempotent" do
    assert :ok = RPC.register()
    assert :ok = RPC.register()
  end

  test "validate_call accepts registered calls and refuses the rest" do
    {:ok, _} =
      RPC.register_method("ex_vc_sum", %{
        "type" => "object",
        "required" => ["a", "b"],
        "properties" => %{"a" => %{"type" => "integer"}, "b" => %{"type" => "integer"}}
      })

    assert :ok =
             RPC.validate_call(%{
               "jsonrpc" => "2.0",
               "method" => "ex_vc_sum",
               "params" => %{"a" => 1, "b" => 2},
               "id" => 1
             })

    assert {:error, -32_601, "Method not found"} =
             RPC.validate_call(%{"jsonrpc" => "2.0", "method" => "ex_vc_none", "id" => 1})

    assert {:error, -32_602, "Invalid params"} =
             RPC.validate_call(%{
               "jsonrpc" => "2.0",
               "method" => "ex_vc_sum",
               "params" => %{"a" => 1},
               "id" => 1
             })

    assert {:error, -32_602, "Invalid params"} =
             RPC.validate_call(%{"jsonrpc" => "2.0", "method" => "ex_vc_sum", "id" => 1})

    assert {:error, -32_600, "Invalid Request"} = RPC.validate_call([])

    assert [:ok, {:error, -32_601, _}] =
             RPC.validate_call([
               %{"jsonrpc" => "2.0", "method" => "ex_vc_sum", "params" => %{"a" => 1, "b" => 2}},
               %{"jsonrpc" => "2.0", "method" => "ex_vc_none"}
             ])
  end

  test "validate accepts valid envelopes" do
    assert :ok = RPC.validate(%{"jsonrpc" => "2.0", "method" => "ping", "id" => 1})
    assert :ok = RPC.validate(%{"jsonrpc" => "2.0", "method" => "log"})
    assert :ok = RPC.validate(%{"jsonrpc" => "2.0", "id" => 1, "result" => 19})

    assert :ok =
             RPC.validate(%{
               "jsonrpc" => "2.0",
               "id"      => 1,
               "error"   => %{"code" => -32_000, "message" => "boom"}
             })

    assert :ok =
             RPC.validate([
               %{"jsonrpc" => "2.0", "method" => "a"},
               %{"jsonrpc" => "2.0", "id" => 2, "result" => 1}
             ])
  end

  test "validate rejects invalid envelopes" do
    assert {:error, _} = RPC.validate(%{"jsonrpc" => "1.0", "method" => "ping", "id" => 1})
    assert {:error, _} = RPC.validate(%{"jsonrpc" => "2.0", "id"     => 1})
    assert {:error, _} = RPC.validate(%{"jsonrpc" => "2.0", "id"     => 1, "result" => 1, "error" => %{"code" => 1, "message" => "m"}})
    assert {:error, _} = RPC.validate([])
    assert {:error, _} = RPC.validate("str")
  end

  test "decode_stream frames messages split across chunks" do
    stream = RPC.new_stream()

    assert {:ok, [],    stream} = RPC.decode_stream(~s({"jsonrpc":"2.0",), stream)
    assert {:ok, [msg], stream} = RPC.decode_stream(~s("method":"a"}\n), stream)
    assert msg["method"] == "a"
    assert :ok = RPC.stream_eof(stream)
  end

  test "decode_stream returns messages decoded before malformed input" do
    stream = RPC.new_stream()

    assert {:error, _reason, [%{"id" => 1}]} =
             RPC.decode_stream(~s({"id":1}\n{not json}\n), stream)
  end

  test "stream_eof reports a message cut off by the end of the stream" do
    {:ok, [], stream} = RPC.decode_stream(~s({"a":), RPC.new_stream())
    assert {:error, :incomplete} = RPC.stream_eof(stream)
  end
end
