/** Shapes and helpers. */
// <- @comment
import type { Config, Plugin } from "./config";
// <- @keyword
//     ^ @keyword
//                             ^ @keyword
//                                  ^ @string
import fs = require("fs");
//     ^ @variable
//          ^ @keyword
//                  ^ @string
export type Id = string | number;
// <- @keyword
//     ^ @keyword
//          ^ @type
//               ^ @type.builtin
//                      ^ @operator
//                        ^ @type.builtin
export type Maybe<T> = T extends null | undefined ? never : T;
//          ^ @type
//               ^ @punctuation.bracket
//                ^ @type
//                       ^ @keyword
//                               ^ @constant.builtin
//                                                ^ @operator
//                                                  ^ @type.builtin
//                                                        ^ @punctuation.delimiter
type Fn = (value: unknown, ...rest: any[]) => void;
// <- @keyword
//   ^ @type
//         ^ @variable.parameter
//                ^ @type.builtin
//                         ^ @operator
//                            ^ @variable.parameter
//                                  ^ @type.builtin
//                                         ^ @operator
//                                            ^ @type.builtin
type Keys = keyof Config;
//          ^ @keyword
//                ^ @type
type Mapped<T> = { readonly [K in keyof T]?: T[K] };
//                 ^ @keyword
//                           ^ @type
//                             ^ @keyword
type Tpl = `id-${number}`;
//               ^ @type.builtin
declare const VERSION: string;
// <- @keyword
//      ^ @keyword
//            ^ @constant
//                     ^ @type.builtin
declare module "virtual" {
//      ^ @keyword
//             ^ @string
  export const x: number;
//                ^ @type.builtin
}
namespace Util {
// <- @keyword
//        ^ @module
  export function noop(): void {}
//                ^ @function
//                        ^ @type.builtin
}
enum Color {
// <- @keyword
//   ^ @type
  Red,
//^ @constant
  Green = "green",
//^ @constant
//        ^ @string
}
interface Shape extends Base {
// <- @keyword
//        ^ @type
//              ^ @keyword
//                      ^ @type
  readonly name: string;
//^ @keyword
//         ^ @property
//               ^ @type.builtin
  area(): number;
//^ @function.method
//        ^ @type.builtin
  scale?: number;
//^ @property
//     ^ @operator
  [key: string]: unknown;
// ^ @variable.parameter
//               ^ @type.builtin
}
abstract class Base<T = object> implements Shape {
// <- @keyword
//       ^ @keyword
//             ^ @type
//                  ^ @type
//                      ^ @type.builtin
//                              ^ @keyword
//                                         ^ @type
  private readonly items: T[] = [];
//^ @keyword
//        ^ @keyword
//                 ^ @property
//                        ^ @type
  protected static count: number = 0;
//^ @keyword
//          ^ @keyword
//                 ^ @property
//                                 ^ @number
  public constructor(private id: Id, public name?: string) {
//^ @keyword
//       ^ @constructor
//                   ^ @keyword
//                           ^ @variable.parameter
//                               ^ @type
//                                          ^ @variable.parameter
    super();
//  ^ @variable.builtin
  }
  abstract area(): number;
//^ @keyword
//         ^ @function.method
  override toString(): string {
//^ @keyword
//         ^ @function.method
    return `${this.name}`;
//            ^ @variable.builtin
  }
  get size(): number { return this.items.length; }
//^ @keyword
//    ^ @function.method
//                                 ^ @property
  handler = (event: Event): void => {};
//^ @function.method
//           ^ @variable.parameter
//                  ^ @type
}
function isString(value: unknown): value is string {
// <- @keyword
//       ^ @function
//                ^ @variable.parameter
//                                       ^ @keyword
//                                 ^ @variable.parameter
//                                          ^ @type.builtin
  return typeof value === "string";
//       ^ @keyword
//                    ^ @operator
//                        ^ @string
}
function assertDefined<T>(value: T | undefined): asserts value is T {}
//                                               ^ @keyword
//                     ^ @type
//                        ^ @variable.parameter
const el = document.getElementById("x") as HTMLElement;
//         ^ @variable.builtin
//                  ^ @function.method
//                                      ^ @keyword
//                                         ^ @type
const value = input!;
//                 ^ @operator
const cfg = { a: 1 } satisfies Config;
//                   ^ @keyword
//                             ^ @type
function pick<K extends keyof T, T>(obj: T, key: K): T[K] { return obj[key]; }
//       ^ @function
//            ^ @type
//              ^ @keyword
//                      ^ @keyword
//                                  ^ @variable.parameter
//                                          ^ @variable.parameter
@Injectable()
// <- @attribute
 // <- @attribute
class Service {
//    ^ @type
  constructor(@Inject(TOKEN) private readonly http: Http) {}
//             ^ @attribute
//                    ^ @constant
//                                            ^ @variable.parameter
//                                                  ^ @type
}
type Unwrap<T> = T extends Promise<infer U> ? U : never;
//                         ^ @type
//                                 ^ @keyword
//   ^ @type
let list: Array<string> = [];
//  ^ @variable
//        ^ @type
//             ^ @punctuation.bracket
//                    ^ @punctuation.bracket
//              ^ @type.builtin
const r = identity<string>("a");
//        ^ @function
//                ^ @punctuation.bracket
//                 ^ @type.builtin
//                         ^ @string
const m = new Map<string, number>();
//        ^ @keyword
//            ^ @constructor
//               ^ @punctuation.bracket
const view = html`<span id="s">${m}</span>`;
//                 ^ @tag
//                      ^ @attribute
//                               ^ @variable
