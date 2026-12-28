// One value of each kind that Rust and its library have, for heappopotamus to say in one line (tests/run.sh knows them all).
use std::cell::{Cell, RefCell};
use std::collections::{BTreeMap, HashMap, HashSet, VecDeque};
use std::path::PathBuf;
use std::rc::Rc;
use std::sync::{Arc, Mutex};
#[derive(Clone, Copy)] pub enum Color { Red, Green = 7, Blue }
pub enum Tiny { A(u8), B(u8), C }
pub enum Neg { X(i32) , Y }
#[repr(i16)] pub enum Signed { Low(u8) = -5, High(u16) = 300 }
pub struct Point { pub x: i32, pub y: i32 }
pub enum Move { Quit, To { x: i32, y: i32 }, Both(Point, Point), One(Point), Say(&'static str), Deep(Option<Option<u32>>) }
pub struct Meters(f64);
pub trait Animal { fn legs(&self) -> u32; }
pub struct Dog { pub name: String, pub weight: u64 }
#[repr(align(64))] pub struct Whale { pub tons: u64 }
impl Animal for Dog { fn legs(&self) -> u32 { 4 } }
impl Animal for Whale { fn legs(&self) -> u32 { 0 } }
pub union Either { pub a: u32, pub b: f32 }
pub struct All {
  pub color: Color, pub colors: [Color; 4], pub tiny: Tiny, pub neg: Neg, pub low: Signed, pub high: Signed,
  pub quit: Move, pub to: Move, pub both: Move, pub one: Move, pub say: Move, pub deep: Move,
  pub yes: bool, pub letter: char, pub byte: u8, pub small: i8, pub big: u128, pub real: f32, pub far: Meters, pub unit: (),
  pub cell: Cell<u32>, pub refc: RefCell<Point>, pub mutex: Mutex<Option<String>>, pub shared: Arc<Mutex<Vec<u32>>>, pub name: Arc<str>, pub rc: Rc<Point>,
  pub path: PathBuf, pub boxed: Box<str>, pub slice: Box<[u16]>, pub stat: &'static str, pub parts: &'static [u16],
  pub long: String, pub japanese: String, pub quote: String, pub empty: String, pub none: Vec<u32>, pub nested: Vec<Vec<u8>>,
  pub map: HashMap<String, u32>, pub nomap: HashMap<String, u32>, pub set: HashSet<u32>, pub tree: BTreeMap<u32, u32>, pub ring: VecDeque<u32>,
  pub some: Option<Box<Point>>, pub nobody: Option<Box<Point>>, pub pair: (u8, String), pub res: Result<u32, String>, pub bad: Result<u32, String>,
  pub bx: Box<u64>, pub raw: *const u64, pub nul: *const u64, pub maybe_num: Option<u32>, pub non: Option<std::num::NonZeroU32>, pub either: Either, pub dynb: Box<dyn Fn(u32) -> u32>, pub texts: Vec<&'static str>,
  pub dog: Box<dyn Animal>, pub whale: Arc<dyn Animal>, pub counted: Rc<dyn Animal>, pub zoo: Vec<Box<dyn Animal>>, pub no_dog: Option<Box<dyn Animal>>, pub a_dog: Option<Box<dyn Animal>>,
}
static mut ALL: Option<Box<All>> = None;
#[allow(static_mut_refs)]
fn main() {
  let mut ring = VecDeque::with_capacity(4); for i in 0..4u32 { ring.push_back(i); } ring.pop_front(); ring.pop_front(); ring.push_back(4);
  let k = 5u32 + std::env::args().count() as u32;
  let all = Box::new(All { color: Color::Green, colors: [Color::Red, Color::Blue, Color::Green, Color::Red], tiny: Tiny::B(9), neg: Neg::X(-3), low: Signed::Low(4), high: Signed::High(999),
    quit: Move::Quit, to: Move::To { x: 1, y: -2 }, both: Move::Both(Point{x:1,y:2}, Point{x:3,y:4}), one: Move::One(Point{x:5,y:6}), say: Move::Say("hello"), deep: Move::Deep(Some(None)),
    yes: true, letter: 'ß', byte: 65, small: -7, big: 1 << 100, real: 1.5, far: Meters(2.25), unit: (),
    cell: Cell::new(3), refc: RefCell::new(Point{x:7,y:8}), mutex: Mutex::new(Some("in a mutex".into())), shared: Arc::new(Mutex::new(vec![1,2])), name: "arc text".into(), rc: Rc::new(Point{x:9,y:10}),
    path: "/tmp/file".into(), boxed: "boxed text".into(), slice: vec![1u16,2,3,4].into(), stat: "static text", parts: &[7,8],
    long: "long ".repeat(100), japanese: "日本語の文字列".repeat(10), quote: "a \"q\"\nb".into(), empty: String::new(), none: vec![], nested: vec![vec![1,2,3,4], vec![], vec![5]],
    map: [("one".to_string(), 1)].into(), nomap: HashMap::new(), set: [42].into(), tree: (0..30).map(|i| (i, i)).collect(), ring,
    some: Some(Box::new(Point{x:11,y:12})), nobody: None, pair: (1, "two".into()), res: Ok(6), bad: Err("went wrong".into()),
    bx: Box::new(77), raw: Box::leak(Box::new(88u64)), nul: std::ptr::null(), maybe_num: Some(13), non: std::num::NonZeroU32::new(14), either: Either { a: 1 }, dynb: Box::new(move |x| x + k), texts: vec!["un", "deux"],
    dog: Box::new(Dog { name: "rex".into(), weight: 30 }), whale: Arc::new(Whale { tons: 90 }), counted: Rc::new(Dog { name: "fido".into(), weight: 12 }),
    zoo: vec![Box::new(Whale { tons: 80 }), Box::new(Dog { name: "ada".into(), weight: 9 })], no_dog: None, a_dog: Some(Box::new(Dog { name: "bo".into(), weight: 3 })) });
  println!("{}", (all.dynb)(1) + all.dog.legs() + all.whale.legs() + all.counted.legs());
  unsafe { ALL = Some(all); loop { std::hint::black_box(&ALL); std::thread::sleep(std::time::Duration::from_secs(1)); } }
}
