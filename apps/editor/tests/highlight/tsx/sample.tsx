import React, { useState } from "react";
// <- @keyword
//              ^ @variable
//                              ^ @string
type Props = { title: string; items?: string[]; onSelect(id: number): void };
// <- @keyword
//   ^ @type
//             ^ @property
//                    ^ @type.builtin
//                                 ^ @operator
//                                              ^ @function.method
//                                                       ^ @variable.parameter
//                                                                    ^ @type.builtin
interface State { count: number }
// <- @keyword
//        ^ @type
const Card = ({ title, items = [] }: Props): JSX.Element => {
//    ^ @function
//              ^ @variable.parameter
//                     ^ @variable.parameter
//                                   ^ @type
//                                           ^ @module
//                                               ^ @type
//                                                       ^ @operator
  const [open, setOpen] = useState<boolean>(false);
//^ @keyword
//       ^ @variable
//                        ^ @function
//                                ^ @punctuation.bracket
//                                 ^ @type.builtin
//                                          ^ @boolean
  return (
//^ @keyword
    <section className="card" data-open={open}>
//  ^ @punctuation.bracket
//   ^ @tag
//   ^ !@variable
//           ^ @attribute
//                     ^ @string
//                            ^ @attribute
//                                      ^ @punctuation.bracket
//                                       ^ @variable
      <h1 id="t">{title}</h1>
//     ^ @tag
//     ^ !@variable
//        ^ @attribute
//                ^ @variable
//                        ^ @tag
      <List<string> items={items} render={(item: string) => <li key={item}>{item}</li>} />
//     ^ @tag
//     ^ !@constructor !@variable
//          ^ @type.builtin
//                  ^ @attribute
//                                ^ @attribute
//                                         ^ @variable.parameter
//                                               ^ @type.builtin
//                                                       ^ @operator
//                                                           ^ @tag
//                                                              ^ @attribute
//                                                                                 ^ @tag
//                                                                                      ^ @punctuation.bracket
      <input type="text" disabled />
//     ^ @tag
//           ^ @attribute
//                ^ @string
//                       ^ @attribute
//                                ^ @punctuation.bracket
      <Ns.Sub.Leaf value="a" />
//     ^ @tag
//        ^ @tag
//            ^ @tag
//            ^ !@variable !@constructor
//                 ^ @attribute
      <svg:rect xlink:href="#a" />
//     ^ @tag
//         ^ @tag
//        ^ @punctuation.delimiter
//              ^ @attribute
//                    ^ @attribute
      <p>Hello &amp; welcome</p>
//     ^ @tag
//             ^ @string.escape
      {open ? <Panel /> : null}
//          ^ @operator
//             ^ @tag
//                        ^ @constant.builtin
    </section>
//  ^ @punctuation.bracket
//    ^ @tag
  );
};
function useThing<T extends object>(initial: T): T { return initial; }
// <- @keyword
//       ^ @function
//                ^ @type
//                  ^ @keyword
//                          ^ @type.builtin
//                                  ^ @variable.parameter
const identity = <T,>(x: T) => x;
//    ^ @function
//                ^ @type
//                    ^ @variable.parameter
const roles = ["admin", "user"] as const;
//             ^ @string
//                              ^ @keyword
//                                 ^ @keyword
export default Card;
// <- @keyword
//     ^ @keyword
