# Kestrel Rust Migration — Phase 0 Baseline

**Plan:** [KESTREL_RUST_MIGRATION.md](KESTREL_RUST_MIGRATION.md) (Phase 0)
**Recorded:** 2026-12-12
**Codebase commit:** `779f188ef972db74034108363e2d06eacd4ed2c1` (`fix(web): default the web fallback to Google and open the browser reliably`)
**Branch at recording time:** `main` (working tree otherwise clean; no production code changed by Phase 0)

This document is the behavioral contract for the Rust migration. Everything listed here
must not change silently during later phases. Where the code and the docs disagree, the
disagreement is recorded as a finding (§8) instead of being resolved inside the migration.

## 1. Machine and toolchain (measurement environment)

| Item | Value |
|---|---|
| OS / kernel | Fedora, `7.3.8-200.fc44.x86_64` |
| CPU | 12th Gen Intel Core i5-12450HX (12 threads) |
| RAM | 23 GiB |
| Compiler | GCC 16.2.1 (`c++`) |
| CMake | 4.3.0 (project declares `3.21` minimum) |
| Qt | 6.11.2 (`/usr/lib64`, qmake `QT_VERSION`), project requires ≥ 6.6 |
| Rust (present, unused in Phase 0) | rustc/cargo 1.99.1 |
| Build type | `Release` (existing `build/` dir; LTO enabled by CMakeLists) |

## 2. Baseline commands and results

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release   # existing build dir, already configured
cmake --build build                                        # "ninja: no work to do" (tree already built)
ctest --test-dir build --output-on-failure                # 1/1 passed, 0.63 s
./build/tst_core benchmarkKeystrokeLatency -v2             # see §3
QT_QPA_PLATFORM=offscreen ./build/kestrel --quit-after-first-frame   # exits cleanly, no QML warnings
```

- Test suite: single `tst_core` binary, 33 test functions, ~200 `QCOMPARE`/`QVERIFY`
  assertions (`tests/tst_core.cpp`, 978 lines). All passing at baseline; no known failures.
- Headless QML startup produces no warnings on stderr.

## 3. Performance baseline vs. budgets (AGENTS.md §5)

| Metric | Budget | Baseline measurement | Method / caveat |
|---|---:|---|---|
| Cold open (shortcut → first frame) | ≤ 120 ms | **~30 ms** process start → first frame → exit | 5 runs of `--quit-after-first-frame` offscreen: 0.03–0.05 s wall including process spawn/teardown. This is a cold *process* measure, not a warm-toggle KDE shortcut measure (not measurable headless). |
| Keystroke → updated results | ≤ 16 ms | **0.302 ms full scan / 0.030 ms incremental** over 300 synthetic apps | `tst_core benchmarkKeystrokeLatency` (300 temp `.desktop` entries, best-of loop). Well inside budget; re-run after every hot-path port. |
| Disk I/O while typing | 0 | 0 by construction | Index + folded fields are built in the background scan; search path only re-scores in-memory data. No `strace` trace taken in Phase 0. |
| Idle RSS | ≤ 80 MB | **~40 MB peak** | `/usr/bin/time -v` peak RSS 40,648 KB, but the process exits right after the first frame, so this is *not* a long-idle measurement. Re-measure with a running instance in Phase 8. |
| `.desktop` scan (300 files) | ≤ 50 ms, off main thread | **16 ms** for 378 files read → 149 entries, 229 skipped | Timed `scanDesktopEntries()` directly (5 runs, stable 16–17 ms) via a throwaway harness in `/tmp` linked against `libkestrel_core.a`. Runs on a worker thread (`QtConcurrent` in `appindex.cpp`). This machine has 310 system + 46 user `.desktop` files. |

## 4. Behavior fixtures (source of truth: `tests/tst_core.cpp`)

Differential Rust tests in Phase 2+ must reproduce these exactly. Grouped by area:

**Ranking / matcher (`ranker`)**
- Exact beats partial: `fuzzyScore("firefox","firefox") > fuzzyScore("firefox","fire") > 0`.
- Subsequence: `"visual studio code"` matches `"vsc"`; `"dolphin"` does not match `"zzz"`;
  query longer than target (`"ab"` vs `"abc"`) is `kNoMatch` (-1).
- Word start beats mid-word: `"kate editor"/"edit"` > `"mediterranean"/"edit"`.
- Match ranges: prefix match → range `(0,3)`; split match → two ranges in reading order;
  no match → empty. Ranges are suppressed when folding changes string length.
- Threshold (`passesThreshold`, Medium default):
  `score >= 1.5 * (queryLength - skipped - 2) + 4`; High: `score > 2 * (queryLength - skipped)`;
  Low: always true except `kNoMatch`.
- Incremental filtering guard (`canFilterIncrementally`): true only when the query grows by
  exactly one non-separator char (`"fi"→"fir"`); false for empty→char, deletion, char swap,
  separator append (`"f"→"f "`), and multi-word growth (`"a b"→"a bc"`).
- Search-term tiers (`searchTermTier`): exact = 3 (`"ff"/"ff"`), target-starts-with-query = 2
  (`"firefox"/"fire"`), query-extends-term by 1–3 chars = 1 (`"fi"/"fir"`), else 0.
- Frecency: `updatedAnchor` adds 100 points at launch time; decay is exponential with a
  10-day half-life (`kLambda = ln2/10 days`), clamped so the score never drops below 1.0;
  10 days later the score is exactly half.

**Calculator (`calculator`)**
- `2 + 3 * 4` → `14`; `(1 + 2) ^ 3` → `27`; `20% of 50` → `10`; `sqrt(81)` → `9`.
- Bare `42` is *not* a valid calculator result.
- Unit conversions (`10 km to mi`, `100 c to f`, `1 kg in g`) and date/time phrases
  (`today`, `in 3 days`, …) each have dedicated cases (lines 229–274).

**SearchModel integration**
- Incremental filtering end-to-end (line 332): growing query re-scores candidates only.
- Web fallback appears when nothing matches (line 441); grace period is 150 ms
  (`kWebFallbackDelayMs`), default engine Google `https://www.google.com/search?q=%1`.
- Source filters (line 473): `All → Applications → KRunner → Calculator` via Ctrl+P.
- Theme application (line 848): unknown theme names fall back to `dark`.

**Desktop entries (`desktopentry`)**
- `.desktop` parsing (500), folded-field caching (532), hidden/non-`Application` skipping (573),
  `TryExec` gating (597), `OnlyShowIn`/`NotShowIn` (629), locale modifiers `ll_CC@modifier`
  selecting localized names (685), `Exec` field-code expansion `%f %U %i %c %k …` (731),
  executable-name resolution skipping `env`/`VAR=value` prefixes (750).
- Searchable fields: name, desktop-file id, filename, keywords, Exec, generic name,
  categories, comment — all folded **once** during the background scan.

**KDE integration**
- KGlobalAccel: unrelated actions ignored; only `Kestrel`/`togglePalette` emits toggle (760, 777).
- Autostart: enable-with-consent and dismiss-prompt flows (790, 822).
- KRunner: descriptor parsing from `.desktop` metadata (869), disabled/non-D-Bus runners
  ignored (888), results added and `Run` issued over D-Bus (910, using a fake session bus).

## 5. QML-facing contract (must be preserved or adapted 1:1)

QML types are registered via `qt_add_qml_module` URI `Kestrel`, version `1.0`
(`loadFromModule("Kestrel", "Main")`); files at the module root: `Main.qml` (593 lines),
`SettingsView.qml` (372), `ResultDelegate.qml` (99), `ActionPanel.qml` (90),
`Toast.qml` (52), `ShortcutHint.qml` (40).

### `SearchModel` (`QAbstractListModel`, `src/searchmodel.h`)
- Properties: `index` (AppIndex*), `query` (string, bound to the search field text),
  `count` (int), `filter` (`All|Applications|KRunner|Calculator`), `filterLabel`,
  `filterActive`, `webSearchUrl`, `theme`; notify signals per property + `launched(id)`.
- Invokables: `launch(row)`, `nameAt(row)`, `sourceAt(row)`
  (`application|krunner|calculator|web`), `actionsAt(row)` → list of `{id,title,shortcut}`,
  `runAction(row, actionId)`, `nextFilter()`.
- Model roles (exact names QML binds to): `appId`, `name`, `subtitle`, `iconName`,
  `section`, `kind`, `isTerminal`, `source`, `highlightedName` (rich-text highlighted name;
  `ResultDelegate` falls back to `name` when empty).
- Icons resolve through the `image://icon/<name-or-path>` provider
  (`IconImageProvider`, stays C++ initially).
- Incremental row updates (row-range patching) instead of full model resets per keystroke.

### Other QML-visible types
- `AppIndex`: properties `count`, `loading`; invokable `reload()`; signal
  `ready(total, skipped)`. Scan runs via `QtConcurrent::run(&scanDesktopEntries)`; duplicate
  entries: first XDG directory wins.
- `AutostartManager`: used in `Main.qml` for the first-run prompt (see §6).
- `ClipboardStore`: `Q_PROPERTY items`, `addSnippet(name, text)` — **not** instantiated in
  QML today (owned by `SearchModel`); snippets are stored but never surfaced as results.
- Context property `startHidden` (bool) set from `--start-hidden` in `main.cpp`.
- Root object exposes `toggle()` invokable (called from the single-instance socket and the
  global shortcut) and `objectName`-free plain window behavior; focus loss hides the window,
  90 s hidden → query reset.
- CLI surface of the binary: `--toggle`, `--start-hidden`, `--quit-after-first-frame`,
  `--grab <path>`. Single instance via `QLocalServer` named `kestrel-single-instance`.

## 6. Persistent data inventory (preserve byte-compatible formats)

| Data | Location | Format | Notes |
|---|---|---|---|
| Frecency anchors, learned terms, aliases | `$XDG_STATE_HOME/kestrel/usage.ini` (fallback `~/.local/state/kestrel/`) | `QSettings` INI, one group per desktop id: `anchor` (double, Unix s), `openedAt` (qint64), `terms` (string list, max 8, most-recent-first), `alias` | `UsageStore`. Writes deferred: coalesced, one flush ≥2 s after the previous, plus on destruction when dirty. No disk I/O on the search path. |
| Web search URL, theme | `QSettings(IniFormat, UserScope, "Kestrel", "kestrel")` | keys `web/searchUrl` (default Google, must contain `%1` or reset), `ui/theme` (default `dark`; known values validated, unknown → `dark`) | Written synchronously by the setters in `SearchModel`. |
| Autostart prompt state | `QSettings(IniFormat, UserScope, "Kestrel", "Kestrel")`, key `autostartPromptHandled` (bool) | — | **Case differs from the row above** — on this machine both `Kestrel.ini` and `kestrel.ini` exist under the user config dir. Phase 4 must unify deliberately, not accidentally. |
| Autostart entry | `$XDG_CONFIG_HOME/autostart/dev.kestrel.Kestrel.desktop` | desktop file, user scope, idempotent, no root | Written only after explicit user consent. |

No other on-disk state: clipboard history and snippets are in-memory only; nothing is written
to XDG data dirs.

## 7. D-Bus inventory (contract source: implementation; live check 2026-12-12)

### KRunner (`src/krunnerclient.cpp`)
- Discovery (background, `QtConcurrent`): scans `GenericDataLocation` subdirs
  `kservices6`, `kservices5`, `plasma/krunner` for `*.desktop` descriptors where
  `X-Plasma-API` is `DBus`/`DBus2`, `X-Plasma-DBusRunner-Service` is non-empty,
  `X-Plasma-DBusRunner-Path` defaults to `/runner`, `X-KDE-PluginInfo-EnabledByDefault`
  defaults true. Service names ending in `*` are prefix-matched against live bus names.
- Session-bus name list via `org.freedesktop.DBus` `/org/freedesktop/DBus` `ListNames()`;
  live updates via `serviceOwnerChanged` (deprecated Qt signal — note for zbus port).
- Query: async `Match(query)` on interface `org.kde.krunner1` at `<service, objectPath>`,
  80 ms debounce, 120 ms per-runner reply timeout, generation counter drops stale replies,
  max 20 results, stable-sorted by `categoryRelevance` desc then `relevance` desc.
- Match wire struct `(id s, text s, iconName s, categoryRelevance d, relevance d, properties a{sv})`;
  `subtext`/`category` read from properties.
- Run: async `Run(id, "")` (second arg empty context string), fire-and-forget with warning log.
- Live check: `org.kde.krunner` is activatable but not running on this session, so no live
  `Match`/`Run` introspection was possible; the contract above is taken from the source,
  which the fake-bus test (line 910) also pins.

### KGlobalAccel (`src/kglobalaccelclient.cpp`)
- Service `org.kde.kglobalaccel`, path `/kglobalaccel`, interface `org.kde.KGlobalAccel`.
  Live introspection confirmed the used methods exist with these signatures:
  `doRegister(as)`, `getComponent(s) → o`, `setShortcut(as, ai, u) → ai`, `setInactive(as)`.
- Flow: `doRegister((Kestrel, togglePalette, Kestrel, "Toggle Kestrel"))` →
  `getComponent("Kestrel")` → connect to `org.kde.kglobalaccel.Component.globalShortcutPressed(s,s,q)`
  on the returned path → `setShortcut(id, [Meta+Space], flag 1<<1)` (active) and again with
  flag `1<<3` (default). On any failure: `setInactive(id)` and shortcut stays inactive.
- Destructor calls `setInactive` if registered. Live service present on this session.

### Other processes (not D-Bus)
- File search: `fd -F -i …` preferred, else `find <home> -maxdepth 6 …`; 100 ms debounce,
  one subprocess per pause, results via signal (async, never blocks the GUI thread).
- Launch: `QProcess::startDetached` with expanded `Exec`; terminal wrapping per
  `launchCommand()`; terminate via `pkill -f <binary>` (best effort).

## 8. Findings and discrepancies recorded for later phases

1. **Learned-term TTL mismatch.** README (and plan §Phase 4) describe a 17-day association
   window, but the code implements **no expiry**: terms live in `usage.ini` until pushed out
   by the 8-term cap (`usagestore.cpp`). `ROADMAP.md` P1 already flags this. Must be resolved
   explicitly in Phase 4 — not silently "fixed" during the port.
2. **Split settings files.** `SearchModel` uses app name `kestrel`, `AutostartManager` uses
   `Kestrel` — two INI files result. Preserve-then-unify decision belongs to Phase 4.
3. **CMake floor.** Project declares CMake 3.21; CXX-Qt's CMake integration reportedly needs
   ≥ 3.24 (verify in Phase 1). The dev machine has 4.3.0, so this only affects the declared
   minimum and CI.
4. **Qt version spread.** `CMakeLists.txt` requires ≥ 6.6; AGENTS.md says CI builds with
   6.8.3; this machine has 6.11.2. `ROADMAP.md` already notes AGENTS/CI/README disagree.
5. **RSS baseline is a short-lived peak**, not idle RSS (see §3). A proper idle measurement
   with a running warm instance is owed in Phase 8.
6. **Known issues carried over from `ROADMAP.md` §Known issues**: async `SearchModel` results
   guarded by query text only (generation guard needed — note `KRunnerClient` already has one
   internally); clipboard/file rows appended regardless of active filter; snippets never
   surfaced; Wayland keystroke buffering on toggle not implemented; `org.kde.layershell` QML
   plugin not declared in CMake.
7. **`searchmodel.cpp` is 1,160 lines** — the largest file and the migration's center of
   gravity (Phase 6). It must be split by responsibility, not translated wholesale.

## 9. Phase 0 exit criteria

- [x] Current C++ build configured (`Release`, Ninja) and rebuilt with no pending work.
- [x] Full test suite green (1/1, 33 test functions).
- [x] Performance baseline recorded (§3): cold process ~30 ms, keystroke 0.30/0.03 ms,
      scan 16 ms / 378 files, RSS peak ~40 MB (caveats noted).
- [x] Behavior fixtures identified (§4) — pinned by `tests/tst_core.cpp`.
- [x] Persistent data locations/formats recorded (§6), including the two known discrepancies.
- [x] QML-facing contract documented (§5).
- [x] D-Bus contracts recorded from source + live introspection where the service was up (§7).
- [x] No production code changed; `rust/` crate intentionally **not** created (Phase 1 gate).

**Next smallest task (Phase 1, separately approved):** minimal `rust/` crate + CXX-Qt spike —
one Rust-backed `QObject` readable/callable from the existing QML engine, a throwaway
`QAbstractListModel` prototype, and a non-blocking `zbus` spike, all in a clean build dir.
