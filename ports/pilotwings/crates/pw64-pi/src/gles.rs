//! OpenGL ES 2.0 back end for pw64-gfx's renderer-agnostic `Frame`.
//!
//! Mirrors the wgpu renderer's behaviour (renderer.rs / renderer/fb.rs) where GLES 2.0 allows:
//! - persistent colour targets per N64 framebuffer address (FBOs, RGBA8 textures, one shared depth renderbuffer),
//!   a task is drawn over the old contents, depth is cleared per task, `uvCopyFrameBuf` copies targets;
//! - one GLSL ES 1.00 program per (ShaderKey, texrect) from `shadergen`, cached;
//! - textures cached by content key, always power-of-two (NPOT clamp tiles are padded by edge replication, so
//!   hardware CLAMP_TO_EDGE / REPEAT / MIRRORED_REPEAT are exact and no wrap maths is needed in the shader),
//!   uploaded as LUMINANCE_ALPHA / RGBA5551 when that is lossless, else RGBA8888, LRU-evicted past a budget;
//! - no index buffers (the Frame is a flat triangle list drawn with glDrawArrays ranges), one VBO, no per-frame
//!   allocation in steady state.
//! Depth: Frame vertices carry reversed depth; the vertex shader maps it to window depth 1-d with LEQUAL.
//! Dropped: z-image draws (shadow volume trick), per-pixel LOD fraction, 3-point filter, MSAA, split screen,
//! movable/OLED HUD.

use crate::gl::{self, Gl};
use crate::shadergen::{self, UNIFORMS};
use pw64_formats::Image;
use pw64_gfx::frame::{
    DrawCall, Frame, N64_HEIGHT, N64_WIDTH, PipelineKey, ShaderKey, ShaderMode, Vertex, Wide,
};
use pw64_gfx::rdp::FinalBlend;
use pw64_gfx::texture::Wrap;
use std::collections::HashMap;
use std::ffi::CString;
use std::sync::Arc;

pub enum Op {
    Draw { fb: u32, frame: Box<Frame> },
    Copy { dst: u32, src: u32 },
    Pixels { fb: u32, frame: Box<Frame> },
}

#[derive(Clone, Debug)]
pub struct Options {
    /// None = 4:3. Some(a) = output aspect a (>= 4:3); Some(0.0) = the render target's own aspect.
    pub widescreen: Option<f32>,
    pub fill_view: bool,
    pub mips: bool,
    pub trilinear: bool,
    pub tex_budget_mb: usize,
    pub decal_units: f32,
}

#[derive(Default, Clone, Copy)]
pub struct Stats {
    pub draws: u32,
    pub verts: u32,
    pub tasks: u32,
    pub tex_uploads: u32,
    pub tex_upload_bytes: u64,
    pub programs: u32,
}

struct Program {
    id: gl::GLuint,
    loc: [gl::GLint; 11],
    cache: [[f32; 4]; 9],
    valid: [bool; 9],
    uses_tex: [bool; 2],
}

struct Tex {
    id: gl::GLuint,
    /// Power-of-two size actually allocated.
    pw: u32,
    ph: u32,
    bytes: usize,
    last_used: u64,
    wrap: [gl::GLint; 2],
    filter: gl::GLint,
    mips: bool,
}

struct Target {
    tex: gl::GLuint,
    fbo: gl::GLuint,
}

pub struct Renderer {
    gl: Gl,
    pub opts: Options,
    size: (u32, u32),
    fbs: HashMap<u32, Target>,
    depth_rb: gl::GLuint,
    programs: HashMap<(ShaderKey, bool), Option<Program>>,
    textures: HashMap<u64, Tex>,
    tex_bytes: usize,
    frame_no: u64,
    vbo: gl::GLuint,
    quad_vbo: gl::GLuint,
    blit: Program,
    blit_loc_rect: gl::GLint,
    white: gl::GLuint,
    scratch: Vec<u8>,
    scratch2: Vec<u8>,
    pub stats: Stats,
    // state cache
    cur_prog: gl::GLuint,
    bound: [gl::GLuint; 2],
    max_tex: i32,
    depth16: bool,
    cur_fbo: gl::GLuint,
    st: State,
    dump_at: Option<u64>,
    stats_tasks_total: u64,
}

fn pot(v: u32) -> u32 {
    v.max(1).next_power_of_two()
}

fn compile(gl: &Gl, ty: gl::GLenum, src: &str) -> Result<gl::GLuint, String> {
    // SAFETY: valid GL calls on the current context; pointers outlive the calls.
    unsafe {
        let s = (gl.CreateShader)(ty);
        let c = CString::new(src).unwrap();
        let p = c.as_ptr();
        (gl.ShaderSource)(s, 1, &p, std::ptr::null());
        (gl.CompileShader)(s);
        let mut ok = 0;
        (gl.GetShaderiv)(s, gl::COMPILE_STATUS, &mut ok);
        if ok == 0 {
            let mut buf = vec![0u8; 2048];
            let mut n = 0;
            (gl.GetShaderInfoLog)(s, 2048, &mut n, buf.as_mut_ptr() as *mut _);
            buf.truncate(n.max(0) as usize);
            (gl.DeleteShader)(s);
            return Err(format!("{}\n--- source ---\n{src}", String::from_utf8_lossy(&buf)));
        }
        Ok(s)
    }
}

fn link(gl: &Gl, vs: &str, fs: &str) -> Result<Program, String> {
    let v = compile(gl, gl::VERTEX_SHADER, vs)?;
    let f = compile(gl, gl::FRAGMENT_SHADER, fs)?;
    // SAFETY: valid GL calls on the current context.
    unsafe {
        let p = (gl.CreateProgram)();
        (gl.AttachShader)(p, v);
        (gl.AttachShader)(p, f);
        for (i, n) in shadergen::VS_ATTRS.iter().enumerate() {
            let c = CString::new(*n).unwrap();
            (gl.BindAttribLocation)(p, i as u32, c.as_ptr());
        }
        (gl.LinkProgram)(p);
        (gl.DeleteShader)(v);
        (gl.DeleteShader)(f);
        let mut ok = 0;
        (gl.GetProgramiv)(p, gl::LINK_STATUS, &mut ok);
        if ok == 0 {
            let mut buf = vec![0u8; 2048];
            let mut n = 0;
            (gl.GetProgramInfoLog)(p, 2048, &mut n, buf.as_mut_ptr() as *mut _);
            buf.truncate(n.max(0) as usize);
            (gl.DeleteProgram)(p);
            return Err(String::from_utf8_lossy(&buf).into_owned());
        }
        let mut loc = [-1; 11];
        for (i, n) in UNIFORMS.iter().enumerate() {
            let c = CString::new(*n).unwrap();
            loc[i] = (gl.GetUniformLocation)(p, c.as_ptr());
        }
        (gl.UseProgram)(p);
        if loc[9] >= 0 {
            (gl.Uniform1i)(loc[9], 0);
        }
        if loc[10] >= 0 {
            (gl.Uniform1i)(loc[10], 1);
        }
        Ok(Program { id: p, loc, cache: [[f32::NAN; 4]; 9], valid: [false; 9], uses_tex: [false; 2] })
    }
}

const BLIT_VS: &str = "attribute vec2 a_pos;\nuniform vec4 u_rect;\nvarying vec2 v_uv;\nvoid main() {\n    v_uv = a_pos;\n    vec2 p = u_rect.xy + a_pos * u_rect.zw;\n    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);\n}\n";
const BLIT_FS: &str = "precision mediump float;\nuniform sampler2D u_tex0;\nvarying vec2 v_uv;\nvoid main() {\n    gl_FragColor = vec4(texture2D(u_tex0, v_uv).rgb, 1.0);\n}\n";

/// Gives fully transparent texels the colour of their opaque neighbours (bilinear/mip bleed), as upstream.
fn dilated(img: &Image, out: &mut Vec<u8>) {
    out.clear();
    out.extend_from_slice(&img.rgba);
    let px = img.rgba.as_chunks::<4>().0;
    let intensity = px.iter().all(|p| p[0] == p[1] && p[1] == p[2] && p[2] == p[3]);
    if intensity || !px.iter().any(|p| p[3] == 0) || !px.iter().any(|p| p[3] != 0) {
        return;
    }
    let (w, h) = (img.width as i64, img.height as i64);
    let src = &img.rgba;
    for y in 0..h {
        for x in 0..w {
            let i = ((y * w + x) * 4) as usize;
            if src[i + 3] != 0 {
                continue;
            }
            let (mut sum, mut n) = ([0u32; 3], 0);
            for (dx, dy) in [(-1, 0), (1, 0), (0, -1), (0, 1)] {
                let (nx, ny) = ((x + dx).rem_euclid(w), (y + dy).rem_euclid(h));
                let j = ((ny * w + nx) * 4) as usize;
                if src[j + 3] != 0 {
                    (0..3).for_each(|c| sum[c] += src[j + c] as u32);
                    n += 1;
                }
            }
            if n > 0 {
                (0..3).for_each(|c| out[i + c] = (sum[c] / n) as u8);
            }
        }
    }
}

impl Renderer {
    /// # Safety
    /// A GL ES 2.0 context must be current.
    pub unsafe fn new(gl: Gl, opts: Options, size: (u32, u32)) -> Result<Self, String> {
        let exts = gl.string(gl::EXTENSIONS);
        let depth16 = !exts.split_whitespace().any(|e| e == "GL_OES_depth24");
        let max_tex = gl.int(gl::MAX_TEXTURE_SIZE);
        let mut blit = link(&gl, BLIT_VS, BLIT_FS)?;
        blit.uses_tex = [true, false];
        let blit_loc_rect = {
            let c = CString::new("u_rect").unwrap();
            // SAFETY: valid program.
            unsafe { (gl.GetUniformLocation)(blit.id, c.as_ptr()) }
        };
        let (mut vbo, mut quad_vbo, mut white) = (0, 0, 0);
        // SAFETY: valid GL calls on the current context.
        unsafe {
            (gl.GenBuffers)(1, &mut vbo);
            (gl.GenBuffers)(1, &mut quad_vbo);
            let quad: [f32; 12] = [0., 0., 1., 0., 0., 1., 1., 0., 1., 1., 0., 1.];
            (gl.BindBuffer)(gl::ARRAY_BUFFER, quad_vbo);
            (gl.BufferData)(gl::ARRAY_BUFFER, 48, quad.as_ptr() as *const _, gl::STREAM_DRAW);
            (gl.GenTextures)(1, &mut white);
            (gl.BindTexture)(gl::TEXTURE_2D, white);
            let px = [255u8; 4];
            (gl.PixelStorei)(gl::UNPACK_ALIGNMENT, 1);
            (gl.TexImage2D)(gl::TEXTURE_2D, 0, gl::RGBA as i32, 1, 1, 0, gl::RGBA, gl::UNSIGNED_BYTE, px.as_ptr() as *const _);
            (gl.TexParameteri)(gl::TEXTURE_2D, gl::TEXTURE_MIN_FILTER, gl::NEAREST);
            (gl.TexParameteri)(gl::TEXTURE_2D, gl::TEXTURE_MAG_FILTER, gl::NEAREST);
            (gl.TexParameteri)(gl::TEXTURE_2D, gl::TEXTURE_WRAP_S, gl::CLAMP_TO_EDGE);
            (gl.TexParameteri)(gl::TEXTURE_2D, gl::TEXTURE_WRAP_T, gl::CLAMP_TO_EDGE);
            (gl.ClearDepthf)(1.0);
            (gl.FrontFace)(gl::CCW);
        }
        let mut r = Renderer {
            gl,
            opts,
            size: (0, 0),
            fbs: HashMap::new(),
            depth_rb: 0,
            programs: HashMap::new(),
            textures: HashMap::new(),
            tex_bytes: 0,
            frame_no: 0,
            vbo,
            quad_vbo,
            blit,
            blit_loc_rect,
            white,
            scratch: Vec::new(),
            scratch2: Vec::new(),
            stats: Stats::default(),
            cur_prog: 0,
            bound: [0; 2],
            max_tex,
            depth16,
            cur_fbo: u32::MAX,
            st: State::default(),
            dump_at: std::env::var("PW64_DUMP_DRAWS").ok().and_then(|v| v.parse().ok()),
            stats_tasks_total: 0,
        };
        r.set_size(size);
        Ok(r)
    }

    pub fn depth_bits(&self) -> u32 {
        if self.depth16 { 16 } else { 24 }
    }

    pub fn texture_bytes(&self) -> usize {
        self.tex_bytes
    }

    pub fn texture_count(&self) -> usize {
        self.textures.len()
    }

    fn set_size(&mut self, size: (u32, u32)) {
        let size = (size.0.max(1), size.1.max(1));
        if self.size == size {
            return;
        }
        let g = &self.gl;
        // SAFETY: valid GL calls on the current context.
        unsafe {
            for (_, t) in self.fbs.drain() {
                (g.DeleteFramebuffers)(1, &t.fbo);
                (g.DeleteTextures)(1, &t.tex);
            }
            if self.depth_rb != 0 {
                (g.DeleteRenderbuffers)(1, &self.depth_rb);
            }
            (g.GenRenderbuffers)(1, &mut self.depth_rb);
            (g.BindRenderbuffer)(gl::RENDERBUFFER, self.depth_rb);
            let fmt = if self.depth16 { gl::DEPTH_COMPONENT16 } else { gl::DEPTH_COMPONENT24_OES };
            (g.RenderbufferStorage)(gl::RENDERBUFFER, fmt, size.0 as i32, size.1 as i32);
        }
        self.cur_fbo = u32::MAX;
        self.size = size;
    }

    fn bind_fbo(&mut self, fbo: gl::GLuint) {
        if self.cur_fbo != fbo {
            // SAFETY: valid GL call.
            unsafe { (self.gl.BindFramebuffer)(gl::FRAMEBUFFER, fbo) };
            self.cur_fbo = fbo;
        }
    }

    fn target(&mut self, fb: u32) -> gl::GLuint {
        if let Some(t) = self.fbs.get(&fb) {
            return t.fbo;
        }
        let g = &self.gl;
        let (w, h) = self.size;
        let (mut tex, mut fbo) = (0, 0);
        // SAFETY: valid GL calls on the current context.
        unsafe {
            (g.GenTextures)(1, &mut tex);
            (g.BindTexture)(gl::TEXTURE_2D, tex);
            (g.TexImage2D)(gl::TEXTURE_2D, 0, gl::RGBA as i32, w as i32, h as i32, 0, gl::RGBA, gl::UNSIGNED_BYTE, std::ptr::null());
            (g.TexParameteri)(gl::TEXTURE_2D, gl::TEXTURE_MIN_FILTER, gl::NEAREST);
            (g.TexParameteri)(gl::TEXTURE_2D, gl::TEXTURE_MAG_FILTER, gl::NEAREST);
            (g.TexParameteri)(gl::TEXTURE_2D, gl::TEXTURE_WRAP_S, gl::CLAMP_TO_EDGE);
            (g.TexParameteri)(gl::TEXTURE_2D, gl::TEXTURE_WRAP_T, gl::CLAMP_TO_EDGE);
            (g.GenFramebuffers)(1, &mut fbo);
            (g.BindFramebuffer)(gl::FRAMEBUFFER, fbo);
            (g.FramebufferTexture2D)(gl::FRAMEBUFFER, gl::COLOR_ATTACHMENT0, gl::TEXTURE_2D, tex, 0);
            (g.FramebufferRenderbuffer)(gl::FRAMEBUFFER, gl::DEPTH_ATTACHMENT, gl::RENDERBUFFER, self.depth_rb);
            let st = (g.CheckFramebufferStatus)(gl::FRAMEBUFFER);
            if st != gl::FRAMEBUFFER_COMPLETE {
                eprintln!("[gles] framebuffer incomplete: {st:#x}");
            }
            (g.Disable)(gl::SCISSOR_TEST);
            (g.ColorMask)(1, 1, 1, 1);
            (g.ClearColor)(0.0, 0.0, 0.0, 1.0);
            (g.Clear)(gl::COLOR_BUFFER_BIT);
        }
        self.bound = [0; 2];
        self.cur_fbo = fbo;
        self.fbs.insert(fb, Target { tex, fbo });
        fbo
    }

    // ---------------------------------------------------------------------------------------- textures

    fn upload(&mut self, key: u64, img: &Image) {
        let (w, h) = (img.width, img.height);
        if w == 0 || h == 0 || w as i32 > self.max_tex || h as i32 > self.max_tex {
            return;
        }
        let (pw, ph) = (pot(w), pot(h));
        let mut base = std::mem::take(&mut self.scratch2);
        dilated(img, &mut base);
        let px = base.as_chunks::<4>().0;
        // Pick the cheapest lossless format.
        let gray = px.iter().all(|p| p[0] == p[1] && p[1] == p[2]);
        let rgb5 = |c: u8| {
            let c5 = c >> 3;
            c == (c5 << 3 | c5 >> 2)
        };
        let f5551 = !gray
            && px.iter().all(|p| rgb5(p[0]) && rgb5(p[1]) && rgb5(p[2]) && (p[3] == 0 || p[3] == 255));
        let (bpp, format, ty): (usize, gl::GLenum, gl::GLenum) = if gray {
            (2, gl::LUMINANCE_ALPHA, gl::UNSIGNED_BYTE)
        } else if f5551 {
            (2, gl::RGBA, gl::UNSIGNED_SHORT_5_5_5_1)
        } else {
            (4, gl::RGBA, gl::UNSIGNED_BYTE)
        };
        // Pack with edge replication into the power-of-two rectangle.
        let row = pw as usize * bpp;
        self.scratch.clear();
        self.scratch.resize(row * ph as usize, 0);
        let out = &mut self.scratch;
        for y in 0..ph as usize {
            let sy = y.min(h as usize - 1);
            for x in 0..pw as usize {
                let sx = x.min(w as usize - 1);
                let p = px[sy * w as usize + sx];
                let o = y * row + x * bpp;
                match (gray, f5551) {
                    (true, _) => {
                        out[o] = p[0];
                        out[o + 1] = p[3];
                    }
                    (_, true) => {
                        let v: u16 = ((p[0] >> 3) as u16) << 11
                            | ((p[1] >> 3) as u16) << 6
                            | ((p[2] >> 3) as u16) << 1
                            | (p[3] != 0) as u16;
                        out[o..o + 2].copy_from_slice(&v.to_ne_bytes());
                    }
                    _ => out[o..o + 4].copy_from_slice(&p),
                }
            }
        }
        let g = &self.gl;
        let mut id = 0;
        let mips = self.opts.mips && pw > 1 && ph > 1;
        // SAFETY: valid GL calls; `out` holds pw*ph texels of the chosen format.
        unsafe {
            (g.GenTextures)(1, &mut id);
            (g.BindTexture)(gl::TEXTURE_2D, id);
            (g.PixelStorei)(gl::UNPACK_ALIGNMENT, 1);
            (g.TexImage2D)(gl::TEXTURE_2D, 0, format as i32, pw as i32, ph as i32, 0, format, ty, out.as_ptr() as *const _);
            (g.TexParameteri)(gl::TEXTURE_2D, gl::TEXTURE_WRAP_S, gl::CLAMP_TO_EDGE);
            (g.TexParameteri)(gl::TEXTURE_2D, gl::TEXTURE_WRAP_T, gl::CLAMP_TO_EDGE);
            (g.TexParameteri)(gl::TEXTURE_2D, gl::TEXTURE_MIN_FILTER, gl::NEAREST);
            (g.TexParameteri)(gl::TEXTURE_2D, gl::TEXTURE_MAG_FILTER, gl::NEAREST);
            if mips {
                (g.GenerateMipmap)(gl::TEXTURE_2D);
            }
        }
        let bytes = pw as usize * ph as usize * bpp * if mips { 4 } else { 3 } / 3;
        self.tex_bytes += bytes;
        self.stats.tex_uploads += 1;
        self.stats.tex_upload_bytes += bytes as u64;
        self.bound = [0; 2];
        self.scratch2 = base;
        self.textures.insert(
            key,
            Tex { id, pw, ph, bytes, last_used: self.frame_no, wrap: [gl::CLAMP_TO_EDGE; 2], filter: gl::NEAREST, mips },
        );
    }

    fn evict(&mut self) {
        let budget = self.opts.tex_budget_mb << 20;
        if self.tex_bytes <= budget {
            return;
        }
        let mut old: Vec<(u64, u64)> = self
            .textures
            .iter()
            .filter(|(_, t)| t.last_used != self.frame_no)
            .map(|(k, t)| (t.last_used, *k))
            .collect();
        old.sort_unstable();
        for (_, k) in old {
            if self.tex_bytes <= budget * 3 / 4 {
                break;
            }
            if let Some(t) = self.textures.remove(&k) {
                self.tex_bytes -= t.bytes;
                // SAFETY: valid texture name.
                unsafe { (self.gl.DeleteTextures)(1, &t.id) };
            }
        }
        self.bound = [0; 2];
    }

    // ---------------------------------------------------------------------------------------- placement

    fn aspect(&self) -> f32 {
        let a = match self.opts.widescreen {
            None => 0.0,
            Some(a) if a <= 0.0 => self.size.0 as f32 / self.size.1.max(1) as f32,
            Some(a) => a,
        };
        a.max(4.0 / 3.0)
    }

    /// (outer output area, inner 4:3 area), each (x0, y0, w, h) in target px.
    fn region(size: (u32, u32), aspect: f32) -> ([f32; 4], [f32; 4]) {
        let (w, h) = (size.0 as f32, size.1 as f32);
        let outer = if w / h > aspect {
            let ow = h * aspect;
            [(w - ow) / 2.0, 0.0, ow, h]
        } else {
            let oh = w / aspect;
            [0.0, (h - oh) / 2.0, w, oh]
        };
        let rw = outer[3] * 4.0 / 3.0;
        let inner = [outer[0] + (outer[2] - rw) / 2.0, outer[1], rw.min(outer[2]), outer[3]];
        (outer, inner)
    }

    fn main_view(fill: bool, aspect: f32, d: &DrawCall) -> bool {
        (aspect > 4.0 / 3.0 + 1e-4 || fill) && d.scissor[0] <= Wide::MAIN_VIEW[0] && d.scissor[2] >= Wide::MAIN_VIEW[1]
    }

    fn spans_y(fill: bool, rows: [f32; 2]) -> bool {
        fill && rows[0] <= Wide::MAIN_VIEW_Y[0] && rows[1] >= Wide::MAIN_VIEW_Y[1]
    }

    /// Screen transform + target scissor (x, y, w, h; y down) of one draw (port of the wgpu `placement`,
    /// without split screen / HUD offsets).
    fn placement(&self, d: &DrawCall) -> ([f32; 4], [u32; 4]) {
        let size = self.size;
        let fill = self.opts.fill_view;
        let (tw, th) = (size.0 as f32, size.1 as f32);
        let aspect = self.aspect();
        let ([ox, _, ow, _], [x0, y0, rw, rh]) = Self::region(size, aspect);
        let main_view = Self::main_view(fill, aspect, d);
        let (extend, stretch) = match d.wide {
            Wide::Extend if main_view => (true, None),
            Wide::Stretch([a, b]) if main_view && b > a => (true, Some((a, b))),
            _ => (false, None),
        };
        let extend_y = d.wide == Wide::Extend && extend && Self::spans_y(fill, [d.scissor[1], d.scissor[3]]);
        let stretch_y = match d.wide {
            Wide::Stretch(_) if stretch.is_some() && Self::spans_y(fill, d.stretch_y) => Some(d.stretch_y),
            _ => None,
        };
        let x0 = match d.wide {
            Wide::Fixed => x0 + d.anchor.sign() * (ow - rw) / 2.0,
            _ => x0,
        };
        let y0 = match d.wide {
            Wide::Fixed if fill => y0 + d.vanchor.rows() * rh / N64_HEIGHT,
            _ => y0,
        };
        let (kx, bx) = match stretch {
            Some((a, b)) => {
                let k = ow / (b - a);
                (2.0 * k / tw, 2.0 * (ox - a * k) / tw - 1.0)
            }
            None => (2.0 * rw / (N64_WIDTH * tw), 2.0 * x0 / tw - 1.0),
        };
        let (ky, by) = match stretch_y {
            Some([a, b]) => {
                let k = rh / (b - a);
                (-2.0 * k / th, 1.0 - 2.0 * (y0 - a * k) / th)
            }
            None => (-2.0 * rh / (N64_HEIGHT * th), 1.0 - 2.0 * y0 / th),
        };
        let screen = [kx, bx, ky, by];
        let sx = |x: f32| x0 + x * rw / N64_WIDTH;
        let sy = |y: f32| y0 + y * rh / N64_HEIGHT;
        let (mut l, mut r) = (sx(d.scissor[0]), sx(d.scissor[2]));
        if extend {
            (l, r) = (ox, ox + ow);
        }
        let (t, b) = if extend_y || stretch_y.is_some() { (y0, y0 + rh) } else { (sy(d.scissor[1]), sy(d.scissor[3])) };
        let c = |v: f32, max: f32| v.round().clamp(0.0, max) as u32;
        let (l, r, t, b) = (c(l, tw), c(r, tw), c(t, th), c(b, th));
        (screen, [l, t, r.saturating_sub(l), b.saturating_sub(t)])
    }

    // ---------------------------------------------------------------------------------------- programs

    fn program(&mut self, key: &PipelineKey, rect: bool) -> Option<usize> {
        let k = (key.shader, rect);
        if !self.programs.contains_key(&k) {
            let p = match shadergen::generate(&key.shader, rect) {
                None => None,
                Some(gen_) => match link(&self.gl, &gen_.vs, &gen_.fs) {
                    Ok(mut p) => {
                        p.uses_tex = gen_.uses_tex;
                        self.stats.programs += 1;
                        self.cur_prog = p.id;
                        Some(p)
                    }
                    Err(e) => {
                        eprintln!("[gles] shader failed ({:?}): {e}", key.shader.mode);
                        None
                    }
                },
            };
            self.programs.insert(k, p);
        }
        self.programs.get(&k).and_then(|p| p.as_ref()).map(|_| 0)
    }

    // ---------------------------------------------------------------------------------------- drawing

    pub fn apply(&mut self, op: &Op) {
        match op {
            Op::Draw { fb, frame } | Op::Pixels { fb, frame } => self.draw_frame(*fb, frame),
            Op::Copy { dst, src } => self.copy(*dst, *src),
        }
    }

    fn quad(&mut self, rect: [f32; 4]) {
        let g = &self.gl;
        // SAFETY: valid GL calls; the quad VBO holds 6 vec2.
        unsafe {
            if self.cur_prog != self.blit.id {
                (g.UseProgram)(self.blit.id);
                self.cur_prog = self.blit.id;
            }
            (g.Uniform4fv)(self.blit_loc_rect, 1, rect.as_ptr());
            (g.BindBuffer)(gl::ARRAY_BUFFER, self.quad_vbo);
            (g.VertexAttribPointer)(0, 2, gl::FLOAT, gl::FALSE, 8, std::ptr::null());
            (g.EnableVertexAttribArray)(0);
            for i in 1..4 {
                (g.DisableVertexAttribArray)(i);
            }
            (g.DrawArrays)(gl::TRIANGLES, 0, 6);
        }
    }

    fn copy(&mut self, dst: u32, src: u32) {
        if dst == src {
            return;
        }
        let dfbo = self.target(dst);
        let stex = self.fbs.get(&src).map(|t| t.tex);
        let (w, h) = self.size;
        self.bind_fbo(dfbo);
        let g = &self.gl;
        // SAFETY: valid GL calls on the current context.
        unsafe {
            (g.Disable)(gl::SCISSOR_TEST);
            (g.Disable)(gl::BLEND);
            (g.Disable)(gl::DEPTH_TEST);
            (g.Disable)(gl::CULL_FACE);
            (g.Disable)(gl::POLYGON_OFFSET_FILL);
            (g.ColorMask)(1, 1, 1, 1);
            (g.Viewport)(0, 0, w as i32, h as i32);
            match stex {
                Some(t) => {
                    (g.ActiveTexture)(gl::TEXTURE0);
                    (g.BindTexture)(gl::TEXTURE_2D, t);
                }
                None => {
                    (g.ClearColor)(0.0, 0.0, 0.0, 1.0);
                    (g.Clear)(gl::COLOR_BUFFER_BIT);
                }
            }
        }
        if stex.is_some() {
            self.quad([0.0, 0.0, 1.0, 1.0]);
        }
        self.bound = [0; 2];
        self.state_dirty();
    }

    /// Forget cached fixed-function state after helper passes.
    fn state_dirty(&mut self) {
        self.st = State::default();
    }

    fn draw_frame(&mut self, fb: u32, frame: &Frame) {
        self.stats.tasks += 1;
        if frame.draws.is_empty() {
            self.target(fb);
            return;
        }
        self.frame_no += 1;
        // Textures: mark resident, upload the missing.
        for (key, img) in &frame.textures {
            match self.textures.get_mut(key) {
                Some(t) => t.last_used = self.frame_no,
                None => self.upload(*key, img),
            }
        }
        for (key, levels) in &frame.chains {
            if self.textures.contains_key(key) {
                self.textures.get_mut(key).unwrap().last_used = self.frame_no;
            } else if let Some(img) = levels.first().and_then(|k| frame.textures.get(k)) {
                let img: Arc<Image> = img.clone();
                self.upload(*key, &img);
            }
        }
        self.evict();
        let fbo = self.target(fb);
        self.bind_fbo(fbo);
        let (w, h) = self.size;
        let g = &self.gl;
        // Vertices.
        let bytes = std::mem::size_of_val(frame.vertices.as_slice());
        debug_assert_eq!(std::mem::size_of::<Vertex>(), 56);
        // SAFETY: valid GL calls; Vertex is repr(C) plain f32 data.
        unsafe {
            (g.BindBuffer)(gl::ARRAY_BUFFER, self.vbo);
            if bytes > 0 {
                (g.BufferData)(gl::ARRAY_BUFFER, bytes as isize, frame.vertices.as_ptr() as *const _, gl::STREAM_DRAW);
            }
            let stride = 56;
            (g.VertexAttribPointer)(0, 4, gl::FLOAT, gl::FALSE, stride, std::ptr::null());
            (g.VertexAttribPointer)(1, 4, gl::FLOAT, gl::FALSE, stride, 16 as *const _);
            (g.VertexAttribPointer)(2, 2, gl::FLOAT, gl::FALSE, stride, 32 as *const _);
            (g.VertexAttribPointer)(3, 4, gl::FLOAT, gl::FALSE, stride, 40 as *const _);
            for i in 0..4 {
                (g.EnableVertexAttribArray)(i);
            }
            (g.Viewport)(0, 0, w as i32, h as i32);
            (g.Disable)(gl::SCISSOR_TEST);
            (g.DepthMask)(1);
            (g.Clear)(gl::DEPTH_BUFFER_BIT);
            (g.Enable)(gl::SCISSOR_TEST);
        }
        self.st = State::default();
        if let Some(n) = self.dump_at {
            if self.stats_tasks_total == n {
                for (i, d) in frame.draws.iter().enumerate() {
                    eprintln!(
                        "[dump] draw {i}: n={} mode={:?} blend={:?}/{:?} depth(t={},w={},decal={}) cull={} 3d={} tex={} scissor={:?} wide={:?}",
                        d.vertex_count,
                        d.pipeline.shader.mode,
                        d.pipeline.shader.blend.kind,
                        d.pipeline.shader.blend.alpha_test,
                        d.pipeline.depth.test,
                        d.pipeline.depth.write,
                        d.pipeline.depth.decal,
                        d.pipeline.cull,
                        d.is_3d,
                        d.textures.iter().filter(|t| t.is_some()).count(),
                        d.scissor,
                        d.wide
                    );
                }
            }
            self.stats_tasks_total += 1;
        }
        // Shadow volumes: the game writes a depth-image pass (needs gl_FragDepth / stencil tricks) and then draws the same
        // triangles as a translucent dark layer that only shows where the depth pass left its marks. Without the depth pass
        // that layer would darken a whole trapezoid, so both are dropped (no glider shadow on the ground).
        let mut shadow: Option<(usize, u32)> = None;
        for d in &frame.draws {
            if d.vertex_count == 0 {
                continue;
            }
            if d.pipeline.shader.mode == ShaderMode::DepthImage {
                shadow = Some((d.first_vertex as usize, d.vertex_count));
                continue;
            }
            if let Some((first, n)) = shadow.take() {
                let same = d.vertex_count == n
                    && d.pipeline.shader.blend.kind == FinalBlend::Alpha
                    && frame.vertices[first].pos == frame.vertices[d.first_vertex as usize].pos;
                if same {
                    continue;
                }
            }
            let (screen, sc) = self.placement(d);
            if sc[2] == 0 || sc[3] == 0 {
                continue;
            }
            let rect = d.uniforms.lod[1] != 0.0 || d.vertex_count == 0 || !d.is_3d;
            let _ = rect;
            let rect = !d.is_3d;
            let Some(_) = self.program(&d.pipeline, rect) else { continue };
            self.draw_one(d, rect, screen, sc, frame);
        }
    }

    fn draw_one(&mut self, d: &DrawCall, rect: bool, screen: [f32; 4], sc: [u32; 4], _frame: &Frame) {
        let key = &d.pipeline;
        let g = &self.gl;
        let mode = key.shader.mode;
        let no_color = mode == ShaderMode::DepthClear || key.shader.blend.kind == FinalBlend::KeepDst;
        let blend = mode == ShaderMode::Normal && key.shader.blend.kind == FinalBlend::Alpha;
        let dep = key.depth;
        // Fixed-function state (cached).
        let st = &mut self.st;
        let force = !st.valid;
        st.valid = true;
        // SAFETY: valid GL calls on the current context.
        unsafe {
            let th = self.size.1;
            let scv = [sc[0] as i32, (th - (sc[1] + sc[3]).min(th)) as i32, sc[2] as i32, sc[3] as i32];
            if force || st.scissor != scv {
                (g.Scissor)(scv[0], scv[1], scv[2], scv[3]);
                st.scissor = scv;
            }
            if force || st.color_mask != !no_color {
                let m = (!no_color) as u8;
                (g.ColorMask)(m, m, m, m);
                st.color_mask = !no_color;
            }
            if force || st.blend != blend {
                if blend {
                    (g.Enable)(gl::BLEND);
                    (g.BlendFuncSeparate)(gl::SRC_ALPHA, gl::ONE_MINUS_SRC_ALPHA, gl::ONE, gl::ONE_MINUS_SRC_ALPHA);
                } else {
                    (g.Disable)(gl::BLEND);
                }
                st.blend = blend;
            }
            let depth_on = dep.test || dep.write;
            if force || st.depth_on != depth_on {
                if depth_on { (g.Enable)(gl::DEPTH_TEST) } else { (g.Disable)(gl::DEPTH_TEST) }
                st.depth_on = depth_on;
            }
            if force || st.depth_test != dep.test {
                (g.DepthFunc)(if dep.test { gl::LEQUAL } else { gl::ALWAYS });
                st.depth_test = dep.test;
            }
            if force || st.depth_mask != dep.write {
                (g.DepthMask)(dep.write as u8);
                st.depth_mask = dep.write;
            }
            if force || st.decal != dep.decal {
                if dep.decal {
                    (g.Enable)(gl::POLYGON_OFFSET_FILL);
                    (g.PolygonOffset)(-1.0, self.opts.decal_units);
                } else {
                    (g.Disable)(gl::POLYGON_OFFSET_FILL);
                }
                st.decal = dep.decal;
            }
            let cull = match key.cull {
                1 => 1u8,
                2 => 2,
                _ => 0,
            };
            if force || st.cull != cull {
                if cull == 0 {
                    (g.Disable)(gl::CULL_FACE);
                } else {
                    (g.Enable)(gl::CULL_FACE);
                    (g.CullFace)(if cull == 1 { gl::FRONT } else { gl::BACK });
                }
                st.cull = cull;
            }
        }
        // Program + uniforms.
        let prog = self.programs.get_mut(&(key.shader, rect)).and_then(|p| p.as_mut()).unwrap();
        // SAFETY: valid GL calls on the current context.
        unsafe {
            if self.cur_prog != prog.id {
                (g.UseProgram)(prog.id);
                self.cur_prog = prog.id;
            }
            let mut set = |slot: usize, loc_i: usize, v: [f32; 4]| {
                let loc = prog.loc[loc_i];
                if loc < 0 || (prog.valid[slot] && prog.cache[slot] == v) {
                    return;
                }
                (g.Uniform4fv)(loc, 1, v.as_ptr());
                prog.cache[slot] = v;
                prog.valid[slot] = true;
            };
            let u = &d.uniforms;
            set(0, 0, screen);
            set(1, 1, u.prim);
            set(2, 2, u.env);
            set(3, 3, u.fog);
            set(4, 4, u.blend);
            set(5, 5, u.fill);
            set(6, 6, [u.lod[0], 0.0, u.lod[2], u.lod[3]]);
            for i in 0..2 {
                if !prog.uses_tex[i] {
                    continue;
                }
                let (tile, tex) = (if i == 0 { u.tile0 } else { u.tile1 }, d.textures[i]);
                let (iw, ih, tid) = match tex.as_ref().and_then(|b| self.textures.get_mut(&b.key).map(|t| (b, t))) {
                    Some((b, t)) => {
                        t.last_used = self.frame_no;
                        let linear = b.sampler.linear;
                        let wrap = |w: Wrap| match w {
                            Wrap::Clamp => gl::CLAMP_TO_EDGE,
                            Wrap::Repeat => gl::REPEAT,
                            Wrap::Mirror => gl::MIRRORED_REPEAT,
                        };
                        let wr = [wrap(b.sampler.wrap[0]), wrap(b.sampler.wrap[1])];
                        if self.bound[i] != t.id {
                            (g.ActiveTexture)(gl::TEXTURE0 + i as u32);
                            (g.BindTexture)(gl::TEXTURE_2D, t.id);
                            self.bound[i] = t.id;
                        }
                        (g.ActiveTexture)(gl::TEXTURE0 + i as u32);
                        if t.wrap != wr {
                            (g.TexParameteri)(gl::TEXTURE_2D, gl::TEXTURE_WRAP_S, wr[0]);
                            (g.TexParameteri)(gl::TEXTURE_2D, gl::TEXTURE_WRAP_T, wr[1]);
                            t.wrap = wr;
                        }
                        let want = if !linear {
                            gl::NEAREST
                        } else if t.mips {
                            if self.opts.trilinear { gl::LINEAR_MIPMAP_LINEAR } else { gl::LINEAR_MIPMAP_NEAREST }
                        } else {
                            gl::LINEAR
                        };
                        if t.filter != want {
                            (g.TexParameteri)(gl::TEXTURE_2D, gl::TEXTURE_MIN_FILTER, want);
                            (g.TexParameteri)(gl::TEXTURE_2D, gl::TEXTURE_MAG_FILTER, if linear { gl::LINEAR } else { gl::NEAREST });
                            t.filter = want;
                        }
                        (t.pw, t.ph, t.id)
                    }
                    None => {
                        if self.bound[i] != self.white {
                            (g.ActiveTexture)(gl::TEXTURE0 + i as u32);
                            (g.BindTexture)(gl::TEXTURE_2D, self.white);
                            self.bound[i] = self.white;
                        }
                        (1, 1, self.white)
                    }
                };
                let _ = tid;
                let (sx, sy) = (1.0 / iw as f32, 1.0 / ih as f32);
                set(7 + i, 7 + i, [tile[0] * sx, tile[1] * sy, -tile[2] * sx, -tile[3] * sy]);
            }
            (g.DrawArrays)(gl::TRIANGLES, d.first_vertex as i32, d.vertex_count as i32);
        }
        self.stats.draws += 1;
        self.stats.verts += d.vertex_count;
    }

    // ---------------------------------------------------------------------------------------- present

    /// Shows framebuffer `fb` in the default framebuffer (screen_w x screen_h), fitted into `fit`
    /// (x, y, w, h; y down), black around. Does not swap.
    pub fn present(&mut self, fb: Option<u32>, screen: (u32, u32), fit: [i32; 4], nearest: bool) {
        self.bind_fbo(0);
        let g = &self.gl;
        let (sw, sh) = screen;
        let tex = fb.and_then(|f| self.fbs.get(&f)).map(|t| t.tex);
        // SAFETY: valid GL calls on the current context.
        unsafe {
            (g.Disable)(gl::SCISSOR_TEST);
            (g.Disable)(gl::BLEND);
            (g.Disable)(gl::DEPTH_TEST);
            (g.Disable)(gl::CULL_FACE);
            (g.Disable)(gl::POLYGON_OFFSET_FILL);
            (g.ColorMask)(1, 1, 1, 1);
            (g.Viewport)(0, 0, sw as i32, sh as i32);
            (g.ClearColor)(0.0, 0.0, 0.0, 1.0);
            (g.Clear)(gl::COLOR_BUFFER_BIT);
            if let Some(t) = tex {
                (g.ActiveTexture)(gl::TEXTURE0);
                (g.BindTexture)(gl::TEXTURE_2D, t);
                let f = if nearest || (fit[2] as u32, fit[3] as u32) == self.size { gl::NEAREST } else { gl::LINEAR };
                (g.TexParameteri)(gl::TEXTURE_2D, gl::TEXTURE_MIN_FILTER, f);
                (g.TexParameteri)(gl::TEXTURE_2D, gl::TEXTURE_MAG_FILTER, f);
            }
        }
        self.bound = [0; 2];
        if tex.is_some() {
            let r = [
                fit[0] as f32 / sw as f32,
                1.0 - (fit[1] + fit[3]) as f32 / sh as f32,
                fit[2] as f32 / sw as f32,
                fit[3] as f32 / sh as f32,
            ];
            // Viewport maps u_rect (0..1 of the screen); `quad` uses clip = rect*2-1.
            self.quad(r);
            if self.opts.widescreen.is_none() && !self.opts.fill_view {
                self.vi_border(fit, screen);
            }
        }
        self.state_dirty();
    }

    /// The N64's VI overscan: the outermost top row and right column of the 4:3 picture stay black.
    fn vi_border(&mut self, fit: [i32; 4], screen: (u32, u32)) {
        let (_, inner) = Self::region(self.size, self.aspect());
        let kx = fit[2] as f32 / self.size.0 as f32;
        let ky = fit[3] as f32 / self.size.1 as f32;
        let b = (inner[3] / 240.0).ceil().max(1.0);
        let (bx, by) = ((b * kx).ceil() as i32, (b * ky).ceil() as i32);
        let ix = fit[0] + (inner[0] * kx) as i32;
        let iy = fit[1] + (inner[1] * ky) as i32;
        let iw = (inner[2] * kx) as i32;
        let g = &self.gl;
        let sh = screen.1 as i32;
        // SAFETY: valid GL calls.
        unsafe {
            (g.Enable)(gl::SCISSOR_TEST);
            (g.ClearColor)(0.0, 0.0, 0.0, 1.0);
            (g.Scissor)(ix, sh - (iy + by), iw, by);
            (g.Clear)(gl::COLOR_BUFFER_BIT);
            (g.Scissor)(ix + iw - bx, sh - (iy + fit[3]), bx, fit[3]);
            (g.Clear)(gl::COLOR_BUFFER_BIT);
            (g.Disable)(gl::SCISSOR_TEST);
        }
    }

    /// RGBA readback of framebuffer `fb` (bottom row first, as glReadPixels gives it).
    pub fn read_fb(&mut self, fb: u32, out: &mut Vec<u8>) -> Option<(u32, u32)> {
        let fbo = self.fbs.get(&fb)?.fbo;
        self.bind_fbo(fbo);
        let (w, h) = self.size;
        out.resize(w as usize * h as usize * 4, 0);
        // SAFETY: `out` holds w*h RGBA pixels.
        unsafe {
            (self.gl.PixelStorei)(gl::PACK_ALIGNMENT, 1);
            (self.gl.ReadPixels)(0, 0, w as i32, h as i32, gl::RGBA, gl::UNSIGNED_BYTE, out.as_mut_ptr() as *mut _);
        }
        // The VI overscan the screen path blacks (see `vi_border`): top row and right column of the 4:3 picture.
        if self.opts.widescreen.is_none() && !self.opts.fill_view {
            let (_, inner) = Self::region(self.size, self.aspect());
            let b = (inner[3] / 240.0).ceil().max(1.0) as usize;
            let (w, h) = (w as usize, h as usize);
            let (x0, y0, iw, ih) = (inner[0] as usize, inner[1] as usize, inner[2] as usize, inner[3] as usize);
            for row in 0..b.min(ih) {
                // y is down in `inner`; the buffer is bottom-up.
                let y = h - 1 - (y0 + row);
                out[(y * w + x0) * 4..(y * w + (x0 + iw).min(w)) * 4].fill(0);
            }
            for yy in y0..(y0 + ih).min(h) {
                let y = h - 1 - yy;
                let xe = (x0 + iw).min(w);
                out[(y * w + xe.saturating_sub(b)) * 4..(y * w + xe) * 4].fill(0);
            }
        }
        Some((w, h))
    }

    pub fn reset_stats(&mut self) -> Stats {
        std::mem::take(&mut self.stats)
    }
}

#[derive(Default, Clone, PartialEq)]
struct State {
    valid: bool,
    scissor: [i32; 4],
    color_mask: bool,
    blend: bool,
    depth_on: bool,
    depth_test: bool,
    depth_mask: bool,
    decal: bool,
    cull: u8,
}
