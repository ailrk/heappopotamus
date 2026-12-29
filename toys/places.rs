//! places.rs: as toys/places.c, in Rust: 300 particles in one Vec (tests/places.py). `moves`: all move all the time; `again`: twice a second the
//! Vec is dropped, and one as big gets its memory at once; `gap`: twice a second one goes by swap_remove
use std::{env, hint::black_box, thread::sleep, time::Duration};

pub struct Particle {
    pub x: f64,
    pub y: f64,
    pub dx: f64,
    pub dy: f64,
    pub number: u64,
}

pub struct World {
    pub all: Vec<Particle>,
}

fn make(first: u64) -> Vec<Particle> {
    (0..300)
        .map(|i| Particle { x: i as f64, y: i as f64 * 2.5, dx: (1 + i % 7) as f64, dy: (1 + i % 5) as f64, number: first + i })
        .collect()
}

fn main() {
    let mode = env::args().nth(1).unwrap_or_default();
    let mut world = Box::new(World { all: make(100000) });
    for turn in 1u64.. {
        sleep(Duration::from_millis(20));
        if mode == "moves" {
            for one in world.all.iter_mut() {
                one.x += one.dx * 0.01;
                one.y += one.dy * 0.01;
            }
        } else if turn % 25 == 0 && mode == "again" {
            world.all = Vec::new();
            world.all = make(100000 + turn);
        } else if turn % 25 == 0 && world.all.len() > 100 {
            world.all.swap_remove((turn / 25 % 50) as usize);
        }
        black_box(&mut world);
    }
}
