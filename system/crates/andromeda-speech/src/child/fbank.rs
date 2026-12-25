//! Streaming log-mel as `NeMo`'s `AudioToMelSpectrogramPreprocessor` computes it for the listening model:
//! pre-emphasis 0.97 over the whole sound, a 25 ms symmetric Hann window every 10 ms centred on the hop (zeros
//! before the start), 512-point power spectrum, 80 Slaney-scale Slaney-normalised mel bins from 0 to 8 kHz,
//! `ln(energy + 2^-24)`, no dither and no normalisation. The text differs with any other features.

use realfft::{RealFftPlanner, RealToComplex, num_complex::Complex32};
use std::sync::Arc;

pub const BINS: usize = 80;
const WINDOW: usize = 400;
const SHIFT: usize = 160;
const FFT: usize = 512;
const PREEMPHASIS: f32 = 0.97;
const LOG_GUARD: f32 = f32::EPSILON / 2.0;

pub struct Fbank {
    fft: Arc<dyn RealToComplex<f32>>,
    window: [f32; WINDOW],
    /// Per mel bin: first FFT bin and the weights from there.
    mel: Vec<(usize, Vec<f32>)>,
}

/// The features of one stream of audio.
#[derive(Default)]
pub struct Frames {
    /// Frames from number `dropped` on, `BINS` values each.
    values: Vec<f32>,
    dropped: usize,
    /// Audio not yet out of reach of a later frame; its first sample is sample `offset` of the stream.
    samples: Vec<f32>,
    offset: usize,
}

impl Frames {
    /// The number of frames the stream has had.
    pub fn count(&self) -> usize {
        self.dropped + self.values.len() / BINS
    }

    /// Frames `from..to`, which must not have been dropped.
    pub fn range(&self, from: usize, to: usize) -> &[f32] {
        &self.values[(from - self.dropped) * BINS..(to - self.dropped) * BINS]
    }

    /// Frees the frames before number `frame`.
    pub fn drop_before(&mut self, frame: usize) {
        let gone = frame.saturating_sub(self.dropped).min(self.values.len() / BINS);
        self.values.drain(..gone * BINS);
        self.dropped += gone;
    }
}

fn mel_of(hz: f32) -> f32 {
    if hz <= 1000.0 { hz * 3.0 / 200.0 } else { 15.0 + 14.545_078_f32 * (hz / 1000.0).ln() }
}

fn hz_of(mel: f32) -> f32 {
    if mel <= 15.0 { 200.0 / 3.0 * mel } else { 1000.0 * ((mel - 15.0) * 0.068_751_775_f32).exp() }
}

fn mel_banks() -> Vec<(usize, Vec<f32>)> {
    let bin_width = 16_000.0_f32 / FFT as f32;
    let (low, high) = (mel_of(0.0), mel_of(8000.0));
    let delta = (high - low) / (BINS + 1) as f32;
    (0..BINS)
        .map(|bin| {
            let [left, center, right] = [0, 1, 2].map(|i| hz_of(low + (bin + i) as f32 * delta));
            let weight = |hz: f32| {
                let w = if hz <= center { (hz - left) / (center - left) } else { (right - hz) / (right - center) };
                w * (2.0 / (right - left))
            };
            let inside: Vec<usize> =
                (0..=FFT / 2).filter(|&i| (i as f32 * bin_width) > left && (i as f32 * bin_width) < right).collect();
            let first = inside.first().copied().unwrap_or(0);
            (first, inside.iter().map(|&i| weight(i as f32 * bin_width)).collect())
        })
        .collect()
}

impl Default for Fbank {
    fn default() -> Self {
        let step = 2.0 * std::f64::consts::PI / (WINDOW - 1) as f64;
        let mut window = [0.0; WINDOW];
        for (i, w) in window.iter_mut().enumerate() {
            *w = (0.5 - 0.5 * (step * i as f64).cos()) as f32;
        }
        Self { fft: RealFftPlanner::new().plan_fft_forward(FFT), window, mel: mel_banks() }
    }
}

impl Fbank {
    /// Adds the frames that `samples` complete.
    pub fn accept(&self, stream: &mut Frames, samples: &[f32]) {
        stream.samples.extend_from_slice(samples);
        let total = stream.offset + stream.samples.len();
        // Frame f covers the samples from f * SHIFT - WINDOW / 2 on.
        let count = (total + SHIFT).saturating_sub(WINDOW / 2) / SHIFT;
        let mut input = self.fft.make_input_vec();
        let mut spectrum = self.fft.make_output_vec();
        let mut scratch = self.fft.make_scratch_vec();
        for f in stream.count()..count {
            let first = (f * SHIFT) as i64 - (WINDOW / 2) as i64;
            let mut frame = [0.0_f32; WINDOW];
            for (s, value) in frame.iter_mut().enumerate() {
                let Ok(at) = usize::try_from(first + s as i64) else { continue };
                if at >= total {
                    break;
                }
                let i = at - stream.offset;
                let previous = if at == 0 { 0.0 } else { stream.samples[i - 1] };
                *value = stream.samples[i] - PREEMPHASIS * previous;
            }
            input.fill(0.0);
            for (out, (x, w)) in input.iter_mut().zip(frame.iter().zip(&self.window)) {
                *out = x * w;
            }
            // The lengths are fixed and right, so the transform cannot fail.
            let _ = self.fft.process_with_scratch(&mut input, &mut spectrum, &mut scratch);
            let power = |c: &Complex32| c.re * c.re + c.im * c.im;
            for (first_bin, weights) in &self.mel {
                let energy: f32 = weights.iter().zip(&spectrum[*first_bin..]).map(|(w, c)| w * power(c)).sum();
                stream.values.push((energy + LOG_GUARD).ln());
            }
        }
        // The next frame's first sample needs the one before it for the pre-emphasis.
        let keep_from = (count * SHIFT).saturating_sub(WINDOW / 2 + 1);
        let discard = keep_from.saturating_sub(stream.offset).min(stream.samples.len());
        stream.samples.drain(..discard);
        stream.offset += discard;
    }
}
