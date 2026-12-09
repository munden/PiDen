//! Audio: audio SP tasks -> pw64-audio's RSP HLE (over the C address space); AI buffers -> an SDL2 audio
//! device through a drift-corrected ring. The ring + cubic resampler are adapted from pw64-audio's
//! `output.rs` (MIT, Birdman64), with SDL in place of cpal.

use crate::sdl;
use pw64_audio::{AudioHle, Rdram};
use pw64_game::memmap::{hle_readable, hle_writable};
use pw64_platform::{ai, headless, pi, vaddr};
use std::collections::VecDeque;
use std::ffi::c_void;
use std::sync::{Arc, Mutex};

const TARGET_SECS: f64 = 0.080;
const MAX_SECS: f64 = 0.300;
const MAX_ADJUST: f64 = 0.005;
const ADJUST_GAIN: f64 = 0.004;

pub struct Ring {
    q: VecDeque<[i16; 2]>,
    src_rate: f64,
    device_rate: f64,
    frac: f64,
    playing: bool,
    fill_avg: f64,
    underruns: u64,
    dropped: u64,
    pushed: u64,
    started: bool,
    volume: f32,
}

impl Ring {
    fn target(&self) -> usize {
        (self.src_rate * TARGET_SECS) as usize
    }

    fn push(&mut self, pcm: &[i16], rate: u32) {
        self.src_rate = rate as f64;
        self.q.extend(pcm.as_chunks::<2>().0.iter().copied());
        self.pushed += pcm.len() as u64 / 2;
        let max = (self.src_rate * MAX_SECS) as usize;
        if self.q.len() > max {
            let n = self.q.len() - self.target();
            self.q.drain(..n);
            self.dropped += n as u64;
        }
    }

    fn pull(&mut self, ratio: f64) -> [f32; 2] {
        if !self.playing {
            if self.q.len() >= self.target() {
                self.playing = true;
                self.started = true;
            } else {
                return [0.0; 2];
            }
        }
        if self.q.len() < 4 {
            self.playing = false;
            self.underruns += 1;
            return [0.0; 2];
        }
        let (p0, p1, p2, p3) = (self.q[0], self.q[1], self.q[2], self.q[3]);
        let t = self.frac as f32;
        let vol = self.volume;
        let out = [0, 1].map(|c| {
            let (a, b, cc, d) = (p0[c] as f32, p1[c] as f32, p2[c] as f32, p3[c] as f32);
            let v = b + 0.5 * t * (cc - a + t * (2.0 * a - 5.0 * b + 4.0 * cc - d + t * (3.0 * (b - cc) + d - a)));
            (v / 32768.0 * vol).clamp(-1.0, 1.0)
        });
        self.frac += ratio;
        while self.frac >= 1.0 && !self.q.is_empty() {
            self.q.pop_front();
            self.frac -= 1.0;
        }
        out
    }

    fn fill(&mut self, out: &mut [i16]) {
        self.fill_avg = self.fill_avg * 0.99 + self.q.len() as f64 * 0.01;
        let target = self.target() as f64;
        let err = (self.fill_avg - target) / target.max(1.0);
        let adjust = (err * ADJUST_GAIN).clamp(-MAX_ADJUST, MAX_ADJUST);
        let ratio = self.src_rate / self.device_rate * (1.0 + adjust);
        for f in out.chunks_exact_mut(2) {
            let [l, r] = self.pull(ratio);
            f[0] = (l * 32767.0) as i16;
            f[1] = (r * 32767.0) as i16;
        }
    }
}

pub type SharedRing = Arc<Mutex<Ring>>;

unsafe extern "C" fn callback(user: *mut c_void, stream: *mut u8, len: i32) {
    // SAFETY: `user` is the leaked `Arc<Mutex<Ring>>` pointer from `open`; SDL gives `len` bytes of s16 stereo.
    let ring = unsafe { &*(user as *const Mutex<Ring>) };
    let out = unsafe { std::slice::from_raw_parts_mut(stream as *mut i16, len as usize / 2) };
    match ring.lock() {
        Ok(mut r) => r.fill(out),
        Err(_) => out.fill(0),
    }
}

struct AudioMem {
    bad: Option<(u32, usize)>,
}

impl AudioMem {
    fn host(addr: u32, len: usize, write: bool) -> Option<usize> {
        let h = vaddr::to_host_in(vaddr::regions(), addr.wrapping_add(0x8000_0000));
        let ok = if write { hle_writable(h, len) } else { hle_readable(h, len) };
        ok.then_some(h)
    }
}

impl Rdram for AudioMem {
    fn read(&mut self, addr: u32, out: &mut [u8]) {
        match Self::host(addr, out.len(), false) {
            // SAFETY: bounds-checked against the mapped C address space.
            Some(h) => unsafe { std::ptr::copy_nonoverlapping(h as *const u8, out.as_mut_ptr(), out.len()) },
            None => {
                self.bad.get_or_insert((addr, out.len()));
                out.fill(0);
            }
        }
    }
    fn write(&mut self, addr: u32, data: &[u8]) {
        match Self::host(addr, data.len(), true) {
            // SAFETY: as above.
            Some(h) => unsafe { std::ptr::copy_nonoverlapping(data.as_ptr(), h as *mut u8, data.len()) },
            None => {
                self.bad.get_or_insert((addr, data.len()));
            }
        }
    }
}

/// Opens the SDL device (main thread, after SDL_Init). Returns the shared ring, or None without a device.
pub fn open(volume: f32) -> Option<SharedRing> {
    let ring = Arc::new(Mutex::new(Ring {
        q: VecDeque::new(),
        src_rate: 22050.0,
        device_rate: 48000.0,
        frac: 0.0,
        playing: false,
        fill_avg: 0.0,
        underruns: 0,
        dropped: 0,
        pushed: 0,
        started: false,
        volume,
    }));
    let user = Arc::into_raw(ring.clone()) as *mut c_void;
    let want = sdl::AudioSpec {
        freq: 48000,
        format: sdl::AUDIO_S16SYS,
        channels: 2,
        silence: 0,
        samples: 1024,
        padding: 0,
        size: 0,
        callback: Some(callback),
        userdata: user,
    };
    // SAFETY: plain SDL audio calls; `have` is written by SDL.
    unsafe {
        let mut have: sdl::AudioSpec = std::mem::zeroed();
        let dev = sdl::SDL_OpenAudioDevice(std::ptr::null(), 0, &want, &mut have, 0);
        if dev == 0 {
            eprintln!("[audio] no output device ({}); samples discarded", sdl::error());
            return None;
        }
        ring.lock().unwrap().device_rate = have.freq as f64;
        eprintln!("[audio] output: {} Hz, {} ch, {} samples", have.freq, have.channels, have.samples);
        sdl::SDL_PauseAudioDevice(dev, 0);
    }
    Some(ring)
}

/// Game thread, before `os::boot`: audio task handler + AI sink.
pub fn install(ring: Option<SharedRing>) {
    let lut = pi::rom_bytes().and_then(pw64_audio::lut::from_rom).unwrap_or_else(|| {
        eprintln!("[audio] resampler table not found in the ROM; using linear interpolation");
        pw64_audio::lut::linear()
    });
    let hle = Arc::new(Mutex::new(AudioHle::new(lut)));
    let h = hle.clone();
    headless::set_audio_task_handler(move |info| {
        let n = info.data_size as usize / 8;
        // SAFETY: `data_ptr` is the synthesizer's Acmd list (host pointer, `data_size` bytes of {u32, u32}).
        let list = unsafe { std::slice::from_raw_parts(info.data_ptr as *const [u32; 2], n) };
        let mut hle = h.lock().unwrap();
        hle.tasks += 1;
        let mut mem = AudioMem { bad: None };
        for &[w0, w1] in list.iter() {
            hle.exec(&mut mem, w0, w1);
            if let Some((addr, len)) = mem.bad.take() {
                static ONCE: std::sync::Once = std::sync::Once::new();
                ONCE.call_once(|| eprintln!("[audio] unmapped {addr:#x} (+{len:#x}) ignored (logged once)"));
            }
        }
    });
    ai::set_ai_sink(move |pcm, rate| {
        if let Some(r) = &ring {
            if let Ok(mut r) = r.lock() {
                r.push(pcm, rate);
            }
        }
    });
}
