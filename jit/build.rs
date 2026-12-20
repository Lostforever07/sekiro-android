//! Compiler revision for the AOT negative cache: FNV-1a over every
//! source that can change whether a target decodes/lowers, plus the
//! dependency lock. Any decode/lower/Cranelift/iced change therefore
//! retries previously failed targets automatically, while existing
//! positive cache records stay valid (separate from CACHE_VERSION).

use std::path::Path;

fn main() {
    let files = [
        "src/decoder.rs",
        "src/lower.rs",
        "src/lower_ext.rs",
        "src/cpu.rs",
        "src/memory.rs",
        "src/guard.rs",
        "Cargo.toml",
        "Cargo.lock",
    ];
    let mut h: u64 = 0xcbf2_9ce4_8422_2325;
    let mut mix = |bytes: &[u8]| {
        for &b in bytes {
            h ^= b as u64;
            h = h.wrapping_mul(0x0000_0100_0000_01b3);
        }
    };
    for f in files {
        println!("cargo:rerun-if-changed={f}");
        mix(f.as_bytes());
        if let Ok(bytes) = std::fs::read(Path::new(f)) {
            mix(&bytes);
        }
    }
    println!("cargo:rustc-env=SOTTR_COMPILER_REV={h}");
}
