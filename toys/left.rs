// Lists in Rust that aren't what they were made as: shorter, partly used up, moved to another. The program says itself, a line
// each, what is left: TYPE, then the numbers; or `?` where its variables don't agree, and nothing but how much room there is
// may be said (tests/rust_left.py). Each has a type of its own, so that the lines can't be mixed up.
use std::hint::black_box;
macro_rules! kinds { ($($name:ident)*) => { $(pub struct $name(pub i64);)* } }
kinds! { Taken Whole Stays Shared Full Short Drained Emptied Eaten Last Boxed Unboxed Grown Moved Used Handed Queue Sent After }
// (its channel is the same in memory as Sent's: then a compiler makes both with one function, and names one of them)
pub struct Cut(pub i64);
// (behind a trait, counted: the last of these is asked for by a Weak alone, what was in it is dropped)
pub trait Pet { fn legs(&self) -> i64; }
pub struct Cat { pub number: i64 }
impl Pet for Cat { fn legs(&self) -> i64 { self.number } }
pub struct Gone { pub word: String }
pub struct Words { pub word: String }
pub struct Holder { pub taken: Vec<Taken>, pub stays: Vec<Stays> }
pub struct Around { pub whole: Vec<Whole> }
pub struct Kept { pub grown: Vec<Grown>, pub handed: std::vec::IntoIter<Handed> }
macro_rules! say { ($name:expr, $list:expr) => { println!("{}\t{}", $name, $list.iter().map(|x| x.0.to_string()).collect::<Vec<_>>().join(" ")) } }

#[inline(never)]
fn forgotten() {
    let after: Vec<After> = (0..6).map(|k| After(201 + k)).collect();
    println!("After\t? {}", after.iter().map(|x| x.0.to_string()).collect::<Vec<_>>().join(" "));
    std::mem::forget(after);
}
#[inline(never)]
fn cut_off(cut: &std::sync::mpsc::Receiver<Vec<Cut>>) {
    let mut list = cut.recv().unwrap();
    list.truncate(1);
    println!("Cut\t? {}", list.iter().map(|x| x.0.to_string()).collect::<Vec<_>>().join(" "));
    std::mem::forget(list);
}

static OUT: std::sync::atomic::AtomicBool = std::sync::atomic::AtomicBool::new(false);
// (a thread of its own: main has a channel in it, whose place is a multiple of 128, and of such a function no variable is found)
fn out_of_a_box() {
    // moved out of a box, which stands there yet with the old bytes: one of its fields, and all of it
    let mut holder = Box::new(Holder { taken: vec![Taken(231), Taken(232), Taken(233)], stays: vec![Stays(241), Stays(242)] });
    holder.stays.pop();
    say!("Stays", holder.stays);
    let mut taken = holder.taken;
    taken.pop();
    println!("Taken\t? {}", taken.iter().map(|x| x.0.to_string()).collect::<Vec<_>>().join(" "));
    let around = Box::new(Around { whole: vec![Whole(251), Whole(252), Whole(253)] });
    let mut alone = *around;
    alone.whole.truncate(1);
    println!("Whole\t? {}", alone.whole.iter().map(|x| x.0.to_string()).collect::<Vec<_>>().join(" "));
    OUT.store(true, std::sync::atomic::Ordering::Release);
    loop {
        black_box((&taken, &alone, &holder.stays));
        std::thread::sleep(std::time::Duration::from_secs(1));
    }
}

fn main() {
    let full = vec![Full(1), Full(2), Full(3)];
    say!("Full", full);
    let mut short = vec![Short(11), Short(12), Short(13), Short(14)];
    short.truncate(1);
    say!("Short", short);
    let mut drained = vec![Drained(21), Drained(22), Drained(23), Drained(24)];
    drained.drain(1..3);
    say!("Drained", drained);
    let mut emptied = vec![Emptied(31), Emptied(32)];
    emptied.clear();
    println!("Emptied\t?");
    // an iterator that has given two away already, and one that gave from both ends
    let mut eaten = vec![Eaten(41), Eaten(42), Eaten(43), Eaten(44)].into_iter();
    eaten.next();
    eaten.next();
    say!("Eaten", eaten.as_slice());
    let mut last = vec![Last(51), Last(52), Last(53), Last(54)].into_iter();
    last.next();
    last.next_back();
    say!("Last", last.as_slice());
    let mut words = vec![Words { word: "eaten one".into() }, Words { word: "eaten two".into() }, Words { word: "left three".into() }].into_iter();
    words.next();
    words.next();
    println!("Words\t{}", words.as_slice()[0].word);
    // so many it always has; and the same made into a list
    let boxed = Box::new([Boxed(61), Boxed(62), Boxed(63)]);
    say!("Boxed", boxed);
    let mut unboxed = Vec::from([Unboxed(71), Unboxed(72), Unboxed(73)]);
    unboxed.pop();
    say!("Unboxed", unboxed);
    std::thread::spawn(out_of_a_box);
    while !OUT.load(std::sync::atomic::Ordering::Acquire) { std::thread::yield_now(); }
    // moved into another object, and there it grew: the variable it was made in has its old bytes yet
    let mut grown = Vec::with_capacity(8);
    grown.push(Grown(81));
    let handed = vec![Handed(91), Handed(92), Handed(93)];
    let mut kept = vec![Kept { grown, handed: handed.into_iter() }];
    kept[0].grown.push(Grown(82));
    kept[0].handed.next();
    say!("Grown", kept[0].grown);
    say!("Handed", kept[0].handed.as_slice());
    // and into one that is counted, which nothing can be moved out of
    let shared = vec![Shared(261), Shared(262)];
    let counted = std::rc::Rc::new(std::cell::RefCell::new(shared));
    counted.borrow_mut().pop();
    say!("Shared", counted.borrow());
    // from one variable to another: either may be the one that has it
    let moved = vec![Moved(101), Moved(102), Moved(103)];
    let mut to = moved;
    to.pop();
    println!("Moved\t? {}", to.iter().map(|x| x.0.to_string()).collect::<Vec<_>>().join(" "));
    let used = vec![Used(111), Used(112), Used(113)];
    let mut using = used.into_iter();
    using.next();
    println!("Used\t? {}", using.as_slice().iter().map(|x| x.0.to_string()).collect::<Vec<_>>().join(" "));
    let mut queue: std::collections::VecDeque<Queue> = vec![Queue(121), Queue(122), Queue(123), Queue(124)].into();
    queue.pop_front();
    say!("Queue", queue);
    // through a channel: one is received, and its memory another's now; the other waits there yet. And one received, then shortened:
    // the channel has the old bytes of both. (Nobody else has a word on them: they are forgotten)
    let (sender, receiver) = std::sync::mpsc::channel();
    for i in 0..2 { sender.send((0..6).map(|k| Sent(141 + i * 20 + k)).collect::<Vec<_>>()).unwrap(); }
    drop(black_box(receiver.recv().unwrap()));
    forgotten();
    println!("Sent\t{}", (161..167).map(|k| k.to_string()).collect::<Vec<_>>().join(" "));
    let (cuts, cut) = std::sync::mpsc::channel();
    cuts.send(vec![Cut(221), Cut(222), Cut(223)]).unwrap();
    cut_off(&cut);
    let letters: Vec<char> = "h\u{e9}y \u{732b}".chars().collect();
    println!("char[]\t{}", letters.iter().map(|c| format!("{c:?}")).collect::<Vec<_>>().join(", "));
    let pets: Vec<std::rc::Rc<dyn Pet>> = (0..3).map(|i| std::rc::Rc::new(Cat { number: 131 + i }) as std::rc::Rc<dyn Pet>).collect();
    println!("Rc<dyn left::Pet, alloc::alloc::Global>.value\t{}", pets.iter().map(|p| format!("Cat {{{}}}", p.legs())).collect::<Vec<_>>().join(", "));
    let had = std::rc::Rc::new(Gone { word: "dropped".to_string() + " word" });
    let gone = std::rc::Rc::downgrade(&had);
    drop(had);
    println!("RcInner<left::Gone>.value\tdropped");
    println!("there");
    loop {
        black_box(&counted);
        black_box((&full, &short, &drained, &emptied, &eaten, &last, &words, &boxed, &unboxed, &kept, &to, &using, &queue, &letters, &pets, &gone, &sender, &receiver, &cuts, &cut));
        std::thread::sleep(std::time::Duration::from_secs(1));
    }
}
