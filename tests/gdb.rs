// To be stepped on from a halt, in Rust (tests/gdb.py): the library's part of an allocation is inlined, or stands between, and has no source here
use std::hint::black_box;
use std::rc::Rc;

struct Note {
    number: u64,
    more: [u64; 6],
}

#[inline(never)]
fn boxed(number: u64) -> Box<Note> {
    let mut note = Box::new(Note { number, more: [number; 6] });
    note.more[0] = black_box(number) + 1;
    note
}

#[inline(never)]
fn counted(number: u64) -> Rc<Note> {
    let note = Rc::new(Note { number, more: [number; 6] });
    black_box(note.number);
    note
}

#[inline(never)]
fn pushed(number: u64) -> Vec<u64> {
    let mut list = Vec::new();
    list.push(number);
    black_box(&list);
    list
}

fn main() {
    let mut all = Vec::with_capacity(100000);
    for number in 0..100000 {
        all.push((boxed(number), counted(number), pushed(number)));
        std::thread::sleep(std::time::Duration::from_millis(10));
    }
    black_box(&all);
}
