// Package sample shows Go.
// <- @comment
package main
// <- @keyword
//      ^^^^ @module
import (
// <- @keyword
	"fmt"
 ^^^^^ @string
	str "strings"
 ^^^ @module
)
const MaxItems = 16
// <- @keyword
//    ^^^^^^^^ @constant
const LIMIT = 1 << 4
//    ^^^^^ @constant
//              ^^ @operator
//                 ^ @number
type Shape interface {
// <- @keyword
//   ^^^^^ @type
//         ^^^^^^^^^ @keyword
	Area() float64
 ^^^^ @function.method
//      ^^^^^^^ @type.builtin
}
type Point struct {
//         ^^^^^^ @keyword
	X, Y int
 ^ @property
//    ^^^ @type.builtin
	Name string `json:"name"`
//           ^^^^^^^^^^^^^ @string
}
func (p *Point) Move(dx, dy int) (ok bool) {
// <- @keyword
//    ^ @variable.parameter
//       ^^^^^ @type
//              ^^^^ @function.method
//                   ^^ @variable.parameter
//                       ^^ @variable.parameter
//                                   ^^^^ @type.builtin
	p.X += dx
// ^ @property
//   ^^ @operator
//      ^^ @variable
	return true
 ^^^^^^ @keyword
//      ^^^^ @boolean
}
func add[T int | float64](x, y T) T {
//   ^^^ @function
//       ^ @type
//                        ^ @variable.parameter
	return x + y
}
func main() {
//   ^^^^ @function !@variable
	var items []string
 ^^^ @keyword
//   ^^^^^ @variable
//           ^^^^^^ @type.builtin
	items = append(items, "a\tb", `raw`, 'x')
//       ^^^^^^ @function.builtin !@function !@variable
//                     ^^^^^^ @string
//                       ^^ @string.escape
//                             ^^^^^ @string
//                                    ^^^ @character
	fmt.Println(len(items), 0x1F, 3.14, 2i)
 ^^^ @variable
//   ^^^^^^^ @function.method !@variable !@property
//           ^^^ @function.builtin !@variable
//                       ^^^^ @number
//                             ^^^^ @number
	p := &Point{X: 1}
// ^^ @operator
//    ^ @operator
//     ^^^^^ @type
	p.Move(1, 2)
// ^^^^ @function.method !@variable
	for i, v := range items {
 ^^^ @keyword
//           ^^^^^ @keyword
	}
	if err := run(); err != nil {
 ^^ @keyword
//         ^^^ @function
//                       ^^^ @constant.builtin
	} else if v == nil || !ok {
// ^^^^ @keyword
//                  ^^ @operator
//                     ^ @operator
	}
	switch x := v.(type) {
 ^^^^^^ @keyword
	case int:
 ^^^^ @keyword
	default:
 ^^^^^^^ @keyword
	}
	ch := make(chan int, 3)
//     ^^^^ @function.builtin
//          ^^^^ @keyword
	go func() { ch <- 1 }()
 ^^ @keyword
//  ^^^^ @keyword
//              ^^ @operator
	defer close(ch)
 ^^^^^ @keyword
//     ^^^^^ @function.builtin
	select {
 ^^^^^^ @keyword
	}
loop:
// <- @label
	for {
		break loop
//^^^^^ @keyword
//      ^^^^ @label
	}
	m := map[string]int{}
//    ^^^ @keyword
	_ = iota
//   ^^^^ @constant.builtin
	goto loop
 ^^^^ @keyword
	fallthrough
 ^^^^^^^^^^^ @keyword
}
