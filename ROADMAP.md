# Kestrel Roadmap

This file tracks the work derived from the [fuzzel](https://codeberg.org/dnkl/fuzzel) source review.
It is an implementation queue for the product roadmap in `AGENTS.md` §9 — it does not reorder it.
P0 items improve the existing core (features 1–8); P1 items improve ranking and `.desktop`
fidelity; P2 items prepare later roadmap entries (settings, extension API).

Performance items are bound by `AGENTS.md` §5:

- cold open ≤ 120 ms, keystroke → updated results ≤ 16 ms
- zero disk I/O while typing, idle RSS ≤ 80 MB, 300-file scan ≤ 50 ms off-thread

Verify every change with:

```bash
cmake --build build
ctest --test-dir build --output-on-failure
QT_QPA_PLATFORM=offscreen ./build/kestrel --quit-after-first-frame
```

Ranking and `.desktop` parsing changes require tests in `tests/tst_core.cpp`.

## P0 — hot path (in progress)

- [ ] **Folded metadata cache.** Compute case-folded `name`, `GenericName`, `Comment` and
  `Keywords` once in the background index scan; the search path reuses them instead of
  allocating a folded copy per field per keystroke.
- [ ] **Incremental filtering.** When a query grows by one non-separator character, re-score
  only the previous candidate set; fall back to a full scan on deletion, separator changes,
  filter/index changes and empty queries. Patch the model with row ranges instead of
  `beginResetModel()`.
- [ ] **Match highlighting.** Expose the matched character ranges from C++ and render them in
  the result delegate, so the user can see why a row matched.

## P1 — ranking and desktop-entry fidelity

- [ ] Word-boundary, segment-count and first-match-position tie-breakers in the comparator.
- [ ] Configurable search sensitivity; bounded exact-first and typo-tolerant paths.
- [ ] Match `.desktop` filename, `Exec` and `Categories` in addition to the current four fields.
- [ ] `TryExec`, `OnlyShowIn`/`NotShowIn` and locale modifiers (`ll_CC@modifier`) in the scanner.
- [ ] Desktop actions and KRunner `Actions()` surfaced through the Ctrl+K action panel.
- [ ] Learned-term TTL: implement the documented 17-day window or correct the documentation.

## P2 — experience and later roadmap entries

- [ ] Progressive index loading: emit partial results so typing can start before the scan ends,
      with auto-select disabled until every entry is loaded.
- [ ] Central configuration object with `--override` and `--check-config` (roadmap #9).
- [ ] Secondary shortcuts: `execute-or-next`, `insert-selected`, `expunge`, `execute-input`.
- [ ] Bounded debounce for very large result sets (roadmap #10).
- [ ] Process runtime patterns for the extension API: isolated per-invocation state, custom
      exit codes, line/message protocol (roadmap #10).
- [ ] Verify the 120 ms / 16 ms budgets with a repeatable timing command.

## Explicitly out of scope

- fuzzel's Wayland-native renderer, layer-shell code, pixman/fcft/tllist dependencies and IME
  protocol: Qt/QML already provide these, and new hot-path dependencies are forbidden.
- Icon theme traversal: `QIcon::fromTheme` already implements inheritance and `hicolor` fallback.
- dmenu mode as a core feature; only its process-protocol ideas are relevant to roadmap #10.

## Known issues found during the review (not P0)

- `SearchModel` async results are guarded by query text only; a generation guard is needed.
- Clipboard and file rows are appended regardless of the active filter.
- Snippets are stored but never surfaced as results.
- Wayland keystroke buffering/replay on toggle is not implemented.
- CMake does not declare the `org.kde.layershell` QML plugin; AGENTS.md/CI/README disagree on the
  Qt version; README still says no AppImages although the workflow uploads them.
