-module(glazer_jsonrpc).
-moduledoc """
JSON-RPC 2.0 envelope validation, method parameter schemas and stream framing.

This module does not dispatch calls or talk to a transport. It provides three
things on top of `glazer_json` and `glazer_schema`:

- **Envelope validation.** `schema/0` is a JSON Schema 2020-12 document for
  JSON-RPC 2.0 requests, notifications, responses, error objects and batches.
  `register/0` stores it in the schema registry under `schema_name/0`, and
  `validate/1` checks a decoded term against it.
- **Method parameter schemas.** `register_method/2` stores a JSON Schema for the
  `params` of a named method, under the registry name `{json_rpc, Name}`. Your
  dispatch code checks requests with `glazer_schema:validate({json_rpc, Name}, Params)`.
- **Stream framing.** `new_stream/0`, `decode_stream/2` and `stream_eof/1`
  split a byte stream (a socket, or stdin) into complete JSON values, one
  message at a time. Messages may be separated by any JSON whitespace, including
  newlines, or may be concatenated with no delimiter.

See `guides/jsonrpc.md` for examples.

## Example

```erlang
ok = glazer_jsonrpc:validate(#{~"jsonrpc" => ~"2.0", ~"method" => ~"ping", ~"id" => 1}),
{error, _} = glazer_jsonrpc:validate(#{~"jsonrpc" => ~"1.0", ~"method" => ~"ping"}),

S0 = glazer_jsonrpc:new_stream(),
{ok, [], S1} = glazer_jsonrpc:decode_stream(~"{\"jsonrpc\":\"2.0\",", S0),
{ok, [Msg], S2} = glazer_jsonrpc:decode_stream(~"\"method\":\"a\"}\n", S1),
#{~"method" := ~"a"} = Msg,
ok = glazer_jsonrpc:stream_eof(S2).
```
""".

-export([schema/0, schema_name/0, register/0, validate/1,
         register_method/2, validate_call/1,
         new_stream/0, decode_stream/2, stream_eof/1]).

-export_type([stream/0]).

-define(NAME, ~"jsonrpc-2.0").

-doc """
The JSON-RPC 2.0 envelope schema, as an Erlang map.

The top level accepts a single message (a request, notification or response)
or a non-empty batch of messages. A request has `jsonrpc` and `method`, and
an optional `id` and `params`. A notification is a request with no `id`. A
response has `jsonrpc` and `id`, and exactly one of `result` or `error`. The
`id` may be a string, a number or `null`. An error object has an integer `code`
and a string `message`.

The schema does not reject unknown members, because the specification does not
forbid them. It also does not reject method names beginning with `rpc.`, which
the specification reserves for internal use.
""".
-spec schema() -> map().
schema() ->
  #{~"$schema" => ~"https://json-schema.org/draft/2020-12/schema",
    ~"$id"     => ?NAME,
    ~"$defs"   => #{
      ~"id"    => #{~"type" => [~"string", ~"number", ~"null"]},
      ~"error" => #{
        ~"type"       => ~"object",
        ~"required"   => [~"code", ~"message"],
        ~"properties" => #{
          ~"code"     => #{~"type" => ~"integer"},
          ~"message"  => #{~"type" => ~"string"}
        }
      },
      ~"request" => #{
        ~"type"       => ~"object",
        ~"required"   => [~"jsonrpc", ~"method"],
        ~"properties" => #{
          ~"jsonrpc"  => #{~"const" => ~"2.0"},
          ~"method"   => #{~"type" => ~"string"},
          ~"params"   => #{~"type" => [~"object", ~"array"]},
          ~"id"       => #{~"$ref" => ~"#/$defs/id"}
        }
      },
      ~"response" => #{
        ~"type"       => ~"object",
        ~"required"   => [~"jsonrpc", ~"id"],
        ~"properties" => #{
          ~"jsonrpc"  => #{~"const" => ~"2.0"},
          ~"id"       => #{~"$ref" => ~"#/$defs/id"},
          ~"error"    => #{~"$ref" => ~"#/$defs/error"}
        },
        ~"oneOf" => [
          #{~"required" => [~"result"]},
          #{~"required" => [~"error"]}
        ]
      }
    },
    ~"anyOf" => [
      #{~"$ref" => ~"#/$defs/request"},
      #{~"$ref" => ~"#/$defs/response"},
      #{~"type" => ~"array",
        ~"minItems" => 1,
        ~"items"    => #{~"anyOf" => [
          #{~"$ref" => ~"#/$defs/request"},
          #{~"$ref" => ~"#/$defs/response"}
        ]}}
    ]}.

-doc "The name under which `schema/0` is registered.".
-spec schema_name() -> binary().
schema_name() -> ?NAME.

-doc """
Register `schema/0` under `schema_name/0` in the schema registry.

Calling it again with the same schema is a no-op. If another schema has been
registered under that name, it is replaced, as with `glazer_schema:register/2`.
""".
-spec register() -> ok.
register() ->
  case glazer_schema:register(?NAME, schema()) of
    {ok,   _Version} -> ok;
    {error, Message} -> error({invalid_schema, Message})
  end.

-doc """
Check that `Term` is a valid JSON-RPC 2.0 message or batch.

`Term` is an Erlang term, usually a map or list produced by `glazer_json`. The
schema is registered on first use. Returns `ok`, or `{error, Reason}` with the
reason from `glazer_schema:validate/2`.
""".
-spec validate(term()) -> ok | {error, term()}.
validate(Term) ->
  case glazer_schema:fetch(?NAME) of
    {ok, _}            -> ok;
    {error, not_found} -> register()
  end,
  glazer_schema:validate(?NAME, Term).

-doc """
Register `ParamsSchema` as the schema for the parameters of the JSON-RPC
method `Name`.

`Name` is the method name as a binary, such as `<<"sum">>`. The schema is stored
in the schema registry under the name `{json_rpc, Name}`, so it can be fetched with
`glazer_schema:fetch({json_rpc, Name})` and validated with
`glazer_schema:validate({json_rpc, Name}, Params)`. `ParamsSchema` is a JSON Schema
map (or `true`/`false`) for the `params` value: an object for named parameters,
or an array for positional ones.

Registering the same schema again is a no-op. A different schema replaces the
old one and increments the version, as with `glazer_schema:register/2`.

Returns `{ok, Version}`, or `{error, Message}` when the schema does not compile.
Raises `function_clause` when `Name` is not a binary.
""".
-spec register_method(binary(), map() | boolean()) ->
        {ok, pos_integer()} | {error, binary()}.
register_method(Name, ParamsSchema) when is_binary(Name) ->
  glazer_schema:register({json_rpc, Name}, ParamsSchema).

-doc """
Check that `Request` is a call the server accepts: a valid envelope, a
registered method, and `params` that match the method's schema.

`Request` is a single request or notification, or a batch (a list). The result
is:

- `ok` when the call is accepted.
- `{error, Code, Message}` when it is refused. `Code` is the JSON-RPC error code
  and `Message` is the error message, as follows:
  - `-32600` (`"Invalid Request"`): the envelope is invalid, the term is not a
    request (for example, a response), or the batch is empty.
  - `-32601` (`"Method not found"`): no schema is registered for the method. A
    method must be registered with `register_method/2` before it can be called.
  - `-32602` (`"Invalid params"`): `params` do not match the method's schema.

For a batch, the result is a list with one entry per element, in the same order,
each `ok` or `{error, Code, Message}`. A batch that is itself invalid, such as an
empty batch, returns a single `{error, -32600, ...}` tuple.

A request without a `params` member is checked as `#{}`, so a method whose
schema requires fields refuses it.

`validate_call/1` only checks the call. It does not run the method. A
notification that is refused gets no reply, as the specification requires, so
the caller must decide how to respond.
""".
-spec validate_call(term()) ->
        ok | {error, integer(), binary()} | [ok | {error, integer(), binary()}].
validate_call(Batch) when is_list(Batch) ->
  case validate(Batch) of
    ok               -> [call_check(Element) || Element <- Batch];
    {error, _}       -> invalid_request()
  end;
validate_call(Request) ->
  case validate(Request) of
    ok         -> call_check(Request);
    {error, _} -> invalid_request()
  end.

invalid_request() ->
  {error, -32600, ~"Invalid Request"}.

%% Check one element of a valid envelope. Responses are not calls.
call_check(#{~"method" := Method} = Request) ->
  case glazer_schema:fetch({json_rpc, Method}) of
    {error, not_found} ->
      {error, -32601, ~"Method not found"};
    {ok, Compiled} ->
      Params = maps:get(~"params", Request, #{}),
      case glazer_schema:validate(Compiled, Params) of
        ok         -> ok;
        {error, _} -> {error, -32602, ~"Invalid params"}
      end
  end;
call_check(_Response) ->
  invalid_request().

-opaque stream() :: undefined | term().

-doc """
Return the state of a new, empty stream.
""".
-spec new_stream() -> stream().
new_stream() -> undefined.

-doc """
Feed `Chunk` (a binary or iolist) to the stream in state `State`.

Returns `{ok, Messages, State1}`, where `Messages` is the list of complete JSON
values decoded from the stream so far, in order, and `State1` is the state to
pass with the next chunk. A value split across chunks is held until it is
complete.

Returns `{error, Reason, Messages}` if the input is not valid JSON. `Messages`
holds the values decoded before the error. The stream should then be closed,
because the state after an error is not defined. `Reason` is the reason from
`glazer_json`.
""".
-spec decode_stream(binary() | iolist(), stream()) ->
        {ok, [term()], stream()} | {error, term(), [term()]}.
decode_stream(Chunk0, State) ->
  Chunk = iolist_to_binary(Chunk0),
  case {State, is_ws(Chunk)} of
    {undefined, true} -> {ok, [], undefined};
    {undefined, false} ->
      step(fun() -> glazer_json:decode_start(Chunk, nil, glazer_json:default_decoders()) end, []);
    {Cont, _} ->
      step(fun() -> glazer_json:decode_continue(Chunk, Cont) end, [])
  end.

-doc """
Signal the end of the input.

Returns `ok` if the stream ended between messages, and `{error, incomplete}` if
it ended in the middle of a value.
""".
-spec stream_eof(stream()) -> ok | {error, incomplete}.
stream_eof(undefined) -> ok;
stream_eof(_)         -> {error, incomplete}.

%% Run one decoder step, then decode the rest of the buffer while complete
%% values are available. Acc holds the messages in reverse order.
step(Fun, Acc) ->
  try Fun() of
    {continue, Cont} -> {ok, lists:reverse(Acc), Cont};
    {Msg, _,   Rest} -> step_rest(Rest, [Msg | Acc])
  catch
    error:{parse_error, Reason} -> {error, Reason, lists:reverse(Acc)}
  end.

step_rest(Rest, Acc) ->
  case is_ws(Rest) of
    true  -> {ok, lists:reverse(Acc), undefined};
    false -> step(fun() -> glazer_json:decode_start(Rest, nil, glazer_json:default_decoders()) end, Acc)
  end.

%% True when Bin holds only JSON whitespace. Such input never starts a value,
%% so it is dropped rather than kept as a pending continuation.
is_ws(<<C, Rest/binary>>) when C =:= $\s; C =:= $\t; C =:= $\n; C =:= $\r ->
  is_ws(Rest);
is_ws(<<>>) -> true;
is_ws(_)    -> false.
