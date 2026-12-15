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

## Builtin admissions

The fixed baseline includes internal registrations and optional profiles.
For each addition append a row below explaining why the language or a
runtime guarantee needs it. Leave the baseline intact when retiring a name.

```text
abs acos add append args asin assert atan atan2 audio_capture_close audio_capture_open
audio_capture_read audio_clear audio_close audio_envelope audio_gain audio_mix
audio_music_play audio_music_stop audio_music_volume audio_noise audio_open audio_pause
audio_play audio_play_loop audio_queue_size audio_saw audio_sine audio_square audio_stop
audio_stream_clear audio_stream_close audio_stream_open audio_stream_push
audio_stream_queued audio_sweep audio_volume bit_and bit_not bit_or bit_shl bit_shr
bit_xor buf_copy buf_deinterleave buf_dot buf_fill buf_from_list buf_from_pcm16le
buf_get buf_get_bits buf_len buf_mix buf_peak buf_resample_linear buf_scale_range
buf_set buf_set_bits buf_to_pcm16le buffer byte_buffer ceil channel channel_closed
char_at chr classify clock_unix close_channel clz coalesce concat contains copy_into cos
ctz db_connect db_execute db_query_json db_query_value dict_remove dict_set dir_sync
dispatch divide dot ends_with env_get eprint eval ewrite exe_path exec_capture exit exp
expm1 f64_bits f64_from_bits f64_from_bytes f64_to_bytes file_exists file_sync fill
floor flush fround gather get_at get_observer_thresholds getcwd gfx_blend_mode
gfx_circle gfx_clear gfx_clip gfx_close gfx_delay gfx_fb gfx_font_close gfx_font_open
gfx_image_capture gfx_image_draw gfx_image_free gfx_image_load gfx_image_size gfx_line
gfx_open gfx_point gfx_poll gfx_polygon gfx_present gfx_read gfx_rect gfx_rrect gfx_text
gfx_text_height gfx_text_ink gfx_text_width gfx_ticks gfx_title has_key hex http_cors
http_early_bind http_fetch http_post http_request_body http_request_header
http_request_headers http_respond http_response_header http_route http_route_authed
http_serve http_session_id http_static i16_checked_add i16_checked_mul i16_checked_sub
i16_saturating_add i16_saturating_mul i16_saturating_sub i16_wrapping_add
i16_wrapping_mul i16_wrapping_sub i32_checked_add i32_checked_mul i32_checked_sub
i32_saturating_add i32_saturating_mul i32_saturating_sub i32_wrapping_add
i32_wrapping_mul i32_wrapping_sub i64_checked_add i64_checked_mul i64_checked_sub
i64_saturating_add i64_saturating_mul i64_saturating_sub i64_wrapping_add
i64_wrapping_mul i64_wrapping_sub i8_checked_add i8_checked_mul i8_checked_sub
i8_saturating_add i8_saturating_mul i8_saturating_sub i8_wrapping_add i8_wrapping_mul
i8_wrapping_sub index_of inflate is_dir is_file join json_build json_decode json_encode
json_path keys leaky_relu len list_contains list_index_of list_insert_at list_remove_at
list_truncate load_file log log10 log1p log2 log_softmax ls math_flags matmul matmul_at
matmul_bt max md5 md5_file mean min mkdir mktemp monotonic_ms monotonic_ns multiply
must_not_yield nearest_in_range nearest_in_range_all negative net_accept net_close
net_dial net_listen net_port net_recv net_send norm num num_copy num_type numerical_grad
numerical_grad_cols numerical_grad_rows observe ord path_base path_dir path_ext
path_join pi popcount pow ppu_render_frame print random random_hex random_int
random_normal range read_bytes read_bytes_buf read_line read_text realpath
record_history recv recv_timeout regex_find regex_match regex_replace relu remove_file
rename report reshape round sandbox_run scan_int_tokens scan_ints scatter_add
secure_equals seed_random send set_at set_exit_code sgd_update sgd_update_cols
sgd_update_rows sha256 shape shared_clear shared_delete shared_get shared_has
shared_incr shared_keys shared_set shared_size sign_extend sin softmax sort sort_by
spawn split sqrt starts_with state_at store_close store_collections store_count
store_delete store_drop store_get store_open store_put store_query store_update str
str_from_bytes str_lower str_replace str_upper stream_close stream_open stream_write
subtract sum tan task_alive task_detach task_join task_kill task_recv task_sched_seed
task_self task_send task_sleep task_spawn task_yield tensor_load tensor_save
text_builder_append text_builder_append_line text_builder_new text_builder_to_string
thread_join throw to_int token_name trim try_parse try_recv type u16_checked_add
u16_checked_mul u16_checked_sub u16_saturating_add u16_saturating_mul u16_saturating_sub
u16_wrapping_add u16_wrapping_mul u16_wrapping_sub u32_checked_add u32_checked_mul
u32_checked_sub u32_saturating_add u32_saturating_mul u32_saturating_sub
u32_wrapping_add u32_wrapping_mul u32_wrapping_sub u64_checked_add u64_checked_mul
u64_checked_sub u64_compare u64_div u64_rem u64_saturating_add u64_saturating_mul
u64_saturating_sub u64_to_string u64_wrapping_add u64_wrapping_mul u64_wrapping_sub
u8_checked_add u8_checked_mul u8_checked_sub u8_saturating_add u8_saturating_mul
u8_saturating_sub u8_wrapping_add u8_wrapping_mul u8_wrapping_sub usleep values
vm_run_bytecode write write_bytes write_text zeros zeros_like
```

| Builtin | Why it belongs in core |
|---------|------------------------|
| `same_object` | Only the runtime can distinguish aliases from separate containers with equal contents. |
| `identity_key` | The runtime assigns replay-stable keys without exposing addresses or retaining objects in a user registry. |
| `weak_ref` | A non-owning handle must be cleared by the runtime when reference counting or cycle collection destroys its target. |
| `weak_get` | The runtime drains pending collection candidates and acquires a strong reference before the target can disappear. |
