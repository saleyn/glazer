#!/usr/bin/env escript
%%! -pa _build/test/lib/glazer/ebin
%%
%% Runs the official JSON-Schema-Test-Suite validation tests against glazer.
%%
%% Usage (from the repository root, after `rebar3 as test compile`):
%%   test/json_schema_suite.es <path to JSON-Schema-Test-Suite/validation/tests>
%%
%% Exits 0 when every in-scope test passes; 1 on any failure or uncompilable group.
%% Scope: JSON Schema 2020-12. Excluded groups are counted per reason:
%%   - draft_specific: `compatibility` does not cover 2020 (including "9999", the unreleased v1
%%     dialect, as the suite's maintainers confirmed in json-schema-org/JSON-Schema-Test-Suite#1277)
%%   - legacy: legacy keywords or forms in a group without `compatibility`
%%   - regex, bignum, annotation_only, optional, proposal_or_vocab
%% A group's `externalSchemas` documents are used when compiling that group.

-export([main/1]).

main([TestsDir]) ->
  Files = lists:sort(filelib:fold_files(TestsDir, "\\.json$", true, fun(F, L) -> [F | L] end, [])),
  Init = #{pass => 0, fail => 0, cerr => 0, excluded => #{}},
  Totals = lists:foldl(fun(F, Acc) -> run_file(F, TestsDir, Acc) end, Init, Files),
  print_summary(Totals),
  case maps:get(fail, Totals) + maps:get(cerr, Totals) of
    0 -> halt(0);
    _ -> halt(1)
  end;
main(_) ->
  io:format("usage: json_schema_suite.es <path to JSON-Schema-Test-Suite/validation/tests>~n"),
  halt(2).

%% --- summary ---------------------------------------------------------------

%% Human-readable reason labels for excluded groups
exclusion_label(draft_specific)  -> "Other drafts (compatibility excludes 2020-12)";
exclusion_label(legacy)          -> "Legacy keywords (no compatibility field)";
exclusion_label(regex)           -> "ECMAScript-only regex syntax";
exclusion_label(bignum)          -> "Bignum numbers";
exclusion_label(annotation_only) -> "Content annotations";
exclusion_label(optional)        -> "Optional features";
exclusion_label(proposal_or_vocab) -> "Proposals and vocabularies";
exclusion_label(Other)           -> atom_to_list(Other).

print_summary(Totals) ->
  Pass = maps:get(pass, Totals),
  Fail = maps:get(fail, Totals),
  Cerr = maps:get(cerr, Totals),
  InScope = Pass + Fail + Cerr,
  Excluded = maps:get(excluded, Totals),
  ExcludedTotal = lists:sum(maps:values(Excluded)),
  Rows = lists:reverse(lists:keysort(2, maps:to_list(Excluded))),
  io:format("~nJSON Schema test suite, 2020-12 scope~n~n"),
  io:format("  ~-22s ~6w~n", ["Passed", Pass]),
  io:format("  ~-22s ~6w~n", ["Failed", Fail]),
  io:format("  ~-22s ~6w~n", ["Did not compile", Cerr]),
  io:format("  ~s~n", [lists:duplicate(31, $-)]),
  io:format("  ~-22s ~6w~n~n", ["In scope", InScope]),
  io:format("Excluded: ~w tests~n", [ExcludedTotal]),
  [io:format("  ~-56s ~6w~n", [exclusion_label(Reason), Count]) || {Reason, Count} <- Rows],
  io:format("~n"),
  case Fail + Cerr of
    0 -> io:format("RESULT: PASS (all in-scope tests pass)~n");
    N -> io:format("RESULT: FAIL (~w in-scope tests failed or did not compile)~n", [N])
  end.

%% --- scope -----------------------------------------------------------------

file_reason(Rel) ->
  Base = filename:basename(Rel),
  case true of
    _ when Base =:= "disallow.json"; Base =:= "extends.json"; Base =:= "recursiveRef.json" -> legacy;
    _ when Base =:= "vocabulary.json" -> proposal_or_vocab;
    _ ->
      case {string:find(Rel, "-legacy.json"), string:prefix(Rel, "proposals/"), string:prefix(Rel, "optional/")} of
        {nomatch, nomatch, nomatch} ->
          none;
        {nomatch, nomatch, Opt} when Opt =/= nomatch ->
          case {string:prefix(Opt, "format"), Opt} of
            {nomatch, "bignum.json"} -> bignum;
            {nomatch, "ecmascript-regex.json"} -> regex;
            {nomatch, "non-bmp-regex.json"} -> regex;
            {nomatch, "dependencies-compatibility.json"} -> legacy;
            {nomatch, "content.json"} -> annotation_only;
            {nomatch, _} -> optional;
            _ -> format
          end;
        {nomatch, Prop, _} when Prop =/= nomatch -> proposal_or_vocab;
        _ -> legacy
      end
  end.

%% A group is draft-specific when its schema uses a keyword or form that only
%% earlier drafts define.
legacy_schema(Term) when is_map(Term) ->
  maps:fold(fun(K, V, Acc) ->
                Acc orelse legacy_key(K, V) orelse legacy_schema(V)
            end, false, Term);
legacy_schema(Term) when is_list(Term) -> lists:any(fun legacy_schema/1, Term);
legacy_schema(_) -> false.

legacy_key(<<"dependencies">>, _) -> true;
legacy_key(<<"disallow">>, _) -> true;
legacy_key(<<"extends">>, _) -> true;
legacy_key(<<"divisibleBy">>, _) -> true;
legacy_key(<<"type">>, <<"any">>) -> true;   % draft 3
legacy_key(<<"type">>, V) when is_map(V) -> true;
legacy_key(<<"type">>, V) when is_list(V) -> lists:any(fun(T) -> not is_binary(T) orelse T =:= <<"any">> end, V);
legacy_key(<<"additionalItems">>, _) -> true;
legacy_key(<<"$recursiveRef">>, _) -> true;
legacy_key(<<"$recursiveAnchor">>, _) -> true;
legacy_key(<<"items">>, V) when is_list(V) -> true;
legacy_key(<<"exclusiveMinimum">>, V) when is_boolean(V) -> true;
legacy_key(<<"exclusiveMaximum">>, V) when is_boolean(V) -> true;
legacy_key(<<"required">>, V) when is_boolean(V) -> true;
legacy_key(<<"$schema">>, V) when is_binary(V) ->
  binary:match(V, <<"draft-0">>) =/= nomatch orelse binary:match(V, <<"2019-09">>) =/= nomatch;
legacy_key(_, _) -> false.

%% --- runner ------------------------------------------------------------------

run_file(File, Root, Acc) ->
  Rel = string:prefix(File, Root ++ "/"),
  case file_reason(Rel) of
    none ->
      {ok, Bin} = file:read_file(File),
      #{<<"tests">> := Groups} = json:decode(Bin),
      lists:foldl(fun(G, A) -> run_group(Rel, G, A) end, Acc, Groups);
    Reason ->
      Acc#{excluded := maps:update_with(Reason, fun(N) -> N + count_file(File) end, count_file(File), maps:get(excluded, Acc))}
  end.

count_file(File) ->
  {ok, Bin} = file:read_file(File),
  #{<<"tests">> := Groups} = json:decode(Bin),
  lists:sum([length(maps:get(<<"tests">>, G, [])) || G <- Groups]).

run_group(Rel, #{<<"schema">> := Schema, <<"tests">> := Tests} = G, Acc) ->
  Desc = maps:get(<<"description">>, G, <<>>),
  Compat = maps:get(<<"compatibility">>, G, undefined),
  Reason = if
    Compat =/= undefined, Compat =/= <<>> ->
      case compat_includes_2020(Compat) of true -> none; false -> draft_specific end;
    true -> none
  end,
  Reason2 = case Reason of none -> case legacy_schema(Schema) of true -> legacy; false -> none end; R -> R end,
  case Reason2 of
    none ->
      exclude_nothing(Rel, Desc, Schema, Tests, G, Acc);
    Why ->
      Acc#{excluded := maps:update_with(Why, fun(N) -> N + length(Tests) end, length(Tests), maps:get(excluded, Acc))}
  end;
run_group(_, _, Acc) -> Acc.

exclude_nothing(Rel, Desc, Schema, Tests, G, Acc) ->
    begin
      %% format is asserted by default; format-annotation groups opt out
      Tags = maps:get(<<"tags">>, G, []),
      FormatOpt = case lists:member(<<"format-annotation">>, Tags) of
                    true -> [{format_assertion, false}];
                    false -> []
                  end,
      Opts = [{refs, maps:get(<<"externalSchemas">>, G, #{})}] ++ FormatOpt,
      case glazer_schema:compile(Schema, Opts) of
        {error, Msg} ->
          io:format("CERR ~s | ~ts | ~ts~n", [Rel, Desc, to_s(Msg)]),
          Acc#{cerr := maps:get(cerr, Acc) + length(Tests)};
        {ok, {schema, S}} ->
          lists:foldl(fun(T, A) -> run_test(Rel, Desc, S, T, A) end, Acc, Tests)
      end
    end.

%% The suite's `compatibility` field lists the drafts a group applies to:
%% comma-separated clauses, each "N" or "=N" (exact), "<=N" (N and earlier),
%% or "9999" (the unreleased v1 dialect, which does not cover 2020-12). A group applies to 2020-12
%% when a clause covers 2020.
compat_includes_2020(Compat) ->
  lists:any(fun(Clause) -> clause_covers_2020(string:trim(Clause)) end,
            string:split(binary_to_list(Compat), ",", all)).

clause_covers_2020("9999") -> false;
clause_covers_2020("<=" ++ N) -> list_to_integer(N) >= 2020;
clause_covers_2020("=" ++ N) -> list_to_integer(N) =:= 2020;
clause_covers_2020(N) -> list_to_integer(N) =:= 2020.

run_test(Rel, Desc, S, #{<<"data">> := Data, <<"valid">> := Valid} = T, Acc) ->
  TDesc = maps:get(<<"description">>, T, <<>>),
  Got = case glazer_schema:validate(S, Data) of ok -> true; {error, _} -> false end,
  case Got =:= Valid of
    true -> Acc#{pass := maps:get(pass, Acc) + 1};
    false ->
      io:format("FAIL ~s | ~ts | ~ts | expected ~p~n", [Rel, Desc, TDesc, Valid]),
      Acc#{fail := maps:get(fail, Acc) + 1}
  end.

to_s(B) when is_binary(B) -> binary_to_list(B);
to_s(L) -> lists:flatten(io_lib:format("~p", [L])).
