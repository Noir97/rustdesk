// macOS-only prototype. Local CM chooses the route. No peer-specified device name.
use cpal::traits::{DeviceTrait, HostTrait, StreamTrait};
use crossbeam_queue::ArrayQueue;
use hbb_common::{anyhow::anyhow, log, ResultType};
use magnum_opus::{Channels::Mono, Decoder};
use std::{
    sync::{
        atomic::{AtomicBool, Ordering},
        mpsc::{self, Receiver, SyncSender},
        Arc,
    },
    time::{Duration, Instant},
};

const ENDPOINT: &str = "RD Mic Lab";
// A desktop voice frame spans 10 ms. Reserve enough room for a delayed
// burst without clearing the whole playout buffer on catch-up.
const SAMPLES_PER_MS: usize = 48;
const PREFILL: usize = 120 * SAMPLES_PER_MS;
const QUEUE_MS: usize = 240;
static BUSY: AtomicBool = AtomicBool::new(false);
struct Lease;
impl Drop for Lease {
    fn drop(&mut self) {
        BUSY.store(false, Ordering::Release);
    }
}
pub(super) fn busy() -> bool {
    BUSY.load(Ordering::Acquire)
}
enum Packet {
    Reset,
    Audio(Instant, Vec<u8>),
}
pub(super) struct Session {
    alive: Arc<AtomicBool>,
    tx: SyncSender<Packet>,
    worker: std::thread::JoinHandle<()>,
    configured: bool,
    started: Instant,
}
impl Drop for Session {
    fn drop(&mut self) {
        // Never drain pending audio into a later session.
        self.alive.store(false, Ordering::Release);
    }
}
impl Session {
    pub(super) fn open() -> Option<Self> {
        BUSY.compare_exchange(false, true, Ordering::AcqRel, Ordering::Acquire)
            .ok()?;
        let lease = Lease;
        let (ready, checked) = mpsc::sync_channel(1);
        let (tx, rx) = mpsc::sync_channel(QUEUE_MS / 10);
        let alive = Arc::new(AtomicBool::new(true));
        let run = alive.clone();
        let worker = std::thread::Builder::new()
            .name("remote-mic".into())
            .spawn(move || {
                let _lease = lease;
                if let Err(e) = serve(rx, ready, run.clone()) {
                    log::warn!("Remote mic stopped: {e:#}");
                }
                run.store(false, Ordering::Release);
            })
            .ok()?;
        let session = Self {
            alive,
            tx,
            worker,
            configured: false,
            started: Instant::now(),
        };
        checked.recv_timeout(Duration::from_secs(3)).ok()?;
        Some(session)
    }
    pub(super) fn healthy(&self) -> bool {
        self.alive.load(Ordering::Acquire)
            && !self.worker.is_finished()
            && (self.configured || self.started.elapsed() < Duration::from_secs(10))
    }
    pub(super) fn configure(&mut self, rate: u32, channels: u32) -> bool {
        self.configured = matches!(rate, 8000 | 12000 | 16000 | 24000 | 48000)
            && matches!(channels, 1 | 2)
            && self.tx.try_send(Packet::Reset).is_ok();
        self.configured
    }
    pub(super) fn push(&self, data: &[u8]) -> bool {
        self.configured
            && self.healthy()
            && (1..=4096).contains(&data.len())
            && self
                .tx
                .try_send(Packet::Audio(Instant::now(), data.to_vec()))
                .is_ok()
    }
}

fn serve(rx: Receiver<Packet>, ready: SyncSender<()>, alive: Arc<AtomicBool>) -> ResultType<()> {
    let host = cpal::default_host();
    let mut matches = host
        .output_devices()?
        .filter(|d| d.name().ok().as_deref() == Some(ENDPOINT));
    let device = matches
        .next()
        .ok_or_else(|| anyhow!("RD Mic Lab missing"))?;
    let fmt = device.default_output_config()?;
    if matches.next().is_some()
        || fmt.channels() != 1
        || fmt.sample_rate().0 != 48000
        || fmt.sample_format() != cpal::SampleFormat::F32
    {
        return Err(anyhow!("ambiguous or unsupported RD Mic Lab endpoint"));
    }
    // Use the enumerated device, never default_output_device(). Do not change the HAL buffer size.
    let pcm = Arc::new(ArrayQueue::<(u64, f32)>::new(QUEUE_MS * SAMPLES_PER_MS));
    let reader = pcm.clone();
    let enabled = alive.clone();
    let on_error = alive.clone();
    let mut playout = Playout::default();
    let stream = device.build_output_stream(
        &fmt.config(),
        move |dst: &mut [f32], _: &cpal::OutputCallbackInfo| {
            if enabled.load(Ordering::Acquire) {
                playout.render(&reader, dst);
            } else {
                dst.fill(0.);
            }
        },
        move |_| on_error.store(false, Ordering::Release),
        None,
    )?;
    stream.play()?;
    let mut decoder = Decoder::new(48000, Mono)?;
    let mut samples = vec![0f32; 5760];
    if ready.send(()).is_err() {
        return Ok(());
    }
    let mut sequence = 0u64;
    while alive.load(Ordering::Acquire) {
        match rx.recv_timeout(Duration::from_millis(100)) {
            Ok(Packet::Reset) => {
                decoder = Decoder::new(48000, Mono)?;
                while pcm.pop().is_some() {}
            }
            Ok(Packet::Audio(at, bytes)) => {
                let count = decoder.decode_float(&bytes, &mut samples, false)?;
                if at.elapsed() > Duration::from_millis(100) {
                    sequence += count as u64;
                    continue;
                }
                for &s in &samples[..count] {
                    // Keep the newest audio when the device clock lags.
                    pcm.force_push((sequence, s.clamp(-1., 1.)));
                    sequence += 1;
                }
            }
            Err(mpsc::RecvTimeoutError::Timeout) => continue,
            Err(mpsc::RecvTimeoutError::Disconnected) => break,
        }
    }
    Ok(())
}

#[derive(Default)]
struct Playout {
    next: Option<u64>,
    silent: usize,
}

impl Playout {
    fn render(&mut self, pcm: &ArrayQueue<(u64, f32)>, dst: &mut [f32]) {
        dst.fill(0.);
        // Bound work in the device callback even if the producer keeps pushing.
        let available = pcm.len();
        if dst.is_empty() || (self.next.is_none() && available < PREFILL) {
            return;
        }
        let mut filled = 0;
        for _ in 0..available {
            let Some((seq, value)) = pcm.pop() else {
                break;
            };
            if self.next.is_some_and(|next| seq < next) {
                continue;
            }
            dst[filled] = value;
            self.next = Some(seq + 1);
            self.silent = 0;
            filled += 1;
            if filled == dst.len() {
                return;
            }
        }
        // Time rendered as silence has passed. Playing a late burst in full
        // would delay every subsequent word for the rest of the call.
        let gap = dst.len() - filled;
        self.silent += gap;
        self.next = if self.silent >= 500 * SAMPLES_PER_MS {
            // The upstream zero gate can stop sending frames altogether.
            None
        } else {
            self.next.map(|next| next + gap as u64)
        };
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn delayed_audio_does_not_shift_the_rest_of_the_call() {
        let pcm = ArrayQueue::new(PREFILL);
        let mut playout = Playout::default();
        for i in 0..PREFILL {
            pcm.push((i as u64, 0.25)).unwrap();
        }
        let mut first = vec![0.; PREFILL + 480];
        playout.render(&pcm, &mut first);
        assert!(first[..PREFILL].iter().all(|&s| s == 0.25));
        assert!(first[PREFILL..].iter().all(|&s| s == 0.));
        for i in 0..960 {
            let value = if i < 480 { 0.5 } else { 0.75 };
            pcm.push(((PREFILL + i) as u64, value)).unwrap();
        }
        let mut resumed = [0.; 480];
        playout.render(&pcm, &mut resumed);
        assert_eq!(resumed, [0.75; 480]);
    }
}
