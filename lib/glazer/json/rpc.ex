defmodule Glazer.JSON.RPC do
  @moduledoc """
  Idiomatic Elixir wrapper around `:glazer_jsonrpc` for JSON-RPC 2.0
  envelope validation and stream framing.

  This module does not dispatch calls or talk to a transport. It provides:

    * envelope validation, with `validate/1` and the envelope schema
      (`schema/0`, registered under `schema_name/0`);
    * method parameter schemas, with `register_method/2`, which stores a schema
      for a method's `params` under `{:json_rpc, name}`;
    * stream framing, with `new_stream/0`, `decode_stream/2` and `stream_eof/1`,
      which split a byte stream into complete JSON messages as data arrives.

  Every function delegates to `:glazer_jsonrpc`, so arguments and return
  values are the same. See the [JSON-RPC guide](guides/jsonrpc.md) for the full
  behaviour.

  ## Example

  ```elixir
  iex> Glazer.JSON.RPC.validate(%{"jsonrpc" => "2.0", "method" => "ping", "id" => 1})
  :ok
  iex> Glazer.JSON.RPC.validate(%{"jsonrpc" => "1.0", "method" => "ping"})
  {:error, {:path, [], {:no_schema_matched, %{"jsonrpc" => "1.0", "method" => "ping"}}}}

  iex> stream = Glazer.JSON.RPC.new_stream()
  iex> {:ok, [], stream} = Glazer.JSON.RPC.decode_stream(~s({"jsonrpc":"2.0",), stream)
  iex> {:ok, [msg], stream} = Glazer.JSON.RPC.decode_stream(~s("method":"a"}\\n), stream)
  iex> msg["method"]
  "a"
  iex> Glazer.JSON.RPC.stream_eof(stream)
  :ok
  ```
  """

  @doc """
  The JSON-RPC 2.0 envelope schema, as an Elixir map.

  See `:glazer_jsonrpc.schema/0`.
  """
  defdelegate schema(), to: :glazer_jsonrpc

  @doc """
  The name under which the envelope schema is registered: `"jsonrpc-2.0"`.

  See `:glazer_jsonrpc.schema_name/0`.
  """
  defdelegate schema_name(), to: :glazer_jsonrpc

  @doc """
  Register the envelope schema under `schema_name/0` in the schema registry.
  Calling it again is a no-op.

  Returns `:ok`. Raises if the schema cannot be compiled.

  See `:glazer_jsonrpc.register/0`.
  """
  defdelegate register(), to: :glazer_jsonrpc

  @doc """
  Register `params_schema` as the parameter schema for the method `name`, a
  binary such as `"sum"`. The schema is stored in the schema registry under
  `{:json_rpc, name}`.

  Returns `{:ok, version}`, or `{:error, message}` when the schema does not
  compile. Raises when `name` is not a binary.

  See `:glazer_jsonrpc.register_method/2`.
  """
  defdelegate register_method(name, params_schema), to: :glazer_jsonrpc

  @doc """
  Check that `request` is a call the server accepts. It is a single request or
  notification, or a batch (a list).

  Returns `:ok` when the call is accepted. Otherwise it returns
  `{:error, code, message}`, with these JSON-RPC error codes:

    * `-32600` `"Invalid Request"`: the envelope is invalid, the term is not a
      request, or the batch is empty;
    * `-32601` `"Method not found"`: no schema is registered for the method;
    * `-32602` `"Invalid params"`: `params` do not match the method's schema.

  For a batch, the result is a list with one entry per element, in order, each
  `:ok` or `{:error, code, message}`. A request without `params` is checked as
  `%{}`.

  This does not run the method. See `:glazer_jsonrpc.validate_call/1`.
  """
  defdelegate validate_call(request), to: :glazer_jsonrpc

  @doc """
  Check that `term` is a valid JSON-RPC 2.0 message or non-empty batch. The
  schema is registered on first use.

  Returns `:ok`, or `{:error, reason}` with the reason from
  `Glazer.Schema.validate/2`.

  See `:glazer_jsonrpc.validate/1`.
  """
  defdelegate validate(term), to: :glazer_jsonrpc

  @doc """
  Return the state of a new, empty stream. Keep one per connection.

  See `:glazer_jsonrpc.new_stream/0`.
  """
  defdelegate new_stream(), to: :glazer_jsonrpc

  @doc """
  Feed `chunk` (a binary or iolist) to the stream in state `state`.

  Returns `{:ok, messages, state}`, where `messages` holds the complete JSON
  values decoded so far, in order, and `state` is the state for the next chunk.
  Returns `{:error, reason, messages}` on malformed input, where `messages`
  holds the values decoded before the error. Close the stream after an error.

  See `:glazer_jsonrpc.decode_stream/2`.
  """
  defdelegate decode_stream(chunk, state), to: :glazer_jsonrpc

  @doc """
  Signal the end of the input. Returns `:ok` if the stream ended between
  messages, or `{:error, :incomplete}` if it ended in the middle of one.

  See `:glazer_jsonrpc.stream_eof/1`.
  """
  defdelegate stream_eof(state), to: :glazer_jsonrpc
end
