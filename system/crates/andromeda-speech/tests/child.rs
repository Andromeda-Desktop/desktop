//! The sandboxed child with models and requests that are not what they should be: it ends with an error, soon.

#![allow(clippy::unwrap_used)]

use andromeda_speech::proto::{Reply, Request, read_frame, write_frame};
use std::io::{Read, Write};
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::time::{Duration, Instant};

/// Runs the child, writes `input` to it and returns what it wrote; it must end by itself with an error.
fn refused(kind: &str, folder: &Path, input: &[u8]) -> Vec<u8> {
    let mut child = Command::new(env!("CARGO_BIN_EXE_andromeda-speech"))
        .args(["child", kind])
        .arg(folder)
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .unwrap();
    // A child that already ended takes no input.
    let _ = child.stdin.take().unwrap().write_all(input);
    let deadline = Instant::now() + Duration::from_secs(60);
    while child.try_wait().unwrap().is_none() {
        if Instant::now() > deadline {
            child.kill().unwrap();
            panic!("the child hangs on {}", folder.display());
        }
        std::thread::sleep(Duration::from_millis(10));
    }
    let output = child.wait_with_output().unwrap();
    assert!(!output.status.success(), "the child took {}", folder.display());
    output.stdout
}

fn folder(files: &[(&str, &[u8])]) -> tempfile::TempDir {
    let folder = tempfile::tempdir().unwrap();
    for (name, content) in files {
        std::fs::write(folder.path().join(name), content).unwrap();
    }
    folder
}

#[test]
fn a_model_that_is_not_one_is_refused_before_the_child_is_ready() {
    let noise: Vec<u8> = (0..100_000_u32).map(|i| (i.wrapping_mul(2_654_435_761) >> 13) as u8).collect();
    let tokens = b"a 0\n<blk> 1\n";
    for files in [
        &[][..],
        &[("model.onnx", &noise[..]), ("tokens.txt", tokens)],
        &[("model.onnx", &[][..]), ("tokens.txt", tokens)],
        &[("model.onnx", &[0x3a, 0xff, 0xff, 0xff, 0xff, 0x0f][..]), ("tokens.txt", tokens)],
    ] {
        assert_eq!(refused("listen", folder(files).path(), &[]), Vec::<u8>::new());
    }
    let config = |rate: u32, voice: &str| {
        format!(
            r#"{{"audio":{{"sample_rate":{rate}}},"espeak":{{"voice":"{voice}"}},
                "inference":{{"noise_scale":0.6,"length_scale":1,"noise_w":0.3}},
                "phoneme_id_map":{{"^":[1],"$":[2],"_":[0]}}}}"#
        )
    };
    let good_voice = config(22_050, "en");
    for config in ["not json", &config(0, "en"), &config(22_050, "../../etc/passwd"), &good_voice] {
        let files = [("config.json", config.as_bytes()), ("model.onnx", &noise[..])];
        assert_eq!(refused("voice", folder(&files).path(), &[]), Vec::<u8>::new());
    }
}

/// The frames of `requests` as the service writes them.
fn framed(requests: &[Request]) -> Vec<u8> {
    let mut input = Vec::new();
    for request in requests {
        write_frame(&mut input, &request.encode()).unwrap();
    }
    input
}

fn replies(mut output: &[u8]) -> Vec<Reply> {
    std::iter::from_fn(|| read_frame(&mut output).unwrap().map(|body| Reply::decode(&body).unwrap())).collect()
}

/// A copy, so the sandbox can read it: links would lead out of the folder.
fn model(from: &Path, files: &[(&str, &str)]) -> tempfile::TempDir {
    let folder = tempfile::tempdir_in(env!("CARGO_TARGET_TMPDIR")).unwrap();
    for (name, source) in files {
        std::fs::copy(from.join(source), folder.path().join(name)).unwrap();
    }
    folder
}

#[test]
fn a_loaded_model_takes_any_sound_and_text_and_ends_on_a_broken_request() {
    let Some(models) = std::env::var_os("ANDROMEDA_SPEECH_TEST_MODELS").map(PathBuf::from) else {
        eprintln!("skipped: ANDROMEDA_SPEECH_TEST_MODELS is not set");
        return;
    };
    let listen = model(&models, &[("model.onnx", "listen-480/int7pc.onnx"), ("tokens.txt", "listen-480/tokens.txt")]);
    let loud: Vec<i16> =
        (0..48_000_u32).map(|i| if i.wrapping_mul(2_654_435_761) & 4 == 0 { i16::MIN } else { i16::MAX }).collect();
    let hear = |id, channels, samples: &[i16]| Request::Hear { id, channels, samples: samples.to_vec() };
    for broken in [
        framed(&[hear(1, 0, &[0; 4])]),
        framed(&[hear(1, 2, &[0; 3])]),
        framed(&[Request::Say { rate: 1.0, text: "words".into() }]),
        framed(&(0..20).map(|id| hear(id, 1, &[0; 160])).collect::<Vec<_>>()),
        u32::MAX.to_le_bytes().to_vec(),
        vec![3, 0, 0, 0, 9, 9, 9],
    ] {
        let mut input = framed(&[hear(7, 2, &loud), hear(7, 1, &[])]);
        input.extend(broken);
        let replies = replies(&refused("listen", listen.path(), &input));
        assert!(matches!(replies[..], [Reply::Ready { rate: 16_000 }, Reply::Heard { .. }, Reply::Heard { .. }, ..]));
    }

    let voice = model(
        &models,
        &[
            ("model.onnx", "voice-ljspeech/model.onnx"),
            ("config.json", "voice-ljspeech/en_US-ljspeech-medium.onnx.json"),
        ],
    );
    let say = |text: &str| Request::Say { rate: 3.0, text: text.into() };
    let odd = "\0\u{1F600} \u{202E}ΔΩ 中文 ((( ]] 1234567890123456789";
    let input = framed(&[say(""), say("%%% — …"), say(odd), Request::Next { rate: f32::NAN }]);
    let replies = replies(&refused("voice", voice.path(), &input));
    assert!(matches!(replies[0], Reply::Ready { rate: 22_050 }));
    assert_eq!(replies.len(), 4, "a sentence without sounds and an odd one are answered");
}

/// What the child says of `text` in `language`: its words with the sample each begins at, and how many samples there are.
/// None when `espeak-ng` is not installed. From the second piece on it speaks at the rate `then`.
fn plain(language: &str, text: &str, then: f32) -> Option<(Vec<(String, usize)>, usize)> {
    let mut child = Command::new(env!("CARGO_BIN_EXE_andromeda-speech"))
        .args(["child", "plain", language])
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .unwrap();
    let mut output = child.stdout.take().unwrap();
    let Some(ready) = read_frame(&mut output).unwrap() else {
        let mut why = String::new();
        child.stderr.take().unwrap().read_to_string(&mut why).unwrap();
        child.wait().unwrap();
        assert!(why.contains("is not installed"), "{language}: {why}");
        return None;
    };
    assert_eq!(Reply::decode(&ready).unwrap(), Reply::Ready { rate: 22_050 });
    let mut input = child.stdin.take().unwrap();
    let (mut words, mut total) = (Vec::new(), 0);
    let mut request = Request::Say { rate: 1.0, text: text.into() };
    loop {
        write_frame(&mut input, &request.encode()).unwrap();
        let Reply::Chunk { last, words: found, samples } =
            Reply::decode(&read_frame(&mut output).unwrap().unwrap()).unwrap()
        else {
            panic!("not a chunk")
        };
        words.extend(found.iter().map(|w| (text[w.start as usize..w.end as usize].to_owned(), total + w.at as usize)));
        total += samples.len();
        if last {
            break;
        }
        request = Request::Next { rate: then };
    }
    drop(input);
    assert!(child.wait().unwrap().success());
    Some((words, total))
}

#[test]
fn nepali_is_said_with_the_place_of_each_word() {
    let text = "यो पुस्तकालय बिहान १० बजे खुल्छ, र Asha Rai ले 25.5% ल्याइन्।";
    let Some((words, length)) = plain("ne", text, 1.0) else {
        eprintln!("skipped: espeak-ng is not installed");
        return;
    };
    let said: Vec<_> = words.iter().map(|(word, _)| word.as_str()).collect();
    assert_eq!(said, ["यो", "पुस्तकालय", "बिहान", "१०", "बजे", "खुल्छ", "र", "Asha", "Rai", "ले", "25.5%", "ल्याइन्"]);
    assert!(words.is_sorted_by(|a, b| a.1 < b.1) && words.last().unwrap().1 < length, "{words:?} of {length}");
    assert!((3 * 22_050..9 * 22_050).contains(&length), "{length} samples");
    // Twice as fast from the second piece on: each word is still said once.
    let (fast, short) = plain("ne", text, 2.0).unwrap();
    assert_eq!(fast.iter().map(|(word, _)| word.as_str()).collect::<Vec<_>>(), said);
    assert!(short * 3 < length * 2, "{short} of {length}");
}

#[test]
fn every_language_of_the_list_has_its_voice() {
    let list = include_str!("../../../data/speech-models.toml");
    let models: Vec<andromeda_speech::models::Model> = andromeda_models::parse(list).unwrap();
    let plain_voice = models.iter().find(|m| m.included()).unwrap();
    for tag in plain_voice.about.language.split_whitespace() {
        if plain(tag, "1 2 3", 1.0).is_none_or(|(words, length)| words.len() == 3 && length > 10_000) {
            continue;
        }
        panic!("{tag} says nothing");
    }
}
