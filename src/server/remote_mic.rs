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
        let (tx, rx) = mpsc::sync_channel(8);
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
    let pcm = Arc::new(ArrayQueue::<f32>::new(5760));
    let reader = pcm.clone();
    let enabled = alive.clone();
    let on_error = alive.clone();
    let mut primed = false;
    let stream = device.build_output_stream(
        &fmt.config(),
        move |dst: &mut [f32], _: &cpal::OutputCallbackInfo| {
            dst.fill(0.);
            if !enabled.load(Ordering::Acquire) {
                return;
            }
            if !primed && reader.len() < 960 {
                return;
            }
            primed = true;
            for s in dst {
                if let Some(sample) = reader.pop() {
                    *s = sample;
                } else {
                    primed = false;
                    break;
                }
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
    while alive.load(Ordering::Acquire) {
        match rx.recv_timeout(Duration::from_millis(100)) {
            Ok(Packet::Reset) => {
                decoder = Decoder::new(48000, Mono)?;
                while pcm.pop().is_some() {}
            }
            Ok(Packet::Audio(at, bytes)) => {
                if at.elapsed() > Duration::from_millis(100) {
                    continue;
                }
                let count = decoder.decode_float(&bytes, &mut samples, false)?;
                if pcm.len() + count > pcm.capacity() {
                    while pcm.pop().is_some() {}
                }
                for &s in &samples[..count] {
                    let _ = pcm.push(s.clamp(-1., 1.));
                }
            }
            Err(mpsc::RecvTimeoutError::Timeout) => continue,
            Err(mpsc::RecvTimeoutError::Disconnected) => break,
        }
    }
    Ok(())
}
