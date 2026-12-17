#![allow(dead_code)]
// <- @punctuation.special
// ^^^^^ @attribute
//! Crate docs.
// <- @comment
use std::collections::HashMap;
// <- @keyword
//  ^^^ @module
//       ^^^^^^^^^^^ @module
//                    ^^^^^^^ @type
//     ^^ @punctuation.delimiter
use crate::shapes::{self, Shape as Sh};
//  ^^^^^ @keyword
//         ^^^^^^ @module
//                  ^^^^ @keyword
//                        ^^^^^ @type
//                              ^^ @keyword
mod inner;
// <- @keyword
//  ^^^^^ @module
/// A documented constant.
// <- @comment
const MAX_ITEMS: usize = 16;
// <- @keyword
//    ^^^^^^^^^ @constant
//               ^^^^^ @type.builtin
//                       ^^ @number
static mut COUNTER: u32 = 0;
// <- @keyword
//     ^^^ @keyword
//         ^^^^^^^ @constant
#[derive(Debug, Clone)]
// <- @punctuation.special
//^^^^^^ @attribute
//       ^^^^^ @type
//              ^^^^^ @type
pub struct Point<'a, T: Copy> {
// <- @keyword
//  ^^^^^^ @keyword
//         ^^^^^ @type
//              ^ @punctuation.bracket
//               ^^ @label
//                   ^ @type
	pub x: f64,
//   ^ @property
//      ^^^ @type.builtin
//    ^ @punctuation.delimiter
	name: &'a str,
//     ^ @operator
//         ^^^ @type.builtin
}
enum Shape {
// <- @keyword
	Circle(f64),
 ^^^^^^ @constructor
	Rect { w: f64, h: f64 },
 ^^^^ @constructor
}
impl<T: Copy> Point<'_, T> {
// <- @keyword
	pub fn new(x: f64, y: f64) -> Self {
//   ^^ @keyword
//      ^^^ @function.method
//          ^ @variable.parameter
//                          ^^ @operator
//                             ^^^^ @type
		Point { x, y }
//^^^^^ @type
	}
	fn area(&self, other: &mut Vec<u8>) -> f64 {
//  ^^^^ @function.method
//        ^^^^ @variable.builtin
//                      ^^^ @keyword
//                          ^^^ @type
//                              ^^ @type.builtin
		let mut total = 0.0_f64;
//^^^ @keyword
//    ^^^ @keyword
//        ^^^^^ @variable
//                ^^^^^^^ @number
		let s = "tab\t{}";
//        ^^^^^^^^^ @string
//            ^^ @string.escape
		let r = r#"raw"#;
//        ^^^^^^^^ @string
		let c = 'x';
//        ^^^ @character
		let b = true && !false;
//        ^^^^ @boolean
//             ^^ @operator
//                ^ @operator
		for i in 0..10 {
//^^^ @keyword
//      ^^ @keyword
//          ^^ @operator
		}
		while let Some(v) = self.next() {
//^^^^^ @keyword
//          ^^^^ @constructor
//                         ^^^^ @function.method
		}
		match s {
//^^^^^ @keyword
			Shape::Circle(r) => r * 2.0,
// ^^^^^ @type
//        ^^^^^^ @constructor
//                  ^^ @operator
			_ => unreachable!(),
//      ^^^^^^^^^^^ @function.macro
//                 ^ @function.macro
		}
		if let Some(x) = opt { x } else { 0 }
//^^ @keyword
//                           ^^^^ @keyword
		loop { break; }
//^^^^ @keyword
//       ^^^^^ @keyword
		let f = |a: i32| -> i32 { a + 1 };
//         ^ @variable.parameter
//            ^^^ @type.builtin
		println!("{} {}", total, MAX_ITEMS);
//^^^^^^^ @function.macro
//                  ^^^^^ @variable
//                         ^^^^^^^^^ @constant
		let v: Vec<String> = Vec::new();
//           ^^^^^^ @type
//                     ^^^ @type
//                          ^^^ @function !@variable
		HashMap::<u8, u8>::with_capacity(4);
//                   ^^^^^^^^^^^^^ @function
		let w = vec![Point::new(1.0, 2.0)];
//             ^^^^^ @type
//                    ^^^ @function
//                        ^^^ @number
		std::process::exit(1);
//     ^^^^^^^ @module
//              ^^^^ @function
		x.iter().map(|y| y).collect::<Vec<_>>();
//  ^^^^ @function.method
//         ^^^ @function.method
//              ^ @variable.parameter
//                    ^^^^^^^ @function.method
		unsafe { *ptr = 1; }
//^^^^^^ @keyword
		return Some(total)
//^^^^^^ @keyword
//       ^^^^ @constructor !@function
	}
}
trait Draw: Sized {
// <- @keyword
//    ^^^^ @type
	fn draw(&self) where Self: Sized;
//  ^^^^ @function.method
//              ^^^^^ @keyword
}
type Alias = Result<(), Box<dyn Draw>>;
// <- @keyword
//   ^^^^^ @type
//                          ^^^ @keyword
async fn run() -> std::io::Result<()> {
// <- @keyword
//       ^^^ @function
	fut.await?;
//   ^^^^^ @keyword
//        ^ @operator
	'outer: loop { continue 'outer; }
 ^^^^^^ @label
//              ^^^^^^^^ @keyword
}
macro_rules! square {
// <- @keyword
//           ^^^^^^ @function.macro
	($x:expr) => { $x * $x };
//^^ @variable
//   ^^^^ @type.builtin
}
extern "C" { fn abs(x: i32) -> i32; }
// <- @keyword
//              ^^^ @function
// A line comment
// <- @comment
/* block */
// <- @comment
