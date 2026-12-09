//! OpenGL ES 2.0 entry points, loaded through SDL_GL_GetProcAddress. Only core ES 2.0 functions.
#![allow(non_snake_case, dead_code, clippy::too_many_arguments)]

use std::ffi::{CString, c_char, c_void};

pub type GLenum = u32;
pub type GLuint = u32;
pub type GLint = i32;
pub type GLsizei = i32;
pub type GLfloat = f32;
pub type GLboolean = u8;

pub const FALSE: GLboolean = 0;
pub const TRUE: GLboolean = 1;
pub const TRIANGLES: GLenum = 4;
pub const DEPTH_TEST: GLenum = 0x0B71;
pub const CULL_FACE: GLenum = 0x0B44;
pub const BLEND: GLenum = 0x0BE2;
pub const SCISSOR_TEST: GLenum = 0x0C11;
pub const POLYGON_OFFSET_FILL: GLenum = 0x8037;
pub const CW: GLenum = 0x0900;
pub const CCW: GLenum = 0x0901;
pub const FRONT: GLenum = 0x0404;
pub const BACK: GLenum = 0x0405;
pub const LEQUAL: GLenum = 0x0203;
pub const ALWAYS: GLenum = 0x0207;
pub const SRC_ALPHA: GLenum = 0x0302;
pub const ONE_MINUS_SRC_ALPHA: GLenum = 0x0303;
pub const ONE: GLenum = 1;
pub const COLOR_BUFFER_BIT: GLenum = 0x4000;
pub const DEPTH_BUFFER_BIT: GLenum = 0x0100;
pub const TEXTURE_2D: GLenum = 0x0DE1;
pub const TEXTURE0: GLenum = 0x84C0;
pub const TEXTURE_MAG_FILTER: GLenum = 0x2800;
pub const TEXTURE_MIN_FILTER: GLenum = 0x2801;
pub const TEXTURE_WRAP_S: GLenum = 0x2802;
pub const TEXTURE_WRAP_T: GLenum = 0x2803;
pub const NEAREST: GLint = 0x2600;
pub const LINEAR: GLint = 0x2601;
pub const NEAREST_MIPMAP_NEAREST: GLint = 0x2700;
pub const LINEAR_MIPMAP_NEAREST: GLint = 0x2701;
pub const LINEAR_MIPMAP_LINEAR: GLint = 0x2703;
pub const REPEAT: GLint = 0x2901;
pub const CLAMP_TO_EDGE: GLint = 0x812F;
pub const MIRRORED_REPEAT: GLint = 0x8370;
pub const UNSIGNED_BYTE: GLenum = 0x1401;
pub const UNSIGNED_SHORT_5_5_5_1: GLenum = 0x8034;
pub const FLOAT: GLenum = 0x1406;
pub const RGBA: GLenum = 0x1908;
pub const RGB: GLenum = 0x1907;
pub const LUMINANCE_ALPHA: GLenum = 0x190A;
pub const UNPACK_ALIGNMENT: GLenum = 0x0CF5;
pub const PACK_ALIGNMENT: GLenum = 0x0D05;
pub const FRAMEBUFFER: GLenum = 0x8D40;
pub const RENDERBUFFER: GLenum = 0x8D41;
pub const COLOR_ATTACHMENT0: GLenum = 0x8CE0;
pub const DEPTH_ATTACHMENT: GLenum = 0x8D00;
pub const DEPTH_COMPONENT16: GLenum = 0x81A5;
pub const DEPTH_COMPONENT24_OES: GLenum = 0x81A6;
pub const FRAMEBUFFER_COMPLETE: GLenum = 0x8CD5;
pub const VERTEX_SHADER: GLenum = 0x8B31;
pub const FRAGMENT_SHADER: GLenum = 0x8B30;
pub const COMPILE_STATUS: GLenum = 0x8B81;
pub const LINK_STATUS: GLenum = 0x8B82;
pub const INFO_LOG_LENGTH: GLenum = 0x8B84;
pub const ARRAY_BUFFER: GLenum = 0x8892;
pub const STREAM_DRAW: GLenum = 0x88E0;
pub const VENDOR: GLenum = 0x1F00;
pub const RENDERER: GLenum = 0x1F01;
pub const VERSION: GLenum = 0x1F02;
pub const EXTENSIONS: GLenum = 0x1F03;
pub const SHADING_LANGUAGE_VERSION: GLenum = 0x8B8C;
pub const MAX_TEXTURE_SIZE: GLenum = 0x0D33;
pub const MAX_VERTEX_ATTRIBS: GLenum = 0x8869;
pub const MAX_VARYING_VECTORS: GLenum = 0x8DFC;

macro_rules! gl_table {
    ($( $name:ident ( $($arg:ident : $ty:ty),* ) $(-> $ret:ty)? ;)*) => {
        pub struct Gl { $( pub $name: unsafe extern "C" fn($($ty),*) $(-> $ret)?, )* }
        impl Gl {
            /// # Safety
            /// A GL ES 2.0 context must be current on this thread.
            pub unsafe fn load(get: unsafe extern "C" fn(*const c_char) -> *mut c_void) -> Result<Gl, String> {
                Ok(Gl { $( $name: {
                    let n = CString::new(concat!("gl", stringify!($name))).unwrap();
                    // SAFETY: get is SDL_GL_GetProcAddress; the returned pointer has the ES 2.0 signature.
                    let p = unsafe { get(n.as_ptr()) };
                    if p.is_null() { return Err(format!("missing GL function gl{}", stringify!($name))); }
                    unsafe { std::mem::transmute::<*mut c_void, unsafe extern "C" fn($($ty),*) $(-> $ret)?>(p) }
                }, )* })
            }
        }
    };
}

gl_table! {
    GetString(name: GLenum) -> *const u8;
    GetError() -> GLenum;
    GetIntegerv(pname: GLenum, data: *mut GLint);
    Viewport(x: GLint, y: GLint, w: GLsizei, h: GLsizei);
    Scissor(x: GLint, y: GLint, w: GLsizei, h: GLsizei);
    Enable(cap: GLenum);
    Disable(cap: GLenum);
    ClearColor(r: GLfloat, g: GLfloat, b: GLfloat, a: GLfloat);
    ClearDepthf(d: GLfloat);
    Clear(mask: GLenum);
    ColorMask(r: GLboolean, g: GLboolean, b: GLboolean, a: GLboolean);
    DepthMask(f: GLboolean);
    DepthFunc(f: GLenum);
    PolygonOffset(factor: GLfloat, units: GLfloat);
    CullFace(mode: GLenum);
    FrontFace(mode: GLenum);
    BlendFuncSeparate(a: GLenum, b: GLenum, c: GLenum, d: GLenum);
    GenTextures(n: GLsizei, t: *mut GLuint);
    DeleteTextures(n: GLsizei, t: *const GLuint);
    BindTexture(target: GLenum, t: GLuint);
    ActiveTexture(t: GLenum);
    TexImage2D(target: GLenum, level: GLint, internal: GLint, w: GLsizei, h: GLsizei, border: GLint, format: GLenum, ty: GLenum, data: *const c_void);
    TexSubImage2D(target: GLenum, level: GLint, x: GLint, y: GLint, w: GLsizei, h: GLsizei, format: GLenum, ty: GLenum, data: *const c_void);
    TexParameteri(target: GLenum, pname: GLenum, v: GLint);
    GenerateMipmap(target: GLenum);
    PixelStorei(pname: GLenum, v: GLint);
    GenFramebuffers(n: GLsizei, f: *mut GLuint);
    DeleteFramebuffers(n: GLsizei, f: *const GLuint);
    BindFramebuffer(target: GLenum, f: GLuint);
    FramebufferTexture2D(target: GLenum, att: GLenum, textarget: GLenum, tex: GLuint, level: GLint);
    FramebufferRenderbuffer(target: GLenum, att: GLenum, rbtarget: GLenum, rb: GLuint);
    CheckFramebufferStatus(target: GLenum) -> GLenum;
    GenRenderbuffers(n: GLsizei, r: *mut GLuint);
    DeleteRenderbuffers(n: GLsizei, r: *const GLuint);
    BindRenderbuffer(target: GLenum, r: GLuint);
    RenderbufferStorage(target: GLenum, fmt: GLenum, w: GLsizei, h: GLsizei);
    CreateShader(ty: GLenum) -> GLuint;
    ShaderSource(s: GLuint, count: GLsizei, src: *const *const c_char, len: *const GLint);
    CompileShader(s: GLuint);
    GetShaderiv(s: GLuint, pname: GLenum, p: *mut GLint);
    GetShaderInfoLog(s: GLuint, max: GLsizei, len: *mut GLsizei, log: *mut c_char);
    DeleteShader(s: GLuint);
    CreateProgram() -> GLuint;
    AttachShader(p: GLuint, s: GLuint);
    BindAttribLocation(p: GLuint, idx: GLuint, name: *const c_char);
    LinkProgram(p: GLuint);
    GetProgramiv(p: GLuint, pname: GLenum, v: *mut GLint);
    GetProgramInfoLog(p: GLuint, max: GLsizei, len: *mut GLsizei, log: *mut c_char);
    UseProgram(p: GLuint);
    DeleteProgram(p: GLuint);
    GetUniformLocation(p: GLuint, name: *const c_char) -> GLint;
    Uniform1i(loc: GLint, v: GLint);
    Uniform4fv(loc: GLint, count: GLsizei, v: *const GLfloat);
    GenBuffers(n: GLsizei, b: *mut GLuint);
    BindBuffer(target: GLenum, b: GLuint);
    BufferData(target: GLenum, size: isize, data: *const c_void, usage: GLenum);
    EnableVertexAttribArray(i: GLuint);
    DisableVertexAttribArray(i: GLuint);
    VertexAttribPointer(i: GLuint, size: GLint, ty: GLenum, norm: GLboolean, stride: GLsizei, ptr: *const c_void);
    DrawArrays(mode: GLenum, first: GLint, count: GLsizei);
    ReadPixels(x: GLint, y: GLint, w: GLsizei, h: GLsizei, format: GLenum, ty: GLenum, data: *mut c_void);
    Finish();
}

impl Gl {
    pub fn string(&self, name: GLenum) -> String {
        // SAFETY: glGetString returns a static NUL-terminated string (or null).
        unsafe {
            let p = (self.GetString)(name);
            if p.is_null() { String::new() } else { std::ffi::CStr::from_ptr(p as *const c_char).to_string_lossy().into_owned() }
        }
    }
    pub fn int(&self, name: GLenum) -> i32 {
        let mut v = 0;
        // SAFETY: valid pointer.
        unsafe { (self.GetIntegerv)(name, &mut v) };
        v
    }
}
