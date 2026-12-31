//! What other people make of an app: Flathub's download counts, and the ratings and reviews of ODRS, the service that
//! GNOME runs for every desktop. Asked for one app at a time, when somebody opens its page, and kept for a day. Reading
//! tells neither service who asks, and nobody is asked before the person said yes to that. A service that does not answer is left alone for a while, and its part is missing.

use std::collections::HashMap;
use std::io::Read;
use std::path::{Path, PathBuf};
use std::sync::{Mutex, OnceLock, PoisonError};
use std::time::{Duration, Instant, SystemTime};
use std::{env, fs};

use andromeda_rt::proxy;
use anyhow::{Context, Result, bail};
use libflatpak::glib::{KeyFile, KeyFileFlags};
use serde_json::{Value, json};

use crate::flatpak::Failure;
use crate::{pictures, updates, web};

const FRESH: Duration = Duration::from_secs(24 * 60 * 60);
const TIMEOUT: Duration = Duration::from_secs(15);
/// How long a service that failed is left alone.
const PAUSE: Duration = Duration::from_secs(10 * 60);
const MAX_ANSWER: u64 = 8 * 1024 * 1024;
/// How many reviews a page gets.
const SHOWN: usize = 60;
/// A review this unpopular helps nobody.
const DISLIKED: i64 = -5;
const STARS: [&str; 5] = ["star1", "star2", "star3", "star4", "star5"];

pub const TITLE: std::ops::RangeInclusive<usize> = 3..=70;
pub const TEXT: std::ops::RangeInclusive<usize> = 15..=3000;
pub const NAME: std::ops::RangeInclusive<usize> = 1..=40;

#[derive(Clone, Copy, PartialEq, Eq, Hash)]
enum Service {
    Flathub,
    Odrs,
}

impl Service {
    fn address(self) -> String {
        // The tests bring their own servers, on this computer only.
        let test = env::var("ANDROMEDA_STORE_OPINIONS").ok().filter(|a| a.starts_with("http://127.0.0.1:"));
        match (self, test) {
            (Self::Flathub, None) => "https://flathub.org/api/v2/stats".to_owned(),
            (Self::Odrs, None) => "https://odrs.gnome.org/1.0/reviews/api".to_owned(),
            (Self::Flathub, Some(test)) => format!("{test}/stats"),
            (Self::Odrs, Some(test)) => format!("{test}/odrs"),
        }
    }
}

fn agent() -> &'static ureq::Agent {
    static AGENT: OnceLock<ureq::Agent> = OnceLock::new();
    AGENT.get_or_init(|| web::agent(TIMEOUT, 0))
}

fn body(answer: ureq::http::Response<ureq::Body>) -> Result<Value> {
    let mut answer = answer;
    let text = answer.body_mut().with_config().limit(MAX_ANSWER).read_to_string()?;
    Ok(serde_json::from_str(&text)?)
}

/// Asks a service, unless it failed a moment ago.
fn get(service: Service, path: &str) -> Result<Value> {
    static FAILED: Mutex<Option<HashMap<Service, Instant>>> = Mutex::new(None);
    let failed = || FAILED.lock().unwrap_or_else(PoisonError::into_inner);
    if failed().as_ref().and_then(|all| all.get(&service)).is_some_and(|at| at.elapsed() < PAUSE) {
        return Err(Failure::error("network", "the service did not answer a moment ago"));
    }
    let address = format!("{}/{path}", service.address());
    let get = proxy::follow(agent().get(&address)).and_then(ureq::RequestBuilder::call);
    let answer = get.map_err(anyhow::Error::from).and_then(body);
    if answer.is_err() {
        failed().get_or_insert_default().insert(service, Instant::now());
    }
    answer.context(address)
}

fn post(path: &str, message: &Value) -> Result<Value> {
    let address = format!("{}/{path}", Service::Odrs.address());
    let post = proxy::follow(agent().post(&address).content_type("application/json"));
    let answer = post.and_then(|post| post.send(message.to_string()));
    answer.map_err(anyhow::Error::from).and_then(body).context(address)
}

/// ~/.cache/andromeda/store/opinions
pub fn folder() -> PathBuf {
    pictures::folder().join("opinions")
}

/// The answer kept in `folder` under `name`, or a new one from `ask`. The old ones go on the way. An answer that `ask`
/// cannot read is not kept: the service may be itself again a minute later.
fn kept(folder: &Path, name: &str, ask: impl FnOnce() -> Result<Value>) -> Result<Value> {
    let file = folder.join(name);
    let fresh = |file: &Path| {
        let changed = fs::metadata(file).and_then(|meta| meta.modified()).ok();
        changed.and_then(|at| SystemTime::now().duration_since(at).ok()).is_some_and(|age| age < FRESH)
    };
    if fresh(&file)
        && let Some(value) = fs::read(&file).ok().and_then(|bytes| serde_json::from_slice(&bytes).ok())
    {
        return Ok(value);
    }
    let value = ask()?;
    fs::create_dir_all(folder).with_context(|| folder.display().to_string())?;
    for old in fs::read_dir(folder)?.flatten().map(|entry| entry.path()).filter(|old| !fresh(old)) {
        let _ = fs::remove_file(old);
    }
    let mut new = tempfile::NamedTempFile::new_in(folder)?;
    std::io::Write::write_all(&mut new, value.to_string().as_bytes())?;
    new.persist(&file)?;
    Ok(value)
}

fn count(answer: &Value, key: &str) -> Result<u64> {
    answer[key].as_u64().with_context(|| format!("the answer has no number for {key}"))
}

/// (downloads in the last month, downloads in all). Blocking.
pub fn downloads(folder: &Path, id: &str) -> Result<(u64, u64)> {
    let value = kept(folder, &format!("{id}.downloads"), || {
        let all = get(Service::Flathub, id)?;
        // The counts by day and country are most of the answer, and nobody sees them.
        Ok(json!({"month": count(&all, "installs_last_month")?, "all": count(&all, "installs_total")?}))
    })?;
    Ok((count(&value, "month")?, count(&value, "all")?))
}

#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Review {
    /// 1 to 5.
    pub stars: u32,
    pub title: String,
    pub text: String,
    pub name: String,
    pub version: String,
    /// Unix seconds.
    pub at: i64,
    /// The person at this computer wrote it here.
    pub mine: bool,
}

/// How many people gave 1, 2, 3, 4 and 5 stars, and what some of them wrote: the person's own first, then the ones in
/// `languages`, then English, the newest first. Blocking.
pub fn reviews(folder: &Path, own: &Path, id: &str, languages: &[String]) -> Result<([u64; 5], Vec<Review>)> {
    let ratings = kept(folder, &format!("{id}.ratings"), || {
        let answer = get(Service::Odrs, &format!("ratings/{id}"))?;
        // An app nobody rated gets an empty list. Anything else without the five numbers is not an answer.
        if answer.as_array().is_none_or(|all| !all.is_empty()) {
            STARS.iter().try_for_each(|star| count(&answer, star).map(drop))?;
        }
        Ok(answer)
    })?;
    let stars = STARS.map(|star| ratings[star].as_u64().unwrap_or(0));
    let mine = Own::open(own).get(id);
    if stars.iter().sum::<u64>() == 0 && mine.is_none() {
        return Ok((stars, Vec::new()));
    }
    let written = kept(folder, &format!("{id}.reviews"), || {
        let answer = get(Service::Odrs, &format!("app/{id}"))?;
        if answer.is_array() { Ok(answer) } else { bail!("the answer is not a list of reviews") }
    })?;
    Ok((stars, chosen(&written, mine, languages)))
}

/// One line of plain text, or several for `lines`. What strangers write can hold anything.
fn plain(value: &Value, most: usize, lines: bool) -> String {
    let text = value.as_str().unwrap_or("").trim();
    let good = |c: &char| !c.is_control() || (lines && *c == '\n');
    text.replace("\r\n", "\n").chars().filter(good).take(most).collect()
}

fn chosen(all: &Value, mine: Option<(String, Review)>, languages: &[String]) -> Vec<Review> {
    let short = |locale: &str| locale.split(['_', '-', '.', '@']).next().unwrap_or("").to_lowercase();
    let spoken: Vec<String> = languages.iter().map(|l| short(l)).collect();
    let hash = mine.as_ref().map_or("", |(hash, _)| hash.as_str());
    let mut rows: Vec<(usize, Review)> = Vec::new();
    for row in all.as_array().into_iter().flatten() {
        let count = |key: &str| row[key].as_i64().unwrap_or(0);
        let own = !hash.is_empty() && row["user_hash"].as_str() == Some(hash);
        let review = Review {
            stars: u32::try_from((count("rating") + 10) / 20).unwrap_or(0).min(5),
            title: plain(&row["summary"], *TITLE.end(), false),
            text: plain(&row["description"], *TEXT.end(), true),
            name: plain(&row["user_display"], *NAME.end(), false),
            version: plain(&row["version"], 40, false),
            // Whole seconds are enough; the service sends a fraction.
            #[expect(clippy::cast_possible_truncation, reason = "a date far below the limit")]
            at: row["date_created"].as_f64().unwrap_or(0.0) as i64,
            mine: own,
        };
        let language = short(row["locale"].as_str().unwrap_or(""));
        let place = if own {
            0
        } else if spoken.contains(&language) {
            1
        } else if language == "en" {
            2
        } else {
            continue;
        };
        let hidden = count("reported") > 1 || count("karma_up") - count("karma_down").abs() < DISLIKED;
        if own || (review.stars > 0 && !(review.title.is_empty() && review.text.is_empty()) && !hidden) {
            rows.push((place, review));
        }
    }
    // The service can take a while until it shows a new one.
    if let Some((_, review)) = mine
        && !rows.iter().any(|(_, r)| r.mine)
    {
        rows.push((0, review));
    }
    rows.sort_by_key(|(place, review)| (*place, std::cmp::Reverse(review.at)));
    rows.into_iter().map(|(_, review)| review).take(SHOWN).collect()
}

/// Whether the person let the store ask the two services: None until they answered.
pub fn allowed() -> Result<Option<bool>> {
    let file = updates::Notes::file()?.with_file_name("opinions");
    match fs::read_to_string(&file) {
        Ok(answer) => Ok(Some(answer.trim() == "yes")),
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => Ok(None),
        Err(e) => Err(e).with_context(|| file.display().to_string()),
    }
}

pub fn allow(yes: bool) -> Result<()> {
    let file = updates::Notes::file()?.with_file_name("opinions");
    fs::create_dir_all(file.parent().context("no folder")?)?;
    fs::write(&file, if yes { "yes" } else { "no" }).with_context(|| file.display().to_string())
}

/// Before anything asks one of the services.
pub fn check_allowed() -> Result<()> {
    if allowed()? == Some(true) { Ok(()) } else { Err(Failure::error("not-allowed", "nobody said yes to asking")) }
}

/// The reviews that were written here. Each has an identity of its own, made up for that one review, so the service
/// cannot tell that two of them come from one person. It takes the identity to take a review back.
pub struct Own {
    file: PathBuf,
    notes: KeyFile,
}

impl Own {
    pub fn file() -> Result<PathBuf> {
        Ok(updates::Notes::file()?.with_file_name("reviews"))
    }

    pub fn open(file: &Path) -> Self {
        let notes = KeyFile::new();
        if file.exists()
            && let Err(e) = notes.load_from_file(file, KeyFileFlags::NONE)
        {
            log::warn!("{}: {e}", file.display());
        }
        Self { file: file.to_owned(), notes }
    }

    fn get(&self, id: &str) -> Option<(String, Review)> {
        let text = |key: &str| self.notes.string(id, key).map(Into::into).unwrap_or_default();
        let review = Review {
            stars: u32::try_from(self.notes.integer(id, "stars").ok()?).ok()?,
            title: text("title"),
            text: text("text"),
            name: text("name"),
            version: text("version"),
            at: self.notes.int64(id, "at").unwrap_or(0),
            mine: true,
        };
        Some((text("identity"), review))
    }

    fn save(&self) -> Result<()> {
        let dir = self.file.parent().context("no folder")?;
        fs::create_dir_all(dir).with_context(|| dir.display().to_string())?;
        // Readable by this user alone, as every temporary file.
        let mut new = tempfile::NamedTempFile::new_in(dir)?;
        std::io::Write::write_all(&mut new, self.notes.to_data().as_bytes())?;
        new.persist(&self.file).with_context(|| self.file.display().to_string())?;
        Ok(())
    }
}

fn new_identity() -> Result<String> {
    let mut bytes = [0_u8; 20];
    fs::File::open("/dev/urandom")?.read_exact(&mut bytes)?;
    Ok(bytes.iter().fold(String::new(), |all, byte| format!("{all}{byte:02x}")))
}

fn forget(folder: &Path, id: &str) {
    for part in ["ratings", "reviews"] {
        let _ = fs::remove_file(folder.join(format!("{id}.{part}")));
    }
}

fn succeeded(answer: &Value) -> Result<()> {
    if answer["success"].as_bool() == Some(true) {
        return Ok(());
    }
    Err(Failure::error("other", answer["msg"].as_str().unwrap_or("the service refused it").to_owned()))
}

/// The key the service gives an identity for one app; without it nothing is written.
fn key(message: &Value) -> Result<String> {
    let answer = post("fetch", message)?;
    Ok(answer[0]["user_skey"].as_str().context("the service gave no key")?.to_owned())
}

/// Publishes a review, for everybody to read. Blocking.
pub fn write(folder: &Path, own: &Path, id: &str, review: &Review, locale: &str, distribution: &str) -> Result<()> {
    let fits = |text: &str, range: &std::ops::RangeInclusive<usize>| range.contains(&text.trim().chars().count());
    if !(1..=5).contains(&review.stars) || !fits(&review.title, &TITLE) || !fits(&review.text, &TEXT) {
        bail!("the review is too short or too long");
    }
    if !fits(&review.name, &NAME) {
        bail!("the review has no name");
    }
    let notes = Own::open(own);
    if notes.get(id).is_some() {
        bail!("{id} has a review from here already");
    }
    let identity = new_identity()?;
    let mut message = json!({
        "user_hash": identity, "app_id": id, "locale": locale, "distro": distribution, "version": review.version,
        "limit": 1,
    });
    let key = key(&message)?;
    // Written down first: when the answer gets lost, the review can still be taken back.
    let set = |name: &str, value: &str| notes.notes.set_string(id, name, value);
    set("identity", &identity);
    set("title", review.title.trim());
    set("text", review.text.trim());
    set("name", review.name.trim());
    set("version", &review.version);
    notes.notes.set_integer(id, "stars", i32::try_from(review.stars)?);
    notes.notes.set_int64(id, "at", review.at);
    notes.save()?;
    let fields = message.as_object_mut().context("no message")?;
    fields.remove("limit");
    fields.extend([
        ("user_skey".to_owned(), key.into()),
        ("user_display".to_owned(), review.name.trim().into()),
        ("summary".to_owned(), review.title.trim().into()),
        ("description".to_owned(), review.text.trim().into()),
        ("rating".to_owned(), (review.stars * 20).into()),
    ]);
    let answer = post("submit", &message)?;
    if let Err(e) = succeeded(&answer) {
        // The service said no, so there is nothing to take back.
        let _ = notes.notes.remove_group(id);
        notes.save()?;
        return Err(e);
    }
    forget(folder, id);
    Ok(())
}

/// Takes the review of `id` that was written here off the service. Blocking.
pub fn take_back(folder: &Path, own: &Path, id: &str, locale: &str, distribution: &str) -> Result<()> {
    let notes = Own::open(own);
    let (identity, review) = notes.get(id).context("no review was written here")?;
    let message = json!({
        "user_hash": identity, "app_id": id, "locale": locale, "distro": distribution, "version": review.version,
        "limit": 0,
    });
    let key = key(&message)?;
    let all = get(Service::Odrs, &format!("app/{id}"))?;
    let here = |row: &&Value| row["user_hash"].as_str() == Some(identity.as_str());
    // One the service does not have needs no removal there.
    if let Some(number) = all.as_array().into_iter().flatten().find(here).and_then(|row| row["review_id"].as_i64()) {
        succeeded(&post(
            "remove",
            &json!({"user_hash": identity, "user_skey": key, "app_id": id, "review_id": number}),
        )?)?;
    }
    let _ = notes.notes.remove_group(id);
    notes.save()?;
    forget(folder, id);
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    fn row(locale: &str, title: &str, at: f64) -> Value {
        json!({"locale": locale, "rating": 80, "summary": title, "description": "Works.", "user_display": "A",
               "version": "1", "date_created": at, "karma_up": 0, "karma_down": 0, "reported": 0, "user_hash": title})
    }

    fn titles(all: &Value, mine: Option<(String, Review)>, languages: &[&str]) -> Vec<String> {
        let languages: Vec<String> = languages.iter().map(ToString::to_string).collect();
        chosen(all, mine, &languages).into_iter().map(|r| r.title).collect()
    }

    #[test]
    fn reviews_come_in_a_language_the_person_reads() {
        let all = json!([
            row("de_DE", "Alt", 10.5),
            row("en_US", "Good", 30.0),
            row("fr", "Bien", 50.0),
            row("de", "Neu", 20.0)
        ]);
        assert_eq!(titles(&all, None, &["de_AT", "de"]), ["Neu", "Alt", "Good"]);
        assert_eq!(titles(&all, None, &[]), ["Good"]);
        let mine = Review { title: "Mine".to_owned(), mine: true, ..Review::default() };
        assert_eq!(
            titles(&all, Some(("0f".to_owned(), mine.clone())), &["en"]),
            ["Mine", "Good"],
            "not shown there yet"
        );
        assert_eq!(titles(&all, Some(("Bien".to_owned(), mine)), &["en"]), ["Bien", "Good"], "the service has it");
        assert!(titles(&json!({"msg": "no"}), None, &["en"]).is_empty());
    }

    #[test]
    fn what_strangers_write_is_plain_text_and_the_worst_stays_out() {
        let mut odd = row("en", " A\u{1b}[31m\tb\nc ", 1.0);
        odd["description"] = "one\r\ntwo\u{7}".into();
        odd["rating"] = 100.into();
        let review = chosen(&json!([odd]), None, &[]).remove(0);
        assert_eq!((review.title.as_str(), review.text.as_str(), review.stars), ("A[31mbc", "one\ntwo", 5));
        let changed = |key: &str, value: i64| {
            let mut row = row("en", "x", 1.0);
            row[key] = value.into();
            json!([row])
        };
        assert!(titles(&changed("reported", 2), None, &[]).is_empty());
        assert!(titles(&changed("karma_down", 6), None, &[]).is_empty());
        assert!(titles(&changed("karma_down", -6), None, &[]).is_empty(), "some answers count down");
        assert!(titles(&changed("rating", 0), None, &[]).is_empty());
        assert_eq!(chosen(&changed("rating", 20), None, &[])[0].stars, 1);
    }

    #[test]
    fn identities_have_nothing_in_common() -> Result<()> {
        let (one, two) = (new_identity()?, new_identity()?);
        assert!(one.len() == 40 && one.bytes().all(|b| b.is_ascii_hexdigit()) && one != two);
        Ok(())
    }
}
