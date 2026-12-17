//! andromeda-inspect: parses untrusted QR images, camera frames and certificate files for the shell, in a process of
//! its own so a hostile file cannot touch the shell.
//!
//! andromeda-inspect qr-image            image (PNG, JPEG, WebP) on stdin
//! andromeda-inspect qr-camera [--device /dev/videoN]   preview frames on stdout, the result on fd 3
//! andromeda-inspect cert                PEM, DER or PKCS#12 on stdin, an optional password on fd 4
//!
//! Exit 0: a parsed result. Exit 2: nothing found. Exit 1: an error. Every run prints one JSON object; the failures
//! print {"error": "<name>"}.

mod camera;
mod cert;
mod qr;
mod wifi;

use serde::Serialize;
use std::fs::OpenOptions;
use std::io::{self, Read, Write};
use std::process::ExitCode;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Fail {
    code: u8,
    name: &'static str,
}

impl Fail {
    pub const fn error(name: &'static str) -> Self {
        Fail { code: 1, name }
    }

    pub const fn not_found() -> Self {
        Fail { code: 2, name: "not-found" }
    }
}

fn main() -> ExitCode {
    let args: Vec<String> = std::env::args().skip(1).collect();
    let outcome = match args.first().map(String::as_str) {
        Some("qr-image") if args.len() == 1 => qr_image(),
        Some("cert") if args.len() == 1 => cert(),
        Some("qr-camera") => match camera_device(&args[1..]) {
            Ok(device) => return camera::run(device),
            Err(fail) => Err(fail),
        },
        _ => Err(usage()),
    };
    match outcome {
        Ok(json) => {
            print_line(&json);
            ExitCode::SUCCESS
        }
        Err(fail) => {
            print_line(&serde_json::json!({ "error": fail.name }));
            ExitCode::from(fail.code)
        }
    }
}

fn usage() -> Fail {
    eprintln!("usage: andromeda-inspect qr-image | qr-camera [--device /dev/videoN] | cert");
    Fail::error("usage")
}

fn camera_device(args: &[String]) -> Result<Option<String>, Fail> {
    match args {
        [] => Ok(None),
        [flag, path] if flag == "--device" => Ok(Some(path.clone())),
        [flag] if flag.starts_with("--device=") => Ok(flag.strip_prefix("--device=").map(str::to_owned)),
        _ => Err(usage()),
    }
}

fn print_line(value: &impl Serialize) {
    let mut stdout = io::stdout().lock();
    if serde_json::to_writer(&mut stdout, value).is_ok() {
        let _ = stdout.write_all(b"\n");
    }
    let _ = stdout.flush();
}

fn qr_image() -> Result<serde_json::Value, Fail> {
    let bytes = read_capped(io::stdin().lock(), qr::MAX_INPUT_BYTES)?;
    match qr::decode_image(&bytes)? {
        Some(payload) => to_json(&payload),
        None => Err(Fail::not_found()),
    }
}

fn cert() -> Result<serde_json::Value, Fail> {
    let password = read_password()?;
    let bytes = read_capped(io::stdin().lock(), cert::MAX_INPUT_BYTES)?;
    to_json(&cert::inspect(&bytes, password.as_deref())?)
}

fn to_json(value: &impl Serialize) -> Result<serde_json::Value, Fail> {
    serde_json::to_value(value).map_err(|_| Fail::error("internal"))
}

fn read_capped(reader: impl Read, cap: usize) -> Result<Vec<u8>, Fail> {
    let mut bytes = Vec::new();
    reader.take(cap as u64 + 1).read_to_end(&mut bytes).map_err(|_| Fail::error("read-failed"))?;
    if bytes.len() > cap { Err(Fail::error("too-large")) } else { Ok(bytes) }
}

// Fd 4 is opened through /proc: a closed fd 4 means no password.
fn read_password() -> Result<Option<String>, Fail> {
    let Ok(file) = OpenOptions::new().read(true).open("/proc/self/fd/4") else { return Ok(None) };
    let bytes = read_capped(file, 4096)?;
    let mut password = String::from_utf8(bytes).map_err(|_| Fail::error("invalid-password"))?;
    if password.ends_with('\n') {
        password.pop();
    }
    Ok(Some(password))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn device_argument() {
        let args = |a: &[&str]| camera_device(&a.iter().map(|s| (*s).to_owned()).collect::<Vec<_>>());
        assert_eq!(args(&[]), Ok(None));
        assert_eq!(args(&["--device", "/dev/video2"]), Ok(Some("/dev/video2".into())));
        assert_eq!(args(&["--device=/dev/video3"]), Ok(Some("/dev/video3".into())));
        assert_eq!(args(&["--device"]), Err(Fail::error("usage")));
        assert_eq!(args(&["--bogus", "x"]), Err(Fail::error("usage")));
    }

    #[test]
    fn input_cap() {
        assert_eq!(read_capped(&[1u8; 10][..], 10).unwrap().len(), 10);
        assert_eq!(read_capped(&[1u8; 11][..], 10).unwrap_err(), Fail::error("too-large"));
    }
}
