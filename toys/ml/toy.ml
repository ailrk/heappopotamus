(* An OCaml program with a heap worth looking at, for heappopotamus's OCaml
   support: records, a list, a tree, a hash table of strings, floats, closures,
   a bigarray (a custom block); it keeps changing (a counter, the table grown).

     toy-ml [N] [exit] *)

type person = { name : string; age : int; mutable visits : int }

type tree = Leaf | Node of tree * int * tree

let rec insert x = function
  | Leaf -> Node (Leaf, x, Leaf)
  | Node (l, v, r) as t ->
    if x < v then Node (insert x l, v, r) else if x > v then Node (l, v, insert x r) else t

let () =
  let n = if Array.length Sys.argv > 1 then int_of_string Sys.argv.(1) else 2000 in
  let ends = Array.length Sys.argv > 2 && Sys.argv.(2) = "exit" in
  let people = List.init n (fun i -> { name = Printf.sprintf "person-%d" i; age = i mod 90; visits = 0 }) in
  let tree = List.fold_left (fun t i -> insert ((i * 7919) mod 100003) t) Leaf (List.init n Fun.id) in
  let table = Hashtbl.create 1024 in
  List.iter (fun p -> Hashtbl.replace table p.name p) people;
  let floats = Array.init n float_of_int in
  let adders = List.init 64 (fun i -> fun x -> x + i) in
  let big = Bigarray.Array1.create Bigarray.char Bigarray.c_layout (1 lsl 16) in
  Bigarray.Array1.fill big 'B';
  let round = ref 0 in
  while not ends || !round < 5 do
    Unix.sleepf 0.2;
    incr round;
    List.iteri (fun i p -> if i < 8 then p.visits <- p.visits + 1) people;
    Hashtbl.replace table (Printf.sprintf "late-%d" !round) { name = "late"; age = !round; visits = 0 };
    if !round mod 10 = 0 then
      Printf.printf "%d %d %f %d %c\n%!" (Hashtbl.length table)
        (match tree with Leaf -> 0 | Node (_, v, _) -> v) floats.(1) (List.length adders) big.{0}
  done;
  print_endline "done"
