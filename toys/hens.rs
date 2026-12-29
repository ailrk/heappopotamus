// a Rust program that calls C++ (hens.cpp): each has made some of its memory
struct Egg { id: u32, size: f64 }
extern "C" { fn hatch(n: i32); }
fn main() {
    unsafe { hatch(40) };
    let eggs: Vec<Egg> = (0..30).map(|i| Egg { id: i, size: i as f64 }).collect();
    let one = Box::new(Egg { id: 7, size: 1.0 });
    loop { std::hint::black_box((&eggs, &one, one.id, one.size)); std::thread::sleep(std::time::Duration::from_secs(1)); }
}
