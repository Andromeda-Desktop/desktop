//! The scripts forms carry, for the parts nearly all of them use: how a number or date shows, which values a field
//! takes, and sums of other fields. They are read as text and never run; a script of any other kind is left alone.

/// A number as people type it: "1,234.50", "1 234,50", "(12)", "$ 12" and Nepali digits.
#[must_use]
pub fn parse_number(text: &str) -> Option<f64> {
    let negative = text.contains('-') || (text.contains('(') && text.contains(')'));
    let digits: String = text
        .chars()
        .filter_map(|c| match c {
            '0'..='9' | '.' | ',' => Some(c),
            '०'..='९' => char::from_digit(u32::from(c) - 0x966, 10),
            _ => None,
        })
        .collect();
    // The last of the two marks is the decimal one, when it stands once and not before three digits alone.
    let (dot, comma) = (digits.rfind('.'), digits.rfind(','));
    let decimal = match (dot, comma) {
        (Some(d), Some(c)) => Some(d.max(c)),
        (Some(d), None) => (digits.matches('.').count() == 1).then_some(d),
        (None, Some(c)) => (digits.matches(',').count() == 1 && digits.len() - c != 4).then_some(c),
        (None, None) => None,
    };
    let plain: String =
        digits.char_indices().filter_map(|(i, c)| if Some(i) == decimal { Some('.') } else { c.is_ascii_digit().then_some(c) }).collect();
    let v = plain.parse::<f64>().ok()?;
    Some(if negative { -v } else { v })
}

/// A number as a form keeps it.
#[must_use]
pub fn plain_number(v: f64) -> String {
    let text = format!("{v:.8}");
    let text = text.trim_end_matches('0').trim_end_matches('.');
    if text == "-0" || text.is_empty() { "0".into() } else { text.into() }
}

#[derive(Clone, Debug, PartialEq)]
enum Arg {
    Number(f64),
    Text(String),
    Flag(bool),
    List(Vec<Self>),
}

impl Arg {
    fn int(&self) -> i64 {
        #[allow(clippy::cast_possible_truncation)]
        match self {
            Self::Number(v) => *v as i64,
            Self::Flag(v) => i64::from(*v),
            _ => 0,
        }
    }
}

/// The arguments of the first call of `name` in a script, when they are all plain values.
fn call(script: &str, name: &str) -> Option<Vec<Arg>> {
    let at = script.match_indices(name).map(|(i, _)| i + name.len()).find(|&i| script[i..].trim_start().starts_with('('))?;
    let rest = script[at..].trim_start().strip_prefix('(')?;
    let mut chars = rest.chars().peekable();
    args(&mut chars, ')')
}

fn args(chars: &mut std::iter::Peekable<std::str::Chars<'_>>, end: char) -> Option<Vec<Arg>> {
    let mut out = Vec::new();
    loop {
        match *chars.peek()? {
            c if c == end => {
                chars.next();
                return Some(out);
            }
            c if c.is_whitespace() || c == ',' => {
                chars.next();
            }
            q @ ('"' | '\'') => {
                chars.next();
                let mut text = String::new();
                loop {
                    match chars.next()? {
                        '\\' => match chars.next()? {
                            'u' => {
                                let code: String = chars.by_ref().take(4).collect();
                                text.push(char::from_u32(u32::from_str_radix(&code, 16).ok()?)?);
                            }
                            'n' => text.push('\n'),
                            other => text.push(other),
                        },
                        c if c == q => break,
                        c => text.push(c),
                    }
                }
                out.push(Arg::Text(text));
            }
            '[' => {
                chars.next();
                out.push(Arg::List(args(chars, ']')?));
            }
            _ => {
                let mut word = String::new();
                while let Some(&c) = chars.peek().filter(|c| c.is_alphanumeric() || matches!(c, '.' | '-' | '+' | '_')) {
                    word.push(c);
                    chars.next();
                }
                match word.as_str() {
                    "true" => out.push(Arg::Flag(true)),
                    "false" => out.push(Arg::Flag(false)),
                    "new" => {}
                    "Array" => {
                        if chars.find(|c| !c.is_whitespace()) != Some('(') {
                            return None;
                        }
                        out.push(Arg::List(args(chars, ')')?));
                    }
                    _ => out.push(Arg::Number(word.parse().ok()?)),
                }
            }
        }
    }
}

#[derive(Clone, Debug, PartialEq)]
pub enum Format {
    Number { decimals: usize, marks: i64, negative: i64, currency: String, before: bool },
    Percent { decimals: usize, marks: i64 },
    /// The pattern of a date or a time: "dd/mm/yyyy".
    Date(String),
    /// Digits in a pattern: 9 stands for one.
    Digits(Vec<&'static str>),
}

const DATES: [&str; 14] = [
    "m/d", "m/d/yy", "mm/dd/yy", "mm/yy", "d-mmm", "d-mmm-yy", "dd-mmm-yy", "yy-mm-dd", "mmm-yy", "mmmm-yy", "mmm d, yyyy",
    "mmmm d, yyyy", "m/d/yy h:MM tt", "m/d/yy HH:MM",
];
const TIMES: [&str; 4] = ["HH:MM", "h:MM tt", "HH:MM:ss", "h:MM:ss tt"];

impl Format {
    /// What a field's format script asks for.
    #[must_use]
    pub fn read(script: &str) -> Option<Self> {
        let int = |a: &[Arg], i: usize| a.get(i).map_or(0, Arg::int);
        let decimals = |a: &[Arg]| usize::try_from(int(a, 0)).unwrap_or(0).min(10);
        let pattern = |a: &[Arg], list: &[&str]| match a.first() {
            Some(Arg::Text(t)) => Some(t.clone()),
            Some(n) => list.get(usize::try_from(n.int()).ok()?).map(|t| (*t).to_owned()),
            None => None,
        };
        if let Some(a) = call(script, "AFNumber_Format") {
            let currency = if let Some(Arg::Text(t)) = a.get(4) { t.clone() } else { String::new() };
            return Some(Self::Number { decimals: decimals(&a), marks: int(&a, 1), negative: int(&a, 2), currency, before: int(&a, 5) != 0 });
        }
        if let Some(a) = call(script, "AFPercent_Format") {
            return Some(Self::Percent { decimals: decimals(&a), marks: int(&a, 1) });
        }
        if let Some(a) = call(script, "AFDate_FormatEx").or_else(|| call(script, "AFDate_Format")) {
            return pattern(&a, &DATES).map(Self::Date);
        }
        if let Some(a) = call(script, "AFTime_FormatEx").or_else(|| call(script, "AFTime_Format")) {
            return pattern(&a, &TIMES).map(Self::Date);
        }
        if let Some(a) = call(script, "AFSpecial_Format") {
            return Some(Self::Digits(match int(&a, 0) {
                0 => vec!["99999"],
                1 => vec!["99999-9999"],
                2 => vec!["(999) 999-9999", "999-9999"],
                3 => vec!["999-99-9999"],
                _ => return None,
            }));
        }
        None
    }

    /// What the form keeps for something a person typed; `None` when it is no such value.
    #[must_use]
    pub fn take(&self, text: &str) -> Option<String> {
        match self {
            Self::Number { .. } => parse_number(text).map(plain_number),
            Self::Percent { .. } => {
                let v = parse_number(text)?;
                Some(plain_number(if text.contains('%') { v / 100.0 } else { v }))
            }
            Self::Date(pattern) => When::read(text, pattern).map(|w| w.show(pattern)),
            Self::Digits(patterns) => {
                let digits: Vec<char> = text.chars().filter(char::is_ascii_digit).collect();
                patterns.iter().find(|p| p.matches('9').count() == digits.len()).map(|_| text.trim().to_owned())
            }
        }
    }

    /// How a kept value shows, and whether in red.
    #[must_use]
    pub fn show(&self, text: &str) -> (String, bool) {
        match self {
            Self::Number { decimals, marks, negative, currency, before } => {
                let Some(v) = parse_number(text) else { return (text.to_owned(), false) };
                let body = grouped(v.abs(), *decimals, *marks);
                let body = if *before { format!("{currency}{body}") } else { format!("{body}{currency}") };
                let below = v < 0.0 && body.chars().any(|c| ('1'..='9').contains(&c));
                let shown = match negative {
                    _ if !below => body,
                    1 => body,
                    2 | 3 => format!("({body})"),
                    _ => format!("-{body}"),
                };
                (shown, below && matches!(negative, 1 | 3))
            }
            Self::Percent { decimals, marks } => {
                let Some(v) = parse_number(text) else { return (text.to_owned(), false) };
                let sign = if v < 0.0 { "-" } else { "" };
                (format!("{sign}{}%", grouped(v.abs() * 100.0, *decimals, *marks)), false)
            }
            Self::Date(_) => (text.to_owned(), false),
            Self::Digits(patterns) => {
                let digits: Vec<char> = text.chars().filter(char::is_ascii_digit).collect();
                let Some(pattern) = patterns.iter().find(|p| p.matches('9').count() == digits.len()) else {
                    return (text.to_owned(), false);
                };
                let mut next = digits.into_iter();
                (pattern.chars().filter_map(|c| if c == '9' { next.next() } else { Some(c) }).collect(), false)
            }
        }
    }
}

fn grouped(v: f64, decimals: usize, marks: i64) -> String {
    let (group, point) = match marks {
        1 => ("", "."),
        2 => (".", ","),
        3 => ("", ","),
        4 => ("'", "."),
        _ => (",", "."),
    };
    let text = format!("{v:.decimals$}");
    let (whole, part) = text.split_once('.').unwrap_or((&text, ""));
    let mut out = String::new();
    for (i, c) in whole.chars().enumerate() {
        if i > 0 && (whole.len() - i) % 3 == 0 {
            out.push_str(group);
        }
        out.push(c);
    }
    if !part.is_empty() {
        out.push_str(point);
        out.push_str(part);
    }
    out
}

const MONTHS: [&str; 12] = [
    "January", "February", "March", "April", "May", "June", "July", "August", "September", "October", "November", "December",
];
const DAYS: [&str; 7] = ["Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"];

/// A date and a time of day.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
struct When {
    year: i64,
    month: i64,
    day: i64,
    hour: i64,
    minute: i64,
    second: i64,
}

impl When {
    /// Reads what a person typed, the numbers in the order `pattern` has them; a month can be a word, and a year of
    /// four digits is one wherever it stands.
    fn read(text: &str, pattern: &str) -> Option<Self> {
        let lower = text.to_lowercase();
        let mut numbers: Vec<(i64, usize)> = Vec::new();
        let mut month_word = None;
        let mut half = None;
        let mut word = String::new();
        let mut digits = String::new();
        for c in lower.chars().chain([' ']) {
            let c = if ('०'..='९').contains(&c) { char::from_digit(u32::from(c) - 0x966, 10).unwrap_or('0') } else { c };
            if c.is_ascii_digit() {
                digits.push(c);
            } else if !digits.is_empty() {
                numbers.push((digits.parse().ok()?, digits.len()));
                digits.clear();
            }
            if c.is_alphabetic() {
                word.push(c);
            } else if !word.is_empty() {
                match word.as_str() {
                    "am" | "a" => half = Some(0),
                    "pm" | "p" => half = Some(12),
                    w if w.len() >= 3 && w.is_ascii() => {
                        month_word = MONTHS.iter().position(|m| m.to_lowercase().starts_with(w)).or(month_word);
                    }
                    _ => {}
                }
                word.clear();
            }
        }
        let mut out = Self { year: 2000, month: 1, day: 1, hour: 0, minute: 0, second: 0 };
        let mut wants: Vec<char> = Vec::new();
        for c in pattern.chars() {
            let c = if c == 'h' { 'H' } else { c };
            if matches!(c, 'y' | 'm' | 'd' | 'H' | 'M' | 's') && !wants.contains(&c) {
                wants.push(c);
            }
        }
        if let Some(m) = month_word {
            out.month = i64::try_from(m).ok()? + 1;
            wants.retain(|c| *c != 'm');
        }
        // "2026-12-25" in a field that shows the day first: a year in front turns the order round.
        if numbers.first().is_some_and(|(_, n)| *n == 4) && wants.first() != Some(&'y') && wants.contains(&'y') {
            let (mut date, time): (Vec<char>, Vec<char>) = wants.iter().partition(|c| matches!(c, 'y' | 'm' | 'd'));
            date.sort_by_key(|c| "ymd".find(*c));
            wants = date.into_iter().chain(time).collect();
        }
        if numbers.len() > wants.len() || numbers.is_empty() {
            return None;
        }
        // Without the seconds, or without the year, the rest still counts.
        if numbers.len() < wants.len() && !(wants.last() == Some(&'s') && numbers.len() + 1 == wants.len()) {
            return None;
        }
        for (want, (v, len)) in wants.iter().zip(numbers) {
            match want {
                'y' => out.year = if len <= 2 { v + if v < 50 { 2000 } else { 1900 } } else { v },
                'm' => out.month = v,
                'd' => out.day = v,
                'H' => out.hour = v,
                'M' => out.minute = v,
                _ => out.second = v,
            }
        }
        if let Some(half) = half {
            out.hour = out.hour % 12 + half;
        }
        let leap = out.year % 4 == 0 && (out.year % 100 != 0 || out.year % 400 == 0);
        let days = match out.month {
            2 => 28 + i64::from(leap),
            4 | 6 | 9 | 11 => 30,
            1..=12 => 31,
            _ => return None,
        };
        ((1..=days).contains(&out.day) && (0..24).contains(&out.hour) && (0..60).contains(&out.minute) && (0..60).contains(&out.second))
            .then_some(out)
    }

    fn weekday(&self) -> usize {
        // Zeller, for the Gregorian calendar; 0 is Sunday.
        let (m, y) = if self.month < 3 { (self.month + 12, self.year - 1) } else { (self.month, self.year) };
        let h = (self.day + 13 * (m + 1) / 5 + y + y / 4 - y / 100 + y / 400).rem_euclid(7);
        usize::try_from((h + 6) % 7).unwrap_or(0)
    }

    fn show(&self, pattern: &str) -> String {
        let month = MONTHS[usize::try_from(self.month - 1).unwrap_or(0).min(11)];
        let day = DAYS[self.weekday()];
        let twelve = if self.hour % 12 == 0 { 12 } else { self.hour % 12 };
        let chars: Vec<char> = pattern.chars().collect();
        let mut out = String::new();
        let mut i = 0;
        while i < chars.len() {
            let c = chars[i];
            let n = chars[i..].iter().take_while(|x| **x == c).count();
            match (c, n) {
                ('y', 1..=2) => out.push_str(&format!("{:02}", self.year.rem_euclid(100))),
                ('y', _) => out.push_str(&format!("{:04}", self.year)),
                ('m', 1) => out.push_str(&self.month.to_string()),
                ('m', 2) => out.push_str(&format!("{:02}", self.month)),
                ('m', 3) => out.push_str(&month[..3]),
                ('m', _) => out.push_str(month),
                ('d', 1) => out.push_str(&self.day.to_string()),
                ('d', 2) => out.push_str(&format!("{:02}", self.day)),
                ('d', 3) => out.push_str(&day[..3]),
                ('d', _) => out.push_str(day),
                ('H', 1) => out.push_str(&self.hour.to_string()),
                ('H', _) => out.push_str(&format!("{:02}", self.hour)),
                ('h', 1) => out.push_str(&twelve.to_string()),
                ('h', _) => out.push_str(&format!("{twelve:02}")),
                ('M', 1) => out.push_str(&self.minute.to_string()),
                ('M', _) => out.push_str(&format!("{:02}", self.minute)),
                ('s', 1) => out.push_str(&self.second.to_string()),
                ('s', _) => out.push_str(&format!("{:02}", self.second)),
                ('t', 1) => out.push(if self.hour < 12 { 'a' } else { 'p' }),
                ('t', _) => out.push_str(if self.hour < 12 { "am" } else { "pm" }),
                ('\\', _) => {
                    if let Some(next) = chars.get(i + 1) {
                        out.push(*next);
                    }
                    i += 2;
                    continue;
                }
                _ => out.extend(std::iter::repeat_n(c, n)),
            }
            i += n;
        }
        out
    }
}

/// The values a field takes.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct Range {
    from: Option<f64>,
    to: Option<f64>,
}

impl Range {
    #[must_use]
    pub fn read(script: &str) -> Option<Self> {
        let a = call(script, "AFRange_Validate")?;
        let side = |on: usize, v: usize| match (a.get(on), a.get(v)) {
            (Some(on), Some(Arg::Number(v))) if on.int() != 0 => Some(*v),
            _ => None,
        };
        Some(Self { from: side(0, 1), to: side(2, 3) })
    }

    #[must_use]
    pub fn allows(&self, text: &str) -> bool {
        let Some(v) = parse_number(text) else { return true };
        self.from.is_none_or(|from| v >= from) && self.to.is_none_or(|to| v <= to)
    }
}

/// How a field is worked out from others.
#[derive(Clone, Debug, PartialEq)]
pub enum Calculation {
    Of(&'static str, Vec<String>),
    Formula(Expr),
}

#[derive(Clone, Debug, PartialEq)]
pub enum Expr {
    Number(f64),
    Field(String),
    Both(char, Box<Self>, Box<Self>),
}

impl Calculation {
    #[must_use]
    pub fn read(script: &str) -> Option<Self> {
        if let Some(a) = call(script, "AFSimple_Calculate") {
            let Some(Arg::Text(how)) = a.first() else { return None };
            let how = ["SUM", "PRD", "AVG", "MIN", "MAX"].into_iter().find(|h| h == how)?;
            let names = match a.get(1)? {
                Arg::Text(t) => t.split(',').map(|n| n.trim().to_owned()).collect(),
                Arg::List(items) => items.iter().filter_map(|i| if let Arg::Text(t) = i { Some(t.clone()) } else { None }).collect(),
                _ => return None,
            };
            return Some(Self::Of(how, names));
        }
        // "Simplified field notation": the formula itself is in a comment.
        if let Some((_, rest)) = script.split_once("BVCALC")
            && let Some((formula, _)) = rest.split_once("EVCALC")
        {
            return Formula::new(formula, true).whole().map(Self::Formula);
        }
        statements(script).map(Self::Formula)
    }

    /// `values` gives what the fields under a name hold.
    #[must_use]
    pub fn result(&self, values: &dyn Fn(&str) -> Vec<f64>) -> f64 {
        let v = match self {
            Self::Of(how, names) => {
                let all: Vec<f64> = names.iter().flat_map(|n| values(n)).collect();
                match *how {
                    "PRD" => all.iter().product(),
                    "AVG" if !all.is_empty() => all.iter().sum::<f64>() / all.len() as f64,
                    "MIN" => all.iter().copied().reduce(f64::min).unwrap_or(0.0),
                    "MAX" => all.iter().copied().reduce(f64::max).unwrap_or(0.0),
                    _ => all.iter().sum(),
                }
            }
            Self::Formula(e) => e.value(values),
        };
        // Without this 0.1 + 0.2 shows its last digits.
        if v.is_finite() { (v * 1e8).round() / 1e8 } else { 0.0 }
    }
}

impl Expr {
    fn value(&self, values: &dyn Fn(&str) -> Vec<f64>) -> f64 {
        match self {
            Self::Number(v) => *v,
            Self::Field(name) => values(name).first().copied().unwrap_or(0.0),
            Self::Both(op, a, b) => {
                let (a, b) = (a.value(values), b.value(values));
                match op {
                    '+' => a + b,
                    '-' => a - b,
                    '*' => a * b,
                    _ if b == 0.0 => 0.0,
                    _ => a / b,
                }
            }
        }
    }

    fn known(&self) -> bool {
        match self {
            Self::Number(_) => true,
            Self::Field(name) => !name.starts_with('\0'),
            Self::Both(_, a, b) => a.known() && b.known(),
        }
    }

    fn put(self, names: &[(String, Self)]) -> Self {
        match self {
            Self::Field(name) => names.iter().find(|(n, _)| *n == name).map_or(Self::Field(name), |(_, e)| e.clone()),
            Self::Both(op, a, b) => Self::Both(op, Box::new(a.put(names)), Box::new(b.put(names))),
            number => number,
        }
    }
}

/// `var a = this.getField("A").value; event.value = a * 2;`: only names, field values and arithmetic.
fn statements(script: &str) -> Option<Expr> {
    let mut code = String::new();
    for line in script.lines() {
        code.push_str(line.split("//").next().unwrap_or(line));
        code.push('\n');
    }
    let mut names: Vec<(String, Expr)> = Vec::new();
    let mut result = None;
    for statement in code.split([';', '\n']).map(str::trim).filter(|s| !s.is_empty()) {
        let (name, formula) = statement.split_once('=')?;
        let name = name.trim().trim_start_matches("var ").trim();
        let value = Formula::new(formula, false).whole()?.put(&names);
        if name == "event.value" {
            result = Some(value);
        } else if name.chars().all(|c| c.is_alphanumeric() || c == '_') {
            names.push((format!("\0{name}"), value));
        } else {
            return None;
        }
    }
    result.filter(Expr::known)
}

struct Formula<'a> {
    text: &'a str,
    at: usize,
    /// Bare words are field names ("simplified field notation"); otherwise they are variables.
    fields: bool,
    depth: usize,
}

impl<'a> Formula<'a> {
    const fn new(text: &'a str, fields: bool) -> Self {
        Self { text, at: 0, fields, depth: 0 }
    }

    fn rest(&self) -> &'a str {
        &self.text[self.at..]
    }

    fn space(&mut self) {
        self.at = self.text.len() - self.rest().trim_start().len();
    }

    fn eat(&mut self, what: &str) -> bool {
        self.space();
        let found = self.rest().starts_with(what);
        if found {
            self.at += what.len();
        }
        found
    }

    fn whole(mut self) -> Option<Expr> {
        let e = self.sum()?;
        self.space();
        self.rest().is_empty().then_some(e)
    }

    fn sum(&mut self) -> Option<Expr> {
        self.depth += 1;
        if self.depth > 64 {
            return None;
        }
        let mut left = self.product()?;
        loop {
            let op = if self.eat("+") { '+' } else if self.eat("-") { '-' } else { break };
            left = Expr::Both(op, Box::new(left), Box::new(self.product()?));
        }
        self.depth -= 1;
        Some(left)
    }

    fn product(&mut self) -> Option<Expr> {
        let mut left = self.one()?;
        loop {
            let op = if self.eat("*") { '*' } else if self.eat("/") { '/' } else { break };
            left = Expr::Both(op, Box::new(left), Box::new(self.one()?));
        }
        Some(left)
    }

    fn one(&mut self) -> Option<Expr> {
        if self.eat("(") {
            let e = self.sum()?;
            return self.eat(")").then_some(e);
        }
        if self.eat("-") {
            self.depth += 1;
            if self.depth > 64 {
                return None;
            }
            let e = self.one()?;
            self.depth -= 1;
            return Some(Expr::Both('-', Box::new(Expr::Number(0.0)), Box::new(e)));
        }
        if !self.fields {
            for wrapper in ["Number(", "parseFloat("] {
                if self.eat(wrapper) {
                    let e = self.sum()?;
                    return self.eat(")").then_some(e);
                }
            }
            if self.eat("this.getField(") || self.eat("getField(") {
                self.space();
                let quote = self.rest().chars().next().filter(|c| matches!(c, '"' | '\''))?;
                self.at += 1;
                let name = self.rest().split(quote).next()?;
                self.at += name.len() + 1;
                return (self.eat(")") && self.eat(".value")).then(|| Expr::Field(name.to_owned()));
            }
        }
        self.space();
        let mut word = String::new();
        let mut chars = self.rest().chars();
        while let Some(c) = chars.next() {
            if c == '\\' && self.fields {
                let next = chars.next()?;
                word.push(next);
                self.at += 1 + next.len_utf8();
            } else if c.is_alphanumeric() || matches!(c, '_' | '.') || (self.fields && c == '#') {
                word.push(c);
                self.at += c.len_utf8();
            } else {
                break;
            }
        }
        if word.is_empty() {
            return None;
        }
        if let Ok(v) = word.parse::<f64>() {
            return Some(Expr::Number(v));
        }
        // A variable is marked: one that no statement gives a value makes the script one we do not know.
        Some(Expr::Field(if self.fields { word } else { format!("\0{word}") }))
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn number(script: &str, v: &str) -> (String, bool) {
        Format::read(script).unwrap().show(v)
    }

    #[test]
    fn numbers_as_people_type_them() {
        for (text, v) in [
            ("1,234.50", 1234.5), ("1.234,50", 1234.5), ("1 234", 1234.0), ("1,234", 1234.0), ("12,5", 12.5), ("(12)", -12.0),
            ("$ 0.5", 0.5), ("१२.५", 12.5), ("-3", -3.0), ("1,234,567", 1_234_567.0),
        ] {
            assert_eq!(parse_number(text), Some(v), "{text}");
        }
        assert_eq!(parse_number("abc"), None);
        assert_eq!(plain_number(-0.0), "0");
    }

    #[test]
    fn numbers_as_the_form_shows_them() {
        assert_eq!(number(r#"AFNumber_Format(2, 0, 0, 0, "$", true);"#, "1234.5"), ("$1,234.50".into(), false));
        assert_eq!(number(r#"AFNumber_Format(2, 2, 3, 0, " €", false);"#, "-1234.5"), ("(1.234,50 €)".into(), true));
        assert_eq!(number("AFPercent_Format(1, 0);", "0.125"), ("12.5%".into(), false));
        assert_eq!(number("AFSpecial_Format(2);", "9800000000"), ("(980) 000-0000".into(), false));
        assert_eq!(Format::read("app.alert('hi')"), None);
    }

    #[test]
    fn dates() {
        let take = |pattern: &str, text: &str| Format::Date(pattern.into()).take(text);
        assert_eq!(take("dd/mm/yyyy", "25 dec 2026").as_deref(), Some("25/12/2026"));
        assert_eq!(take("dd/mm/yyyy", "2026-12-25").as_deref(), Some("25/12/2026"));
        assert_eq!(take("mmmm d, yyyy", "12/25/26").as_deref(), Some("December 25, 2026"));
        assert_eq!(take("dddd", "25"), Some("Tuesday".into()));
        assert_eq!(take("h:MM tt", "3:05 pm").as_deref(), Some("3:05 pm"));
        assert_eq!(take("dd/mm/yyyy", "31/2/2026"), None);
        assert_eq!(take("dd/mm/yyyy", "soon"), None);
        assert_eq!(When { year: 2026, month: 12, day: 25, hour: 0, minute: 0, second: 0 }.weekday(), 5);
    }

    #[test]
    fn sums() {
        let values = |name: &str| match name {
            "a" => vec![2.0],
            "b" => vec![0.1, 0.2],
            "Unit price" => vec![10.0],
            _ => vec![],
        };
        let result = |script: &str| Calculation::read(script).map(|c| c.result(&values));
        assert_eq!(result(r#"AFSimple_Calculate("SUM", new Array ("a", "b"));"#), Some(2.3));
        assert_eq!(result(r#"AFSimple_Calculate("AVG", ["a", "b"]);"#), Some(0.766_666_67));
        assert_eq!(result(r#"AFSimple_Calculate("PRD", "a, Unit price");"#), Some(20.0));
        assert_eq!(result("/** BVCALC a * (Unit\\ price - 1) EVCALC **/ event.value = 0;"), Some(18.0));
        assert_eq!(
            result("var x = this.getField(\"a\").value; // two\nevent.value = x * Number(getField('Unit price').value) / 4"),
            Some(5.0)
        );
        assert_eq!(result("if (this.getField('a').value > 1) event.value = 3;"), None);
        assert_eq!(result("event.value = missing * 2"), None);
    }

    #[test]
    fn ranges() {
        let r = Range::read("AFRange_Validate(true, 1, true, 10);").unwrap();
        assert!(r.allows("10") && !r.allows("0") && !r.allows("11"));
    }
}
