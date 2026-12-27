//! Figures of a table as numbers that can be summed. A figure becomes a number only when the number, shown the way the
//! cell will show it, reads exactly as in the document; every other one stays text.

/// How a document writes its figures.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Habit {
    /// A comma before the decimals: 1.234,50.
    pub comma: bool,
    /// Something said so: without it, one that could be read both ways stays text.
    pub sure: bool,
}

/// A number and how its cell shows it.
#[derive(Clone, Debug, PartialEq)]
pub struct Figure {
    /// As the file holds it: digits, a point and a minus.
    pub value: String,
    pub format: String,
}

impl Figure {
    /// What the cell will say, by the rules for number formats.
    #[must_use]
    pub fn shown(&self, habit: Habit) -> Option<String> {
        let negative = self.value.starts_with('-');
        let bare = self.value.trim_start_matches('-');
        let size: f64 = self.value.parse().ok()?;
        let parts = sections(&self.format);
        let mut minus = negative;
        let mut chosen = None;
        for (i, p) in parts.iter().enumerate() {
            let when = p.find("[>=").and_then(|a| p[a + 3..].split(']').next()?.parse::<f64>().ok());
            if when.is_some_and(|w| size >= w) || when.is_none() && i + 1 == parts.len() && (i != 1 || parts[0].contains("[>=")) {
                chosen = Some(p);
                break;
            }
            if when.is_none() && parts.len() == 2 {
                chosen = Some(&parts[usize::from(negative)]);
                minus = false;
                break;
            }
        }
        let p = chosen?;
        let nepali = p.starts_with("[$-4000439]");
        // The pattern of the digits, and what stands around it.
        let mut out = String::new();
        let mut core = String::new();
        let mut done = false;
        let mut percent = false;
        let mut chars = p.chars().peekable();
        let mut after = String::new();
        while let Some(c) = chars.next() {
            let to = if core.is_empty() { &mut out } else { &mut after };
            match c {
                '[' => while chars.next().is_some_and(|c| c != ']') {},
                '"' => while let Some(c) = chars.next().filter(|c| *c != '"') { to.push(c) },
                '\\' => {
                    let c = chars.next()?;
                    if core.is_empty() || !matches!(chars.peek(), Some('#')) { to.push(c); } else { core.extend(['\\', c]); }
                }
                '#' | '0' | ',' | '.' if !done => core.push(c),
                '%' => { percent = true; to.push('%'); }
                _ => return None,
            }
            done = done || !after.is_empty();
        }
        let (whole, part) = bare.split_once('.').unwrap_or((bare, ""));
        let (mut whole, mut part) = (whole.to_owned(), part.to_owned());
        if percent {
            part.push_str(&"0".repeat(2_usize.saturating_sub(part.len())));
            whole = format!("{whole}{}", &part[..2]).trim_start_matches('0').to_owned();
            if whole.is_empty() { whole.push('0'); }
            part = part[2..].to_owned();
        }
        let (front, back) = core.split_once('.').unwrap_or((&core, ""));
        if part.len() > back.len() {
            return None;
        }
        part.push_str(&"0".repeat(back.len() - part.len()));
        let mut said = String::new();
        if front == "#,##0" {
            for (i, c) in whole.chars().enumerate() {
                if i > 0 && (whole.len() - i) % 3 == 0 { said.push(if habit.comma { '.' } else { ',' }); }
                said.push(c);
            }
        } else {
            // From the right, a digit to each place; what is left over goes in front.
            let mut digits: Vec<char> = whole.chars().collect();
            let mut back = String::new();
            let pattern: Vec<char> = front.chars().collect();
            let mut i = pattern.len();
            while i > 0 {
                i -= 1;
                if i > 0 && pattern[i - 1] == '\\' {
                    back.push(pattern[i]);
                    i -= 1;
                } else {
                    back.extend(digits.pop());
                }
            }
            digits.extend(back.chars().rev());
            said.extend(digits);
        }
        if !part.is_empty() {
            said.push(if habit.comma { ',' } else { '.' });
            said.push_str(&part);
        }
        if minus { out.insert(0, '-'); }
        out.push_str(&said);
        out.push_str(&after);
        Some(if nepali { out.chars().map(|c| c.to_digit(10).and_then(|d| char::from_u32(u32::from(NEPALI_ZERO) + d)).unwrap_or(c)).collect() } else { out })
    }
}

/// The ways a format has for numbers above and below something.
fn sections(format: &str) -> Vec<String> {
    let mut out = vec![String::new()];
    let (mut quoted, mut kept) = (false, false);
    for c in format.chars() {
        if c == ';' && !quoted && !kept {
            out.push(String::new());
            continue;
        }
        if c == '"' && !kept { quoted = !quoted; }
        kept = c == '\\' && !kept && !quoted;
        if let Some(last) = out.last_mut() { last.push(c); }
    }
    out
}

/// What a text turned out to be.
#[derive(Clone, Debug, PartialEq)]
pub enum Read {
    Figure(Figure),
    /// 1.250 can be one and a quarter or over a thousand.
    Unsure,
    Text,
}

const CURRENCIES: [&str; 46] = [
    "NRs.", "NRs", "NPR.", "NPR", "Nrs.", "Nrs", "INR", "Rs.", "Rs", "रु.", "रु", "रू.", "रू", "रु॰", "₹", "US$", "USD", "AU$", "A$", "AUD", "CA$", "C$", "CAD", "HK$", "S$", "NZ$",
    "$", "€", "EUR", "£", "GBP", "¥", "JPY", "CNY", "CHF", "₩", "₽", "₺", "₫", "฿", "₱", "R$", "kr", "SEK", "DKK", "NOK",
];

const NEPALI_ZERO: char = '०';

/// Where the separators of the thousands stand.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum Groups {
    None,
    /// 1,234,567
    Three,
    /// 12,34,567
    Two,
}

/// The digits of a figure, its parts told apart.
struct Digits {
    whole: String,
    part: String,
    groups: Groups,
    /// What stands between its groups.
    between: char,
}

fn space(c: char) -> bool {
    matches!(c, ' ' | '\u{a0}' | '\u{202f}' | '\u{2009}')
}

/// Takes digits with their separators apart; none when they are not set as a figure is.
fn digits(text: &str, habit: Habit) -> Option<Digits> {
    let point = if habit.comma { ',' } else { '.' };
    let mark = if habit.comma { '.' } else { ',' };
    let (whole, part) = match text.rsplit_once(point) {
        Some((w, p)) if !p.is_empty() && p.bytes().all(|b| b.is_ascii_digit()) => (w, p),
        Some(_) => return None,
        None => (text, ""),
    };
    if whole.is_empty() {
        return None;
    }
    if whole.bytes().all(|b| b.is_ascii_digit()) {
        return Some(Digits { whole: whole.into(), part: part.into(), groups: Groups::None, between: ',' });
    }
    let between = whole.chars().find(|c| !c.is_ascii_digit())?;
    if between != mark && !space(between) && !(between == '\'' || between == '\u{2019}') {
        return None;
    }
    let groups: Vec<&str> = whole.split(between).collect();
    if groups.iter().any(|g| g.is_empty() || !g.bytes().all(|b| b.is_ascii_digit())) || groups[groups.len() - 1].len() != 3 {
        return None;
    }
    let inner = &groups[1..groups.len() - 1];
    let first = groups[0].len();
    let kind = if inner.iter().all(|g| g.len() == 3) && first <= 3 {
        Groups::Three
    } else if inner.iter().all(|g| g.len() == 2) && first <= 2 {
        Groups::Two
    } else {
        return None;
    };
    Some(Digits { whole: groups.concat(), part: part.into(), groups: kind, between })
}

/// A piece of text for a number format.
fn literal(text: &str) -> String {
    if text.is_empty() { String::new() } else { format!("\"{}\"", text.replace('"', "\u{201d}")) }
}

/// Digits in groups that the plain `#,##0` does not make, by twos or with something else between them: `count` of them.
fn grouped(count: usize, d: &Digits) -> String {
    let by = if d.groups == Groups::Two { 2 } else { 3 };
    let mut out = String::from("##0");
    let mut left = count.saturating_sub(3);
    while left > 0 {
        out = format!("{}\\{}{out}", "#".repeat(left.min(by)), d.between);
        left = left.saturating_sub(by);
    }
    out
}

/// How the digits show: what a number has to be for each way, and the way.
fn shown(d: &Digits, minus: bool) -> Vec<(&'static str, String)> {
    let part = if d.part.is_empty() { String::new() } else { format!(".{}", "0".repeat(d.part.len())) };
    // Excel sets the comma and point of the person's own country, and only thousands by three.
    let own = matches!(d.between, ',' | '.');
    let long = d.whole.len();
    match d.groups {
        Groups::None => vec![("", format!("0{part}"))],
        Groups::Three if own => vec![("", format!("#,##0{part}"))],
        Groups::Two if long < 6 => vec![("", format!("#,##0{part}"))],
        // One that is below nothing has its own way next to that of the others, and no room for more.
        _ if minus => vec![("", format!("{}{part}", grouped(long, d)))],
        Groups::Three => vec![
            ("[>=1000000]", format!("{}{part}", grouped(long.max(9), d))),
            ("[>=1000]", format!("{}{part}", grouped(6, d))),
            ("", format!("0{part}")),
        ],
        Groups::Two => vec![
            ("[>=10000000]", format!("{}{part}", grouped(long.max(9), d))),
            ("[>=100000]", format!("{}{part}", grouped(7, d))),
            ("", format!("#,##0{part}")),
        ],
    }
}

/// Reads one figure. `marks`: signs of notes that stand after it, raised.
#[must_use]
pub fn read(text: &str, marks: &str, habit: Habit) -> Read {
    let text = text.trim();
    if text.is_empty() || text.chars().count() > 40 || !text.chars().any(|c| c.is_ascii_digit() || nepali(c)) {
        return Read::Text;
    }
    let devanagari = text.chars().any(nepali);
    if devanagari && text.chars().any(|c| c.is_ascii_digit()) {
        return Read::Text;
    }
    let plain: String = text.chars().map(|c| if nepali(c) { char::from(b'0' + (u32::from(c) - u32::from(NEPALI_ZERO)) as u8) } else { c }).collect();
    let mut rest = plain.as_str();
    let (mut before, mut after) = (String::new(), String::new());
    // A sign of a note in front.
    let star = rest.trim_start_matches(['*', '†', '‡']).trim_start_matches(space);
    let star = &rest[..rest.len() - star.len()];
    rest = &rest[star.len()..];
    // Outside in: brackets, signs, the currency, each at most once.
    let bracket = rest.len() > 2 && rest.starts_with('(') && rest.ends_with(')');
    if bracket {
        rest = &rest[1..rest.len() - 1];
    }
    let mut sign = String::new();
    let mut take_sign = |rest: &mut &str, before: &mut String| {
        if sign.is_empty()
            && let Some(c) = rest.chars().next().filter(|c| matches!(c, '-' | '\u{2212}' | '\u{2013}' | '+'))
        {
            sign.push(c);
            before.push('\u{1}');
            *rest = &rest[c.len_utf8()..];
            let trimmed = rest.trim_start_matches(space);
            before.push_str(&rest[..rest.len() - trimmed.len()]);
            *rest = trimmed;
        }
    };
    take_sign(&mut rest, &mut before);
    let mut money = false;
    if let Some(c) = CURRENCIES.iter().filter(|c| rest.starts_with(**c)).max_by_key(|c| c.len()) {
        let tail = &rest[c.len()..];
        let trimmed = tail.trim_start_matches(space);
        if trimmed.starts_with(|c: char| c.is_ascii_digit() || matches!(c, '-' | '\u{2212}' | '(')) {
            before.push_str(c);
            before.push_str(&tail[..tail.len() - trimmed.len()]);
            rest = trimmed;
            money = true;
        }
    }
    if money {
        take_sign(&mut rest, &mut before);
    }
    let inner = money && !bracket && rest.len() > 2 && rest.starts_with('(') && rest.ends_with(')');
    if inner {
        rest = &rest[1..rest.len() - 1];
    }
    let mut percent = false;
    if let Some(head) = rest.strip_suffix('%') {
        let trimmed = head.trim_end_matches(space);
        after = format!("{}%", &head[trimmed.len()..]);
        rest = trimmed;
        percent = true;
    } else if !money
        && let Some(c) = CURRENCIES.iter().filter(|c| rest.ends_with(**c)).max_by_key(|c| c.len())
    {
        let head = &rest[..rest.len() - c.len()];
        let trimmed = head.trim_end_matches(space);
        after = format!("{}{c}", &head[trimmed.len()..]);
        rest = trimmed;
    } else if let Some(head) = rest.strip_suffix("/-") {
        // How Nepal and India end an amount.
        after = "/-".into();
        rest = head;
    }
    let trailing = sign.is_empty() && !bracket && !inner && rest.len() > 1 && rest.ends_with('-');
    if trailing {
        rest = &rest[..rest.len() - 1];
    }
    if !rest.starts_with(|c: char| c.is_ascii_digit()) || !rest.ends_with(|c: char| c.is_ascii_digit()) {
        return Read::Text;
    }
    let Some(d) = digits(rest, habit) else { return Read::Text };
    // 1.250 or 1,250: both ways are right somewhere.
    if !habit.sure && !percent && d.part.len() == 3 && d.groups == Groups::None && d.whole.len() <= 3 && !d.whole.starts_with('0') {
        return Read::Unsure;
    }
    // Two figures side by side look like one with a space in it.
    if space(d.between) && d.groups != Groups::None && (d.groups == Groups::Two || d.whole.len() < 7 && d.part.is_empty()) {
        return Read::Text;
    }
    // 12- may be the start of a range.
    if trailing && d.part.is_empty() && d.groups == Groups::None {
        return Read::Text;
    }
    // Numbers of accounts, telephones and rooms are names.
    if d.whole.len() > 1 && d.whole.starts_with('0') || d.whole.len() + d.part.len() > 15 || d.groups == Groups::None && d.whole.len() > 11 {
        return Read::Text;
    }
    let negative = bracket || inner || trailing || matches!(sign.as_str(), "-" | "\u{2212}" | "\u{2013}");
    // A minus of nothing would lose its sign.
    if negative && d.whole.bytes().chain(d.part.bytes()).all(|b| b == b'0') {
        return Read::Text;
    }
    let around = |core: &str, minus: bool| {
        let mut out = literal(star);
        if bracket && minus {
            out.push_str("\\(");
        }
        let mut words = String::new();
        for c in before.chars() {
            if c == '\u{1}' {
                if minus || sign == "+" {
                    words.push_str(&sign);
                }
            } else {
                words.push(c);
            }
        }
        out.push_str(&literal(&words));
        if inner && minus {
            out.push_str("\\(");
        }
        out.push_str(core);
        if trailing && minus {
            out.push_str("\\-");
        }
        if percent {
            out.push_str(&literal(after.trim_end_matches('%')));
            out.push('%');
        } else {
            out.push_str(&literal(&after));
        }
        if inner && minus {
            out.push_str("\\)");
        }
        if bracket && minus {
            out.push_str("\\)");
        }
        out.push_str(&literal(marks));
        out
    };
    let cores = shown(&d, negative);
    let mut format = if negative {
        // What a person types there later may be above nothing.
        format!("{};{}", around(&cores[0].1, false), around(&cores[0].1, true))
    } else {
        cores.iter().map(|(when, core)| format!("{when}{}", around(core, false))).collect::<Vec<_>>().join(";")
    };
    if devanagari {
        format = format.split(';').map(|p| format!("[$-4000439]{p}")).collect::<Vec<_>>().join(";");
    }
    let mut value = if percent { hundredth(&d.whole, &d.part) } else { plain_value(&d.whole, &d.part) };
    if negative {
        value.insert(0, '-');
    }
    let figure = Figure { value, format };
    let same = figure.shown(habit).is_some_and(|s| s == format!("{text}{marks}"));
    if same { Read::Figure(figure) } else { Read::Text }
}

fn nepali(c: char) -> bool {
    ('०'..='९').contains(&c)
}

fn plain_value(whole: &str, part: &str) -> String {
    let whole = whole.trim_start_matches('0');
    let part = part.trim_end_matches('0');
    let whole = if whole.is_empty() { "0" } else { whole };
    if part.is_empty() { whole.into() } else { format!("{whole}.{part}") }
}

/// The hundredth part, digit by digit: nothing is rounded.
fn hundredth(whole: &str, part: &str) -> String {
    let whole = format!("{whole:0>3}");
    let (w, p) = whole.split_at(whole.len() - 2);
    plain_value(w, &format!("{p}{part}"))
}

/// How the figures of a document are written, from those that can be read in one way only.
#[must_use]
pub fn habit<'a>(texts: impl Iterator<Item = &'a str>) -> Habit {
    let (mut point, mut comma) = (0_usize, 0_usize);
    for text in texts {
        let core: String = text.chars().map(|c| if nepali(c) { '0' } else { c }).filter(|c| c.is_ascii_digit() || matches!(c, '.' | ',')).collect();
        let body = core.trim_matches(|c| c == '.' || c == ',');
        if text.chars().filter(|c| c.is_alphabetic()).count() > 4 || body.len() + 1 < core.len() || body.is_empty() {
            continue;
        }
        let dots = body.matches('.').count();
        let commas = body.matches(',').count();
        let after = |c: char| body.rsplit_once(c).map_or(0, |p| p.1.len());
        match (dots, commas) {
            (0, 0) => {}
            (d, c) if d > 0 && c > 0 => {
                if body.rfind('.') > body.rfind(',') && d == 1 { point += 3 } else if c == 1 { comma += 3 }
            }
            (1, 0) if after('.') != 3 => point += 1,
            (0, 1) if after(',') != 3 => comma += 1,
            (0, c) if c > 1 && after(',') == 3 => point += 2,
            (d, 0) if d > 1 && after('.') == 3 && body.split('.').skip(1).all(|p| p.len() == 3) => comma += 2,
            _ => {}
        }
    }
    Habit { comma: comma > 2 * point, sure: comma > 2 * point || point > 2 * comma }
}

const MONTHS: [&str; 12] = ["January", "February", "March", "April", "May", "June", "July", "August", "September", "October", "November", "December"];

/// Which of the first two numbers of a date like 03/04/2024 is the day.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Order {
    Day,
    Month,
}

/// A date in figures: its three numbers as they are written, and what stands between them.
fn three(text: &str) -> Option<([&str; 3], char)> {
    let mark = text.chars().find(|c| !c.is_ascii_digit()).filter(|c| matches!(c, '/' | '-' | '.'))?;
    let mut parts = text.split(mark);
    let all = [parts.next()?, parts.next()?, parts.next()?];
    let sound = parts.next().is_none() && all.iter().all(|p| (1..=4).contains(&p.len()) && p.len() != 3 && p.bytes().all(|b| b.is_ascii_digit()));
    let years = usize::from(all[0].len() == 4) + usize::from(all[2].len() == 4);
    (sound && all[1].len() < 3 && years == 1).then_some((all, mark))
}

/// What the dates of a column say about their order; none when they can be read both ways, or when they are of another
/// calendar: the years of Nepal are 57 ahead.
#[must_use]
pub fn order<'a>(texts: impl Iterator<Item = &'a str>) -> Option<Order> {
    let (mut day, mut month, mut other) = (false, false, false);
    for text in texts {
        let Some((all, mark)) = three(text.trim()) else { continue };
        let n = all.map(|p| p.parse::<u32>().unwrap_or(0));
        let (year, first, second) = if all[0].len() == 4 { (n[0], n[1], n[2]) } else { (n[2], n[0], n[1]) };
        other |= !(1900..=2040).contains(&year);
        if all[0].len() == 4 {
            // The year first: then the month.
            month |= second > 12 || first <= 12;
            day |= first > 12;
        } else {
            // With dots the day is first.
            day |= first > 12 || mark == '.' && second <= 12;
            month |= second > 12;
        }
    }
    match (other, day, month) {
        (false, true, false) => Some(Order::Day),
        (false, false, true) => Some(Order::Month),
        _ => None,
    }
}

/// The days since the last of 1899, as Excel counts.
fn serial(year: u32, month: u32, day: u32) -> Option<i64> {
    let leap = year.is_multiple_of(4) && (!year.is_multiple_of(100) || year.is_multiple_of(400));
    let long = [31, if leap { 29 } else { 28 }, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31];
    if !(1901..=2199).contains(&year) || !(1..=12).contains(&month) || day == 0 || day > long[month as usize - 1] {
        return None;
    }
    let years = i64::from(year - 1900);
    let leaps = (years - 1) / 4 - (years - 1) / 100 + (years + 299) / 400;
    let days: u32 = long[..month as usize - 1].iter().sum::<u32>() + day;
    Some(years * 365 + leaps + i64::from(days) + 1)
}

/// Reads a date that can be read in one way only.
#[must_use]
pub fn date(text: &str, order: Option<Order>) -> Option<Figure> {
    let text = text.trim();
    if !text.is_ascii() {
        return None;
    }
    let of = |part: &str, sign: char| sign.to_string().repeat(part.len());
    if let Some((all, mark)) = three(text) {
        let n = all.map(|p| p.parse::<u32>().unwrap_or(0));
        let between = if mark == '/' { "\\/".to_owned() } else { format!("\\{mark}") };
        let (year, month, day, format) = if all[0].len() == 4 {
            order.filter(|o| *o == Order::Month)?;
            (n[0], n[1], n[2], format!("yyyy{between}{}{between}{}", of(all[1], 'm'), of(all[2], 'd')))
        } else if order? == Order::Day {
            (n[2], n[1], n[0], format!("{}{between}{}{between}yyyy", of(all[0], 'd'), of(all[1], 'm')))
        } else {
            (n[2], n[0], n[1], format!("{}{between}{}{between}yyyy", of(all[0], 'm'), of(all[1], 'd')))
        };
        return Some(Figure { value: serial(year, month, day)?.to_string(), format });
    }
    // 5 March 2024, 05-Mar-2024, March 5, 2024.
    let word = text.split(|c: char| !c.is_ascii_alphabetic()).find(|w| w.len() > 2)?;
    let month = MONTHS.iter().position(|m| m.eq_ignore_ascii_case(word) || m[..3].eq_ignore_ascii_case(word))?;
    // Excel writes them with a large first letter.
    if !MONTHS[month].starts_with(word) {
        return None;
    }
    let numbers: Vec<&str> = text.split(|c: char| !c.is_ascii_digit()).filter(|p| !p.is_empty()).collect();
    let [one, two] = numbers[..] else { return None };
    if one.len() > 2 || two.len() != 4 {
        return None;
    }
    let mut format = String::new();
    let mut rest = text;
    while let Some(c) = rest.chars().next() {
        if rest.starts_with(word) {
            format.push_str(if word.len() == 3 { "mmm" } else { "mmmm" });
            rest = &rest[word.len()..];
        } else if c.is_ascii_digit() {
            let long = rest.bytes().take_while(u8::is_ascii_digit).count();
            format.push_str(&if long == 4 { "yyyy".into() } else { "d".repeat(long) });
            rest = &rest[long..];
        } else if matches!(c, ' ' | '-' | ',' | '.' | '/') {
            format.push('\\');
            format.push(c);
            rest = &rest[1..];
        } else {
            return None;
        }
    }
    let value = serial(two.parse().ok()?, u32::try_from(month).ok()? + 1, one.parse().ok()?)?;
    Some(Figure { value: value.to_string(), format: format!("[$-409]{format}") })
}

/// Reads a time of the day, like 9:30 or 17:05.
#[must_use]
pub fn time(text: &str) -> Option<Figure> {
    let (hours, minutes) = text.trim().split_once(':')?;
    let sound = (1..=2).contains(&hours.len()) && minutes.len() == 2 && hours.bytes().chain(minutes.bytes()).all(|b| b.is_ascii_digit());
    let (h, m) = (hours.parse::<u32>().ok()?, minutes.parse::<u32>().ok()?);
    if !sound || h > 23 || m > 59 {
        return None;
    }
    Some(Figure { value: format!("{:.15}", f64::from(h * 60 + m) / 1440.0), format: format!("{}:mm", "h".repeat(hours.len())) })
}

#[cfg(test)]
mod tests {
    use super::*;

    const POINT: Habit = Habit { comma: false, sure: true };
    const COMMA: Habit = Habit { comma: true, sure: true };

    fn figure(text: &str, habit: Habit) -> Option<(String, String)> {
        match read(text, "", habit) {
            Read::Figure(f) => Some((f.value, f.format)),
            _ => None,
        }
    }

    fn is(text: &str, value: &str, format: &str) {
        assert_eq!(figure(text, POINT), Some((value.into(), format.into())), "{text}");
    }

    #[test]
    fn figures_become_numbers_that_read_as_before() {
        is("1234", "1234", "0");
        is("1,234,567.80", "1234567.8", "#,##0.00");
        is("12.5%", "0.125", "0.0%");
        is("0.05 %", "0.0005", "0.00\" \"%");
        is("$1,200", "1200", "\"$\"#,##0");
        is("Rs. 45,000/-", "45000", "\"Rs. \"#,##0\"/-\"");
        is("(1,234)", "-1234", "#,##0;\\(#,##0\\)");
        is("($5.20)", "-5.2", "\"$\"0.00;\\(\"$\"0.00\\)");
        is("-3.50", "-3.5", "0.00;\"-\"0.00");
        is("\u{2212}3", "-3", "0;\"\u{2212}\"0");
        is("+2.1", "2.1", "\"+\"0.0");
        is("5 €", "5", "0\" €\"");
    }

    #[test]
    fn thousands_by_twos() {
        is("12,34,567.00", "1234567", "[>=10000000]##\\,##\\,##\\,##0.00;[>=100000]##\\,##\\,##0.00;#,##0.00");
        is("-1,23,456", "-123456", "#\\,##\\,##0;\"-\"#\\,##\\,##0");
        is("45,678", "45678", "#,##0");
        for text in ["9,99,99,99,999", "1,00,000", "10,00,000.5", "(12,34,567)"] {
            assert!(figure(text, POINT).is_some(), "{text}");
        }
    }

    #[test]
    fn a_star_in_front_stays() {
        is("*1,353", "1353", "\"*\"#,##0");
        is("**\u{2013}0.3", "-0.3", "\"**\"0.0;\"**\"\"\u{2013}\"0.0");
    }

    #[test]
    fn times() {
        assert_eq!(time("12:00").map(|f| (f.value, f.format)), Some(("0.500000000000000".into(), "hh:mm".into())));
        assert_eq!(time("9:45").map(|f| f.format), Some("h:mm".into()));
        assert_eq!(time("24:00"), None);
        assert_eq!(time("3:1"), None);
    }

    #[test]
    fn nepali_digits_stay_nepali() {
        assert_eq!(figure("१२,३४५.५०", POINT), Some(("12345.5".into(), "[$-4000439]#,##0.00".into())));
        assert!(figure("रु. १,२३,४५६", POINT).is_some());
        assert_eq!(figure("१२3", POINT), None);
    }

    #[test]
    fn the_habit_of_the_document_decides() {
        assert_eq!(habit(["1.234,50", "3,5"].into_iter()), COMMA);
        assert_eq!(habit(["1,234.50", "3.5"].into_iter()), POINT);
        assert!(!habit(["1.250", "3.400"].into_iter()).sure);
        assert_eq!(figure("1.234,50", COMMA).map(|f| f.0), Some("1234.5".into()));
        assert_eq!(figure("1.250", COMMA).map(|f| f.0), Some("1250".into()));
        assert_eq!(read("1.250", "", Habit::default()), Read::Unsure);
        assert_eq!(figure("1,250", Habit::default()).map(|f| f.0), Some("1250".into()));
    }

    #[test]
    fn what_is_no_figure_stays_text() {
        for text in ["", "-", "007", "9841234567890", "12-15", "12-", "1.2.3", "12/5", "1,23", "12,3456", "A4", "3rd", "10 20", "1 234", "2,5,7", "-0.00", "5 km", "1234567890123456", "(a) 5"] {
            assert_eq!(read(text, "", POINT), Read::Text, "{text}");
        }
    }

    #[test]
    fn signs_of_notes_stay_beside_the_number() {
        assert_eq!(read("1,234", "\u{b9}", POINT), Read::Figure(Figure { value: "1234".into(), format: "#,##0\"\u{b9}\"".into() }));
    }

    #[test]
    fn dates_only_when_they_can_be_read_in_one_way() {
        let of = |t: &str, o| date(t, o).map(|f| (f.value, f.format));
        assert_eq!(serial(1901, 1, 1), Some(367));
        assert_eq!(serial(2000, 2, 29), Some(36585));
        assert_eq!(serial(2024, 12, 26), Some(45652));
        assert_eq!(order(["03/04/2024", "25/04/2024"].into_iter()), Some(Order::Day));
        assert_eq!(order(["03/04/2024", "04/25/2024"].into_iter()), Some(Order::Month));
        assert_eq!(order(["03/04/2024", "05/06/2024"].into_iter()), None);
        assert_eq!(order(["2081-01-15"].into_iter()), None);
        assert_eq!(of("03/04/2024", Some(Order::Day)), Some(("45385".into(), "dd\\/mm\\/yyyy".into())));
        assert_eq!(of("2024-03-05", order(["2024-03-05"].into_iter())), Some(("45356".into(), "yyyy\\-mm\\-dd".into())));
        assert_eq!(of("March 5, 2024", None), Some(("45356".into(), "[$-409]mmmm\\ d\\,\\ yyyy".into())));
        assert_eq!(of("05-Mar-2024", None), Some(("45356".into(), "[$-409]dd\\-mmm\\-yyyy".into())));
        assert_eq!(of("31/02/2024", Some(Order::Day)), None);
        assert_eq!(of("03/04/2024", None), None);
    }
}
