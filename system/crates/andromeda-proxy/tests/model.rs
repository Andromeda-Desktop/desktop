//! Random runs of every writer of the hub (edits, passwords, network changes, setup files that break, proxies that
//! ask, late results, restarts) against what must hold after each step.

#![allow(clippy::unwrap_used)]

mod common;

use std::collections::HashMap;
use std::path::Path;

use andromeda_proxy::dial::Demand;
use andromeda_proxy::hub::{Fields, Hub, Listed, Ticket};
use andromeda_proxy::keyring::Secret;
use andromeda_proxy::list::{self, Kind, Loaded};
use andromeda_proxy::route::{Choice, HostPort};
use andromeda_proxy::state::{Reason, State};
use andromeda_proxy::{list::Entry, route};
use common::*;

struct Random(u64);

impl Random {
    fn below(&mut self, count: usize) -> usize {
        self.0 ^= self.0 << 13;
        self.0 ^= self.0 >> 7;
        self.0 ^= self.0 << 17;
        usize::try_from(self.0 % count as u64).unwrap()
    }

    fn pick<T: Clone>(&mut self, items: &[T]) -> T {
        items[self.below(items.len())].clone()
    }
}

fn networks(random: &mut Random) -> Vec<String> {
    let all: [&[&str]; 5] = [&[], &["a"], &["b"], &["a", "b"], &["c"]];
    random.pick(&all).iter().map(|&n| n.to_owned()).collect()
}

/// What the user gave: each proxy's password, and the hosts it was given to.
#[derive(Default)]
struct Given {
    passwords: HashMap<String, String>,
    hosts: HashMap<String, Vec<String>>,
}

impl Given {
    fn forget(&mut self, id: &str) {
        self.passwords.remove(id);
        self.hosts.remove(id);
    }

    fn hosts(&self, id: &str) -> Vec<String> {
        self.hosts.get(id).cloned().unwrap_or_default()
    }
}

fn holds(hub: &Hub, at: &[String], secrets: &Memory, given: &Given, dir: &Path) {
    let proxies = hub.proxies();
    let entries: Vec<Entry> = proxies.iter().map(|proxy| proxy.entry.clone()).collect();
    let chosen = route::in_use(&entries, at);
    for (index, Listed { entry, state, asks }) in proxies.iter().enumerate() {
        match state {
            State::Off => assert!(!entry.on),
            State::Waiting => assert!(entry.on && chosen != Some(index)),
            State::InUse | State::Failing(_) => assert!(entry.on && chosen == Some(index)),
        }
        assert_eq!(entry.signs_in, given.hosts(&entry.id), "who may get the password");
        assert!(entry.signs_in.is_empty() || given.passwords.contains_key(&entry.id));
        if let Some(asks) = asks {
            assert!(entry.kind == Kind::Setup && !entry.signs_in.contains(asks), "{asks}");
        }
    }
    let stored = Loaded { entries: entries.clone(), problem: None, moved: None };
    assert_eq!(list::load(dir).unwrap(), stored, "the file is the list");
    let file = std::fs::read_to_string(dir.join("list.json")).unwrap_or_default();
    assert!(!file.contains("pw-"), "a password in the list file");
    assert_eq!(*secrets.items.lock().unwrap(), given.passwords, "the keyring holds the passwords of the list");
    assert!(given.passwords.keys().all(|id| entries.iter().any(|e| e.id == *id && e.kind != Kind::Direct)));
}

// One arm for each writer, next to what it gives the user.
#[allow(clippy::too_many_lines)]
async fn run(seed: u64) {
    let dir = tempfile::tempdir().unwrap();
    let names = ["asked", "other"];
    let file = |name: &str| dir.path().join(format!("{name}.pac"));
    let script = |name: &str| {
        let at = format!("{name}.example:1");
        format!("function FindProxyForURL() {{ return 'PROXY {at}; HTTPS {at}; SOCKS5 {at}'; }}")
    };
    let files: Vec<String> = names
        .iter()
        .map(|name| {
            std::fs::write(file(name), script(name)).unwrap();
            format!("file://{}", file(name).display())
        })
        .collect();
    let secrets = Memory::default();
    let options = Options::default();
    let mut hub = hub(dir.path(), secrets.clone(), 1, &options);
    let mut given = Given::default();
    let mut at: Vec<String> = Vec::new();
    let mut tickets: Vec<(Ticket, Choice)> = Vec::new();
    let mut random = Random(seed);
    for step in 0..60 {
        let proxies = hub.proxies();
        let (entry, asks) = if proxies.is_empty() {
            (None, None)
        } else {
            let proxy = &proxies[random.below(proxies.len())];
            (Some(proxy.entry.clone()), proxy.asks.clone())
        };
        let count = proxies.len();
        let password = format!("pw-{seed}-{step}");
        match (random.below(11), entry) {
            (0, _) if count < 4 => {
                let kind = random.pick(&[Kind::Http, Kind::Socks5, Kind::Direct, Kind::Setup]);
                let signed = matches!(kind, Kind::Http | Kind::Socks5) && random.below(2) == 0;
                let host = format!("proxy{step}:1");
                let address = match kind {
                    Kind::Direct => None,
                    Kind::Setup => Some(files[random.below(2)].clone()),
                    Kind::Http | Kind::Https | Kind::Socks5 if signed => Some(format!("u:{password}@{host}")),
                    Kind::Http | Kind::Https | Kind::Socks5 => Some(host.clone()),
                };
                let fields = Fields {
                    name: Some("p".into()),
                    address: address.map(Secret::new),
                    kind: Some(kind),
                    networks: Some(networks(&mut random)),
                    on: Some(random.below(3) > 0),
                    ..Fields::default()
                };
                let id = hub.add(fields).await.unwrap();
                if signed {
                    given.passwords.insert(id.clone(), password);
                    given.hosts.insert(id, vec![format!("{}://{host}", kind.name())]);
                }
            }
            (1, Some(entry)) => {
                let fields = Fields { networks: Some(networks(&mut random)), ..Fields::default() };
                hub.change(&entry.id, fields).await.unwrap();
            }
            (2, Some(entry)) => {
                hub.remove(&entry.id).await.unwrap();
                given.forget(&entry.id);
            }
            (3, Some(entry)) => hub.switch(&entry.id, random.below(2) == 0).await.unwrap(),
            (4, Some(entry)) => {
                let value = if random.below(3) == 0 { String::new() } else { password.clone() };
                let shown = match entry.kind {
                    _ if value.is_empty() => String::new(),
                    Kind::Setup => asks.clone().unwrap_or_default(),
                    Kind::Http | Kind::Https | Kind::Socks5 | Kind::Direct => entry.address.clone(),
                };
                let stale = random.below(4) == 0;
                let host = if stale { "stale.example:1".into() } else { shown };
                let saved = hub.set_password(&entry.id, "u", Secret::new(value.clone()), &host).await;
                assert_eq!(saved.is_ok(), !stale && entry.kind != Kind::Direct, "seed {seed} step {step}");
                if saved.is_ok() {
                    if value.is_empty() {
                        given.forget(&entry.id);
                    } else {
                        given.passwords.insert(entry.id.clone(), value);
                        let hosts = given.hosts.entry(entry.id).or_default();
                        match entry.kind {
                            Kind::Setup => hosts.extend(asks.filter(|asked| !hosts.contains(asked))),
                            Kind::Http | Kind::Https | Kind::Socks5 => {
                                *hosts = vec![format!("{}://{}", entry.kind.name(), entry.address)];
                            }
                            Kind::Direct => panic!("going direct took a password"),
                        }
                    }
                }
            }
            (5, _) => {
                at = networks(&mut random);
                hub.set_networks(at.clone());
            }
            (6, _) => {
                let in_use = || hub.proxies().into_iter().find(|p| matches!(p.state, State::InUse | State::Failing(_)));
                let plan = hub.plan("site.example", "http://site.example/").await;
                let used = in_use();
                let setup = used.as_ref().filter(|used| used.entry.kind == Kind::Setup);
                let unusable = State::Failing(Reason::SetupFile);
                let plan = match plan {
                    Ok(plan) => {
                        assert!(setup.is_none_or(|used| used.state != unusable), "seed {seed} step {step}");
                        plan
                    }
                    Err(refusal) => {
                        assert_eq!(refusal.reason, Reason::SetupFile, "seed {seed} step {step}");
                        assert_eq!(setup.map(|used| used.state), Some(unusable), "seed {seed} step {step}");
                        continue;
                    }
                };
                assert_eq!(plan.ticket.is_some(), used.is_some());
                if let (Some(ticket), Some(used)) = (&plan.ticket, used) {
                    for choice in &plan.choices {
                        let sent = plan.login_for(choice).map(|login| login.password.reveal().to_owned());
                        let expected = choice.key().filter(|key| given.hosts(&used.entry.id).contains(key));
                        let expected = expected.and_then(|_| given.passwords.get(&used.entry.id).cloned());
                        assert_eq!(sent, expected, "seed {seed} step {step}: {choice:?}");
                        tickets.push((ticket.clone(), choice.clone()));
                    }
                }
            }
            // Late or not, of an entry that changed or is gone: what `holds` must survive.
            (7, _) if !tickets.is_empty() => {
                let (ticket, choice) = random.pick(&tickets);
                if random.below(2) == 0 {
                    let result = random.pick(&[Ok(()), Err(Reason::NoAnswer), Err(Reason::WrongPassword)]);
                    hub.report(&ticket, result);
                } else {
                    let elsewhere = Choice::Http(HostPort { host: "third.example".into(), port: 1 });
                    let choice = if random.below(2) == 0 { choice } else { elsewhere };
                    hub.refused(&ticket, &choice, Demand { reason: Reason::NeedsPassword, takes_password: true });
                }
            }
            (8, _) => {
                hub = common::hub(dir.path(), secrets.clone(), 1, &options);
                hub.set_networks(at.clone());
                tickets.clear();
            }
            (9, Some(entry)) => match entry.kind {
                Kind::Http | Kind::Https | Kind::Socks5 => {
                    let same = random.below(3) == 0;
                    let host = if same { entry.address.clone() } else { format!("moved{step}:1") };
                    let signed = random.below(2) == 0;
                    let address = if signed { format!("u:{password}@{host}") } else { host.clone() };
                    let fields = Fields { address: Some(Secret::new(address)), ..Fields::default() };
                    hub.change(&entry.id, fields).await.unwrap();
                    if !same {
                        given.forget(&entry.id);
                    }
                    if signed {
                        given.passwords.insert(entry.id.clone(), password);
                        given.hosts.insert(entry.id, vec![format!("{}://{host}", entry.kind.name())]);
                    }
                }
                Kind::Setup => {
                    let link = files[random.below(2)].clone();
                    let fields = Fields { address: Some(Secret::new(link.clone())), ..Fields::default() };
                    hub.change(&entry.id, fields).await.unwrap();
                    if link != entry.address {
                        given.forget(&entry.id);
                    }
                }
                Kind::Direct => {}
            },
            (10, _) => {
                let name = names[random.below(2)];
                let text = if random.below(2) == 0 { "<html>Sign in</html>".into() } else { script(name) };
                std::fs::write(file(name), text).unwrap();
            }
            _ => {}
        }
        holds(&hub, &at, &secrets, &given, dir.path());
    }
}

#[tokio::test]
async fn any_order_of_edits_network_changes_results_and_restarts_keeps_the_rules() {
    for seed in 1..=40u64 {
        run(seed.wrapping_mul(0x9e37_79b9_7f4a_7c15)).await;
    }
}

#[tokio::test]
async fn a_result_from_before_a_change_says_nothing() {
    let dir = tempfile::tempdir().unwrap();
    let hub = hub(dir.path(), Memory::default(), 1, &Options::default());
    let id = hub.add(fields("proxy:1", None, &[])).await.unwrap();
    let late = async || hub.plan("site.example", "http://site.example/").await.unwrap().ticket.unwrap();
    let state = || hub.proxies()[0].state;
    let changes: [&dyn Fn() -> Fields; 2] =
        [&|| fields("proxy:2", None, &[]), &|| fields("proxy:2", None, &["a", "b"])];
    for change in changes {
        let ticket = late().await;
        hub.change(&id, change()).await.unwrap();
        hub.set_networks(vec!["a".into()]);
        hub.report(&ticket, Err(Reason::NoAnswer));
        assert_eq!(state(), State::InUse);
    }
    let ticket = late().await;
    hub.set_networks(vec!["b".into()]);
    hub.report(&ticket, Err(Reason::NoAnswer));
    assert_eq!(state(), State::InUse, "the network changed under it");
    hub.report(&late().await, Err(Reason::NoAnswer));
    assert_eq!(state(), State::Failing(Reason::NoAnswer));
}
