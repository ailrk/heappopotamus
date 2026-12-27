%% So many processes, each at rest with a little of its own, and some at work: what a look at them costs.
%% `erl -noshell +P 2000000 -s crowd main 100000`
-module(crowd).
-export([main/1, one/1, busy/1]).

main([N]) ->
    [spawn(?MODULE, one, [I]) || I <- lists:seq(1, list_to_integer(atom_to_list(N)))],
    [spawn(?MODULE, busy, [[]]) || _ <- lists:seq(1, 4)],
    receive never -> ok end.

one(I) -> State = {member, I, #{id => I, seen => [I, I + 1]}}, receive stop -> State end.

busy(L) when length(L) > 1000 -> busy([]);
busy(L) -> timer:sleep(0), busy([{visit, length(L), <<"x">>} | L]).
