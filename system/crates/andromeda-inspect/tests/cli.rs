//! The binary as the shell runs it: bytes on stdin, the password on fd 4, one JSON object on stdout, the exit code.

#![allow(clippy::unwrap_used)]

use serde_json::{Value, json};
use std::io::Write;
use std::path::PathBuf;
use std::process::{Command, Stdio};
use std::sync::atomic::{AtomicUsize, Ordering};

const BIN: &str = env!("CARGO_BIN_EXE_andromeda-inspect");
const PASS: &str = "campus-pass";
static NEXT: AtomicUsize = AtomicUsize::new(0);

fn fixture(name: &str) -> Vec<u8> {
    std::fs::read(format!("{}/tests/fixtures/{name}", env!("CARGO_MANIFEST_DIR"))).unwrap()
}

fn scratch(name: &str) -> PathBuf {
    PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join(name)
}

fn run(args: &[&str], stdin: &[u8], fd4: Option<&[u8]>) -> (i32, Value, String) {
    let mut command = Command::new(BIN);
    command.args(args);
    if let Some(password) = fd4 {
        let file = scratch(&format!("fd4-{}", NEXT.fetch_add(1, Ordering::Relaxed)));
        std::fs::write(&file, password).unwrap();
        command = Command::new("sh");
        command.args(["-c", "exec \"$0\" \"$@\" 4<\"$PASSWORD_FILE\"", BIN]).args(args).env("PASSWORD_FILE", file);
    }
    let mut child = command.stdin(Stdio::piped()).stdout(Stdio::piped()).stderr(Stdio::piped()).spawn().unwrap();
    child.stdin.take().unwrap().write_all(stdin).unwrap();
    let output = child.wait_with_output().unwrap();
    let stdout = String::from_utf8(output.stdout).unwrap();
    assert_eq!(stdout.matches('\n').count(), 1, "one JSON object per run: {stdout:?}");
    (output.status.code().unwrap(), serde_json::from_str(&stdout).unwrap(), stdout)
}

fn cert(file: &str, password: Option<&[u8]>) -> (i32, Value, String) {
    run(&["cert"], &fixture(file), password)
}

#[test]
fn modern_pkcs12_with_password_on_fd4() {
    for name in ["modern.p12", "legacy.p12"] {
        let (code, json, stdout) = cert(name, Some(PASS.as_bytes()));
        assert_eq!(code, 0, "{name}");
        assert_eq!(json["format"], "pkcs12");
        assert_eq!(json["subject_cn"], "Ada Lovelace");
        assert_eq!(json["email"], "ada@san.example");
        assert_eq!(json["issuer_cn"], "Ada Lovelace");
        assert_eq!(json["has_key"], true);
        assert_eq!(json["needs_password"], false);
        assert_eq!(json["wrong_password"], false);
        assert_eq!(json["is_ca"], false);
        let date = json["not_after"].as_str().unwrap();
        assert!(date.len() == 10 && date.starts_with("2126-"), "{date}");
        assert!(!stdout.contains(PASS), "the password is never printed");
        assert!(!stdout.contains("PRIVATE"), "key material is never printed");
    }
}

#[test]
fn one_trailing_newline_is_trimmed_from_the_password() {
    let (code, json, _) = cert("modern.p12", Some(b"campus-pass\n"));
    assert_eq!((code, &json["subject_cn"]), (0, &json!("Ada Lovelace")));
    let (_, json, _) = cert("modern.p12", Some(b"campus-pass\n\n"));
    assert_eq!(json["wrong_password"], true);
}

#[test]
fn missing_password_needs_one() {
    for name in ["modern.p12", "legacy.p12"] {
        let (code, json, _) = cert(name, None);
        assert_eq!(code, 0);
        assert_eq!(
            (&json["needs_password"], &json["wrong_password"], &json["subject_cn"]),
            (&json!(true), &json!(false), &Value::Null)
        );
    }
}

#[test]
fn wrong_password_is_reported() {
    for name in ["modern.p12", "legacy.p12"] {
        let (code, json, _) = cert(name, Some(b"wrong"));
        assert_eq!(code, 0);
        assert_eq!((&json["needs_password"], &json["wrong_password"]), (&json!(false), &json!(true)));
    }
}

#[test]
fn pem_der_and_pem_with_key() {
    for (name, format, has_key) in
        [("cert.pem", "pem", false), ("cert.der", "der", false), ("cert-key.pem", "pem", true)]
    {
        let (code, json, stdout) = cert(name, None);
        assert_eq!(code, 0, "{name}");
        assert_eq!((&json["format"], &json["has_key"]), (&json!(format), &json!(has_key)), "{name}");
        assert_eq!(json["subject_cn"], "Ada Lovelace");
        assert!(!stdout.contains("PRIVATE"));
    }
}

#[test]
fn not_a_certificate_is_exit_2() {
    let (code, json, _) = run(&["cert"], b"just some text", None);
    assert_eq!((code, json), (2, json!({"error": "not-found"})));
}

#[test]
fn an_oversized_certificate_is_an_error() {
    let (code, json, _) = run(&["cert"], &vec![0u8; (8 << 20) + 1], None);
    assert_eq!((code, json), (1, json!({"error": "too-large"})));
}

fn qr_png(text: &str) -> Vec<u8> {
    use image::{ExtendedColorType, GrayImage, ImageEncoder, Luma};
    let code = qrcode::QrCode::new(text).unwrap();
    let n = u32::try_from(code.width()).unwrap();
    let colors = code.to_colors();
    let img = GrayImage::from_fn((n + 8) * 5, (n + 8) * 5, |x, y| {
        let (mx, my) = (x / 5, y / 5);
        let dark = (4..4 + n).contains(&mx)
            && (4..4 + n).contains(&my)
            && colors[((my - 4) * n + (mx - 4)) as usize] == qrcode::Color::Dark;
        Luma([if dark { 0 } else { 255 }])
    });
    let mut out = Vec::new();
    image::codecs::png::PngEncoder::new(&mut out)
        .write_image(img.as_raw(), img.width(), img.height(), ExtendedColorType::L8)
        .unwrap();
    out
}

#[test]
fn qr_image_wifi() {
    let (code, json, _) =
        run(&["qr-image"], &qr_png("WIFI:T:WPA2-EAP;S:eduroam;E:PEAP;I:ada@uni.example;P:pw;;"), None);
    assert_eq!(code, 0);
    assert_eq!(
        json,
        json!({"kind":"wifi","ssid":"eduroam","security":"eap","password":"pw","hidden":false,"eap":{"method":"PEAP","identity":"ada@uni.example"}})
    );
}

#[test]
fn qr_image_text() {
    let (code, json, _) = run(&["qr-image"], &qr_png("https://example.org"), None);
    assert_eq!((code, json), (0, json!({"kind":"text","text":"https://example.org"})));
}

#[test]
fn qr_image_without_a_code_is_exit_2() {
    let blank = {
        use image::{ExtendedColorType, ImageEncoder};
        let mut out = Vec::new();
        image::codecs::png::PngEncoder::new(&mut out)
            .write_image(&[255u8; 64 * 64], 64, 64, ExtendedColorType::L8)
            .unwrap();
        out
    };
    let (code, json, _) = run(&["qr-image"], &blank, None);
    assert_eq!((code, json), (2, json!({"error": "not-found"})));
}

#[test]
fn qr_image_rejects_non_images_and_oversized_input() {
    let (code, json, _) = run(&["qr-image"], b"GIF89a....", None);
    assert_eq!((code, json), (1, json!({"error": "unsupported-image"})));
    let (code, json, _) = run(&["qr-image"], &vec![0u8; (32 << 20) + 1], None);
    assert_eq!((code, json), (1, json!({"error": "too-large"})));
}

#[test]
fn unknown_subcommand_is_a_usage_error() {
    let (code, json, _) = run(&["frobnicate"], b"", None);
    assert_eq!((code, json), (1, json!({"error": "usage"})));
}
