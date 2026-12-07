-module(glazer_json_encode_buffer_test).
-include_lib("eunit/include/eunit.hrl").

%% The encoder writes into a binary it allocates. The first allocation is sized
%% from the previous output, so these tests cover outputs that grow the buffer,
%% outputs that reuse the size hint after a much larger or smaller one, a
%% failure partway through an output, and a multi-megabyte output.

expected(Term) ->
  iolist_to_binary(json:encode(Term)).

%% Strings of varying length, so one output spans many buffer sizes.
strings(N) ->
  [binary:copy(<<$a>>, I rem 300) || I <- lists:seq(1, N)].

grows_test_() ->
  [?_assertEqual(expected(strings(N)), glazer_json:encode(strings(N)))
   || N <- [1, 10, 100, 1000, 5000]].

hint_reuse_test_() ->
  Big = lists:duplicate(20000, <<"0123456789">>),
  ?_test(begin
    ?assertEqual(expected(Big), glazer_json:encode(Big)),
    ?assertEqual(<<"[1,2,3]">>, glazer_json:encode([1, 2, 3])),
    ?assertEqual(expected(Big), glazer_json:encode(Big)),
    ?assertEqual(expected(strings(3000)), glazer_json:encode(strings(3000)))
  end).

results_are_independent_test_() ->
  A = strings(200),
  B = strings(2000),
  ?_test(begin
    X = glazer_json:encode(A),
    Y = glazer_json:encode(B),
    ?assertEqual(expected(A), X),
    ?assertEqual(expected(B), Y)
  end).

error_then_recover_test_() ->
  Big = strings(5000),
  ?_test(begin
    ?assertError({encode_error, _}, glazer_json:encode([Big, self()])),
    ?assertEqual(expected(Big), glazer_json:encode(Big))
  end).

large_output_test_() ->
  %% 400000 elements of 12 bytes each ("abcdefghij" with quotes), plus one
  %% comma between elements and the two brackets: about 5 MB.
  Big = lists:duplicate(400000, <<"abcdefghij">>),
  ?_test(begin
    Out = glazer_json:encode(Big),
    ?assertEqual(2 + 400000 * 12 + 399999, byte_size(Out)),
    ?assertEqual(Big, glazer_json:decode(Out))
  end).

pretty_after_large_test_() ->
  ?_test(begin
    _ = glazer_json:encode(strings(3000)),
    Pretty = glazer_json:encode([1, 2], [pretty]),
    ?assert(is_binary(Pretty)),
    ?assertEqual([1, 2], glazer_json:decode(Pretty))
  end).
