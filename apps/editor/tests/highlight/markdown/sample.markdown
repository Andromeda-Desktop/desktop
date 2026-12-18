# Title with `code`
<- @markup.heading
^ @markup.heading
  ^ @markup.heading
              ^ @markup.raw

## *Emphasised*
<- @markup.heading
   ^ @markup.italic
   ^ @markup.heading
         ^ @markup.italic
         ^ @markup.heading

### **Strong** heading
    ^ @markup.strong
    ^ @markup.heading
              ^ @markup.heading

Setext Title
^ @markup.heading
============
^ @markup.heading

Second *Setext*
        ^ @markup.italic
        ^ @markup.heading
---------------
^ @markup.heading

A paragraph with *italic*, **bold**, ~~struck~~ and `code span`.
                 ^ @markup.italic
                           ^ @markup.strong
                                      ^ @markup.strikethrough
                                                     ^ @markup.raw
                                                     ^ !@markup.italic

A [link text](https://example.com/path "title") and <https://auto.example> and ![img](a.png).
   ^ @markup.link
                ^ @markup.link.url
                                       ^ @string
                                                      ^ @markup.link.url
                                                                                  ^ @markup.link
                                                                                       ^ @markup.link.url
Escaped \* star and &amp; entity.
        ^ @string.escape
                      ^ @string.escape

[ref]: https://example.com/ref "Ref title"
^ @markup.link
       ^ @markup.link.url
                               ^ @string

* item one
<- @markup.list
  ^ !@markup.list
- item *two*
<- @markup.list
         ^ @markup.italic
+ item `three`
<- @markup.list
         ^ @markup.raw
1. numbered
<- @markup.list
 ^ @markup.list
- [ ] todo
  ^ @markup.list
- [x] done
  ^ @markup.list

---
<- @punctuation.special

    indented code
    ^ @markup.raw

> quoted *words*
<- @markup.quote
    ^ !@markup.quote
           ^ @markup.italic
> second `code` line
<- @markup.quote
         ^ @markup.raw

> emphasis *spans
> the marker* end
<- @markup.quote
<- !@markup.italic
<- !@markup.raw
  ^ @markup.italic
         ^ @markup.italic

- list *item that
  continues* here
  ^ @markup.italic
  ^ !@markup.list

| head *a* | head b |
  ^ @markup.heading
         ^ @markup.italic
| ------ | ------ |
  ^ @punctuation.special
| cell `x` | cell 2 |
        ^ @markup.raw

# *Title*
   ^ @markup.heading
   ^ @markup.italic
     ^ @markup.heading
     ^ @markup.italic

[**Docs**](https://x.example)
   ^ @markup.link
   ^ @markup.strong
