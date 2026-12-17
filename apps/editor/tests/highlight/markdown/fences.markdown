---
<- @punctuation.special
title: Front *matter*
^ @property
       ^ @string
       ^ !@markup.italic
---

Text before.

```cpp
<- @markup.raw
   ^ @label
#include <vector>
<- @keyword
int main() { return 0; }
^ @type.builtin
             ^ @keyword
             ^ !@markup.raw
```
<- @markup.raw

```json
{"key": [1, true]}
 ^ @property
 ^ !@markup.raw
         ^ @number
            ^ @boolean
```

```sh
echo "hi" | cat
^ @function.builtin
```

```
plain *text* in unknown fence
^ !@markup.raw
^ !@markup.italic
       ^ !@markup.italic
```

```unknownlang
some words
^ !@markup.raw
```

~~~c
static int y;
^ @keyword
~~~
<- @markup.raw

<div class="box">
 ^ @tag
</div>

Inline <span>html</span> tag.
        ^ @tag

> ```cpp
> int x;
  ^ @type.builtin
> ```
