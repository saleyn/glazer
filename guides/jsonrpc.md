# JSON-RPC 2.0 Guide

`glazer_jsonrpc` provides two things for [JSON-RPC 2.0](https://www.jsonrpc.org/specification):

- **Envelope validation.** Check that a decoded term is a well-formed request,
  notification, response, or batch.
- **Stream framing.** Split a byte stream, such as a socket or a pipe, into
  complete JSON messages as the bytes arrive.

It does not dispatch methods, pick IDs, or open connections. Those stay in
your application or in a JSON-RPC library.

## Table of content

- [JSON-RPC 2.0 Guide](#json-rpc-20-guide)
  - [Table of content](#table-of-content)
  - [Validating messages](#validating-messages)
  - [Method parameter schemas](#method-parameter-schemas)
  - [Framing a stream](#framing-a-stream)
    - [Errors](#errors)
  - [Serving requests over a socket](#serving-requests-over-a-socket)
  - [Libraries](#libraries)
  - [Limits](#limits)

## [Validating messages](#table-of-content)

`validate/1` checks a term against the JSON-RPC 2.0 envelope schema. The schema
is registered under the name `"jsonrpc-2.0"` on first use, so no setup is needed.

<details open>
<summary>Erlang</summary>

```erlang
ok = glazer_jsonrpc:validate(#{~"jsonrpc" => ~"2.0", ~"method" => ~"ping", ~"id" => 1}),

%% A notification has no id
ok = glazer_jsonrpc:validate(#{~"jsonrpc" => ~"2.0", ~"method" => ~"log"}),

%% A batch is a non-empty list of requests or responses
ok = glazer_jsonrpc:validate([
  #{~"jsonrpc" => ~"2.0", ~"method" => ~"a"},
  #{~"jsonrpc" => ~"2.0", ~"id" => 2, ~"result" => 1}
]),

{error, _} = glazer_jsonrpc:validate(#{~"jsonrpc" => ~"1.0", ~"method" => ~"ping"}).
```
</details>

<details>
<summary>Elixir</summary>

```elixir
:ok = Glazer.JSON.RPC.validate(%{"jsonrpc" => "2.0", "method" => "ping", "id" => 1})

# A notification has no id
:ok = Glazer.JSON.RPC.validate(%{"jsonrpc" => "2.0", "method" => "log"})

# A batch is a non-empty list of requests or responses
:ok =
  Glazer.JSON.RPC.validate([
    %{"jsonrpc" => "2.0", "method" => "a"},
    %{"jsonrpc" => "2.0", "id" => 2, "result" => 1}
  ])

{:error, _} = Glazer.JSON.RPC.validate(%{"jsonrpc" => "1.0", "method" => "ping"})
```
</details>


The envelope rules are:

- `jsonrpc` must be the string `"2.0"`.
- A request has a string `method`, and optionally `params` (an object or array)
  and `id`. The `id` is a string, a number, or `null`.
- A notification is a request with no `id`.
- A response has `jsonrpc` and `id`, and exactly one of `result` or `error`.
- An error object has an integer `code` and a string `message`. `data` is optional.
- A batch is a non-empty array of requests or responses.

Validation checks only the envelope. To check the method name and its `params`,
use `validate_call/1`, described in [Method parameter schemas](#method-parameter-schemas).
For example, after registering a `sum` method that needs integer `a` and `b`:

<details open>
<summary>Erlang</summary>

```erlang
{ok, 1} = glazer_jsonrpc:register_method(~"sum", #{
  ~"type" => ~"object",
  ~"required" => [~"a", ~"b"],
  ~"properties" => #{~"a" => #{~"type" => ~"integer"},
                     ~"b" => #{~"type" => ~"integer"}}
}),

%% Accepted: registered method, valid params
ok = glazer_jsonrpc:validate_call(#{~"jsonrpc" => ~"2.0", ~"method" => ~"sum",
                                    ~"params" => #{~"a" => 1, ~"b" => 2}, ~"id" => 1}),

%% Refused: params do not match the schema
{error, -32602, ~"Invalid params"} =
  glazer_jsonrpc:validate_call(#{~"jsonrpc" => ~"2.0", ~"method" => ~"sum",
                                 ~"params" => #{~"a" => 1}, ~"id" => 2}),

%% Refused: no schema is registered for the method
{error, -32601, ~"Method not found"} =
  glazer_jsonrpc:validate_call(#{~"jsonrpc" => ~"2.0", ~"method" => ~"nope", ~"id" => 3}),

%% A batch gets one result per element
[ok, {error, -32601, _}] = glazer_jsonrpc:validate_call([
  #{~"jsonrpc" => ~"2.0", ~"method" => ~"sum", ~"params" => #{~"a" => 1, ~"b" => 2}},
  #{~"jsonrpc" => ~"2.0", ~"method" => ~"nope"}
]).
```

</details>

<details>
<summary>Elixir</summary>

```elixir
{:ok, 1} =
  Glazer.JSON.RPC.register_method("sum", %{
    "type" => "object",
    "required" => ["a", "b"],
    "properties" => %{"a" => %{"type" => "integer"}, "b" => %{"type" => "integer"}}
  })

# Accepted: registered method, valid params
:ok =
  Glazer.JSON.RPC.validate_call(%{"jsonrpc" => "2.0", "method" => "sum",
                                  "params" => %{"a" => 1, "b" => 2}, "id" => 1})

# Refused: params do not match the schema
{:error, -32602, "Invalid params"} =
  Glazer.JSON.RPC.validate_call(%{"jsonrpc" => "2.0", "method" => "sum",
                                  "params" => %{"a" => 1}, "id" => 2})

# Refused: no schema is registered for the method
{:error, -32601, "Method not found"} =
  Glazer.JSON.RPC.validate_call(%{"jsonrpc" => "2.0", "method" => "nope", "id" => 3})

# A batch gets one result per element
[:ok, {:error, -32601, _}] =
  Glazer.JSON.RPC.validate_call([
    %{"jsonrpc" => "2.0", "method" => "sum", "params" => %{"a" => 1, "b" => 2}},
    %{"jsonrpc" => "2.0", "method" => "nope"}
  ])
```

</details>

The schema is also available as a plain map, and can be compiled or registered
with the schema functions:

<details open>
<summary>Erlang</summary>

```erlang
Schema = glazer_jsonrpc:schema(),
{ok, Compiled} = glazer_schema:compile(Schema),
ok = glazer_schema:validate(Compiled, #{~"jsonrpc" => ~"2.0", ~"method" => ~"ping"}).
```

</details>

<details>
<summary>Elixir</summary>

```elixir
{:ok, compiled} =
  Glazer.JSON.RPC.schema()
  |> Glazer.Schema.compile()
:ok = Glazer.Schema.validate(compiled, %{"jsonrpc" => "2.0", "method" => "ping"})
```
</details>

Other code can also validate by name after `validate/1` or `glazer_jsonrpc:register/0`
has run:

<details open>
<summary>Erlang</summary>

```erlang
ok = glazer_schema:validate(glazer_jsonrpc:schema_name(), Message).
```
</details>

<details>
<summary>Elixir</summary>

```elixir
:ok = Glazer.Schema.validate(Glazer.JSON.RPC.schema_name(), message)
```
</details>

## [Method parameter schemas](#table-of-content)

The envelope schema does not say which methods exist or what their `params`
look like. Describe each method with `register_method/2`:

<details open>
<summary>Erlang</summary>

```erlang
{ok, 1} = glazer_jsonrpc:register_method(~"sum", #{
  ~"type" => ~"object",
  ~"required" => [~"a", ~"b"],
  ~"properties" => #{~"a" => #{~"type" => ~"integer"},
                     ~"b" => #{~"type" => ~"integer"}}
}),

%% Positional parameters use an array schema
{ok, 1} = glazer_jsonrpc:register_method(~"add", #{
  ~"type" => ~"array",
  ~"prefixItems" => [#{~"type" => ~"integer"}, #{~"type" => ~"integer"}],
  ~"minItems" => 2
}).
```
</details>

<details>
<summary>Elixir</summary>

```elixir
{:ok, 1} =
  Glazer.JSON.RPC.register_method("sum", %{
    "type" => "object",
    "required" => ["a", "b"],
    "properties" => %{"a" => %{"type" => "integer"}, "b" => %{"type" => "integer"}}
  })

# Positional parameters use an array schema
{:ok, 1} =
  Glazer.JSON.RPC.register_method("add", %{
    "type" => "array",
    "prefixItems" => [%{"type" => "integer"}, %{"type" => "integer"}],
    "minItems" => 2
  })
```
</details>

- The method name is a binary. Each schema is stored in the schema registry under
  `{json_rpc, Name}`, so `glazer_schema:fetch({json_rpc, ~"sum"})` returns it.
- The second argument is any JSON Schema map or boolean, for the `params` value.
- Registering the same schema again returns the current version. A different
  schema replaces the old one and increments the version.
- `{error, Message}` means the schema did not compile, and nothing is stored.

`validate_call/1` checks a call before you run it. It checks the envelope, that
the method is registered, and that `params` match the method's schema:

<details open>
<summary>Erlang</summary>

```erlang
case glazer_jsonrpc:validate_call(Request) of
  ok                     -> run_the_method(Request);
  {error, Code, Message} -> refuse(Request, Code, Message)
end.
```
</details>

<details>
<summary>Elixir</summary>

```elixir
case Glazer.JSON.RPC.validate_call(request) do
  :ok -> run_the_method(request)
  {:error, code, message} -> refuse(request, code, message)
end
```
</details>

- `ok`: the call is accepted.
- `{error, -32600, ~"Invalid Request"}`: the envelope is invalid, the term is not
  a request (for example, a response), or the batch is empty.
- `{error, -32601, ~"Method not found"}`: no schema is registered for the method.
  Methods are refused unless registered with `register_method/2`.
- `{error, -32602, ~"Invalid params"}`: `params` do not match the method's schema.

For a batch, the result is a list with one entry per element, in order, each
`ok` or `{error, Code, Message}`. An invalid batch returns one error tuple.

A request without a `params` member is checked as `#{}`. A method whose schema
requires fields therefore refuses such a request.

`validate_call/1` does not run the method. A refused notification gets no reply,
as the specification requires, so decide how to respond in your code.

## [Framing a stream](#table-of-content)

Over a socket or a pipe, a message can arrive split across several reads, or
several messages can arrive in one read. The stream functions handle both cases.

<details open>
<summary>Erlang</summary>

```erlang
S0 = glazer_jsonrpc:new_stream(),
{ok, [], S1} = glazer_jsonrpc:decode_stream(~"{\"jsonrpc\":\"2.0\",", S0),
{ok, [Msg], S2} = glazer_jsonrpc:decode_stream(~"\"method\":\"ping\",\"id\":1}\n", S1),
ok = glazer_jsonrpc:stream_eof(S2).
```
</details>

<details>
<summary>Elixir</summary>

```elixir
s0 = Glazer.JSON.RPC.new_stream()
{:ok, [], s1} = Glazer.JSON.RPC.decode_stream(~s({"jsonrpc":"2.0",), s0)
{:ok, [_msg], s2} = Glazer.JSON.RPC.decode_stream(~s("method":"ping","id":1}\n), s1)
:ok = Glazer.JSON.RPC.stream_eof(s2)
```
</details>

- `new_stream/0` returns the state of an empty stream.
- `decode_stream(Chunk, State)` returns `{ok, Messages, State1}`. `Messages`
  is the list of complete values decoded from the stream so far, in order. A
  value split across chunks is held until it is complete. `Chunk` may be a
  binary or an iolist.
- `stream_eof(State)` returns `ok` if the stream ended between messages, and
  `{error, incomplete}` if it ended in the middle of a message.

Newlines, other whitespace, and no delimiter at all are all accepted between
messages. Newline-delimited JSON (one message per line) and concatenated JSON
both work.

### Errors

If the input is not valid JSON, `decode_stream/2` returns
`{error, Reason, Messages}`. `Messages` holds the messages decoded before the
bad input. Treat the stream as closed after an error, because its state is not
defined. Usually, reply with a parse error and close the connection.

<details open>
<summary>Erlang</summary>

```erlang
{error, Reason, Messages} = glazer_jsonrpc:decode_stream(~"{\"id\":1}\n{not json}\n", S0),
%% Messages =:= [#{~"id" => 1}]
```
</details>

<details>
<summary>Elixir</summary>

```elixir
{:error, _reason, messages} = Glazer.JSON.RPC.decode_stream("{\"id\":1}\n{not json}\n", s0)
[%{"id" => 1}] = messages
```
</details>

## [Serving requests over a socket](#table-of-content)

The loop below reads from a TCP socket in passive mode, decodes each message,
checks each call with `validate_call/1`, and replies. Register the methods before
serving (`register_methods/0` below). Adapt `run_method/2` to your service.

<details open>
<summary>Erlang</summary>

```erlang
-module(rpc_server).
-export([serve/2, register_methods/0]).

serve(Sock, State) ->
  case gen_tcp:recv(Sock, 0) of
    {ok, Data} ->
      case glazer_jsonrpc:decode_stream(Data, State) of
        {ok, Msgs, State1} ->
          lists:foreach(fun(M) -> handle(Sock, M) end, Msgs),
          serve(Sock, State1);
        {error, _Reason, Msgs} ->
          lists:foreach(fun(M) -> handle(Sock, M) end, Msgs),
          reply(Sock, error_reply(null, -32700, ~"Parse error")),
          gen_tcp:close(Sock)
      end;
    {error, closed} ->
      case glazer_jsonrpc:stream_eof(State) of
        ok                -> ok;
        {error, incomplete} -> ok  %% the peer closed in the middle of a message
      end
  end.

handle(Sock, Msg) ->
  send_replies(Sock, replies(Msg, glazer_jsonrpc:validate_call(Msg))).

%% Pair each element of Msg with its result. A batch yields a list of replies,
%% and a single message yields one reply or none.
replies(Batch, Results) when is_list(Results) ->
  [R || {M, Result} <- lists:zip(Batch, Results), R <- [reply_for(M, Result)], R =/= none];
replies(Batch, {error, Code, Message}) when is_list(Batch) ->
  error_reply(null, Code, Message);      % an invalid batch: one error, no id
replies(Msg, Result) ->
  reply_for(Msg, Result).

%% Accepted calls run; refused calls get an error, unless they are notifications.
%% Responses inside a batch are not calls, so they get no reply.
reply_for(#{~"method" := Method} = M, ok) ->
  run_method(Method, maps:find(~"id", M));
reply_for(#{~"method" := _} = M, {error, Code, Message}) ->
  refuse(maps:find(~"id", M), Code, Message);
reply_for(Scalar, {error, Code, Message}) when not is_map(Scalar) ->
  error_reply(null, Code, Message);      % not even an object: no id to reply to
reply_for(_NotACall, _Result) ->
  none.

%% A notification has no id, so it runs and gets no reply.
run_method(~"ping", {ok, Id}) ->
  #{~"jsonrpc" => ~"2.0", ~"id" => Id, ~"result" => ~"pong"};
run_method(_Method, {ok, Id}) ->
  error_reply(Id, -32603, ~"Internal error");   % add your methods here
run_method(~"ping", error) ->
  none;
run_method(_Method, error) ->
  none.                                          % add your notifications here

refuse({ok, Id}, Code, Message) -> error_reply(Id, Code, Message);
refuse(error, _Code, _Message)  -> none.

%% Register every method the server accepts. Call once before serving.
register_methods() ->
  {ok, _} = glazer_jsonrpc:register_method(~"ping", true),
  ok.

error_reply(Id, Code, Message) ->
  #{~"jsonrpc" => ~"2.0", ~"id" => Id,
    ~"error" => #{~"code" => Code, ~"message" => Message}}.

send_replies(_Sock, none) -> ok;
send_replies(_Sock, [])   -> ok;   % a batch of notifications: send nothing
send_replies(Sock, Reply) -> reply(Sock, Reply).

reply(Sock, Term) ->
  Json = glazer_json:encode(Term),  %% see guides/json.md for encode options
  gen_tcp:send(Sock, [Json, $\n]).
```
</details>

<details>
<summary>Elixir</summary>

```elixir
defmodule RPCServer do
  alias Glazer.JSON.RPC

  # Register every method the server accepts. Call once before serving.
  def register_methods do
    {:ok, _} = RPC.register_method("ping", true)
    :ok
  end

  def serve(sock, state) do
    case :gen_tcp.recv(sock, 0) do
      {:ok, data} ->
        case RPC.decode_stream(data, state) do
          {:ok, msgs, state1} ->
            Enum.each(msgs, &handle(sock, &1))
            serve(sock, state1)

          {:error, _reason, msgs} ->
            Enum.each(msgs, &handle(sock, &1))
            reply(sock, error_reply(nil, -32700, "Parse error"))
            :gen_tcp.close(sock)
        end

      {:error, :closed} ->
        case RPC.stream_eof(state) do
          :ok -> :ok
          # the peer closed in the middle of a message
          {:error, :incomplete} -> :ok
        end
    end
  end

  defp handle(sock, msg) do
    send_replies(sock, replies(msg, RPC.validate_call(msg)))
  end

  # Pair each element of msg with its result. A batch yields a list of replies,
  # and a single message yields one reply or :none.
  defp replies(batch, results) when is_list(results) do
    Enum.zip(batch, results)
    |> Enum.map(fn {m, result} -> reply_for(m, result) end)
    |> Enum.reject(&(&1 == :none))
  end

  defp replies(batch, {:error, code, message}) when is_list(batch),
    do: error_reply(nil, code, message)   # an invalid batch: one error, no id

  defp replies(msg, result), do: reply_for(msg, result)

  # Accepted calls run; refused calls get an error, unless they are notifications.
  # Responses inside a batch are not calls, so they get no reply.
  defp reply_for(%{"method" => method} = m, :ok),
    do: run_method(method, Map.fetch(m, "id"))

  defp reply_for(%{"method" => _} = m, {:error, code, message}),
    do: refuse(Map.fetch(m, "id"), code, message)

  # not even an object: no id to reply to
  defp reply_for(scalar, {:error, code, message}) when not is_map(scalar),
    do: error_reply(nil, code, message)

  defp reply_for(_not_a_call, _result), do: :none

  # A notification has no id, so it runs and gets no reply.
  defp run_method("ping", {:ok, id}),
    do: %{"jsonrpc" => "2.0", "id" => id, "result" => "pong"}

  # add your methods here
  defp run_method(_method, {:ok, id}), do: error_reply(id, -32603, "Internal error")

  # add your notifications here
  defp run_method("ping", :error), do: :none
  defp run_method(_method, :error), do: :none

  defp refuse({:ok, id}, code, message), do: error_reply(id, code, message)
  defp refuse(:error, _code, _message), do: :none

  defp error_reply(id, code, message) do
    %{"jsonrpc" => "2.0", "id" => id, "error" => %{"code" => code, "message" => message}}
  end

  # a batch of notifications: send nothing
  defp send_replies(_sock, :none), do: :ok
  defp send_replies(_sock, []), do: :ok
  defp send_replies(sock, reply), do: reply(sock, reply)

  defp reply(sock, term) do
    :gen_tcp.send(sock, [Glazer.JSON.encode!(term), ?\n])
  end
end
```
</details>

Points to note:

- Each `Messages` list can hold more than one message, so handle every element.
- A batch arrives as one list value. `validate_call/1` returns one result per
  element, and the replies are sent back as one list, as the specification requires.
- Calls to methods that are not registered are refused with `-32601`, so
  `register_methods/0` must list every method the server accepts.
- `serve/2` starts with `glazer_jsonrpc:new_stream()`.
- Malformed input gets a `-32700` parse error with a `null` id, as the specification requires.
- The handler is an example. A real service would add its own methods and
  error handling.

## [Libraries](#table-of-content)

`glazer` does not provide a transport or a dispatcher. A JSON-RPC library can supply
those, and glazer supplies the framing and validation. No maintained Erlang-native
JSON-RPC 2.0 library was found, so the options below are Elixir libraries:

- [jsonrpc2_service](https://hex.pm/packages/jsonrpc2_service): transport-independent
  services with no transport of its own. It fits `decode_stream/2` and `validate_call/1`
  directly, because you supply the sockets.
- [jsonrpc2](https://hex.pm/packages/jsonrpc2): a complete server and client with TCP/TLS
  and HTTP(S) transports, or your own transport. It uses `jason` by default, and any
  serializer can be used, so `Glazer.JSON` can replace it. Call `validate_call/1` from
  the dispatch code ([API reference](https://hexdocs.pm/jsonrpc2/api-reference.html)).
- [jsonrpc2_plug](https://hex.pm/packages/jsonrpc2_plug): exposes JSON-RPC over HTTP with
  Plug or Phoenix. Choose it when the service is HTTP.
- [jsonrpc2_spec](https://hex.pm/packages/jsonrpc2_spec): a transport-agnostic protocol
  implementation with no transport layer.
- [json_rpc](https://hex.pm/packages/json_rpc): a JSON-RPC 2.0 library at version 0.1.0.
- [jsonrpc](https://hex.pm/packages/jsonrpc) and [jsonrpcx](https://hex.pm/packages/jsonrpcx):
  Gleam packages that run on the BEAM.
- [finch_jsonrpc](https://hex.pm/packages/finch_jsonrpc): an HTTP client on Finch. Its
  last release is from 2021, so it may be unmaintained.

Not checked: whether any of these libraries validate `params` themselves, and their
licences and recent activity. Confirm these before choosing one.

## [Limits](#table-of-content)

- Each example is shown in Erlang and in Elixir. `Glazer.JSON.RPC` in Elixir has the same functions, with the same arguments and return values.
- Envelope validation does not check `method` names or `params`. Use
  `validate_call/1` for those. It checks them against the schemas registered with
  `register_method/2`, and refuses unregistered methods.
- Method names that begin with `rpc.` are accepted, because the envelope is valid. Your dispatch code should reject them if your service does not use them.
- The stream state is opaque. Keep it per connection, and do not share it between connections.
- Streams are not framed by length. A very large single message is held in memory until it is complete.
