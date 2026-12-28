// Pairs of types that are the same in memory, asked for by the same generic code: of the functions that do it an optimizing
// compiler keeps one for both. No typed pointer leads to any of it, so only who called them says which it is (tests/run.sh).
// (Each two that are written out differ in a number: else the compiler makes one of these, too, and nobody can tell.)
use std::hint::black_box;
use std::mem::forget;
macro_rules! kinds { ($($name:ident)*) => { $(pub struct $name(pub i64, pub i64);)* } }
kinds! { BoxA BoxB GrowA GrowB RoomA RoomB RcA RcB ArcA ArcB MsgA MsgB SyncA SyncB DequeA DequeB }
macro_rules! fill { ($f:ident, $t:ident, $n:expr) => {
    #[inline(never)] fn $f() { let mut v: Vec<$t> = Vec::new(); for i in 0..$n { v.push($t(i, black_box(i))); } forget(v); } } }
fill!(grow_a, GrowA, 5); fill!(grow_b, GrowB, 6);
macro_rules! room { ($f:ident, $t:ident, $n:expr) => {
    #[inline(never)] fn $f() { let mut v: Vec<$t> = Vec::with_capacity(black_box($n)); v.push($t(1, 2)); forget(v); } } }
room!(room_a, RoomA, 7); room!(room_b, RoomB, 8);
macro_rules! deque { ($f:ident, $t:ident, $n:expr) => {
    #[inline(never)] fn $f() { let mut v = std::collections::VecDeque::new(); for i in 0..$n { v.push_back($t(i, i)); } forget(v); } } }
deque!(deque_a, DequeA, 9); deque!(deque_b, DequeB, 10);
macro_rules! channel { ($f:ident, $t:ident, $n:expr) => {
    #[inline(never)] fn $f() { let (s, r) = std::sync::mpsc::channel(); for i in 0..$n { s.send($t(i, i)).unwrap(); } forget(black_box((s, r))); } } }
channel!(channel_a, MsgA, 3); channel!(channel_b, MsgB, 4);
macro_rules! sync { ($f:ident, $t:ident, $n:expr) => {
    #[inline(never)] fn $f() { let (s, r) = std::sync::mpsc::sync_channel(5); for i in 0..$n { s.send($t(i, i)).unwrap(); } forget(black_box((s, r))); } } }
sync!(sync_a, SyncA, 2); sync!(sync_b, SyncB, 3);
fn main() {
    let n = black_box(1i64);
    forget(black_box(Box::new(BoxA(n, 2)))); forget(black_box(Box::new(BoxB(n, 2))));
    forget(black_box(std::rc::Rc::new(RcA(n, 2)))); forget(black_box(std::rc::Rc::new(RcB(n, 2))));
    forget(black_box(std::sync::Arc::new(ArcA(n, 2)))); forget(black_box(std::sync::Arc::new(ArcB(n, 2))));
    grow_a(); grow_b(); room_a(); room_b(); deque_a(); deque_b(); channel_a(); channel_b(); sync_a(); sync_b();
    println!("there");
    loop { std::thread::sleep(std::time::Duration::from_secs(1)); }
}
