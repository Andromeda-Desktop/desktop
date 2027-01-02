# andromeda-office

The engine that opens, lays out and saves Office files in the Viewer. Word files for now; Excel and PowerPoint are to join it.

`word/` is the crate the Viewer's helper links (`andromeda-preview/helper/src/word.rs`): open, lay out, draw, search, edit,
save. `engine/` holds the parts below it, and the numbers in `tools/office_fonts.py` say how wide the letters of fonts are
that the computer does not have.

## What it holds to

1. **Nothing is lost.** The file's own XML is the document, and what is laid out is a view of it. An edit changes the letters
   it is about, in place; every other part of the file is copied as it was packed. A file without changes is saved as the
   same bytes. (`word/src/source.rs`, `edit.rs`)
2. **No file breaks it, and no work is lost.** Each file has a process of its own, in a sandbox. When it ends, the Viewer
   starts another and does the same changes again. A save takes the file's place only once it is whole.
3. **A page is the page Word makes.** Lines break and pages end where Word's do, also without Word's fonts.

## Tests

`cargo test` runs the engine's own tests and, in `word/src/tests.rs`, those of the three points above with files made there.
`tests/e2e/viewer_word.sh` writes in a file in the Viewer's window, saves it, ends the process that holds it, and undoes all.

With a folder of Word files, one command each:

- `cargo run --release --example tried SEED - FILE…`: random edits, each saved and read again. What was saved must be what
  is shown.
- `cargo run --release --example pressed SEED FILE…`: random keys and presses, then Undo to the start, which must give back
  the same XML.
- `cargo run --release --example places FOLDER FILE…`: where every word stands, to hold against pages that Word made.

## Where it began

| Folder | From |
| --- | --- |
| `engine/word-doc`, `word-docx`, `word-docbin`, `word-fonts`, `word-geom`, `word-layout`, `word-render` | [WordCraft](https://github.com/storytold/wordcraft) fe0abc2 |
| `engine/ooxml-word` (craft-docx), `wordmodel`, `word-97` (craft-doc-binary), `opc`, `xml`, `zip`, `cfb`, `codepage`, `drawingml`, `flow`, `html`, `math`, `metafile`, `mime` (its reading half), `offcrypto`, `proof` | [craft-libs](https://github.com/storytold/craft-libs) c09cc99 |
| `engine/word-fonts/src/office_fonts.txt` | the tables of [BetterOffice](https://github.com/openooxml/betteroffice) 581fca2 |

The engine keeps their licence, MIT or Apache-2.0 (`LICENSE-MIT`, `LICENSE-APACHE`); `word/` is GPL-3.0-or-later like the
rest of Andromeda. What is ours in the engine is in its git log. Most of it is layout: the widths and lines of fonts that
are not here, where a line may break, turned text, dropped letters, frames, borders around letters, floating tables that
run over pages, the space before a paragraph in a cell.
