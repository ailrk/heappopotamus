// a crate for toys/whose.rs
pub mod inner {
    pub struct Thing(pub u16);
    #[inline(never)]
    pub fn made(number: u16) -> Thing {
        Thing(std::hint::black_box(number))
    }
}
/// writes a function that is in this file, under whatever crate asks for it
#[macro_export]
macro_rules! writes {
    () => {
        #[inline(never)]
        pub fn written() -> u16 {
            std::hint::black_box(9)
        }
    };
}
