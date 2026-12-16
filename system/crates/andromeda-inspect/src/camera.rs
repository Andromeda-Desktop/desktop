//! `qr-camera`: V4L2 capture, a gray preview on stdout and the first decoded QR code on fd 3.

use crate::qr;
use crate::wifi::Payload;
use image::imageops::{self, FilterType};
use image::{GrayImage, ImageFormat};
use linuxvideo::format::{FrameSizes, PixFormat, PixelFormat};
use linuxvideo::stream::ReadStream;
use linuxvideo::{BufType, CapabilityFlags, Device};
use rustix::event::{PollFd, PollFlags, poll};
use rustix::io::Errno;
use rustix::time::Timespec;
use signal_hook::consts::{SIGINT, SIGTERM};
use std::fs::OpenOptions;
use std::io::{self, Write};
use std::process::ExitCode;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, mpsc};
use std::time::{Duration, Instant};

const MIN_WIDTH: u32 = 640;
const MIN_HEIGHT: u32 = 480;
const PREVIEW_MAX_HEIGHT: u32 = 240;
const PREVIEW_INTERVAL: Duration = Duration::from_millis(100);
const FRAME_TIMEOUT: Timespec = Timespec { tv_sec: 0, tv_nsec: 250_000_000 };

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum Pixels {
    Yuyv,
    Mjpeg,
}

impl Pixels {
    const ALL: [Pixels; 2] = [Pixels::Yuyv, Pixels::Mjpeg];

    fn format(self) -> PixelFormat {
        match self {
            Pixels::Yuyv => PixelFormat::YUYV,
            Pixels::Mjpeg => PixelFormat::MJPG,
        }
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
struct Mode {
    pixels: Pixels,
    width: u32,
    height: u32,
}

impl Mode {
    fn area(self) -> u64 {
        u64::from(self.width) * u64::from(self.height)
    }

    fn big_enough(self) -> bool {
        self.width >= MIN_WIDTH && self.height >= MIN_HEIGHT
    }
}

// The smallest mode of at least 640x480 (YUYV wins a tie: no JPEG to decode); with none that big, the largest.
fn pick_mode(modes: &[Mode]) -> Option<Mode> {
    let rank = |m: &Mode| (m.area(), m.pixels != Pixels::Yuyv);
    modes
        .iter()
        .copied()
        .filter(|m| m.big_enough())
        .min_by_key(rank)
        .or_else(|| modes.iter().copied().max_by_key(|m| (m.area(), m.pixels == Pixels::Yuyv)))
}

fn round_up_to_step(wanted: u32, min: u32, max: u32, step: u32) -> u32 {
    let step = step.max(1);
    let wanted = wanted.max(min);
    (min + (wanted - min).div_ceil(step) * step).min(max)
}

fn modes_of(device: &Device) -> Vec<Mode> {
    let formats: Vec<PixelFormat> =
        device.formats(BufType::VIDEO_CAPTURE).filter_map(Result::ok).map(|f| f.pixel_format()).collect();
    let mut modes = Vec::new();
    for pixels in Pixels::ALL {
        if !formats.contains(&pixels.format()) {
            continue;
        }
        match device.frame_sizes(pixels.format()) {
            Ok(FrameSizes::Discrete(sizes)) => {
                modes.extend(sizes.iter().map(|s| Mode { pixels, width: s.width(), height: s.height() }));
            }
            Ok(FrameSizes::Stepwise(s) | FrameSizes::Continuous(s)) => modes.push(Mode {
                pixels,
                width: round_up_to_step(MIN_WIDTH, s.min_width(), s.max_width(), s.step_width()),
                height: round_up_to_step(MIN_HEIGHT, s.min_height(), s.max_height(), s.step_height()),
            }),
            Err(_) => {}
        }
    }
    modes
}

#[derive(Debug, Clone, Copy)]
struct Layout {
    pixels: Pixels,
    width: u32,
    height: u32,
    stride: usize,
}

struct Camera {
    stream: ReadStream,
    layout: Layout,
}

fn open_camera(device: Device) -> Option<Camera> {
    let wanted = CapabilityFlags::VIDEO_CAPTURE | CapabilityFlags::STREAMING;
    if !device.capabilities().ok()?.device_capabilities().contains(wanted) {
        return None;
    }
    let mode = pick_mode(&modes_of(&device))?;
    let capture = device.video_capture(PixFormat::new(mode.width, mode.height, mode.pixels.format())).ok()?;
    let format = capture.format();
    let pixels = Pixels::ALL.into_iter().find(|p| p.format() == format.pixel_format())?;
    let stride = match format.bytes_per_line() {
        0 => format.width() as usize * 2,
        bytes => bytes as usize,
    };
    let layout = Layout { pixels, width: format.width(), height: format.height(), stride };
    Some(Camera { stream: capture.into_stream().ok()?, layout })
}

fn find_camera(wanted: Option<String>) -> Option<Camera> {
    match wanted {
        Some(path) => open_camera(Device::open(path).ok()?),
        None => linuxvideo::list().ok()?.filter_map(Result::ok).find_map(open_camera),
    }
}

fn gray_of(layout: Layout, frame: &[u8]) -> Option<GrayImage> {
    match layout.pixels {
        Pixels::Yuyv => {
            let (width, height) = (layout.width as usize, layout.height as usize);
            if height == 0 || frame.len() < layout.stride * (height - 1) + width * 2 {
                return None;
            }
            let mut gray = Vec::with_capacity(width * height);
            for row in frame.chunks(layout.stride).take(height) {
                gray.extend(row.iter().step_by(2).take(width));
            }
            GrayImage::from_raw(layout.width, layout.height, gray)
        }
        Pixels::Mjpeg => {
            let image = image::load_from_memory_with_format(frame, ImageFormat::Jpeg).ok()?;
            (image.width() == layout.width && image.height() == layout.height).then(|| image.into_luma8())
        }
    }
}

fn preview_of(gray: &GrayImage) -> GrayImage {
    let (width, height) = gray.dimensions();
    if height <= PREVIEW_MAX_HEIGHT {
        return gray.clone();
    }
    let scaled_width = (u64::from(width) * u64::from(PREVIEW_MAX_HEIGHT) / u64::from(height)).max(1);
    imageops::resize(gray, u32::try_from(scaled_width).unwrap_or(1), PREVIEW_MAX_HEIGHT, FilterType::Triangle)
}

fn write_preview(out: &mut impl Write, preview: &GrayImage) -> io::Result<()> {
    let mut packet = Vec::with_capacity(8 + preview.as_raw().len());
    packet.extend_from_slice(&preview.width().to_le_bytes());
    packet.extend_from_slice(&preview.height().to_le_bytes());
    packet.extend_from_slice(preview.as_raw());
    out.write_all(&packet)?;
    out.flush()
}

// Fd 3 is opened through /proc; without it the result goes to stderr.
fn report(json: &serde_json::Value) {
    let line = format!("{json}\n");
    if let Ok(mut fd3) = OpenOptions::new().write(true).open("/proc/self/fd/3")
        && fd3.write_all(line.as_bytes()).is_ok()
    {
        return;
    }
    let _ = io::stderr().write_all(line.as_bytes());
}

fn fail(name: &str) -> ExitCode {
    report(&serde_json::json!({ "error": name }));
    ExitCode::FAILURE
}

pub fn run(device: Option<String>) -> ExitCode {
    let stop = Arc::new(AtomicBool::new(false));
    for signal in [SIGTERM, SIGINT] {
        if signal_hook::flag::register(signal, Arc::clone(&stop)).is_err() {
            return fail("signal-setup-failed");
        }
    }
    let Some(Camera { mut stream, layout }) = find_camera(device) else { return fail("no-camera") };

    let busy = Arc::new(AtomicBool::new(false));
    let (jobs, queue) = mpsc::sync_channel::<GrayImage>(1);
    let (found_tx, found_rx) = mpsc::channel::<Payload>();
    let worker_busy = Arc::clone(&busy);
    std::thread::spawn(move || {
        for gray in queue {
            if let Some(payload) = qr::find(&gray) {
                let _ = found_tx.send(payload);
            }
            worker_busy.store(false, Ordering::Release);
        }
    });

    let mut stdout = io::stdout().lock();
    let mut last_preview: Option<Instant> = None;
    while !stop.load(Ordering::Relaxed) {
        if let Ok(payload) = found_rx.try_recv() {
            match serde_json::to_value(&payload) {
                Ok(json) => {
                    report(&json);
                    return ExitCode::SUCCESS;
                }
                Err(_) => return fail("internal"),
            }
        }
        let mut fds = [PollFd::new(&stream, PollFlags::IN)];
        match poll(&mut fds, Some(&FRAME_TIMEOUT)) {
            Ok(0) | Err(Errno::INTR) => continue,
            Ok(_) => {}
            Err(_) => return fail("capture-failed"),
        }
        let preview_due = last_preview.is_none_or(|at| at.elapsed() >= PREVIEW_INTERVAL);
        let decoder_idle = !busy.load(Ordering::Acquire);
        let wanted = preview_due || decoder_idle;
        let frame = stream.dequeue(|view| Ok(if wanted && !view.is_error() { gray_of(layout, &view) } else { None }));
        let Ok(frame) = frame else { return fail("capture-failed") };
        let Some(gray) = frame else { continue };
        if preview_due {
            last_preview = Some(Instant::now());
            if write_preview(&mut stdout, &preview_of(&gray)).is_err() {
                return ExitCode::SUCCESS;
            }
        }
        if decoder_idle {
            busy.store(true, Ordering::Release);
            if jobs.send(gray).is_err() {
                return fail("internal");
            }
        }
    }
    ExitCode::SUCCESS
}

#[cfg(test)]
mod tests {
    use super::*;

    fn mode(pixels: Pixels, width: u32, height: u32) -> Mode {
        Mode { pixels, width, height }
    }

    #[test]
    fn smallest_mode_of_at_least_vga() {
        let modes = [
            mode(Pixels::Mjpeg, 1920, 1080),
            mode(Pixels::Mjpeg, 640, 480),
            mode(Pixels::Yuyv, 320, 240),
            mode(Pixels::Mjpeg, 1280, 720),
        ];
        assert_eq!(pick_mode(&modes), Some(mode(Pixels::Mjpeg, 640, 480)));
    }

    #[test]
    fn yuyv_wins_a_tie() {
        let modes = [mode(Pixels::Mjpeg, 640, 480), mode(Pixels::Yuyv, 640, 480)];
        assert_eq!(pick_mode(&modes), Some(mode(Pixels::Yuyv, 640, 480)));
    }

    #[test]
    fn a_small_camera_uses_its_largest_mode() {
        let modes = [mode(Pixels::Yuyv, 160, 120), mode(Pixels::Yuyv, 352, 288), mode(Pixels::Mjpeg, 320, 240)];
        assert_eq!(pick_mode(&modes), Some(mode(Pixels::Yuyv, 352, 288)));
    }

    #[test]
    fn a_narrow_tall_mode_is_not_big_enough() {
        let modes = [mode(Pixels::Yuyv, 800, 400), mode(Pixels::Yuyv, 1024, 768)];
        assert_eq!(pick_mode(&modes), Some(mode(Pixels::Yuyv, 1024, 768)));
    }

    #[test]
    fn no_modes() {
        assert_eq!(pick_mode(&[]), None);
    }

    #[test]
    fn stepwise_sizes_follow_the_step_grid() {
        assert_eq!(round_up_to_step(640, 160, 1920, 16), 640);
        assert_eq!(round_up_to_step(640, 100, 1920, 64), 676);
        assert_eq!(round_up_to_step(640, 100, 500, 64), 500);
        assert_eq!(round_up_to_step(480, 600, 1000, 8), 600);
        assert_eq!(round_up_to_step(480, 160, 1000, 0), 480);
    }

    #[test]
    fn preview_is_at_most_240_high() {
        let big = GrayImage::new(640, 480);
        assert_eq!(preview_of(&big).dimensions(), (320, 240));
        let small = GrayImage::new(160, 120);
        assert_eq!(preview_of(&small).dimensions(), (160, 120));
    }

    #[test]
    fn preview_packet_layout() {
        let mut out = Vec::new();
        let img = GrayImage::from_raw(3, 2, vec![1, 2, 3, 4, 5, 6]).unwrap();
        write_preview(&mut out, &img).unwrap();
        assert_eq!(out, [3, 0, 0, 0, 2, 0, 0, 0, 1, 2, 3, 4, 5, 6]);
    }

    #[test]
    fn yuyv_keeps_the_luma_bytes_and_skips_row_padding() {
        let layout = Layout { pixels: Pixels::Yuyv, width: 2, height: 2, stride: 6 };
        let frame = [10, 128, 20, 128, 99, 99, 30, 128, 40, 128];
        assert_eq!(gray_of(layout, &frame).unwrap().into_raw(), [10, 20, 30, 40]);
        assert_eq!(gray_of(layout, &frame[..9]), None);
    }
}
