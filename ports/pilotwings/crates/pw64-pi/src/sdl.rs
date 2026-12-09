//! Minimal hand-written SDL2 FFI (only what this port calls). libSDL2 is linked by build.rs.
#![allow(non_camel_case_types, dead_code)]

use std::ffi::{c_char, c_int, c_void};

pub const INIT_AUDIO: u32 = 0x10;
pub const INIT_VIDEO: u32 = 0x20;
pub const INIT_EVENTS: u32 = 0x4000;

pub const WINDOW_OPENGL: u32 = 2;
pub const WINDOW_SHOWN: u32 = 4;
pub const WINDOW_RESIZABLE: u32 = 0x20;
pub const WINDOW_FULLSCREEN_DESKTOP: u32 = 0x1001;

pub const GL_RED_SIZE: c_int = 0;
pub const GL_GREEN_SIZE: c_int = 1;
pub const GL_BLUE_SIZE: c_int = 2;
pub const GL_ALPHA_SIZE: c_int = 3;
pub const GL_DOUBLEBUFFER: c_int = 5;
pub const GL_DEPTH_SIZE: c_int = 6;
pub const GL_STENCIL_SIZE: c_int = 7;
pub const GL_CONTEXT_MAJOR_VERSION: c_int = 17;
pub const GL_CONTEXT_MINOR_VERSION: c_int = 18;
pub const GL_CONTEXT_PROFILE_MASK: c_int = 21;
pub const GL_CONTEXT_PROFILE_ES: c_int = 4;

pub const EV_QUIT: u32 = 0x100;
pub const EV_WINDOW: u32 = 0x200;
pub const EV_KEYDOWN: u32 = 0x300;
pub const WE_SIZE_CHANGED: u8 = 6;
pub const WE_CLOSE: u8 = 14;

pub const AUDIO_S16SYS: u16 = 0x8010;

pub type Window = c_void;
pub type GlContext = *mut c_void;

/// SDL_Event is a 56-byte union; only the header fields are decoded here.
#[repr(C, align(8))]
pub struct Event {
    pub raw: [u8; 56],
}

impl Event {
    pub fn zeroed() -> Self {
        Event { raw: [0; 56] }
    }
    pub fn kind(&self) -> u32 {
        u32::from_ne_bytes(self.raw[0..4].try_into().unwrap())
    }
    /// SDL_WindowEvent.event
    pub fn window_event(&self) -> u8 {
        self.raw[12]
    }
    /// SDL_KeyboardEvent.keysym.sym
    pub fn key_sym(&self) -> i32 {
        i32::from_ne_bytes(self.raw[20..24].try_into().unwrap())
    }
}

#[repr(C)]
pub struct AudioSpec {
    pub freq: c_int,
    pub format: u16,
    pub channels: u8,
    pub silence: u8,
    pub samples: u16,
    pub padding: u16,
    pub size: u32,
    pub callback: Option<unsafe extern "C" fn(*mut c_void, *mut u8, c_int)>,
    pub userdata: *mut c_void,
}

unsafe extern "C" {
    pub fn SDL_Init(flags: u32) -> c_int;
    pub fn SDL_InitSubSystem(flags: u32) -> c_int;
    pub fn SDL_Quit();
    pub fn SDL_GetError() -> *const c_char;
    pub fn SDL_SetHint(name: *const c_char, value: *const c_char) -> c_int;
    pub fn SDL_GetCurrentVideoDriver() -> *const c_char;
    pub fn SDL_GL_SetAttribute(attr: c_int, value: c_int) -> c_int;
    pub fn SDL_CreateWindow(title: *const c_char, x: c_int, y: c_int, w: c_int, h: c_int, flags: u32) -> *mut Window;
    pub fn SDL_DestroyWindow(w: *mut Window);
    pub fn SDL_GL_CreateContext(w: *mut Window) -> GlContext;
    pub fn SDL_GL_DeleteContext(c: GlContext);
    pub fn SDL_GL_MakeCurrent(w: *mut Window, c: GlContext) -> c_int;
    pub fn SDL_GL_SetSwapInterval(i: c_int) -> c_int;
    pub fn SDL_GL_SwapWindow(w: *mut Window);
    pub fn SDL_GL_GetDrawableSize(w: *mut Window, pw: *mut c_int, ph: *mut c_int);
    pub fn SDL_GL_GetProcAddress(name: *const c_char) -> *mut c_void;
    pub fn SDL_ShowCursor(toggle: c_int) -> c_int;
    pub fn SDL_PollEvent(e: *mut Event) -> c_int;
    pub fn SDL_Delay(ms: u32);
    pub fn SDL_OpenAudioDevice(name: *const c_char, capture: c_int, want: *const AudioSpec, have: *mut AudioSpec, allowed: c_int) -> u32;
    pub fn SDL_PauseAudioDevice(dev: u32, pause: c_int);
    pub fn SDL_CloseAudioDevice(dev: u32);
}

pub fn error() -> String {
    // SAFETY: SDL_GetError returns a valid NUL-terminated string.
    unsafe { std::ffi::CStr::from_ptr(SDL_GetError()).to_string_lossy().into_owned() }
}
