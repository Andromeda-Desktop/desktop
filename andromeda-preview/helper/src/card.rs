use crate::decode::sealed;
use crate::proto::{ERR_BAD_REQUEST, ERR_BINARY, ERR_DECODE, Msg, OP_CARD_REPLY};
use rustix::fd::OwnedFd;
use std::fs::File;
use std::io::{Read, Seek};

const HEAD: usize = 64 * 1024;
const LINES: usize = 14;
const ROWS: usize = 8;
const COLS: usize = 8;
const RUNS: usize = 32;
const CELL: usize = 512;

#[derive(Clone, Copy, PartialEq, Eq)]
#[repr(u8)]
enum Ink { Plain, Heading, Emphasis, Header, Numeric, Keyword, String, Comment }
type Line = Vec<(Ink, String)>;

fn clip(s: &str) -> &str {
    &s[..s.floor_char_boundary(s.len().min(CELL))]
}

// CommonMark flanking, simplified: no space inside the markers, and `_` never inside a word.
fn flanks(text: &str, at: usize, len: usize, open: bool) -> bool {
    let before = text[..at].chars().next_back();
    let after = text[at + len..].chars().next();
    let word = |c: Option<char>| c.is_some_and(char::is_alphanumeric);
    let space = |c: Option<char>| c.is_none_or(char::is_whitespace);
    let underscore = text[at..].starts_with('_');
    if open {
        !space(after) && !(underscore && word(before))
    } else {
        !space(before) && !(underscore && word(after))
    }
}

fn closing(text: &str, start: usize, mark: &str) -> Option<usize> {
    let mut search = start;
    while let Some(found) = text[search..].find(mark) {
        let at = search + found;
        if at > start && flanks(text, at, mark.len(), false) {
            return Some(at);
        }
        search = at + 1;
    }
    None
}

fn markdown(line: &str) -> Line {
    let text = line.trim_start();
    let title = text.trim_start_matches('#');
    if (1..=6).contains(&(text.len() - title.len())) && title.starts_with(' ') {
        return vec![(Ink::Heading, title.trim().to_owned())];
    }
    let mut row = Vec::new();
    let mut rest = text;
    if text.starts_with("- ") || text.starts_with("* ") || text.starts_with("+ ") {
        row.push((Ink::Plain, "• ".into()));
        rest = &text[2..];
    }
    let mut from = 0;
    while row.len() < RUNS - 2 {
        let Some(found) = rest[from..].find(['*', '_']) else { break };
        let at = from + found;
        let tail = &rest[at..];
        let mark = &tail[..if tail.starts_with("**") || tail.starts_with("__") { 2 } else { 1 }];
        let close = if flanks(rest, at, mark.len(), true) { closing(rest, at + mark.len(), mark) } else { None };
        let Some(end) = close else {
            from = at + mark.len();
            continue;
        };
        if at > 0 {
            row.push((Ink::Plain, rest[..at].to_owned()));
        }
        row.push((Ink::Emphasis, rest[at + mark.len()..end].to_owned()));
        rest = &rest[end + mark.len()..];
        from = 0;
    }
    row.push((Ink::Plain, rest.to_owned()));
    row
}

fn code(line: &str, comment: &str, block: &mut bool) -> Line {
    let mut row = Vec::new();
    let mut rest = line;
    let mut plain = String::new();
    while !rest.is_empty() && row.len() < RUNS - 2 {
        let mut chars = rest.chars();
        let Some(c) = chars.next() else { break };
        let (ink, len) = if *block || (comment == "//" && rest.starts_with("/*")) {
            let start = if *block { 0 } else { 2 };
            let end = rest[start..].find("*/").map(|n| n + start + 2);
            *block = end.is_none();
            (Ink::Comment, end.unwrap_or(rest.len()))
        } else if rest.starts_with(comment) {
            (Ink::Comment, rest.len())
        } else if c == '"' || c == '\'' {
            let mut escaped = false;
            let mut end = rest.len();
            for (i, ch) in chars.as_str().char_indices() {
                if ch == c && !escaped {
                    end = i + 2;
                    break;
                }
                escaped = !escaped && ch == '\\';
            }
            (Ink::String, end)
        } else if c.is_ascii_alphanumeric() || c == '_' {
            let n = rest.find(|a: char| !a.is_ascii_alphanumeric() && a != '_').unwrap_or(rest.len());
            let word = &rest[..n];
            let ink = match word {
                "auto" | "break" | "case" | "catch" | "class" | "const" | "constexpr" | "continue" |
                "def" | "default" | "delete" | "do" | "elif" | "else" | "enum" | "export" |
                "extern" | "false" | "fn" | "for" | "from" | "func" | "function" | "if" |
                "impl" | "import" | "in" | "include" | "inline" | "interface" | "let" | "local" |
                "loop" | "match" | "mod" | "mut" | "namespace" | "new" | "nil" | "None" |
                "null" | "nullptr" | "operator" | "override" | "package" | "private" | "protected" | "pub" |
                "public" | "return" | "self" | "static" | "struct" | "super" | "switch" | "template" |
                "then" | "this" | "throw" | "trait" | "true" | "True" | "False" | "try" |
                "type" | "typename" | "use" | "using" | "var" | "virtual" | "void" | "while" => Ink::Keyword,
                _ => Ink::Plain,
            };
            (ink, n)
        } else {
            (Ink::Plain, c.len_utf8())
        };
        if ink == Ink::Plain {
            plain.push_str(&rest[..len]);
        } else {
            if !plain.is_empty() {
                row.push((Ink::Plain, std::mem::take(&mut plain)));
            }
            row.push((ink, rest[..len].to_owned()));
        }
        rest = &rest[len..];
    }
    plain.push_str(rest);
    if !plain.is_empty() || row.is_empty() {
        row.push((Ink::Plain, plain));
    }
    row
}

fn table(text: &str, delimiter: char, truncated: bool) -> (Vec<Line>, usize) {
    let mut lines = Vec::new();
    let mut row = Line::new();
    let mut field = String::new();
    let mut quoted = false;
    let mut chars = text.chars().peekable();
    let mut total: usize = 0;
    let mut numeric = [true; COLS];
    let mut seen = [false; COLS];
    while let Some(c) = chars.next() {
        if c == '"' && (quoted || field.is_empty()) {
            if quoted && chars.peek() == Some(&'"') {
                chars.next();
                field.push('"');
            } else {
                quoted = !quoted;
            }
        } else if !quoted && (c == delimiter || c == '\n') {
            if lines.len() < ROWS && row.len() < COLS {
                row.push((Ink::Plain, std::mem::take(&mut field)));
            }
            field.clear();
            if c == '\n' {
                total += 1;
                if lines.len() < ROWS {
                    lines.push(std::mem::take(&mut row));
                }
            }
        } else if c != '\r' && field.len() < CELL {
            field.push(if c == '\n' { ' ' } else { c });
        }
    }
    if !text.ends_with('\n') && !truncated {
        total += 1;
        if lines.len() < ROWS {
            if row.len() < COLS {
                row.push((Ink::Plain, field));
            }
            lines.push(row);
        }
    }
    for line in lines.iter().skip(1) {
        for (i, (_, value)) in line.iter().enumerate() {
            if !value.trim().is_empty() {
                seen[i] = true;
                numeric[i] &= value.trim().parse::<f64>().is_ok_and(f64::is_finite);
            }
        }
    }
    for (r, line) in lines.iter_mut().enumerate() {
        for (i, (ink, _)) in line.iter_mut().enumerate() {
            if r == 0 {
                *ink = Ink::Header;
            } else if seen[i] && numeric[i] {
                *ink = Ink::Numeric;
            }
        }
    }
    (lines, total.saturating_sub(ROWS))
}

fn shape(text: &str, style: u32, truncated: bool) -> Result<(Vec<Line>, usize), u32> {
    if style == 2 || style == 3 {
        return Ok(table(text, if style == 2 { ',' } else { '\t' }, truncated));
    }
    let mut block = false;
    let mut lines = Vec::new();
    let mut input = text.lines();
    for line in input.by_ref().take(LINES) {
        let s = clip(line);
        lines.push(match style {
            0 => vec![(Ink::Plain, s.to_owned())],
            1 => markdown(s),
            4..=6 => code(&s.replace('\t', "    "), ["//", "#", "--"][(style - 4) as usize], &mut block),
            _ => return Err(ERR_BAD_REQUEST),
        });
    }
    Ok((lines, usize::from(input.next().is_some())))
}

pub(crate) fn reply(file: &mut File, style: u32) -> Result<(Msg, OwnedFd), u32> {
    let size = file.seek(std::io::SeekFrom::End(0)).map_err(|_| ERR_DECODE)?;
    file.rewind().map_err(|_| ERR_DECODE)?;
    let mut bytes = Vec::new();
    file.take(HEAD as u64).read_to_end(&mut bytes).map_err(|_| ERR_DECODE)?;
    if bytes.contains(&0) {
        return Err(ERR_BINARY);
    }
    let truncated = size > bytes.len() as u64;
    let text = String::from_utf8_lossy(&bytes);
    let (lines, more) = shape(text.trim_start_matches('\u{feff}'), style, truncated)?;
    let mut out = vec![1, style as u8, lines.len() as u8, u8::from(truncated)];
    out.extend_from_slice(&(more as u32).to_le_bytes());
    for row in lines {
        out.push(row.len() as u8);
        for (ink, run) in row {
            let value = clip(&run);
            out.push(ink as u8);
            out.extend_from_slice(&(value.len() as u16).to_le_bytes());
            out.extend_from_slice(value.as_bytes());
        }
    }
    let fd = sealed("preview-card", &out)?;
    Ok((Msg::new(OP_CARD_REPLY, out.len() as u32, 0, 0, 0), fd))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn large_text_shows_its_head() {
        let path = std::env::temp_dir().join(format!("card-large-{}", std::process::id()));
        std::fs::write(&path, "line\n".repeat(400_000)).unwrap();
        let result = reply(&mut File::open(&path).unwrap(), 0);
        std::fs::remove_file(&path).unwrap();
        assert!(result.is_ok());
    }

    #[test]
    fn quoted_rows_and_numbers() {
        let (rows, more) = table("Name,Cost\r\n\"a,\nb\",2.9\nA,10\nB,12\nC,1\nD,2\nE,3\nF,4\nG,5", ',', false);
        assert_eq!(rows.len(), ROWS);
        assert_eq!(more, 1);
        assert_eq!(rows[1][0].1, "a, b");
        assert!(rows[1][1].0 == Ink::Numeric && rows[0][1].0 == Ink::Header);
    }

    #[test]
    fn bounded_utf8_and_no_markup_execution() {
        let (rows, _) = shape("# Hi\n- **bold**\n![photo](file:///tmp/photo)", 1, false).unwrap();
        assert!(rows[0][0].0 == Ink::Heading && rows[1][1].0 == Ink::Emphasis);
        assert!(rows[2][0].1.contains("file:///tmp/photo"));
        let (rows, _) = shape("edit my_config_file.txt\n2 * 3 * 4\n_a_ and *b*", 1, false).unwrap();
        assert!(rows[0].len() == 1 && rows[0][0].1 == "edit my_config_file.txt");
        assert!(rows[1].len() == 1 && rows[1][0].1 == "2 * 3 * 4");
        assert!(rows[2][0].0 == Ink::Emphasis && rows[2][0].1 == "a" && rows[2][2].1 == "b");
        let (rows, more) = shape(&"def café():\n".repeat(5000), 5, false).unwrap();
        assert_eq!((rows.len(), more), (14, 1));
        assert!(rows[0][0].0 == Ink::Keyword);
        assert_eq!(clip(&"月".repeat(400)).len(), 510);
    }
}
