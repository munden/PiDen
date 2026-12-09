//! GLSL ES 1.00 generator: RDP colour combiner + blender of a `pw64_gfx::frame::ShaderKey`.
//!
//! Port of pw64-gfx's WGSL generator (combiner.rs / rdp.rs / shader.rs) with the GLES 2.0 limits in mind:
//! no derivatives, no frag depth, no integer ops, no dynamic indexing, no texelFetch, no flat varyings.
//! Dropped / simplified (see README): per-pixel LOD fraction (LOD_FRACTION is 0; minification is left to the
//! hardware mipmaps of TEXEL0), 3-point filter, chroma key, z-image ("shadow volume") draws.

use pw64_gfx::combiner::CombinerKey;
use pw64_gfx::frame::{ShaderKey, ShaderMode};
use pw64_gfx::rdp::{AlphaTest, BlendCycle, BlendState, CLR_MEM, FinalBlend};

pub const VS_ATTRS: [&str; 4] = ["a_pos", "a_color", "a_st", "a_clamp"];

/// Uniform names, in the order of `Program::loc`.
pub const UNIFORMS: [&str; 11] = [
    "u_screen", "u_prim", "u_env", "u_fog", "u_blend", "u_fill", "u_lod", "u_uv0", "u_uv1", "u_tex0", "u_tex1",
];

pub struct Generated {
    pub vs: String,
    pub fs: String,
    /// TEXEL0 / TEXEL1 are sampled by this shader.
    pub uses_tex: [bool; 2],
}

pub fn vertex(rect: bool) -> String {
    let mut s = String::from(
        "attribute vec4 a_pos;\nattribute vec4 a_color;\nattribute vec2 a_st;\n",
    );
    if rect {
        s += "attribute vec4 a_clamp;\nvarying vec4 v_clamp;\n";
    }
    s += "uniform vec4 u_screen;\nvarying vec4 v_color;\nvarying vec2 v_st;\n";
    s += "void main() {\n";
    s += "    float x = a_pos.x * u_screen.x + a_pos.w * u_screen.y;\n";
    s += "    float y = a_pos.y * u_screen.z + a_pos.w * u_screen.w;\n";
    // Frame vertices carry reversed depth d = z/w (1 near, 0 far, wgpu NDC range 0..1). GL window depth = 1 - d
    // with LEQUAL: clip z = w - 2z.
    s += "    gl_Position = vec4(x, y, a_pos.w - 2.0 * a_pos.z, a_pos.w);\n";
    s += "    v_color = a_color;\n    v_st = a_st;\n";
    if rect {
        s += "    v_clamp = a_clamp;\n";
    }
    s += "}\n";
    s
}

fn texel(n: u8, second: bool) -> &'static str {
    match (n, second) {
        (0, false) | (1, true) => "t0",
        _ => "t1",
    }
}

fn color_input(slot: usize, sel: u8, second: bool) -> String {
    let common = match sel {
        0 => Some("comb.rgb".to_string()),
        1 => Some(format!("{}.rgb", texel(0, second))),
        2 => Some(format!("{}.rgb", texel(1, second))),
        3 => Some("u_prim.rgb".into()),
        4 => Some("shade.rgb".into()),
        5 => Some("u_env.rgb".into()),
        _ => None,
    };
    if let Some(e) = common {
        return e;
    }
    let v3 = |s: &str| format!("vec3({s})");
    match (slot, sel) {
        (0, 6) | (3, 6) => v3("1.0"),
        (0, 7) => v3("nz"),
        (1, 7) => v3("u_lod.z"),
        (2, 7) => v3("comb.a"),
        (2, 8) => v3(&format!("{}.a", texel(0, second))),
        (2, 9) => v3(&format!("{}.a", texel(1, second))),
        (2, 10) => v3("u_prim.a"),
        (2, 11) => v3("shade.a"),
        (2, 12) => v3("u_env.a"),
        // (2, 13) LOD_FRACTION: 0 here (no per-pixel LOD in GLES 2.0).
        (2, 14) => v3("u_lod.x"),
        (2, 15) => v3("u_lod.w"),
        _ => String::new(),
    }
}

fn alpha_input(slot: usize, sel: u8, second: bool) -> String {
    match (slot, sel) {
        (2, 0) => String::new(), // LOD_FRACTION
        (2, 6) => "u_lod.x".into(),
        (_, 0) => "comb.a".into(),
        (_, 1) => format!("{}.a", texel(0, second)),
        (_, 2) => format!("{}.a", texel(1, second)),
        (_, 3) => "u_prim.a".into(),
        (_, 4) => "shade.a".into(),
        (_, 5) => "u_env.a".into(),
        (_, 6) => "1.0".into(),
        _ => String::new(),
    }
}

/// `(a - b) * c + d` with trivial simplifications; empty string = zero.
fn formula([a, b, c, d]: [String; 4], zero: &str, one3: &str) -> String {
    let mul = if a == b || c.is_empty() || (a.is_empty() && b.is_empty()) {
        String::new()
    } else {
        let diff = match (a.is_empty(), b.is_empty()) {
            (false, true) => a,
            (true, false) => format!("(-{b})"),
            _ => format!("({a} - {b})"),
        };
        if c == "1.0" || c == one3 { diff } else { format!("{diff} * {c}") }
    };
    match (mul.is_empty(), d.is_empty()) {
        (true, true) => zero.to_string(),
        (true, false) => d,
        (false, true) => mul,
        (false, false) => format!("{mul} + {d}"),
    }
}

/// Combiner statements; returns (code, uses t0/t1, uses nz).
fn combiner(key: &CombinerKey) -> (String, [bool; 2], bool) {
    let [c0, c1] = key.cycles();
    let cycles: Vec<(pw64_gfx::combiner::Cycle, bool)> =
        if key.two_cycle { vec![(c0, false), (c1, true)] } else { vec![(c1, false)] };
    let mut code = String::new();
    let mut used = [false; 2];
    let mut nz = false;
    for (c, second) in cycles {
        let rgb = formula([0, 1, 2, 3].map(|i| color_input(i, c.rgb[i], second)), "vec3(0.0)", "vec3(1.0)");
        let a = formula([0, 1, 2, 3].map(|i| alpha_input(i, c.alpha[i], second)), "0.0", "1.0");
        for e in [&rgb, &a] {
            used[0] |= e.contains("t0");
            used[1] |= e.contains("t1");
            nz |= e.contains("nz");
        }
        code += &format!("    comb = clamp(vec4({rgb}, {a}), 0.0, 1.0);\n");
    }
    (code, used, nz)
}

fn bc_color(v: u8) -> &'static str {
    match v {
        0 | CLR_MEM => "px",
        2 => "u_blend.rgb",
        _ => "u_fog.rgb",
    }
}

fn bc_alpha(v: u8) -> &'static str {
    match v {
        0 => "c.a",
        1 => "u_fog.a",
        2 => "shade.a",
        _ => "0.0",
    }
}

fn bc_full(b: &BlendCycle) -> String {
    let (p, a, m) = (bc_color(b.p), bc_alpha(b.a), bc_color(b.m));
    let bb = match b.b {
        0 => format!("(1.0 - {a})"),
        1 | 2 => "1.0".into(),
        _ => "0.0".into(),
    };
    format!("    px = clamp({p} * {a} + {m} * {bb}, 0.0, 1.0);\n")
}

fn blend_code(bs: &BlendState, alpha_cvg_sel: bool) -> String {
    let mut s = String::from("    vec3 px = c.rgb;\n");
    if let Some(pre) = &bs.pre {
        s += &bc_full(pre);
    }
    let l = &bs.last;
    match bs.kind {
        FinalBlend::Alpha => {
            let a = if l.a == 0 && alpha_cvg_sel { "1.0" } else { bc_alpha(l.a) };
            s += &format!("    gl_FragColor = vec4({}, {a});\n", bc_color(l.p));
        }
        FinalBlend::KeepDst => s += "    gl_FragColor = vec4(px, 0.0);\n",
        FinalBlend::Opaque => {
            let reads_mem = l.p == CLR_MEM || l.m == CLR_MEM || l.b == 1;
            if reads_mem {
                s += &format!("    gl_FragColor = vec4({}, 1.0);\n", bc_color(l.p));
            } else {
                s += &bc_full(l);
                s += "    gl_FragColor = vec4(px, 1.0);\n";
            }
        }
    }
    s
}

/// None for draws that GLES 2.0 cannot do (z-image writes).
pub fn generate(key: &ShaderKey, rect: bool) -> Option<Generated> {
    let mut fs = String::from(
        "#ifdef GL_FRAGMENT_PRECISION_HIGH\nprecision highp float;\n#else\nprecision mediump float;\n#endif\n",
    );
    fs += "uniform vec4 u_prim;\nuniform vec4 u_env;\nuniform vec4 u_fog;\nuniform vec4 u_blend;\nuniform vec4 u_fill;\nuniform vec4 u_lod;\n";
    fs += "uniform vec4 u_uv0;\nuniform vec4 u_uv1;\nuniform sampler2D u_tex0;\nuniform sampler2D u_tex1;\n";
    fs += "varying vec4 v_color;\nvarying vec2 v_st;\n";
    if rect {
        fs += "varying vec4 v_clamp;\n";
    }
    let mut body = String::new();
    let mut uses_tex = [false; 2];
    match key.mode {
        ShaderMode::DepthImage => return None,
        ShaderMode::Fill => body += "    gl_FragColor = u_fill;\n",
        ShaderMode::DepthClear => body += "    gl_FragColor = vec4(0.0);\n",
        ShaderMode::Copy => {
            uses_tex[0] = true;
            body += "    vec4 t0 = texture2D(u_tex0, st * u_uv0.xy + u_uv0.zw);\n";
            if key.blend.alpha_test == AlphaTest::Threshold {
                body += "    if (t0.a < max(u_blend.a, 0.5 / 255.0)) { discard; }\n";
            }
            body += "    gl_FragColor = t0;\n";
        }
        ShaderMode::Normal => {
            let (code, used, nz) = combiner(&key.combiner);
            uses_tex = used;
            if used[0] {
                body += "    vec4 t0 = texture2D(u_tex0, st * u_uv0.xy + u_uv0.zw);\n";
            }
            if used[1] {
                body += "    vec4 t1 = texture2D(u_tex1, st * u_uv1.xy + u_uv1.zw);\n";
            }
            if nz {
                body += "    float nz = fract(sin(dot(gl_FragCoord.xy, vec2(12.9898, 78.233))) * 43758.5453);\n";
            }
            body += "    vec4 shade = v_color;\n    vec4 comb = vec4(0.0);\n";
            body += &code;
            body += "    vec4 c = comb;\n";
            body += match key.blend.alpha_test {
                AlphaTest::None => "",
                AlphaTest::Threshold => "    if (c.a < max(u_blend.a, 0.5 / 255.0)) { discard; }\n",
                AlphaTest::CoverageBlend => "    if (c.a < 1.0 / 8.0) { discard; }\n",
                AlphaTest::CoverageEdge => "    if (c.a < 0.5) { discard; }\n",
            };
            body += &blend_code(&key.blend, key.alpha_cvg_sel);
        }
    }
    fs += "void main() {\n";
    if uses_tex[0] || uses_tex[1] {
        if rect {
            fs += "    vec2 st = clamp(v_st, v_clamp.xy, v_clamp.zw);\n";
        } else {
            fs += "    vec2 st = v_st;\n";
        }
    }
    fs += &body;
    fs += "}\n";
    Some(Generated { vs: vertex(rect), fs, uses_tex })
}
