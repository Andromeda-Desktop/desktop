#![allow(clippy::unwrap_used, clippy::expect_used)]

use std::path::{Path, PathBuf};
use std::time::Duration;

use andromeda_agentd::front::serve;
use serde_json::{Value, json};
use tokio::io::{AsyncBufReadExt, AsyncWriteExt, BufReader, DuplexStream, Lines, ReadHalf, WriteHalf};
use tokio::net::{UnixListener, UnixStream};

const WAIT: Duration = Duration::from_secs(5);

struct Client {
    lines: Lines<BufReader<ReadHalf<DuplexStream>>>,
    writer: WriteHalf<DuplexStream>,
}

impl Client {
    fn start(socket: PathBuf) -> Self {
        let (ours, theirs) = tokio::io::duplex(1 << 16);
        let (input, output) = tokio::io::split(theirs);
        tokio::spawn(async move { serve(input, output, &socket).await });
        let (reader, writer) = tokio::io::split(ours);
        Self { lines: BufReader::new(reader).lines(), writer }
    }

    async fn send(&mut self, value: &Value) {
        self.writer.write_all(format!("{value}\n").as_bytes()).await.unwrap();
    }

    async fn recv(&mut self) -> Value {
        let line = tokio::time::timeout(WAIT, self.lines.next_line()).await.expect("an answer").unwrap().unwrap();
        serde_json::from_str(&line).unwrap()
    }

    async fn ask(&mut self, method: &str, params: Value) -> Value {
        self.send(&json!({ "jsonrpc": "2.0", "id": method, "method": method, "params": params })).await;
        self.recv().await
    }
}

fn modern(mut params: Value) -> Value {
    params["_meta"] = json!({ "io.modelcontextprotocol/protocolVersion": "2026-07-28",
                              "io.modelcontextprotocol/clientCapabilities": {} });
    params
}

fn tool(id: u32, name: &str, args: &Value) -> Value {
    json!({ "jsonrpc": "2.0", "id": id, "method": "tools/call",
            "params": modern(json!({ "name": name, "arguments": args })) })
}

/// A broker the test answers by hand.
struct Broker {
    listener: UnixListener,
    dir: tempfile::TempDir,
}

impl Broker {
    fn start() -> Self {
        let dir = tempfile::tempdir().unwrap();
        Self { listener: UnixListener::bind(dir.path().join("broker.sock")).unwrap(), dir }
    }

    fn client(&self) -> Client {
        Client::start(self.dir.path().join("broker.sock"))
    }

    async fn request(&self) -> (Value, BufReader<UnixStream>) {
        let (stream, _) = tokio::time::timeout(WAIT, self.listener.accept()).await.expect("a call").unwrap();
        let mut stream = BufReader::new(stream);
        let mut line = String::new();
        stream.read_line(&mut line).await.unwrap();
        (serde_json::from_str(&line).unwrap(), stream)
    }

    async fn answer(&self, reply: &Value) -> Value {
        let (request, mut stream) = self.request().await;
        stream.write_all(format!("{reply}\n").as_bytes()).await.unwrap();
        request
    }

    async fn register(&self, name: &str, id: &str) -> BufReader<UnixStream> {
        let (request, mut stream) = self.request().await;
        assert_eq!(request, json!({"op":"agent","name":name}));
        let reply = json!({"ok":true,"value":{"agent":id}});
        stream.write_all(format!("{reply}\n").as_bytes()).await.unwrap();
        stream
    }
}

#[tokio::test]
async fn both_generations_of_clients_open_and_list_the_tools() {
    let broker = Broker::start();

    let mut old = broker.client();
    let early = old.ask("tools/list", json!({})).await;
    assert_eq!(early["error"]["code"], -32602);
    let opened = old.ask("initialize", json!({ "protocolVersion": "2025-06-18", "capabilities": {} })).await;
    assert_eq!(opened["result"]["protocolVersion"], "2025-06-18");
    old.send(&json!({ "jsonrpc": "2.0", "method": "notifications/initialized" })).await;
    let listed = old.ask("tools/list", json!({})).await;
    let names: Vec<_> = listed["result"]["tools"].as_array().unwrap().iter().map(|t| t["name"].clone()).collect();
    assert_eq!(names, ["use_desktop", "windows", "look", "input", "actions", "act"]);
    assert_eq!(listed["result"]["tools"][0]["inputSchema"]["properties"]["reason"]["maxLength"], 300);
    assert!(listed["result"].get("resultType").is_none());

    let mut new = broker.client();
    let found = new.ask("server/discover", modern(json!({}))).await;
    assert_eq!(found["result"]["supportedVersions"], json!(["2026-07-28"]));
    let listed = new.ask("tools/list", modern(json!({}))).await;
    assert_eq!(listed["result"]["resultType"], "complete");
    assert!(listed["result"]["ttlMs"].is_u64());

    let mut params = modern(json!({}));
    params["_meta"]["io.modelcontextprotocol/protocolVersion"] = "2031-01-01".into();
    let refused = new.ask("tools/list", params).await;
    assert_eq!(refused["error"]["code"], -32022);
    assert_eq!(refused["error"]["data"]["requested"], "2031-01-01");
}

#[tokio::test]
async fn a_look_is_words_and_pictures_and_a_quiet_window_is_one_line() {
    let broker = Broker::start();
    let mut client = broker.client();
    client.send(&tool(1, "look", &json!({ "id": "w1", "since": 4 }))).await;
    let _registration = broker.register("An agent", "g1").await;
    let asked = broker
        .answer(&json!({ "ok": true, "value": { "rev": 9, "width": 800, "height": 600, "whole": false, "parts": [
            { "x": 1, "y": 2, "width": 30, "height": 40, "text": ["button \"Save\" 1,2 30x40"] },
            { "x": 5, "y": 6, "width": 70, "height": 80, "popup": true, "text": [], "png": "UE5H", "scale": 0.5 }] } }))
        .await;
    assert_eq!(asked, json!({ "op": "act", "agent":"g1","action": "window.look", "args": { "id": "w1", "since": 4 } }));
    let content = client.recv().await["result"]["content"].clone();
    let words = content[0]["text"].as_str().unwrap();
    assert!(words.contains("rev 9") && words.contains("button \"Save\"") && words.contains("menu or popup 5,6 70x80"));
    assert_eq!(content[1], json!({ "type": "image", "data": "UE5H", "mimeType": "image/png" }));

    client.send(&tool(2, "look", &json!({ "id": "w1", "since": 9 }))).await;
    broker.answer(&json!({ "ok": true, "value": { "rev": 9, "width": 800, "height": 600, "parts": [] } })).await;
    let content = client.recv().await["result"]["content"].clone();
    assert_eq!(content.as_array().unwrap().len(), 1);
    assert!(content[0]["text"].as_str().unwrap().contains("nothing changed"));
}

#[tokio::test]
async fn steps_stop_at_the_first_that_fails() {
    let broker = Broker::start();
    let mut client = broker.client();
    let steps =
        json!({ "steps": [{ "action": "a.one" }, { "action": "a.two", "args": { "n": 2 } }, { "action": "a.three" }] });
    client.send(&tool(1, "act", &steps)).await;
    let _registration = broker.register("An agent", "g1").await;
    broker.answer(&json!({ "ok": true, "value": "fine" })).await;
    let second = broker
        .answer(&json!({ "ok": false, "error": { "code": "not_found", "message": "no such thing", "hint": "try w2" } }))
        .await;
    assert_eq!(second["args"], json!({ "n": 2 }));
    assert_eq!(second["agent"], "g1");
    let result = client.recv().await["result"].clone();
    assert_eq!(result["isError"], true);
    let last = result["content"][1]["text"].as_str().unwrap();
    assert!(last.contains("step 2 of 3") && last.contains("no such thing") && last.contains("try w2"), "{last}");
    assert!(tokio::time::timeout(Duration::from_millis(50), broker.listener.accept()).await.is_err());
}

#[tokio::test]
async fn a_waiting_call_holds_up_no_other_and_a_cancel_ends_it() {
    let broker = Broker::start();
    let mut client = broker.client();
    client.send(&tool(1, "look", &json!({ "id": "w1", "wait_ms": 8000 }))).await;
    let _registration = broker.register("An agent", "g1").await;
    let (_, mut waiting) = broker.request().await;
    client.send(&tool(2, "windows", &json!({}))).await;
    broker.answer(&json!({ "ok": true, "value": [] })).await;
    let other = client.recv().await;
    assert_eq!((&other["id"], &other["result"]["content"][0]["text"]), (&json!(2), &json!("no windows are open")));

    client.send(&json!({ "jsonrpc": "2.0", "method": "notifications/cancelled", "params": { "requestId": 1 } })).await;
    let mut line = String::new();
    assert_eq!(tokio::time::timeout(WAIT, waiting.read_line(&mut line)).await.expect("the call ends").unwrap(), 0);
}

#[tokio::test]
async fn an_answer_does_not_cut_a_request_that_is_still_arriving() {
    let broker = Broker::start();
    let mut client = broker.client();
    client.send(&tool(1, "windows", &json!({}))).await;
    let _registration = broker.register("An agent", "g1").await;
    let (_, mut first) = broker.request().await;
    let long = tool(2, "look", &json!({ "id": "w".repeat(20_000) })).to_string();
    let (head, tail) = long.split_at(12_000);
    client.writer.write_all(head.as_bytes()).await.unwrap();
    tokio::task::yield_now().await;
    first.write_all(b"{\"ok\":true,\"value\":[]}\n").await.unwrap();
    assert_eq!(client.recv().await["id"], 1);
    client.writer.write_all(format!("{tail}\n").as_bytes()).await.unwrap();
    let asked = broker.answer(&json!({ "ok": true, "value": { "parts": [] } })).await;
    assert_eq!(asked["args"]["id"].as_str().unwrap().len(), 20_000);
    assert_eq!(client.recv().await["id"], 2);
}

#[tokio::test]
async fn registration_survives_calls_and_is_renewed_after_disconnect() {
    let broker = Broker::start();
    let mut client = broker.client();
    let mut request = tool(1, "actions", &json!({}));
    request["params"]["_meta"]["io.modelcontextprotocol/clientInfo"] = json!({"name":"Agent A"});
    client.send(&request).await;
    let stream = broker.register("Agent A", "g1").await;
    let first = broker
        .answer(&json!({"ok":false,"error":{"code":"permission_denied","hint":"call use_desktop with a reason first"}}))
        .await;
    assert_eq!(first, json!({"op":"help","agent":"g1"}));
    let result = client.recv().await;
    assert_eq!(result["result"]["isError"], true);
    assert!(result["result"]["content"][0]["text"].as_str().unwrap().contains("use_desktop"));
    drop(stream);
    client.send(&tool(2, "use_desktop", &json!({"reason":"write a note"}))).await;
    let _second = broker.register("Agent A", "g2").await;
    let access = broker.answer(&json!({"ok":true,"value":{"scope":"separate"}})).await;
    assert_eq!(access, json!({"op":"access","agent":"g2","reason":"write a note"}));
    assert!(client.recv().await["result"]["content"][0]["text"].as_str().unwrap().contains("app.open"));
}

#[tokio::test]
async fn without_a_broker_the_model_reads_how_to_turn_it_on() {
    let mut client = Client::start(Path::new("/nonexistent/broker.sock").to_owned());
    client.send(&tool(1, "windows", &json!({}))).await;
    let result = client.recv().await["result"].clone();
    assert_eq!(result["isError"], true);
    assert!(result["content"][0]["text"].as_str().unwrap().contains("systemctl --user start andromeda-agentd.socket"));
}
