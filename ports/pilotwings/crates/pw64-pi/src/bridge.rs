//! FFI to PiDen's C bridge (`bridge/piden_bridge.c`, linked by build.rs).
use std::ffi::{CString, c_char, c_int};

#[repr(C)]
#[derive(Default, Clone, Copy)]
pub struct Pad {
    pub buttons: u16,
    pub stick_x: i8,
    pub stick_y: i8,
    pub connected: bool,
    pub ext_x: i8,
    pub ext_y: i8,
    pub held: u16,
    pub lt: u8,
    pub rt: u8,
}

// Must stay the same size as the C `pdb_pad`: `pdb_read` writes the whole struct.
const _: () = assert!(std::mem::size_of::<Pad>() == 12);

unsafe extern "C" {
    fn pdb_pad_size() -> usize;
    fn pdb_init(game_id: *const c_char) -> c_int;
    fn pdb_shutdown();
    fn pdb_poll();
    fn pdb_read(player: c_int, out: *mut Pad);
    fn pdb_should_quit() -> bool;
    fn pdb_render_size(sw: c_int, sh: c_int, w: *mut c_int, h: *mut c_int, nearest: *mut bool) -> bool;
    fn pdb_fit_rect(w: c_int, h: c_int, sw: c_int, sh: c_int, x: *mut c_int, y: *mut c_int, fw: *mut c_int, fh: *mut c_int);
    fn pdb_frame_wanted() -> c_int;
    fn pdb_frame_put_rgba(px: *const u8, w: c_int, h: c_int, bottom_up: bool);
}

pub fn init(id: &str) -> i32 {
    let c = CString::new(id).unwrap();
    // SAFETY: plain call. A mismatch means bridge/piden_bridge.h changed without this file.
    assert_eq!(unsafe { pdb_pad_size() }, std::mem::size_of::<Pad>(), "pdb_pad layout changed");
    // SAFETY: valid NUL-terminated string; SDL is initialised.
    unsafe { pdb_init(c.as_ptr()) }
}
pub fn shutdown() {
    // SAFETY: plain call.
    unsafe { pdb_shutdown() }
}
pub fn poll() {
    // SAFETY: plain call.
    unsafe { pdb_poll() }
}
pub fn should_quit() -> bool {
    // SAFETY: plain call.
    unsafe { pdb_should_quit() }
}
pub fn read(player: i32) -> Pad {
    let mut p = Pad::default();
    // SAFETY: `p` is a valid repr(C) pdb_pad.
    unsafe { pdb_read(player, &mut p) };
    p
}
/// (w, h, nearest) when the game should render smaller than the screen.
pub fn render_size(sw: i32, sh: i32) -> Option<(u32, u32, bool)> {
    let (mut w, mut h, mut n) = (0, 0, false);
    // SAFETY: valid out pointers.
    let on = unsafe { pdb_render_size(sw, sh, &mut w, &mut h, &mut n) };
    on.then_some((w as u32, h as u32, n))
}
pub fn fit_rect(w: i32, h: i32, sw: i32, sh: i32) -> [i32; 4] {
    let (mut x, mut y, mut fw, mut fh) = (0, 0, 0, 0);
    // SAFETY: valid out pointers.
    unsafe { pdb_fit_rect(w, h, sw, sh, &mut x, &mut y, &mut fw, &mut fh) };
    [x, y, fw, fh]
}
pub fn frame_wanted() -> i32 {
    // SAFETY: plain call.
    unsafe { pdb_frame_wanted() }
}
pub fn frame_put_rgba(px: &[u8], w: u32, h: u32) {
    assert!(px.len() >= (w * h * 4) as usize);
    // SAFETY: the slice holds w*h RGBA pixels.
    unsafe { pdb_frame_put_rgba(px.as_ptr(), w as c_int, h as c_int, true) }
}
