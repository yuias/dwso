//! `JsVm` on deno_core. This is the only module that names deno_core or V8.

use super::vm::{JsVm, VmError, VmLimits, next_heap_limit};
use deno_core::{JsRuntime, RuntimeOptions, v8};
use std::sync::atomic::{AtomicBool, AtomicUsize, Ordering};
use std::sync::{Arc, Once, OnceLock};
use std::time::Duration;

/// deno_core hands V8's delayed foreground tasks (GC memory reducer and
/// similar) to the tokio runtime that is current when a `JsRuntime` is created,
/// and aborts the process if there is none. A shared one-thread runtime serves
/// every VM whatever thread creates it; the tasks only queue work that `pump`
/// drains.
fn delayed_task_runtime() -> &'static tokio::runtime::Runtime {
    static RUNTIME: OnceLock<tokio::runtime::Runtime> = OnceLock::new();
    RUNTIME.get_or_init(|| {
        tokio::runtime::Builder::new_multi_thread()
            .worker_threads(1)
            .enable_time()
            .build()
            .expect("failed to build the V8 delayed-task runtime")
    })
}

pub struct DenoVm {
    runtime: JsRuntime,
    heap_hit: Arc<AtomicBool>,
    // V8's own initial old-generation limit, reported by the heap callback.
    initial_heap_limit: Arc<AtomicUsize>,
    heap_ceiling: usize,
}

impl DenoVm {
    pub fn new(limits: VmLimits) -> Self {
        // Cap the V8 heap so a runaway script (`while(true) a.push(x)`) cannot
        // exhaust process memory.
        static V8_FLAGS: Once = Once::new();
        V8_FLAGS.call_once(|| {
            // Turboshaft's loop unrolling drops the interrupt check from
            // unrolled loops, so a loop such as
            // `while (true) new Array(1000).fill(1)` could not be stopped by
            // the timeout or the heap limit. V8 freezes its flags when it
            // initialises (on the first `JsRuntime::new`), so set this first.
            v8::V8::set_flags_from_string("--no-turboshaft-loop-unrolling");
        });

        let create_params = v8::CreateParams::default().heap_limits(0, limits.max_heap_bytes);
        let runtime = {
            let _guard = delayed_task_runtime().enter();
            JsRuntime::new(RuntimeOptions {
                create_params: Some(create_params),
                ..Default::default()
            })
        };
        let mut vm = Self {
            runtime,
            heap_hit: Arc::new(AtomicBool::new(false)),
            initial_heap_limit: Arc::new(AtomicUsize::new(limits.max_heap_bytes)),
            heap_ceiling: limits.heap_ceiling_bytes(),
        };
        vm.install_heap_callback();
        vm
    }

    /// The callback terminates the script and raises the limit so V8 can unwind
    /// through the termination instead of aborting the process. The raise is
    /// capped at `heap_ceiling` (see [`next_heap_limit`]).
    fn install_heap_callback(&mut self) {
        let handle = self.runtime.v8_isolate().thread_safe_handle();
        let hit = Arc::clone(&self.heap_hit);
        let initial_limit = Arc::clone(&self.initial_heap_limit);
        let ceiling = self.heap_ceiling;
        self.runtime
            .add_near_heap_limit_callback(move |current, initial| {
                tracing::error!(
                    "Script exceeded the V8 heap limit (~{} bytes); terminating execution",
                    current
                );
                initial_limit.store(initial, Ordering::SeqCst);
                hit.store(true, Ordering::SeqCst);
                handle.terminate_execution();
                next_heap_limit(current, ceiling)
            });
    }
}

impl JsVm for DenoVm {
    fn eval(
        &mut self,
        name: &str,
        source: &str,
        timeout: Option<Duration>,
    ) -> Result<serde_json::Value, VmError> {
        // The watchdog waits for a completion signal or the timeout. A channel
        // (rather than sleep + flag) means it cannot fire after the script has
        // returned and terminate the next evaluation, and it exits as soon as
        // the script completes instead of sleeping out the full timeout.
        let watchdog = timeout.map(|timeout| {
            let handle = self.runtime.v8_isolate().thread_safe_handle();
            let (tx, rx) = std::sync::mpsc::channel::<()>();
            let thread = std::thread::spawn(move || {
                use std::sync::mpsc::RecvTimeoutError;
                match rx.recv_timeout(timeout) {
                    Err(RecvTimeoutError::Timeout) => {
                        handle.terminate_execution();
                        true
                    }
                    _ => false,
                }
            });
            (tx, thread)
        });

        let result = self
            .runtime
            .execute_script(name.to_string(), source.to_string());

        let timed_out = watchdog.is_some_and(|(tx, thread)| {
            let _ = tx.send(());
            thread.join().unwrap_or(false)
        });
        // Clear any pending termination after the watchdog has joined so a late
        // or spurious terminate cannot poison the next evaluation.
        self.runtime.v8_isolate().cancel_terminate_execution();

        if self.heap_hit.swap(false, Ordering::SeqCst) {
            // The callback left the limit raised; put the original cap back so
            // the next runaway script is stopped at the same size. V8 restores
            // to max(given, 1.25 * live object size), and the terminated
            // script's garbage still counts until a collection runs, so collect
            // first or the cap would creep up by ~1.25x per hit. `initial` is
            // V8's own old-generation limit (the max heap size less the young
            // generation), the value its automatic restore uses too.
            self.runtime.v8_isolate().low_memory_notification();
            self.runtime
                .remove_near_heap_limit_callback(self.initial_heap_limit.load(Ordering::SeqCst));
            self.install_heap_callback();
            return Err(VmError::HeapLimit);
        }

        let global = match result {
            Ok(global) => global,
            Err(_) if timed_out => return Err(VmError::Timeout),
            Err(e) => return Err(VmError::Exception(e.to_string())),
        };

        deno_core::scope!(scope, self.runtime);
        let local = v8::Local::new(scope, global);
        deno_core::serde_v8::from_v8(scope, local)
            .map_err(|e| VmError::Internal(format!("V8 deserialization error: {e}")))
    }

    fn pump(&mut self) {
        // deno_core drains platform foreground tasks only inside the event
        // loop, which nothing else here runs, so they would pile up.
        let mut cx = std::task::Context::from_waker(std::task::Waker::noop());
        if let std::task::Poll::Ready(Err(e)) =
            self.runtime.poll_event_loop(&mut cx, Default::default())
        {
            tracing::warn!("V8 event loop tick failed: {}", e);
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn heap_limit_does_not_creep_up_across_hits() {
        let mut vm = DenoVm::new(VmLimits::default());
        let alloc = "(function () { const a = [];                      while (true) a.push({x: a.length}); })()";
        let mut limits = Vec::new();
        for _ in 0..3 {
            // The timeout is only a safety net against a regression.
            let err = vm
                .eval("t", alloc, Some(Duration::from_secs(30)))
                .unwrap_err();
            assert!(matches!(err, VmError::HeapLimit), "{err:?}");
            limits.push(
                vm.runtime
                    .v8_isolate()
                    .get_heap_statistics()
                    .heap_size_limit(),
            );
        }
        assert!(limits.windows(2).all(|w| w[0] == w[1]), "{limits:?}");
    }
}
