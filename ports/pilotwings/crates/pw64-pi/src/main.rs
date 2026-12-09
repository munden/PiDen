//! Pilotwings 64 for PiDen: SDL2 + OpenGL ES 2.0 front end over the Birdman64 game core.
//!
//! Thread layout (as upstream's window): the game thread runs the decomp's C on the coroutine OS core
//! and interprets display lists into `Frame`s (hle.rs); this (main) thread owns the GL context, applies
//! the queued ops (gles.rs), presents, handles input / the PiDen remote / quit.
mod audio;
mod bridge;
mod gl;
mod gles;
mod hle;
mod sdl;
mod shadergen;

use gles::{Op, Options, Renderer};
use hle::{Hle, Shared};
use pw64_platform::os::vi::PresentRate;
use pw64_platform::{headless, os, pi};
use std::cell::RefCell;
use std::ffi::CString;
use std::path::PathBuf;
use std::rc::Rc;
use std::sync::Arc;
use std::sync::atomic::{AtomicBool, Ordering};
use std::time::{Duration, Instant};

static SHARED: std::sync::OnceLock<Arc<Shared>> = std::sync::OnceLock::new();
static SIGNALLED: AtomicBool = AtomicBool::new(false);

extern "C" fn on_signal(_: libc::c_int) {
    SIGNALLED.store(true, Ordering::Relaxed);
}

fn env(names: &[&str]) -> Option<String> {
    names.iter().find_map(|n| std::env::var(n).ok().filter(|v| !v.is_empty()))
}

fn env_f32(name: &str, default: f32) -> f32 {
    std::env::var(name).ok().and_then(|v| v.trim().parse().ok()).unwrap_or(default)
}

fn env_flag(name: &str, default: bool) -> bool {
    match std::env::var(name).ok().as_deref() {
        Some("0" | "off" | "false" | "no") => false,
        Some("") | None => default,
        Some(_) => true,
    }
}

fn fatal(msg: &str) -> ! {
    eprintln!("pilotwings: error: {msg}");
    bridge::shutdown();
    std::process::exit(1);
}

fn park_if_quit(sh: &Shared) {
    if sh.quit.load(Ordering::Acquire) {
        sh.parked.store(true, Ordering::Release);
        loop {
            std::thread::park();
        }
    }
}

/// The game thread (Birdman64 `run_game`, minus wgpu / settings overlay / input scripts).
fn game_thread(sh: Arc<Shared>, ring: Option<audio::SharedRing>, wide: f32, fill: bool, fps: Option<u32>) {
    let hle = Rc::new(RefCell::new(Hle::new(sh.clone())));
    let rate = fps.filter(|&f| f != 60).map(|f| PresentRate::from_millihertz(f * 1000));
    os::set_present_rate(rate);
    let h = hle.clone();
    headless::set_gfx_task_handler(move |info| h.borrow_mut().on_gfx_task(info));
    let h = hle.clone();
    headless::set_fb_copy_handler(move |dst, src| h.borrow_mut().fb_copy(dst, src));
    let h = hle.clone();
    headless::set_fb_pixels_handler(move |fb, idx, c| h.borrow_mut().fb_pixels(fb, idx, c));
    let (h, s) = (hle.clone(), sh.clone());
    os::set_retrace_hook(move |r| {
        park_if_quit(&s);
        if os::present_rate().is_none() {
            h.borrow_mut().present(r);
        }
    });
    let (h, s) = (hle.clone(), sh.clone());
    os::set_present_hook(move |p| {
        park_if_quit(&s);
        h.borrow_mut().latch(p.framebuffer, p.black);
    });
    let _ = SHARED.set(sh.clone());
    os::set_pause_hook(|| park_if_quit(SHARED.get().unwrap()));
    audio::install(ring);
    pw64_game::set_widescreen_aspect(wide);
    pw64_game::set_fill_screen(fill);
    pw64_game::set_visibility(env_flag("PW64_INFINITE_LOD", false), env_flag("PW64_INFINITE_VIEW", false));
    pw64_game::memmap::register_regions();
    os::boot(pw64_game::bootproc, std::ptr::null_mut());
    let cfg = os::RunConfig { max_retraces: std::env::var("PW64_MAX_RETRACES").ok().and_then(|v| v.parse().ok()), throttle: true };
    let stop = os::run(&cfg);
    eprintln!("stopped: {stop:?}\n{}", os::dump_threads());
    *sh.stop_code.lock().unwrap() = Some(if stop == os::Stop::RetraceLimit { 0 } else { 1 });
    sh.cv.notify_all();
    sh.parked.store(true, Ordering::Release);
    std::mem::forget(hle);
    loop {
        std::thread::park();
    }
}

fn parse_wh(s: &str) -> Option<(i32, i32)> {
    let (w, h) = s.split_once(['x', 'X'])?;
    Some((w.trim().parse().ok()?, h.trim().parse().ok()?))
}

fn main() {
    if std::env::args().nth(1).is_some_and(|a| a == "--version") {
        println!("pilotwings-pi (pw64-pi {}, Birdman64 core, GLES 2.0)", env!("CARGO_PKG_VERSION"));
        return;
    }
    // ---- paths
    let rom: PathBuf = env(&["PIDEN_ROM", "PGR_ROM", "PW64_ROM"])
        .or_else(|| std::env::args().nth(1))
        .map(PathBuf::from)
        .unwrap_or_else(|| fatal("no ROM: set PIDEN_ROM (or pass the path as the first argument)"));
    let saves = env(&["PGR_SAVE_DIR"])
        .map(PathBuf::from)
        .or_else(|| env(&["PIDEN_GAME_DIR"]).map(|d| PathBuf::from(d).join("saves")))
        .unwrap_or_else(|| PathBuf::from("saves"));
    let _ = std::fs::create_dir_all(&saves);
    headless::set_default_eep_path(saves.join("pw64.eep"));
    os::crash::set_crash_log_path(saves.join("crash.log"));
    // The game's C runs in relocated address-space regions (no fixed low link base on this build).
    if std::env::var_os("PW64_RELOC").is_none() {
        // SAFETY: single-threaded so far.
        unsafe { std::env::set_var("PW64_RELOC", "on") };
    }
    // SAFETY: handlers only touch an atomic.
    unsafe {
        libc::signal(libc::SIGTERM, on_signal as *const () as usize);
        libc::signal(libc::SIGINT, on_signal as *const () as usize);
    }
    eprintln!("{}", pw64_game::memmap::init());
    match pi::load_rom(Some(&rom)) {
        Ok(p) => eprintln!("ROM: {}", p.display()),
        Err(e) => fatal(&format!("{e:#}")),
    }

    // ---- SDL, window, ES 2.0 context
    // SAFETY: plain SDL calls from the main thread.
    let (win, ctx) = unsafe {
        if sdl::SDL_Init(sdl::INIT_VIDEO | sdl::INIT_AUDIO | sdl::INIT_EVENTS) != 0 {
            fatal(&format!("SDL_Init: {}", sdl::error()));
        }
        sdl::SDL_GL_SetAttribute(sdl::GL_CONTEXT_PROFILE_MASK, sdl::GL_CONTEXT_PROFILE_ES);
        sdl::SDL_GL_SetAttribute(sdl::GL_CONTEXT_MAJOR_VERSION, 2);
        sdl::SDL_GL_SetAttribute(sdl::GL_CONTEXT_MINOR_VERSION, 0);
        sdl::SDL_GL_SetAttribute(sdl::GL_DOUBLEBUFFER, 1);
        sdl::SDL_GL_SetAttribute(sdl::GL_DEPTH_SIZE, 0);
        sdl::SDL_GL_SetAttribute(sdl::GL_STENCIL_SIZE, 0);
        let title = CString::new("Pilotwings 64").unwrap();
        let (w, h, flags) = match env(&["PW64_WINDOW"]).as_deref().and_then(parse_wh) {
            Some((w, h)) => (w, h, sdl::WINDOW_OPENGL | sdl::WINDOW_SHOWN),
            None => (0, 0, sdl::WINDOW_OPENGL | sdl::WINDOW_SHOWN | sdl::WINDOW_FULLSCREEN_DESKTOP),
        };
        let win = sdl::SDL_CreateWindow(title.as_ptr(), 0x2FFF_0000, 0x2FFF_0000, w, h, flags);
        if win.is_null() {
            fatal(&format!("SDL_CreateWindow: {}", sdl::error()));
        }
        let ctx = sdl::SDL_GL_CreateContext(win);
        if ctx.is_null() {
            fatal(&format!("OpenGL ES 2.0 context: {}", sdl::error()));
        }
        sdl::SDL_ShowCursor(0);
        sdl::SDL_GL_SetSwapInterval(if env_flag("PW64_VSYNC", true) { 1 } else { 0 });
        (win, ctx)
    };
    let _ = ctx;
    // SAFETY: the context is current on this thread.
    let gl = match unsafe { gl::Gl::load(sdl::SDL_GL_GetProcAddress) } {
        Ok(g) => g,
        Err(e) => fatal(&e),
    };
    eprintln!(
        "[gl] {} / {} / {}, GLSL {}",
        gl.string(gl::VENDOR),
        gl.string(gl::RENDERER),
        gl.string(gl::VERSION),
        gl.string(gl::SHADING_LANGUAGE_VERSION)
    );
    if !gl.string(gl::VERSION).contains("OpenGL ES 2.0") {
        eprintln!("[gl] warning: not an ES 2.0 context; the shaders are GLSL ES 1.00 and should still work");
    }
    bridge::init("pilotwings");
    let drawable = |win| {
        let (mut w, mut h) = (0, 0);
        // SAFETY: valid window and out pointers.
        unsafe { sdl::SDL_GL_GetDrawableSize(win, &mut w, &mut h) };
        (w.max(1), h.max(1))
    };
    let (sw, sh) = drawable(win);
    let (rw, rh, mut nearest) = match bridge::render_size(sw, sh) {
        Some((w, h, n)) => (w, h, n),
        None => (sw as u32, sh as u32, false),
    };
    if env_flag("PW64_NEAREST", false) {
        nearest = true;
    }
    let aspect = rw as f32 / rh as f32;
    let wide = match env(&["PW64_WIDESCREEN"]).as_deref() {
        Some("0" | "off") => 0.0,
        Some(v) => v.parse::<f32>().ok().filter(|a| *a > 0.0).unwrap_or(if aspect > 1.34 { aspect } else { 0.0 }),
        None if aspect > 1.34 => aspect,
        None => 0.0,
    };
    let fill = env_flag("PW64_FILL", false);
    let opts = Options {
        widescreen: if wide > 0.0 { Some(wide) } else { None },
        fill_view: fill,
        mips: env_flag("PW64_MIPS", true),
        trilinear: env_flag("PW64_TRILINEAR", false),
        tex_budget_mb: env_f32("PW64_TEX_MB", 48.0) as usize,
        decal_units: env_f32("PW64_DECAL_UNITS", 1.0),
    };
    eprintln!(
        "[pw64] screen {sw}x{sh}, render {rw}x{rh}{}, widescreen {wide:.3}, fill {fill}",
        if nearest { " nearest" } else { "" }
    );
    // SAFETY: the context is current.
    let mut r = match unsafe { Renderer::new(gl, opts, (rw, rh)) } {
        Ok(r) => r,
        Err(e) => fatal(&e),
    };
    eprintln!("[gl] depth buffer {} bits", r.depth_bits());

    // ---- game thread
    let fps = env(&["PW64_FPS"]).and_then(|v| v.parse::<u32>().ok()).filter(|f| (30..=240).contains(f));
    let volume = env_f32("PW64_VOLUME", 1.0);
    let ring = audio::open(volume);
    let shared = Arc::new(Shared::default());
    {
        let s = shared.clone();
        std::thread::Builder::new()
            .name("pw64-game".into())
            .spawn(move || game_thread(s, ring, wide, fill, fps))
            .unwrap_or_else(|e| fatal(&format!("game thread: {e}")));
    }

    // ---- main loop
    let stats_on = env_flag("PW64_STATS", false);
    let mut ops: Vec<Op> = Vec::new();
    let mut shown: Option<u32> = None;
    let mut dirty = true;
    let mut want_preview = 0;
    let mut preview: Vec<u8> = Vec::new();
    let (mut presented, mut t_gl_ns, mut last_stat) = (0u64, 0u64, Instant::now());
    let mut exit_code = 0;
    let mut cpu_prev: Vec<(String, f64)> = Vec::new();
    let max_frames: u64 = env(&["PW64_EXIT_AFTER_FRAMES"]).and_then(|v| v.parse().ok()).unwrap_or(0);
    loop {
        // events
        let mut ev = sdl::Event::zeroed();
        // SAFETY: valid event buffer.
        while unsafe { sdl::SDL_PollEvent(&mut ev) } != 0 {
            let k = ev.kind();
            if k == sdl::EV_QUIT || (k == sdl::EV_WINDOW && ev.window_event() == sdl::WE_CLOSE) {
                SIGNALLED.store(true, Ordering::Relaxed);
            }
            if k == sdl::EV_WINDOW && ev.window_event() == sdl::WE_SIZE_CHANGED {
                dirty = true;
            }
        }
        bridge::poll();
        // The game is single-player: merge every pad (and the keyboard / remote) into controller 1.
        let (mut buttons, mut sx, mut sy) = (0u16, 0i32, 0i32);
        for p in 0..4 {
            let pad = bridge::read(p);
            if !pad.connected {
                continue;
            }
            buttons |= pad.buttons;
            if (pad.stick_x as i32).abs() > sx.abs() {
                sx = pad.stick_x as i32;
            }
            if (pad.stick_y as i32).abs() > sy.abs() {
                sy = pad.stick_y as i32;
            }
        }
        headless::set_controller(0, buttons, sx as i8, sy as i8);
        if SIGNALLED.load(Ordering::Relaxed) || bridge::should_quit() {
            break;
        }
        if let Some(code) = *shared.stop_code.lock().unwrap() {
            exit_code = code;
            break;
        }
        // drain
        let mut got = false;
        {
            let mut q = shared.q.lock().unwrap();
            if q.ops.is_empty() && q.show.is_none() && !dirty && want_preview == 0 {
                q = shared.cv.wait_timeout(q, Duration::from_millis(4)).unwrap().0;
            }
            if !q.ops.is_empty() || q.show.is_some() {
                std::mem::swap(&mut ops, &mut q.ops);
                if let Some(f) = q.show.take() {
                    shown = Some(f);
                    got = true;
                }
                shared.drained.notify_all();
            }
        }
        let t0 = Instant::now();
        for op in ops.drain(..) {
            r.apply(&op);
            if let Op::Draw { frame, .. } | Op::Pixels { frame, .. } = op {
                let mut pool = shared.pool.lock().unwrap();
                if pool.len() < 4 {
                    pool.push(frame);
                }
            }
        }
        if bridge::frame_wanted() > 0 {
            want_preview = 1;
        }
        if got || dirty {
            let screen = drawable(win);
            let fit = bridge::fit_rect(rw as i32, rh as i32, screen.0, screen.1);
            r.present(shown, (screen.0 as u32, screen.1 as u32), fit, nearest);
            if want_preview != 0
                && let Some(fb) = shown
                && let Some((w, h)) = r.read_fb(fb, &mut preview)
            {
                bridge::frame_put_rgba(&preview, w, h);
                want_preview = 0;
            }
            // SAFETY: valid window.
            unsafe { sdl::SDL_GL_SwapWindow(win) };
            dirty = false;
            presented += 1;
            if max_frames != 0 && presented >= max_frames {
                break;
            }
        }
        t_gl_ns += t0.elapsed().as_nanos() as u64;
        if stats_on && last_stat.elapsed() >= Duration::from_secs(2) {
            let s = r.reset_stats();
            let dt = last_stat.elapsed().as_secs_f64();
            let n = shared.interp_n.swap(0, Ordering::Relaxed).max(1);
            let it = shared.interp_ns.swap(0, Ordering::Relaxed);
            let vv = shared.verts.swap(0, Ordering::Relaxed);
            eprintln!(
                "[stats] {:.1} fps presented | per task: interp {:.2} ms, {} verts | per second: {} draws, {} tasks, {} tex uploads ({} KB), {} programs | GL thread busy {:.1}% | tex {} ({} KB) | rss {} MB",
                presented as f64 / dt,
                it as f64 / n as f64 / 1e6,
                vv / n,
                (s.draws as f64 / dt) as u32,
                (s.tasks as f64 / dt) as u32,
                s.tex_uploads,
                s.tex_upload_bytes / 1024,
                s.programs,
                t_gl_ns as f64 / dt / 1e7,
                r.texture_count(),
                r.texture_bytes() / 1024,
                rss_mb()
            );
            let cpu = thread_cpu();
            let line: Vec<String> = cpu
                .iter()
                .map(|(n, t)| {
                    let prev = cpu_prev.iter().find(|(pn, _)| pn == n).map_or(0.0, |p| p.1);
                    format!("{n} {:.0}%", (t - prev) / dt * 100.0)
                })
                .collect();
            eprintln!("[stats] cpu: {}", line.join(", "));
            cpu_prev = cpu;
            presented = 0;
            t_gl_ns = 0;
            last_stat = Instant::now();
        }
    }

    // ---- leave (the EEPROM file is written by the game as it saves; park the game thread first)
    eprintln!("[pw64] leaving");
    shared.quit.store(true, Ordering::Release);
    shared.drained.notify_all();
    let t = Instant::now();
    while !shared.parked.load(Ordering::Acquire) && t.elapsed() < Duration::from_secs(2) {
        std::thread::sleep(Duration::from_millis(5));
    }
    bridge::shutdown();
    std::process::exit(exit_code);
}

/// CPU seconds (user + system) used so far by threads, grouped by thread name (`/proc/self/task/*`).
fn thread_cpu() -> Vec<(String, f64)> {
    let tck = unsafe { libc::sysconf(libc::_SC_CLK_TCK) } as f64;
    let mut out: Vec<(String, f64)> = Vec::new();
    let Ok(rd) = std::fs::read_dir("/proc/self/task") else { return out };
    for e in rd.flatten() {
        let Ok(st) = std::fs::read_to_string(e.path().join("stat")) else { continue };
        let (Some(a), Some(b)) = (st.find('('), st.rfind(')')) else { continue };
        let name = st[a + 1..b].trim_end_matches(|c: char| c.is_ascii_digit() || c == '-').to_string();
        let f: Vec<&str> = st[b + 2..].split_whitespace().collect();
        let t = (f.get(11).and_then(|v| v.parse::<f64>().ok()).unwrap_or(0.0) + f.get(12).and_then(|v| v.parse::<f64>().ok()).unwrap_or(0.0)) / tck;
        match out.iter_mut().find(|(n, _)| *n == name) {
            Some(o) => o.1 += t,
            None => out.push((name, t)),
        }
    }
    out
}

fn rss_mb() -> u64 {
    std::fs::read_to_string("/proc/self/statm")
        .ok()
        .and_then(|s| s.split_whitespace().nth(1).and_then(|v| v.parse::<u64>().ok()))
        .map_or(0, |p| p * 4096 / (1 << 20))
}
