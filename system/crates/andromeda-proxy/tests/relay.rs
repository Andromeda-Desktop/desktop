//! The relay through its port, against fake proxies and servers.

#![allow(clippy::unwrap_used)]

mod common;

use std::sync::Arc;
use std::sync::atomic::{AtomicUsize, Ordering};
use std::time::Duration;

use andromeda_proxy::dial::Resolve;
use andromeda_proxy::hub::Fields;
use andromeda_proxy::keyring::Secret;
use andromeda_proxy::list::Kind;
use andromeda_proxy::relay::Owner;
use andromeda_proxy::state::{Reason, State};
use common::*;
use futures_util::FutureExt as _;
use tokio::io::{AsyncReadExt, AsyncWriteExt};

#[tokio::test]
async fn a_dead_proxy_never_turns_into_a_direct_connection() {
    let target = origin("target").await;
    let port = target.address.port();
    let world = world().await;
    let url = format!("http://{DIRECTLY}:{port}/");
    assert!(world.get(&url).await.ends_with("target"), "the target is reachable without a proxy");
    let dead = dead();
    for kind in [Kind::Http, Kind::Https, Kind::Socks5] {
        let id = world.add(&dead.to_string(), Some(kind), &[]).await;
        for _ in 0..2 {
            let answer = world.get(&url).await;
            assert!(answer.starts_with("HTTP/1.1 502 "), "{kind:?}: {answer}");
            assert!(answer.ends_with("the proxy Office does not answer\n"), "{answer}");
            let (_, head) = world.tunnel(&format!("{DIRECTLY}:{port}")).await;
            assert!(head.starts_with("HTTP/1.1 502 "), "{kind:?}: {head}");
        }
        assert_eq!(world.state(&id), State::Failing(Reason::NoAnswer));
        world.hub.remove(&id).await.unwrap();
    }
    assert_eq!(target.connections(), 1);
}

#[tokio::test]
async fn the_sign_in_reaches_the_proxy_with_a_password_and_nothing_else() {
    let target = origin("target").await;
    let proxy = http_proxy("proxy").await;
    let world = world().await;
    let request = |url: &str| {
        format!(
            "GET {url} HTTP/1.1\r\nHost: x\r\nProxy-Authorization: Basic Y2xpZW50OjE=\r\n\
             Proxy-Connection: keep-alive\r\nproxy-foo: 1\r\nConnection: close, X-Hop\r\nX-Hop: 1\r\nX-Kept: yes\r\n\r\n"
        )
    };
    let id = world.add(&proxy.at(), None, &[]).await;
    assert!(world.send(&request("http://site.example/a?b=1")).await.ends_with("proxy"));
    assert!(proxy.seen().starts_with("GET http://site.example/a?b=1 HTTP/1.1\r\nHost: site.example\r\n"));
    assert!(!proxy.seen().to_lowercase().contains("proxy-") && !proxy.seen().contains("X-Hop"), "{}", proxy.seen());
    assert!(proxy.seen().contains("X-Kept: yes\r\n"));

    world.set_password(&id, "me").await;
    proxy.seen.lock().unwrap().clear();
    world.send(&request("http://site.example/")).await;
    let (mut client, head) = world.tunnel("site.example:443").await;
    assert!(head.starts_with("HTTP/1.1 200 "), "{head}");
    client.shutdown().await.unwrap();
    assert_eq!(rest(&mut client).await, "got:");
    let expected = format!("Proxy-Authorization: {}\r\n", basic("me"));
    let seen = proxy.seen.lock().unwrap().clone();
    assert_eq!(seen.len(), 2);
    for head in seen {
        assert_eq!(head.matches("Proxy-").count(), 1, "{head}");
        assert!(head.contains(&expected), "{head}");
    }

    // This computer goes direct with the same proxy in use.
    let answer = world.send(&request(&format!("http://{}/path", target.at()))).await;
    assert!(answer.ends_with("target"), "{answer}");
    assert!(target.seen().starts_with("GET /path HTTP/1.1\r\n"), "{}", target.seen());
    assert!(!target.seen().to_lowercase().contains("proxy-"), "{}", target.seen());

    world.take_password(&id).await;
    proxy.seen.lock().unwrap().clear();
    world.send(&request("http://site.example/")).await;
    assert!(!proxy.seen().contains("Proxy-Authorization"));
    world.hub.remove(&id).await.unwrap();

    // Past a SOCKS proxy the bytes reach the server itself.
    let socks = socks_web_proxy(Some(("me", PASSWORD))).await;
    world.add(&format!("socks5://me:{PASSWORD}@{}", socks.at()), None, &[]).await;
    assert!(world.send(&request("http://site.example/")).await.ends_with("web"));
    assert!(socks.seen().contains("GET / HTTP/1.1\r\n"), "{}", socks.seen());
    assert!(!socks.seen().to_lowercase().contains("proxy-"), "{}", socks.seen());
}

#[tokio::test]
async fn another_host_port_or_kind_drops_the_password() {
    let first = guarded_proxy("Basic", basic("me")).await;
    let second = http_proxy("second").await;
    let world = world().await;
    let id = world.add(&format!("me:{PASSWORD}@{}", first.at()), None, &[]).await;
    let get = async || world.get("http://site.example/").await;
    assert!(get().await.ends_with("guarded"));

    let renamed = Fields {
        name: Some("Head office".into()),
        direct: Some(vec!["*.office.example".into()]),
        networks: Some(Vec::new()),
        ..Fields::default()
    };
    world.hub.change(&id, renamed).await.unwrap();
    assert!(get().await.ends_with("guarded"), "a name and patterns keep it");
    assert_eq!(world.signs_in(&id), [first.http()]);

    world.hub.change(&id, fields(&second.at(), None, &[])).await.unwrap();
    assert!(get().await.ends_with("second"));
    let (_, head) = world.tunnel("site.example:443").await;
    assert!(head.starts_with("HTTP/1.1 200 "), "{head}");
    assert!(!second.seen().contains("Proxy-Authorization"), "{}", second.seen());
    assert!(world.signs_in(&id).is_empty() && world.secrets.items.lock().unwrap().is_empty());

    world.hub.change(&id, fields(&first.at(), None, &[])).await.unwrap();
    assert!(get().await.starts_with("HTTP/1.1 502 "), "going back does not bring it back");
    assert_eq!((world.state(&id), world.asks(&id)), (State::Failing(Reason::NeedsPassword), None));

    for kind in [Kind::Https, Kind::Socks5] {
        world.set_password(&id, "me").await;
        assert_eq!(world.signs_in(&id), [first.http()]);
        world.hub.change(&id, Fields { kind: Some(kind), ..Fields::default() }).await.unwrap();
        assert!(world.signs_in(&id).is_empty() && world.secrets.items.lock().unwrap().is_empty(), "{kind:?}");
        world.hub.change(&id, Fields { kind: Some(Kind::Http), ..Fields::default() }).await.unwrap();
    }

    // Typed with the new address, it is meant for it.
    second.seen.lock().unwrap().clear();
    world.hub.change(&id, fields(&format!("me:{PASSWORD}@{}", second.at()), None, &[])).await.unwrap();
    assert!(get().await.ends_with("second"));
    assert!(second.seen().contains(&format!("Proxy-Authorization: {}\r\n", basic("me"))), "{}", second.seen());
}

#[tokio::test]
async fn a_network_change_moves_the_next_request_of_an_open_connection() {
    let target = origin("direct").await;
    let office = http_proxy("office").await;
    let other = http_proxy("other").await;
    let world = world().await;
    world.add(&office.at(), None, &["office-uuid"]).await;
    let request = format!("GET http://{DIRECTLY}:{}/ HTTP/1.1\r\nHost: x\r\n\r\n", target.address.port());
    let mut client = world.connect().await;
    let ask = async |client: &mut _| {
        AsyncWriteExt::write_all(client, request.as_bytes()).await.unwrap();
        response(client).await.1
    };
    assert_eq!(ask(&mut client).await, "direct");
    world.hub.set_networks(vec!["office-uuid".into()]);
    assert_eq!(ask(&mut client).await, "office");
    let everywhere = world.add(&other.at(), None, &[]).await;
    assert_eq!(ask(&mut client).await, "office", "the named network wins");
    world.hub.set_networks(vec!["vpn-uuid".into(), "home-uuid".into()]);
    assert_eq!(ask(&mut client).await, "other");
    world.hub.set_networks(vec!["vpn-uuid".into(), "office-uuid".into()]);
    assert_eq!(ask(&mut client).await, "office", "the connection under a VPN counts");
    world.hub.set_networks(Vec::new());
    world.hub.switch(&everywhere, false).await.unwrap();
    assert_eq!(ask(&mut client).await, "direct");
}

#[tokio::test]
async fn only_this_user_and_root_pass() {
    for (owner, allowed) in [(Some(own_uid()), true), (Some(0), true), (Some(own_uid() + 1), false), (None, false)] {
        let options = Options { owner: Arc::new(move |_, _| Ok(owner)), ..Options::default() };
        let target = origin("target").await;
        let world = world_with(options).await;
        let answer = world.get(&format!("http://{}/", target.at())).await;
        assert_eq!(answer.ends_with("target"), allowed, "{owner:?}: {answer}");
        assert_eq!(answer.starts_with("HTTP/1.1 403 "), !allowed, "{owner:?}: {answer}");
        let (_, head) = world.tunnel(&target.at()).await;
        assert_eq!(head.starts_with("HTTP/1.1 200 "), allowed, "{head}");
        assert_eq!(target.connections() > 0, allowed, "{owner:?}");
    }
    let options = Options { owner: Arc::new(|_, _| Err(std::io::ErrorKind::Other.into())), ..Options::default() };
    assert!(world_with(options).await.get("http://127.0.0.1:9/").await.starts_with("HTTP/1.1 403 "));
}

#[tokio::test]
async fn another_users_connections_are_turned_away_at_once_and_few_at_a_time() {
    let options = Options { owner: Arc::new(|_, _| Ok(Some(own_uid() + 1))), ..Options::default() };
    let world = world_with(options).await;
    let mut held = Vec::new();
    for _ in 0..20 {
        held.push(world.connect().await);
    }
    let mut answered = 0;
    for client in &mut held {
        let answer = rest(client).await;
        if answer.starts_with("HTTP/1.1 403 ") {
            answered += 1;
        } else {
            assert_eq!(answer, "");
        }
    }
    assert_eq!(answered, 8);

    // One that goes on sending is cut off all the same.
    let mut client = world.connect().await;
    let sending = async {
        while client.write_all(b"x").await.is_ok() {
            tokio::time::sleep(Duration::from_millis(100)).await;
        }
    };
    tokio::time::timeout(Duration::from_secs(5), sending).await.expect("a refused client still holds its connection");
}

#[tokio::test]
async fn a_proxy_that_takes_a_connection_and_says_nothing_is_not_taken_for_failing() {
    let (silent, _held) = held_server().await;
    let world = world().await;
    for kind in [Kind::Http, Kind::Socks5] {
        let id = world.add(&silent.at(), Some(kind), &[]).await;
        let (_, head) = world.tunnel("site.example:443").await;
        assert!(head.starts_with("HTTP/1.1 502 "), "{kind:?}: {head}");
        assert_eq!(world.state(&id), State::InUse, "{kind:?}");
        world.hub.remove(&id).await.unwrap();
    }
}

/// Sends through a tunnel, stops sending, and reads what comes back.
async fn exchange(world: &World, target: &str) -> String {
    let (mut client, head) = world.tunnel(target).await;
    assert!(head.starts_with("HTTP/1.1 200 "), "{target}: {head}");
    client.write_all(b"ping").await.unwrap();
    client.shutdown().await.unwrap();
    rest(&mut client).await
}

#[tokio::test]
async fn tunnels_carry_both_ways_through_every_kind_of_route_and_pass_a_half_close() {
    let http = http_proxy("http").await;
    let (tls, certificate) = tls_proxy("tls").await;
    let socks = socks_proxy(None).await;
    let signed = socks_proxy(Some(("me", PASSWORD))).await;
    let world = world_with(Options { roots: vec![certificate], ..Options::default() }).await;
    for (address, kind) in [(&http, Kind::Http), (&tls, Kind::Https), (&socks, Kind::Socks5)] {
        let id = world.add(&address.at(), Some(kind), &[]).await;
        assert_eq!(exchange(&world, "site.example:443").await, "got:ping", "{kind:?}");
        assert_eq!(world.state(&id), State::InUse);
        world.hub.remove(&id).await.unwrap();
    }
    assert_eq!(socks.seen(), "name:site.example:443\n", "the proxy resolves names");

    let id = world.add(&format!("socks5://me:{PASSWORD}@{}", signed.at()), None, &[]).await;
    assert_eq!(exchange(&world, "10.1.2.3:22").await, "got:ping");
    assert_eq!(signed.seen(), "10.1.2.3:22\n");
    world.save_password(&id, "me", "wrong").await;
    assert!(world.tunnel("site.example:443").await.1.starts_with("HTTP/1.1 502 "));
    assert_eq!(world.state(&id), State::Failing(Reason::WrongPassword));
    world.take_password(&id).await;
    assert!(world.tunnel("site.example:443").await.1.starts_with("HTTP/1.1 502 "));
    assert_eq!(world.state(&id), State::Failing(Reason::NeedsPassword));
    world.hub.remove(&id).await.unwrap();

    let target = origin("direct").await;
    let (mut client, _) = world.tunnel(&target.at()).await;
    client.write_all(b"GET / HTTP/1.1\r\n\r\n").await.unwrap();
    client.shutdown().await.unwrap();
    assert!(rest(&mut client).await.ends_with("direct"), "the server's answer after the client stopped sending");
}

#[tokio::test]
async fn a_refused_sign_in_names_its_reason_and_the_next_success_ends_it() {
    let world = world().await;
    for (scheme, password, reason, words) in [
        ("Basic realm=x", None, Reason::NeedsPassword, "needs a name and password"),
        ("Basic realm=x", Some("wrong"), Reason::WrongPassword, "refused the name and password"),
        ("NTLM", None, Reason::WindowsSignIn, "wants a Windows sign-in"),
        ("Negotiate", Some("wrong"), Reason::WindowsSignIn, "wants a Windows sign-in"),
    ] {
        let proxy = guarded_proxy(scheme, basic("me")).await;
        let id = world.add(&proxy.at(), None, &[]).await;
        if let Some(password) = password {
            world.save_password(&id, "me", password).await;
        }
        for answer in [world.get("http://site.example/").await, world.tunnel("site.example:443").await.1] {
            assert!(answer.starts_with("HTTP/1.1 502 "), "{answer}");
            assert!(!answer.contains("Proxy-Authenticate"), "{answer}");
        }
        assert!(world.get("http://site.example/").await.contains(words));
        assert_eq!(world.state(&id), State::Failing(reason), "{scheme}");
        if scheme.starts_with("Basic") {
            world.set_password(&id, "me").await;
            assert!(world.get("http://site.example/").await.ends_with("guarded"));
            assert_eq!(world.state(&id), State::InUse);
            // A keyring that locks after a restart of the proxy's settings needs the user.
            world.secrets.locked.store(true, std::sync::atomic::Ordering::Relaxed);
            world.hub.change(&id, fields(&proxy.at(), None, &["n"])).await.unwrap();
            world.hub.set_networks(vec!["n".into()]);
            assert!(world.get("http://site.example/").await.contains("needs a name and password"));
            assert_eq!(world.state(&id), State::Failing(Reason::NeedsPassword));
            world.secrets.locked.store(false, std::sync::atomic::Ordering::Relaxed);
            assert!(world.get("http://site.example/").await.ends_with("guarded"), "unlocked, it works again");
            world.hub.set_networks(Vec::new());
        }
        world.hub.remove(&id).await.unwrap();
    }
}

#[tokio::test]
async fn what_follows_an_upgrade_in_one_packet_arrives_both_ways() {
    let server = upgrader("server first;").await;
    let world = world().await;
    let request =
        format!("GET http://{}/ HTTP/1.1\r\nConnection: Upgrade\r\nUpgrade: x\r\n\r\nclient first", server.at());
    let mut client = world.connect().await;
    client.write_all(request.as_bytes()).await.unwrap();
    client.shutdown().await.unwrap();
    let answer = rest(&mut client).await;
    assert!(answer.starts_with("HTTP/1.1 101 "), "{answer}");
    assert!(answer.ends_with("\r\n\r\nserver first;got:client first"), "{answer}");
}

#[tokio::test]
async fn an_address_that_hangs_does_not_hold_up_the_next_one() {
    let (_listener, _filler, hung) = hanging_address().await;
    let target = origin("target").await;
    let proxy = http_proxy("proxy").await;
    let (server, gateway) = (target.address, proxy.address);
    let resolve: Resolve = Arc::new(move |host, _| {
        let live = if host == "proxy.test" { gateway } else { server };
        async move { Ok(vec![hung, live]) }.boxed()
    });
    let world = world_with(Options { resolve: Some(resolve), ..Options::default() }).await;
    // Well within the two seconds a connect may take.
    let answer = world.get("http://two.test/").await;
    assert!(answer.ends_with("target"), "{answer}");
    world.add("proxy.test:3128", None, &[]).await;
    let answer = world.get("http://site.example/").await;
    assert!(answer.ends_with("proxy"), "{answer}");
}

#[tokio::test]
async fn a_request_ends_when_its_client_leaves_and_waits_while_it_only_stopped_sending() {
    let (server, mut held) = held_server().await;
    let looks = Arc::new(AtomicUsize::new(0));
    let counted = looks.clone();
    let owner: Owner = Arc::new(move |peer, local| {
        counted.fetch_add(1, Ordering::SeqCst);
        andromeda_proxy::peer::owner(peer, local)
    });
    let world = world_with(Options { owner, ..Options::default() }).await;
    let id = world.add(&server.at(), None, &[]).await;
    let get = "GET http://site.example/ HTTP/1.1\r\n\r\n";

    // Before the answer began, and while it is under way.
    for begun in ["", "HTTP/1.1 200 OK\r\nContent-Length: 100\r\n\r\npart"] {
        let mut client = world.connect().await;
        client.write_all(get.as_bytes()).await.unwrap();
        let mut upstream = held.recv().await.unwrap();
        upstream.write_all(begun.as_bytes()).await.unwrap();
        drop(client);
        assert_eq!(rest(&mut upstream).await, "", "the exchange goes on");
        assert_eq!(world.state(&id), State::InUse, "it was counted against the proxy");
    }

    let mut client = world.connect().await;
    client.write_all(get.as_bytes()).await.unwrap();
    client.shutdown().await.unwrap();
    let mut upstream = held.recv().await.unwrap();
    // The first look is the one at the connect.
    let before = looks.load(Ordering::SeqCst);
    while looks.load(Ordering::SeqCst) < before + 2 {
        tokio::time::sleep(Duration::from_millis(50)).await;
    }
    upstream.write_all(b"HTTP/1.1 200 OK\r\nContent-Length: 4\r\n\r\nlate").await.unwrap();
    assert!(rest(&mut client).await.ends_with("\r\n\r\nlate"));

    // A body that stops short can never be answered.
    let mut client = world.connect().await;
    let cut = "POST http://site.example/ HTTP/1.1\r\nContent-Length: 10\r\n\r\nabc";
    client.write_all(cut.as_bytes()).await.unwrap();
    client.shutdown().await.unwrap();
    let mut upstream = held.recv().await.unwrap();
    assert!(rest(&mut client).await.starts_with("HTTP/1.1 400 "));
    assert_eq!(rest(&mut upstream).await, "abc");
    assert_eq!(world.state(&id), State::InUse);
}

#[tokio::test]
async fn an_answer_before_the_upload_ended_reaches_the_client() {
    let (server, mut held) = held_server().await;
    let world = world().await;
    let length = 16 << 20;
    let (mut read, mut write) = world.connect().await.into_inner().into_split();
    let start = format!("POST http://{}/ HTTP/1.1\r\nContent-Length: {length}\r\n\r\n", server.at());
    let upload = tokio::spawn(async move {
        write.write_all(start.as_bytes()).await?;
        write.write_all(&vec![0; length]).await?;
        write.shutdown().await
    });
    let mut upstream = held.recv().await.unwrap();
    let refusal = "HTTP/1.1 413 Content Too Large\r\nContent-Length: 3\r\n\r\nbig";
    upstream.write_all(refusal.as_bytes()).await.unwrap();
    let answer = rest(&mut read).await;
    assert!(answer.starts_with("HTTP/1.1 413 ") && answer.ends_with("big"), "{answer}");
    assert!(answer.contains("\r\nConnection: close\r\n"), "{answer}");
    upload.await.unwrap().expect("the client's upload was reset");
}

#[tokio::test]
async fn bodies_pass_as_framed_and_one_connection_takes_many_requests() {
    let target = origin("").await;
    let world = world().await;
    let url = format!("http://{}/", target.at());
    let mut client = world.connect().await;
    let large = "x".repeat(1 << 20);
    for body in ["first", &large, "", "last"] {
        let head = format!("POST {url} HTTP/1.1\r\nHost: x\r\nContent-Length: {}\r\n\r\n", body.len());
        let (mut read, mut write) = client.get_mut().split();
        let send = async { write.write_all(&[head.as_bytes(), body.as_bytes()].concat()).await.unwrap() };
        let receive = async {
            let mut buffered = tokio::io::BufReader::new(&mut read);
            let head = common::head(&mut buffered).await;
            let mut answered = vec![0; content_length(&head)];
            buffered.read_exact(&mut answered).await.unwrap();
            (head, answered)
        };
        let ((), (head, answered)) = tokio::join!(send, receive);
        assert!(head.starts_with("HTTP/1.1 200 ") && answered == body.as_bytes(), "{head}");
    }
    assert_eq!(target.connections(), 1, "the server's connection is kept too");

    // Two requests at once: each gets its own answer, in order.
    let two = format!("GET {url}one HTTP/1.1\r\n\r\nGET {url}two HTTP/1.1\r\nConnection: close\r\n\r\n");
    let answers = world.send(&two).await;
    assert_eq!(answers.matches("HTTP/1.1 200 ").count(), 2, "{answers}");
    assert!(target.seen().contains("GET /one ") && target.seen().contains("GET /two "));
}

#[tokio::test]
async fn what_is_not_a_proxy_request_is_refused() {
    let world = world().await;
    for (request, status) in [
        ("GET /local HTTP/1.1\r\nHost: x\r\n\r\n".to_owned(), "400"),
        ("GET https://site.example/ HTTP/1.1\r\n\r\n".to_owned(), "400"),
        ("CONNECT site.example HTTP/1.1\r\n\r\n".to_owned(), "400"),
        (format!("GET http://a/ HTTP/1.1\r\nX: {}\r\n\r\n", "a".repeat(70_000)), "431"),
        // The relay as its own destination must not feed itself.
        (format!("CONNECT 127.0.0.1:{} HTTP/1.1\r\n\r\n", world.port), "502"),
    ] {
        let answer = world.send(&request).await;
        assert!(answer.starts_with(&format!("HTTP/1.1 {status} ")), "{status}: {answer}");
    }
    let id = world.add(&format!("127.0.0.1:{}", world.port), None, &[]).await;
    assert!(world.get("http://site.example/").await.starts_with("HTTP/1.1 502 "));
    assert_eq!(world.state(&id), State::Failing(Reason::NoAnswer));
}

#[tokio::test]
async fn check_reads_the_kind_and_tries_it_without_adding_it() {
    let open = http_proxy("open").await;
    let locked = guarded_proxy("Basic", basic("me")).await;
    let windows = guarded_proxy("NTLM", String::from("never")).await;
    let socks = socks_proxy(Some(("me", PASSWORD))).await;
    let dead = dead();
    let world = world().await;
    let check = async |address: String| world.hub.check(&Secret::new(address)).await.unwrap();
    for (address, kind, answers, reason, wants) in [
        (open.at(), Kind::Http, true, None, false),
        (locked.at(), Kind::Http, true, None, true),
        (format!("me:{PASSWORD}@{}", locked.at()), Kind::Http, true, None, false),
        (format!("me:wrong@{}", locked.at()), Kind::Http, true, Some(Reason::WrongPassword), true),
        (windows.at(), Kind::Http, true, Some(Reason::WindowsSignIn), false),
        (format!("socks5://{}", socks.at()), Kind::Socks5, true, None, true),
        (dead.to_string(), Kind::Http, false, Some(Reason::NoAnswer), false),
        ("file:///nonexistent.pac".into(), Kind::Setup, false, Some(Reason::SetupFile), false),
    ] {
        let found = check(address.clone()).await;
        assert_eq!((found.kind, found.answers, found.reason, found.wants_password), (kind, answers, reason, wants));
    }
    assert!(world.hub.is_empty() && world.secrets.items.lock().unwrap().is_empty());
    let error = world.hub.check(&Secret::new(format!("me:{PASSWORD}@nowhere"))).await.unwrap_err();
    assert!(!format!("{error} {error:?}").contains(PASSWORD));
}
