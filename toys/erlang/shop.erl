%% A small shop on the BEAM, for the map by type: so many of each thing, all known.
%% `erlc shop.erl && erl -noshell -s shop main`; `-s shop main leak` lets one of its processes keep more and more;
%% `-s shop main heavy` too, and it has 100,000 already, and `bell` takes messages as fast as they come.
%%
%%   stock           holds 500 items ({item, Id, Name, Price}) in a list
%%   till            has 300 messages waiting ({sale, Id, Amount}) that it never reads
%%   clerk x 40      each holds 25 customers (#{id, name}), all started alike
%%   cutter          holds 100 bytes each of 100 binaries of 64 KB: 6.4 MB kept for 10 KB (up to 64 bytes are copied)
%%   archive         holds 10 binaries of 100 KB whole, and two {twin, 0, 0} that nothing tells from each other
%%   rules           holds 60 funs of one argument that keep one number, 5 of two that keep two things, 3 binaries of 1000 bytes, and 100 bytes of one of 70,000
%%   table orders    2000 rows {Id, {order, Id, Total, new}}
%%   tables          one of each kind (tables/0), with rows {Id, {row, Id}}: more than fit in what a table begins with
-module(shop).
-export([main/0, main/1, stock/0, till/0, clerk/1, cutter/0, archive/0, desk/1, bell/1, rules/0, tell/0]).

main() -> main([none]).
main([Mode]) ->
    ets:new(orders, [named_table, public]),
    [ets:insert(orders, {I, {order, I, I * 1.5, new}}) || I <- lists:seq(1, 2000)],
    [begin ets:new(T, [named_table, public | How]), [ets:insert(T, {I, {row, I, 0}}) || I <- lists:seq(1, N)] end || {T, How, N} <- tables()],
    register(stock, spawn(?MODULE, stock, [])),
    register(till, spawn(?MODULE, till, [])),
    [spawn(?MODULE, clerk, [N]) || N <- lists:seq(1, 40)],
    register(cutter, spawn(?MODULE, cutter, [])),
    register(archive, spawn(?MODULE, archive, [])),
    register(rules, spawn(?MODULE, rules, [])),
    register(desk, spawn(?MODULE, desk, [Mode])),
    [till ! {sale, I, I * 10} || I <- lists:seq(1, 300)],
    contend(),
    timer:sleep(300),
    tell(),
    keeper(ok).

%% `forest` is made by many writers at once, so that it splits into many trees
tables() ->
    [{t_few, [], 200}, {t_some, [], 2200}, {t_many, [], 12000}, {t_bag, [bag], 6000}, {t_wide, [{write_concurrency, true}], 9000},
     {t_auto, [{write_concurrency, auto}], 9000}, {t_ordered, [ordered_set], 7000}, {t_one, [ordered_set, {write_concurrency, true}], 1},
     {t_none, [ordered_set, {write_concurrency, true}], 0}, {t_forest, [ordered_set, {write_concurrency, true}], 4000},
     {t_squeezed, [compressed], 3000}].

contend() ->
    Me = self(),
    Ws = [spawn(fun() -> [ets:insert(t_forest, {W * 100000 + I, {row, I, 0}}) || I <- lists:seq(1, 4000)], Me ! done end) || W <- lists:seq(1, 8)],
    [receive done -> ok end || _ <- Ws].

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
     end || N <- [stock, till, cutter, archive, rules]],
    io:format(Out, "table orders ~p ~p~n", [ets:info(orders, size), ets:info(orders, memory) * 8]),
    [io:format(Out, "table ~s ~p ~p~n", [T, ets:info(T, size), ets:info(T, memory) * 8]) || {T, _, _} <- tables()],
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
    keeper({[binary:copy(<<I>>, 100000) || I <- lists:seq(1, 10)], [{twin, I div 10, 0} || I <- lists:seq(1, 2)]}).

rules() ->
    keeper({[fun(X) -> X + I end || I <- lists:seq(1, 60)], [fun(X, Y) -> {X, Y, I, J} end || I <- lists:seq(1, 5), J <- [I * 1000]],
            [binary:copy(<<I>>, 1000) || I <- lists:seq(1, 3)], binary:part(binary:copy(<<"9">>, 70000), 5, 100)}).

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
