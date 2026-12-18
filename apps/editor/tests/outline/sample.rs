use std::fmt;

pub struct Point { x: i32 }

enum Shape { Circle }

trait Draw {
    fn draw(&self);
}

impl fmt::Display for Point {
    fn fmt(&self, f: &mut fmt::Formatter) -> fmt::Result { Ok(()) }
}

mod tests {
    fn helper() {}
}

macro_rules! square { ($x:expr) => { $x * $x }; }

type Id = u64;
