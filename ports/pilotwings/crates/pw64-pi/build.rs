//! Compiles PiDen's C bridge (input bindings, home combo, remote channel, render-size parsing) into the
//! program and links SDL2. The bridge lives in the PiDen repository (`bridge/`); build.sh copies it to
//! `bridge/` next to this file, or `PIDEN_BRIDGE_DIR` points at it.
use std::path::PathBuf;

fn main() {
    let manifest = PathBuf::from(std::env::var("CARGO_MANIFEST_DIR").unwrap());
    let dir = std::env::var_os("PIDEN_BRIDGE_DIR")
        .map(PathBuf::from)
        .or_else(|| {
            [manifest.join("bridge"), manifest.join("../../../../bridge")]
                .into_iter()
                .find(|d| d.join("piden_bridge.c").is_file())
        })
        .expect("PiDen bridge sources not found (set PIDEN_BRIDGE_DIR)");
    println!("cargo:rerun-if-changed={}", dir.display());
    println!("cargo:rerun-if-env-changed=PIDEN_BRIDGE_DIR");
    println!("cargo:rerun-if-env-changed=SDL2_INCLUDE_DIR");
    let mut cc = cc::Build::new();
    cc.file(dir.join("piden_bridge.c")).include(&dir).opt_level(2).warnings(false);
    if let Some(inc) = std::env::var_os("SDL2_INCLUDE_DIR") {
        cc.include(inc);
    } else if std::env::var("TARGET").unwrap().starts_with("aarch64") && std::env::var("HOST").unwrap().starts_with("x86_64") {
        cc.include("/usr/include/SDL2").include("/usr/include/aarch64-linux-gnu/SDL2");
    } else if let Ok(out) = std::process::Command::new("sdl2-config").arg("--cflags").output() {
        for f in String::from_utf8_lossy(&out.stdout).split_whitespace() {
            if let Some(i) = f.strip_prefix("-I") {
                cc.include(i);
            }
        }
    }
    cc.compile("piden_bridge");
    println!("cargo:rustc-link-lib=SDL2");
    println!("cargo:rustc-link-lib=m");
}
