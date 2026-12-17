#!/usr/bin/env node
// <- @comment
import React, { useState } from "react";
// <- @keyword
//            ^ @punctuation.bracket
//              ^ @variable
//                         ^ @keyword
//                              ^ @string
import * as path from "node:path";
//     ^ @operator
//       ^ @keyword
//          ^ @module
const API_URL = "https://example.com/api";
// <- @keyword
//    ^ @constant
//            ^ @operator
//              ^ @string
let count = 0, ratio = 1.5e3, mask = 0xff;
//  ^ @variable
//        ^ @operator
//          ^ @number
//           ^ @punctuation.delimiter
//                     ^ @number
//                                   ^ @number
var flag = true, nothing = null, missing = undefined;
// <- @keyword
//         ^ @boolean
//                         ^ @constant.builtin
//                                         ^ @constant.builtin
const message = `Hello, ${user.name}! Total ${total + 1}`;
//              ^ @string
//               ^ @string
//                      ^ @punctuation.special
//                                          ^ @punctuation.special
//                        ^ @variable
//                             ^ @property
//                                 ^ @punctuation.special
//                                  ^ @string
//                                            ^ @variable
//                                                  ^ @operator
//                                                    ^ @number
//                                                     ^ @punctuation.special
const quote = 'it\'s a \t tab';
//            ^ @string
//               ^ @string.escape
//                     ^ @string.escape
const pattern = /ab+c\d{2}/gi.test(input);
//              ^ @string.special
//               ^ @string.special
//                        ^ @string.special
//                         ^ @string.special
//                            ^ @function.method
function add(a, b = 2, ...rest) {
// <- @keyword
//       ^ @function
//          ^ @punctuation.bracket
//                     ^ @operator
//           ^ @variable.parameter
//              ^ @variable.parameter
//                         ^ @variable.parameter
  return a + b + rest.length;
//^ @keyword
//       ^ @variable
//                    ^ @property
}
const double = async (x) => x * 2;
//                    ^ @variable.parameter
//                    ^ !@variable
//    ^ @function
//             ^ @keyword
//                       ^ @operator
//                          ^ @variable
//                              ^ @number
const square = n => n * n;
//    ^ @function
//             ^ @variable.parameter
function* gen() { yield 1; }
//      ^ @operator
//        ^ @function
//                ^ @keyword
class Animal extends Base {
// <- @keyword
//    ^ @type
//           ^ @keyword
//                   ^ @constructor
  static count = 0;
//^ @keyword
//       ^ @property
  #secret = 1;
//^ @property
  constructor(name) {
//^ @constructor
    super(name);
//  ^ @variable.builtin
//        ^ @variable
    this.name = name;
//  ^ @variable.builtin
//       ^ @property
  }
  get label() {
//^ @keyword
//    ^ @function.method
    return this.name;
//  ^ @keyword
  }
  set label(value) {}
//^ @keyword
//    ^ @function.method
  async speak(sound = "...") {
//^ @keyword
//      ^ @function.method
//                    ^ @string
    await delay(100);
//  ^ @keyword
//        ^ @function
//              ^ @number
    console.log(`${this.name} ${sound}`);
//  ^ @variable.builtin
//          ^ @function.method
//              ^ @string
//               ^ @punctuation.special
//                 ^ @variable.builtin
//                              ^ @variable
  }
  static create() {
//^ @keyword
//       ^ @function.method
    return new Animal("x");
//         ^ @keyword
//             ^ @constructor
//                    ^ @string
  }
}
const config = {
  name: "app",
//^ @property
//    ^ @punctuation.delimiter
//      ^ @string
  debug: false,
//^ @property
//       ^ @boolean
  handler: function () {},
//^ @function.method
//         ^ @keyword
  run: () => {},
//^ @function.method
  ...base,
//^ @operator
  shorthand,
//^ @variable
};
for (const item of items) {
// <- @keyword
//   ^ @keyword
//         ^ @variable
//              ^ @keyword
//                 ^ @variable
  if (item instanceof Error && !item.ok) continue;
//^ @keyword
//         ^ @keyword
//                    ^ @constructor
//                          ^ @operator
//                             ^ @operator
//                                       ^ @keyword
}
try {
// <- @keyword
  throw new TypeError("bad");
//^ @keyword
//      ^ @keyword
//          ^ @constructor
} catch (err) {
//^ @keyword
//       ^ @variable
  console.error(err);
//^ @variable.builtin
//        ^ @function.method
} finally {
//^ @keyword
  done();
//^ @function
}
outer: while (true) {
// <- @label
//     ^ @keyword
//            ^ @boolean
  switch (kind) {
//^ @keyword
    case "a":
//  ^ @keyword
//       ^ @string
//          ^ @punctuation.delimiter
      break outer;
//    ^ @keyword
//          ^ @label
    default:
//  ^ @keyword
      delete cache[key];
//    ^ @keyword
//           ^ @variable
  }
}
const mod = await import("./mod.js");
//          ^ @keyword
//                ^ @keyword
//                       ^ @string
const here = import.meta.url;
//           ^ @keyword
//                  ^ @keyword
//                       ^ @property
export default function main() {}
// <- @keyword
//     ^ @keyword
//                      ^ @function
export { add as plus };
//           ^ @keyword
//       ^ @variable
const v = obj?.deep?.[0] ?? fallback;
//           ^ @punctuation.delimiter
//             ^ @property
//                       ^ @operator
//                    ^ @number
@component("my-el")
// <- @attribute
 // <- @attribute
//         ^ @string
class Widget {}
const markup = html`<div class="box">${name}</div>`;
//             ^ @function
//                   ^ @tag
//                       ^ @attribute
//                              ^ @string
//                                     ^ @variable
//                                            ^ @tag
const rule = css`color: red; margin: 0 auto;`;
//               ^ @property
//                                   ^ @number
const Box = styled.div`margin: 8px;`;
//                     ^ @property
//                             ^ @number
const view = (
  <div className="app" onClick={() => count++}>
//^ @punctuation.bracket
// ^ @tag
// ^ !@variable
//     ^ @attribute
//               ^ @string
//                     ^ @attribute
//                                 ^ @operator
//                                    ^ @variable
    <Header title={`Count: ${count}`} />
//   ^ @tag
//   ^ !@constructor
//          ^ @attribute
//                 ^ @string
//                         ^ @punctuation.special
//                           ^ @variable
//                                    ^ @punctuation.bracket
    <ui.Item.Row key="a">text &amp; more</ui.Item.Row>
//   ^ @tag
//      ^ @tag
//           ^ @tag
//               ^ @attribute
//                            ^ @string.escape
//                                        ^ @tag
//                                                ^ @tag
//   ^ !@variable
//                       ^ !@tag !@variable
    <>fragment</>
//  ^ @punctuation.bracket
//   ^ @punctuation.bracket
  </div>
//^ @punctuation.bracket
//  ^ @tag
);
