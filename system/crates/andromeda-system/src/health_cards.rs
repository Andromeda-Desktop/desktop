//! One notification per health rule (`per` process, crash or unit): it names every program the rule is open for, and
//! posts again only for a program it has not named in a day.

use std::collections::{BTreeMap, HashMap};

const TOLD_MS: u64 = 24 * 60 * 60 * 1000;
/// Names written out before "and N more".
const NAMED: usize = 2;

#[derive(Default)]
struct Card {
    /// The last notification id, also after it closed, so the next post takes its place in the list. 0: none.
    note: u32,
    up: bool,
    /// Open episode -> the program's name.
    open: BTreeMap<u64, String>,
    told: HashMap<String, u64>,
}

#[derive(Default)]
pub struct HealthCards {
    cards: HashMap<String, Card>,
}

impl HealthCards {
    /// An episode of `rule` started for the program `name`. The names to post, newest first, or None when it was told.
    pub fn start(&mut self, rule: &str, episode: u64, name: &str, now_ms: u64) -> Option<Vec<String>> {
        let card = self.cards.entry(rule.to_owned()).or_default();
        card.told.retain(|_, at| now_ms.saturating_sub(*at) < TOLD_MS);
        card.open.insert(episode, name.to_owned());
        if card.told.contains_key(name) {
            return None;
        }
        card.told.insert(name.to_owned(), now_ms);
        let mut names: Vec<String> = Vec::new();
        for open in card.open.values().rev() {
            if !names.contains(open) {
                names.push(open.clone());
            }
        }
        Some(names)
    }

    /// The notification the next post of `rule` replaces; 0 for none.
    pub fn replaces(&self, rule: &str) -> u32 {
        self.cards.get(rule).map_or(0, |card| card.note)
    }

    pub fn posted(&mut self, rule: &str, note: u32) {
        let card = self.cards.entry(rule.to_owned()).or_default();
        card.note = note;
        card.up = true;
    }

    /// An episode ended: the notification to close when it was the last one of its rule.
    pub fn end(&mut self, episode: u64) -> Option<u32> {
        let card = self.cards.values_mut().find(|card| card.open.contains_key(&episode))?;
        card.open.remove(&episode);
        (card.open.is_empty() && std::mem::take(&mut card.up)).then_some(card.note)
    }
}

/// `Zen`, `Zen and foot`, `Zen, foot and 3 more`.
pub fn join(names: &[String]) -> String {
    match names {
        [] => String::new(),
        [one] => one.clone(),
        [one, two] => format!("{one} and {two}"),
        _ => format!("{} and {} more", names[..NAMED].join(", "), names.len() - NAMED),
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    const RULE: &str = "power.wakeups";

    #[test]
    fn forty_processes_of_one_browser_are_one_post() {
        let mut cards = HealthCards::default();
        let posts = (0..40).filter_map(|episode| cards.start(RULE, episode, "Zen", episode)).count();
        assert_eq!(posts, 1);
        cards.posted(RULE, 7);
        assert!((0..39).all(|episode| cards.end(episode).is_none()));
        assert_eq!(cards.end(39), Some(7));
    }

    #[test]
    fn a_program_that_comes_and_goes_is_told_once_a_day() {
        let mut cards = HealthCards::default();
        assert!(cards.start(RULE, 1, "Zen", 0).is_some());
        cards.posted(RULE, 7);
        cards.end(1);
        assert!(cards.start(RULE, 2, "Zen", TOLD_MS - 1).is_none());
        assert_eq!(cards.end(2), None, "its card closed already");
        assert!(cards.start(RULE, 3, "Zen", TOLD_MS).is_some());
        assert_eq!(cards.replaces(RULE), 7);
    }

    #[test]
    fn another_program_joins_the_card() {
        let mut cards = HealthCards::default();
        cards.start(RULE, 1, "Zen", 0);
        cards.posted(RULE, 7);
        cards.start(RULE, 2, "foot", 1);
        let names = cards.start(RULE, 3, "node", 2).unwrap_or_default();
        assert_eq!(join(&names), "node, foot and 1 more");
        assert_eq!(cards.replaces(RULE), 7);
        assert_eq!(cards.replaces("memory.leak"), 0);
    }
}
