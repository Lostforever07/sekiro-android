//! Clean-room `libsottrjit.a` entrypoint: on-device x86-64 -> ARM64/x86-64 Cranelift AOT
//! (on-device precompile of the user's imported image, then locked;
//! no JIT during gameplay) for multi-module Win64 PE images (zero copyrighted game bytes).

pub mod arena;
pub mod cache;
pub mod cpu;
pub mod decoder;
pub mod guard;
pub mod lower;
pub mod lower_ext;
pub mod memory;
pub mod sha256;

use crate::arena::{CodeTable, WxArena};
use crate::cache::{DiskCache, FAIL_COMPILE, FAIL_DECODE, FAIL_PANIC, FAIL_RELOC, FLAG_EH};
use crate::cpu::*;
use crate::decoder::MappedPe;
use core::ffi::{c_char, c_void, CStr};
use std::collections::HashMap;
use std::sync::atomic::{AtomicBool, AtomicU64, AtomicUsize, Ordering};
use std::sync::{Mutex, OnceLock, RwLock};

struct JitEngine {
    images: RwLock<Vec<MappedPe>>,
    nt_table: CodeTable,
    arena: WxArena,
    cache: RwLock<Option<DiskCache>>,
    compiled_count: AtomicU64,
    cache_loaded_count: AtomicU64,
    /// AOT-only: once locked, unharvested targets trap/log, never compile.
    aot_locked: AtomicBool,
    aot_miss_count: AtomicU64,
    /// Boot-overlay progress for the current precompile batch.
    aot_done: AtomicU64,
    aot_total: AtomicU64,
    /// Sparse per-target failure diagnostics (first 50 detailed).
    fail_logged: AtomicUsize,
    /// Perf #45: direct-call literal slots waiting for startup AOT link pass.
    pending_direct_calls: Mutex<Vec<(usize, u32)>>,
    /// Perf #45: cached 32-byte fallback stubs for EH or uncompiled direct targets.
    direct_stubs: Mutex<HashMap<u64, u64>>,
    /// Perf #74: defer direct-link patching during post-init DLL batch compile (`add_image`).
    defer_direct_link: AtomicBool,
    /// Perf #74: true if loaded disk cache already contains companion DLL direct-call relocs.
    dll_cache_has_direct_links: AtomicBool,
}

enum CompileOutcome {
    Ok((SeNtFn64, bool)),
    Fail,
    Panic,
    NegSkipped,
}

#[derive(Default)]
struct BatchStats {
    ok: usize,
    fail: usize,
    panics: usize,
    neg_skipped: usize,
}

impl JitEngine {
    fn new() -> Self {
        Self {
            images: RwLock::new(Vec::new()),
            nt_table: CodeTable::new(),
            arena: WxArena::new(),
            cache: RwLock::new(None),
            compiled_count: AtomicU64::new(0),
            cache_loaded_count: AtomicU64::new(0),
            aot_locked: AtomicBool::new(false),
            aot_miss_count: AtomicU64::new(0),
            aot_done: AtomicU64::new(0),
            aot_total: AtomicU64::new(0),
            fail_logged: AtomicUsize::new(0),
            pending_direct_calls: Mutex::new(Vec::new()),
            direct_stubs: Mutex::new(HashMap::new()),
            defer_direct_link: AtomicBool::new(false),
            dll_cache_has_direct_links: AtomicBool::new(false),
        }
    }

    fn build_direct_stub(target_va: u64, eh_func: Option<SeNtFn64>) -> Vec<u8> {
        if let Some(func) = eh_func {
            let func_addr = func as usize as u64;
            let helper = crate::memory::se_jit_call_eh_direct as *const () as usize as u64;
            #[cfg(target_arch = "aarch64")]
            {
                if lower::fast_call_abi_enabled() {
                    let mut b = vec![0u8; 56];
                    // Perf #75: flush fast-register args (x1..x5) into SeCpu before EH helper.
                    // Offset 0:  STP x1, x2, [x0, #8]   (rcx, rdx)
                    // Offset 4:  STP x3, x4, [x0, #64]  (r8, r9)
                    // Offset 8:  STR x5, [x0, #32]      (rsp)
                    // Offset 12: LDR x1, [pc, #20]      (target_va @ 32)
                    // Offset 16: LDR x2, [pc, #24]      (func @ 40)
                    // Offset 20: LDR x16, [pc, #28]     (se_jit_call_eh_direct @ 48)
                    // Offset 24: BR  x16
                    // Offset 28: NOP
                    // Offset 32: target_va
                    // Offset 40: func
                    // Offset 48: helper
                    b[0..4].copy_from_slice(&0xA900_8801u32.to_le_bytes());
                    b[4..8].copy_from_slice(&0xA904_1003u32.to_le_bytes());
                    b[8..12].copy_from_slice(&0xF900_1005u32.to_le_bytes());
                    b[12..16].copy_from_slice(&0x5800_00A1u32.to_le_bytes());
                    b[16..20].copy_from_slice(&0x5800_00C2u32.to_le_bytes());
                    b[20..24].copy_from_slice(&0x5800_00F0u32.to_le_bytes());
                    b[24..28].copy_from_slice(&0xD61F_0200u32.to_le_bytes());
                    b[28..32].copy_from_slice(&0xD503_201Fu32.to_le_bytes());
                    b[32..40].copy_from_slice(&target_va.to_le_bytes());
                    b[40..48].copy_from_slice(&func_addr.to_le_bytes());
                    b[48..56].copy_from_slice(&helper.to_le_bytes());
                    return b;
                }
                let mut b = vec![0u8; 48];
                // Offset 0:  LDR x1, [pc, #24]   (target_va)
                // Offset 4:  LDR x2, [pc, #28]   (func)
                // Offset 8:  LDR x16, [pc, #32]  (se_jit_call_eh_direct)
                // Offset 12: BR  x16
                // Offset 16: NOP
                // Offset 20: NOP
                // Offset 24: target_va
                // Offset 32: func
                // Offset 40: helper
                b[0..4].copy_from_slice(&0x5800_00C1u32.to_le_bytes());
                b[4..8].copy_from_slice(&0x5800_00E2u32.to_le_bytes());
                b[8..12].copy_from_slice(&0x5800_0110u32.to_le_bytes());
                b[12..16].copy_from_slice(&0xD61F_0200u32.to_le_bytes());
                b[16..20].copy_from_slice(&0xD503_201Fu32.to_le_bytes());
                b[20..24].copy_from_slice(&0xD503_201Fu32.to_le_bytes());
                b[24..32].copy_from_slice(&target_va.to_le_bytes());
                b[32..40].copy_from_slice(&func_addr.to_le_bytes());
                b[40..48].copy_from_slice(&helper.to_le_bytes());
                return b;
            }
            #[cfg(not(target_arch = "aarch64"))]
            {
                // x86-64 host test stub: movabs rsi, target_va; movabs rdx, func; movabs rax, helper; jmp rax
                let mut b = vec![0x90u8; 48];
                b[0] = 0x48; b[1] = 0xbe;
                b[2..10].copy_from_slice(&target_va.to_le_bytes());
                b[10] = 0x48; b[11] = 0xba;
                b[12..20].copy_from_slice(&func_addr.to_le_bytes());
                b[20] = 0x48; b[21] = 0xb8;
                b[22..30].copy_from_slice(&helper.to_le_bytes());
                b[30] = 0xff; b[31] = 0xe0;
                return b;
            }
        }
        let helper = crate::memory::se_jit_call_nt_direct_pushed as *const () as usize as u64;
        #[cfg(target_arch = "aarch64")]
        {
            if lower::fast_call_abi_enabled() {
                let mut b = vec![0u8; 48];
                // Perf #75: flush fast-register args (x1..x5) into SeCpu before fallback helper.
                // Offset 0:  STP x1, x2, [x0, #8]   (rcx, rdx)
                // Offset 4:  STP x3, x4, [x0, #64]  (r8, r9)
                // Offset 8:  STR x5, [x0, #32]      (rsp)
                // Offset 12: LDR x1, [pc, #20]      (target_va @ 32)
                // Offset 16: LDR x16, [pc, #24]     (se_jit_call_nt_direct_pushed @ 40)
                // Offset 20: BR  x16
                // Offset 24: NOP
                // Offset 28: NOP
                // Offset 32: target_va
                // Offset 40: helper
                b[0..4].copy_from_slice(&0xA900_8801u32.to_le_bytes());
                b[4..8].copy_from_slice(&0xA904_1003u32.to_le_bytes());
                b[8..12].copy_from_slice(&0xF900_1005u32.to_le_bytes());
                b[12..16].copy_from_slice(&0x5800_00A1u32.to_le_bytes());
                b[16..20].copy_from_slice(&0x5800_00D0u32.to_le_bytes());
                b[20..24].copy_from_slice(&0xD61F_0200u32.to_le_bytes());
                b[24..28].copy_from_slice(&0xD503_201Fu32.to_le_bytes());
                b[28..32].copy_from_slice(&0xD503_201Fu32.to_le_bytes());
                b[32..40].copy_from_slice(&target_va.to_le_bytes());
                b[40..48].copy_from_slice(&helper.to_le_bytes());
                return b;
            }
            let mut b = vec![0u8; 32];
            // Offset 0:  LDR x1, [pc, #16]   (target_va)
            // Offset 4:  LDR x16, [pc, #20]  (se_jit_call_nt_direct_pushed)
            // Offset 8:  BR  x16
            // Offset 12: NOP
            // Offset 16: target_va
            // Offset 24: helper
            b[0..4].copy_from_slice(&0x5800_0081u32.to_le_bytes());
            b[4..8].copy_from_slice(&0x5800_00B0u32.to_le_bytes());
            b[8..12].copy_from_slice(&0xD61F_0200u32.to_le_bytes());
            b[12..16].copy_from_slice(&0xD503_201Fu32.to_le_bytes());
            b[16..24].copy_from_slice(&target_va.to_le_bytes());
            b[24..32].copy_from_slice(&helper.to_le_bytes());
            b
        }
        #[cfg(not(target_arch = "aarch64"))]
        {
            // x86-64 host test fallback stub: movabs rsi, target_va; movabs rax, helper; jmp rax
            let mut b = vec![0x90u8; 32];
            b[0] = 0x48; b[1] = 0xbe;
            b[2..10].copy_from_slice(&target_va.to_le_bytes());
            b[10] = 0x48; b[11] = 0xb8;
            b[12..20].copy_from_slice(&helper.to_le_bytes());
            b[20] = 0xff; b[21] = 0xe0;
            b
        }
    }

    /// Perf #75: Direct-link flush stub for Rust-native HLE hooks (e.g. se_hle_memcpy,
    /// se_hle_memset, GXScene/archive hooks) that live in .text rather than WxArena.
    /// Flushes x1..x5 into SeCpu and tail-branches straight to the C-ABI HLE function.
    fn build_direct_hle_stub(func: SeNtFn64) -> Vec<u8> {
        let func_addr = func as usize as u64;
        #[cfg(target_arch = "aarch64")]
        {
            let mut b = vec![0u8; 32];
            // Offset 0:  STP x1, x2, [x0, #8]   (rcx, rdx)
            // Offset 4:  STP x3, x4, [x0, #64]  (r8, r9)
            // Offset 8:  STR x5, [x0, #32]      (rsp)
            // Offset 12: LDR x16, [pc, #12]     (func @ 24)
            // Offset 16: BR  x16
            // Offset 20: NOP
            // Offset 24: func_addr
            b[0..4].copy_from_slice(&0xA900_8801u32.to_le_bytes());
            b[4..8].copy_from_slice(&0xA904_1003u32.to_le_bytes());
            b[8..12].copy_from_slice(&0xF900_1005u32.to_le_bytes());
            b[12..16].copy_from_slice(&0x5800_0070u32.to_le_bytes());
            b[16..20].copy_from_slice(&0xD61F_0200u32.to_le_bytes());
            b[20..24].copy_from_slice(&0xD503_201Fu32.to_le_bytes());
            b[24..32].copy_from_slice(&func_addr.to_le_bytes());
            b
        }
        #[cfg(not(target_arch = "aarch64"))]
        {
            let mut b = vec![0x90u8; 16];
            b[0] = 0x48; b[1] = 0xb8;
            b[2..10].copy_from_slice(&func_addr.to_le_bytes());
            b[10] = 0xff; b[11] = 0xe0;
            b
        }
    }

    #[inline(always)]
    fn addr_in_ranges(addr: usize, ranges: &[(usize, usize)]) -> bool {
        for &(s, e) in ranges {
            if addr >= s && addr < e {
                return true;
            }
        }
        false
    }

    fn resolve_direct_target(&self, target_va: u64) -> Result<(u64, bool), String> {
        let fast_abi = cfg!(target_arch = "aarch64") && lower::fast_call_abi_enabled();
        let (eh_func, hle_func) = match self.nt_table.get_tagged(target_va) {
            Some((func, false)) => {
                if !fast_abi {
                    return Ok((func as usize as u64, true));
                }
                if self.arena.contains_addr(func as usize) {
                    return Ok(((func as usize + lower::FAST_ENTRY_OFF) as u64, true));
                }
                (None, Some(func))
            }
            Some((func, true)) => (Some(func), None),
            None => (None, None),
        };
        let mut stubs = self.direct_stubs.lock().unwrap();
        if let Some(&addr) = stubs.get(&target_va) {
            return Ok((addr, false));
        }
        let stub_bytes = if let Some(hf) = hle_func {
            Self::build_direct_hle_stub(hf)
        } else {
            Self::build_direct_stub(target_va, eh_func)
        };
        let ptr = self.arena.emit_live(&stub_bytes)?;
        let addr = ptr as usize as u64;
        stubs.insert(target_va, addr);
        Ok((addr, false))
    }

    fn link_direct_calls(&self) {
        self.link_direct_calls_ex(false);
    }

    fn link_direct_calls_ex(&self, live_pages: bool) {
        let pending = {
            let mut g = self.pending_direct_calls.lock().unwrap();
            std::mem::take(&mut *g)
        };
        if pending.is_empty() {
            return;
        }
        // Perf #46: collect all unique fallback targets first and emit them in a single
        // tightly packed `emit_batch` pass (saving ~220-450 MB RAM and 28k+ iTLB pages
        // vs calling `emit_live` per stub). Compiled EH targets bypass L1_CACHE via
        // `se_jit_call_eh_direct`.
        let fast_abi = cfg!(target_arch = "aarch64") && lower::fast_call_abi_enabled();
        let arena_ranges = if fast_abi { self.arena.slab_ranges() } else { Vec::new() };
        let mut need_stub_vas: Vec<u64> = Vec::new();
        let mut need_stub_bytes: Vec<Vec<u8>> = Vec::new();
        let mut seen_stub: HashMap<u64, ()> = HashMap::new();
        {
            let existing = self.direct_stubs.lock().unwrap();
            for &(_, rva) in &pending {
                let target_va = 0x14000_0000u64 + rva as u64;
                if existing.contains_key(&target_va) || seen_stub.contains_key(&target_va) {
                    continue;
                }
                match self.nt_table.get_tagged(target_va) {
                    Some((func, false)) => {
                        if fast_abi && !Self::addr_in_ranges(func as usize, &arena_ranges) {
                            seen_stub.insert(target_va, ());
                            need_stub_vas.push(target_va);
                            need_stub_bytes.push(Self::build_direct_hle_stub(func));
                        }
                    }
                    Some((func, true)) => {
                        seen_stub.insert(target_va, ());
                        need_stub_vas.push(target_va);
                        need_stub_bytes.push(Self::build_direct_stub(target_va, Some(func)));
                    }
                    None => {
                        seen_stub.insert(target_va, ());
                        need_stub_vas.push(target_va);
                        need_stub_bytes.push(Self::build_direct_stub(target_va, None));
                    }
                }
            }
        }
        if !need_stub_bytes.is_empty() {
            let slices: Vec<&[u8]> = need_stub_bytes.iter().map(|b| b.as_slice()).collect();
            match self.arena.emit_batch(&slices) {
                Ok(ptrs) => {
                    let mut stubs = self.direct_stubs.lock().unwrap();
                    for (tva, ptr) in need_stub_vas.into_iter().zip(ptrs.into_iter()) {
                        stubs.insert(tva, ptr as usize as u64);
                    }
                }
                Err(e) => {
                    eprintln!("[aot] direct-link stub emit_batch failed: {e}");
                    return;
                }
            }
        }

        let stubs = self.direct_stubs.lock().unwrap();
        let mut patches: Vec<(usize, u64)> = Vec::with_capacity(pending.len());
        let mut linked = 0usize;
        let mut eh_linked = 0usize;
        let mut stubbed = 0usize;
        for (slot_addr, rva) in pending {
            let target_va = 0x14000_0000u64 + rva as u64;
            match self.nt_table.get_tagged(target_va) {
                Some((func, false)) => {
                    if !fast_abi {
                        patches.push((slot_addr, func as usize as u64));
                        linked += 1;
                    } else if Self::addr_in_ranges(func as usize, &arena_ranges) {
                        patches.push((slot_addr, (func as usize + lower::FAST_ENTRY_OFF) as u64));
                        linked += 1;
                    } else if let Some(&dst) = stubs.get(&target_va) {
                        patches.push((slot_addr, dst));
                        stubbed += 1;
                    }
                }
                Some((_, true)) => {
                    if let Some(&dst) = stubs.get(&target_va) {
                        patches.push((slot_addr, dst));
                        eh_linked += 1;
                    }
                }
                None => {
                    if let Some(&dst) = stubs.get(&target_va) {
                        patches.push((slot_addr, dst));
                        stubbed += 1;
                    }
                }
            }
        }
        let unique_stubs = stubs.len();
        drop(stubs);
        let res = if live_pages {
            self.arena.patch_u64_pages(&patches)
        } else {
            self.arena.patch_u64_batch(&patches)
        };
        if let Err(e) = res {
            eprintln!("[aot] direct-link patch failed (live={live_pages}): {e}");
            return;
        }
        eprintln!("[aot] direct-link linked={linked} eh_direct={eh_linked} stubs={stubbed} unique_stubs={unique_stubs} live={live_pages} fast_abi={fast_abi}");
    }

    #[inline(always)]
    pub(crate) fn nt_fast_lookup(&self, target: u64) -> Option<(SeNtFn64, bool)> {
        if let Some(hit) = self.nt_table.get_tagged(target) {
            return Some(hit);
        }
        self.lookup_aot(target)
    }

    /// Execution-time lookup is cache-only, locked or not: there is no
    /// compile-on-miss path in this build at all. Compilation happens
    /// only in the precompile batches (w64_jit_init before guest entry,
    /// w64_jit_add_image at load time), never while guest code runs.
    fn lookup_aot(&self, target: u64) -> Option<(SeNtFn64, bool)> {
        if let Some(hit) = self.nt_table.get_tagged(target) {
            return Some(hit);
        }
        // HLE sentinel slots (runtime HLE_BASE 0xE5E30000, 0x10000
        // slots x 8 bytes, w64.h/w64_gen.h) are import calls the C
        // dispatch() handles; logging them as AOT misses is noise.
        if (0xE5E3_0000..0xE5E3_0000 + 0x8_0000).contains(&target) {
            return None;
        }
        if let CompileOutcome::Ok(hit) = self.compile_target_outcome(target) {
            let n = self.aot_miss_count.fetch_add(1, Ordering::Relaxed) + 1;
            if n <= 50 {
                eprintln!("[aot] compiled unharvested target=0x{target:x} miss#{n} (cached)");
            }
            return Some(hit);
        }
        let n = self.aot_miss_count.fetch_add(1, Ordering::Relaxed) + 1;
        if n <= 50 {
            eprintln!("[aot] MISS unharvested target=0x{target:x} miss#{n} (AOT-only, no JIT fallback)");
        }
        None
    }

    /// Compile/cache-hit every target in parallel; a bad speculative
    /// target is skipped and counted, never failing the batch. Bounded
    /// at 6 workers (Cranelift state per worker is the peak-RAM term;
    /// decode-only harvest closure may use more) in 256-target claims.
    fn compile_targets(&self, targets: &[u64]) -> BatchStats {
        let total = targets.len();
        self.aot_done.store(0, Ordering::Relaxed);
        self.aot_total.store(total as u64, Ordering::Relaxed);
        // Pre-warm shared ISA so first-use init never lands inside a
        // per-target panic catch.
        let _ = lower::host_isa();
        let next = AtomicUsize::new(0);
        let ok = AtomicUsize::new(0);
        let fail = AtomicUsize::new(0);
        let panics = AtomicUsize::new(0);
        let neg = AtomicUsize::new(0);
        let jobs = std::thread::available_parallelism().map(|n| n.get()).unwrap_or(4).clamp(1, 6);
        std::thread::scope(|scope| {
            for _ in 0..jobs {
                scope.spawn(|| loop {
                    let start = next.fetch_add(256, Ordering::Relaxed);
                    if start >= total { break; }
                    let chunk = &targets[start..(start + 256).min(total)];
                    for &t in chunk {
                        if self.nt_table.get_tagged(t).is_some() {
                            ok.fetch_add(1, Ordering::Relaxed);
                            continue;
                        }
                        match self.compile_target_outcome(t) {
                            CompileOutcome::Ok(_) => { ok.fetch_add(1, Ordering::Relaxed); }
                            CompileOutcome::Fail => { fail.fetch_add(1, Ordering::Relaxed); }
                            CompileOutcome::Panic => {
                                fail.fetch_add(1, Ordering::Relaxed);
                                panics.fetch_add(1, Ordering::Relaxed);
                            }
                            CompileOutcome::NegSkipped => {
                                fail.fetch_add(1, Ordering::Relaxed);
                                neg.fetch_add(1, Ordering::Relaxed);
                            }
                        }
                    }
                    let prev = self.aot_done.fetch_add(chunk.len() as u64, Ordering::Relaxed);
                    let done = prev + chunk.len() as u64;
                    if prev / 8192 != done / 8192 {
                        eprintln!("[aot] precompile {done}/{total}");
                    }
                });
            }
        });
        BatchStats {
            ok: ok.load(Ordering::Relaxed),
            fail: fail.load(Ordering::Relaxed),
            panics: panics.load(Ordering::Relaxed),
            neg_skipped: neg.load(Ordering::Relaxed),
        }
    }

    /// Precompile every harvested target of all loaded images, then
    /// lock: gameplay runs pure AOT, misses trap/log by name.
    fn precompile_all_and_lock(&self) {
        let mut targets: Vec<u64> = Vec::new();
        {
            let imgs = self.images.read().unwrap();
            for pe in imgs.iter() {
                targets.extend(pe.harvest_targets());
            }
        }
        targets.sort_unstable();
        targets.dedup();
        let total = targets.len();
        let cached = self.cache_loaded_count.load(Ordering::Relaxed);
        eprintln!("[aot] aot=on-device-v3 aot-harvest-v2 aot-compile-v3 precompile start targets={total} cache_loaded={cached} cache=v{} (logical+CHAININFO+entry/runtime-entry+exports/TLS+direct-closure+jump-tables+blind-RVA-runs+EH/FH3/FH4/SEH+setjmp-resume+leaves/padding+vtable/RTTI/data/TLS-ptrs+reloc+loadcfg/CFG/longjmp+CRT-arrays-via-ptrs+exec-sections+mid-function; AOT-only aot-only=1, no env toggle, no compile-on-miss, no JIT during gameplay)", cache::CACHE_VERSION);
        let st = self.compile_targets(&targets);
        let mod_va = SEKIRO_MOD_ARCHIVE_VA.load(Ordering::Acquire);
        if mod_va != 0 {
            if let Some((orig_fn, orig_eh)) = self.nt_table.get_tagged(mod_va) {
                SEKIRO_MOD_ORIG_FN.store(orig_fn as usize as u64, Ordering::Release);
                SEKIRO_MOD_ORIG_EH.store(orig_eh, Ordering::Release);
                self.nt_table.insert_tagged(mod_va, se_hle_sekiro_archive_hook, false);
                eprintln!("[mod] Sekiro archive hook active at 0x{:x} (cache=v{})", mod_va, cache::CACHE_VERSION);
            } else {
                eprintln!("[mod] WARNING: Sekiro archive target 0x{:x} not compiled; hook skipped", mod_va);
            }
        }
        self.link_direct_calls();
        self.aot_locked.store(true, Ordering::Release);
        eprintln!("[aot] precompile done ok={} fail={} panics={} neg_skipped={} total={total} locked=1 (aot-compile-v3 per-target isolation)", st.ok, st.fail, st.panics, st.neg_skipped);
        let (caps, tso, lrcpc, ldapr) = lower::cpu_perf_v2_stats();
        eprintln!("[cpu] cpu-perf-v2 caps=c{caps} tso=t{tso} lrcpc={} ldar->ldapr={ldapr} (in-memory rewrite; 0 with lrcpc=1 means it did not match Cranelift output)", lrcpc as u32);
    }

    fn log_fail(&self, kind: &str, target: u64, err: &str) {
        if self.fail_logged.fetch_add(1, Ordering::Relaxed) < 50 {
            eprintln!("[aot] {kind} target=0x{target:x} err={err}");
        }
    }

    fn record_failed(&self, cacheable: bool, target: u64, reason: u32) {
        if cacheable {
            if let Ok(g) = self.cache.read() {
                if let Some(ref dc) = *g {
                    dc.record_failed(target, reason);
                }
            }
        }
    }

    fn compile_target_outcome(&self, target: u64) -> CompileOutcome {
        if let Some(hit) = self.nt_table.get_tagged(target) {
            return CompileOutcome::Ok(hit);
        }
        let imgs = self.images.read().unwrap();
        let Some(pe) = imgs.iter().find(|p| p.contains_code(target)) else {
            return CompileOutcome::Fail;
        };
        let has_eh = pe.is_eh_entry(target);
        let cacheable = pe.cacheable;
        if cacheable {
            if let Ok(g) = self.cache.read() {
                if g.as_ref().map(|dc| dc.is_failed(target)).unwrap_or(false) {
                    return CompileOutcome::NegSkipped;
                }
            }
        }

        // aot-compile-v3: isolate exactly the pure decode+lower step.
        // Harvested targets are untrusted (blind RVA false positives);
        // a panic there is a counted fail, never an abort (CI111).
        // Cache/arena/table infrastructure below stays outside the
        // catch so a poisoned lock remains fatal, not a silent cascade.
        // A reader panic does not poison the images RwLock.
        let step = guard::catch(|| {
            let decoded = decoder::decode_function(pe, target, 0)
                .map_err(|e| (FAIL_DECODE, e))?;
            lower::compile_function(&decoded, 0, true)
                .map_err(|e| (FAIL_COMPILE, e))
        });
        let compiled = match step {
            Ok(Ok(c)) => c,
            Ok(Err((reason, e))) => {
                self.log_fail(if reason == FAIL_DECODE { "decode_err" } else { "compile_err" }, target, &e);
                drop(imgs);
                self.record_failed(cacheable, target, reason);
                return CompileOutcome::Fail;
            }
            Err(e) => {
                self.log_fail("compile_panic", target, &e);
                drop(imgs);
                self.record_failed(cacheable, target, FAIL_PANIC);
                return CompileOutcome::Panic;
            }
        };
        drop(imgs);

        // Validate before appending: a record the loader would break
        // on (bad relocs / size limits) must never reach the file and
        // truncate every later record on next open.
        if compiled.bytes.is_empty()
            || compiled.bytes.len() > 4 * 1024 * 1024
            || compiled.relocs.len() > 65536
            || compiled.direct_calls.len() > 65536
        {
            self.log_fail("reloc_err", target, "record size limits");
            self.record_failed(cacheable, target, FAIL_RELOC);
            return CompileOutcome::Fail;
        }
        let mut patched = compiled.bytes.clone();
        if let Err(e) = lower::patch_relocs_ex(&mut patched, &compiled.relocs, &compiled.direct_calls) {
            self.log_fail("reloc_err", target, &e);
            self.record_failed(cacheable, target, FAIL_RELOC);
            return CompileOutcome::Fail;
        }

        // Persist unpatched template bytes + relocs + direct_calls. Only the main
        // image: the cache file is keyed by its hash+size, so a guest
        // DLL record there could go stale when only the DLL changes.
        if cacheable { if let Ok(cache_guard) = self.cache.read() {
            if let Some(ref dc) = *cache_guard {
                let flags = if has_eh { FLAG_EH } else { 0 };
                dc.append(target, flags, &compiled);
            }
        } }

        // If AOT is already locked (runtime miss or post-init DLL), patch direct_calls
        // into `patched` in RAM before emit_live so no live page ever toggles RW.
        let locked_now = self.aot_locked.load(Ordering::Acquire) && !self.defer_direct_link.load(Ordering::Acquire);
        if locked_now && !compiled.direct_calls.is_empty() {
            for &(off, rva) in &compiled.direct_calls {
                let pos = off as usize;
                if pos + 8 > patched.len() {
                    self.log_fail("reloc_err", target, "direct_call offset out of range");
                    return CompileOutcome::Fail;
                }
                let tva = 0x14000_0000u64 + rva as u64;
                match self.resolve_direct_target(tva) {
                    Ok((dst, _)) => patched[pos..pos + 8].copy_from_slice(&dst.to_le_bytes()),
                    Err(e) => {
                        self.log_fail("direct_link_err", tva, &e);
                        return CompileOutcome::Fail;
                    }
                }
            }
        }

        // Concurrent-safe W^X emit: never toggles PROT_EXEC off any page with live code.
        // Arena failure is transient/infrastructure: not negative-cached.
        let ptr = match self.arena.emit_live(&patched) {
            Ok(p) => p,
            Err(e) => {
                self.log_fail("arena_err", target, &e);
                return CompileOutcome::Fail;
            }
        };

        if !locked_now && !compiled.direct_calls.is_empty() {
            let base = ptr as usize;
            let mut g = self.pending_direct_calls.lock().unwrap();
            for &(off, rva) in &compiled.direct_calls {
                g.push((base + off as usize, rva));
            }
        }

        let func: SeNtFn64 = unsafe { core::mem::transmute(ptr) };
        let fast_abi = cfg!(target_arch = "aarch64") && lower::fast_call_abi_enabled();
        self.nt_table.insert_tagged_ex(target, func, has_eh, fast_abi);
        self.compiled_count.fetch_add(1, Ordering::Relaxed);
        CompileOutcome::Ok((func, has_eh))
    }
}

static ENGINE: OnceLock<JitEngine> = OnceLock::new();
static ENGINE_PTR: std::sync::atomic::AtomicPtr<JitEngine> =
    std::sync::atomic::AtomicPtr::new(core::ptr::null_mut());

fn engine() -> &'static JitEngine {
    let eng = ENGINE.get_or_init(JitEngine::new);
    if ENGINE_PTR.load(std::sync::atomic::Ordering::Relaxed).is_null() {
        ENGINE_PTR.store(
            eng as *const JitEngine as *mut JitEngine,
            std::sync::atomic::Ordering::Release,
        );
    }
    eng
}

pub(crate) fn nt_table_slots_ptr() -> usize {
    engine().nt_table.slots_ptr() as usize
}

pub(crate) fn nt_table_probe_depth(target: u64) -> i32 {
    engine().nt_table.probe_depth(target)
}

#[inline(always)]
pub(crate) fn nt_fast_lookup_global(entry: u64) -> Option<(SeNtFn64, bool)> {
    let p = ENGINE_PTR.load(std::sync::atomic::Ordering::Relaxed);
    if !p.is_null() {
        unsafe { (*p).nt_fast_lookup(entry) }
    } else {
        engine().nt_fast_lookup(entry)
    }
}

// ============================================================================
// Clean-room C ABI (`runtime/src/w64_jit.h`)
// ============================================================================

#[no_mangle]
pub unsafe extern "C" fn w64_jit_lookup_host_pc(host_pc: usize, off_out: *mut usize) -> u64 {
    if let Some(eng) = ENGINE.get() {
        let (va, off) = eng.nt_table.lookup_host_pc(host_pc);
        if !off_out.is_null() {
            *off_out = off;
        }
        return va;
    }
    0
}

#[no_mangle]
pub unsafe extern "C" fn w64_jit_set_eh_hook(eh_call_fn: *mut c_void) {
    memory::EH_CALL_HOOK.store(eh_call_fn, Ordering::Release);
}

static CLEAN_PE_SHA16: std::sync::Mutex<Option<String>> = std::sync::Mutex::new(None);

fn compute_pe_sha16(pe_slice: &[u8]) -> String {
    let mut hash_slice = pe_slice;
    if pe_slice.len() >= 0x40 {
        let pe_off = u32::from_le_bytes([pe_slice[0x3c], pe_slice[0x3d], pe_slice[0x3e], pe_slice[0x3f]]) as usize;
        if pe_off + 24 <= pe_slice.len() {
            let nsecs = u16::from_le_bytes([pe_slice[pe_off + 6], pe_slice[pe_off + 7]]) as usize;
            let opt_sz = u16::from_le_bytes([pe_slice[pe_off + 20], pe_slice[pe_off + 21]]) as usize;
            let sec_base = pe_off + 24 + opt_sz;
            for i in 0..nsecs {
                let so = sec_base + i * 40;
                if so + 40 > pe_slice.len() { break; }
                let ch = u32::from_le_bytes([pe_slice[so + 36], pe_slice[so + 37], pe_slice[so + 38], pe_slice[so + 39]]);
                if (ch & 0x2000_0000) != 0 {
                    let vs = u32::from_le_bytes([pe_slice[so + 8], pe_slice[so + 9], pe_slice[so + 10], pe_slice[so + 11]]) as usize;
                    let va = u32::from_le_bytes([pe_slice[so + 12], pe_slice[so + 13], pe_slice[so + 14], pe_slice[so + 15]]) as usize;
                    let end = va.saturating_add(vs).min(pe_slice.len());
                    if end > va {
                        hash_slice = &pe_slice[va..end];
                        break;
                    }
                }
            }
        }
    }
    sha256::sha256_hex_prefix(hash_slice, 8)
}

#[no_mangle]
pub unsafe extern "C" fn w64_jit_prepare_hash(image_bytes: *const u8, image_size: usize) {
    if image_bytes.is_null() || image_size == 0 { return; }
    let pe_slice = std::slice::from_raw_parts(image_bytes, image_size);
    let h = compute_pe_sha16(pe_slice);
    if let Ok(mut g) = CLEAN_PE_SHA16.lock() {
        *g = Some(h);
    }
}

extern "C" fn se_hle_memcpy(c: *mut SeCpu) -> i32 {
    unsafe {
        let cpu = &mut *c;
        let dst = cpu.r[1]; // RCX
        let src = cpu.r[2]; // RDX
        let len = cpu.r[8] as usize; // R8
        if len != 0 && dst != src {
            core::ptr::copy(src as *const u8, dst as *mut u8, len);
        }
        cpu.r[0] = dst; // RAX = dst
        let rsp = cpu.r[4];
        cpu.rip = core::ptr::read_unaligned(rsp as *const u64);
        cpu.r[4] = rsp.wrapping_add(8);
        crate::cpu::SE_OK
    }
}

extern "C" fn se_hle_memset(c: *mut SeCpu) -> i32 {
    unsafe {
        let cpu = &mut *c;
        let dst = cpu.r[1]; // RCX
        let val = (cpu.r[2] & 0xFF) as u8; // DL
        let len = cpu.r[8] as usize; // R8
        if len != 0 {
            core::ptr::write_bytes(dst as *mut u8, val, len);
        }
        cpu.r[0] = dst; // RAX = dst
        let rsp = cpu.r[4];
        cpu.rip = core::ptr::read_unaligned(rsp as *const u64);
        cpu.r[4] = rsp.wrapping_add(8);
        crate::cpu::SE_OK
    }
}

extern "C" {
    fn memcmp(s1: *const u8, s2: *const u8, n: usize) -> i32;
}

// Perf #60: Verified Sekiro 1.06 native ARM64 CRT & Math HLE hooks (zero AOT cache rebuild).
extern "C" fn se_hle_memcmp(c: *mut SeCpu) -> i32 {
    unsafe {
        let cpu = &mut *c;
        let s1 = cpu.r[1] as *const u8; // RCX
        let s2 = cpu.r[2] as *const u8; // RDX
        let len = cpu.r[8] as usize;    // R8
        let res = if len == 0 || s1 == s2 {
            0i32
        } else {
            memcmp(s1, s2, len)
        };
        cpu.r[0] = (res as i64) as u64;
        let rsp = cpu.r[4];
        cpu.rip = core::ptr::read_unaligned(rsp as *const u64);
        cpu.r[4] = rsp.wrapping_add(8);
        crate::cpu::SE_OK
    }
}

#[inline]
unsafe fn hle_ret_f32(cpu: &mut SeCpu, val: f32) -> i32 {
    cpu.xmm[0] = [0u8; 16];
    cpu.xmm[0][0..4].copy_from_slice(&val.to_le_bytes());
    let rsp = cpu.r[4];
    cpu.rip = core::ptr::read_unaligned(rsp as *const u64);
    cpu.r[4] = rsp.wrapping_add(8);
    crate::cpu::SE_OK
}

#[inline]
unsafe fn hle_ret_f64(cpu: &mut SeCpu, val: f64) -> i32 {
    cpu.xmm[0] = [0u8; 16];
    cpu.xmm[0][0..8].copy_from_slice(&val.to_le_bytes());
    let rsp = cpu.r[4];
    cpu.rip = core::ptr::read_unaligned(rsp as *const u64);
    cpu.r[4] = rsp.wrapping_add(8);
    crate::cpu::SE_OK
}

extern "C" fn se_hle_acosf(c: *mut SeCpu) -> i32 {
    unsafe {
        let cpu = &mut *c;
        let x = f32::from_le_bytes([cpu.xmm[0][0], cpu.xmm[0][1], cpu.xmm[0][2], cpu.xmm[0][3]]);
        hle_ret_f32(cpu, x.acos())
    }
}

extern "C" fn se_hle_fmodf(c: *mut SeCpu) -> i32 {
    unsafe {
        let cpu = &mut *c;
        let x = f32::from_le_bytes([cpu.xmm[0][0], cpu.xmm[0][1], cpu.xmm[0][2], cpu.xmm[0][3]]);
        let y = f32::from_le_bytes([cpu.xmm[1][0], cpu.xmm[1][1], cpu.xmm[1][2], cpu.xmm[1][3]]);
        hle_ret_f32(cpu, x % y)
    }
}

extern "C" fn se_hle_acos(c: *mut SeCpu) -> i32 {
    unsafe {
        let cpu = &mut *c;
        let mut b = [0u8; 8];
        b.copy_from_slice(&cpu.xmm[0][0..8]);
        hle_ret_f64(cpu, f64::from_le_bytes(b).acos())
    }
}

extern "C" fn se_hle_asin(c: *mut SeCpu) -> i32 {
    unsafe {
        let cpu = &mut *c;
        let mut b = [0u8; 8];
        b.copy_from_slice(&cpu.xmm[0][0..8]);
        hle_ret_f64(cpu, f64::from_le_bytes(b).asin())
    }
}

extern "C" fn se_hle_fmod(c: *mut SeCpu) -> i32 {
    unsafe {
        let cpu = &mut *c;
        let mut bx = [0u8; 8];
        let mut by = [0u8; 8];
        bx.copy_from_slice(&cpu.xmm[0][0..8]);
        by.copy_from_slice(&cpu.xmm[1][0..8]);
        hle_ret_f64(cpu, f64::from_le_bytes(bx) % f64::from_le_bytes(by))
    }
}


// Perf #48: Verified Sekiro GXScene runtime true-OFF switch hook.
// Captures GXScene* directly from RCX on Sekiro's own get_ssr1 (0x142680) and
// get_sun_shd (0x1426e0) leaf getters and clears all user-disabled non-water
// GXScene 1-byte switches in RAM (+0x10FE2..+0x10FFA), surviving area loads
// and death screens (including optional Water ripples/physics when toggled OFF).
static SEKIRO_GX_MASK: OnceLock<u32> = OnceLock::new();
static SEKIRO_GX_LOGGED: AtomicBool = AtomicBool::new(false);

#[inline]
fn sekiro_gx_off_mask() -> u32 {
    *SEKIRO_GX_MASK.get_or_init(|| {
        // When Custom graphics preset is active, drive RAM switches directly from
        // the 13 Custom graphics sliders (W64_CUSTOM_GFX: 0 = true OFF, 1..3 = ON).
        // cv[10] (Water) is strictly ignored so Water ripples/physics are never touched.
        let preset = std::env::var("W64_GFX_PRESET").unwrap_or_default();
        if preset == "low" {
            // Performance (Low) preset: match Custom (all 0) GXScene RAM off mask
            // (Water rendering itself stays playable because 0xf7dac0 is never patched).
            return 0x3ff;
        }
        if preset == "custom" {
            if let Ok(cgfx) = std::env::var("W64_CUSTOM_GFX") {
                let cv: Vec<i32> = cgfx
                    .split(',')
                    .filter_map(|s| s.trim().parse::<i32>().ok())
                    .collect();
                if cv.len() == 13 {
                    let mut m = 0u32;
                    if cv[2]  == 0 { m |= 1 << 0; } // SSAO (+0x10FE2) + AO Fields (+0x10FF8)
                    if cv[4]  == 0 { m |= 1 << 1; } // Motion Blur (+0x10FE3)
                    if cv[1]  == 0 { m |= 1 << 2; } // Anti-Aliasing (+0x10FE4)
                    if cv[5]  == 0 { m |= 1 << 3; } // Sun/Static/Above/Light Shadows (+0x10FE6..8, +0x10FEA)
                    if cv[6]  == 0 { m |= 1 << 4; } // Dynamic Lights (+0x10FE9) + Light Shadows (+0x10FEA)
                    if cv[3]  == 0 { m |= 1 << 5; } // Lens Effects (+0x10FEC, +0x10FED)
                    if cv[12] == 0 { m |= 1 << 6; } // Light Scatter (+0x10FEF)
                    if cv[9]  == 0 { m |= 1 << 7; } // SSR (+0x10FF0) + Env Refl (+0x10FF9) + Wet (+0x10FFA)
                    if cv[11] == 0 { m |= 1 << 8; } // Skin Shading (+0x10FF1) + Wet (+0x10FFA)
                    if cv[10] == 0 { m |= 1 << 9; } // Water Ripples (+0x10FF2, +0x10FF3) + Water Physics (+0x10FF7)
                    return m;
                }
            }
        }
        let eq1 = |k: &str| std::env::var(k).map(|v| v == "1").unwrap_or(false);
        let eq0 = |k: &str| std::env::var(k).map(|v| v == "0").unwrap_or(false);
        let aa_off = std::env::var("W64_AA_MODE")
            .or_else(|_| std::env::var("W64_AA"))
            .map(|v| v == "off")
            .unwrap_or(false);
        let mut m = 0u32;
        if eq1("W64_GFX_AO_OFF")     { m |= 1 << 0; } // SSAO (+0x10FE2) + AO Fields (+0x10FF8)
        if eq0("W64_MOTION_BLUR")    { m |= 1 << 1; } // Motion Blur (+0x10FE3)
        if aa_off                    { m |= 1 << 2; } // Anti-Aliasing (+0x10FE4)
        if eq1("W64_GFX_SHADOW_LOW") { m |= 1 << 3; } // Sun/Static/Above/Light Shadows (+0x10FE6..8, +0x10FEA)
        if eq1("W64_GFX_LIGHT_LOW")  { m |= 1 << 4; } // Dynamic Lights (+0x10FE9) + Light Shadows (+0x10FEA)
        if eq0("W64_DOF")            { m |= 1 << 5; } // Lens Effects (+0x10FEC, +0x10FED)
        if eq1("W64_GFX_VOL_OFF")    { m |= 1 << 6; } // Light Scatter (+0x10FEF)
        if eq1("W64_GFX_SSR_OFF")    { m |= 1 << 7; } // SSR (+0x10FF0) + Env Refl (+0x10FF9) + Wet (+0x10FFA)
        if eq1("W64_GFX_SHADE_LOW")  { m |= 1 << 8; } // Skin Shading (+0x10FF1) + Wet (+0x10FFA)
        if eq1("W64_GFX_WATER_LOW")  { m |= 1 << 9; } // Water Ripples (+0x10FF2, +0x10FF3) + Water Physics (+0x10FF7)
        m
    })
}

#[inline]
unsafe fn sekiro_gx_apply_scene_flags(scene: u64) {
    if scene < 0x10000 || scene >= 0x0000_8000_0000_0000 {
        return;
    }
    let m = sekiro_gx_off_mask();
    if m == 0 {
        return;
    }
    let clr = |off: u64| {
        let p = (scene + off) as *mut u8;
        if core::ptr::read_volatile(p) != 0 {
            core::ptr::write_volatile(p, 0);
        }
    };
    if (m & (1 << 0)) != 0 { clr(0x10fe2); clr(0x10ff8); }
    if (m & (1 << 1)) != 0 { clr(0x10fe3); }
    if (m & (1 << 2)) != 0 { clr(0x10fe4); }
    if (m & (1 << 3)) != 0 { clr(0x10fe6); clr(0x10fe7); clr(0x10fe8); clr(0x10fea); }
    if (m & (1 << 4)) != 0 { clr(0x10fe9); clr(0x10fea); }
    if (m & (1 << 5)) != 0 { clr(0x10fec); clr(0x10fed); }
    if (m & (1 << 6)) != 0 { clr(0x10fef); }
    if (m & (1 << 7)) != 0 { clr(0x10ff0); clr(0x10ff9); clr(0x10ffa); }
    if (m & (1 << 8)) != 0 { clr(0x10ff1); clr(0x10ffa); }
    if (m & (1 << 9)) != 0 { clr(0x10ff2); clr(0x10ff3); clr(0x10ff7); }
    if !SEKIRO_GX_LOGGED.swap(true, Ordering::Relaxed) {
        eprintln!(
            "[sekiro] gx-scene-off active scene=0x{:x} mask=0x{:x} (ao={} mb={} aa={} shd={} lgt={} lens={} vol={} ssr={} sss={} wat={})",
            scene, m,
            (m >> 0) & 1, (m >> 1) & 1, (m >> 2) & 1,
            (m >> 3) & 1, (m >> 4) & 1, (m >> 5) & 1,
            (m >> 6) & 1, (m >> 7) & 1, (m >> 8) & 1, (m >> 9) & 1,
        );
    }
}

extern "C" fn se_hle_gx_get_ssr1(c: *mut SeCpu) -> i32 {
    unsafe {
        let cpu = &mut *c;
        let scene = cpu.r[1]; // RCX = GXScene*
        sekiro_gx_apply_scene_flags(scene);
        let mut al = 0u8;
        if scene >= 0x10000 && scene < 0x0000_8000_0000_0000 {
            if core::ptr::read_volatile((scene + 0x10ff0) as *const u8) != 0 {
                let sub = core::ptr::read_volatile((scene + 0x10e48) as *const u64);
                if sub >= 0x10000 && sub < 0x0000_8000_0000_0000
                    && core::ptr::read_volatile((sub + 0x1c) as *const u8) != 0
                    && core::ptr::read_volatile((sub + 0x6c) as *const u8) != 0
                {
                    al = 1;
                }
            }
        }
        cpu.r[0] = al as u64;
        let rsp = cpu.r[4];
        cpu.rip = core::ptr::read_unaligned(rsp as *const u64);
        cpu.r[4] = rsp.wrapping_add(8);
        crate::cpu::SE_OK
    }
}

extern "C" fn se_hle_gx_get_sun_shd(c: *mut SeCpu) -> i32 {
    unsafe {
        let cpu = &mut *c;
        let scene = cpu.r[1]; // RCX = GXScene*
        sekiro_gx_apply_scene_flags(scene);
        let mut global_on = 1u8;
        let gx_sys = core::ptr::read_volatile((0x14000_0000u64 + 0x3f3b490u64) as *const u64);
        if gx_sys >= 0x10000 && gx_sys < 0x0000_8000_0000_0000 {
            let cfg = core::ptr::read_volatile((gx_sys + 0x12620) as *const u64);
            if cfg >= 0x10000 && cfg < 0x0000_8000_0000_0000 {
                global_on = core::ptr::read_volatile((cfg + 0x30) as *const u8);
            }
        }
        let scene_on = if scene >= 0x10000 && scene < 0x0000_8000_0000_0000 {
            core::ptr::read_volatile((scene + 0x10fe6) as *const u8)
        } else {
            0
        };
        cpu.r[0] = if global_on != 0 && scene_on != 0 { 1 } else { 0 };
        let rsp = cpu.r[4];
        cpu.rip = core::ptr::read_unaligned(rsp as *const u64);
        cpu.r[4] = rsp.wrapping_add(8);
        crate::cpu::SE_OK
    }
}

// modloader-v1: Native Sekiro VirtualToArchivePath hook (zero cache bump).
// Scans Sekiro.exe for ModEngine's verified 14-byte archive function AOB only
// when W64_MOD_DIRS is non-empty, wraps the compiled ARM64 target before
// link_direct_calls(), and lets w64_mod_check_archive_path rewrite matched
// data0:/gamedata:/game_ prefixes to .///// in-place.
extern "C" {
    fn w64_mod_check_archive_path(s: *mut u16, len: u64, cap: u64) -> i32;
}
static SEKIRO_MOD_ARCHIVE_VA: AtomicU64 = AtomicU64::new(0);
static SEKIRO_MOD_ORIG_FN: AtomicU64 = AtomicU64::new(0);
static SEKIRO_MOD_ORIG_EH: AtomicBool = AtomicBool::new(false);

extern "C" fn se_hle_sekiro_archive_hook(c: *mut SeCpu) -> i32 {
    unsafe {
        let orig_bits = SEKIRO_MOD_ORIG_FN.load(Ordering::Acquire);
        if orig_bits == 0 || c.is_null() {
            return crate::cpu::SE_TARGET;
        }
        let orig_fn: SeNtFn64 = core::mem::transmute(orig_bits as usize);
        let orig_eh = SEKIRO_MOD_ORIG_EH.load(Ordering::Acquire);
        let va = SEKIRO_MOD_ARCHIVE_VA.load(Ordering::Acquire);
        let mut rc = memory::invoke_jit(c, va, orig_fn, orig_eh);
        if rc == SE_TAIL_PENDING && (*c).error == SE_OK {
            let eng = engine();
            while rc == SE_TAIL_PENDING && (*c).error == SE_OK {
                let target = (*c).rip;
                let Some((f2, eh2)) = eng.nt_fast_lookup(target) else {
                    if let Some(disp) = (*c).dispatch {
                        return disp(c, target);
                    }
                    (*c).rip = target;
                    (*c).error = SE_TARGET;
                    return SE_TARGET;
                };
                rc = memory::invoke_jit(c, target, f2, eh2);
            }
        }
        if rc == SE_OK {
            let res = (*c).r[0];
            if res >= 0x10000 && res < 0x0000_8000_0000_0000 {
                // SekiroString { void *breaking; DLString { wchar_t *string; void *unk; u64 len; u64 cap; } }
                let str_ptr = core::ptr::read_unaligned((res + 8) as *const u64);
                let slen = core::ptr::read_unaligned((res + 24) as *const u64);
                let scap = core::ptr::read_unaligned((res + 32) as *const u64);
                if str_ptr >= 0x10000 && str_ptr < 0x0000_8000_0000_0000 && scap > 7 && slen >= 6 {
                    let _ = w64_mod_check_archive_path(str_ptr as *mut u16, slen, scap);
                }
            }
        }
        rc
    }
}

#[no_mangle]
pub unsafe extern "C" fn w64_jit_init(
    image_base: u64,
    image_bytes: *const u8,
    image_size: usize,
    cache_dir: *const c_char,
    runtime_entry: u64,
) -> i32 {
    if image_bytes.is_null() || image_size == 0 {
        return -1;
    }
    let eng = engine();
    let mut pe = MappedPe::from_memory(image_base, image_bytes, image_size);
    pe.runtime_entry_va = runtime_entry;
    pe.cacheable = true;
    let pe_slice = core::slice::from_raw_parts(image_bytes, image_size);
    /* Hash the first executable (.text) section only so runtime IAT patching with
     * host ASLR data-import addresses never invalidates the persistent disk cache. */
    let pe_sha16 = CLEAN_PE_SHA16
        .lock()
        .ok()
        .and_then(|mut g| g.take())
        .unwrap_or_else(|| compute_pe_sha16(pe_slice));

    eng.nt_table.clear();
    let cache_dir_str = if !cache_dir.is_null() {
        CStr::from_ptr(cache_dir).to_str().unwrap_or("")
    } else {
        ""
    };
    let (dc, loaded, pending_dc) = DiskCache::open_and_load(
        cache_dir_str,
        &pe_sha16,
        image_size as u64,
        &eng.arena,
        &eng.nt_table,
    );
    let has_dll_dc = pending_dc.iter().any(|&(_, rva)| rva >= 0x4000_0000);
    eng.dll_cache_has_direct_links.store(has_dll_dc, Ordering::Release);
    if !pending_dc.is_empty() {
        eng.pending_direct_calls.lock().unwrap().extend(pending_dc);
    }
    eng.cache_loaded_count.store(loaded as u64, Ordering::Relaxed);
    *eng.cache.write().unwrap() = dc;
    if image_base == 0x140000000 {
        // Perf #49: Evict dynamic [gfx-patch] functions from the loaded disk cache so
        // precompile_all_and_lock() always recompiles them (<5ms) from this launch's
        // live patched .text (fixes stale cache when toggling Far Detail / Grass / Cloth / etc.).
        const PATCHABLE_RVAS: &[u64] = &[
            0x1aa91c,
            0x205bf0, 0x274670, 0x27fb00, 0x37abd0, 0x37ae40,
            0xf7d920, 0xf7d950, 0xf7d9b0, 0xf7d9f0, 0xf7da00,
            0xf7da50, 0xf7da60, 0xf7da80, 0xf7dae0, 0xf80720, 0xf807b0,
            0xf8c5a0, 0xfa8160, 0xfabe00, 0xfb1a80,
            0x1046d10,
        ];
        let mut evicted = 0usize;
        for &rva in PATCHABLE_RVAS {
            let va = image_base + rva;
            if eng.nt_table.invalidate(va) { evicted += 1; }
            for &(lo, hi) in &pe.logical {
                if lo <= va && va < hi {
                    if eng.nt_table.invalidate(lo) { evicted += 1; }
                    break;
                }
            }
            for &(lo, hi) in &pe.pdata {
                if lo <= va && va < hi {
                    if eng.nt_table.invalidate(lo) { evicted += 1; }
                    break;
                }
            }
        }
        if evicted > 0 {
            eprintln!("[aot] evicted {} dynamic gfx-patch functions for fresh compile", evicted);
        }
        let off_memcpy = 0x237a230usize;
        if off_memcpy + 8 <= image_size
            && &pe_slice[off_memcpy..off_memcpy + 8] == &[0x4c, 0x8b, 0xd9, 0x4c, 0x8b, 0xd2, 0x49, 0x83]
        {
            eng.nt_table.insert_tagged(image_base + off_memcpy as u64, se_hle_memcpy, false);
            eprintln!("[jit] HLE native ARM64 memcpy/memmove installed at 0x{:x}", image_base + off_memcpy as u64);
        }
        let off_memset = 0x237a000usize;
        if off_memset + 8 <= image_size
            && &pe_slice[off_memset..off_memset + 8] == &[0x4c, 0x8b, 0xd9, 0x0f, 0xb6, 0xd2, 0x49, 0xb9]
        {
            eng.nt_table.insert_tagged(image_base + off_memset as u64, se_hle_memset, false);
            eprintln!("[jit] HLE native ARM64 memset installed at 0x{:x}", image_base + off_memset as u64);
        }
        let hle_math_on = std::env::var("W64_HLE_MATH").map(|v| v != "0").unwrap_or(true);
        if hle_math_on {
            let extra_hle: &[(&str, usize, [u8; 8], crate::cpu::SeNtFn64)] = &[
                ("memcmp", 0x237ae30, [0x48, 0x2b, 0xd1, 0x49, 0x83, 0xf8, 0x08, 0x72], se_hle_memcmp),
                ("acosf",  0x238522c, [0x48, 0x83, 0xec, 0x68, 0x83, 0x64, 0x24, 0x70], se_hle_acosf),
                ("fmodf",  0x2391cf4, [0xf3, 0x0f, 0x11, 0x44, 0x24, 0x08, 0x48, 0x83], se_hle_fmodf),
                ("acos",   0x23a2940, [0x48, 0x83, 0xec, 0x68, 0x48, 0xb8, 0x00, 0x00], se_hle_acos),
                ("asin",   0x23a2c00, [0x48, 0x83, 0xec, 0x68, 0x48, 0xb8, 0x00, 0x00], se_hle_asin),
                ("fmod",   0x23a38c8, [0x48, 0x8b, 0xc4, 0xf2, 0x0f, 0x11, 0x40, 0x08], se_hle_fmod),
            ];
            let mut installed = 0usize;
            for &(name, off, sig, func) in extra_hle {
                if off + 8 <= image_size && pe_slice[off..off + 8] == sig {
                    eng.nt_table.insert_tagged(image_base + off as u64, func, false);
                    installed += 1;
                    eprintln!("[perf60] HLE native ARM64 {} installed at 0x{:x}", name, image_base + off as u64);
                }
            }
            if installed > 0 {
                eprintln!("[perf60] installed {}/{} native ARM64 CRT/Math HLE hooks (cache=v{})", installed, extra_hle.len(), cache::CACHE_VERSION);
            }
        }
        let off_gx_ssr1 = 0x142680usize;
        if off_gx_ssr1 + 8 <= image_size
            && &pe_slice[off_gx_ssr1..off_gx_ssr1 + 8] == &[0x80, 0xb9, 0xf0, 0x0f, 0x01, 0x00, 0x00, 0x74]
        {
            eng.nt_table.insert_tagged(image_base + off_gx_ssr1 as u64, se_hle_gx_get_ssr1, false);
            eprintln!("[jit] HLE Sekiro GXScene hook (get_ssr1) installed at 0x{:x}", image_base + off_gx_ssr1 as u64);
        }
        let off_gx_sun = 0x1426e0usize;
        if off_gx_sun + 8 <= image_size
            && &pe_slice[off_gx_sun..off_gx_sun + 8] == &[0x48, 0x8b, 0x05, 0xa9, 0x8d, 0xdf, 0x03, 0x48]
        {
            eng.nt_table.insert_tagged(image_base + off_gx_sun as u64, se_hle_gx_get_sun_shd, false);
            eprintln!("[jit] HLE Sekiro GXScene hook (get_sun_shd) installed at 0x{:x}", image_base + off_gx_sun as u64);
        }
        SEKIRO_MOD_ARCHIVE_VA.store(0, Ordering::Release);
        SEKIRO_MOD_ORIG_FN.store(0, Ordering::Release);
        let mod_disabled = std::env::var("W64_MOD_DISABLE").map(|v| v != "0" && !v.is_empty()).unwrap_or(false);
        let mod_dirs_on = std::env::var("W64_MOD_DIRS").map(|v| !v.trim().is_empty()).unwrap_or(false);
        if mod_dirs_on && !mod_disabled {
            const ARCHIVE_AOB: [u8; 14] = [
                0x40, 0x55, 0x56, 0x41, 0x54, 0x41, 0x55,
                0x48, 0x83, 0xec, 0x28, 0x4d, 0x8b, 0xe0,
            ];
            if let Some(pos) = pe_slice.windows(ARCHIVE_AOB.len()).position(|w| w == ARCHIVE_AOB) {
                let va = image_base + pos as u64;
                SEKIRO_MOD_ARCHIVE_VA.store(va, Ordering::Release);
                eprintln!("[mod] AOB matched Sekiro archive function at 0x{:x} (rva=0x{:x})", va, pos);
            } else {
                eprintln!("[mod] WARNING: Sekiro archive function AOB not found; loose overrides will use CreateFileW only");
            }
        }
    }
    {
        let mut imgs = eng.images.write().unwrap();
        imgs.clear();
        imgs.push(pe);
    }
    // AOT-only, unconditionally: no env/setting can skip the
    // precompile or re-enable lazy compilation (the old debug
    // SOTTR_AOT_ONLY=0 escape hatch was removed in v1.1.0; the
    // debug.sottrrecomp.env property could reach it in a shipped
    // build). Guest entry runs only after this returns locked.
    eng.precompile_all_and_lock();
    0
}

#[no_mangle]
pub unsafe extern "C" fn w64_jit_add_image(
    image_base: u64,
    image_bytes: *const u8,
    image_size: usize,
    runtime_entry: u64,
) -> i32 {
    if image_bytes.is_null() || image_size == 0 {
        return -1;
    }
    let eng = engine();
    let mut pe = MappedPe::from_memory(image_base, image_bytes, image_size);
    pe.runtime_entry_va = runtime_entry;
    pe.cacheable = true; // Fixed-base Sekiro companion DLLs share the persistent disk cache.
    let targets: Vec<u64> = if eng.aot_locked.load(Ordering::Acquire) {
        pe.harvest_targets()
    } else {
        Vec::new()
    };
    eng.images.write().unwrap().push(pe);
    if eng.aot_locked.load(Ordering::Acquire) {
        // Load-time AOT for a newly mapped guest DLL: compile its
        // harvested targets now, before any of its code runs; the lock
        // is never dropped. (No guest DLL maps today: modules_lazy.c
        // lists only the exe and LoadLibrary returns host modules.)
        let total = targets.len();
        let dll_dl = std::env::var("SE64_DLL_DIRECT_LINK").map(|v| v != "0").unwrap_or(true);
        let need_refresh = dll_dl && image_base >= 0x18000_0000 && !eng.dll_cache_has_direct_links.load(Ordering::Acquire);
        if need_refresh {
            let mut evicted = 0usize;
            for &t in &targets {
                if eng.nt_table.invalidate(t) { evicted += 1; }
            }
            if evicted > 0 {
                eprintln!("[perf74] refreshing {evicted} cached DLL targets at base=0x{image_base:x} for direct-linking (one-time)");
            }
        }
        if dll_dl {
            eng.defer_direct_link.store(true, Ordering::Release);
        }
        let st = eng.compile_targets(&targets);
        if dll_dl {
            eng.defer_direct_link.store(false, Ordering::Release);
            eng.link_direct_calls_ex(true);
        }
        eprintln!("[aot] add_image base=0x{image_base:x} precompiled ok={} fail={} panics={} total={total} locked=1 dll_dl={}", st.ok, st.fail, st.panics, dll_dl as u32);
    }
    0
}

#[no_mangle]
pub unsafe extern "C" fn w64_jit_call(c: *mut SeCpu, mut target: u64) -> i32 {
    if c.is_null() {
        return SE_TARGET;
    }
    let eng = engine();
    loop {
        let Some((func, has_eh)) = eng.nt_fast_lookup(target) else {
            if let Some(disp) = (*c).dispatch {
                return disp(c, target);
            }
            (*c).rip = target;
            (*c).error = SE_TARGET;
            return SE_TARGET;
        };
        let rc = memory::invoke_jit(c, target, func, has_eh);
        if rc == SE_TAIL_PENDING && (*c).error == SE_OK {
            target = (*c).rip;
            continue;
        }
        return rc;
    }
}

/// Direct continuation entry (skips EH push since caller's landing pad is already active).
#[no_mangle]
pub unsafe extern "C" fn w64_jit_call_raw(c: *mut SeCpu, mut target: u64) -> i32 {
    if c.is_null() {
        return SE_TARGET;
    }
    let eng = engine();
    let Some((func, _)) = eng.nt_fast_lookup(target) else {
        (*c).rip = target;
        (*c).error = SE_TARGET;
        return SE_TARGET;
    };
    let mut rc = func(c);
    while rc == SE_TAIL_PENDING && (*c).error == SE_OK {
        target = (*c).rip;
        let Some((f2, eh2)) = eng.nt_fast_lookup(target) else {
            if let Some(disp) = (*c).dispatch {
                return disp(c, target);
            }
            (*c).rip = target;
            (*c).error = SE_TARGET;
            return SE_TARGET;
        };
        rc = memory::invoke_jit(c, target, f2, eh2);
    }
    rc
}

#[no_mangle]
pub extern "C" fn w64_jit_stats(compiled_out: *mut u64, cached_out: *mut u64) {
    let eng = engine();
    if !compiled_out.is_null() {
        unsafe { *compiled_out = eng.compiled_count.load(Ordering::Relaxed); }
    }
    if !cached_out.is_null() {
        unsafe { *cached_out = eng.cache_loaded_count.load(Ordering::Relaxed); }
    }
}

/// True if `target` already has compiled AOT code. Lets C dispatch()
/// fail a locked miss loudly instead of re-entering w64_jit_dispatch,
/// which would recurse dispatch->jit->dispatch to stack overflow.
#[no_mangle]
pub extern "C" fn w64_jit_has_target(target: u64) -> i32 {
    match ENGINE.get() {
        Some(eng) => eng.nt_table.get_tagged(target).is_some() as i32,
        None => 0,
    }
}

#[no_mangle]
pub extern "C" fn w64_jit_aot_locked() -> i32 {
    match ENGINE.get() {
        Some(eng) => eng.aot_locked.load(Ordering::Acquire) as i32,
        None => 0,
    }
}

/// Boot-overlay progress: targets done/total in the current precompile
/// batch (cache hits count as done), plus the lock state.
#[no_mangle]
pub extern "C" fn w64_jit_aot_progress(done_out: *mut u64, total_out: *mut u64) -> i32 {
    match ENGINE.get() {
        Some(eng) => {
            if !done_out.is_null() {
                unsafe { *done_out = eng.aot_done.load(Ordering::Relaxed); }
            }
            if !total_out.is_null() {
                unsafe { *total_out = eng.aot_total.load(Ordering::Relaxed); }
            }
            eng.aot_locked.load(Ordering::Acquire) as i32
        }
        None => 0,
    }
}
