//! Game-thread side of the HLE graphics: interprets gfx tasks (pw64-gfx, over the C address space) into
//! `Frame`s and queues them, in game order, for the render thread (see `gles.rs`). Same structure as
//! Birdman64's `hle.rs` + `window.rs` queue, without wgpu, PNG dumps or texture packs.

use crate::gles::Op;
use pw64_game::memmap::hle_readable;
use pw64_gfx::{Frame, Interpreter, Memory, VecMemory};
use pw64_platform::os::vi::Retrace;
use pw64_platform::vaddr::{self, pw64_vmap};
use pw64_platform::{headless::GfxTaskInfo, vaddr::VMap};
use std::sync::atomic::{AtomicBool, AtomicU64, Ordering};
use std::sync::{Condvar, Mutex};
use std::time::Instant;

#[derive(Default)]
pub struct Queued {
    pub ops: Vec<Op>,
    pub show: Option<u32>,
    pub frames: u32,
}

/// Game thread -> render thread queue + frame pool going back.
#[derive(Default)]
pub struct Shared {
    pub q: Mutex<Queued>,
    pub cv: Condvar,
    pub drained: Condvar,
    pub pool: Mutex<Vec<Box<Frame>>>,
    pub quit: AtomicBool,
    pub parked: AtomicBool,
    pub stop_code: Mutex<Option<i32>>,
    /// Timing counters of the game thread (nanoseconds / counts), read by the stats line.
    pub interp_ns: AtomicU64,
    pub interp_n: AtomicU64,
    pub verts: AtomicU64,
}

/// Ops the render thread may lag behind before the game thread waits (graceful slow-down, like a slow N64).
const MAX_QUEUED_OPS: usize = 12;

struct GfxMemory;

impl GfxMemory {
    fn host(vm: &VMap, regions: &[vaddr::Region], addr: u32) -> usize {
        vm.to_host(addr).unwrap_or_else(|| vaddr::to_host_in(regions, addr))
    }
    fn read_addr(addr: u32) -> usize {
        let vm = pw64_vmap.load();
        Self::host(vm, vaddr::regions(), addr)
    }
    fn copy(addr: usize, out: &mut [u8]) {
        if out.is_empty() {
            return;
        }
        if hle_readable(addr, out.len()) {
            // SAFETY: the C address space is mapped host memory; `hle_readable` bounds-checked the read.
            unsafe { std::ptr::copy_nonoverlapping(addr as *const u8, out.as_mut_ptr(), out.len()) };
        } else {
            static WARNED: AtomicBool = AtomicBool::new(false);
            if !WARNED.swap(true, Ordering::Relaxed) {
                eprintln!("[hle] display list read unmapped {addr:#x} (+{:#x}); zeros", out.len());
            }
            out.fill(0);
        }
    }
}

impl Memory for GfxMemory {
    fn map(&self, raw: u32) -> Option<u32> {
        Some(if raw & 0x8000_0000 == 0 { raw | 0x8000_0000 } else { raw })
    }
    fn read_u32(&self, addr: u32) -> u32 {
        let mut b = [0u8; 4];
        Self::copy(Self::read_addr(addr), &mut b);
        u32::from_le_bytes(b)
    }
    fn read_bytes(&self, addr: u32, out: &mut [u8]) {
        Self::copy(Self::read_addr(addr), out);
        for pair in out.as_chunks_mut::<2>().0 {
            pair.swap(0, 1);
        }
    }
    fn read_raw(&self, addr: u32, out: &mut [u8]) {
        Self::copy(Self::read_addr(addr), out);
    }
}

fn fb_key(addr: usize) -> u32 {
    (addr & 0x1FFF_FFFF) as u32
}

pub struct Hle {
    interp: Interpreter,
    snow_interp: Interpreter,
    mem: GfxMemory,
    shared: std::sync::Arc<Shared>,
    ops: Vec<Op>,
    dirty: Vec<u32>,
    gfx_tasks: u64,
}

impl Hle {
    pub fn new(shared: std::sync::Arc<Shared>) -> Self {
        let mut interp = Interpreter::new();
        // The C side brackets the world view with widescreen tags (only that is extended past 4:3).
        interp.wide_tags = true;
        Self {
            interp,
            snow_interp: Interpreter::new(),
            mem: GfxMemory,
            shared,
            ops: Vec::new(),
            dirty: Vec::new(),
            gfx_tasks: 0,
        }
    }

    pub fn on_gfx_task(&mut self, info: &GfxTaskInfo) {
        self.gfx_tasks += 1;
        let dl = vaddr::to_vaddr(info.data_ptr);
        let mut frame = self.shared.pool.lock().unwrap().pop().unwrap_or_default();
        let t0 = Instant::now();
        self.interp.run_into(&self.mem, dl, &mut frame);
        self.shared.interp_ns.fetch_add(t0.elapsed().as_nanos() as u64, Ordering::Relaxed);
        self.shared.interp_n.fetch_add(1, Ordering::Relaxed);
        self.shared.verts.fetch_add(frame.vertices.len() as u64, Ordering::Relaxed);
        if self.gfx_tasks == 1 {
            let unk = self.interp.unknown_opcodes();
            eprintln!(
                "[hle] first gfx task: {} draws, {} tris, {} textures{}",
                frame.draws.len(),
                frame.triangle_count(),
                frame.textures.len(),
                if unk.is_empty() { String::new() } else { format!(", unimplemented opcodes {unk:02X?}") }
            );
        }
        let fb = fb_key(vaddr::to_vaddr(info.framebuffer) as usize);
        self.ops.push(Op::Draw { fb, frame });
        self.touch(fb);
    }

    pub fn fb_copy(&mut self, dst: u32, src: u32) {
        let (dst, src) = (fb_key(dst as usize), fb_key(src as usize));
        self.ops.push(Op::Copy { dst, src });
        self.touch(dst);
    }

    pub fn fb_pixels(&mut self, fb_raw: u32, idx: &[u32], color: u16) {
        let mut mem = VecMemory::default();
        let dl = pw64_gfx::pixels::fill_pixels_dl(&mut mem, fb_raw, idx, color);
        let mut frame = self.snow_interp.run(&mem, dl);
        pw64_gfx::pixels::place_in_view(&mut frame);
        let fb = fb_key(fb_raw as usize);
        self.ops.push(Op::Pixels { fb, frame: Box::new(frame) });
        self.touch(fb);
    }

    fn touch(&mut self, fb: u32) {
        if !self.dirty.contains(&fb) {
            self.dirty.push(fb);
        }
    }

    /// Swap latch (VI retrace, or the present tick): hand the queued ops + the newly shown framebuffer over.
    pub fn latch(&mut self, framebuffer: usize, black: bool) {
        if framebuffer == 0 || black {
            return;
        }
        let fb = fb_key(vaddr::to_vaddr(framebuffer) as usize);
        let newly = self.dirty.iter().position(|&f| f == fb).map(|i| {
            self.dirty.swap_remove(i);
            fb
        });
        if newly.is_none() && self.ops.is_empty() {
            return;
        }
        let sh = &self.shared;
        let mut q = sh.q.lock().unwrap();
        while q.ops.len() >= MAX_QUEUED_OPS && !sh.quit.load(Ordering::Acquire) {
            q = sh.drained.wait_timeout(q, std::time::Duration::from_millis(50)).unwrap().0;
        }
        q.ops.append(&mut self.ops);
        if newly.is_some() {
            q.show = newly;
            q.frames += 1;
        }
        drop(q);
        sh.cv.notify_one();
    }

    pub fn present(&mut self, r: &Retrace) {
        self.latch(r.framebuffer, r.black);
    }
}
