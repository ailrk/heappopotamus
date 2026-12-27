(* An OCaml program whose heap is old: collected, all of it in the major heap's pools, every size class with
   blocks in it. It says how many blocks are live, as its own collector counts them, and waits: heappopotamus has
   to come to the same number.

     toy-ml-old *)

type person = { name : string; age : int; mutable visits : int }

let () =
  let people = List.init 3000 (fun i -> { name = Printf.sprintf "person-%d" i; age = i; visits = 0 }) in
  let arrays = Array.init 120 (fun n -> Array.init 40 (fun i -> Array.make (n + 1) (i + n))) in
  Gc.full_major ();
  Gc.full_major ();
  Printf.eprintf "%d\n%!" (Gc.stat ()).Gc.live_blocks;
  Unix.sleepf 60.0;
  print_int (List.length people + Array.length arrays)
