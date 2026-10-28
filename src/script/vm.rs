//! The only seam between the script engine and a JavaScript runtime. Swapping
//! the runtime means replacing the implementation behind `new_vm`.

use std::time::Duration;

/// Heap cap that keeps a runaway script from exhausting process memory.
pub const DEFAULT_MAX_HEAP_BYTES: usize = 256 * 1024 * 1024;

/// How far past `max_heap_bytes` the heap may grow while a terminated script
/// unwinds, as a multiple of `max_heap_bytes`.
pub const DEFAULT_HEAP_GROWTH_FACTOR: f64 = 2.0;

#[derive(Debug, Clone, Copy)]
pub struct VmLimits {
    pub max_heap_bytes: usize,
    /// Backstop for the near-heap-limit callback: the heap is never granted
    /// more than `max_heap_bytes * heap_growth_factor`.
    pub heap_growth_factor: f64,
}

impl Default for VmLimits {
    fn default() -> Self {
        Self {
            max_heap_bytes: DEFAULT_MAX_HEAP_BYTES,
            heap_growth_factor: DEFAULT_HEAP_GROWTH_FACTOR,
        }
    }
}

impl VmLimits {
    /// The default limits with a configured growth factor; pass
    /// `config.scripts.heap_growth_factor()`.
    pub fn with_heap_growth_factor(heap_growth_factor: f64) -> Self {
        Self {
            heap_growth_factor,
            ..Self::default()
        }
    }

    /// The largest heap limit the near-heap-limit callback may grant.
    pub fn heap_ceiling_bytes(&self) -> usize {
        // A float-to-int `as` cast saturates, so an oversized product cannot wrap.
        (self.max_heap_bytes as f64 * self.heap_growth_factor) as usize
    }
}

/// The limit to return from the near-heap-limit callback. Doubling gives V8
/// room to unwind after `terminate_execution`, but a loop that ignores
/// termination would otherwise keep doubling until the machine runs out of
/// memory. At the ceiling the current limit is returned unchanged so V8 hits
/// its fatal out-of-memory error and aborts the process, which is preferable
/// to exhausting the machine's memory.
pub fn next_heap_limit(current: usize, ceiling: usize) -> usize {
    if current >= ceiling {
        current
    } else {
        current.saturating_mul(2).min(ceiling)
    }
}

#[derive(Debug, thiserror::Error)]
pub enum VmError {
    #[error("script timed out")]
    Timeout,
    #[error("script exceeded the heap limit")]
    HeapLimit,
    #[error("{0}")]
    Exception(String),
    #[error("{0}")]
    Internal(String),
}

pub trait JsVm {
    /// Runs `source` as a classic script and returns its completion value as
    /// JSON (`undefined` becomes `null`). `timeout: None` means no limit.
    /// After `Timeout` or `HeapLimit` the VM stays usable.
    fn eval(
        &mut self,
        name: &str,
        source: &str,
        timeout: Option<Duration>,
    ) -> Result<serde_json::Value, VmError>;

    /// Runs pending platform tasks (GC and similar); called between events.
    fn pump(&mut self);
}

pub fn new_vm(limits: VmLimits) -> Result<Box<dyn JsVm>, VmError> {
    Ok(Box::new(super::vm_deno::DenoVm::new(limits)))
}

#[cfg(test)]
mod tests {
    use super::*;
    use serde_json::json;
    use std::time::Instant;

    #[test]
    fn next_heap_limit_doubles_up_to_the_ceiling() {
        assert_eq!(next_heap_limit(100, 1000), 200);
        assert_eq!(next_heap_limit(600, 1000), 1000);
        assert_eq!(next_heap_limit(500, 1000), 1000);
    }

    #[test]
    fn next_heap_limit_stops_growing_at_the_ceiling() {
        assert_eq!(next_heap_limit(1000, 1000), 1000);
        assert_eq!(next_heap_limit(1500, 1000), 1500);
        assert_eq!(next_heap_limit(usize::MAX, usize::MAX), usize::MAX);
        assert_eq!(next_heap_limit(usize::MAX - 1, usize::MAX), usize::MAX);
    }

    #[test]
    fn heap_ceiling_scales_the_heap_cap_by_the_factor() {
        let limits = VmLimits {
            max_heap_bytes: 100,
            heap_growth_factor: 2.5,
        };
        assert_eq!(limits.heap_ceiling_bytes(), 250);
        assert_eq!(
            VmLimits::default().heap_ceiling_bytes(),
            2 * DEFAULT_MAX_HEAP_BYTES
        );
        assert_eq!(
            VmLimits::with_heap_growth_factor(8.0).heap_ceiling_bytes(),
            8 * DEFAULT_MAX_HEAP_BYTES
        );
    }

    fn vm() -> Box<dyn JsVm> {
        new_vm(VmLimits::default()).expect("vm")
    }

    #[test]
    fn eval_returns_json_values() {
        let mut vm = vm();
        assert_eq!(vm.eval("t", "1+1", None).unwrap(), json!(2));
        assert_eq!(
            vm.eval("t", "({a: 1, b: [true, 'x'], c: null})", None)
                .unwrap(),
            json!({"a": 1, "b": [true, "x"], "c": null})
        );
        assert_eq!(vm.eval("t", "undefined", None).unwrap(), json!(null));
    }

    #[test]
    fn globals_persist_between_evals() {
        let mut vm = vm();
        vm.eval("t", "globalThis.counter = 41", None).unwrap();
        assert_eq!(vm.eval("t", "counter + 1", None).unwrap(), json!(42));
    }

    #[test]
    fn throw_becomes_exception_with_message() {
        let mut vm = vm();
        let err = vm.eval("t", "throw new Error('boom')", None).unwrap_err();
        match err {
            VmError::Exception(msg) => assert!(msg.contains("boom"), "{msg}"),
            other => panic!("expected Exception, got {other:?}"),
        }
        assert_eq!(vm.eval("t", "1", None).unwrap(), json!(1));
    }

    #[test]
    fn syntax_error_is_an_exception() {
        let mut vm = vm();
        assert!(matches!(
            vm.eval("t", "this is not js", None),
            Err(VmError::Exception(_))
        ));
    }

    #[test]
    fn timeout_terminates_and_vm_recovers() {
        let mut vm = vm();
        let start = Instant::now();
        let err = vm
            .eval("t", "while(true){}", Some(Duration::from_millis(100)))
            .unwrap_err();
        assert!(matches!(err, VmError::Timeout), "{err:?}");
        assert!(start.elapsed() < Duration::from_secs(5));
        // A terminate left pending would kill the next script.
        assert_eq!(
            vm.eval("t", "1+1", Some(Duration::from_secs(5))).unwrap(),
            json!(2)
        );
    }

    #[test]
    fn timeout_stops_an_unrollable_allocation_loop() {
        let mut vm = vm();
        let err = vm
            .eval(
                "t",
                "while (true) { new Array(1000).fill(1) }",
                Some(Duration::from_millis(100)),
            )
            .unwrap_err();
        assert!(matches!(err, VmError::Timeout), "{err:?}");
        assert_eq!(vm.eval("t", "1+1", None).unwrap(), json!(2));
    }

    #[test]
    fn heap_limit_stops_an_unrollable_allocation_loop() {
        let mut vm = vm();
        // The timeout is only a safety net so a regression fails instead of
        // eating memory.
        let err = vm
            .eval(
                "t",
                "const k = []; while (true) { k.push(new Array(1000).fill(1)) }",
                Some(Duration::from_secs(30)),
            )
            .unwrap_err();
        assert!(matches!(err, VmError::HeapLimit), "{err:?}");
        assert_eq!(vm.eval("t", "1+1", None).unwrap(), json!(2));
    }

    #[test]
    fn no_timeout_lets_a_long_script_finish() {
        let mut vm = vm();
        let value = vm
            .eval(
                "t",
                "const s = Date.now(); while (Date.now() - s < 300) {} 'done'",
                None,
            )
            .unwrap();
        assert_eq!(value, json!("done"));
    }

    #[test]
    fn heap_limit_terminates_and_vm_recovers_repeatedly() {
        let mut vm = vm();
        let alloc = "(function () { const a = []; \
                     while (true) a.push({x: a.length}); })()";
        // The timeout is only a safety net so a regression fails instead of
        // eating memory. Twice: the cap must be restored after the first hit.
        for _ in 0..2 {
            let err = vm
                .eval("t", alloc, Some(Duration::from_secs(30)))
                .unwrap_err();
            assert!(matches!(err, VmError::HeapLimit), "{err:?}");
            assert_eq!(vm.eval("t", "1+1", None).unwrap(), json!(2));
        }
    }

    #[test]
    fn pump_does_not_disturb_the_vm() {
        let mut vm = vm();
        vm.eval("t", "globalThis.x = 7", None).unwrap();
        vm.pump();
        assert_eq!(vm.eval("t", "x", None).unwrap(), json!(7));
    }
}
