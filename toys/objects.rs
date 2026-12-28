// objects FILE: what a box of a type opens on, in Rust. It writes down each object itself: its type, where it is, its value
use std::fmt::Write;
use std::rc::Rc;
trait Animal {
    fn id(&self) -> i64;
}
struct Dog {
    id: i64,
    name: String,
    weight: f64,
}
struct Plain {
    a: i64,
    b: i32,
}
impl Animal for Dog {
    fn id(&self) -> i64 {
        self.id
    }
}
fn main() {
    let zoo: Vec<Box<dyn Animal>> =
        (0..5).map(|i| Box::new(Dog { id: 100 + i, name: format!("dog-{}", i), weight: i as f64 + 0.5 }) as Box<dyn Animal>).collect();
    let plain: Vec<Rc<Plain>> = (0..4).map(|i| Rc::new(Plain { a: 1000 + i, b: -(i as i32) - 1 })).collect();
    let maybe: Vec<Box<Option<String>>> =
        (0..4).map(|i| Box::new(if i % 2 == 0 { None } else { Some(format!("some-{}", i)) })).collect();
    let lists: Vec<Box<Vec<i32>>> = (0..3).map(|i| Box::new(vec![i, i + 1])).collect();
    let mut truth = String::new();
    for d in &zoo {
        let dog = unsafe { &*(&**d as *const dyn Animal as *const Dog) };
        writeln!(truth, "Dog\t{:p}\t{}\t{:?}\t{}", dog, d.id(), dog.name, dog.weight).unwrap();
    }
    for p in &plain {
        /* (before what an Rc holds are its two counts) */
        let at = &**p as *const Plain as usize - 16;
        writeln!(truth, "RcInner<objects::Plain>\t0x{:x}\t{}\t{}\t{}", at, Rc::strong_count(p), p.a, p.b).unwrap();
    }
    for m in &maybe {
        match &**m {
            None => writeln!(truth, "Option<alloc::string::String>\t{:p}\tNone", &**m).unwrap(),
            Some(s) => writeln!(truth, "Option<alloc::string::String>\t{:p}\t{:?}", &**m, s).unwrap(),
        }
    }
    for l in &lists {
        writeln!(truth, "Vec<i32, alloc::alloc::Global>\t{:p}\t{:?}", &**l, l).unwrap();
    }
    std::fs::write(std::env::args().nth(1).unwrap(), truth).unwrap();
    loop {
        std::hint::black_box((&zoo, &plain, &maybe, &lists));
        std::thread::sleep(std::time::Duration::from_secs(1));
    }
}
