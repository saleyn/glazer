-module(glazer_jsonrpc_test).
-include_lib("eunit/include/eunit.hrl").

%%--- envelope validation ----------------------------------------------------

valid_messages_test() ->
  Valid = [
    #{~"jsonrpc" => ~"2.0", ~"method" => ~"ping", ~"id" => 1},
    #{~"jsonrpc" => ~"2.0", ~"method" => ~"ping", ~"id" => ~"abc"},
    #{~"jsonrpc" => ~"2.0", ~"method" => ~"ping", ~"id" => null},
    #{~"jsonrpc" => ~"2.0", ~"method" => ~"notify"},
    #{~"jsonrpc" => ~"2.0", ~"method" => ~"sum", ~"params" => [1, 2], ~"id" => 3},
    #{~"jsonrpc" => ~"2.0", ~"method" => ~"sum", ~"params" => #{~"a" => 1}, ~"id" => 3},
    #{~"jsonrpc" => ~"2.0", ~"id" => 1, ~"result" => 19},
    #{~"jsonrpc" => ~"2.0", ~"id" => 1, ~"result" => null},
    #{~"jsonrpc" => ~"2.0", ~"id" => null,
      ~"error" => #{~"code" => -32600, ~"message" => ~"Invalid Request"}},
    #{~"jsonrpc" => ~"2.0", ~"id" => 1,
      ~"error" => #{~"code" => -32000, ~"message" => ~"boom", ~"data" => #{~"x" => 1}}},
    [#{~"jsonrpc" => ~"2.0", ~"method" => ~"a"},
     #{~"jsonrpc" => ~"2.0", ~"id" => 2, ~"result" => 1}]
  ],
  [?assertEqual({D, ok}, {D, glazer_jsonrpc:validate(D)}) || D <- Valid].

invalid_messages_test() ->
  Invalid = [
    #{~"method" => ~"ping", ~"id" => 1},                                 % no jsonrpc
    #{~"jsonrpc" => ~"1.0", ~"method" => ~"ping", ~"id" => 1},           % wrong version
    #{~"jsonrpc" => ~"2.0", ~"id" => 1},                                 % no method or result
    #{~"jsonrpc" => ~"2.0", ~"method" => 7, ~"id" => 1},                 % method not a string
    #{~"jsonrpc" => ~"2.0", ~"method" => ~"x", ~"params" => 3},          % params a scalar
    #{~"jsonrpc" => ~"2.0", ~"method" => ~"x", ~"id" => true},           % id a boolean
    #{~"jsonrpc" => ~"2.0", ~"method" => ~"x", ~"id" => #{}},            % id an object
    #{~"jsonrpc" => ~"2.0", ~"id" => 1, ~"result" => 1,
      ~"error" => #{~"code" => 1, ~"message" => ~"m"}},                  % result and error
    #{~"jsonrpc" => ~"2.0", ~"id" => 1},                                 % response with neither
    #{~"jsonrpc" => ~"2.0", ~"result" => 1},                             % response without id
    #{~"jsonrpc" => ~"2.0", ~"id" => 1,
      ~"error" => #{~"code" => 1.5, ~"message" => ~"m"}},                % non-integer code
    #{~"jsonrpc" => ~"2.0", ~"id" => 1,
      ~"error" => #{~"code" => 1}},                                      % error without message
    [],                                                                  % empty batch
    [#{~"jsonrpc" => ~"2.0", ~"method" => ~"a"}, 42],                    % bad batch member
    ~"str", 42, null
  ],
  [?assertMatch({error, _}, glazer_jsonrpc:validate(I)) || I <- Invalid].

validate_registers_schema_test() ->
  Name = glazer_jsonrpc:schema_name(),
  ?assertEqual(~"jsonrpc-2.0", Name),
  ?assertEqual(ok, glazer_jsonrpc:validate(#{~"jsonrpc" => ~"2.0", ~"method" => ~"p"})),
  ?assertMatch({ok, _}, glazer_schema:fetch(Name)),
  % The schema is also usable by name, as any registered schema is.
  ?assertEqual(ok, glazer_schema:validate(Name, #{~"jsonrpc" => ~"2.0", ~"method" => ~"p"})),
  ?assertMatch({error, _}, glazer_schema:validate(Name, #{~"jsonrpc" => ~"2.0"})).

register_is_idempotent_test() ->
  ?assertEqual(ok, glazer_jsonrpc:register()),
  ?assertEqual(ok, glazer_jsonrpc:register()),
  ?assertEqual(ok, glazer_jsonrpc:validate(#{~"jsonrpc" => ~"2.0", ~"method" => ~"p"})).

schema_compiles_test() ->
  ?assertMatch({ok, _}, glazer_schema:compile(glazer_jsonrpc:schema(), [{registry, false}])).

%%--- stream framing ---------------------------------------------------------

%% Feed all chunks in order and collect the messages, checking the final state.
feed(Chunks) ->
  lists:foldl(
    fun(Chunk, {Msgs, S}) ->
      {ok, New, S1} = glazer_jsonrpc:decode_stream(Chunk, S),
      {Msgs ++ New, S1}
    end,
    {[], glazer_jsonrpc:new_stream()},
    Chunks).

newline_delimited_test() ->
  In = <<"{\"id\":1,\"method\":\"a\"}\n{\"id\":2,\"method\":\"b\"}\n">>,
  {Msgs, S} = feed([In]),
  ?assertEqual([#{~"id" => 1, ~"method" => ~"a"}, #{~"id" => 2, ~"method" => ~"b"}], Msgs),
  ?assertEqual(ok, glazer_jsonrpc:stream_eof(S)).

concatenated_without_delimiter_test() ->
  In = <<"{\"id\":1}{\"id\":2}[{\"id\":3}]">>,
  {Msgs, S} = feed([In]),
  ?assertEqual([#{~"id" => 1}, #{~"id" => 2}, [#{~"id" => 3}]], Msgs),
  ?assertEqual(ok, glazer_jsonrpc:stream_eof(S)).

byte_by_byte_test() ->
  In = <<"{\"jsonrpc\":\"2.0\",\"method\":\"sum\",\"params\":[1,2],\"id\":1}\n",
         "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":3}\n">>,
  Chunks = [<<B>> || <<B>> <= In],
  {Msgs, S} = feed(Chunks),
  ?assertEqual(2, length(Msgs)),
  ?assertEqual([3], [R || #{~"result" := R} <- Msgs]),
  ?assertEqual(ok, glazer_jsonrpc:stream_eof(S)).

split_across_chunks_test() ->
  {Msgs, S} = feed([<<"{\"met">>, <<"hod\":\"a\"}\n{\"method\"">>, <<":\"b\"}">>, <<"\n">>]),
  ?assertEqual([#{~"method" => ~"a"}, #{~"method" => ~"b"}], Msgs),
  ?assertEqual(ok, glazer_jsonrpc:stream_eof(S)).

iolist_chunks_test() ->
  {Msgs, _} = feed([[<<"{\"a\":">>, "1", <<"}">>], ["\n", <<"{\"b\":2}">>]]),
  ?assertEqual([#{~"a" => 1}, #{~"b" => 2}], Msgs).

whitespace_only_chunks_test() ->
  {Msgs, S} = feed([<<"\n">>, <<"  \r\n\t">>, <<"{\"a\":1}">>, <<"\n\n">>, <<" ">>]),
  ?assertEqual([#{~"a" => 1}], Msgs),
  ?assertEqual(ok, glazer_jsonrpc:stream_eof(S)).

empty_stream_eof_test() ->
  ?assertEqual(ok, glazer_jsonrpc:stream_eof(glazer_jsonrpc:new_stream())),
  {ok, [], S} = glazer_jsonrpc:decode_stream(<<>>, glazer_jsonrpc:new_stream()),
  ?assertEqual(ok, glazer_jsonrpc:stream_eof(S)).

eof_mid_message_test() ->
  {ok, [], S} = glazer_jsonrpc:decode_stream(<<"{\"a\":">>, glazer_jsonrpc:new_stream()),
  ?assertEqual({error, incomplete}, glazer_jsonrpc:stream_eof(S)).

eof_after_bare_number_test() ->
  % A number at the end of the stream is not a JSON-RPC message, so it is
  % reported as incomplete rather than decoded.
  {ok, [], S} = glazer_jsonrpc:decode_stream(<<"123">>, glazer_jsonrpc:new_stream()),
  ?assertEqual({error, incomplete}, glazer_jsonrpc:stream_eof(S)).

malformed_mid_stream_test() ->
  Chunk = <<"{\"id\":1}\n{\"id\":2}\n{not json}\n{\"id\":4}\n">>,
  {error, _Reason, Msgs} = glazer_jsonrpc:decode_stream(Chunk, glazer_jsonrpc:new_stream()),
  ?assertEqual([#{~"id" => 1}, #{~"id" => 2}], Msgs).

malformed_in_later_chunk_test() ->
  {ok, [#{~"id" := 1}], S1} =
    glazer_jsonrpc:decode_stream(<<"{\"id\":1}\n{\"id\"">>, glazer_jsonrpc:new_stream()),
  {error, _Reason, []} = glazer_jsonrpc:decode_stream(<<"x}">>, S1).

%% Framing plus validation, as a caller would use them together.
framed_validation_test() ->
  Input = <<"{\"jsonrpc\":\"2.0\",\"method\":\"ping\",\"id\":1}\n",
            "{\"jsonrpc\":\"1.0\",\"method\":\"ping\",\"id\":2}\n">>,
  {ok, Msgs, _} = glazer_jsonrpc:decode_stream(Input, glazer_jsonrpc:new_stream()),
  Results = [case glazer_jsonrpc:validate(M) of ok -> ok; E -> E end || M <- Msgs],
  ?assertMatch([ok, {error, _}], Results).

%% --- method parameter registration -----------------------------------------

sum_params_schema() ->
  #{~"type" => ~"object",
    ~"required" => [~"a", ~"b"],
    ~"properties" => #{~"a" => #{~"type" => ~"integer"},
                       ~"b" => #{~"type" => ~"integer"}}}.

register_method_stores_under_json_rpc_name_test() ->
  Name = ~"test_register_sum",
  ?assertMatch({ok, 1}, glazer_jsonrpc:register_method(Name, sum_params_schema())),
  ?assertMatch({ok, {schema, _}}, glazer_schema:fetch({json_rpc, Name})),
  ?assertEqual(ok, glazer_schema:validate({json_rpc, Name}, #{~"a" => 1, ~"b" => 2})),
  ?assertMatch({error, _}, glazer_schema:validate({json_rpc, Name}, #{~"a" => 1})),
  ?assertMatch({error, _}, glazer_schema:validate({json_rpc, Name}, #{~"a" => ~"x", ~"b" => 2})).

register_method_is_idempotent_test() ->
  Name = ~"test_register_idempotent",
  ?assertMatch({ok, 1}, glazer_jsonrpc:register_method(Name, sum_params_schema())),
  ?assertMatch({ok, 1}, glazer_jsonrpc:register_method(Name, sum_params_schema())).

register_method_replaces_schema_test() ->
  Name = ~"test_register_replace",
  {ok, 1} = glazer_jsonrpc:register_method(Name, sum_params_schema()),
  ?assertMatch({ok, 2}, glazer_jsonrpc:register_method(Name, #{~"type" => ~"array"})),
  ?assertEqual(ok, glazer_schema:validate({json_rpc, Name}, [1, 2])).

register_method_positional_params_test() ->
  Name = ~"test_register_positional",
  Schema = #{~"type" => ~"array",
             ~"prefixItems" => [#{~"type" => ~"integer"}, #{~"type" => ~"integer"}],
             ~"minItems" => 2},
  ?assertMatch({ok, _}, glazer_jsonrpc:register_method(Name, Schema)),
  ?assertEqual(ok, glazer_schema:validate({json_rpc, Name}, [1, 2])),
  ?assertMatch({error, _}, glazer_schema:validate({json_rpc, Name}, [1, ~"two"])).

register_method_names_are_per_method_test() ->
  {ok, _} = glazer_jsonrpc:register_method(~"test_method_one", sum_params_schema()),
  ?assertMatch({error, not_found}, glazer_schema:fetch({json_rpc, ~"test_method_none"})).

register_method_invalid_schema_test() ->
  ?assertMatch({error, _},
               glazer_jsonrpc:register_method(~"test_register_bad", #{~"type" => ~"bogus"})),
  ?assertMatch({error, not_found}, glazer_schema:fetch({json_rpc, ~"test_register_bad"})).

register_method_non_binary_name_test() ->
  ?assertError(function_clause, glazer_jsonrpc:register_method(sum, sum_params_schema())),
  ?assertError(function_clause, glazer_jsonrpc:register_method("sum", sum_params_schema())).

%% --- validate_call ----------------------------------------------------------

validate_call_setup() ->
  {ok, _} = glazer_jsonrpc:register_method(~"vc_sum", sum_params_schema()),
  {ok, _} = glazer_jsonrpc:register_method(~"vc_ping", true),
  ok.

validate_call_accepts_registered_call_test() ->
  ok = validate_call_setup(),
  ?assertEqual(ok, glazer_jsonrpc:validate_call(
    #{~"jsonrpc" => ~"2.0", ~"method" => ~"vc_sum", ~"params" => #{~"a" => 1, ~"b" => 2}, ~"id" => 1})),
  ?assertEqual(ok, glazer_jsonrpc:validate_call(
    #{~"jsonrpc" => ~"2.0", ~"method" => ~"vc_ping", ~"id" => 2})).

validate_call_unknown_method_test() ->
  ok = validate_call_setup(),
  ?assertEqual({error, -32601, ~"Method not found"}, glazer_jsonrpc:validate_call(
    #{~"jsonrpc" => ~"2.0", ~"method" => ~"vc_unknown", ~"id" => 1})).

validate_call_invalid_params_test() ->
  ok = validate_call_setup(),
  Bad = [#{~"a" => 1},                          % b missing
         #{~"a" => ~"x", ~"b" => 2},            % wrong type
         [1, 2]],                               % array where an object is required
  [?assertEqual({error, -32602, ~"Invalid params"}, glazer_jsonrpc:validate_call(
     #{~"jsonrpc" => ~"2.0", ~"method" => ~"vc_sum", ~"params" => P, ~"id" => 1})) || P <- Bad].

validate_call_missing_params_is_checked_as_empty_object_test() ->
  ok = validate_call_setup(),
  % sum requires a and b, so a call without params is refused...
  ?assertEqual({error, -32602, ~"Invalid params"}, glazer_jsonrpc:validate_call(
    #{~"jsonrpc" => ~"2.0", ~"method" => ~"vc_sum", ~"id" => 1})),
  % ...and a method whose schema accepts any value is accepted.
  ?assertEqual(ok, glazer_jsonrpc:validate_call(
    #{~"jsonrpc" => ~"2.0", ~"method" => ~"vc_ping", ~"id" => 1})).

validate_call_invalid_envelope_test() ->
  ok = validate_call_setup(),
  ?assertEqual({error, -32600, ~"Invalid Request"}, glazer_jsonrpc:validate_call(
    #{~"jsonrpc" => ~"1.0", ~"method" => ~"vc_ping", ~"id" => 1})),
  ?assertEqual({error, -32600, ~"Invalid Request"}, glazer_jsonrpc:validate_call([])).

validate_call_response_is_not_a_call_test() ->
  ok = validate_call_setup(),
  ?assertEqual({error, -32600, ~"Invalid Request"}, glazer_jsonrpc:validate_call(
    #{~"jsonrpc" => ~"2.0", ~"id" => 1, ~"result" => 3})).

validate_call_notification_test() ->
  ok = validate_call_setup(),
  % Accepted and refused notifications are checked the same way as requests.
  ?assertEqual(ok, glazer_jsonrpc:validate_call(
    #{~"jsonrpc" => ~"2.0", ~"method" => ~"vc_sum", ~"params" => #{~"a" => 1, ~"b" => 2}})),
  ?assertEqual({error, -32601, ~"Method not found"}, glazer_jsonrpc:validate_call(
    #{~"jsonrpc" => ~"2.0", ~"method" => ~"vc_unknown"})).

validate_call_batch_test() ->
  ok = validate_call_setup(),
  Batch = [
    #{~"jsonrpc" => ~"2.0", ~"method" => ~"vc_sum", ~"params" => #{~"a" => 1, ~"b" => 2}, ~"id" => 1},
    #{~"jsonrpc" => ~"2.0", ~"method" => ~"vc_unknown", ~"id" => 2},
    #{~"jsonrpc" => ~"2.0", ~"method" => ~"vc_sum", ~"params" => #{~"a" => 1}, ~"id" => 3},
    #{~"jsonrpc" => ~"2.0", ~"id" => 4, ~"result" => 1}
  ],
  ?assertEqual([ok,
                {error, -32601, ~"Method not found"},
                {error, -32602, ~"Invalid params"},
                {error, -32600, ~"Invalid Request"}],
               glazer_jsonrpc:validate_call(Batch)).

validate_call_batch_of_valid_calls_test() ->
  ok = validate_call_setup(),
  % a batch of valid calls gives a list, not ok
  ?assertEqual([ok, ok], glazer_jsonrpc:validate_call([
    #{~"jsonrpc" => ~"2.0", ~"method" => ~"vc_ping", ~"id" => 1},
    #{~"jsonrpc" => ~"2.0", ~"method" => ~"vc_ping"}])).
