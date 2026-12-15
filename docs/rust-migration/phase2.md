# Kestrel Rust Migration — Phase 2 Report

**Plan:** [KESTREL_RUST_MIGRATION.md](KESTREL_RUST_MIGRATION.md) (Phase 2)
**Baseline:** [baseline.md](baseline.md) · **Spike:** [phase1-spike.md](phase1-spike.md)
**Date:** 2026-12-15

## Scope of this step

The two pure-logic modules are ported to Rust and proven equivalent, but
**not yet linked into the production binary**. The C++ `ranker`/`calculator`
remain the ones the app uses until downstream integration (Phase 6) verifies
the swap — per the plan's exit criteria.

| C++ | Rust | Notes |
|---|---|---|
| `src/ranker.{h,cpp}` (343 lines) | `rust/src/ranker.rs` | DP matcher, separator skipping, thresholds, tiers, frecency, ranges, incremental guard |
| `src/calculator.{h,cpp}` (747 lines) | `rust/src/calculator.rs` | Expression parser, unit tables, temperature, date/time phrases |

Both modules are dependency-free pure Rust (no Qt/CXX-Qt types), so they
compile and test with plain `cargo test`.

## Equivalence proof

1. **Fixture tests** — every `tst_core` case for these modules is mirrored
   as a Rust unit test with identical inputs and expected outputs
   (exact > partial, `vsc` subsequence, word-start advantage, ranges,
   Medium/High thresholds, tier classes, 10-day half-life, `+100` launch
   reward, `2 + 3 * 4 = 14`, `10 km to mi = 6.2137119224`, `100 c to f = 212`,
   `today`/`friday`/`in 3 hours`/`2 days ago`).
   Result: **19 passed** (1 pre-existing zbus test included), 1 ignored
   (the benchmark below).
2. **Differential harness** — a throwaway C++ program linked against the
   production `libkestrel_core.a` and a standalone Rust binary were run over
   the same 93 inputs (26 fuzzy pairs with scores *and* skipped counts,
   ranges, 33 expressions, 13 conversions, 14 date phrases, tiers,
   frecency). **Output identical in all 93 cases** (C++ `FREC` line uses a
   decimal comma under tr_TR; normalized for comparison).
3. **Benchmark** — Rust matcher-only over 300 synthetic apps, 20 iterations:
   full scan **0.173 ms**, incremental **0.013 ms**. The C++ Phase 0 number
   (0.302 / 0.030 ms) includes `SearchModel` rebuild overhead, so this is
   indicative, not apples-to-apples — both are far inside the 16 ms budget.
   Re-run: `cargo test --release --locked -- --ignored benchmark_keystroke_latency --nocapture`.

## Divergences found and fixed during the port

- Qt's `QString::toCaseFolded` uses **simple** folding (ß stays ß, İ has no
  simple fold). The first Rust draft used full folding (ß → ss); the
  differential harness caught it (`searchTermTier("STRASSE","straße")`:
  C++ 0 vs Rust 3). Fixed to mirror Qt per-character folding.
- The C++ DP's `upperBound` can exceed the target length for
  all-separator queries, and its running-max read can touch `prev[-1]`
  when leading separator rows were skipped. The Rust port clamps/guards
  both; observable scores are unchanged on the whole differential corpus.

## Known seams (Phase 6 integration work)

- **Indices:** Rust uses `char` indices, C++ uses UTF-16 code units.
  Identical for BMP text; astral-plane characters in app names would
  desync `highlightedName` ranges at the QML boundary.
- **Locale date formats:** C++ formats via the process `QLocale`. The port
  formats `EnUs` and `TrTr` patterns explicitly (both verified against Qt
  6.11 output on the baseline machine). Other locales need ICU or
  formatting back in the C++ adapter.
- **Conversion keyword glued to unit** (`10kmto mi`): the C++ regex can
  backtrack; the hand-written parser requires a non-letter boundary.
  No test or realistic query shape is affected.

## Verification

```bash
cargo fmt --manifest-path rust/Cargo.toml -- --check          # clean
cargo clippy --manifest-path rust/Cargo.toml --all-targets --locked -- -D warnings   # clean
cargo test --manifest-path rust/Cargo.toml --locked           # 19 passed, 1 ignored
cargo test --manifest-path rust/Cargo.toml --release --locked -- --ignored benchmark_keystroke_latency --nocapture
ctest --test-dir build --output-on-failure                    # production untouched, still green
```
