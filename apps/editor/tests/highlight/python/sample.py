#!/usr/bin/env python3
# A comment
# <- @comment
import os.path as osp
# <- @keyword
#      ^^ @module
#         ^^^^ @module
#              ^^ @keyword
#                 ^^^ @module
from typing import Optional, List
# <- @keyword
#    ^^^^^^ @module
#           ^^^^^^ @keyword
#                  ^^^^^^^^ @constructor
#                          ^ @punctuation.delimiter
MAX_RETRIES = 3
# <- @constant
#           ^ @operator
#             ^ @number
@dataclass(frozen=True)
# <- @attribute
#^^^^^^^^^ @attribute
#          ^^^^^^ @variable.parameter
#                 ^^^^ @boolean
#         ^ @punctuation.bracket
class Point(Base):
# <- @keyword
#     ^^^^^ @type
#           ^^^^ @type
    """A point."""
#   ^^^^^^^^^^^^^^ @string
    def __init__(self, x: int, y=0.5, *args, **kwargs) -> None:
#   ^^^ @keyword
#       ^^^^^^^^ @function
#                ^^^^ @variable.builtin !@variable.parameter
#                      ^ @variable.parameter
#                         ^^^ @type.builtin
#                              ^ @variable.parameter
#                                ^^^ @number
#                                      ^^^^ @variable.parameter
#                                              ^^^^^^ @variable.parameter
#                                                      ^^ @operator
#                                                         ^^^^ @constant.builtin
        self.x = x if x is not None else 0
#       ^^^^ @variable.builtin
#           ^ @punctuation.delimiter
#            ^ @property
#                  ^^ @keyword
#                       ^^^^^^ @keyword
#                              ^^^^ @constant.builtin
#                                   ^^^^ @keyword
        print(f"point {x!r:>{y}} {{ok}}\n", len(args), sep="")
#       ^^^^^ @function.builtin !@variable
#             ^^^^^^^^ @string
#                     ^ @punctuation.special
#                      ^ @variable
#                       ^^ @string.special
#                         ^^ @string.special
#                                ^^ @string.escape
#                                      ^^ @string.escape
#                                           ^^^ @function.builtin
#                                                      ^^^ @variable.parameter
    @staticmethod
#   ^ @attribute
#    ^^^^^^^^^^^^ @attribute
    async def fetch(url: str) -> bytes:
#   ^^^^^ @keyword
#         ^^^ @keyword
#             ^^^^^ @function
#                   ^^^ @variable.parameter
#                        ^^^ @type.builtin
#                                ^^^^^ @type.builtin
        async with session.get(url) as resp:
#       ^^^^^ @keyword
#             ^^^^ @keyword
#                  ^^^^^^^ @variable
#                          ^^^ @function.method
#       ^^ @keyword
        try:
#       ^^^ @keyword
            data = await resp.read()
#                  ^^^^^ @keyword
#                             ^^^^ @function.method !@property
        except (ValueError, OSError) as err:
#       ^^^^^^ @keyword
#               ^^^^^^^^^^ @type.builtin
#                                    ^^ @keyword
        finally:
#       ^^^^^^^ @keyword
            raw = rb'\d+' + b"\x00"
#                 ^^^^^^^ @string
#                             ^^^^ @string.escape
    def area(self) -> float:
#       ^^^^ @function
#                     ^^^^^ @type.builtin
        return [p * 2 for p in self.pts if p and not None or lambda q: q]
#       ^^^^^^ @keyword
#                     ^^^ @keyword
#                           ^^ @keyword
#                                       ^^ @keyword
#                                            ^^^ @keyword
#                                                ^^^ @keyword
#                      ^^ @keyword
#                                                            ^^^^^^ @keyword
#                                                                   ^ @variable.parameter
#                 ^ @operator
#              ^ @punctuation.bracket
#                   ^ @number
        assert isinstance(self, Point), "no"
#       ^^^^^^ @keyword
#              ^^^^^^^^^^ @function.builtin
#                               ^^^^^ @constructor
        del self.pts[0]
#       ^^^ @keyword
        raise NotImplementedError from None
#       ^^^^^ @keyword
#             ^^^^^^^^^^^^^^^^^^^ @type.builtin
#                                 ^^^^ @keyword
        yield 1.5e3, 0x1F, 3j
#       ^^^^^ @keyword
#             ^^^^^ @number
#                    ^^^^ @number
        global counter
#       ^^^^^^ @keyword
match command:
# <- @keyword
    case [x, y]:
#   ^^^^ @keyword
    case _:
        pass
#       ^^^^ @keyword
