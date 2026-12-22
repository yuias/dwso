# Vendored crates

## egui-wgpu

A copy of egui-wgpu 0.38.1 from crates.io (egui commit
4c9460b644b27168d16fdadf646f4390aab2250f), used through `[patch.crates-io]`
in the workspace `Cargo.toml`. Licensed MIT OR Apache-2.0; the license files
come from the same egui release.

The only change is in `src/lib.rs`, `RenderState::create`: the list of
adapters from `enumerate_adapters` is cleared once an adapter is chosen.
Upstream keeps the list for the life of the process, and each adapter holds
an open device of its driver. On a machine with a discrete and an integrated
GPU this keeps two extra drivers loaded, about 20 MiB of private memory that
dwso never uses.

When egui is updated, copy the new release here and apply the change again,
or remove this copy if upstream no longer keeps the list.
