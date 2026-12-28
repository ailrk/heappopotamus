// Whose each type is, and where it is written: the program's own crates, by a path of the workspace (this one) or of the disk
// (near), a crate that cargo fetched (far), and Rust's own (tests/run.sh builds
// near and far from toys/whose_crate.rs). Of plain and macros, crates of types alone, the debug info may not say where they lie
use std::hint::black_box;
pub struct Shop(pub u32);
mod stock {
    pub struct Item(pub u64);
}
pub trait Buy {
    fn buy(&self) -> u32;
}
impl Buy for Shop {
    fn buy(&self) -> u32 {
        self.0
    }
}
fn main() {
    let own = (Box::new(Shop(1)), Box::new(stock::Item(2)));
    let others = (Box::new(near::inner::made(3)), Box::new(far::inner::made(4)));
    let types = (Box::new(plain::Plain(black_box(1), macros::written())), Box::new(macros::Plain(black_box(2), 3)));
    let library = (Box::new(String::from("five")), Box::new((6u8, Shop(7))), Box::new(Box::new(Shop(8)) as Box<dyn Buy>));
    loop {
        black_box((&own, &others, &types, &library, library.2.buy()));
        std::thread::sleep(std::time::Duration::from_secs(1));
    }
}
