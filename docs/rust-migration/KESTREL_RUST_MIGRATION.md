# Kestrel — Rust Migration Plan

**Status:** Proposed architecture and phased migration plan  
**Repository:** <https://github.com/akamusti/kestrel>  
**Reviewed branch:** `main`  
**Review date:** 2026-12-12

> This document is an implementation brief for coding agents and human contributors. It describes the intended destination and the safe order of work. It is **not** permission to rewrite the application in one pass. Migrate incrementally, keep the application usable at every stage, and prove behavioral parity before removing the old implementation.

## 1. Executive decision

Migrate Kestrel's application logic from C++ to Rust while **keeping Qt 6 and the existing QML interface**.

The intended product architecture is:

- **Rust is the brain:** search, ranking, calculations, application indexing, usage/frecency data, orchestration, and most platform-facing services.
- **QML is the face:** presentation, layout, visual states, animations, and user interaction bindings. Keep the existing UI and preserve its behavior and appearance during the backend migration.
- **Qt remains the UI/platform framework:** continue using Qt Quick/QML and Qt's event loop, model/view integration, clipboard and image APIs where they are the most natural boundary.
- **C++ becomes a thin compatibility/bootstrap layer where necessary:** keep only small Qt-specific glue that is demonstrably simpler or safer in C++. CXX-Qt-generated C++ glue is expected and is not a failure of the migration.

The preferred Rust ↔ Qt integration technology is **CXX-Qt**. Use **zbus** for D-Bus work where it can reproduce the existing KDE protocol behavior reliably. These are preferred candidates, not reasons to force an unsuitable abstraction into the project. Prove both integrations with small spikes before committing to a large migration.

Do not replace QML with another UI toolkit. Do not rewrite the visual design. Do not add Electron, WebEngine, React, or a heavyweight frontend stack.

## 2. Existing project baseline

Kestrel is a keyboard-first command palette / application launcher for KDE Plasma. The current repository is a C++20 and Qt 6 Quick/QML application, built with CMake and Ninja.

The current feature set includes:

- Background indexing of installed desktop applications.
- Fuzzy matching, result ranking, aliases/learned terms, and frecency.
- Inline calculator, unit conversion, and date/time results.
- KRunner D-Bus runner integration.
- KDE global shortcut registration and single-instance toggle behavior.
- Action panel, source filters, and web-search fallback.
- File search, clipboard history/snippets, settings, autostart, and icon loading components in the source tree.

The current source map documented in `AGENTS.md` includes:

| Existing file/module | Current responsibility | Migration destination |
|---|---|---|
| `src/ranker.{h,cpp}` | Fuzzy matcher, match ranges, thresholds, ranking tiers, frecency scoring | Pure Rust search/ranking module |
| `src/calculator.{h,cpp}` | Arithmetic, unit conversion, date/time query handling | Pure Rust calculator module |
| `src/desktopentry.{h,cpp}` | `.desktop` parsing, XDG scanning support, field handling | Rust desktop-entry parser |
| `src/appindex.{h,cpp}` | Background application scan and indexed entries | Rust application index/service |
| `src/usagestore.{h,cpp}` | Persistent frecency, learned terms, aliases, deferred writes | Rust persistence service, preserving existing data format |
| `src/searchmodel.{h,cpp}` | Query orchestration, result sections, incremental filtering, launch-facing model | Split Rust search service plus a Qt/QML model adapter |
| `src/krunnerclient.{h,cpp}` | KRunner D-Bus discovery, queries, and result handling | Rust D-Bus client using `zbus`, subject to protocol verification |
| `src/kglobalaccelclient.{h,cpp}` | KDE global shortcut registration | Rust D-Bus client using `zbus`, subject to protocol verification |
| `src/launcher.{h,cpp}` | Application/URL/command launching and terminal wrapping | Rust launcher service, with Qt/platform glue only where needed |
| `src/filesearchclient.{h,cpp}` | File-search subprocess integration | Rust file-search service or a thin process adapter |
| `src/clipboardstore.{h,cpp}` | Clipboard history and snippets | Rust history/business logic; retain a Qt clipboard adapter if required |
| `src/autostartmanager.{h,cpp}` | User-level autostart setup/removal | Rust XDG/autostart service, preserving user-scope behavior |
| `src/iconimageprovider.{h,cpp}` | Qt image-provider integration for theme/path icons | Keep as a small Qt/C++ adapter initially |
| `src/main.cpp` | Qt application startup, QML loading, style, single-instance behavior | Keep as the minimal Qt bootstrap during migration; revisit only after the hybrid architecture is stable |
| `qml/` | Main window, result rows, shortcuts, actions, toast, settings | Keep; only make necessary binding/type adjustments |
| `tests/tst_core.cpp` | Existing C++/Qt tests and benchmark hooks | Preserve integration coverage; move portable unit tests to Rust over time |

`searchmodel.cpp` is a large, central file (currently over 1,000 lines). Do not translate it line-by-line as one task. Split its responsibilities and migrate them independently.

Before touching any file, inspect its current contents and callers. This table is a planning map, not a substitute for reading the code.

## 3. Non-negotiable product constraints

The existing performance budgets remain requirements throughout the migration. Rust is not automatically faster; measure the result.

| Metric | Existing target | Requirement during migration |
|---|---:|---|
| Cold open / shortcut to first frame | ≤ 120 ms | Must not regress; target remains ≤ 120 ms |
| Keystroke to updated results | ≤ 16 ms | Must not regress; target remains ≤ 16 ms |
| Disk I/O while typing | 0 | No synchronous disk reads or writes on the search path |
| Idle memory | ≤ 80 MB RSS | Must remain within budget |
| Typical 300-entry `.desktop` scan | ≤ 50 ms | Must remain off the GUI thread and within budget |

Additional invariants:

1. The application index must be built before interactive search needs it. Typing must search in-memory data only.
2. Do not block the Qt GUI thread on D-Bus calls, subprocesses, filesystem scans, locks, or async runtime work.
3. Do not rebuild/reset the complete result model on every keystroke when incremental row updates are possible.
4. Preserve keyboard-first behavior and all existing shortcut semantics.
5. Preserve KDE Plasma 6 / Wayland as the primary target; keep X11 compatibility where it currently works.
6. Preserve user settings, usage history, learned search terms, aliases, autostart behavior, and existing user data.
7. Do not add a third-party dependency to the startup or per-keystroke hot path without a documented reason and benchmark evidence.
8. Do not silently change user-visible behavior, sorting order, search sensitivity, configuration format, or default settings as part of a language migration.

## 4. Target architecture

### 4.1 Layering

Use these conceptual layers. Adjust names to match the codebase once implementation begins, but keep the separation:

```text
+------------------------------------------------------+
|                     QML UI                           |
| Main.qml, ResultDelegate, ActionPanel, SettingsView   |
+--------------------------+---------------------------+
                           |
                           | properties, signals,
                           | invokables, list model
                           v
+------------------------------------------------------+
|             Qt / CXX-Qt presentation adapter         |
| QObject, QAbstractListModel, Qt event-loop boundary   |
| Minimal C++ glue only where required by Qt APIs      |
+--------------------------+---------------------------+
                           |
                           v
+------------------------------------------------------+
|                    Rust core                         |
| Search orchestration | Ranking | Calculator          |
| App index | Desktop entries | Usage/frecency         |
| Launching | File search | Clipboard history         |
+--------------------------+---------------------------+
                           |
                           v
+------------------------------------------------------+
|             Linux / KDE platform integration         |
| D-Bus (zbus) | XDG files | subprocesses | KDE APIs   |
+------------------------------------------------------+
```

The QML layer must remain presentation-focused. Search, ranking, parsing, persistence rules, and process orchestration must not migrate into QML.

### 4.2 Preferred technology choices

| Area | Preferred technology | Notes and constraints |
|---|---|---|
| Core language | Rust stable | Pin the toolchain for reproducible builds. |
| Qt/QML bridge | CXX-Qt | Preferred for Rust-backed `QObject`s, properties, signals, invokables, and Qt inheritance. Validate the exact APIs needed in a proof of concept. |
| D-Bus | `zbus` | Preferred for KRunner and KGlobalAccel after validating existing interface names, signatures, variants, signals, lifecycle, and error behavior. |
| UI | Qt 6 Quick + existing QML | Keep existing QML files and styling. |
| Build | Existing CMake/Ninja plus Cargo integration | Preserve the CMake entry point if practical. CXX-Qt's documented CMake integration currently requires CMake 3.24+, while the project currently declares 3.21; verify and update the minimum only when the integration requires it. |
| Tests | `cargo test` plus CTest/Qt tests | Rust tests cover core behavior; Qt/CMake tests cover integration and UI startup. |

Useful upstream documentation:

- CXX-Qt overview: <https://kdab.github.io/cxx-qt/book/>
- CXX-Qt getting started: <https://kdab.github.io/cxx-qt/book/getting-started/index.html>
- CXX-Qt CMake integration: <https://kdab.github.io/cxx-qt/book/getting-started/5-cmake-integration.html>
- CXX-Qt inheritance and model support: <https://kdab.github.io/cxx-qt/book/concepts/inheritance.html>
- zbus documentation: <https://docs.rs/zbus/latest/zbus/>

CXX-Qt documents support for Rust-backed `QObject`s and Qt inheritance, including `QAbstractItemModel` / `QAbstractListModel` subclassing. Still, prove the model roles, model notifications, QML registration, threading, and build integration that Kestrel specifically needs before migrating `SearchModel`.

### 4.3 Build and dependency policy

- Keep the root CMake build as the user-facing build path unless the proof of concept demonstrates a simpler, reliable alternative.
- Put the Rust crate in a clearly named directory such as `rust/`.
- Commit `Cargo.lock` for this application.
- Pin compatible CXX-Qt crate/tooling versions and record why they were chosen. Do not use floating Git branches or unpinned dependencies in release builds.
- Ensure CMake and Cargo discover the same Qt installation and `qmake` executable.
- Do not introduce an async runtime merely by habit. Select one event-loop integration strategy and ensure asynchronous D-Bus/process work never blocks Qt's GUI thread.
- Keep dependencies minimal, especially in startup and search code. Explain every new dependency in the implementation report.
- Retain a C++ adapter when a Qt API is awkward or unsupported in the selected bridge. The goal is Rust-owned application logic, not zero lines of C++ at any cost.

## 5. Migration roadmap

Complete the phases in order. A phase is not complete because code was written; it is complete only when its exit criteria pass.

### Phase 0 — Baseline, inventory, and behavioral contract

**Goal:** Understand and record what must not change.

Tasks:

- Read `AGENTS.md`, `ROADMAP.md`, `README.md`, the full CMake build, all relevant source files, QML bindings, and current tests.
- Build the unmodified C++ application and run the full existing test suite.
- Record current build commands, test commands, benchmark commands, and any known failing tests.
- Measure cold-open latency, per-keystroke latency, idle RSS, and application scan time on a repeatable setup.
- Capture representative search-result fixtures: exact matches, prefixes, fuzzy matches, aliases, learned terms, frecency ties, empty query, filters, calculator results, KRunner results, and no-result web fallback.
- Record persistent data locations and formats before changing storage code.
- Document current QML-facing properties, signals, invokables, model roles, and object names.
- Identify all D-Bus calls and signals used by the current KDE clients. Record exact service names, object paths, interfaces, method signatures, argument types, return types, and error handling from the implementation and live introspection where available.

**Exit criteria:** The current C++ build and tests have a recorded baseline; performance numbers and behavior fixtures exist; agents can explain the current Qt/QML contract and data formats.

### Phase 1 — Rust/Qt integration proof of concept

**Goal:** Prove the chosen architecture before moving product logic.

Tasks:

- Create a minimal Rust crate under `rust/`.
- Integrate CXX-Qt with the existing CMake project using the official documented approach.
- Expose one small Rust-backed `QObject` to the existing QML engine.
- Prove QML can read a property, call an invokable, receive a signal, and safely receive an update originating from background work.
- Prove the exact Qt version used by the project works with the selected CXX-Qt release.
- Prove `QAbstractListModel` inheritance, row roles, and `dataChanged` / insert / remove notifications in a separate minimal model before touching production `SearchModel`.
- Create a separate D-Bus spike for `zbus`: connect to the session bus, introspect or call a harmless test service, and demonstrate non-blocking integration with the Qt event loop.
- Verify Cargo, CMake, Ninja, qmake, Qt libraries, and generated C++ artifacts work in a clean build directory.

**Exit criteria:** A clean configure/build launches the current QML UI with a Rust-backed object; a Rust-backed list-model prototype works; the D-Bus spike works without blocking the UI. If CXX-Qt or zbus cannot meet a requirement, document the blocker and evaluate a thin C ABI / CXX bridge or a minimal C++ Qt adapter before proceeding. Do not force a broken integration into the main application.

### Phase 2 — Port pure, deterministic logic

**Goal:** Move the easiest and most testable core code first.

Recommended order:

1. `ranker.cpp` → Rust ranking module.
2. `calculator.cpp` → Rust calculator module.

Tasks:

- Reproduce existing public behavior and default constants before improving algorithms.
- Preserve match classes, sensitivity thresholds, tie-breakers, weights, score calculations, match ranges, and result ordering.
- Preserve arithmetic grammar, errors, supported functions, unit-conversion coverage, and date/time interpretation.
- Create table-driven Rust unit tests using the baseline fixtures.
- Add differential tests where practical: run the same inputs through the old C++ implementation and the new Rust implementation, then compare outputs.
- Pay special attention to Unicode and case-folding differences between Qt and Rust, including Turkish dotted/dotless I and other non-ASCII application names. Do not assume `to_lowercase()` is equivalent to Qt case folding.
- Keep all search-path work allocation-conscious and benchmark it with realistic application lists.

**Exit criteria:** Rust tests pass; old and new behavior matches for the baseline fixtures; benchmark results do not regress the 16 ms search budget. The old implementation remains available until downstream integration is verified.

### Phase 3 — Desktop-entry parsing and application indexing

**Goal:** Move application discovery into Rust without changing what users can launch or how fast the index becomes available.

Recommended order:

1. `desktopentry.cpp` → Rust desktop-entry parsing module.
2. `appindex.cpp` → Rust background index service.

Tasks:

- Preserve XDG application directory discovery and precedence rules.
- Preserve parsing and behavior for `Name`, `GenericName`, `Comment`, `Keywords`, `Exec`, `TryExec`, `Categories`, desktop IDs, localized values, and field codes.
- Preserve filtering rules such as missing `TryExec`, `OnlyShowIn`, `NotShowIn`, hidden/no-display entries, and locale modifiers where supported by the current implementation.
- Preserve duplicate resolution and application launch metadata.
- Compute folded/searchable metadata once during background indexing; reuse it while typing.
- Keep filesystem scanning off the GUI thread.
- Do not make the search path read `.desktop` files or perform filesystem checks.
- Test with real-world `.desktop` fixtures and malformed/edge-case files.

**Exit criteria:** The Rust index produces equivalent entries and search metadata; startup scan remains asynchronous and within the 300-file/50 ms target on the baseline machine; typing causes no disk I/O.

### Phase 4 — Persistence and usage learning

**Goal:** Move frecency and learned-term logic without losing user data.

Tasks:

- Port the behavior in `usagestore.cpp` to Rust.
- Preserve the existing on-disk settings format and keys initially. Do not silently replace QSettings/INI data with a new database or delete old files.
- Preserve deferred writes: updates should be buffered and flushed outside the search hot path.
- Preserve the existing frecency half-life and launch weight unless the product owner explicitly changes them.
- Resolve and document the existing learned-term TTL contract: current docs describe a 17-day association window while the project roadmap flags this as something to verify. Inspect the implementation, choose the actual intended behavior, add tests, and keep documentation consistent. Do not guess.
- Add compatibility tests that load existing settings fixtures and verify that Rust reads and updates them without losing fields or history.
- If a future storage-format migration is justified, make it explicit, versioned, reversible where practical, and tested against copies of real-format fixtures.

**Exit criteria:** Existing user data loads correctly; frecency and learned terms behave identically to the agreed baseline; disk writes are deferred and never occur synchronously during typing.

### Phase 5 — KDE and Linux platform services

**Goal:** Migrate platform-facing logic carefully, one service at a time.

Recommended order:

1. `launcher.cpp` and `autostartmanager.cpp` where their behavior can be expressed cleanly in Rust.
2. `filesearchclient.cpp` subprocess coordination.
3. `krunnerclient.cpp` D-Bus integration.
4. `kglobalaccelclient.cpp` D-Bus integration.
5. Clipboard history/business logic, keeping the Qt clipboard boundary if needed.

Tasks:

- Use `zbus` for D-Bus only after verifying the precise interfaces used by the current C++ implementation and the installed KDE/Plasma version.
- Preserve KRunner discovery, runner selection, debounce behavior, asynchronous result delivery, result metadata, errors, and execution semantics.
- Preserve KGlobalAccel registration, shortcut lifecycle, re-registration behavior, and `Meta+Space` toggle semantics.
- Do not invent D-Bus method signatures from memory. Derive the contract from the existing source, KDE documentation, introspection, and tests.
- Never block the GUI thread while awaiting a D-Bus reply or child process.
- Preserve the file-search provider behavior (`fd`, `find`, or other existing backend) and cancellation/debounce semantics. Do not change the provider as part of the language migration.
- Preserve application launch behavior, terminal wrapping, URL handling, desktop-file launching, environment, and error reporting.
- Keep autostart changes user-scoped and idempotent; do not require root privileges.
- For clipboard integration, Qt's `QClipboard` may remain behind a small adapter while Rust owns history, deduplication, snippets, and persistence.
- Keep `iconimageprovider.cpp` as a Qt/C++ boundary initially unless there is a clear, tested reason to move it.

**Exit criteria:** Every migrated service passes integration tests on KDE Plasma 6; no D-Bus/process operation blocks the GUI thread; shortcut, launch, KRunner, file-search, clipboard, and autostart behavior remains intact.

### Phase 6 — Search orchestration and Qt model integration

**Goal:** Move the central search behavior into Rust and expose it to QML through a stable Qt model.

Tasks:

- First split the current large `SearchModel` responsibilities into smaller concepts. Do not translate the full file as a single block.
- Separate search orchestration from the Qt-facing `QAbstractListModel` adapter.
- Move query classification, source selection, ranking orchestration, result grouping, web-fallback timing decisions, and selection/action behavior into Rust where practical.
- Implement the QML-facing list model with CXX-Qt only after the Phase 1 model prototype has passed.
- Preserve the exact QML contract: model role names and value types, properties, signals, invokables, result ordering, selection behavior, and loading/empty states.
- Preserve incremental filtering when a query grows; fall back to a full scan only when required (query deletion, separator/filter/index changes, or empty query, according to current behavior).
- Emit correct row insert/remove/data-change notifications. Avoid full model resets on every keystroke.
- Keep result data ready in memory and avoid expensive conversions or repeated allocations in `data()` / role accessors.
- Preserve the 150 ms web-fallback grace period unless a separately approved product change alters it.
- Keep calculator results local and immediate; do not introduce D-Bus or disk round-trips for local calculations.

**Exit criteria:** Existing QML files work with the Rust-backed model; keyboard interactions and result presentation are unchanged; model updates are correct; the 16 ms keystroke budget is met.

### Phase 7 — Consolidate, remove obsolete C++, and update project guidance

**Goal:** Make Rust the clear owner of application logic and remove migration scaffolding safely.

Tasks:

- Search for duplicate implementations and stale C++ code after each feature is fully migrated.
- Remove a legacy C++ implementation only after Rust parity, integration tests, and runtime behavior are verified.
- Keep the minimal Qt bootstrap and any necessary Qt-specific adapters. Do not remove C++ solely to achieve a zero-C++ badge.
- Update `CMakeLists.txt`, Cargo manifests, install rules, desktop entry, CI, and packaging scripts to build and install the hybrid application reliably.
- Update `AGENTS.md` so its architecture section correctly states that Rust owns application logic and QML is presentation-only. Preserve all existing performance, test, security, and commit rules.
- Update `README.md` with Rust prerequisites and the new build/test instructions. Keep user-facing setup accurate for Fedora and other supported distributions.
- Keep `ROADMAP.md` feature priorities intact unless an explicit product decision changes them. A language migration must not silently reorder feature work.
- Remove obsolete build outputs and generated files from version control; make sure `.gitignore` is correct.

**Exit criteria:** A clean checkout builds and runs using the documented instructions; all tests pass; no production feature depends on the old C++ business-logic implementations; the remaining C++ is documented as Qt/bootstrap glue.

### Phase 8 — Release hardening

**Goal:** Verify the finished migration as a product, not just as a successful compilation.

Tasks:

- Run clean Release and Debug builds where supported.
- Run Rust unit tests, CTest/Qt tests, QML headless startup checks, and manual KDE Plasma 6 smoke tests.
- Re-measure cold open, per-keystroke latency, RSS, application scan duration, and idle CPU usage against Phase 0.
- Test repeated show/hide, multiple launches, shortcut registration, suspend/resume or session restart where relevant, and D-Bus service availability/restart behavior.
- Test missing/invalid `.desktop` entries, unavailable runner services, missing `fd`, malformed settings, and subprocess failures.
- Verify installation and uninstall behavior does not leave unexpected autostart entries or user data behind.
- Verify GPL-2.0-or-later compliance and review all newly introduced dependencies/licenses.
- Perform the repository's secret and personal-data scan before staging, committing, or pushing.

**Exit criteria:** All functional, integration, packaging, security, and performance checks pass. Any known limitation is documented honestly.

## 6. Suggested Rust project layout

Use this as a starting point, not a rigid requirement. Refine it after inspecting the current code and the CXX-Qt build integration.

```text
.
├── CMakeLists.txt
├── AGENTS.md
├── README.md
├── ROADMAP.md
├── RUST_MIGRATION.md
├── qml/                         # Keep the existing QML UI
├── src/                         # Minimal C++ Qt bootstrap/adapters during migration
└── rust/
    ├── Cargo.toml
    ├── Cargo.lock
    ├── build.rs                  # CXX-Qt bridge and QML module build config
    └── src/
        ├── lib.rs
        ├── core/
        │   ├── mod.rs
        │   ├── search/
        │   │   ├── mod.rs
        │   │   ├── ranker.rs
        │   │   ├── calculator.rs
        │   │   └── engine.rs
        │   ├── desktop/
        │   │   ├── mod.rs
        │   │   ├── entry.rs
        │   │   └── app_index.rs
        │   ├── usage/
        │   │   ├── mod.rs
        │   │   └── store.rs
        │   └── results/
        │       ├── mod.rs
        │       └── types.rs
        ├── platform/
        │   ├── mod.rs
        │   ├── dbus/
        │   │   ├── mod.rs
        │   │   ├── krunner.rs
        │   │   └── global_accel.rs
        │   ├── launcher.rs
        │   ├── file_search.rs
        │   ├── autostart.rs
        │   └── clipboard.rs
        └── qt/
            ├── mod.rs
            ├── bridges.rs
            └── search_model.rs
```

Keep pure business logic independent from Qt types wherever practical. Convert between Rust domain types and Qt/QML-facing types at the adapter boundary. Do not make every Rust module depend on CXX-Qt.

## 7. Testing and verification requirements

A migration phase must not be reported as complete unless its relevant checks were actually run. Do not claim tests passed if they were not executed.

At minimum, use the appropriate subset of these checks after each change:

```bash
# Rust formatting and tests
cargo fmt --all -- --check
cargo test --locked

# Static checks (resolve warnings rather than suppressing them blindly)
cargo clippy --all-targets --all-features --locked -- -D warnings

# Existing CMake build and test path
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure

# Headless QML startup check (existing project command)
QT_QPA_PLATFORM=offscreen ./build/kestrel --quit-after-first-frame

# Existing rendering smoke test, when supported by the current build
./build/kestrel --grab /tmp/kestrel.png
```

If the final project changes a command or executable path, update this section and `AGENTS.md` rather than leaving stale instructions.

Testing rules:

- Add tests before or alongside behavior changes.
- Keep old C++ tests until equivalent Rust and integration coverage exists.
- Test edge cases, not only happy paths.
- For ranking and desktop-entry parsing, maintain stable fixtures and test ordering/metadata exactly.
- Test persistence using copies of existing-format settings files; never use a contributor's live settings directory in destructive tests.
- Test D-Bus using mocks or a controlled session-bus service where possible, then run real KDE integration checks.
- Include a regression test for every bug fix.
- Keep a benchmark baseline from Phase 0 and compare after each hot-path migration.

## 8. Agent operating rules

Every coding agent working on this migration must follow these rules:

1. **Read before editing.** Read `AGENTS.md`, this document, `ROADMAP.md`, and the specific files/callers/tests involved in the task. Do not infer implementation details from filenames or this plan alone.
2. **Work in small steps.** One logical change at a time. Keep the repository buildable and tests green at each handoff.
3. **Do not perform a big-bang rewrite.** Never delete the C++ implementation before Rust parity and integration have been demonstrated.
4. **Keep the QML UI.** Do not redesign or replace QML as part of the backend language migration.
5. **Preserve behavior first.** Do not combine migration with unrelated UX, ranking, settings, or feature changes. Propose those separately.
6. **Respect the hot path.** No synchronous disk I/O, blocking D-Bus, blocking subprocess calls, or full-model rebuilds while typing.
7. **Prove library compatibility.** Check current official documentation and the exact versions resolved in `Cargo.lock`; do not copy stale examples blindly.
8. **No speculative APIs.** Derive KDE D-Bus names/signatures and Qt model behavior from current source, official docs, introspection, and tests.
9. **Keep boundaries clean.** Pure Rust core modules should not depend on Qt unless the dependency is genuinely required. QML must not become the business-logic layer.
10. **Dependencies require justification.** Explain why each new crate/tool is needed, its hot-path cost, license, and maintenance status. Pin versions and commit the lockfile.
11. **Measure performance.** For changes touching startup, indexing, ranking, model updates, D-Bus, or process launch, report relevant benchmark commands and actual results.
12. **Preserve user data.** Never reset or overwrite settings, frecency data, aliases, learned terms, or autostart configuration as a shortcut during migration.
13. **Keep documentation synchronized.** Update build instructions, architecture docs, and agent rules when the implementation changes them.
14. **Use English for code comments, documentation, and Conventional Commit messages.** Keep user-visible strings wrapped for translation as required by the existing QML conventions.
15. **Run the secret/personal-data gate.** Before staging, committing, or pushing, scan changed files and the complete diff—including untracked files—for API keys, tokens, passwords, private keys, cookies, session data, webhooks, DSNs, personal contact details, home addresses, machine names, absolute home-directory paths, and sensitive logs/screenshots. Remove or anonymize findings; never commit real secrets or unnecessary personal data.
16. **Do not commit broken code.** No commit while required tests/build checks are failing. Follow the existing Conventional Commit format (`feat:`, `fix:`, `perf:`, `refactor:`, `test:`, `docs:`, `build:`, `chore:`) and make one commit per logical change.
17. **Report honestly.** State what changed, what was tested, what passed, what failed, what was not tested, any performance measurements, and any remaining risks. Never mark unfinished work as complete.

### Required agent handoff format

At the end of each task, provide:

- **Phase/task:** which roadmap item was addressed.
- **Changes:** files added, changed, and removed, with a short explanation.
- **Architecture:** any boundary or dependency decisions made.
- **Verification:** exact commands run and their results.
- **Performance:** before/after measurements when relevant, or state that they were not measured.
- **Data compatibility:** whether existing settings/user data behavior was tested.
- **Remaining work:** blockers, untested paths, and the next smallest task.
- **Security scan:** result of the secret/personal-data scan before staging/commit.

## 9. Definition of done

The migration is complete only when all of the following are true:

- Rust owns the application's core business logic: ranking, calculations, indexing, persistence/usage learning, search orchestration, and the platform services that have been safely migrated.
- The existing Qt 6 / QML interface remains the presentation layer and behaves as before.
- Any remaining C++ is limited to documented Qt/bootstrap/platform glue that is justified by the integration boundary.
- KRunner, KGlobalAccel, application launching, file search, clipboard behavior, autostart, settings, and single-instance behavior work on the supported KDE Plasma environment.
- Existing user settings and usage data are preserved.
- Rust tests, Qt/CTest tests, QML startup checks, and KDE integration checks pass.
- All original performance budgets are met: ≤ 120 ms cold open, ≤ 16 ms per-keystroke update, zero disk I/O while typing, ≤ 80 MB idle RSS, and ≤ 50 ms off-thread scan for a typical 300-entry application set.
- A clean checkout builds and installs using the documented commands.
- `AGENTS.md`, `README.md`, and build/packaging documentation accurately describe the final architecture.
- No known failing tests, unreported regressions, committed secrets, or unnecessary personal data remain.

## 10. Final instruction to agents

**Start with Phase 0. Do not start porting production modules until the baseline is recorded and the CXX-Qt / Qt model proof of concept has passed.** The desired result is a faster, maintainable Kestrel with a Rust core and the current QML experience—not a rewrite for the sake of changing languages.
