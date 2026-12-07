-module(glazer_schema_fast_test).
-include_lib("eunit/include/eunit.hrl").

%% The accept-only fast path must agree with the bytecode validator. A compile
%% with an options list, even an empty one, skips the fast path, so every
%% check below runs both and compares them with the expected verdict.

%% The verdict of the fast path and of the bytecode path must match. Returns it.
agree(Schema, Doc) ->
  {ok, Fast} = glazer:compile_schema(Schema),
  {ok, Slow} = glazer:compile_schema(Schema, []),
  FastOk = glazer:schema_validate(Fast, Doc) =:= ok,
  SlowOk = glazer:schema_validate(Slow, Doc) =:= ok,
  ?assertEqual(SlowOk, FastOk),
  FastOk.

check(Schema, Doc, Valid) ->
  ?assertEqual(Valid, agree(Schema, Doc)).

%% Enum of strings: only the listed strings are valid.
enum_strings_test() ->
  S = #{<<"enum">> => [<<"a">>, <<"b">>]},
  check(S, <<"a">>, true),
  check(S, <<"c">>, false),
  check(S, 1, false).

%% Enum of integers: the value must be the same integer.
enum_ints_test() ->
  S = #{<<"enum">> => [1, 2]},
  check(S, 1, true),
  check(S, 3, false),
  check(S, <<"1">>, false).

%% Enum of booleans.
enum_booleans_test() ->
  S = #{<<"enum">> => [true]},
  check(S, true, true),
  check(S, false, false).

%% Floats against an integer enum are not decided by the fast path. Both
%% paths must still agree, whichever verdict the bytecode gives.
enum_float_agrees_test() ->
  _ = agree(#{<<"enum">> => [1]}, 1.0),
  _ = agree(#{<<"enum">> => [1]}, 1.5),
  ok.

%% A keyword the fast path does not handle declines, so the bytecode decides.
unknown_keyword_declines_test() ->
  S = #{<<"type">> => <<"string">>, <<"format">> => <<"email">>},
  check(S, 5, false),
  _ = agree(S, <<"a@b.c">>),
  ok.

%% A property written as an atom key is found the way the bytecode finds it.
atom_keys_test() ->
  S = #{<<"required">> => [<<"name">>],
        <<"properties">> => #{<<"name">> => #{<<"type">> => <<"string">>}}},
  check(S, #{name => 1}, false),
  check(S, #{<<"name">> => <<"x">>}, true),
  _ = agree(S, #{name => <<"x">>}),
  ok.

%% String length counts UTF-8 code points, not bytes.
unicode_length_test() ->
  Min2 = #{<<"minLength">> => 2},
  check(Min2, <<"é"/utf8>>, false),
  check(Min2, <<"éé"/utf8>>, true),
  Max1 = #{<<"maxLength">> => 1},
  check(Max1, <<"日本"/utf8>>, false),
  check(Max1, <<"日"/utf8>>, true).

%% Integers beyond 2^53 are not decided by the fast path. They are integers.
big_integer_test() ->
  check(#{<<"type">> => <<"integer">>}, 9007199254740993, true),
  check(#{<<"type">> => <<"integer">>}, 1 bsl 80, true),
  %% Twitter-sized ids: an integer bound is compared exactly.
  Id = 505874924095815681,
  Min0 = #{<<"type">> => <<"integer">>, <<"minimum">> => 0},
  check(Min0, Id, true),
  check(Min0, -Id, false),
  check(#{<<"maximum">> => 10}, Id, false),
  check(#{<<"enum">> => [1, 2]}, Id, false),
  %% A float bound is not compared with a big integer here: the bytecode decides.
  check(#{<<"minimum">> => 1.5}, Id, true),
  check(#{<<"minimum">> => 1.5}, -Id, false).

%% A bound written as an integer literal is still a bound.
integer_bound_test() ->
  Min = #{<<"minimum">> => 1},
  check(Min, 0, false),
  check(Min, 1, true),
  check(Min, 1.5, true),
  Max = #{<<"maximum">> => 10},
  check(Max, 11, false),
  check(Max, 10, true).

%% "integer" accepts integral floats and rejects fractions.
integral_float_test() ->
  S = #{<<"type">> => <<"integer">>},
  check(S, 2.0, true),
  check(S, 2.5, false).

%% "required" applies to objects only.
required_non_object_test() ->
  check(#{<<"required">> => [<<"name">>]}, 5, true),
  check(#{<<"required">> => [<<"name">>]}, #{}, false).

%% Arrays: items, minItems and maxItems.
items_test() ->
  S = #{<<"type">> => <<"array">>,
        <<"items">> => #{<<"type">> => <<"integer">>},
        <<"maxItems">> => 2},
  check(S, [1, 2], true),
  check(S, [1, <<"x">>], false),
  check(S, [1, 2, 3], false),
  check(S, [], true).

%% Nested properties.
nested_properties_test() ->
  S = #{<<"properties">> =>
          #{<<"a">> => #{<<"properties">> =>
                           #{<<"b">> => #{<<"type">> => <<"string">>}}}}},
  check(S, #{<<"a">> => #{<<"b">> => <<"ok">>}}, true),
  check(S, #{<<"a">> => #{<<"b">> => 1}}, false),
  check(S, #{<<"a">> => 5}, true).

%% Small objects take the entry scan. A binary key wins over an atom key of
%% the same name, and an atom key alone is still the property's value.
scan_key_precedence_test() ->
  S = #{<<"required">> => [<<"a">>],
        <<"properties">> => #{<<"a">> => #{<<"type">> => <<"integer">>},
                              <<"b">> => #{<<"type">> => <<"string">>}}},
  check(S, #{<<"a">> => 1, a => <<"x">>}, true),
  check(S, #{a => <<"x">>}, false),
  check(S, #{a => 1}, true),
  check(S, #{<<"a">> => 1, b => 2}, false),
  check(S, #{<<"a">> => 1, <<"b">> => 2}, false),
  ok.

%% Wide objects: the names are matched by a binary search over sorted names.
wide_object_test() ->
  Names = [list_to_binary("k" ++ integer_to_list(I)) || I <- lists:seq(1, 12)],
  Props = maps:from_list([{N, #{<<"type">> => <<"integer">>}} || N <- Names]),
  S = #{<<"required">> => [hd(Names)], <<"properties">> => Props},
  Good = maps:from_list([{N, I} || {N, I} <- lists:zip(Names, lists:seq(1, 12))]),
  check(S, Good, true),
  check(S, Good#{hd(Names) => <<"bad">>}, false),
  check(S, maps:remove(hd(Names), Good), false),
  Extra = Good#{<<"other">> => <<"any">>},
  check(S, Extra, true),
  ok.

%% The schema `true` accepts everything.
true_schema_test() ->
  check(true, #{<<"any">> => [1, 2.5, null]}, true),
  check(true, <<"text">>, true).

%% Annotations and a type list: annotations are ignored, a type list declines.
annotations_test() ->
  S = #{<<"title">> => <<"t">>, <<"description">> => <<"d">>,
        <<"type">> => <<"string">>},
  check(S, <<"x">>, true),
  _ = agree(#{<<"type">> => [<<"string">>, <<"null">>]}, null),
  ok.

%% validate_json reads the text without building a term when it can decide.
%% Its verdict must equal decoding the text and validating the term.

json_agree(Schema, Text) ->
  {ok, Fast} = glazer:compile_schema(Schema),
  {ok, Slow} = glazer:compile_schema(Schema, []),
  JsonOk = glazer_schema:validate_json(Fast, Text) =:= ok,
  TermOk = glazer_schema:validate(Slow, glazer_json:decode(Text)) =:= ok,
  ?assertEqual(TermOk, JsonOk),
  JsonOk.

json_check(Schema, Text, Valid) ->
  ?assertEqual(Valid, json_agree(Schema, Text)).

json_object_test() ->
  S = #{<<"type">> => <<"object">>, <<"required">> => [<<"name">>],
        <<"properties">> => #{<<"name">> => #{<<"type">> => <<"string">>},
                              <<"age">> => #{<<"type">> => <<"integer">>, <<"minimum">> => 0}}},
  json_check(S, <<"{\"name\":\"Ann\"}">>, true),
  json_check(S, <<"{\"age\":3}">>, false),
  json_check(S, <<"{\"name\":1}">>, false),
  json_check(S, <<"{\"name\":\"Ann\",\"age\":-1}">>, false),
  json_check(S, <<"{\"name\":\"Ann\",\"age\":3,\"extra\":[1,{\"x\":null}]}">>, true),
  json_check(S, <<"[]">>, false),
  ok.

%% Whitespace between every token.
json_whitespace_test() ->
  S = #{<<"properties">> => #{<<"a">> => #{<<"type">> => <<"integer">>}}},
  json_check(S, <<" \n\t{ \"a\" \r\n : \t 1 }  \n">>, true),
  json_check(S, <<"{\"a\" : -0 }">>, true),
  json_check(S, <<"{\"a\" : 1.5e3 }">>, true),   % 1500.0 is an integer
  json_check(S, <<"{\"a\" : 1.5 }">>, false),
  ok.

json_enum_test() ->
  S = #{<<"enum">> => [<<"a">>, 2, true, null]},
  json_check(S, <<"\"a\"">>, true),
  json_check(S, <<"2">>, true),
  json_check(S, <<"true">>, true),
  json_check(S, <<"null">>, true),
  json_check(S, <<"\"b\"">>, false),
  json_check(S, <<"3">>, false),
  json_check(S, <<"false">>, false),
  ok.

json_array_test() ->
  S = #{<<"type">> => <<"array">>, <<"items">> => #{<<"type">> => <<"integer">>},
        <<"minItems">> => 1, <<"maxItems">> => 3},
  json_check(S, <<"[1,2,3]">>, true),
  json_check(S, <<"[]">>, false),
  json_check(S, <<"[1,2,3,4]">>, false),
  json_check(S, <<"[1,\"x\"]">>, false),
  ok.

%% String lengths count code points; an escaped string is decided by the term path.
json_string_test() ->
  Min2 = #{<<"minLength">> => 2},
  Q = $",
  json_check(Min2, <<Q, "é"/utf8, Q>>, false),
  json_check(Min2, <<Q, "éé"/utf8, Q>>, true),
  json_check(Min2, <<"\"\\u00e9\"">>, false),
  json_check(Min2, <<"\"\\u00e9\\u00e9\"">>, true),
  ok.

%% Integers: 18 digits are exact, larger ones decline to the term path.
json_integer_test() ->
  S = #{<<"type">> => <<"integer">>, <<"minimum">> => 0},
  json_check(S, <<"505874924095815681">>, true),
  json_check(S, <<"-505874924095815681">>, false),
  json_check(S, <<"1234567890123456789012">>, true),
  json_check(#{<<"maximum">> => 10}, <<"12">>, false),
  ok.

%% Duplicate keys: the decoder keeps the last value, and the streamed check
%% declines when any occurrence fails, so the verdict is the decoder's.
json_duplicate_key_test() ->
  S = #{<<"properties">> => #{<<"a">> => #{<<"type">> => <<"integer">>}}},
  json_check(S, <<"{\"a\":\"x\",\"a\":1}">>, true),
  json_check(S, <<"{\"a\":1,\"a\":\"x\"}">>, false),
  ok.

%% Malformed text never validates. The decoder rejects it.
json_malformed_test() ->
  {ok, Fast} = glazer:compile_schema(#{}),
  lists:foreach(fun(T) -> ?assert(raises(fun() -> glazer_schema:validate_json(Fast, T) end)) end,
                [<<"{\"a\":1,}">>, <<"[1,]">>, <<"{\"a\" 1}">>, <<"tru">>,
                 <<"\"abc">>, <<"{\"a\":1">>]),
  ok.

%% Only a parse failure counts. Any other exception propagates and fails the test.
raises(Fun) ->
  try Fun() of
    _ -> false
  catch
    error:{parse_error, _} -> true
  end.

%% The decoder accepts a leading zero ("01" is 1). The result must still equal
%% the decoder's, whatever it is.
json_leading_zero_test() ->
  json_check(#{<<"type">> => <<"integer">>}, <<"01">>, true),
  ok.

json_true_schema_test() ->
  json_check(true, <<"{\"any\":[1,2.5,null]}">>, true),
  ok.

%% Escapes: syntax is checked while reading, decoded text only when a check needs it.
json_escape_test() ->
  S = #{<<"properties">> => #{<<"a">> => #{<<"type">> => <<"string">>}}},
  json_check(S, <<"{\"a\":\"x\\\"y\\\\z\\/\\n\\t\"}">>, true),
  json_check(S, <<"{\"a\":\"\\u00e9\"}">>, true),
  json_check(S, <<"{\"a\":\"\\uD83D\\uDE00\"}">>, true),
  %% glazer_json decodes an unknown escape leniently; the fast path declines and agrees.
  json_check(S, <<"{\"a\":\"\\q\"}">>, true),
  json_check(#{<<"properties">> => #{<<"a">> => #{<<"type">> => <<"integer">>}}},
             <<"{\"\\u0061\":1}">>, true),
  json_check(#{<<"properties">> => #{<<"a">> => #{<<"type">> => <<"integer">>}}},
             <<"{\"\\u0061\":\"x\"}">>, false),
  json_check(#{<<"enum">> => [<<"é"/utf8>>]}, <<"\"\\u00e9\"">>, true),
  json_check(#{<<"enum">> => [<<"a">>]}, <<"\"\\u0061\"">>, true),
  json_check(#{<<"enum">> => [<<"a">>]}, <<"\"\\u0062\"">>, false),
  json_check(#{<<"maxLength">> => 2}, <<"\"a\\u00e9b\"">>, false),
  json_check(#{<<"maxLength">> => 3}, <<"\"a\\u00e9b\"">>, true),
  ok.
