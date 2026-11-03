//! The scripts under `examples/scripts` load into the engine and register
//! handlers. Loading only runs each script's top level, so nothing here
//! touches the network.

use dwso::script::engine::ScriptEngine;
use dwso::script::events::HookEvent;
use dwso::script::vm::VmLimits;
use std::path::Path;
use std::time::Duration;

const EVENTS: [HookEvent; 6] = [
    HookEvent::BeforeRequest,
    HookEvent::HeadersReceived,
    HookEvent::AuthRequired,
    HookEvent::Completed,
    HookEvent::ErrorOccurred,
    HookEvent::Progress,
];

#[test]
fn every_example_script_loads_and_registers_a_handler() {
    let dir = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../examples/scripts");
    let mut scripts: Vec<_> = std::fs::read_dir(&dir)
        .unwrap()
        .map(|entry| entry.unwrap().path())
        .filter(|path| path.extension().is_some_and(|ext| ext == "js"))
        .collect();
    scripts.sort();
    assert!(!scripts.is_empty(), "no example scripts in {dir:?}");

    for script in scripts {
        // A fresh engine per script, so the handler count is its own.
        let mut engine =
            ScriptEngine::new(Some(Duration::from_secs(30)), VmLimits::default()).unwrap();
        engine
            .load_script(&script)
            .unwrap_or_else(|e| panic!("{script:?}: {e}"));
        let handlers: usize = EVENTS.iter().map(|e| engine.handler_count(*e)).sum();
        assert!(handlers >= 1, "{script:?} registered no handler");
    }
}
