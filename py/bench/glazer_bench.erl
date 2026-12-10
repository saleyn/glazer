%% Benchmarks glazer's Erlang API (the NIF) on the same corpora as the Python benchmarks.
%%
%% Timing matches python/harness.py: a warmup, then batches calibrated to a target
%% duration, then SAMPLES batches, reporting the median (p50), p99 and minimum per call
%% in microseconds. Results go to results/erlang-<timestamp>.json, in the same record
%% format as the Python results, so compare.py reads both.
%%
%% Run with `make bench-erl` (needs glazer's prod build; see the Makefile).
-module(glazer_bench).
-export([main/0]).

main() ->
    Root = os:getenv("BENCH_ROOT", "."),
    Cfg = config(os:getenv("BENCH_LONG")),
    Manifest = glazer_json:decode(read(filename:join(Root, "manifest.json"))),
    Corpus = maps:get(<<"corpus">>, Manifest),
    Records = lists:append([entry_records(Root, Cfg, E) || E <- Corpus]),
    write_results(Root, Records),
    ok.

%% Same settings as harness.py: WARMUP_S, BATCH_S, SAMPLES (BENCH_LONG for longer runs).
config(false) -> {0.05, 0.02, 15};
config("") -> {0.05, 0.02, 15};
config(_) -> {0.3, 0.1, 50}.

read(Path) ->
    {ok, Bin} = file:read_file(Path),
    Bin.

entry_records(Root, Cfg, E) ->
    Id = maps:get(<<"id">>, E),
    Raw = read(filename:join(Root, binary_to_list(maps:get(<<"file">>, E)))),
    Bytes = byte_size(Raw),
    Term = glazer_json:decode(Raw),
    %% What the encoder writes must decode back to the same term, or the timing is meaningless.
    Term = glazer_json:decode(glazer_json:encode(Term)),
    [record(Id, Bytes, <<"json.decode">>, measure(fun() -> glazer_json:decode(Raw) end, Cfg), undefined),
     record(Id, Bytes, <<"json.encode">>, measure(fun() -> glazer_json:encode(Term) end, Cfg), undefined)
     | schema_records(Root, Cfg, E, Id, Raw, Bytes, Term)].

schema_records(Root, Cfg, E, Id, Raw, Bytes, Term) ->
    case maps:get(<<"schema">>, E) of
        null ->
            [];
        SchemaFile ->
            SchemaTerm = glazer_json:decode(read(filename:join(Root, binary_to_list(SchemaFile)))),
            {ok, Compiled} = glazer_schema:compile(SchemaTerm),
            Valid = verdict(glazer_schema:validate(Compiled, Term)),
            %% Validating the bytes must give the same verdict as validating the decoded term.
            %% validate_json reads the text without building a term when it can decide.
            Valid = verdict(glazer_schema:validate(Compiled, glazer_json:decode(Raw))),
            Valid = verdict(glazer_schema:validate_json(Compiled, Raw)),
            [record(Id, Bytes, <<"schema.validate">>,
                    measure(fun() -> glazer_schema:validate(Compiled, Term) end, Cfg), Valid),
             record(Id, Bytes, <<"schema.validate_bytes">>,
                    measure(fun() -> glazer_schema:validate_json(Compiled, Raw) end, Cfg), Valid)]
    end.

verdict(ok) -> true;
verdict({error, _}) -> false.

%% Returns #{p50, p99, min, samples} in microseconds per call.
measure(Fun, {Warm, Batch, Samples}) ->
    warm(Fun, Warm),
    N = calibrate(Fun, Batch, 1),
    PerCall = lists:sort([sample(Fun, N) || _ <- lists:seq(1, Samples)]),
    Len = length(PerCall),
    #{p50 => median(PerCall),
      p99 => lists:nth(min(Len - 1, trunc(0.99 * Len)) + 1, PerCall),
      min => hd(PerCall),
      samples => Samples}.

warm(Fun, Secs) ->
    End = now_ns() + round(Secs * 1.0e9),
    warm_until(Fun, End).

warm_until(Fun, End) ->
    case now_ns() < End of
        true -> Fun(), warm_until(Fun, End);
        false -> ok
    end.

calibrate(Fun, Batch, N) ->
    T0 = now_ns(),
    run_n(Fun, N),
    case (now_ns() - T0) / 1.0e9 >= Batch of
        true -> N;
        false -> calibrate(Fun, Batch, N * 2)
    end.

sample(Fun, N) ->
    T0 = now_ns(),
    run_n(Fun, N),
    (now_ns() - T0) / 1000.0 / N.

run_n(_, 0) -> ok;
run_n(Fun, N) -> Fun(), run_n(Fun, N - 1).

median(S) ->
    L = length(S),
    case L rem 2 of
        1 -> lists:nth((L + 1) div 2, S);
        0 -> (lists:nth(L div 2, S) + lists:nth(L div 2 + 1, S)) / 2
    end.

now_ns() -> erlang:monotonic_time(nanosecond).

record(Id, Bytes, Op, M, Valid) ->
    P50 = maps:get(p50, M),
    Base = #{<<"lang">> => <<"erlang">>,
             <<"lib">> => <<"glazer-erl">>,
             <<"runtime">> => runtime(),
             <<"op">> => Op,
             <<"corpus">> => Id,
             <<"bytes">> => Bytes,
             <<"ops_per_sec">> => sig6(1.0e6 / P50),
             <<"mb_per_s">> => sig6(Bytes / P50),  % bytes per microsecond == MB/s
             <<"p50_us">> => sig6(P50),
             <<"p99_us">> => sig6(maps:get(p99, M)),
             <<"min_us">> => sig6(maps:get(min, M)),
             <<"samples">> => maps:get(samples, M),
             <<"machine">> => machine(),
             <<"timestamp">> => timestamp()},
    case Valid of
        undefined -> Base;
        _ -> Base#{<<"valid">> => Valid}
    end.

%% Six significant figures, as result_record does in harness.py.
sig6(X) when X == 0 -> 0.0;
sig6(X) ->
    E = trunc(math:floor(math:log10(abs(X)))),
    Scale = math:pow(10, 5 - E),
    round(X * Scale) / Scale.

runtime() ->
    iolist_to_binary(["erlang OTP ", erlang:system_info(otp_release), ", glazer NIF"]).

machine() ->
    {OsFamily, _} = os:type(),
    #{<<"cpu">> => <<"unknown">>,
      <<"os">> => atom_to_binary(OsFamily),
      <<"arch">> => list_to_binary(erlang:system_info(system_architecture))}.

timestamp() ->
    list_to_binary(calendar:system_time_to_rfc3339(erlang:system_time(second), [{offset, "Z"}])).

write_results(Root, Records) ->
    Dir = filename:join(Root, "results"),
    ok = filelib:ensure_dir(filename:join(Dir, "placeholder")),
    %% File name stamp as in Python: 2026-12-05T03-05-14 (UTC, no zone suffix).
    Stamp = string:replace(lists:droplast(binary_to_list(timestamp())), ":", "-", all),
    Path = filename:join(Dir, "erlang-" ++ Stamp ++ ".json"),
    ok = file:write_file(Path, [glazer_json:encode(Records), "\n"]).
    %[io:format("erlang ~-10s ~-22s ~-9s ~12.1f MB/s  p50 ~.3f us~n",
    %           [binary_to_list(maps:get(<<"lib">>, R)), binary_to_list(maps:get(<<"op">>, R)),
    %            binary_to_list(maps:get(<<"corpus">>, R)), maps:get(<<"mb_per_s">>, R),
    %            maps:get(<<"p50_us">>, R)]) || R <- Records],
    %io:format("wrote ~s~n", [Path]).
