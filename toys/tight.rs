// how tight things lie, told by the program itself: each object's type, address and size go to the file it is given, and
// tests/tight.py compares. In boxes, with others between them; an Rc's two counters lie before it
use std::fmt::Write;
use std::rc::Rc;
pub struct Coin { pub worth: u64, pub next: Option<Box<Coin>> }
pub struct Purse { pub owner: [u8; 40], pub worth: u64, pub coin: Box<Token> }
pub struct Token { pub number: u64, pub two: u64, pub three: u64 }
pub struct Shared { pub number: u64, pub more: [u64; 3] }
fn main() {
    let mut said = String::with_capacity(1 << 20);
    let mut coins: Option<Box<Coin>> = None;
    let mut purses: Vec<Box<Purse>> = Vec::with_capacity(200);
    let mut shared: Vec<Rc<Shared>> = Vec::with_capacity(200);
    for i in 0..300u64 {
        let c = Box::new(Coin { worth: i, next: coins.take() });
        writeln!(said, "Coin {:p} {}", &*c, std::mem::size_of::<Coin>()).unwrap();
        coins = Some(c);
        if i % 3 == 0 {
            let t = Box::new(Token { number: i, two: 2, three: 3 });
            writeln!(said, "Token {:p} {}", &*t, std::mem::size_of::<Token>()).unwrap();
            let p = Box::new(Purse { owner: [65; 40], worth: i, coin: t });
            writeln!(said, "Purse {:p} {}", &*p, std::mem::size_of::<Purse>()).unwrap();
            purses.push(p);
        }
        if i % 5 == 0 {
            let s = Rc::new(Shared { number: i, more: [i; 3] });
            writeln!(said, "Shared {:#x} {}", Rc::as_ptr(&s) as usize - 16, std::mem::size_of::<Shared>() + 16).unwrap();
            shared.push(s);
        }
    }
    if let Some(path) = std::env::args().nth(1) {
        std::fs::write(path, &said).unwrap();
    }
    std::thread::sleep(std::time::Duration::from_secs(600));
    println!("{} {} {}", coins.map_or(0, |c| c.worth), purses.len() as u64 + purses[0].worth + purses[0].coin.number, shared[0].number + shared[0].more[0]);
}
