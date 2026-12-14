# Standard library dispositions

The [core and package decision](https://github.com/InauguralSystems/EigenScript/issues/1410)
determines where a module belongs. A separate question is whether anything loads it.
The [census](https://github.com/InauguralSystems/EigenScript/issues/1833#issuecomment-7687514430)
lists the 28 consumer commits. Run `bash tools/builtin_usage.sh --modules DIRECTORY ...`
with those checkouts at the indicated default branches. Counts are distinct
consumer files, plus one host caller for each CLI entry point. They omit tests,
examples and vendored files. Runtime-computed paths require separate review.

- **KEEP** means a live dependency. Recheck indirect dependencies when a caller moves.
- **MIGRATE** means a consumer has its own implementation. Compare its behavior before replacing it.
- **MOVE** names a package destination. Keep the module available until a consumer can import that package through the [first package edge](https://github.com/InauguralSystems/EigenScript/issues/2170).
- **REMOVE** marks a candidate for the [separate removal and acceptance run](https://github.com/InauguralSystems/EigenScript/issues/2750). Recheck both the census and imports from retained library modules before deletion.

For the [naming and liveness review](https://github.com/InauguralSystems/EigenScript/issues/1833),
each zero row records why the module remains in this checkout. The exception for
a REMOVE row lasts only through the coordinated removal PR. Its named example
or test must change in that PR to avoid a broken checkout. These files do
not count as consumer demand. MIGRATE rows need the behavior comparisons
below. MOVE rows need their package boundary and importers.

The UI entry point loads `keys`, so it travels with the widgets. The standalone
codecs `base64` and `url` have no package assignment and use the core liveness rule.

| Module | Home | Files | Disposition | Reason |
| --- | --- | ---: | --- | --- |
| `args` | Core | 0 | MIGRATE | Consumer parsers duplicate option handling. |
| `audio` | Audio | 0 | MOVE | Audio helpers depend on the device API. |
| `auth` | HTTP | 0 | MOVE | Server application helpers. |
| `autograd` | ML | 0 | MOVE | First package pair with Tidepool. |
| `base64` | Core | 0 | REMOVE | Update `tests/test_codecs_2361.py` in the same removal. |
| `bcd` | Core | 0 | REMOVE | Update `examples/byte_tools.eigs` in the same removal. |
| `biology` | STEM | 0 | MOVE | Domain mathematics and science. |
| `calculus` | STEM | 0 | MOVE | Domain mathematics and science. |
| `checksum` | Core | 0 | REMOVE | Update `examples/byte_tools.eigs` in the same removal. |
| `chemistry` | STEM | 0 | MOVE | Domain mathematics and science. |
| `complex` | STEM | 1 | MOVE | Domain mathematics and science. |
| `concurrent` | Core | 0 | REMOVE | Update `tests/loader_mt_modules/lm_nsread.eigs` in the same removal. |
| `config` | Core | 0 | REMOVE | Update `tests/loader_mt_modules/lm_nsread.eigs` in the same removal. |
| `contract` | Core | 0 | REMOVE | Update `examples/stem/contract_solver.eigs` in the same removal. |
| `data` | STEM | 0 | MOVE | Domain mathematics and science. |
| `datetime` | Core | 2 | KEEP | Imported by a consumer. |
| `earth_science` | STEM | 0 | MOVE | Domain mathematics and science. |
| `eigen` | Core | 0 | REMOVE | Update `examples/debugger.eigs` in the same removal. |
| `engineering` | STEM | 1 | MOVE | Domain mathematics and science. |
| `experiment` | STEM | 0 | MOVE | Domain mathematics and science. |
| `format` | Core | 2 | KEEP | Imported by a consumer. |
| `functional` | Core | 0 | REMOVE | Update `tests/loader_mt_modules/lm_nsread.eigs` in the same removal. |
| `geometry` | STEM | 0 | MOVE | Domain mathematics and science. |
| `harness` | Core | 1 | KEEP | Imported by a consumer. |
| `http` | HTTP | 0 | MOVE | Server application helpers. |
| `int_vector` | Core | 5 | KEEP | Imported by a consumer. |
| `invariant` | Core | 0 | REMOVE | Update `examples/invariant_arm.eigs` in the same removal. |
| `io` | Core | 0 | REMOVE | Update `examples/stem/greenhouse_controller.eigs` in the same removal. |
| `json` | Core | 0 | REMOVE | Update `tests/loader_mt_modules/lm_nsread.eigs` in the same removal. |
| `keys` | UI | 0 | MOVE | Loaded by the UI entry point. |
| `lab` | STEM | 0 | MOVE | Domain mathematics and science. |
| `linalg` | STEM | 3 | MOVE | Domain mathematics and science. |
| `list` | Core | 1 | KEEP | Imported by a consumer. |
| `log` | Core | 0 | REMOVE | Update `tests/fixtures/log_2247_silent.eigs` in the same removal. |
| `map` | Core | 0 | REMOVE | Update `tests/loader_mt_modules/lm_nsread.eigs` in the same removal. |
| `math` | Core | 0 | KEEP | Loaded by engineering, chemistry and earth_science. |
| `numerics` | STEM | 0 | MOVE | Domain mathematics and science. |
| `observer` | Core | 0 | REMOVE | Update `examples/invariant_arm.eigs` in the same removal. |
| `observer_slots` | Core | 0 | REMOVE | Update `tests/test_observer_slots.eigs` in the same removal. |
| `optimize` | STEM | 0 | MOVE | Domain mathematics and science. |
| `physics` | STEM | 0 | MOVE | Domain mathematics and science. |
| `pkg` | Core | 1 | KEEP | The package CLI loads it. |
| `probability` | STEM | 0 | MOVE | Domain mathematics and science. |
| `queue` | Core | 0 | REMOVE | Update `tests/loader_mt_modules/lm_nsread.eigs` in the same removal. |
| `sanitize` | Core | 0 | REMOVE | Update `tests/loader_mt_modules/lm_nsread.eigs` in the same removal. |
| `set` | Core | 0 | REMOVE | Update `tests/loader_mt_modules/lm_nsread.eigs` in the same removal. |
| `simulation` | STEM | 0 | MOVE | Domain mathematics and science. |
| `sort` | Core | 0 | REMOVE | Update `tests/loader_mt_import.eigs` in the same removal. |
| `state` | Core | 0 | REMOVE | Update `tests/loader_mt_modules/lm_nsread.eigs` in the same removal. |
| `stats` | STEM | 0 | MOVE | Domain mathematics and science. |
| `store` | Store | 0 | MOVE | Document store helpers. |
| `string` | Core | 1 | KEEP | Imported by a consumer. |
| `supervise` | Core | 0 | REMOVE | Update `examples/supervisor_tree.eigs` in the same removal. |
| `sync` | Core | 2 | KEEP | Imported by a consumer. |
| `template` | Core | 0 | REMOVE | Update `tests/test_stdlib_fixes.eigs` in the same removal. |
| `tensor` | ML | 0 | MOVE | First package pair with Tidepool. |
| `test` | Core | 0 | MIGRATE | EigenGauntlet duplicates assertions. |
| `test_runner` | Core | 1 | KEEP | The test CLI loads it. |
| `text_builder` | Core | 1 | KEEP | Imported by a consumer. |
| `ui` | UI | 14 | MOVE | Toolkit entry point used by applications. |
| `ui_anim` | UI | 0 | MOVE | Loaded by the UI entry point. |
| `ui_dnd` | UI | 0 | MOVE | Loaded by the UI entry point. |
| `ui_draw` | UI | 0 | MOVE | Loaded by the UI entry point. |
| `ui_focus` | UI | 0 | MOVE | Loaded by the UI entry point. |
| `ui_layout` | UI | 0 | MOVE | Loaded by the UI entry point. |
| `ui_registry` | UI | 0 | MOVE | Loaded by the UI entry point. |
| `ui_theme` | UI | 0 | MOVE | Loaded by the UI entry point. |
| `ui_w_basic` | UI | 0 | MOVE | Loaded by the UI entry point. |
| `ui_w_button` | UI | 0 | MOVE | Loaded by the UI entry point. |
| `ui_w_container` | UI | 0 | MOVE | Loaded by the UI entry point. |
| `ui_w_data` | UI | 0 | MOVE | Loaded by the UI entry point. |
| `ui_w_dialog` | UI | 0 | MOVE | Loaded by the UI entry point. |
| `ui_w_dock` | UI | 0 | MOVE | Loaded by the UI entry point. |
| `ui_w_input` | UI | 0 | MOVE | Loaded by the UI entry point. |
| `ui_w_menu` | UI | 0 | MOVE | Loaded by the UI entry point. |
| `ui_w_slider` | UI | 0 | MOVE | Loaded by the UI entry point. |
| `ui_w_special` | UI | 0 | MOVE | Loaded by the UI entry point. |
| `ui_w_viz` | UI | 0 | MOVE | Loaded by the UI entry point. |
| `url` | Core | 0 | REMOVE | Update `tests/test_codecs_2361.py` in the same removal. |
| `utf8` | Core | 2 | KEEP | Imported by a consumer. |
| `validate` | Core | 0 | KEEP | The CSV reader in `data` calls `validate.is_number`. Recheck when STEM moves. |

## Consumer migrations

- [Option parsing](https://github.com/InauguralSystems/EigenScript/issues/2750) in EigenGauntlet (`gauntlet.eigs`), EigenMiniSat (`minisat.eigs`) and Tidepool (`tidepool.eigs`) defines `parse_args`. Check positional arguments, repeated options and the end-of-options delimiter against the [library contract](https://github.com/InauguralSystems/EigenScript/issues/2244).
- [Assertions](https://github.com/InauguralSystems/EigenScript/issues/2750) in EigenGauntlet (`src/common.eigs`) take the label first. Adapting `assert_eq` and `assert_true` requires moving it to the final argument and preserving test failure reporting.
- [Drawing and hit testing](https://github.com/InauguralSystems/EigenScript/issues/2750) require a public UI boundary. Tidepool's `src/draw.eigs` records drawing commands in addition to `draw_rect` and `draw_rrect`. EigenOS implements `hit` in `demos/desktop.eigs`. The library helpers `_draw_box`, `_draw_rbox` and `_point_in_rect` are private. Expose the shared behavior and preserve draw-list recording before switching callers.
