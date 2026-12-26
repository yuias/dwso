# Vendored crates

## egui-wgpu

A copy of egui-wgpu 0.38.1 from crates.io (egui commit
4c9460b644b27168d16fdadf646f4390aab2250f), used through `[patch.crates-io]`
in the workspace `Cargo.toml`. Licensed MIT OR Apache-2.0; the license files
come from the same egui release.

The only change to the code is in `src/lib.rs`, `RenderState::create`: the list of
adapters from `enumerate_adapters` is cleared once an adapter is chosen.
Upstream keeps the list for the life of the process, and each adapter holds
an open device of its driver. On a machine with a discrete and an integrated
GPU this keeps two extra drivers loaded, about 20 MiB of private memory that
dwso never uses.

`Cargo.toml` also allows the `unreachable_code` lint. Without the feature
`windows-present-above-child-windows` the type `TopmostVisual` has no value, so
the compiler reports the code that takes one. Cargo hides the warnings of a
crate from crates.io, but not those of a copy in the workspace.

When egui is updated, copy the new release here and apply both changes again,
or remove this copy if upstream no longer keeps the list.
