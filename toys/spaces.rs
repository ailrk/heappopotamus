// Types of one name and one size in several modules and functions, which are not the same (tests/spaces.py)
mod a {
    pub struct Item {
        pub x: i32,
        pub y: f32,
    }
    pub enum State {
        On(i64),
        Off,
    }
}
mod b {
    #[repr(C)]
    pub struct Item {
        pub y: f32,
        pub x: i32,
    }
    pub enum State {
        Name(&'static u8),
        Gone(u32),
    }
}
fn local1() -> Box<dyn std::any::Any> {
    struct T {
        a: u64,
    }
    let t = T { a: 5 };
    std::hint::black_box(t.a);
    Box::new(t)
}
fn local2() -> Box<dyn std::any::Any> {
    struct T {
        a: f64,
    }
    let t = T { a: 2.5 };
    std::hint::black_box(t.a);
    Box::new(t)
}
fn main() {
    let (p, q) = (Box::new(a::Item { x: 11, y: 1.5 }), Box::new(b::Item { y: 2.5, x: 22 }));
    let (s, t) = (Box::new(a::State::On(5)), Box::new(b::State::Gone(7)));
    let (u, v) = (Box::new(a::State::Off), Box::new(b::State::Name(&9)));
    let all = (local1(), local2());
    loop {
        std::hint::black_box((&p, &q, &s, &t, &u, &v, &all, p.x, p.y, q.x, q.y));
        std::thread::sleep(std::time::Duration::from_secs(1));
    }
}
