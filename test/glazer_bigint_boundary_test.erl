-module(glazer_bigint_boundary_test).
-include_lib("eunit/include/eunit.hrl").

%% Boundary tests for the bigint paths in c_src/glazer_bigint.hpp: the int64
%% and uint64 limits, the 18/19-digit fast-path cutoff, 9-digit limb chunks,
%% leading zeros, signs, and invalid text.

-define(I64_MAX,  9223372036854775807).
-define(I64_MIN, -9223372036854775808).
-define(U64_MAX,  18446744073709551615).

boundary_values() ->
  [0, 1, -1,
   ?I64_MAX, ?I64_MIN,
   ?I64_MAX + 1, ?I64_MIN - 1,
   ?U64_MAX, ?U64_MAX + 1, -(?U64_MAX + 1),
   1000000000, 999999999, 999999999999999999,
   1000000000000000000, 1000000000000000000000000000,
   1 bsl 96, -(1 bsl 96) + 1,
   1 bsl 200 + 12345,
   -(10 bsl 100)].

%% Encode to decimal text and decode back, for each boundary value.
encode_decode_roundtrip_test() ->
  [begin
     Text = glazer:encode_integer(N),
     ?assertEqual(integer_to_binary(N), Text),
     ?assertEqual(N, glazer:decode_integer(Text))
   end || N <- boundary_values()],
  ok.

%% Decimal digit counts around the 18-digit fast path and the 9-digit limb
%% chunks: every length from 1 to 40 digits, positive and negative.
digit_length_test() ->
  [begin
     Digits = binary:copy(<<"7">>, Len),
     N = binary_to_integer(Digits),
     ?assertEqual(N, glazer:decode_integer(Digits)),
     ?assertEqual(-N, glazer:decode_integer(<<"-", Digits/binary>>))
   end || Len <- lists:seq(1, 40)],
  ok.

%% Leading zeros and an explicit plus sign are accepted; the value is the same.
leading_zero_and_sign_test() ->
  ?assertEqual(123, glazer:decode_integer(<<"000123">>)),
  ?assertEqual(0, glazer:decode_integer(<<"-0">>)),
  ?assertEqual(0, glazer:decode_integer(<<"0000000000000000000000000">>)),
  ?assertEqual(42, glazer:decode_integer(<<"+42">>)),
  ?assertEqual(123456789012345678901234567890,
               glazer:decode_integer(<<"000000000000000000000123456789012345678901234567890">>)),
  ok.

%% The exact int64 limits decode to the right integers, and one past each limit
%% still decodes (as a bignum) rather than wrapping.
int64_limits_test() ->
  ?assertEqual(?I64_MAX, glazer:decode_integer(<<"9223372036854775807">>)),
  ?assertEqual(?I64_MIN, glazer:decode_integer(<<"-9223372036854775808">>)),
  ?assertEqual(?I64_MAX + 1, glazer:decode_integer(<<"9223372036854775808">>)),
  ?assertEqual(?I64_MIN - 1, glazer:decode_integer(<<"-9223372036854775809">>)),
  ?assertEqual(?U64_MAX, glazer:decode_integer(<<"18446744073709551615">>)),
  ok.

%% Invalid text is reported, not decoded to a wrong value.
invalid_text_test() ->
  [?assertEqual({error, invalid_number_format}, glazer:try_decode_integer(S))
   || S <- [<<"">>, <<"-">>, <<"+">>, <<"12a">>, <<"1.5">>, <<" 1">>, <<"1 ">>,
            <<"--1">>, <<"0x10">>]],
  ?assertError(invalid_number_format, glazer:decode_integer(<<"abc">>)),
  ok.

%% JSON decode and encode around the int64 limits and past them.
json_int64_boundary_test() ->
  Text = <<"[9223372036854775807,9223372036854775808,-9223372036854775808,"
           "-9223372036854775809,18446744073709551616]">>,
  Expected = [?I64_MAX, ?I64_MAX + 1, ?I64_MIN, ?I64_MIN - 1, ?U64_MAX + 1],
  ?assertEqual(Expected, glazer_json:decode(Text)),
  ?assertEqual(Text, iolist_to_binary(glazer_json:encode(Expected))),
  ok.

%% Bigints nested in objects round-trip through JSON with their exact value.
json_nested_bignum_test() ->
  Big = 123456789012345678901234567890123456789,
  Doc = #{<<"n">> => Big, <<"neg">> => -Big, <<"list">> => [Big, 1]},
  Encoded = iolist_to_binary(glazer_json:encode(Doc)),
  ?assertEqual(Doc, glazer_json:decode(Encoded)),
  ok.

%% Bigints used as map keys in encoded output keep their decimal text.
json_bignum_key_test() ->
  Big = 98765432109876543210987654321,
  Encoded = iolist_to_binary(glazer_json:encode(#{Big => <<"v">>})),
  ?assertEqual(<<"{\"98765432109876543210987654321\":\"v\"}">>, Encoded),
  ok.
