%% A small shop on the BEAM, for the map by type: so many of each thing, all known.
%% `erlc shop.erl && erl -noshell -s shop main`; `-s shop main leak` lets one of its processes keep more and more;
%% `-s shop main heavy` too, and it has 100,000 already, and `bell` takes messages as fast as they come.
%%
%%   stock           holds 500 items ({item, Id, Name, Price}) in a list
%%   till            has 300 messages waiting ({sale, Id, Amount}) that it never reads
%%   clerk x 40      each holds 25 customers (#{id, name}), all started alike
%%   cutter          holds 100 bytes each of 100 binaries of 64 KB: 6.4 MB kept for 10 KB (up to 64 bytes are copied)
%%   archive         holds 10 binaries of 100 KB whole
%%   table orders    2000 rows {Id, {order, Id, Total, new}}
-module(shop).
-export([main/0, main/1, stock/0, till/0, clerk/1, cutter/0, archive/0, desk/1, bell/1, tell/0]).

main() -> main([none]).
main([Mode]) ->
    ets:new(orders, [named_table, public]),
    [ets:insert(orders, {I, {order, I, I * 1.5, new}}) || I <- lists:seq(1, 2000)],
    register(stock, spawn(?MODULE, stock, [])),
    register(till, spawn(?MODULE, till, [])),
    [spawn(?MODULE, clerk, [N]) || N <- lists:seq(1, 40)],
    register(cutter, spawn(?MODULE, cutter, [])),
    register(archive, spawn(?MODULE, archive, [])),
    register(desk, spawn(?MODULE, desk, [Mode])),
    [till ! {sale, I, I * 10} || I <- lists:seq(1, 300)],
    timer:sleep(300),
    tell(),
    keeper(ok).

%% what the runtime says itself, a line each, to the file $SHOP_SAYS or its output: a process's name, its messages, its
%% memory, its heaps' room, its heap; a table's rows and bytes; bytes by what they are for; how many atoms
tell() ->
    Out = case os:getenv("SHOP_SAYS") of
              false -> standard_io;
              File -> {ok, F} = file:open(File, [write]), F
          end,
    [begin
         [{message_queue_len, Q}, {memory, M}, {total_heap_size, H}, {garbage_collection_info, G}] =
             process_info(whereis(N), [message_queue_len, memory, total_heap_size, garbage_collection_info]),
         io:format(Out, "process ~s ~p ~p ~p ~p~n", [N, Q, M, H * 8, proplists:get_value(heap_size, G)])
     end || N <- [stock, till, cutter, archive]],
    io:format(Out, "table orders ~p ~p~n", [ets:info(orders, size), ets:info(orders, memory) * 8]),
    [io:format(Out, "memory ~s ~p~n", [K, erlang:memory(K)]) || K <- [atom, code, ets, binary]],
    io:format(Out, "atoms ~p~nready~n", [erlang:system_info(atom_count)]).

stock() ->
    keeper([{item, I, <<"item-", (integer_to_binary(I))/binary>>, I * 100} || I <- lists:seq(1, 500)]).

till() -> receive never -> ok end.

clerk(N) ->
    keeper([#{id => N * 100 + I, name => <<"customer">>} || I <- lists:seq(1, 25)]).

cutter() ->
    keeper([binary:part(binary:copy(<<I>>, 65536), 0, 100) || I <- lists:seq(1, 100)]).

archive() ->
    keeper([binary:copy(<<I>>, 100000) || I <- lists:seq(1, 10)]).

%% one that is at work: it makes a visit a millisecond, and keeps them only if it is to leak
desk(heavy) ->
    register(bell, spawn(?MODULE, bell, [0])),
    spawn(fun Ring() -> bell ! {ring, self()}, receive heard -> Ring() end end),
    desk(leak, 100001, [{visit, I, <<"somebody">>, [I, I + 1]} || I <- lists:seq(1, 100000)]);
desk(Mode) -> desk(Mode, 1, []).

bell(N) -> receive {ring, From} -> From ! heard, bell(N + 1) end.

desk(Mode, N, Kept) ->
    timer:sleep(1),
    Visit = {visit, N, <<"somebody">>, [N, N + 1]},
    desk(Mode, N + 1, case Mode of leak -> [Visit | Kept]; _ -> [Visit] end).

%% garbage from making it is collected first, so that what is there is what is held
keeper(State) ->
    erlang:garbage_collect(),
    receive stop -> State end.
