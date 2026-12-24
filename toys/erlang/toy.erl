%% An Erlang program with heaps worth looking at: processes, each with its own heap, holding tuples,
%% lists, strings, binaries, maps, floats and big numbers, one registered by name.
%% `erlc toy.erl && erl -noshell -s toy main`.
-module(toy).
-export([main/0, keeper/1]).

main() ->
    People = [{person, list_to_binary("person-" ++ integer_to_list(I)), 20 + I rem 50,
               #{id => I, tags => [alpha, beta]}} || I <- lists:seq(1, 300)],
    register(people_keeper, spawn(?MODULE, keeper, [People])),
    Tree = lists:foldl(fun(K, T) -> gb_trees:enter(K, {value, K * 1.5}, T) end, gb_trees:empty(),
                       [(I * 7919) rem 1000 || I <- lists:seq(1, 200)]),
    spawn(?MODULE, keeper, [Tree]),
    Words = [lists:flatten(io_lib:format("word-~p", [I])) || I <- lists:seq(1, 100)],
    spawn(?MODULE, keeper, [{Words, 1 bsl 100, <<0:8000>>}]),
    keeper(main).

keeper(State) ->
    receive
        stop -> State
    after 1000 -> keeper(State)
    end.
