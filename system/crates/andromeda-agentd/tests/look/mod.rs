mod accessibility;

use std::fs;
use std::io::{Cursor, Write};
use std::path::Path;

use base64::prelude::*;
use serde_json::{Value, json};
use tokio::net::UnixListener;

use super::{Env, Lines, accept, action, hello, ok, switch};

fn manifest() -> Value {
    let mut hello = hello("windows");
    let actions = hello["actions"].as_array_mut().unwrap();
    let args = json!([{"name":"id","type":"id","required":true}]);
    actions.push(action("window.changes", &args));
    let mut capture = action("window.capture", &args);
    capture["internal"] = json!(true);
    actions.push(capture);
    hello
}

async fn setup() -> (Env, Lines, Lines) {
    let mut env = Env::start();
    let listener = UnixListener::bind(env.provider_path()).unwrap();
    let mut provider = accept(&listener).await;
    provider.send(&manifest()).await;
    let mut client = env.allowed().await;
    env.until(&mut client, json!({"op":"help"}), |v| v["value"]["providers"][0]["online"] == true).await;
    (env, provider, client)
}

fn request(args: &Value) -> Value {
    json!({"op":"act", "action":"window.look", "args":args})
}

fn changes(rev: i64) -> Value {
    json!({"rev":rev,"width":128,"height":128,"quiet_ms":42,"whole":false,
           "areas":[{"x":0,"y":0,"width":128,"height":128}],"popups":[]})
}

fn capture(dir: &Path, changes: &Value, bytes: &[u8]) -> Value {
    let mut file = tempfile::NamedTempFile::new_in(dir).unwrap();
    file.write_all(bytes).unwrap();
    let (_, path) = file.keep().unwrap();
    json!({"path":path, "changes":changes, "width":128, "height":128, "stride":512, "scale":1.0,
           "x":0,"y":0,"pid":std::process::id(),"title":"Editor"})
}

async fn answer(provider: &mut Lines, action: &str, args: &Value, value: &Value) {
    let call = provider.recv().await;
    assert_eq!(call["action"], action);
    assert_eq!(call["args"], *args);
    provider.send(&json!({"op":"result","id":call["id"],"ok":true,"value":value})).await;
}

async fn look(client: &mut Lines, provider: &mut Lines, args: Value, frame: &Value) -> Value {
    client.send(&request(&args)).await;
    let mut sent = args;
    let fields = sent.as_object_mut().unwrap();
    fields.remove("picture");
    fields.remove("max_pixels");
    answer(provider, "window.changes", &sent, &changes(1)).await;
    sent.as_object_mut().unwrap().remove("wait_ms");
    answer(provider, "window.capture", &sent, frame).await;
    client.recv().await
}

fn decode(part: &Value) -> (u32, u32, Vec<u8>) {
    let bytes = BASE64_STANDARD.decode(part["png"].as_str().unwrap()).unwrap();
    let mut reader = png::Decoder::new(Cursor::new(bytes)).read_info().unwrap();
    let mut rgb = vec![0; reader.output_buffer_size().unwrap()];
    let info = reader.next_frame(&mut rgb).unwrap();
    assert_eq!(info.color_type, png::ColorType::Rgb);
    assert_eq!(info.bit_depth, png::BitDepth::Eight);
    (info.width, info.height, rgb)
}

#[tokio::test]
async fn a_caller_the_user_did_not_let_in_sees_no_window() {
    let (env, mut provider, _client) = setup().await;
    let mut stranger = env.client().await;
    assert!(!stranger.request(&json!({"op":"help"})).await.to_string().contains("window.look"));
    let denied = stranger.request(&request(&json!({"id":"w1"}))).await;
    assert_eq!(denied["error"]["code"], "permission_denied");
    assert!(ok(&switch(&mut stranger, &mut provider).await));
}

#[tokio::test]
async fn look_is_public_and_capture_is_internal() {
    let (_env, mut provider, mut client) = setup().await;
    let help = client.request(&json!({"op":"help"})).await;
    let actions = help["value"]["actions"].as_array().unwrap();
    assert!(!actions.iter().any(|a| a["name"] == "window.capture"));
    let entry = actions.iter().find(|a| a["name"] == "window.look").unwrap();
    assert_eq!(entry["permission"], "read");
    assert_eq!(entry["reversible"], true);
    assert_eq!(entry["sensitive"], false);
    let denied = client.request(&json!({"op":"act","action":"window.capture","args":{"id":"w1"}})).await;
    assert_eq!(denied["error"]["code"], "not_found");
    assert!(!denied["error"]["hint"].as_str().unwrap().contains("window.capture"));
    for args in [
        json!({}),
        json!({"id":1}),
        json!({"id":"w1","since":false}),
        json!({"id":"w1","wait_ms":8001}),
        json!({"id":"w1","max_pixels":1023}),
        json!({"id":"w1","max_pixels":4_000_001}),
        json!({"id":"w1","picture":"yes"}),
        json!({"id":"w1","extra":1}),
    ] {
        let reply = client.request(&request(&args)).await;
        assert_eq!(reply["error"]["code"], "invalid_argument", "{reply}");
    }
    let args = json!({"id":"w9"});
    client.send(&request(&args)).await;
    let call = provider.recv().await;
    assert_eq!(call["action"], "window.changes");
    let error =
        json!({"code":"not_found","message":"no window","hint":"closest: w1","example":"andromeda state windows"});
    provider.send(&json!({"op":"result","id":call["id"],"ok":false,"error":error})).await;
    assert_eq!(client.recv().await["error"], error);
}

#[tokio::test]
async fn look_routes_by_window_and_suggests_ids_from_the_provider() {
    let (mut env, mut first, mut client) = setup().await;
    let listener = UnixListener::bind(env.dir.path().join("andromeda-provider-other.sock")).unwrap();
    let mut other = accept(&listener).await;
    let mut hello = manifest();
    hello["provider"] = json!("other");
    other.send(&hello).await;
    other.send(&json!({"op":"snapshot","seq":0,"state":{"windows":[{"id":"w2"}]}})).await;
    first.send(&json!({"op":"snapshot","seq":0,"state":{"windows":[{"id":"w1"}],"ready":true}})).await;
    env.until(&mut client, json!({"op":"state"}), |r| {
        r["value"]["ready"] == true && r["value"]["windows"][0]["id"] == "w2"
    })
    .await;
    let args = json!({"id":"w1","since":1});
    client.send(&request(&args)).await;
    let mut quiet = changes(1);
    quiet["areas"] = json!([]);
    answer(&mut first, "window.changes", &args, &quiet).await;
    assert!(ok(&client.recv().await));
    client.send(&request(&json!({"id":"w3"}))).await;
    let call = other.recv().await;
    other
        .send(
            &json!({"op":"result","id":call["id"],"ok":false,"error":{"code":"not_found","message":"unknown window"}}),
        )
        .await;
    assert_eq!(client.recv().await["error"]["hint"], "closest: w2");
}

#[tokio::test]
async fn provider_look_wins() {
    let mut env = Env::start();
    let listener = UnixListener::bind(env.provider_path()).unwrap();
    let mut provider = accept(&listener).await;
    let mut hello = manifest();
    hello["actions"].as_array_mut().unwrap().push(action("window.look", &json!([])));
    provider.send(&hello).await;
    let mut client = env.allowed().await;
    let help = env.until(&mut client, json!({"op":"help"}), |v| v["value"]["providers"][0]["online"] == true).await;
    assert_eq!(help["value"]["actions"].as_array().unwrap().iter().filter(|a| a["name"] == "window.look").count(), 1);
    client.send(&request(&json!({}))).await;
    answer(&mut provider, "window.look", &json!({}), &json!("native")).await;
    assert_eq!(client.recv().await["value"], "native");
}

#[tokio::test]
async fn quiet_wait_does_not_capture_or_block_and_disconnect_ends_wait() {
    let (env, mut provider, mut client) = setup().await;
    let args = json!({"id":"w1","since":5,"wait_ms":8000});
    let mut quiet = changes(5);
    quiet["areas"] = json!([]);
    client.send(&request(&args)).await;
    answer(&mut provider, "window.changes", &args, &quiet).await;
    let reply = client.recv().await;
    assert_eq!(reply["value"]["parts"], json!([]));
    assert_eq!(reply["value"]["pixels"], 0);
    client.send(&request(&args)).await;
    assert_eq!(provider.recv().await["action"], "window.changes");
    assert!(ok(&switch(&mut env.client().await, &mut provider).await));
    drop(provider);
    assert_eq!(client.recv().await["error"]["code"], "unavailable");
    let help = client.request(&json!({"op":"help"})).await;
    assert!(help["value"]["actions"].as_array().unwrap().iter().all(|a| a["name"] != "window.look"));
}

#[tokio::test]
async fn redraws_preserve_changes_for_older_readers() {
    let (env, mut provider, mut client) = setup().await;
    let mut bytes = [5, 10, 20, 255].repeat(128 * 128);
    let mut first = changes(1);
    first["whole"] = json!(true);
    let frame = capture(env.dir.path(), &first, &bytes);
    let reply = look(&mut client, &mut provider, json!({"id":"w1","picture":"never"}), &frame).await;
    assert_eq!(reply["value"]["parts"], json!([{"x":0,"y":0,"width":128,"height":128}]));
    assert!(!Path::new(frame["path"].as_str().unwrap()).exists());
    let frame = capture(env.dir.path(), &changes(2), &bytes);
    let reply = look(&mut client, &mut provider, json!({"id":"w1","since":1}), &frame).await;
    assert_eq!(reply["value"]["parts"], json!([]));
    let start = (128 * 32 + 64) * 4;
    bytes[start..start + 4].copy_from_slice(&[7, 9, 123, 255]);
    let mut second = env.allowed().await;
    for (reader, rev, since) in [(&mut client, 3, 2), (&mut second, 4, 1)] {
        let frame = capture(env.dir.path(), &changes(rev), &bytes);
        let reply =
            look(reader, &mut provider, json!({"id":"w1","since":since,"picture":"always","wait_ms":1}), &frame).await;
        let part = &reply["value"]["parts"][0];
        assert_eq!(reply["value"]["rev"], rev);
        assert_eq!(part["x"], 56);
        assert_eq!(part["y"], 24);
        let (width, height, rgb) = decode(part);
        assert_eq!((width, height), (48, 48));
        assert_eq!(&rgb[..3], &[20, 10, 5]);
        let pos = (8 * 48 + 8) * 3;
        assert_eq!(&rgb[pos..pos + 3], &[123, 9, 7]);
    }
    let frame = capture(env.dir.path(), &changes(5), &bytes);
    let reply = look(&mut client, &mut provider, json!({"id":"w1","since":3}), &frame).await;
    assert_eq!(reply["value"]["parts"], json!([]));
}

#[tokio::test]
async fn history_follows_recent_windows_and_never_rolls_back() {
    let (mut env, mut provider, mut client) = setup().await;
    let mut recent = Vec::new();
    let mut seed = 137_u32;
    for rev in 1..=55 {
        seed = seed.wrapping_mul(1_664_525).wrapping_add(1_013_904_223);
        let window = match rev {
            1..=16 => rev,
            17 | 19 | 21..=24 => 1,
            18 => 17,
            20 => 2,
            _ => seed % 20 + 1,
        };
        if rev == 24 {
            let listener = UnixListener::bind(env.dir.path().join("andromeda-provider-restart.sock")).unwrap();
            provider = accept(&listener).await;
            let mut hello = manifest();
            hello["manifest_hash"] = json!("new");
            provider.send(&hello).await;
            env.until(&mut client, json!({"op":"help"}), |v| v["value"]["providers"][0]["manifest_hash"] == "new")
                .await;
            recent.clear();
        }
        let late = rev == 22;
        let frame =
            capture(env.dir.path(), &changes(if late { 3 } else { rev.into() }), &vec![u8::from(late); 128 * 512]);
        let args = json!({"id":format!("w{window}"), "since":if late { 2 } else { rev-1 }, "picture":"never"});
        let reply = look(&mut client, &mut provider, args, &frame).await;
        assert!(ok(&reply), "{reply}");
        assert_eq!(reply["value"]["parts"] == json!([]), !late && recent.contains(&window), "rev {rev}: {reply}");
        recent.retain(|w| *w != window);
        recent.insert(0, window);
        recent.truncate(16);
    }
}

#[tokio::test]
async fn cropped_parts_share_one_budget_at_fractional_scale() {
    let (env, mut provider, mut client) = setup().await;
    let mut change = changes(2);
    change["areas"] = json!([{"x":0,"y":0,"width":1,"height":1},{"x":127,"y":127,"width":1,"height":1}]);
    let mut frame = capture(env.dir.path(), &change, &[1, 2, 3, 255].repeat(193 * 193));
    frame["scale"] = json!(1.5);
    frame["width"] = json!(193);
    frame["height"] = json!(193);
    frame["stride"] = json!(193 * 4);
    let args = json!({"id":"w1","since":1,"max_pixels":1800,"picture":"always"});
    let reply = look(&mut client, &mut provider, args, &frame).await;
    assert_eq!(reply["value"]["pixels"], 1800);
    let parts = reply["value"]["parts"].as_array().unwrap();
    assert_eq!(parts.len(), 2);
    for part in parts {
        assert_eq!(part["scale"], 0.75);
        assert_eq!(decode(part), (30, 30, [3, 2, 1].repeat(900)));
    }
}

#[tokio::test]
async fn collapse_keeps_an_overhanging_popup_in_the_picture_budget() {
    let (env, mut provider, mut client) = setup().await;
    let mut change = changes(1);
    change["popups"] = json!([
        {"x":32,"y":16,"width":32,"height":32,"changed":true},
        {"x":-16,"y":0,"width":24,"height":24,"changed":true}
    ]);
    let bytes = [[55, 34, 21, 255].repeat(16), [0, 0, 0, 255].repeat(128)].concat().repeat(128);
    let mut frame = capture(env.dir.path(), &change, &bytes);
    frame["x"] = json!(-16);
    frame["width"] = json!(144);
    frame["stride"] = json!(144 * 4);
    let args = json!({"id":"w1","picture":"always","max_pixels":4352});
    let reply = look(&mut client, &mut provider, args, &frame).await;
    let parts = reply["value"]["parts"].as_array().unwrap();
    assert_eq!(parts.len(), 2);
    assert_eq!(parts[0]["scale"], 0.5);
    assert_eq!(decode(&parts[0]).0, 64);
    assert_eq!(parts[1]["popup"], true);
    assert_eq!(parts[1]["x"], -16);
    assert_eq!(parts[1]["scale"], 0.5);
    let (width, height, rgb) = decode(&parts[1]);
    assert_eq!((width, height), (16, 16));
    assert_eq!(&rgb[..3], &[21, 34, 55]);
    assert_eq!(reply["value"]["pixels"], 4352);
}

#[tokio::test]
async fn negative_popup_and_close() {
    let (env, mut provider, mut client) = setup().await;
    for rev in [2, 3, 5] {
        if rev == 5 {
            let args = json!({"id":"w1","since":3});
            let mut closed = changes(4);
            closed["areas"] = json!([]);
            client.send(&request(&args)).await;
            answer(&mut provider, "window.changes", &args, &closed).await;
            assert_eq!(client.recv().await["value"]["parts"], json!([]));
        }
        let mut change = changes(rev);
        change["areas"] = json!([]);
        change["popups"] = json!([{"x":-16,"y":0,"width":16,"height":16,"changed":true}]);
        let mut bytes = [0, 0, 0, 255].repeat(144 * 128);
        bytes[0..4].copy_from_slice(&[90, 40, 10, 128]);
        let mut frame = capture(env.dir.path(), &change, &bytes);
        frame["x"] = json!(-16);
        frame["width"] = json!(144);
        frame["stride"] = json!(144 * 4);
        let reply = look(&mut client, &mut provider, json!({"id":"w1","since":rev-1,"picture":"always"}), &frame).await;
        if rev == 2 || rev == 5 {
            let part = &reply["value"]["parts"][0];
            assert_eq!(part["popup"], true);
            assert_eq!(part["x"], -16);
            let (w, h, rgb) = decode(part);
            assert_eq!((w, h), (24, 24));
            assert_eq!(&rgb[..3], &[10, 40, 90]);
        } else {
            assert_eq!(reply["value"]["parts"], json!([]));
        }
    }
    let frame = capture(env.dir.path(), &changes(6), &[0, 0, 0, 255].repeat(128 * 128));
    let reply = look(&mut client, &mut provider, json!({"id":"w1","since":5}), &frame).await;
    assert_eq!(reply["value"]["parts"], json!([]));
}

#[tokio::test]
async fn retina_capture_averages_to_logical_size_and_budget() {
    let (env, mut provider, mut client) = setup().await;
    let bytes = [0, 0, 200, 255, 100, 0, 0, 255].repeat(128 * 256);
    for (budget, side, scale) in [(1024, 32, 0.25), (800_000, 128, 1.0)] {
        let mut frame = capture(env.dir.path(), &changes(1), &bytes);
        frame["scale"] = json!(2);
        frame["width"] = json!(256);
        frame["height"] = json!(256);
        frame["stride"] = json!(1024);
        let reply =
            look(&mut client, &mut provider, json!({"id":"w1","max_pixels":budget,"picture":"always"}), &frame).await;
        let part = &reply["value"]["parts"][0];
        assert_eq!(part["scale"], scale);
        assert_eq!(reply["value"]["pixels"], side * side);
        let (w, h, rgb) = decode(part);
        assert_eq!((w, h), (side, side));
        assert_eq!(rgb, [100, 0, 50].repeat((side * side) as usize));
    }
}

#[tokio::test]
async fn malformed_captures_are_unlinked_only_inside_runtime() {
    let (env, mut provider, mut client) = setup().await;
    let other = tempfile::tempdir().unwrap();
    let outside = capture(other.path(), &changes(1), &vec![0; 128 * 512]);
    let target = Path::new(outside["path"].as_str().unwrap());
    let link = env.dir.path().join("link");
    std::os::unix::fs::symlink(target, &link).unwrap();
    let mut symlink = outside.clone();
    symlink["path"] = json!(link);
    let short = capture(env.dir.path(), &changes(1), &[0]);
    let mut stride = capture(env.dir.path(), &changes(1), &[0; 128]);
    stride["stride"] = json!(1);
    let mut invalid = capture(env.dir.path(), &changes(1), &[]);
    invalid["scale"] = Value::Null;
    for frame in [&outside, &short, &symlink, &stride, &invalid] {
        let reply = look(&mut client, &mut provider, json!({"id":"w1"}), frame).await;
        assert_eq!(reply["error"]["code"], "unavailable");
        let path = Path::new(frame["path"].as_str().unwrap());
        assert_eq!(fs::symlink_metadata(path).is_ok(), path == target);
        assert!(target.exists());
    }
}
