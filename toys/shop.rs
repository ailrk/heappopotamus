// A Rust program with a heap whose numbers are known, for heappopotamus: lists, maps, enums, boxes. Kept by statics what says
// how many it has, by main's own variables what doesn't.
use std::collections::{BTreeMap, HashMap, VecDeque};
use std::rc::Rc;
use std::sync::{Arc, Mutex, OnceLock};

#[derive(Debug)]
pub enum Shape { Circle { radius: f64 }, Rect(f64, f64), Named(String), Empty }
pub struct Person { pub name: String, pub age: u32, pub nick: Option<String>, pub friend: Option<Box<Person>>, pub tags: Vec<String> }
pub trait Animal { fn legs(&self) -> u32; }
pub struct Dog { pub name: String, pub weight: u64 }
pub struct Bird { pub wings: [u32; 6] }
impl Animal for Dog { fn legs(&self) -> u32 { 4 } }
impl Animal for Bird { fn legs(&self) -> u32 { 2 } }
pub enum Expr { Num(i64), Add(Box<Expr>, Box<Expr>), Var(String) }
pub struct Account { pub id: u64, pub owner: Arc<str>, pub log: Mutex<Vec<u64>> }

static SHOP: OnceLock<Mutex<HashMap<String, Person>>> = OnceLock::new();

// lists with an owner that can be found: one with room for more, one that was made as another, a queue, one in an enum
pub struct Kept { pub shapes: Vec<Shape>, pub pairs: Vec<Pair>, pub queue: VecDeque<Job>, pub maybe: Vec<Option<Vec<Ware>>>, pub round: VecDeque<Turn> }
pub struct Pair { pub left: u32, pub right: u32 }
pub struct Job { pub at: u64, pub name: String }
pub struct Ware { pub price: u64 }
pub struct Turn { pub number: u64, pub what: Box<Label2> }
pub struct Label2 { pub number: u64 }
// a long one: more than is read at once, each with a text of its own
pub struct Row { pub id: u64, pub words: String, pub spare: [u64; 4] }
static LONG: OnceLock<Vec<Row>> = OnceLock::new();
// a map whose items were taken out again, so that its table has gaps
pub struct Tool { pub weight: u64, pub label: Box<Label> }
pub struct Label { pub number: u64 }
static TOOLS: OnceLock<HashMap<u32, Tool>> = OnceLock::new();
static KEPT: OnceLock<Box<Kept>> = OnceLock::new();

fn expr(d: u32) -> Expr { if d == 0 { Expr::Num(7) } else if d == 1 { Expr::Var(format!("variable-{d}")) } else { Expr::Add(Box::new(expr(d - 1)), Box::new(expr(d - 2))) } }

fn main() {
    let mut map = HashMap::new();
    for i in 0..300u32 {
        let friend = (i % 3 == 0).then(|| Box::new(Person { name: format!("friend-{i}"), age: i, nick: None, friend: None, tags: vec![] }));
        map.insert(format!("key-{i}"), Person { name: format!("person-{i}"), age: 20 + i % 50, nick: (i % 2 == 0).then(|| format!("nick-{i}")), friend, tags: (0..i % 3).map(|k| format!("tag-{k}")).collect() });
    }
    SHOP.set(Mutex::new(map)).ok();
    let mut spare = Vec::with_capacity(1000);
    spare.extend((0..70).map(|i| Shape::Rect(i as f64, 1.0)));
    let numbers: Vec<u64> = (0..500).collect();
    let pairs: Vec<Pair> = numbers.into_iter().map(|n| Pair { left: n as u32, right: 1 }).collect();
    let mut jobs = VecDeque::with_capacity(64);
    for i in 0..40 { jobs.push_back(Job { at: i, name: format!("job-{i}") }); }
    for _ in 0..15 { jobs.pop_front(); }
    // a queue that goes round the end of its room: 40 to 49 at the end, 50 to 79 at the beginning; 10 places are empty
    let turn = |i| Turn { number: i, what: Box::new(Label2 { number: i }) };
    let mut round = VecDeque::with_capacity(50);
    for i in 0..50 { round.push_back(turn(i)); }
    for i in 50..80 { round.pop_front(); round.push_back(turn(i)); }
    for _ in 0..10 { round.pop_front(); }
    let maybe = (0..30).map(|i| (i % 3 == 0).then(|| { let mut v = Vec::with_capacity(9); v.push(Ware { price: i }); v.push(Ware { price: 5 }); v })).collect();
    LONG.set((0..5000).map(|i| Row { id: i, words: format!("row {i}"), spare: [i; 4] }).collect()).ok();
    let mut tools: HashMap<u32, Tool> = (0..200).map(|i| (i, Tool { weight: 7, label: Box::new(Label { number: i as u64 }) })).collect();
    tools.retain(|k, _| k % 4 == 0);
    TOOLS.set(tools).ok();
    KEPT.set(Box::new(Kept { shapes: spare, pairs, queue: jobs, maybe, round })).ok();
    let animals: Vec<Box<dyn Animal>> = (0..150u32).map(|i| if i % 3 == 0 { Box::new(Bird { wings: [i; 6] }) as Box<dyn Animal> } else { Box::new(Dog { name: format!("dog-{i}"), weight: i as u64 }) }).collect();
    let shapes: Vec<Shape> = (0..400).map(|i| match i % 4 { 0 => Shape::Circle { radius: i as f64 }, 1 => Shape::Rect(i as f64, 2.5), 2 => Shape::Named(format!("shape-{i}")), _ => Shape::Empty }).collect();
    let tree: BTreeMap<u64, String> = (0..500).map(|i| (i, format!("leaf-{i}"))).collect();
    let accounts: Vec<Arc<Account>> = (0..80).map(|i| Arc::new(Account { id: i, owner: format!("owner-{i}").into(), log: Mutex::new((0..i).collect()) })).collect();
    let rcs: Vec<Rc<Dog>> = (0..60).map(|i| Rc::new(Dog { name: format!("rc-{i}"), weight: i })).collect();
    let queue: VecDeque<(u32, String)> = (0..90).map(|i| (i, format!("job-{i}"))).collect();
    let program = Box::new(expr(12));
    let call: Vec<Box<dyn Fn(u64) -> u64>> = (0..40u64).map(|i| { let s = format!("closure-{i}"); Box::new(move |x| x + i + s.len() as u64) as Box<dyn Fn(u64) -> u64> }).collect();
    println!("ready {} {}", animals.iter().map(|a| a.legs()).sum::<u32>(), call[3](1));
    loop {
        std::thread::sleep(std::time::Duration::from_secs(1));
        std::hint::black_box((&animals, &shapes, &tree, &accounts, &rcs, &queue, &program, &call));
    }
}
