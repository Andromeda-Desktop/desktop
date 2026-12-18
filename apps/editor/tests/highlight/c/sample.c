#include <stdio.h>
// <- @keyword
//       ^ @string
#define MAX_ITEMS 16
//      ^ @constant
#define SQUARE(x) ((x) * (x))
//      ^ @function.macro

// A comment
// <- @comment

struct point { int x; };
// <- @keyword
//     ^ @type
//             ^ @type.builtin

static int total(struct point *p, int count) {
//         ^ @function
//                                    ^ @variable
  int sum = 0;
//          ^ @number
  for (int i = 0; i < count; i++) sum += p[i].x;
//^ @keyword
//                                            ^ @property
  printf("%d\n", sum);
//^ @function
//        ^ @string
//          ^^ @string.escape
  return sum > MAX_ITEMS ? 'y' : '\0';
//             ^ @constant
//             ^ !@variable
//                         ^ @character
}
