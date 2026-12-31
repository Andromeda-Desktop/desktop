//! What the setup file helpers may take of the computer. A binary of its own, so that every helper it counts is
//! its test's.

#![allow(clippy::unwrap_used)]

mod common;

use std::collections::HashMap;
use std::time::Duration;

use common::*;
use futures_util::future::join_all;

/// The helpers running now, each with how willingly the kernel kills it for memory.
fn helpers() -> HashMap<u32, String> {
    let mine = std::process::id().to_string();
    let processes = std::fs::read_dir("/proc").unwrap();
    processes
        .filter_map(|entry| {
            let pid: u32 = entry.ok()?.file_name().to_str()?.parse().ok()?;
            let read = |name: &str| std::fs::read_to_string(format!("/proc/{pid}/{name}")).ok();
            let stat = read("stat")?;
            let parent = stat.rsplit_once(')')?.1.split_whitespace().nth(1)?;
            (parent == mine && read("cmdline")?.contains("\0resolve")).then_some((pid, read("oom_score_adj")?))
        })
        .collect()
}

#[tokio::test]
async fn helpers_stay_few_and_small_and_are_killed_first() {
    let proxy = http_proxy("answered").await;
    let world = world_with(Options { script_limit: Duration::from_secs(20), ..Options::default() }).await;
    let script = format!(
        r#"function FindProxyForURL(url, host) {{
            if (dnsDomainIs(host, ".slow")) {{ var until = Date.now() + 1500; while (Date.now() < until) {{}} }}
            if (host == "hoard.example") var kept = new ArrayBuffer(180 * 1048576);
            return "PROXY {}";
        }}"#,
        proxy.at()
    );
    let path = world.dir.path().join("office.pac");
    std::fs::write(&path, script).unwrap();
    world.add(&format!("file://{}", path.display()), None, &[]).await;
    let get = async |host: String| world.get(&format!("http://{host}/")).await;

    let slow = join_all((0..10).map(|i| get(format!("{i}.slow"))));
    tokio::pin!(slow);
    let mut most = 0;
    let answers = loop {
        tokio::select! {
            answers = &mut slow => break answers,
            () = tokio::time::sleep(Duration::from_millis(50)) => {
                let running = helpers();
                most = most.max(running.len());
                // One that only just started has not lowered itself yet.
                let settled = running.values().filter(|score| score.trim() == "1000").count();
                assert!(running.len() < 2 || settled > 0, "{running:?}");
            }
        }
    };
    assert!(answers.iter().any(|answer| answer.ends_with("answered")), "{answers:?}");
    assert_eq!(most, 4, "helpers at once");
    let running = helpers();
    assert!(!running.is_empty() && running.values().all(|score| score.trim() == "1000"), "{running:?}");

    let answer = get("hoard.example".into()).await;
    assert!(answer.starts_with("HTTP/1.1 502 "), "{answer}");
    assert!(get("site.example".into()).await.ends_with("answered"), "after one ran out of memory");
}
