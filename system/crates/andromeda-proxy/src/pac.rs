//! Setup files. One is a stranger's script, so `andromeda-proxy resolve` runs it: a confined process with no
//! environment, no network and no files but `/usr`, which asks its parent for the few lookups a script may make.

use std::cell::RefCell;
use std::collections::HashMap;
use std::fs;
use std::io::{BufRead as _, Read as _, Write as _};
use std::net::{IpAddr, Ipv4Addr, SocketAddr};
use std::path::{Path, PathBuf};
use std::process::Stdio;
use std::sync::{Arc, Mutex, PoisonError};
use std::time::Duration;

use andromeda_rt::logged::Logged as _;
use boa_engine::{Context, JsNativeError, JsResult, JsString, JsValue, NativeFunction, Source, js_string};
use rustls::pki_types::CertificateDer;
use serde::de::DeserializeOwned;
use serde::{Deserialize, Serialize};
use tokio::io::{AsyncBufReadExt as _, AsyncReadExt as _, AsyncWriteExt as _, BufReader};
use tokio::process::{Child, ChildStdin, ChildStdout, Command};
use tokio::sync::{MutexGuard, Semaphore};
use tokio::task::JoinSet;

pub const SCRIPT_LIMIT: u64 = 1 << 20;
const FETCH_LIMIT: Duration = Duration::from_secs(10);
/// A line of the helper, and the number of lookups one question may make.
const LINE_LIMIT: u64 = 64 * 1024;
const LOOKUPS: usize = 64;
/// A helper's heap and lifetime processor time; one that runs out is replaced. The largest file allowed takes 60 MiB.
const MEMORY: u64 = 128 << 20;
const CPU_SECONDS: u64 = 60;
/// How long a kept helper stays without a question.
const IDLE: Duration = Duration::from_secs(60);
/// How long a question waits for the kept helper before it starts one of its own.
const PATIENCE: Duration = Duration::from_millis(100);
/// Helpers beside the kept one.
const SPARE: usize = 3;

#[derive(Serialize, Deserialize)]
struct Question {
    url: String,
    host: String,
}

#[derive(Serialize, Deserialize)]
enum Said {
    Loaded,
    Resolve(String),
    MyIp,
    Answer(String),
    Error(String),
}

/// Reads a setup file: `http`, `https` or `file`, past any proxy, at most 1 MiB and 10 s. Blocks.
pub fn fetch(url: &str, roots: &[CertificateDer<'static>]) -> Result<String, String> {
    let mut bytes = Vec::new();
    if let Some(path) = url.strip_prefix("file://") {
        let path = percent_decoded(path).ok_or("the path of the setup file is not valid")?;
        if !fs::metadata(&path).map_err(|e| e.to_string())?.is_file() {
            return Err("the setup file is not a file".into());
        }
        let file = fs::File::open(&path).map_err(|e| e.to_string())?;
        file.take(SCRIPT_LIMIT + 1).read_to_end(&mut bytes).map_err(|e| e.to_string())?;
    } else {
        let certs: Vec<ureq::tls::Certificate<'static>> =
            roots.iter().map(|der| ureq::tls::Certificate::from_der(der).to_owned()).collect();
        let tls = ureq::tls::TlsConfig::builder().root_certs(ureq::tls::RootCerts::new_with_certs(&certs)).build();
        let agent: ureq::Agent =
            ureq::Agent::config_builder().proxy(None).tls_config(tls).timeout_global(Some(FETCH_LIMIT)).build().into();
        // The URL can carry a token, so no error repeats it.
        let mut response = agent.get(url).call().map_err(|e| match e {
            ureq::Error::StatusCode(code) => format!("the server answered {code}"),
            ureq::Error::BadUri(_) => "the link is not valid".into(),
            other => other.to_string(),
        })?;
        let body = response.body_mut().as_reader();
        body.take(SCRIPT_LIMIT + 1).read_to_end(&mut bytes).map_err(|e| e.to_string())?;
    }
    if bytes.len() as u64 > SCRIPT_LIMIT {
        return Err("the setup file is larger than 1 MiB".into());
    }
    Ok(String::from_utf8_lossy(&bytes).into_owned())
}

fn percent_decoded(path: &str) -> Option<std::path::PathBuf> {
    use std::os::unix::ffi::OsStringExt as _;
    let mut parts = path.split('%');
    let mut out = parts.next()?.as_bytes().to_vec();
    for part in parts {
        let hex = part.get(..2).filter(|hex| hex.bytes().all(|b| b.is_ascii_hexdigit()))?;
        out.push(u8::from_str_radix(hex, 16).ok()?);
        out.extend_from_slice(&part.as_bytes()[2..]);
    }
    Some(std::ffi::OsString::from_vec(out).into())
}

async fn lookup(host: &str) -> Option<String> {
    if crate::route::host_name(host).is_none() && host.parse::<IpAddr>().is_err() {
        return None;
    }
    let mut addresses = tokio::net::lookup_host((host, 0)).await.expected("a setup file's lookup")?;
    addresses.find(SocketAddr::is_ipv4).map(|a| a.ip().to_string())
}

/// The address this computer reaches the world from. Connecting a datagram socket sends nothing.
async fn my_ip() -> String {
    let found = async {
        let socket = tokio::net::UdpSocket::bind((Ipv4Addr::UNSPECIFIED, 0)).await?;
        socket.connect((Ipv4Addr::new(192, 0, 2, 1), 9)).await?;
        socket.local_addr()
    };
    // What browsers answer when they cannot tell.
    found.await.map_or_else(|_| Ipv4Addr::LOCALHOST.to_string(), |a| a.ip().to_string())
}

/// A running helper with a setup file loaded.
struct Process {
    _child: Child,
    input: ChildStdin,
    output: BufReader<ChildStdout>,
    /// Why the file did not load; every question then gets that answer.
    broken: Option<String>,
}

impl Process {
    async fn start(helper: &Path, script: &str) -> Result<Self, String> {
        let mut child = Command::new(helper)
            .arg("resolve")
            .env_clear()
            .current_dir("/")
            .stdin(Stdio::piped())
            .stdout(Stdio::piped())
            .stderr(Stdio::null())
            .kill_on_drop(true)
            .spawn()
            .map_err(|e| format!("the helper did not start: {e}"))?;
        let (Some(input), Some(output)) = (child.stdin.take(), child.stdout.take()) else {
            return Err("the helper has no pipes".into());
        };
        let mut process = Self { _child: child, input, output: BufReader::new(output), broken: None };
        match process.converse(&script).await? {
            Said::Loaded => Ok(process),
            Said::Error(why) => Ok(Self { broken: Some(why), ..process }),
            Said::Answer(_) | Said::Resolve(_) | Said::MyIp => Err("the helper did not load the file".into()),
        }
    }

    /// Sends `message` and answers the helper's lookups until it says something else.
    async fn converse<T: Serialize + Sync>(&mut self, message: &T) -> Result<Said, String> {
        let mut reply = serde_json::to_vec(message).map_err(|e| e.to_string())?;
        for _ in 0..=LOOKUPS {
            reply.push(b'\n');
            self.input.write_all(&reply).await.map_err(|e| format!("the helper stopped: {e}"))?;
            let mut line = Vec::new();
            (&mut self.output).take(LINE_LIMIT).read_until(b'\n', &mut line).await.map_err(|e| e.to_string())?;
            let said: Said = serde_json::from_slice(&line).map_err(|_| "the script stopped the helper".to_owned())?;
            let found = match said {
                Said::Resolve(host) => lookup(&host).await,
                Said::MyIp => Some(my_ip().await),
                Said::Loaded | Said::Answer(_) | Said::Error(_) => return Ok(said),
            };
            reply = serde_json::to_vec(&found).map_err(|e| e.to_string())?;
        }
        Err("the script asked for too many lookups".into())
    }

    /// The outer error leaves the helper unfit for another question; the inner one is the script's answer to this one.
    async fn ask(&mut self, question: &Question) -> Result<Result<String, String>, String> {
        match self.converse(question).await? {
            Said::Answer(answer) => Ok(Ok(answer)),
            Said::Error(error) => Ok(Err(error)),
            Said::Loaded | Said::Resolve(_) | Said::MyIp => Err("the helper answered out of turn".into()),
        }
    }
}

/// The helper a setup file keeps between questions.
#[derive(Default)]
enum Kept {
    #[default]
    None,
    /// Dropping the timer with the helper ends both.
    Idle { process: Box<Process>, _timer: JoinSet<()> },
}

/// One setup file and its confined helpers: one is kept until a minute without a question, more run while it is busy.
pub struct Resolver {
    helper: PathBuf,
    text: String,
    kept: Arc<tokio::sync::Mutex<Kept>>,
    spare: Semaphore,
    /// One question per host at a time, so a script that hangs on one holds up no other.
    hosts: Mutex<HashMap<String, Arc<tokio::sync::Mutex<()>>>>,
}

impl Resolver {
    pub fn new(helper: PathBuf, text: String) -> Arc<Self> {
        let (kept, spare) = (Arc::default(), Semaphore::new(SPARE));
        Arc::new(Self { helper, text, kept, spare, hosts: Mutex::default() })
    }

    pub fn text(&self) -> &str {
        &self.text
    }

    /// Whether the file loads and has `FindProxyForURL`, within `limit`. The helper that found out is kept.
    pub async fn load(&self, limit: Duration) -> Result<(), String> {
        let mut slot = self.kept.lock().await;
        let started = tokio::time::timeout(limit, Process::start(&self.helper, &self.text)).await;
        let process = started.map_err(|_| "the script ran too long".to_owned())??;
        if let Some(why) = process.broken {
            return Err(why);
        }
        self.keep(&mut slot, Box::new(process));
        Ok(())
    }

    /// What `FindProxyForURL(url, host)` answers, within `limit` of being asked.
    pub async fn answer(&self, url: &str, host: &str, limit: Duration) -> Result<String, String> {
        let question = Question { url: url.to_owned(), host: host.to_owned() };
        tokio::time::timeout(limit, self.put(&question)).await.map_err(|_| "the script ran too long".to_owned())?
    }

    fn turn(&self, host: &str) -> Arc<tokio::sync::Mutex<()>> {
        let mut hosts = self.hosts.lock().unwrap_or_else(PoisonError::into_inner);
        hosts.retain(|_, turn| Arc::strong_count(turn) > 1);
        hosts.entry(host.to_owned()).or_default().clone()
    }

    async fn put(&self, question: &Question) -> Result<String, String> {
        let turn = self.turn(&question.host);
        let _turn = turn.lock().await;
        if let Ok(slot) = tokio::time::timeout(PATIENCE, self.kept.lock()).await {
            return self.put_to_kept(slot, question).await;
        }
        tokio::select! {
            slot = self.kept.lock() => self.put_to_kept(slot, question).await,
            spare = self.spare.acquire() => {
                let _spare = spare.map_err(|e| e.to_string())?;
                Process::start(&self.helper, &self.text).await?.ask(question).await?
            }
        }
    }

    async fn put_to_kept(&self, mut slot: MutexGuard<'_, Kept>, question: &Question) -> Result<String, String> {
        // Out of the slot while it is asked: a question cut off part way takes its helper with it.
        let kept = match std::mem::take(&mut *slot) {
            Kept::Idle { process, .. } => Some(process),
            Kept::None => None,
        };
        if let Some(mut process) = kept {
            match process.ask(question).await {
                Ok(answer) => {
                    self.keep(&mut slot, process);
                    return answer;
                }
                // It can have ended since the last question; a new one settles that.
                Err(why) => log::debug!("a setup file's helper ended: {why}"),
            }
        }
        let mut process = Box::new(Process::start(&self.helper, &self.text).await?);
        let answer = process.ask(question).await?;
        self.keep(&mut slot, process);
        answer
    }

    fn keep(&self, slot: &mut Kept, process: Box<Process>) {
        let kept = Arc::downgrade(&self.kept);
        let mut timer = JoinSet::new();
        timer.spawn(async move {
            tokio::time::sleep(IDLE).await;
            if let Some(kept) = kept.upgrade() {
                *kept.lock().await = Kept::None;
            }
        });
        *slot = Kept::Idle { process, _timer: timer };
    }
}

fn say(said: &Said) -> std::io::Result<()> {
    let mut out = std::io::stdout().lock();
    serde_json::to_writer(&mut out, said)?;
    out.write_all(b"\n")?;
    out.flush()
}

fn ask(said: &Said) -> JsResult<Option<String>> {
    let failed = |e: String| JsNativeError::error().with_message(e);
    say(said).map_err(|e| failed(e.to_string()))?;
    let mut line = String::new();
    std::io::stdin().lock().read_line(&mut line).map_err(|e| failed(e.to_string()))?;
    Ok(serde_json::from_str(&line).map_err(|e| failed(e.to_string()))?)
}

fn text(value: Option<String>) -> JsValue {
    value.map_or_else(JsValue::null, |v| JsString::from(v.as_str()).into())
}

thread_local! {
    /// The names looked up for the question at hand: a file asks for one host's address rule after rule.
    static LOOKED_UP: RefCell<HashMap<String, Option<String>>> = RefCell::default();
}

fn argument(args: &[JsValue], index: usize, context: &mut Context) -> JsResult<String> {
    let value = args.get(index).map(|v| v.to_string(context)).transpose()?;
    Ok(value.map(|v| v.to_std_string_escaped()).unwrap_or_default())
}

fn resolve(_: &JsValue, args: &[JsValue], context: &mut Context) -> JsResult<JsValue> {
    let host = argument(args, 0, context)?;
    if let Some(known) = LOOKED_UP.with_borrow(|known| known.get(&host).cloned()) {
        return Ok(text(known));
    }
    let found = ask(&Said::Resolve(host.clone()))?;
    LOOKED_UP.with_borrow_mut(|known| known.insert(host, found.clone()));
    Ok(text(found))
}

/// `*` is any run of characters, `?` any one; everything else is itself.
fn glob(text: &str, pattern: &str) -> bool {
    let (text, pattern): (Vec<char>, Vec<char>) = (text.chars().collect(), pattern.chars().collect());
    let (mut at, mut next) = (0, 0);
    // Where to go on from when what follows the last `*` does not fit: it takes one character more.
    let mut star = None;
    while at < text.len() {
        match pattern.get(next) {
            Some('*') => {
                next += 1;
                star = Some((next, at));
            }
            Some(&wanted) if wanted == '?' || wanted == text[at] => (at, next) = (at + 1, next + 1),
            Some(_) | None => {
                let Some((after, from)) = star else { return false };
                (next, at, star) = (after, from + 1, Some((after, from + 1)));
            }
        }
    }
    pattern[next..].iter().all(|&c| c == '*')
}

/// Four numbers of up to three digits: an address, not a name.
fn is_address(text: &str) -> bool {
    let number = |part: &str| (1..=3).contains(&part.len()) && part.bytes().all(|b| b.is_ascii_digit());
    text.split('.').count() == 4 && text.split('.').all(number)
}

/// As `convert_addr`: the low byte of each of four parts, 0 for what is not a number.
fn bits(text: &str) -> u32 {
    let mut parts = text.split('.');
    let mut byte = || parts.next().and_then(|part| part.parse::<u32>().ok()).map_or(0, |n| n & 0xff);
    (0..4).fold(0, |all, _| (all << 8) | byte())
}

/// Null when `host` is not an address.
fn in_net(_: &JsValue, args: &[JsValue], context: &mut Context) -> JsResult<JsValue> {
    let [host, pattern, mask] = [argument(args, 0, context)?, argument(args, 1, context)?, argument(args, 2, context)?];
    if !is_address(&host) {
        return Ok(JsValue::null());
    }
    let mask = bits(&mask);
    Ok((bits(&host) & mask == bits(&pattern) & mask).into())
}

/// The script's globals, ready for questions; what it keeps in them stays between them.
fn load(script: &str) -> Result<Context, String> {
    let failed = |e: boa_engine::JsError| e.to_string();
    let mut context = Context::default();
    for (name, length, function) in [
        (js_string!("__resolve"), 1, NativeFunction::from_fn_ptr(resolve)),
        (js_string!("__myIp"), 0, NativeFunction::from_fn_ptr(|_, _, _| Ok(text(ask(&Said::MyIp)?)))),
        (
            js_string!("__glob"),
            2,
            NativeFunction::from_fn_ptr(|_, args, context| {
                Ok(glob(&argument(args, 0, context)?, &argument(args, 1, context)?).into())
            }),
        ),
        (js_string!("__inNet"), 3, NativeFunction::from_fn_ptr(in_net)),
    ] {
        context.register_global_callable(name, length, function).map_err(failed)?;
    }
    context.eval(Source::from_bytes(include_str!("pac.js"))).map_err(failed)?;
    context.eval(Source::from_bytes(script.as_bytes())).map_err(failed)?;
    let find = context.global_object().get(js_string!("FindProxyForURL"), &mut context).map_err(failed)?;
    if find.as_callable().is_none() {
        return Err("the setup file has no FindProxyForURL".into());
    }
    Ok(context)
}

fn run(context: &mut Context, question: &Question) -> Result<String, String> {
    let failed = |e: boa_engine::JsError| e.to_string();
    let find = context.global_object().get(js_string!("FindProxyForURL"), context).map_err(failed)?;
    let find = find.as_callable().ok_or("the setup file has no FindProxyForURL")?;
    let arguments = [text(Some(question.url.clone())), text(Some(question.host.clone()))];
    let answer = find.call(&JsValue::undefined(), &arguments, context).map_err(failed)?;
    if answer.is_null_or_undefined() {
        return Ok(String::new());
    }
    let answer = answer.as_string().ok_or("FindProxyForURL did not answer with text")?;
    Ok(answer.to_std_string_escaped())
}

/// Lowers what this process may use, then takes away everything but its pipes and `/usr` (for the time zone).
fn confine() -> Result<(), String> {
    use rustix::process::{Resource, Rlimit, setrlimit};
    // Short of memory, the kernel takes a helper and not the relay.
    fs::write("/proc/self/oom_score_adj", "1000").map_err(|e| e.to_string())?;
    for (resource, value) in [(Resource::Data, MEMORY), (Resource::Cpu, CPU_SECONDS), (Resource::Fsize, 0)] {
        setrlimit(resource, Rlimit { current: Some(value), maximum: Some(value) }).map_err(|e| e.to_string())?;
    }
    andromeda_sandbox::enter(andromeda_sandbox::Profile::Model).map_err(|e| e.to_string())
}

/// The next message from the parent; `None` once it is gone.
fn next<T: DeserializeOwned>(limit: u64) -> Result<Option<T>, String> {
    let mut line = String::new();
    let read = std::io::stdin().lock().take(limit).read_line(&mut line).map_err(|e| e.to_string())?;
    if read == 0 {
        return Ok(None);
    }
    serde_json::from_str(&line).map(Some).map_err(|e| e.to_string())
}

fn serve() -> Result<(), String> {
    // Before the first byte of the script is read.
    confine()?;
    let failed = |e: std::io::Error| e.to_string();
    // JSON escapes at most six bytes for one.
    let Some(script) = next::<String>(SCRIPT_LIMIT * 6 + LINE_LIMIT)? else { return Ok(()) };
    let mut loaded = load(&script);
    let short = |error: &str| Said::Error(error.chars().take(200).collect());
    say(&loaded.as_ref().map_or_else(|error| short(error), |_| Said::Loaded)).map_err(failed)?;
    while let Some(question) = next::<Question>(LINE_LIMIT)? {
        LOOKED_UP.with_borrow_mut(HashMap::clear);
        let answer = match &mut loaded {
            Ok(context) => run(context, &question),
            Err(error) => Err(error.clone()),
        };
        let said = match answer {
            Ok(answer) if (answer.len() as u64) < LINE_LIMIT / 2 => Said::Answer(answer),
            Ok(_) => Said::Error("the answer is too long".into()),
            Err(error) => short(&error),
        };
        say(&said).map_err(failed)?;
    }
    Ok(())
}

/// `andromeda-proxy resolve`: a setup file from stdin, then an answer on stdout for each question.
pub fn helper() -> std::process::ExitCode {
    if serve().is_ok() { std::process::ExitCode::SUCCESS } else { std::process::ExitCode::FAILURE }
}
