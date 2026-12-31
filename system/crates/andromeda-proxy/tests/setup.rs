//! Setup files, run by the real helper process.

#![allow(clippy::unwrap_used)]

mod common;

use std::sync::atomic::Ordering;
use std::time::{Duration, Instant};

use andromeda_proxy::hub::{Error, Fields};
use andromeda_proxy::keyring::Secret;
use andromeda_proxy::list::Kind;
use andromeda_proxy::state::{Reason, State};
use common::*;
use tokio::io::{AsyncReadExt, AsyncWriteExt};
use tokio::sync::{mpsc, oneshot};

/// Writes `script` and adds it as the proxy in use.
async fn add(world: &World, name: &str, script: &str) -> String {
    let path = world.dir.path().join(name);
    std::fs::write(&path, script).unwrap();
    world.add(&format!("file://{}", path.display()), None, &[]).await
}

#[tokio::test]
async fn a_script_that_loops_allocates_or_throws_ends_within_the_limit_and_nothing_goes_direct() {
    let target = origin("target").await;
    let url = format!("http://{DIRECTLY}:{}/", target.address.port());
    let limit = Duration::from_millis(1200);
    let world = world_with(Options { script_limit: limit, ..Options::default() }).await;
    for (name, script) in [
        ("loop.pac", "function FindProxyForURL() { while (true) {} }"),
        ("loop-outside.pac", "for (;;) {}"),
        ("memory.pac", "function FindProxyForURL() { var a = []; while (true) a.push(new Array(1e6).join('x')); }"),
        ("throw.pac", "function FindProxyForURL() { throw new Error('no'); }"),
        ("syntax.pac", "function ("),
        ("none.pac", "var x = 1;"),
        ("number.pac", "function FindProxyForURL() { return 7; }"),
        ("unknown.pac", "function FindProxyForURL() { return 'SOCKS4 a:1'; }"),
        ("deep.pac", "function FindProxyForURL(u) { return FindProxyForURL(u); }"),
    ] {
        let id = add(&world, name, script).await;
        let started = Instant::now();
        let answer = world.get(&url).await;
        assert!(answer.starts_with("HTTP/1.1 502 "), "{name}: {answer}");
        assert!(answer.ends_with("the setup file of Office could not be used\n"), "{name}: {answer}");
        assert!(started.elapsed() < limit + Duration::from_secs(2), "{name} took {:?}", started.elapsed());
        assert_eq!(world.state(&id), State::Failing(Reason::SetupFile), "{name}");
        world.hub.remove(&id).await.unwrap();
    }
    let missing = world.add("file:///nonexistent/office.pac", None, &[]).await;
    assert!(world.get(&url).await.starts_with("HTTP/1.1 502 "));
    assert_eq!(world.state(&missing), State::Failing(Reason::SetupFile));
    let large = add(&world, "large.pac", &" ".repeat((1 << 20) + 1)).await;
    world.hub.remove(&missing).await.unwrap();
    assert!(world.get(&url).await.starts_with("HTTP/1.1 502 "));
    assert_eq!(world.state(&large), State::Failing(Reason::SetupFile));
    assert_eq!(target.connections(), 0);
}

#[tokio::test]
async fn an_answer_is_followed_in_order_and_a_dead_proxy_gives_way_to_the_next() {
    let target = origin("direct").await;
    let second = http_proxy("second").await;
    let socks = socks_proxy(None).await;
    let dead = dead();
    let world = world().await;
    let script = format!(
        r#"function FindProxyForURL(url, host) {{
            if (dnsDomainIs(host, ".direct.example")) return "DIRECT";
            if (host == "socks.example") return "PROXY {dead}; SOCKS5 {}";
            if (shExpMatch(url, "https://*")) return "PROXY {dead}";
            if (host == "{DIRECTLY}") return "PROXY {dead}; DIRECT";
            return "PROXY {dead}; PROXY {}";
        }}"#,
        socks.at(),
        second.at()
    );
    let id = add(&world, "office.pac", &script).await;
    assert!(world.get("http://site.example/x").await.ends_with("second"));
    assert!(second.seen().starts_with("GET http://site.example/x HTTP/1.1\r\n"));
    let (mut client, head) = world.tunnel("socks.example:8443").await;
    assert!(head.starts_with("HTTP/1.1 200 "), "{head}");
    client.shutdown().await.unwrap();
    assert_eq!(socks.seen(), "name:socks.example:8443\n");
    let through = format!("http://{DIRECTLY}:{}/", target.address.port());
    assert!(world.get(&through).await.ends_with("direct"), "the script allows direct");
    assert_eq!(world.state(&id), State::Failing(Reason::NoAnswer), "the proxy passed over");
    assert!(world.get("http://site.example/x").await.ends_with("second"));
    assert_eq!(world.state(&id), State::InUse, "a proxy that answers ends it");
    assert!(world.tunnel("site.example:443").await.1.starts_with("HTTP/1.1 502 "));
    assert_eq!(world.state(&id), State::Failing(Reason::NoAnswer));
    assert_eq!(target.connections(), 1);
}

#[tokio::test]
async fn the_functions_a_script_may_call_answer_as_browsers_do() {
    let proxy = http_proxy("all true").await;
    let world = world().await;
    let checks = [
        "isPlainHostName('www') && !isPlainHostName('www.a.com')",
        "dnsDomainIs('www.a.com', '.a.com') && !dnsDomainIs('www', '.a.com')",
        "localHostOrDomainIs('www', 'www.a.com') && !localHostOrDomainIs('www.b.com', 'www.a.com')",
        "dnsResolve('localhost') == '127.0.0.1' && dnsResolve('nothing.invalid') === null",
        "isResolvable('localhost') && !isResolvable('nothing.invalid')",
        "isInNet('10.1.2.3', '10.0.0.0', '255.0.0.0') && !isInNet('11.1.2.3', '10.0.0.0', '255.0.0.0')",
        "isInNet('localhost', '127.0.0.0', '255.0.0.0') && !isInNet('nothing.invalid', '0.0.0.0', '0.0.0.0')",
        "/^\\d+\\.\\d+\\.\\d+\\.\\d+$/.test(myIpAddress())",
        "convert_addr('1.2.3.4') == 16909060",
        "dnsDomainLevels('a.b.c') == 2 && dnsDomainLevels('a') == 0",
        "shExpMatch('a.example.com', '*.example.?om') && !shExpMatch('aexample.com', '*.example.com')",
        "shExpMatch('aXbXbc', 'a*b*bc') && shExpMatch('a', 'a*') && !shExpMatch('ab', 'a') && shExpMatch('', '*')",
        "shExpMatch('a+(b).c', 'a+(b).c') && !shExpMatch('aab', 'a+b') && !shExpMatch('abc', 'a.c')",
        "isInNet('192.168.1.7', '192.168.1.0', '255.255.255.0') && !isInNet('192.168.2.7', '192.168.1.0', '255.255.255.0')",
        "isInNet('1.2.3.4', '9.9.9.9', '0.0.0.0') && !isInNet('1.2.3', '1.2.3.0', '255.255.255.0')",
        "weekdayRange('SUN', 'SAT', 'GMT') && weekdayRange(['SUN','MON','TUE','WED','THU','FRI','SAT'][new Date().getDay()])",
        "dateRange(1, 31) && dateRange('JAN', 'DEC', 'GMT') && dateRange(2000, 2999) && !dateRange(1999)",
        "dateRange(1, 'JAN', 2000, 31, 'DEC', 2999) && dateRange('JAN', 2000, 'DEC', 2999)",
        "dateRange(new Date().getDate()) && dateRange(new Date().getFullYear())",
        "timeRange(0, 23) && timeRange(0, 0, 23, 59) && timeRange(0, 0, 0, 23, 59, 59, 'GMT')",
        "timeRange(new Date().getUTCHours(), 'GMT') || timeRange((new Date().getUTCHours()) , 'GMT')",
        "(alert('x'), true) && 'abc'.substr(1) == 'bc'",
    ];
    let lines: Vec<String> = checks
        .iter()
        .enumerate()
        .map(|(i, check)| format!("if (!({check})) return 'PROXY failed.invalid:{}';", i + 1))
        .collect();
    let script =
        format!("function FindProxyForURL(url, host) {{ {} return 'PROXY {}'; }}", lines.join("\n"), proxy.at());
    add(&world, "functions.pac", &script).await;
    let answer = world.get("http://site.example/").await;
    let failed = world.hub.plan("site.example", "http://site.example/").await.ok();
    assert!(answer.ends_with("all true"), "{answer} {:?}", failed.map(|p| p.choices));
}

#[tokio::test]
async fn a_proxy_a_setup_file_names_gets_the_password_only_once_it_asked_and_was_given_it() {
    let value = basic("me");
    let first = guarded_proxy("Basic", value.clone()).await;
    let second = guarded_proxy("Basic", value.clone()).await;
    let socks = socks_proxy(Some(("me", PASSWORD))).await;
    let world = world().await;
    let script = format!(
        r#"function FindProxyForURL(url, host) {{
            if (host == "b.example") return "PROXY {}";
            if (host == "socks.example") return "SOCKS5 {}";
            return "PROXY {}";
        }}"#,
        second.at(),
        socks.at(),
        first.at()
    );
    let id = add(&world, "office.pac", &script).await;
    let get = async |host: &str| world.get(&format!("http://{host}/")).await;
    let signed = |proxy: &Fake| proxy.seen().contains("Proxy-Authorization");

    world.set_password(&id, "me").await;
    assert!(world.signs_in(&id).is_empty(), "nobody has asked");
    assert!(get("a.example").await.starts_with("HTTP/1.1 502 "));
    assert!(get("b.example").await.starts_with("HTTP/1.1 502 "));
    assert!(!signed(&first) && !signed(&second));
    assert_eq!(world.state(&id), State::Failing(Reason::NeedsPassword));
    assert_eq!(world.asks(&id), Some(first.http()), "the first to ask stays until it is answered");

    world.set_password(&id, "me").await;
    assert_eq!((world.signs_in(&id), world.asks(&id)), (vec![first.http()], None));
    assert!(get("a.example").await.ends_with("guarded"));

    assert!(get("b.example").await.starts_with("HTTP/1.1 502 "), "another proxy asks again");
    assert!(world.tunnel("b.example:443").await.1.starts_with("HTTP/1.1 502 "));
    assert!(!signed(&second), "{}", second.seen());
    assert_eq!(world.asks(&id), Some(second.http()));
    assert!(get("a.example").await.ends_with("guarded"), "the first still gets it");
    assert_eq!((world.state(&id), world.asks(&id)), (State::InUse, Some(second.http())));
    world.set_password(&id, "me").await;
    assert!(get("b.example").await.ends_with("guarded"));

    assert!(world.tunnel("socks.example:443").await.1.starts_with("HTTP/1.1 502 "));
    assert_eq!(socks.seen(), "");
    let socks5 = format!("socks5://{}", socks.at());
    assert_eq!(world.asks(&id), Some(socks5.clone()));
    world.set_password(&id, "me").await;
    assert!(world.tunnel("socks.example:443").await.1.starts_with("HTTP/1.1 200 "));
    assert_eq!(world.signs_in(&id), [first.http(), second.http(), socks5]);

    let third = guarded_proxy("Basic", value).await;
    let elsewhere = world.dir.path().join("other.pac");
    std::fs::write(&elsewhere, format!("function FindProxyForURL() {{ return 'PROXY {}'; }}", third.at())).unwrap();
    let link = fields(&format!("file://{}", elsewhere.display()), None, &[]);
    world.hub.change(&id, link).await.unwrap();
    assert!(world.signs_in(&id).is_empty() && world.secrets.items.lock().unwrap().is_empty());
    assert!(get("a.example").await.starts_with("HTTP/1.1 502 "));
    assert!(!signed(&third));
    assert_eq!(world.asks(&id), Some(third.http()));
    world.hub.set_networks(vec!["another".into()]);
    assert_eq!(world.asks(&id), None, "another network starts over");
}

#[tokio::test]
async fn a_password_for_a_proxy_that_is_no_longer_the_one_changes_nothing() {
    let first = guarded_proxy("Basic", basic("me")).await;
    let second = guarded_proxy("Basic", basic("me")).await;
    let world = world().await;
    let refused = async |id: &str, password: &str, hosts: &[String]| {
        let kept = || {
            let list = std::fs::read_to_string(world.dir.path().join("list.json")).unwrap();
            (list, world.secrets.writes.load(Ordering::SeqCst))
        };
        let before = kept();
        for host in hosts {
            let saved = world.hub.set_password(id, "other", Secret::new(password.into()), host).await;
            assert!(matches!(saved, Err(Error::Invalid(_))), "{host:?}: {saved:?}");
        }
        assert_eq!(kept(), before);
    };

    let fixed = world.add(&format!("me:{PASSWORD}@{}", first.at()), None, &[]).await;
    refused(&fixed, "new", &[second.at(), first.http(), String::new()]).await;
    refused(&fixed, "", &[first.at()]).await;
    world.hub.remove(&fixed).await.unwrap();

    let script = format!("function FindProxyForURL() {{ return 'PROXY {}'; }}", first.at());
    let id = add(&world, "office.pac", &script).await;
    refused(&id, "new", &[first.http()]).await;
    assert!(world.get("http://site.example/").await.starts_with("HTTP/1.1 502 "));
    // The page drew before the proxy asked, or shows another one.
    refused(&id, "new", &[String::new(), second.http(), first.at()]).await;
    world.set_password(&id, "me").await;
    assert!(world.get("http://site.example/").await.ends_with("guarded"));
    refused(&id, "new", &[first.http()]).await;
}

#[tokio::test]
async fn a_trusted_proxy_reached_another_way_gets_no_password_until_it_is_given_again() {
    let (proxy, certificate) = either_way_proxy(basic("me")).await;
    let world = world_with(Options { roots: vec![certificate], ..Options::default() }).await;
    let script = format!(
        r#"function FindProxyForURL(url, host) {{
            return (host == "clear.example" ? "PROXY " : "HTTPS ") + "{}";
        }}"#,
        proxy.at()
    );
    let id = add(&world, "office.pac", &script).await;
    let get = async |host: &str| world.get(&format!("http://{host}/")).await;
    let (tls, clear) = (format!("https://{}", proxy.at()), proxy.http());

    assert!(get("site.example").await.starts_with("HTTP/1.1 502 "));
    assert_eq!(world.asks(&id), Some(tls.clone()));
    world.set_password(&id, "me").await;
    assert!(get("site.example").await.ends_with("over tls"));
    assert_eq!(world.signs_in(&id), [tls]);

    proxy.seen.lock().unwrap().clear();
    assert!(get("clear.example").await.starts_with("HTTP/1.1 502 "));
    assert!(proxy.seen().starts_with("GET http://clear.example/ "), "{}", proxy.seen());
    assert!(!proxy.seen().contains("Proxy-Authorization"), "{}", proxy.seen());
    assert_eq!(world.asks(&id), Some(clear));
    assert_eq!(world.state(&id), State::Failing(Reason::NeedsPassword));
}

#[tokio::test]
async fn one_helper_answers_question_after_question_and_ends_after_a_minute_without_one() {
    let started = http_proxy("a new helper").await;
    let kept = http_proxy("the same helper").await;
    let world = world().await;
    let script = format!(
        r#"var asked = 0;
        function FindProxyForURL(url, host) {{
            if (host == "throw.example") throw new Error("no");
            return asked++ ? "PROXY {}" : "PROXY {}";
        }}"#,
        kept.at(),
        started.at()
    );
    add(&world, "office.pac", &script).await;
    let get = async || world.get("http://site.example/").await;

    assert!(get().await.ends_with("a new helper"));
    assert!(get().await.ends_with("the same helper"));
    assert!(world.get("http://throw.example/").await.starts_with("HTTP/1.1 502 "));
    assert!(get().await.ends_with("the same helper"), "an error of the script does not end it");
    pass(50).await;
    assert!(get().await.ends_with("the same helper"));
    pass(50).await;
    assert!(get().await.ends_with("the same helper"), "the minute starts at the last question");
    pass(61).await;
    assert!(get().await.ends_with("a new helper"));

    // An hour on, the file is read again behind the requests, and a changed one is answered by what it says then.
    let newer = http_proxy("the newer file").await;
    let changed = format!("function FindProxyForURL() {{ return 'PROXY {}'; }}", newer.at());
    std::fs::write(world.dir.path().join("office.pac"), changed).unwrap();
    pass(3601).await;
    assert!(get().await.ends_with("a new helper"), "the request that finds it due is answered at once");
    let renewed = async {
        while !get().await.ends_with("the newer file") {
            tokio::time::sleep(Duration::from_millis(20)).await;
        }
    };
    tokio::time::timeout(Duration::from_secs(10), renewed).await.expect("the file was not read again");
}

/// A web server of one setup file: each read of it waits until the test says what comes back.
async fn file_server() -> (String, mpsc::UnboundedReceiver<oneshot::Sender<(u16, String)>>) {
    let listener = tokio::net::TcpListener::bind("127.0.0.1:0").await.unwrap();
    let url = format!("http://{}/proxy.pac", listener.local_addr().unwrap());
    let (asked, reads) = mpsc::unbounded_channel();
    tokio::spawn(async move {
        while let Ok((stream, _)) = listener.accept().await {
            let mut stream = tokio::io::BufReader::new(stream);
            head(&mut stream).await;
            let (say, said) = oneshot::channel::<(u16, String)>();
            asked.send(say).unwrap();
            tokio::spawn(async move {
                let Ok((status, body)) = said.await else { return };
                let response =
                    format!("HTTP/1.1 {status} x\r\nContent-Length: {}\r\nConnection: close\r\n\r\n{body}", body.len());
                stream.write_all(response.as_bytes()).await.unwrap();
                let _ = stream.read(&mut [0]).await;
            });
        }
    });
    (url, reads)
}

#[tokio::test]
async fn a_read_that_fails_keeps_the_last_setup_file_and_holds_no_request_up() {
    let first = http_proxy("first file").await;
    let second = http_proxy("second file").await;
    let file = |proxy: &Fake| format!("function FindProxyForURL() {{ return 'PROXY {}'; }}", proxy.at());
    let (url, mut reads) = file_server().await;
    let world = world().await;
    let id = world.add(&url, Some(Kind::Setup), &[]).await;
    let get = async || world.get("http://site.example/").await;
    let (answer, ()) = tokio::join!(get(), async {
        reads.recv().await.unwrap().send((200, file(&first))).unwrap();
    });
    assert!(answer.ends_with("first file"), "{answer}");

    pass(3601).await;
    // The read that is due hangs.
    let answer = tokio::time::timeout(Duration::from_secs(3), get()).await.expect("a request waited for the file");
    assert!(answer.ends_with("first file"), "{answer}");
    let hung = reads.recv().await.unwrap();
    hung.send((500, String::new())).unwrap();

    // Read again later and later: a sign-in page is no setup file either.
    let next_read = async |reads: &mut mpsc::UnboundedReceiver<oneshot::Sender<(u16, String)>>| {
        for _ in 0..100 {
            pass(30).await;
            assert!(get().await.ends_with("first file"));
            if let Ok(read) = tokio::time::timeout(Duration::from_millis(100), reads.recv()).await {
                return read.unwrap();
            }
        }
        panic!("the file was not read again")
    };
    next_read(&mut reads).await.send((200, "<html>Sign in</html>".into())).unwrap();
    let read = next_read(&mut reads).await;
    assert_eq!(world.state(&id), State::InUse);
    read.send((200, file(&second))).unwrap();
    let renewed = async {
        while !get().await.ends_with("second file") {
            tokio::time::sleep(Duration::from_millis(20)).await;
        }
    };
    tokio::time::timeout(Duration::from_secs(10), renewed).await.expect("the new file was not taken");
}

#[tokio::test]
async fn a_sign_in_page_in_place_of_the_setup_file_holds_only_until_the_next_try() {
    let proxy = http_proxy("from the file").await;
    let file = format!("function FindProxyForURL() {{ return 'PROXY {}'; }}", proxy.at());
    let (url, mut reads) = file_server().await;
    let world = world().await;
    let id = world.add(&url, Some(Kind::Setup), &[]).await;
    let get = async || world.get("http://site.example/").await;
    let failing = State::Failing(Reason::SetupFile);
    let (answer, ()) = tokio::join!(get(), async {
        reads.recv().await.unwrap().send((200, "<html>Sign in</html>".into())).unwrap();
    });
    assert!(answer.starts_with("HTTP/1.1 502 "), "{answer}");
    assert_eq!(world.state(&id), failing);
    assert!(get().await.starts_with("HTTP/1.1 502 "));
    assert!(reads.try_recv().is_err(), "tried again at once");

    // Each later try starts behind a request that does not wait for it, five seconds after the one before.
    // The second step of the clock is for a try that was still under way at the first.
    let next_try = async |reads: &mut mpsc::UnboundedReceiver<oneshot::Sender<(u16, String)>>| {
        for _ in 0..2 {
            pass(5).await;
            let answer = tokio::time::timeout(Duration::from_secs(3), get()).await.expect("a request waited");
            assert!(answer.starts_with("HTTP/1.1 502 "), "{answer}");
            if let Ok(read) = tokio::time::timeout(Duration::from_millis(500), reads.recv()).await {
                return read.unwrap();
            }
        }
        panic!("the file was not tried again")
    };
    for page in ["<html>Sign in</html>", "<html>Still</html>", "<html>Still</html>"] {
        next_try(&mut reads).await.send((200, page.into())).unwrap();
    }
    // Signed in. The good read ends the failure without another request.
    next_try(&mut reads).await.send((200, file)).unwrap();
    let cleared = async {
        while world.state(&id) != State::InUse {
            tokio::time::sleep(Duration::from_millis(20)).await;
        }
    };
    tokio::time::timeout(Duration::from_secs(10), cleared).await.expect("still failing after a good read");
    assert!(get().await.ends_with("from the file"));
}

#[tokio::test]
async fn a_setup_file_that_answers_ends_its_own_failure_and_no_other() {
    let target = origin("direct").await;
    let nothing = dead();
    let world = world().await;
    let script = format!(
        r#"function FindProxyForURL(url, host) {{
            if (url.indexOf("/throw") > 0) throw new Error("no");
            return url.indexOf("/proxy") > 0 ? "PROXY {nothing}" : "DIRECT";
        }}"#
    );
    let id = add(&world, "office.pac", &script).await;
    let get = async |path: &str| world.get(&format!("http://{DIRECTLY}:{}/{path}", target.address.port())).await;

    assert!(get("throw").await.starts_with("HTTP/1.1 502 "));
    assert_eq!(world.state(&id), State::Failing(Reason::SetupFile));
    assert!(get("").await.ends_with("direct"));
    assert_eq!(world.state(&id), State::InUse);
    assert!(get("proxy").await.starts_with("HTTP/1.1 502 "));
    assert!(get("").await.ends_with("direct"));
    assert_eq!(world.state(&id), State::Failing(Reason::NoAnswer), "a failure of the proxy stays");
}

#[tokio::test]
async fn an_edit_that_keeps_the_link_keeps_the_setup_file() {
    let proxy = http_proxy("from the file").await;
    let file = format!("function FindProxyForURL() {{ return 'PROXY {}'; }}", proxy.at());
    let (url, mut reads) = file_server().await;
    let world = world().await;
    let id = world.add(&url, Some(Kind::Setup), &[]).await;
    let get = async || world.get("http://site.example/").await;
    let (answer, ()) = tokio::join!(get(), async {
        reads.recv().await.unwrap().send((200, file)).unwrap();
    });
    assert!(answer.ends_with("from the file"), "{answer}");

    let kept = async |after: &str| {
        let answer = tokio::time::timeout(Duration::from_secs(3), get()).await;
        let answer = answer.unwrap_or_else(|_| panic!("the file is read again after {after}"));
        assert!(answer.ends_with("from the file"), "{after}: {answer}");
    };
    let renamed = Fields {
        name: Some("Elsewhere".into()),
        networks: Some(Vec::new()),
        direct: Some(vec!["*.internal".into()]),
        ..Fields::default()
    };
    world.hub.change(&id, renamed).await.unwrap();
    kept("a new name, networks and patterns").await;
    world.set_password(&id, "me").await;
    kept("a new sign-in").await;
    world.hub.switch(&id, false).await.unwrap();
    world.hub.switch(&id, true).await.unwrap();
    kept("off and on").await;
    assert!(reads.try_recv().is_err());
}

#[tokio::test]
async fn going_direct_neither_clears_a_proxys_failure_nor_counts_as_its_success() {
    let target = origin("direct").await;
    let nothing = dead();
    let world = world().await;
    let script = format!(
        r#"function FindProxyForURL(url, host) {{
            return url.indexOf("/fallback") > 0 ? "PROXY {nothing}; DIRECT" : "DIRECT";
        }}"#
    );
    let id = add(&world, "office.pac", &script).await;
    let at = format!("{DIRECTLY}:{}", target.address.port());
    let failing = State::Failing(Reason::NoAnswer);

    assert!(world.get(&format!("http://{at}/")).await.ends_with("direct"));
    assert_eq!(world.state(&id), State::InUse);
    assert!(world.get(&format!("http://{at}/fallback")).await.ends_with("direct"));
    assert_eq!(world.state(&id), failing);
    assert!(world.get(&format!("http://{at}/")).await.ends_with("direct"));
    assert_eq!(world.state(&id), failing, "a direct answer");
    let (_tunnel, head) = world.tunnel(&at).await;
    assert!(head.starts_with("HTTP/1.1 200 "), "{head}");
    assert_eq!(world.state(&id), failing, "a direct tunnel");
    assert!(world.get(&format!("http://{DIRECTLY}:1/")).await.starts_with("HTTP/1.1 502 "));
    assert_eq!(world.state(&id), failing, "a server that is not there");
}

#[tokio::test]
async fn a_proxy_that_could_not_be_reached_is_tried_last_for_a_minute() {
    let second = http_proxy("second").await;
    let (one, two, three) = (dead(), dead(), dead());
    let world = world().await;
    let script = format!(
        r#"function FindProxyForURL(url, host) {{
            if (host == "one.example") return "PROXY {one}; PROXY {second}; DIRECT";
            if (host == "two.example") return "PROXY {two}; PROXY {second}";
            if (host == "three.example") return "PROXY {three}; PROXY {second}";
            return "PROXY {three}";
        }}"#,
        second = second.at()
    );
    add(&world, "office.pac", &script).await;
    let get = async |host: &str| world.get(&format!("http://{host}.example/")).await;

    assert!(get("one").await.ends_with("second"));
    let _one = http_proxy_at(one, "one");
    assert!(get("one").await.ends_with("second"), "found dead a moment ago");
    pass(61).await;
    assert!(get("one").await.ends_with("one"), "a minute on, the script's order stands");

    assert!(get("two").await.ends_with("second"));
    let _two = http_proxy_at(two, "two");
    assert!(get("two").await.ends_with("second"));
    world.hub.set_networks(vec!["another".into()]);
    assert!(get("two").await.ends_with("two"), "another network starts over");

    assert!(get("three").await.ends_with("second"));
    let _three = http_proxy_at(three, "three");
    // With no other to try it is tried all the same, and it answers.
    assert!(get("four").await.ends_with("three"));
    assert!(get("three").await.ends_with("three"), "once it answered it is not put last");
}

#[tokio::test]
async fn a_script_that_hangs_or_breaks_a_limit_fails_only_its_own_question() {
    let proxy = http_proxy("answered").await;
    let limit = Duration::from_secs(3);
    let world = world_with(Options { script_limit: limit, ..Options::default() }).await;
    let script = format!(
        r#"function FindProxyForURL(url, host) {{
            if (host == "hang.example") while (true) {{}}
            if (host == "big.example") {{ var a = []; while (true) a.push(new Array(1e6).join('x')); }}
            return "PROXY {}";
        }}"#,
        proxy.at()
    );
    let id = add(&world, "office.pac", &script).await;
    let get = async |host: &str| world.get(&format!("http://{host}/")).await;
    assert!(get("site.example").await.ends_with("answered"));

    // More of them than there are helpers.
    let hung = futures_util::future::join_all((0..10).map(|_| get("hang.example")));
    let others = async {
        tokio::task::yield_now().await;
        for host in ["a.example", "b.example", "c.example"] {
            assert!(get(host).await.ends_with("answered"), "{host}");
        }
    };
    tokio::pin!(hung);
    let answers = tokio::select! {
        biased;
        _ = &mut hung => panic!("the others waited for the script that hangs"),
        () = others => hung.await,
    };
    assert!(answers.iter().all(|a| a.starts_with("HTTP/1.1 502 ")), "{answers:?}");
    assert_eq!(world.state(&id), State::Failing(Reason::SetupFile));
    assert!(get("site.example").await.ends_with("answered"), "after the hung helper ended");
    assert!(get("big.example").await.starts_with("HTTP/1.1 502 "));
    assert!(get("site.example").await.ends_with("answered"), "after one ran out of memory");
}

#[tokio::test]
async fn a_setup_file_is_fetched_past_any_proxy_and_again_after_a_network_change() {
    let proxy = http_proxy("from the file").await;
    let listener = tokio::net::TcpListener::bind("127.0.0.1:0").await.unwrap();
    let address = listener.local_addr().unwrap();
    let body = format!("function FindProxyForURL() {{ return 'PROXY {}'; }}", proxy.at());
    let (asked, mut requests) = tokio::sync::mpsc::unbounded_channel();
    tokio::spawn(async move {
        while let Ok((stream, _)) = listener.accept().await {
            let mut stream = tokio::io::BufReader::new(stream);
            asked.send(head(&mut stream).await).unwrap();
            let response =
                format!("HTTP/1.1 200 OK\r\nContent-Length: {}\r\nConnection: close\r\n\r\n{body}", body.len());
            stream.write_all(response.as_bytes()).await.unwrap();
            let _ = stream.read(&mut [0]).await;
        }
    });
    let world = world().await;
    world.add(&format!("http://{address}/proxy.pac"), Some(Kind::Setup), &[]).await;
    for _ in 0..2 {
        assert!(world.get("http://site.example/").await.ends_with("from the file"));
    }
    assert!(requests.try_recv().unwrap().starts_with("GET /proxy.pac HTTP/1.1\r\n"));
    assert!(requests.try_recv().is_err(), "read once");
    world.hub.set_networks(vec!["another".into()]);
    assert!(world.get("http://site.example/").await.ends_with("from the file"));
    assert!(requests.try_recv().is_ok(), "read again on the new network");
}
