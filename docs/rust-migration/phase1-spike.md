# Kestrel Rust Migration — Phase 1 Spike Report

**Plan:** [KESTREL_RUST_MIGRATION.md](KESTREL_RUST_MIGRATION.md) (Phase 1)
**Baseline:** [baseline.md](baseline.md) (Phase 0, commit `779f188`)
**Date:** 2026-12-12
**Verdict:** CXX-Qt and zbus both work for Kestrel's needs. Proceed to Phase 2.

## 1. What was built

An **opt-in** spike (`-DKESTREL_ENABLE_RUST_SPIKE=ON`, default `OFF` — the production
build is unchanged pure C++):

| File | Purpose |
|---|---|
| `rust/Cargo.toml`, `rust/Cargo.lock` | Crate `kestrel_rust_spike` (staticlib). Lockfile committed (110 packages). |
| `rust/build.rs` | CXX-Qt build: generates C++ for the bridges and registers the `Kestrel.Spike` QML module (v1.0) with `qml/Main.qml`. |
| `rust/src/greeter.rs` | `SpikeGreeter` QObject: `message`/`updates`/`dbus_result` properties, `greet()` invokable, `workerUpdated` signal, background-thread update via `qt_thread().queue()`, zbus probe invokable. |
| `rust/src/list_model.rs` | `SpikeListModel`: Rust `QAbstractListModel` subclass — `data`/`roleNames`/`rowCount` overrides, roles `id`/`name`, `beginInsertRows`/`endInsertRows`, `beginRemoveRows`/`endRemoveRows`, `dataChanged` with roles, worker-thread insert via `qt_thread().queue()`. |
| `rust/src/dbus_probe.rs` | zbus `ListNames` on the session bus, driven with a minimal `futures` executor on a worker thread. Unit test hits the real bus when `DBUS_SESSION_BUS_ADDRESS` is set. |
| `rust/qml/Main.qml` | Spike driver: exercises the types like production QML would, asserts results (invokable return, delegate receiving `dataChanged`, worker round-trip, zbus reply), reports `passed`/`failed`. |
| `rust/spike/main.cpp` | Minimal `QQmlApplicationEngine` harness; maps the QML verdict to the exit code, 15 s watchdog. |
| `CMakeLists.txt` | `KESTREL_ENABLE_RUST_SPIKE` option: Fetches pinned `cxx-qt-cmake` 0.10.0 (Corrosion-based `cxx_qt_import_crate` + `cxx_qt_import_qml_module`), builds `tst_rust_spike`, registers `rust_spike` CTest. |
| `.gitignore` | `rust/target/`. |

## 2. Proven (exit criteria)

On this machine — Qt **6.11.2**, CMake 4.3.0, GCC 16.2.1, rustc 1.99.1, `qmake` =
`/usr/lib64/qt6/bin/qmake` (the same Qt CMake found is the one Cargo used):

- [x] Clean configure/build in a fresh directory (`build-rust-spike/`, Ninja, Release).
- [x] Current QML `Main` window unaffected; a separate `Kestrel.Spike` QML module loads in
      the same engine style (`loadFromModule`).
- [x] QML reads Rust properties, calls an invokable with a return value, receives a custom
      signal, and receives property updates originating from a background thread.
- [x] Rust-backed `QAbstractListModel`: roles, insert/remove notifications, and
      `dataChanged` with a role list all reach a QML `ListView` delegate correctly.
- [x] zbus connects to the session bus and completes a real `ListNames` call from a worker
      thread; the result is marshalled to the Qt thread. The GUI thread never blocks.
- [x] `cargo test --locked`: the zbus unit test passes against the live session bus.
- [x] Production regression check with the spike **off**: build + `ctest` 1/1 + headless
      `--quit-after-first-frame` all green.

Measured: `ctest` in the spike build dir — `tst_core` passed, `rust_spike` passed
(0.16 s). Cold-open/RSS impact: **not measured** — the spike is not linked into the
production binary, so no production number changed; re-measure when Phase 2 links Rust
into `kestrel_core`.

## 3. Versions pinned

| Component | Version | Source |
|---|---|---|
| `cxx-qt`, `cxx-qt-lib`, `cxx-qt-build`, `cxx-qt-macro` | 0.10.0 | crates.io, locked in `Cargo.lock` |
| `cxx` | 1.x (per lockfile) | crates.io, locked |
| `zbus` (+ `zbus_macros`, `zbus_names`, …) | 6.6.0 | crates.io, locked |
| `futures` (executor only) | 0.3.x | crates.io, locked |
| `cxx-qt-cmake` (CMake glue) | 0.10.0 | FetchContent, git tag `0.10.0` |
| Corrosion | (via cxx-qt-cmake 0.10.0) | FetchContent subdirectory |

`cxx-qt-lib` is built with the `qt_full` feature for the spike, which pulls
QuickControls2 into the required `QT_MODULES` list. Phase 2+ should trim the feature
set to the modules actually used and re-check the module-mismatch guard.

## 4. Decisions recorded

1. **Opt-in until proven in production path.** `KESTREL_ENABLE_RUST_SPIKE=OFF` by
   default; `main` builds exactly as before. Phase 2 flips integration into
   `kestrel_core` deliberately, with benchmarks.
2. **No tokio.** zbus's default async-io backend + a `futures` executor on a dedicated
   worker thread was enough for the spike. If Phase 5's KRunner work needs richer
   async composition, revisit with justification (hot-path rule, AGENTS.md §5).
3. **No bridge namespace for now.** `#[cxx_qt::bridge(namespace = "kestrel")]` made the
   generated C++ expect `kestrel::QString`/`kestrel::QAbstractListModel`; the upstream
   examples use the global namespace (with `#[namespace = ""]` on imported types).
   The spike follows the examples. Phase 6 picks the production convention (the C++
   side uses `namespace kestrel`); there is no user-visible difference either way.
4. **Single-level inheritance.** `SpikeListModel` derives directly from
   `QAbstractListModel` (`#[base = QAbstractListModel]`) — the same shape `SearchModel`
   needs, without the extra abstract middle class the upstream example uses.
5. **CMake floor untouched yet.** The root still declares CMake 3.21; the spike was
   verified with CMake 4.3.0. Whether 3.21 can configure the CXX-Qt glue is unverified —
   Phase 7 must either raise the floor or prove 3.21 works.
6. **FetchContent pinning is a spike convenience.** `cxx-qt-cmake` by git tag is pinned,
   but Phase 7 should vendor it or pin a commit hash for reproducible offline builds.
7. **Linker note.** `cxx-qt-build` warned that neither mold/lld/gold was found and it
   linked with GNU ld.bfd; the link succeeded. Informational only.

## 5. What the spike does not prove (Phase 2/5/6 scope)

- Performance of Rust ranking/calculator on the hot path (Phase 2 benchmarks vs §3 of
  the baseline: full scan 0.302 ms / 300 apps).
- Unicode case-folding parity with Qt (`toCaseFolded`, Turkish İ/ı) — Phase 2 tests.
- KRunner's full match struct, wildcard services, and `serviceOwnerChanged` replacement
  in zbus; KGlobalAccel's multi-step registration sequence (Phase 5).
- `SearchModel`-scale model behavior: incremental row patching, sectioned results,
  rich-text `highlightedName` role, 150 ms web fallback — Phase 6.
- Any production binary size / cold-open / RSS delta.

## 6. Verification commands

```bash
# Spike (clean dir)
cmake -S . -B build-rust-spike -G Ninja -DCMAKE_BUILD_TYPE=Release -DKESTREL_ENABLE_RUST_SPIKE=ON
cmake --build build-rust-spike
ctest --test-dir build-rust-spike --output-on-failure   # tst_core + rust_spike

# Rust only
cargo fmt --manifest-path rust/Cargo.toml -- --check
cargo test --manifest-path rust/Cargo.toml --locked

# Production regression (spike off, default)
cmake --build build && ctest --test-dir build --output-on-failure
QT_QPA_PLATFORM=offscreen ./build/kestrel --quit-after-first-frame
```
