//! Sound goes in and out through `PipeWire`'s own tools: `pw-cat` plays and records, `pw-dump` tells what is in the
//! graph and `pw-link` connects. No audio library, and a stream that ends is a process that ends.

use anyhow::{Context, Result, bail};
use rustix::pipe::fcntl_setpipe_size;
use serde_json::Value;
use std::collections::{HashMap, HashSet};
use std::process::Stdio;
use tokio::io::{AsyncBufReadExt, AsyncWriteExt, BufReader, Lines};
use tokio::process::{Child, ChildStdin, ChildStdout, Command};

/// Our own reading voice, left out of what "computer" hears.
const VOICE_NODE: &str = "andromeda-speech-voice";
/// What the player holds before the sound is heard: its pipe and its own buffer.
const PIPE_BYTES: usize = 4096;
const PLAY_LATENCY_MS: u64 = 40;
pub const CAPTURE_RATE: u32 = 16_000;

/// The bytes of `rate` mono 16-bit sound that are written but not yet heard.
pub fn play_lag(rate: u32) -> u64 {
    PIPE_BYTES as u64 + u64::from(rate) * 2 * PLAY_LATENCY_MS / 1000
}

/// A running `pw-cat` that plays what is written to it. Dropping it cuts the sound off.
pub struct Player {
    child: Child,
    stdin: Option<ChildStdin>,
}

impl Player {
    pub fn start(rate: u32) -> Result<Self> {
        // The shell lowers every other program's sound while this binary plays.
        let properties = format!(
            "{{ node.name = \"{VOICE_NODE}\" application.name = \"Read Aloud\" \
             application.process.binary = \"andromeda-speech\" media.role = \"Accessibility\" }}"
        );
        let mut child = Command::new("pw-cat")
            .args(["--playback", "--raw", "--channels", "1", "--format", "s16"])
            .args(["--rate", &rate.to_string(), "--latency", &format!("{PLAY_LATENCY_MS}ms")])
            .args(["--properties", &properties, "-"])
            .stdin(Stdio::piped())
            .stdout(Stdio::null())
            .kill_on_drop(true)
            .spawn()
            .context("start pw-cat")?;
        let stdin = child.stdin.take().context("no pipe to pw-cat")?;
        // A small pipe makes writing wait for the sound device, so what is written is close to what is heard.
        fcntl_setpipe_size(&stdin, PIPE_BYTES)?;
        Ok(Self { child, stdin: Some(stdin) })
    }

    /// Writes some of `sound`; may be dropped while it waits, and then nothing was written.
    pub async fn write(&mut self, sound: &[u8]) -> std::io::Result<usize> {
        let stdin = self.stdin.as_mut().ok_or(std::io::ErrorKind::BrokenPipe)?;
        match stdin.write(sound).await? {
            0 => Err(std::io::ErrorKind::BrokenPipe.into()),
            n => Ok(n),
        }
    }

    /// Nothing more comes: `pw-cat` plays what it holds and ends.
    pub fn close(&mut self) {
        self.stdin = None;
    }

    /// Returns when `pw-cat` ended, which after `close` is when everything written was played.
    pub async fn wait(&mut self) -> Result<()> {
        let status = self.child.wait().await?;
        if !status.success() {
            bail!("pw-cat: {status}");
        }
        Ok(())
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum Source {
    /// What the computer plays.
    Computer,
    Microphone,
}

impl Source {
    pub fn channels(self) -> u8 {
        match self {
            Self::Computer => 2,
            Self::Microphone => 1,
        }
    }
}

/// A `pw-cat` that records `source` under the node name `name`. The computer's sound has no link of its own: see
/// `Graph::missing_links`.
pub fn record(source: Source, name: &str) -> Result<(Child, ChildStdout)> {
    let mut command = Command::new("pw-cat");
    command.args(["--record", "--raw", "--format", "s16", "--latency", "80ms"]);
    command.args(["--rate", &CAPTURE_RATE.to_string(), "--channels", &source.channels().to_string()]);
    let properties = match source {
        // Not a microphone in use: the privacy sign stays off.
        Source::Computer => {
            command.args(["--target", "0"]);
            format!("{{ node.name = \"{name}\" application.name = \"Live Captions\" stream.capture.sink = true }}")
        }
        Source::Microphone => format!("{{ node.name = \"{name}\" application.name = \"Speech Recognition\" }}"),
    };
    let mut child = command
        .args(["--properties", &properties, "-"])
        .stdout(Stdio::piped())
        .kill_on_drop(true)
        .spawn()
        .context("start pw-cat")?;
    let stdout = child.stdout.take().context("no pipe from pw-cat")?;
    Ok((child, stdout))
}

/// A running `pw-dump --monitor`: the whole graph first, then what changed.
pub struct Monitor {
    _child: Child,
    lines: Lines<BufReader<ChildStdout>>,
    pending: String,
}

impl Monitor {
    pub fn start() -> Result<Self> {
        let mut child = Command::new("pw-dump")
            .args(["--monitor", "--no-colors"])
            .stdout(Stdio::piped())
            .kill_on_drop(true)
            .spawn()
            .context("start pw-dump")?;
        let stdout = child.stdout.take().context("no pipe from pw-dump")?;
        Ok(Self { _child: child, lines: BufReader::new(stdout).lines(), pending: String::new() })
    }

    /// The next array of objects; an error when `PipeWire` is gone. May be dropped while it waits.
    pub async fn next(&mut self) -> Result<Vec<Value>> {
        loop {
            let line = self.lines.next_line().await?.context("pw-dump ended")?;
            self.pending.push_str(&line);
            self.pending.push('\n');
            // Only the array that holds it all closes at the start of a line.
            if line == "]" {
                let objects = serde_json::from_str(&self.pending).context("pw-dump")?;
                self.pending.clear();
                return Ok(objects);
            }
        }
    }
}

struct Node {
    class: String,
    name: String,
    link_group: Option<String>,
}

struct Port {
    node: u32,
    output: bool,
    channel: String,
}

/// The nodes, ports and links of the `PipeWire` graph.
#[derive(Default)]
pub struct Graph {
    nodes: HashMap<u32, Node>,
    ports: HashMap<u32, Port>,
    links: HashMap<u32, (u32, u32)>,
}

/// A property as text, whether `pw-dump` printed it as text or as a number.
fn text(properties: &Value, key: &str) -> Option<String> {
    match properties.get(key)? {
        Value::String(text) => Some(text.clone()),
        Value::Null => None,
        other => Some(other.to_string()),
    }
}

fn number(value: &Value, key: &str) -> Option<u32> {
    text(value, key)?.parse().ok()
}

impl Graph {
    pub fn apply(&mut self, objects: &[Value]) {
        for object in objects {
            let Some(id) = number(object, "id") else { continue };
            let info = &object["info"];
            if info.is_null() {
                // Removed.
                if object.as_object().is_some_and(|o| o.contains_key("info")) {
                    self.nodes.remove(&id);
                    self.ports.remove(&id);
                    self.links.remove(&id);
                }
                continue;
            }
            let props = &info["props"];
            match object["type"].as_str() {
                Some("PipeWire:Interface:Node") if !props.is_null() => {
                    let node = Node {
                        class: text(props, "media.class").unwrap_or_default(),
                        name: text(props, "node.name").unwrap_or_default(),
                        link_group: text(props, "node.link-group"),
                    };
                    self.nodes.insert(id, node);
                }
                Some("PipeWire:Interface:Port") if !props.is_null() => {
                    if let Some(node) = number(props, "node.id")
                        && text(props, "port.monitor").as_deref() != Some("true")
                    {
                        let output = info["direction"].as_str() == Some("output");
                        let channel = text(props, "audio.channel").unwrap_or_default();
                        self.ports.insert(id, Port { node, output, channel });
                    }
                }
                Some("PipeWire:Interface:Link") => {
                    if let (Some(from), Some(to)) = (number(info, "output-port-id"), number(info, "input-port-id")) {
                        self.links.insert(id, (from, to));
                    }
                }
                _ => {}
            }
        }
    }

    pub fn has_source(&self, source: Source) -> bool {
        self.nodes.values().any(|node| match source {
            Source::Computer => node.class == "Audio/Sink" || node.class == "Audio/Duplex",
            Source::Microphone => node.class.starts_with("Audio/Source") || node.class == "Audio/Duplex",
        })
    }

    /// Whether `node` plays sound that "computer" hears: an app's stream, not our own voice, and not the output of
    /// a virtual sink, which plays again what apps already played into it.
    fn heard(&self, node: &Node) -> bool {
        node.class == "Stream/Output/Audio"
            && node.name != VOICE_NODE
            && !node.link_group.as_ref().is_some_and(|group| {
                self.nodes.values().any(|n| n.class == "Audio/Sink" && n.link_group.as_ref() == Some(group))
            })
    }

    /// The links that the capture node `name` lacks: from every heard stream, left to left and right to right, and a
    /// centre or mono channel to both.
    pub fn missing_links(&self, name: &str) -> Vec<(u32, u32)> {
        let inputs: Vec<(u32, &str)> = self
            .ports
            .iter()
            .filter(|(_, port)| !port.output && self.nodes.get(&port.node).is_some_and(|n| n.name == name))
            .map(|(&id, port)| (id, port.channel.as_str()))
            .collect();
        let linked: HashSet<(u32, u32)> = self.links.values().copied().collect();
        let mut missing = Vec::new();
        for (&from, port) in &self.ports {
            if !port.output || !self.nodes.get(&port.node).is_some_and(|node| self.heard(node)) {
                continue;
            }
            let channel = port.channel.as_str();
            let (left, right) = match channel {
                "FL" | "SL" | "RL" => (true, false),
                "FR" | "SR" | "RR" => (false, true),
                "LFE" => (false, false),
                _ => (true, true),
            };
            for &(to, side) in &inputs {
                let wanted = if side == "FR" { right } else { left };
                if wanted && !linked.contains(&(from, to)) {
                    missing.push((from, to));
                }
            }
        }
        missing.sort_unstable();
        missing
    }
}

/// Connects two ports. A port that went away meanwhile is no matter: the next change of the graph shows it.
pub async fn link(from: u32, to: u32) {
    let status = Command::new("pw-link").args([from.to_string(), to.to_string()]).stderr(Stdio::null()).status().await;
    if let Err(error) = status {
        log::warn!("start pw-link: {error}");
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use serde_json::json;

    fn node(id: u32, class: &str, name: &str, group: Option<&str>) -> Value {
        json!({"id": id, "type": "PipeWire:Interface:Node",
               "info": {"props": {"media.class": class, "node.name": name, "node.link-group": group}}})
    }

    fn port(id: u32, node: u32, direction: &str, channel: &str) -> Value {
        json!({"id": id, "type": "PipeWire:Interface:Port",
               "info": {"direction": direction, "props": {"node.id": node, "audio.channel": channel}}})
    }

    #[test]
    fn the_computer_hears_apps_but_not_our_voice_or_a_filter_of_them() {
        let mut graph = Graph::default();
        graph.apply(&[
            node(1, "Stream/Input/Audio", "capture", None),
            port(2, 1, "input", "FL"),
            port(3, 1, "input", "FR"),
            node(10, "Stream/Output/Audio", "film", None),
            port(11, 10, "output", "FL"),
            port(12, 10, "output", "FC"),
            port(13, 10, "output", "LFE"),
            node(20, "Stream/Output/Audio", VOICE_NODE, None),
            port(21, 20, "output", "MONO"),
            node(30, "Audio/Sink", "equalizer", Some("eq")),
            node(31, "Stream/Output/Audio", "equalizer-output", Some("eq")),
            port(32, 31, "output", "FL"),
            node(40, "Stream/Output/Audio", "phone-loopback", Some("phone")),
            port(41, 40, "output", "FR"),
        ]);
        assert_eq!(graph.missing_links("capture"), [(11, 2), (12, 2), (12, 3), (41, 3)]);
        assert!(graph.has_source(Source::Computer) && !graph.has_source(Source::Microphone));

        graph.apply(&[
            json!({"id": 50, "type": "PipeWire:Interface:Link",
                   "info": {"output-port-id": 11, "input-port-id": 2}}),
            json!({"id": 40, "info": null}),
            json!({"id": 30, "info": null}),
        ]);
        assert_eq!(graph.missing_links("capture"), [(12, 2), (12, 3), (32, 2)]);
        assert!(!graph.has_source(Source::Computer));
    }
}
