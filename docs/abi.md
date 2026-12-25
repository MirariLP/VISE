# C ABI

The public interface is `sdk/include/vise.h`. `vise.hpp` is a header-only C++20 wrapper over the same types. Nothing in the wrapper crosses a DLL boundary as a C++ object: no STL containers, no exceptions, no vtables of our own.

Current version: **1.10** (`VISE_ABI_MAJOR = 1`, `VISE_ABI_MINOR = 10`). ABI 1.10 is strictly append-only and remains backward compatible with compiled ABI 1.0–1.9 plugins. The CMake SDK package version follows the project release. See the [offline release checklist](offline-release-checklist.md) for the package and export checks, and [Natives & Interface Invocation (ABI 1.1)](natives-abi-1.1.md) for the full native dispatch contract.

## Game UI bridge

The native Game UI bridge is a separate versioned table (`vise_gameui_api_v1`) in `core/include/vise/game_ui.hpp`; it does not change `sdk/include/vise.h` or the host/plugin ABI above. Its surfaces, result codes and per-surface entry points are documented in [docs/ui/c-abi.md](ui/c-abi.md).

## Versioning

- `abi_major` must match on both sides. A mismatch is `VISE_ERR_ABI_MISMATCH`.
- Fields are only appended. A host is compatible with a plugin if `host.abi_minor >= plugin.abi_minor` and `host.size >= sizeof(vise_host_api_v1)` as the plugin was compiled.
- A newer plugin on an older host is rejected. The other way around is fine.

Both `vise_host_api_v1` and `vise_plugin_info_v1` start with `size`, then the two ABI integers. Always set `size` to `sizeof` the struct you are filling. `vise_host_compatible()` in the header is the check plugins should run before calling anything else.

## Entry point

Every `.asi` exports:

```c
vise_status_t vise_plugin_init(const vise_host_api_v1 *host,
                               vise_plugin_info_v1 *info);
```

The `name`, `version`, and `author` views written into `info` must stay valid for as long as the module is loaded — string literals are the easy way. The host may copy them, but plugins should not assume it does.
The offline host rejects a metadata view with a null pointer and nonzero length
and runs the optional shutdown after a successful init.

A plugin may export `vise_plugin_shutdown` with the
`VISE_PLUGIN_SHUTDOWN` macro. A cooperating host calls it exactly once when
an init that returned `VISE_OK` is retired, including when its metadata is
rejected. The host passes the original table and keeps the module loaded
through shutdown. Dispatch is paused. The callback can log and unregister
but cannot register new ticks. A failed init must release any resources it
owns before returning.

A plugin may also export `vise_plugin_start_early` with the `VISE_PLUGIN_START_EARLY`
macro (Windows only), for hooks that must be in place before the game reads its startup
files:

```c
VISE_PLUGIN_START_EARLY(const vise_target_image_info_v1 *image);
```

VISE calls it once, as soon as it has found the game in memory. That is seconds before
`vise_plugin_init`, which still runs as usual. There is no host table yet, so the plugin
cannot log or register anything, and it must keep what it needs until init. The game does
not wait for the call, so keep it short. `image` is valid during the call only. VISE skips
it for plugins in package folders, for plugins that import `ViceHook.dll` (also through another DLL), and when
`enable_plugin_watch` is on, because plugins then run from copies. An older VISE ignores the
export, so `vise_plugin_init` must also work without it.

On Windows the calling convention is `__cdecl`. On x64 that is the platform default, so MSVC and Clang agree. Use `VISE_PLUGIN_EXPORT` (or the `VISE_PLUGIN_ENTRY` macro) so the function actually shows up in the export table.

## Strings and handles

`vise_str_view_t` is a borrowed `{data, len}` pair. It is not null-terminated by contract, though passing a C string with `len = strlen(s)` is fine. Unless a function says otherwise, the buffer only needs to live for the duration of the call.

`vise_handle_t` is `{id, generation}`. `id == 0` is never a valid object. Unregistering a stale handle (freed, or reused with a new generation) returns `VISE_ERR_NOT_FOUND`. Do not invent handles on the plugin side.

## Host API

`log`, `register_tick` / `unregister_tick`, `query_capability`, and `register_ui` / `unregister_ui` form the ABI 1.0 surface. Tick callbacks run on the script thread once that hook exists; until then the offline host drives them itself. `query_capability` is how a plugin asks whether `"overlay"`, `"overlay_draw"`, `"script_tick"`, `"natives"`, `"target_image"`, `"events"`, `"fibers"`, `"keyboard"`, `"pause_menu"`, or `"log_read"` is actually live — unknown names come back as `VISE_OK` with `0`, not as an error.

ABI 1.1 appends three native dispatch functions directly after `unregister_ui` on `vise_host_api_v1`, preserving exact offsets and strict backward compatibility for ABI 1.0 plugins:

- `invoke_native(ctx, native_hash, call_ctx)` — invokes a non-zero 64-bit hash-addressed native on the active script thread.
- `invoke_interface(ctx, type_id, method_slot, call_ctx)` — invokes a typed interface virtual-slot method (`type_id != 0`, 0-based `method_slot`) on the active script thread.
- `resolve_native_name(ctx, name, out_hash)` — resolves a canonical native name from the loaded build native map; read-only and valid during both `vise_plugin_init` and tick callbacks.

ABI 1.2 appends two read-only host query functions directly after `resolve_native_name` on `vise_host_api_v1`:

- `is_menu_open(ctx, out_open)` — sets `*out_open` to `1` while a VISE menu or UI capturing input is open, `0` otherwise.
- `target_image(ctx, out_info)` — fills a size-tagged `vise_target_image_info_v1` struct with the matched game image's `base_address`, `image_size`, `coff_timestamp`, and `build` string (returns `VISE_ERR_UNAVAILABLE` when no game image is matched).

ABI 1.3 appends a bidirectional host event bus directly after `target_image` on `vise_host_api_v1` (`query_capability("events")`), bridging native plugins with each other and with Luau scripts (`vise.events`):

- `subscribe_event(ctx, name, fn, user, out_handle)` — subscribes to an exact event name (`1..VISE_EVENT_MAX_NAME_BYTES` UTF-8 bytes without NUL) or `"*"` to receive all host events. Callbacks always run on the script tick thread inside the platform fault guard; subscriptions are removed automatically on plugin shutdown or quarantine.
- `unsubscribe_event(ctx, handle)` — removes a subscription owned by the calling plugin (`VISE_ERR_NOT_FOUND` for stale, foreign, or non-event handles).
- `emit_event(ctx, name, payload_json, flags)` — broadcasts a named event (`"*"` rejected) with an optional UTF-8 JSON payload (`0..VISE_EVENT_MAX_PAYLOAD_BYTES` bytes, empty for `nil`/no payload). Safe from any thread, init, or overlay UI: delivers synchronously when called on the active script tick thread without `VISE_EVENT_EMIT_DEFERRED` (capped at recursion depth 8), and otherwise queues into a bounded thread-safe queue drained on the next script tick. `VISE_EVENT_EMIT_EXCLUDE_SELF` skips subscriptions owned by the emitting plugin. `vise-luau` subscribes with `"*"` and bridges incoming JSON payloads directly to `vise.events.on(...)` listeners (and forwards `vise.events.emit(...)` back to native plugins).

ABI 1.4 appends cooperative script fibers, a public 2D overlay draw surface, and game-window keyboard events directly after `emit_event` on `vise_host_api_v1`:

- `register_script(ctx, fn, user, out_handle)` / `unregister_script(ctx, handle)` / `script_wait(ctx, ms)` (`"fibers"` capability) — spawns and cancels cooperative script fibers on the script tick thread (backed by Win32 fibers on Windows and `ucontext` on Linux), with full native call access and fault isolation. `script_wait(0)` yields until the next tick; `script_wait(ms)` yields for `0..60000` ms.
- `register_hud(ctx, fn, user, out_handle)` / `unregister_hud(ctx, handle)` (`"overlay_draw"` capability) — registers per-frame 2D HUD / custom overlay draw callbacks invoked on the overlay render thread even while the VISE overlay window is closed. Callbacks receive a borrowed `vise_draw_api_v1` table (`viewport_width`, `viewport_height`, `draw_rect`, `draw_rect_outline`, `draw_line`, `draw_text` with scale & alignment, and `measure_text`) backed by the DX12 ImGui overlay with zero ImGui dependency in plugins.
- `register_key(ctx, fn, user, out_handle)` / `unregister_key(ctx, handle)` (`"keyboard"` capability) — registers game-window key press/release callbacks (`vk_code`, `down`, `VISE_KEY_MOD_SHIFT|CTRL|ALT|REPEAT`). Callbacks may run on the game window thread, so plugins should record state or emit a deferred host event rather than calling natives directly. All three surfaces isolate callback faults and automatically clean up registrations on plugin shutdown or quarantine.

ABI 1.5 appends native pause menu callbacks directly after `unregister_key` on `vise_host_api_v1` (`"pause_menu"` capability):

- `register_pause_entry(ctx, desc, out_handle)` / `unregister_pause_entry(ctx, handle)` — registers a custom pause menu entry (`vise_pause_entry_desc_v1`: UTF-8 `label`, required `on_select` callback, optional `on_command` callback, and `user` context). Entries are automatically unregistered on plugin shutdown or fault quarantine, and in-flight callbacks are drained before `vise_plugin_shutdown`.
- `set_pause_page_active(ctx, handle, active)` — marks the entry's custom settings page active (`1`) or inactive (`0`). While active, pause menu router commands (`vise_pause_command_v1`) are delivered to `on_command` first; returning non-zero consumes the command, and returning `0` passes it through to VISE and the game as usual. Only one entry may hold active page ownership at a time.
- `return_to_pause_entry(ctx, handle)` — closes the entry's active settings page and returns to the selected entry in **VISE Plugins** while Pause is open. Back from the list restores focus to the shared native row. Top-level entries return directly to their native row (when called from `on_command` on Back/B, return non-zero to consume the Back command).

The existing `vise_pause_entry_desc_v1.flags` field controls placement without changing the descriptor layout or ABI 1.10 version.

| Flag | Placement |
| --- | --- |
| `VISE_PAUSE_ENTRY_FLAG_NONE` (0) | The full-page **VISE Plugins** list. Existing zero-initialized descriptors, including the 48-byte ABI 1.5 prefix, work unchanged. |
| `VISE_PAUSE_ENTRY_FLAG_TOP_LEVEL` (bit 0) | A dedicated native row with its own icon, such as Quit Game. |

Players can set `pause_plugins_submenu = false` in `vise.ini` to give the first two default entries a native row too. The rest stay in **VISE Plugins**.

The host supports 64 entries in total. The first bundled entry adds one shared native row and the last removal releases it. Dedicated rows still count against the game's native row limit. Hosts configured without the overlay retain individual rows. Other flag bits are invalid. Older hosts may reject bit 0 with `VISE_ERR_INVALID_ARG`.

ABI 1.6 appends game function hooks directly after `return_to_pause_entry` on `vise_host_api_v1` (`"hooks"` capability, Windows x64 inside the game only; see [Game function hooks](hooks.md)):

- `register_hook(ctx, desc, out_handle)` — puts the plugin's `detour` in front of the game function at `desc->target_rva` (`vise_hook_desc_v1`: an offset from the matched game image base, a `detour` with the function's exact signature, an optional `original` output that receives the way to call the function as it was, and optional `expected` bytes the function must start with). The host works out which instructions to move, rewrites relative branches and RIP-relative operands, and refuses a function it cannot move safely (`VISE_ERR_NOT_SUPPORTED`), one that does not start with the expected bytes (`VISE_ERR_NOT_FOUND`), and one a plugin already hooks (`VISE_ERR_ALREADY_REGISTERED`). Safe from any thread. Detours run on the game's calling thread, outside the fault guard.
- `unregister_hook(ctx, handle)` — restores the function (`VISE_ERR_UNAVAILABLE` if it cannot be restored right now; the hook then stays in place). A plugin's hooks are removed automatically on shutdown, hot reload and fault quarantine, before `vise_plugin_shutdown` runs; one that cannot be removed stays in place but calls the original function from then on, so no new call enters the detour. A module that has registered a hook stays loaded for the life of the process.

ABI 1.7 appends host log reading directly after `unregister_hook` on `vise_host_api_v1` (`"log_read"` capability):

- `read_log(ctx, after_sequence, fn, user, out_last_sequence)` — delivers every stored line the host wrote to `vise.log` (from the core and from every plugin) whose sequence is greater than `after_sequence`, oldest first, to `fn(user, sequence, level, message)`. `message` is borrowed for the call and has no `[LEVEL]` prefix or line break. A message with line breaks is stored one line per entry. The host keeps the newest `VISE_LOG_HISTORY_LINES` (512) lines, each cut to `VISE_LOG_HISTORY_LINE_BYTES` (2048) bytes on a UTF-8 boundary, starting before the first plugin loads. Pass `0` to read all of them; `*out_last_sequence` receives the last sequence delivered (or `after_sequence` when nothing is newer), so pass it back next time. A gap between `after_sequence` and the first sequence delivered means older lines left the history unread. Safe from any thread, including `vise_plugin_init`; `fn` runs synchronously on the calling thread outside host locks, and lines it logs arrive on a later call. Returns `VISE_ERR_INVALID_ARG` for a null `fn` and `VISE_ERR_UNAVAILABLE` after the plugin stopped or when the host keeps no history. `vise-console` uses it to show `vise.log` in the console.

ABI 1.8 appends sized, weighted text directly after `measure_text` on `vise_draw_api_v1` (the HUD draw table; check `draw->size >= offsetof(vise_draw_api_v1, measure_text_px) + sizeof(void *)` before calling):

- `draw_text_px(ctx, x, y, text, size_px, weight, r, g, b, a, align)` draws in the overlay's default typeface (Segoe UI) at `size_px` pixels and `VISE_TEXT_WEIGHT_REGULAR`, `_SEMIBOLD` or `_BOLD` (any other value draws regular). Glyphs come from fonts rasterised at, or within an eighth of, the size asked for and at the backbuffer's pixel density, and the origin snaps to whole backbuffer pixels, so small HUD text stays sharp. A weight is rasterised the first time it is asked for and shows from the next frame; until then, and for characters outside Latin-1, Latin Extended-A and General Punctuation, the text is drawn in the regular default font. A `size_px` that is not finite and positive draws nothing.
- `measure_text_px(ctx, text, size_px, weight, out_width, out_height)` measures the same way (`0` for an invalid size).

`draw_text` and `measure_text` also draw the default font from the nearest rasterised size now, so `font_scale` text is sharp too.

ABI 1.9 appends stock pause menu entry icon selection to `vise_pause_entry_desc_v1` (`icon_kind`, `icon_index`, `icon_key`, present when `size >= VISE_PAUSE_ENTRY_DESC_ICON_SIZE`; ABI 1.5 callers keep their 48-byte prefix).

ABI 1.10 appends hardware linear gradients, clip rects, and RGBA canvas/sprite helpers directly after `measure_text_px` on `vise_draw_api_v1` (check `draw->size >= offsetof(vise_draw_api_v1, destroy_canvas) + sizeof(void *)` before calling):

- `draw_rect_gradient(ctx, x, y, w, h, r0, g0, b0, a0, r1, g1, b1, a1, direction)` draws a GPU-interpolated 2-stop linear gradient rectangle (`VISE_GRADIENT_HORIZONTAL = 0` left-to-right, `VISE_GRADIENT_VERTICAL = 1` top-to-bottom). Non-finite coordinates or non-positive width/height draw nothing.
- `push_clip_rect(ctx, x, y, w, h)` / `pop_clip_rect(ctx)` push and pop scissor clip rectangles on the active HUD draw list.
- `create_canvas(ctx, width, height)` / `update_canvas(ctx, canvas_id, rgba, byte_len, stride_bytes)` / `draw_canvas(ctx, canvas_id, x, y, w, h, r, g, b, a)` / `destroy_canvas(ctx, canvas_id)` manage RGBA8 overlay textures so plugins can draw custom icons, button glyphs, and sprites directly in `vise_hud_fn` callbacks without ImGui or DX12 dependencies.

Arguments and return values cross `invoke_native` and `invoke_interface` through the fixed-capacity, allocation-free `vise_native_ctx_v1` struct (`size`, `arg_count` up to `VISE_NATIVE_MAX_ARGS = 16`, `return_count` up to `VISE_NATIVE_MAX_RETURNS = 4`, `flags = 0`, `args[16]`, `returns[4]`). Each 64-bit slot matches an 8-byte RAGE script stack cell (16-byte entity handles and 3D vectors span 2 consecutive slots). Plugins must check `query_capability("natives")` before calling native APIs and may call `invoke_native` / `invoke_interface` only on the active script thread (`VISE_ERR_UNAVAILABLE` during init, overlay UI dispatch, and shutdown). See [docs/natives-abi-1.1.md](natives-abi-1.1.md) for slot encoding rules and error codes.

`ctx` is an opaque host pointer. Pass it back as the first argument of every function in the vtable. The C++ `vise::Host` wrapper (along with `vise::NativeCall`) does this for you. The host table and its context stay valid through plugin shutdown and until all registered callbacks have been cleared.

## What does not belong here

Raw pointers into the game image, engine `scrNativeCallContext` layouts, and internal engine types stay behind the host. A hook names its function by an offset from the image base (`target_rva`), not by a pointer. Native and interface calls cross the boundary strictly through the explicit ABI 1.1 vtable functions and `vise_native_ctx_v1`, never as raw pointers into the game binary.
