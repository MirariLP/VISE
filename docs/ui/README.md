# Native Game UI

Phase 1 of VISE's native Game UI table: one versioned C ABI (`vise_gameui_api_v1`) that reaches the
title's own UI, with Lua bindings in `vise.gameui`. The table always covers every surface; surfaces
whose phase has not landed answer `VISE_ERR_NOT_SUPPORTED`.

This is the native table only. The Luau facade (`scripts/lib/game_ui.luau`) stays optional and is not
required by this bridge.

## Documents

| Document | Contents |
|---|---|
| [C ABI](c-abi.md) | `vise_gameui_api_v1`, result codes, the surface table |
| [HUD notices](hud.md) | types 0,1,3,4,6,7,8,11,12; records, posting, cancel and poll |
| [Prompts and groups](prompts.md) | the prompt manager, choice answers, interaction groups |
| [Pictures](pictures.md) | WIC decode, TxdStore insertion, the asset override and its gate |
| [Pages](pages.md) | the alert screen, our text hook, buttons and polling |
| [Pause and Settings rows](pause-settings.md) | layout-source insertion, the attach walk, Settings switches |
| [Phone](phone.md) | wallpaper (M0), the grid app (M1), the remaining API |
| [Phone comms](phone-comms.md) | one contact for a Contacts row, two-way texts, calls, and notifications |
| [Social feed](social-feed.md) | shared Snapmatic-style phone feed for Luau: profiles, posts, comments, likes, and contact call/text |
| [Radio](radio.md) | the wheel registry, station replacement, the tile picture |
| [UI kit](kit.md) | your own menus, Settings and Help pages, alerts and questions, HUD pieces, a quick-pick wheel, text entry and one shared Mods menu, in the game's own look, drawn with its sprites (Luau); every piece with a picture in the [gallery](gallery.md) |
| [Map blip styles](map.md) | styles of a mod's own: the style search, the filters, holds and hot reload |
| [Wardrobe shop](wardrobe-shop-sdk.md) | Luau helper that registers clothing in the game's wardrobe and clothing store |

## What works now

| Surface | State | Notes |
|---|---|---|
| HUD notices: `tip` (type 4), `toast` (11), `banner` (0), `big` (1), `card` (12), `choice` (7) | implemented | Builds the record with the title's own constructor, fills literal strings, posts through the manager's queue. `choice` posts the type 7 band and puts its answers on prompt-manager prompts. |
| Raw HUD types `hud_show(type, ...)`: 0, 1, 3, 4, 6, 7, 8, 11, 12 | implemented | Types 3 (green bar), 6 (pink line) and 8 (three lines) have their own constructors and field offsets. Type 7 accepts up to four answers. Type 2 is refused by the title's own filter; 5, 9, 10 and 13 have no record/maker. |
| `notice_cancel` / `hud_poll` | implemented | Cancel calls `HUD::_CLEAR_MESSAGE_REQUEST(type, id)` and hides any choice prompts; poll reports a type 7 answer press (1..4). |
| Prompts (`prompt_show`, `prompt_pressed`, `prompt_hide`) | implemented | The title's prompt manager: register, types 7/17, `INPUT_CONTEXT_A`, standard mode, plain-string label, end registration. |
| Interaction groups (`group_show`, `group_poll`, `group_close`) | implemented as prompts | The handbook's group menu never drew; the observed behavior was one plain prompt per choice. Each label is `heading choice`; poll returns 1..count and hides the group, or 0 while none is pressed. |
| Pictures (`picture_load`, `picture_rgba`, `picture_release`) | implemented | Image files and RGBA8 uploads, TxdStore insertion, card picture keys and holder-guarded release. |
| Pages (`page_show`, `page_update`, `page_poll`, `page_close`) | implemented | Alert screen with our text-hook heading and button labels, a literal body, stock background presets and A/B/X/Y/fifth polling. |
| Phone (app, reminder, message, feed, wallpaper, picture) | partial | Wallpaper (M0) and one grid app (M1) are implemented; the rest need their own item writers. |
| Radio station/tile (`radio.station_add/remove/tile_set`) | implemented | Replaces a visible stock slot in the wheel's registry with a station of ours (WKTT index 20 first) and sets its text label and tile picture; byte-checked. |
| Text keys (`text_key`, `text_key_release`) | implemented | A mod's own words for blip and POI labels through the text hook, from a pool of 1024 apart from the bridge's words; a key's words never change for the session. See [C ABI](c-abi.md). |
| Set texts (`text_set`, `text_clear`) | implemented | Words under a hash the mod chooses that can change while shown, from a pool of 4096 hashes apart from the others. Native C ABI only. See [C ABI](c-abi.md). |
| Pause rows (`pause.row_add/row_remove`) | implemented | Up to four rows cloned from Settings' layout source; A opens one alert page per row. Byte-checked, not run. |
| Settings section/rows (`settings.section_add/remove`, `row_add/remove`) | implemented | One section at the end of Display with up to eight bool-switch rows lent from the tab's own rows; `settings_row_poll` reports changes. Byte-checked, not run. |
| Map blip styles (`map.style_add/style_remove`) | implemented | Up to 64 styles of a mod's own: a parent style, a stock sprite and its colours. The title's style search answers them and its filters treat them as their parent. Run in game on the radar and the pause map, through a hot reload. |

Known display limits from the handbook, kept rather than faked:

- Type 3 was posted in the handbook's run and drew a green bar with none of its words; the text
  field is filled but its visibility is unverified here.
- Type 7's four input rows never drew in the handbook's run even with valid actions. This bridge
  leaves the rows empty and uses prompts for the answers, exactly like the handbook's exported
  choice.
- Type 2 is refused by the title's filter (category 0 in the handbook's runs); it is not exposed.

## Verification status

- **Build gate.** Addresses are for `1.0.2.1` only. The core refuses another build string and every
  surface answers `NOT_SUPPORTED`.
- **Byte checks.** Every game function in the table is compared against the running image before it is
  used. The installer logs `game ui address table: hud verified=<n> missing=<n>` and makes no game call
  until every required byte matches. Verified counts are 15/15 HUD (manager, post, allocator, string
  setter, lock, unlock and nine type constructors 0/1/3/4/6/7/8/11/12), 2/2 prompt direct symbols and
  8/8 picture symbols (create, dictionary make/add, register, key exists, slot holders/remove, texture
  release). The TxdStore object's vtable is checked against `0x1461CF7C0` before any picture call.
  The page/text table adds 6/6 symbols (text lookup, alert manager, push, remove, update and the
  button-event handler); both detours are installed only after that check. Text keys add 1/1
  (`DOES_TEXT_LABEL_EXIST`'s body) and are off without it. The picture override adds
  4/4 symbols (store lookup, wrap, ready test, natural size) and a five-site gate byte group; the
  override installs only when all of them match. Radio adds 2/2 symbols (station parser and reader)
  plus the radio vtable check. Phone adds 14/14 symbols (two binding handlers, the field and grid-clear
  handlers, the localized-text handler, the grid writer and notify implementations, lock/unlock); its
  five hooks install only after all fourteen match. Pause adds 7/7 symbols: the six parser/attach/
  send/route entries and `pause.is_panel`. The six core entries are required; a missing
  `pause.is_panel` falls back to the known container vtables instead of disabling the surface.
- **Constructors.** Read from the executable: every implemented type constructor takes only the record
  (`rcx`) and stores its own type immediate before calling the shared base constructor. Fields and
  offsets were confirmed against the script fillers and the code constructors for 0, 1, 3, 4, 6, 7, 8,
  11 and 12.
- **Prompt commands.** The seven prompt commands, `HUD::_CLEAR_MESSAGE_REQUEST` and the prompt polls
  are invoked through the core's native registry, whose entries are accepted only when the handler's
  embedded 64-bit id matches. The two functions called directly (pool lookup and the plain-string
  setter) are byte-checked.
- **Not run in game.** This work was built and byte-checked but not launched with the game. Which
  surfaces are verified by bytes only: all of them. Live HUD, prompt and group verification is the
  next step; treat "implemented" as "address-checked and code-reviewed", not "seen drawing".
- **Not profile-driven yet.** The address table lives in `core/src/game_ui.cpp`, gated by build
  `1.0.2.1` and byte checks. A `hooks.game_ui` profile section with `locate` patterns is the planned
  follow-up; the profile schema and parser are unchanged by this phase.

## Threading

HUD posts and prompt calls run on the game's script thread, which is the thread VISE ticks on inside a
script. A call from the render/UI thread (for example a `vise.ui.on_hud` callback) returns
`VISE_ERR_UNAVAILABLE`; it is never queued and never run late. Title VM objects are never mutated off
that thread.

## Phases

1. **This phase:** C ABI and Lua bindings; HUD types 0/1/3/4/6/7/8/11/12 with cancel and answer polling;
   prompt-manager prompts; groups as prompt-per-choice; byte-checked address table; stubs for the
   remaining surfaces.
2. **Pictures:** card pictures are in. Banner picture pairs and the asset override (phone/radio
   asset-key tiles) remain; those need the type 0 slot layout and the asset-table override hooks.
3. **Pages:** the alert page and its text hook are in. A movie page would need the movie-view path.
4. **Phone:** M0 (wallpaper) and M1 (one grid app) are in: the home object is found by its binding
   command and the grid is written only inside the script's fill window. Reminders, WhatUp and the
   feed need the same guarded writer with their own item classes; the page-object list is not touched.
   Asset pictures are ready.
5. **Pause/Settings:** in. The pause list's layout source is edited before the parser; Settings rows
   are lent bool switches on Display. The lent-switch limit (no link-row action) is documented above.
6. **Radio:** station table and tile picture are in; audio for a new station remains.
7. **Profile:** move the address table into `hooks.game_ui` with `locate` patterns.

If a live run shows the type 7 rows can be made to draw, the prompt-per-answer path can become a
fallback; the rows stay empty until then.

## Source files

- `core/include/vise/game_ui.hpp` — C ABI.
- `core/include/vise/game_ui_runtime.hpp` — core-side runtime (not part of the plugin ABI).
- `core/src/game_ui.cpp` — address table, notice builder, prompt path, groups, picture gates, text
  hook, pages, map styles, stubs.
- `core/src/core_dll.cpp` — install check, hooks, log, Lua bridge binding.
- `plugins/luau/include/vise_luau.h` — `vise_luau_set_gameui_bridge`.
- `plugins/luau/src/plugin.cpp` — `vise.gameui` tables.
- `hosts/test-host/game_ui_tests.cpp` — fake-game notice/types/prompt/group/picture/text/page tests.
- `scripts/examples/game_ui_notice.luau` — Lua notice/prompt example.
- `scripts/examples/game_ui_picture.luau` — 2x2 quadrant picture card example.
- `scripts/examples/game_ui_quadrants.png` — red/green top, blue/white bottom test picture.
- `scripts/examples/game_ui_page.luau` — alert page with A/B polling example.
- `scripts/examples/game_ui_phone.luau` - wallpaper + one grid app, with a retry and an offline/no-bridge path.
- `scripts/examples/game_ui_radio.luau` — station add/tile/remove with a clear NOT_SUPPORTED/offline path.
