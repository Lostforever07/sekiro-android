//! Persistent ASLR-safe on-device relocatable on-device AOT code cache (`<userdir>/aot_cache/`).
//!
//! Format: append-only binary log `<cache_dir>/sottrjit-v7-<arch>-c<caps>-t<tso>-<pe_sha16>.bin`.
//! Each record stores the unpatched relocatable machine code + `(offset, helper_id)` table.
//! On reload, `patch_relocs` fills in current-process helper addresses so cached code is
//! 100% ASLR-safe across restarts, and truncated tail records are safely ignored.

use crate::arena::{CodeTable, WxArena};
use crate::cpu::SeNtFn64;
use crate::lower::{arm_tso_mode, host_arm64_caps, patch_relocs_ex, CompiledCode};
use crate::memory::HELPER_COUNT;
use std::fs::{self, File, OpenOptions};
use std::io::{BufWriter, Read, Seek, SeekFrom, Write};
use std::path::{Path, PathBuf};
use std::collections::HashSet;
use std::sync::Mutex;

pub const CACHE_MAGIC: &[u8; 8] = b"SOTTRJT7";
// v7: on-device precompiled AOT (logical-function bounds + complete
// harvest closure + runtime entry + LDAPR in-memory rewrite), in the new
// aot_cache dir. The old lazy sottrjit-v4 fragment-bounded cache must
// never be mistaken for the full AOT set, and no offline/bundled
// assets/aot file is loaded at runtime at all.
pub const CACHE_VERSION: u32 = 30;
pub const RECORD_MAGIC: u32 = 0x5245_4331; // "REC1"

pub const FLAG_EH: u32 = 4;

/// Negative cache (aot-compile-v3): deterministic target-intrinsic
/// failures (decode/lower Err or panic, reloc Err) in a sibling
/// `-fail.bin`, so thousands of blind-harvest false positives are not
/// re-lowered every launch. Keyed by a compiler revision hashed from
/// the decode/lower sources + Cargo.lock (build.rs), NOT
/// CACHE_VERSION: any compiler change retries failures while positive
/// records stay valid. Never records arena/IO/missing-image failures.
pub const FAIL_MAGIC: &[u8; 8] = b"SOTTRFL1";
pub const FAIL_RECORD_MAGIC: u32 = 0x4641_4C31; // "FAL1"
pub const FAIL_DECODE: u32 = 1;
pub const FAIL_COMPILE: u32 = 2;
pub const FAIL_PANIC: u32 = 3;
pub const FAIL_RELOC: u32 = 4;

pub fn compiler_rev() -> u64 {
    env!("SOTTR_COMPILER_REV").parse().unwrap_or(0)
}

struct FailState {
    set: HashSet<u64>,
    writer: Option<File>,
}

fn open_fail_cache(path: &Path, pe_size: u64) -> FailState {
    let mut set = HashSet::new();
    let mut valid_len = 0u64;
    if let Ok(mut f) = File::open(path) {
        let mut hdr = [0u8; 24];
        if f.read_exact(&mut hdr).is_ok()
            && &hdr[0..8] == FAIL_MAGIC
            && u64::from_le_bytes(hdr[8..16].try_into().unwrap()) == compiler_rev()
            && u64::from_le_bytes(hdr[16..24].try_into().unwrap()) == pe_size
        {
            valid_len = 24;
            let mut rec = [0u8; 16];
            while set.len() < 1_000_000 && f.read_exact(&mut rec).is_ok() {
                if u32::from_le_bytes(rec[0..4].try_into().unwrap()) != FAIL_RECORD_MAGIC {
                    break;
                }
                set.insert(u64::from_le_bytes(rec[4..12].try_into().unwrap()));
                valid_len += 16;
            }
        }
    }
    let writer = if valid_len > 0 {
        let mut f = OpenOptions::new().read(true).write(true).open(path).ok();
        if let Some(ref mut file) = f {
            let _ = file.set_len(valid_len); // drop torn tail
            let _ = file.seek(SeekFrom::End(0));
        }
        f
    } else {
        set.clear();
        let mut f = OpenOptions::new().create(true).truncate(true).write(true).open(path).ok();
        if let Some(ref mut file) = f {
            let mut hdr = [0u8; 24];
            hdr[0..8].copy_from_slice(FAIL_MAGIC);
            hdr[8..16].copy_from_slice(&compiler_rev().to_le_bytes());
            hdr[16..24].copy_from_slice(&pe_size.to_le_bytes());
            if file.write_all(&hdr).is_err() {
                f = None;
            }
        }
        f
    };
    FailState { set, writer }
}

/// Streaming writer for large ASLR-safe relocatable ARM64 AOT bundles so even 300k+
/// functions (e.g. full `SOTTR.exe`) build in < 2 GB RAM on modest host machines.
pub struct AotBundleWriter {
    tmp_path: PathBuf,
    final_path: PathBuf,
    writer: BufWriter<File>,
    total_bytes: u64,
    record_count: usize,
}

impl AotBundleWriter {
    pub fn create(out_path: &Path, pe_size: u64) -> std::io::Result<Self> {
        if let Some(parent) = out_path.parent() {
            fs::create_dir_all(parent)?;
        }
        let tmp_path = out_path.with_extension("bin.tmp");
        let file = File::create(&tmp_path)?;
        let mut writer = BufWriter::with_capacity(4 * 1024 * 1024, file);
        let mut hdr = [0u8; 24];
        hdr[0..8].copy_from_slice(CACHE_MAGIC);
        hdr[8..12].copy_from_slice(&CACHE_VERSION.to_le_bytes());
        hdr[12..16].copy_from_slice(&(HELPER_COUNT as u32).to_le_bytes());
        hdr[16..24].copy_from_slice(&pe_size.to_le_bytes());
        writer.write_all(&hdr)?;
        Ok(Self {
            tmp_path,
            final_path: out_path.to_path_buf(),
            writer,
            total_bytes: 24,
            record_count: 0,
        })
    }

    pub fn write_record(&mut self, va: u64, flags: u32, compiled: &CompiledCode) -> std::io::Result<()> {
        let mut rh = [0u8; 28];
        rh[0..4].copy_from_slice(&RECORD_MAGIC.to_le_bytes());
        rh[4..12].copy_from_slice(&va.to_le_bytes());
        rh[12..16].copy_from_slice(&flags.to_le_bytes());
        rh[16..20].copy_from_slice(&(compiled.bytes.len() as u32).to_le_bytes());
        rh[20..24].copy_from_slice(&(compiled.relocs.len() as u32).to_le_bytes());
        rh[24..28].copy_from_slice(&(compiled.direct_calls.len() as u32).to_le_bytes());
        self.writer.write_all(&rh)?;
        for &(off, id) in &compiled.relocs {
            let mut rb = [0u8; 8];
            rb[0..4].copy_from_slice(&off.to_le_bytes());
            rb[4..6].copy_from_slice(&id.to_le_bytes());
            self.writer.write_all(&rb)?;
        }
        for &(off, rva) in &compiled.direct_calls {
            let mut db = [0u8; 8];
            db[0..4].copy_from_slice(&off.to_le_bytes());
            db[4..8].copy_from_slice(&rva.to_le_bytes());
            self.writer.write_all(&db)?;
        }
        self.writer.write_all(&compiled.bytes)?;
        self.total_bytes += 28
            + (compiled.relocs.len() as u64) * 8
            + (compiled.direct_calls.len() as u64) * 8
            + (compiled.bytes.len() as u64);
        self.record_count += 1;
        Ok(())
    }

    pub fn finish(mut self) -> std::io::Result<(usize, u64)> {
        self.writer.flush()?;
        drop(self.writer);
        fs::rename(&self.tmp_path, &self.final_path)?;
        Ok((self.record_count, self.total_bytes))
    }
}

/// Write a complete ASLR-safe relocatable ARM64 AOT bundle in one call.
pub fn write_aot_bundle(
    out_path: &Path,
    pe_size: u64,
    records: &[(u64, u32, CompiledCode)],
) -> std::io::Result<u64> {
    let mut w = AotBundleWriter::create(out_path, pe_size)?;
    for (va, flags, compiled) in records {
        w.write_record(*va, *flags, compiled)?;
    }
    let (_, bytes) = w.finish()?;
    Ok(bytes)
}

fn load_cache_file(
    path: &Path,
    pe_size: u64,
    arena: &WxArena,
    nt_table: &CodeTable,
) -> (bool, usize, u64, Vec<(usize, u32)>) {
    let mut loaded = 0usize;
    let mut valid_len = 0u64;
    let mut header_ok = false;
    let mut all_direct_calls: Vec<(usize, u32)> = Vec::new();

    if let Ok(mut f) = File::open(path) {
        let mut hdr = [0u8; 24];
        if f.read_exact(&mut hdr).is_ok()
            && &hdr[0..8] == CACHE_MAGIC
            && u32::from_le_bytes(hdr[8..12].try_into().unwrap()) == CACHE_VERSION
            && u32::from_le_bytes(hdr[12..16].try_into().unwrap()) == HELPER_COUNT as u32
            && u64::from_le_bytes(hdr[16..24].try_into().unwrap()) == pe_size
        {
            header_ok = true;
            valid_len = 24;
            let mut rec_hdr = [0u8; 28];
            // Batch-emit in ~16 MiB chunks to bound peak RAM while keeping mprotect count minimal.
            let mut pending_meta: Vec<(u64, u32, Vec<(u32, u32)>)> = Vec::new();
            let mut pending_code: Vec<Vec<u8>> = Vec::new();
            let mut pending_bytes = 0usize;
            let flush_batch = |meta: &mut Vec<(u64, u32, Vec<(u32, u32)>)>,
                               code: &mut Vec<Vec<u8>>,
                               bytes: &mut usize,
                               loaded: &mut usize,
                               all_dc: &mut Vec<(usize, u32)>| -> bool {
                if code.is_empty() {
                    return true;
                }
                let slices: Vec<&[u8]> = code.iter().map(|v| v.as_slice()).collect();
                let Ok(ptrs) = arena.emit_batch(&slices) else {
                    return false;
                };
                let fast_abi = cfg!(target_arch = "aarch64") && crate::lower::fast_call_abi_enabled();
                for ((va, flags, dcs), ptr) in meta.drain(..).zip(ptrs.into_iter()) {
                    let func: SeNtFn64 = unsafe { core::mem::transmute(ptr) };
                    let has_eh = (flags & FLAG_EH) != 0;
                    nt_table.insert_tagged_ex(va, func, has_eh, fast_abi);
                    let base = ptr as usize;
                    for (off, rva) in dcs {
                        all_dc.push((base + off as usize, rva));
                    }
                    *loaded += 1;
                }
                code.clear();
                *bytes = 0;
                true
            };
            while f.read_exact(&mut rec_hdr).is_ok() {
                let rmagic = u32::from_le_bytes(rec_hdr[0..4].try_into().unwrap());
                if rmagic != RECORD_MAGIC {
                    break;
                }
                let va = u64::from_le_bytes(rec_hdr[4..12].try_into().unwrap());
                let flags = u32::from_le_bytes(rec_hdr[12..16].try_into().unwrap());
                let code_len = u32::from_le_bytes(rec_hdr[16..20].try_into().unwrap()) as usize;
                let reloc_count = u32::from_le_bytes(rec_hdr[20..24].try_into().unwrap()) as usize;
                let dc_count = u32::from_le_bytes(rec_hdr[24..28].try_into().unwrap()) as usize;
                if code_len == 0 || code_len > 4 * 1024 * 1024 || reloc_count > 65536 || dc_count > 65536 {
                    break;
                }
                let mut rel_buf = vec![0u8; reloc_count * 8];
                if f.read_exact(&mut rel_buf).is_err() {
                    break;
                }
                let mut dc_buf = vec![0u8; dc_count * 8];
                if f.read_exact(&mut dc_buf).is_err() {
                    break;
                }
                let mut code_buf = vec![0u8; code_len];
                if f.read_exact(&mut code_buf).is_err() {
                    break;
                }
                let mut relocs = Vec::with_capacity(reloc_count);
                for i in 0..reloc_count {
                    let off = u32::from_le_bytes(rel_buf[i * 8..i * 8 + 4].try_into().unwrap());
                    let id = u16::from_le_bytes(rel_buf[i * 8 + 4..i * 8 + 6].try_into().unwrap());
                    relocs.push((off, id));
                }
                let mut direct_calls = Vec::with_capacity(dc_count);
                let mut dc_ok = true;
                for i in 0..dc_count {
                    let off = u32::from_le_bytes(dc_buf[i * 8..i * 8 + 4].try_into().unwrap());
                    let rva = u32::from_le_bytes(dc_buf[i * 8 + 4..i * 8 + 8].try_into().unwrap());
                    if (off as usize) + 8 > code_len {
                        dc_ok = false;
                        break;
                    }
                    direct_calls.push((off, rva));
                }
                if !dc_ok || patch_relocs_ex(&mut code_buf, &relocs, &direct_calls).is_err() {
                    break;
                }
                let is_gfx_cb = matches!(
                    va,
                    0x140f7d920 | 0x140f7d950 | 0x140f7d9b0 | 0x140f7d9f0 | 0x140f7da00 | 0x140f7da50
                        | 0x140f7da60 | 0x140f7da80 | 0x140f7dac0 | 0x140f7dae0
                        | 0x140f80720 | 0x140f807b0 | 0x140f8c5a0 | 0x141046d10 | 0x140fb1a80 | 0x140fa8160 | 0x140fabe00
                        | 0x140205bf0 | 0x140274670 | 0x14027fb00 | 0x14037abd0 | 0x14037ae40
                        | 0x14237a000 | 0x14237a230
                );
                valid_len += 28 + (reloc_count as u64) * 8 + (dc_count as u64) * 8 + (code_len as u64);
                if is_gfx_cb {
                    continue;
                }
                pending_bytes += code_buf.len();
                pending_meta.push((va, flags, direct_calls));
                pending_code.push(code_buf);
                if pending_bytes >= 16 * 1024 * 1024 {
                    if !flush_batch(&mut pending_meta, &mut pending_code, &mut pending_bytes, &mut loaded, &mut all_direct_calls) {
                        return (false, loaded, 0, Vec::new());
                    }
                }
            }
            if !flush_batch(&mut pending_meta, &mut pending_code, &mut pending_bytes, &mut loaded, &mut all_direct_calls) {
                return (false, loaded, 0, Vec::new());
            }
        }
    }
    (header_ok, loaded, valid_len, all_direct_calls)
}

pub struct DiskCache {
    path: PathBuf,
    writer: Mutex<Option<File>>,
    failed: Mutex<FailState>,
}

impl DiskCache {
    pub fn open_and_load(
        cache_dir: &str,
        pe_sha16: &str,
        pe_size: u64,
        arena: &WxArena,
        nt_table: &CodeTable,
    ) -> (Option<Self>, usize, Vec<(usize, u32)>) {
        if cache_dir.is_empty() {
            return (None, 0, Vec::new());
        }
        let dir = PathBuf::from(cache_dir);
        if fs::create_dir_all(&dir).is_err() {
            return (None, 0, Vec::new());
        }
        let arch = if cfg!(target_arch = "aarch64") {
            "aarch64"
        } else if cfg!(target_arch = "x86_64") {
            "x86_64"
        } else {
            "other"
        };
        let caps = host_arm64_caps();
        let tso = arm_tso_mode();
        // Remove stale older-version cache files so upgrades don't leave hundreds of MB behind.
        if let Ok(entries) = fs::read_dir(&dir) {
            let cur_prefix = format!("sottrjit-v{CACHE_VERSION}-");
            for entry in entries.flatten() {
                let name = entry.file_name();
                if let Some(s) = name.to_str() {
                    if s.starts_with("sottrjit-v") && s.ends_with(".bin") && !s.starts_with(&cur_prefix) {
                        let _ = fs::remove_file(entry.path());
                    }
                }
            }
        }

        // Only this phone's own on-device cache: a seeded/offline
        // "-aot-" bundle in the dir is deliberately never read.
        let abi_tag = if cfg!(target_arch = "aarch64") && !crate::lower::fast_call_abi_enabled() { "-noabi" } else { "" };
        let stem = format!("sottrjit-v{CACHE_VERSION}-{arch}-c{caps}-t{tso}{abi_tag}-{pe_sha16}");
        let path = dir.join(format!("{stem}.bin"));
        let failed = Mutex::new(open_fail_cache(&dir.join(format!("{stem}-fail.bin")), pe_size));
        let (header_ok, loaded, valid_len, pending_dc) = load_cache_file(&path, pe_size, arena, nt_table);

        let writer = if header_ok {
            let mut f = OpenOptions::new().read(true).write(true).open(&path).ok();
            if let Some(ref mut file) = f {
                let _ = file.set_len(valid_len);
                let _ = file.seek(SeekFrom::End(0));
            }
            f
        } else {
            let mut f = OpenOptions::new()
                .create(true)
                .truncate(true)
                .write(true)
                .open(&path)
                .ok();
            if let Some(ref mut file) = f {
                let mut hdr = [0u8; 24];
                hdr[0..8].copy_from_slice(CACHE_MAGIC);
                hdr[8..12].copy_from_slice(&CACHE_VERSION.to_le_bytes());
                hdr[12..16].copy_from_slice(&(HELPER_COUNT as u32).to_le_bytes());
                hdr[16..24].copy_from_slice(&pe_size.to_le_bytes());
                if file.write_all(&hdr).is_err() {
                    f = None;
                }
            }
            f
        };

        (
            Some(Self {
                path,
                writer: Mutex::new(writer),
                failed,
            }),
            loaded,
            pending_dc,
        )
    }

    pub fn append(&self, va: u64, flags: u32, unpatched: &CompiledCode) {
        let Ok(mut guard) = self.writer.lock() else {
            return;
        };
        let Some(ref mut f) = *guard else {
            return;
        };
        let mut buf = Vec::with_capacity(
            28 + unpatched.relocs.len() * 8 + unpatched.direct_calls.len() * 8 + unpatched.bytes.len()
        );
        buf.extend_from_slice(&RECORD_MAGIC.to_le_bytes());
        buf.extend_from_slice(&va.to_le_bytes());
        buf.extend_from_slice(&flags.to_le_bytes());
        buf.extend_from_slice(&(unpatched.bytes.len() as u32).to_le_bytes());
        buf.extend_from_slice(&(unpatched.relocs.len() as u32).to_le_bytes());
        buf.extend_from_slice(&(unpatched.direct_calls.len() as u32).to_le_bytes());
        for &(off, id) in &unpatched.relocs {
            buf.extend_from_slice(&off.to_le_bytes());
            buf.extend_from_slice(&id.to_le_bytes());
            buf.extend_from_slice(&0u16.to_le_bytes());
        }
        for &(off, rva) in &unpatched.direct_calls {
            buf.extend_from_slice(&off.to_le_bytes());
            buf.extend_from_slice(&rva.to_le_bytes());
        }
        buf.extend_from_slice(&unpatched.bytes);
        if f.write_all(&buf).is_err() {
            *guard = None;
        }
    }

    pub fn is_failed(&self, va: u64) -> bool {
        self.failed.lock().map(|g| g.set.contains(&va)).unwrap_or(false)
    }

    pub fn failed_count(&self) -> usize {
        self.failed.lock().map(|g| g.set.len()).unwrap_or(0)
    }

    /// Append-as-you-go (a crash mid-precompile keeps what was
    /// learned); one mutex around set-insert + one fixed-size write,
    /// never held during compile.
    pub fn record_failed(&self, va: u64, reason: u32) {
        let Ok(mut g) = self.failed.lock() else { return };
        if !g.set.insert(va) {
            return;
        }
        if let Some(ref mut f) = g.writer {
            let mut rec = [0u8; 16];
            rec[0..4].copy_from_slice(&FAIL_RECORD_MAGIC.to_le_bytes());
            rec[4..12].copy_from_slice(&va.to_le_bytes());
            rec[12..16].copy_from_slice(&reason.to_le_bytes());
            if f.write_all(&rec).is_err() {
                g.writer = None;
            }
        }
    }

    pub fn path(&self) -> &PathBuf {
        &self.path
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::lower::CompiledCode;

    #[test]
    fn on_device_cache_roundtrip_ignores_bundle_and_old_version() {
        let dir = std::env::temp_dir().join(format!("sottr_aot_test_{}", std::process::id()));
        let _ = fs::remove_dir_all(&dir);
        fs::create_dir_all(&dir).unwrap();
        let arch = if cfg!(target_arch = "aarch64") { "aarch64" }
            else if cfg!(target_arch = "x86_64") { "x86_64" } else { "other" };
        let tso = arm_tso_mode();
        let sha16 = "0123456789abcdef";
        let pe_size = 0x4000u64;
        let dummy = || CompiledCode { bytes: vec![0xC3, 0x90, 0x90, 0x90], relocs: vec![], direct_calls: vec![] };
        // A seeded offline bundle and an old lazy cache must not load.
        let bundle = dir.join(format!("sottrjit-v{CACHE_VERSION}-{arch}-aot-c0-t{tso}-{sha16}.bin"));
        write_aot_bundle(&bundle, pe_size, &[(0x1_0000_1000, 0, dummy())]).unwrap();
        let old = dir.join(format!("sottrjit-v4-{arch}-c0-t{tso}-{sha16}.bin"));
        fs::write(&old, b"stale").unwrap();
        let arena = WxArena::new();
        let table = CodeTable::new();
        let (dc, loaded, _) = DiskCache::open_and_load(dir.to_str().unwrap(), sha16, pe_size, &arena, &table);
        assert_eq!(loaded, 0);
        assert!(!old.exists(), "old-version cache cleaned");
        dc.as_ref().unwrap().append(0x1_0000_2000, FLAG_EH, &dummy());
        drop(dc);
        let arena2 = WxArena::new();
        let table2 = CodeTable::new();
        let (_dc, loaded, _) = DiskCache::open_and_load(dir.to_str().unwrap(), sha16, pe_size, &arena2, &table2);
        assert_eq!(loaded, 1);
        assert_eq!(table2.get_tagged(0x1_0000_2000).map(|(_, eh)| eh), Some(true));
        assert!(table2.get_tagged(0x1_0000_1000).is_none());
        let _ = fs::remove_dir_all(&dir);
    }

    #[test]
    fn negative_cache_roundtrip_and_torn_tail() {
        let dir = std::env::temp_dir().join(format!("sottr_aot_fail_test_{}", std::process::id()));
        let _ = fs::remove_dir_all(&dir);
        fs::create_dir_all(&dir).unwrap();
        let arena = WxArena::new();
        let table = CodeTable::new();
        let (dc, _, _) = DiskCache::open_and_load(dir.to_str().unwrap(), "0123456789abcdef", 0x4000, &arena, &table);
        let dc = dc.unwrap();
        dc.record_failed(0x1_0000_1000, FAIL_PANIC);
        dc.record_failed(0x1_0000_2000, FAIL_DECODE);
        dc.record_failed(0x1_0000_1000, FAIL_PANIC); // dedup
        assert_eq!(dc.failed_count(), 2);
        let fail_path = dc.path().with_file_name(
            dc.path().file_name().unwrap().to_str().unwrap().replace(".bin", "-fail.bin"));
        drop(dc);
        // Torn tail record must be ignored and truncated.
        OpenOptions::new().append(true).open(&fail_path).unwrap().write_all(b"FAL").unwrap();
        let arena2 = WxArena::new();
        let table2 = CodeTable::new();
        let (dc, _, _) = DiskCache::open_and_load(dir.to_str().unwrap(), "0123456789abcdef", 0x4000, &arena2, &table2);
        let dc = dc.unwrap();
        assert!(dc.is_failed(0x1_0000_1000) && dc.is_failed(0x1_0000_2000));
        assert_eq!(dc.failed_count(), 2);
        let _ = fs::remove_dir_all(&dir);
    }
}
