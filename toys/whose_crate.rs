// a crate for toys/whose.rs
pub mod inner {
    pub struct Thing(pub u16);
    #[inline(never)]
    pub fn made(number: u16) -> Thing {
        Thing(std::hint::black_box(number))
    }
}
