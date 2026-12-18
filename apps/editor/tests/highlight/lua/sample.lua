#!/usr/bin/env lua
-- A comment
-- <- @comment
local M = {}
-- <- @keyword
--    ^ @variable
--      ^ @operator
--        ^ @punctuation.bracket
local MAX_SIZE <const> = 16
--    ^^^^^^^^ @constant
--              ^^^^^ @attribute
--                       ^^ @number
function M.add(a, b)
-- <- @keyword
--       ^ @variable
--        ^ @punctuation.delimiter
--         ^^^ @function
--             ^ @variable.parameter
--                ^ @variable.parameter
  return a + b
--^^^^^^ @keyword
--         ^ @operator
end
-- <- @keyword
function M:greet(name)
--         ^^^^^ @function.method
--        ^ @punctuation.delimiter
--               ^^^^ @variable.parameter
  local s = string.format("hi %s\n", name or 'you')
--          ^^^^^^ @module
--                 ^^^^^^ @function !@property
--                        ^^^^^^^^^ @string
--                              ^^ @string.escape
--                                        ^^ @keyword
--                                           ^^^^^ @string
  print(s, #name, ...)
--^^^^^ @function.builtin
--         ^ @operator
--                ^^^ @variable.builtin
  self.count = nil
--^^^^ @variable.builtin
--     ^^^^^ @property
--             ^^^ @constant.builtin
  if s == nil and not true then
--^^ @keyword
--     ^^ @operator
--            ^^^ @keyword
--                ^^^ @keyword
--                    ^^^^ @boolean
--                         ^^^^ @keyword
    goto done
--  ^^^^ @keyword
--       ^^^^ @label
  elseif false then
--^^^^^^ @keyword
--       ^^^^^ @boolean
  else
--^^^^ @keyword
  end
  for i = 1, 10, 0x2 do
--^^^ @keyword
--    ^ @variable
--        ^ @number
--               ^^^ @number
--                   ^^ @keyword
    s = s .. i
--        ^^ @operator
  end
  for k, v in pairs({ a = 1, [2] = 3 }) do
--         ^^ @keyword
--            ^^^^^ @function.builtin
--                  ^ @punctuation.bracket
--                    ^ @property
  end
  while true do break end
--^^^^^ @keyword
--              ^^^^^ @keyword
  repeat until true
--^^^^^^ @keyword
--       ^^^^^ @keyword
  ::done::
--  ^^^^ @label
  local f = function(x) return x end
--      ^ @function
--          ^^^^^^^^ @keyword
--                   ^ @variable.parameter
  M.run = function() end
--  ^^^ @function
  obj:method(1)
--    ^^^^^^ @function.method
  local t = [[long
--          ^^^^^^ @string
string]]
-- <- @string
end
M.handlers = { on = function() end, [1] = "x" }
--             ^^ @function
ffi.cdef[[ int add(int a); ]]
--         ^^^ @type.builtin
--             ^^^ @function
--                     ^ @variable
return M
-- <- @keyword
