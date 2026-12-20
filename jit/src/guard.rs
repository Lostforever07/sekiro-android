//! Per-target panic isolation for AOT precompile (aot-compile-v3).
//!
//! Harvested targets are untrusted: blind RVA dispatch-table runs
//! (aot-harvest-v2) include false positives whose bytes decode to
//! valid-but-unusual x86-64. Decode/lower of one such target must
//! never abort the whole precompile (CI111: MMX MOVD store hit an
//! `xmm_index().unwrap()` in lower.rs under `panic = "abort"` and
//! killed every launch). `catch` wraps exactly the pure decode+lower
//! step; cache/arena/table infrastructure stays outside so a poisoned
//! lock there remains fatal instead of silently failing every target.
//!
//! Requires `panic = "unwind"` in the release profile. Nothing here
//! unwinds across an `extern "C"` boundary: the catch is inside Rust
//! worker threads. It cannot catch stack overflow, OOM, abort or
//! segfault.

use std::cell::{Cell, RefCell};
use std::sync::Once;

thread_local! {
    static IN_COMPILE: Cell<bool> = const { Cell::new(false) };
    static LAST_PANIC: RefCell<Option<String>> = const { RefCell::new(None) };
}

fn install_hook() {
    static HOOK: Once = Once::new();
    HOOK.call_once(|| {
        let previous = std::panic::take_hook();
        std::panic::set_hook(Box::new(move |info| {
            if IN_COMPILE.with(|c| c.get()) {
                // Suppress the default print (one per false target,
                // interleaved across workers, no target address) and
                // keep location+payload for the caller's sparse log.
                // Location is not in the payload, so capture it here.
                let payload = if let Some(s) = info.payload().downcast_ref::<&str>() {
                    (*s).to_string()
                } else if let Some(s) = info.payload().downcast_ref::<String>() {
                    s.clone()
                } else {
                    "non-string panic payload".to_string()
                };
                let loc = info
                    .location()
                    .map(|l| format!("{}:{}:{}", l.file(), l.line(), l.column()))
                    .unwrap_or_else(|| "unknown location".to_string());
                LAST_PANIC.with(|p| *p.borrow_mut() = Some(format!("{loc}: {payload}")));
            } else {
                previous(info);
            }
        }));
    });
}

/// Run `f`, turning a panic into `Err("file:line:col: payload")`.
pub(crate) fn catch<T>(f: impl FnOnce() -> T) -> Result<T, String> {
    install_hook();
    IN_COMPILE.with(|c| c.set(true));
    LAST_PANIC.with(|p| *p.borrow_mut() = None);
    let r = std::panic::catch_unwind(std::panic::AssertUnwindSafe(f));
    IN_COMPILE.with(|c| c.set(false));
    match r {
        Ok(v) => Ok(v),
        Err(_) => Err(LAST_PANIC
            .with(|p| p.borrow_mut().take())
            .unwrap_or_else(|| "panic (no location captured)".to_string())),
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn panic_is_counted_not_fatal_and_next_target_runs() {
        // Synthetic panic-inducing target between two good ones: the
        // batch must continue. In release this also proves the
        // profile is panic=unwind (dev defaults to unwind, so CI
        // runs cargo test --release).
        let mut ok = 0;
        let mut panics = 0;
        for t in 0..3 {
            match catch(|| {
                if t == 1 {
                    panic!("synthetic bad target");
                }
                t
            }) {
                Ok(_) => ok += 1,
                Err(e) => {
                    panics += 1;
                    assert!(e.contains("guard.rs"), "location captured: {e}");
                    assert!(e.contains("synthetic bad target"), "{e}");
                }
            }
        }
        assert_eq!((ok, panics), (2, 1));
    }
}
