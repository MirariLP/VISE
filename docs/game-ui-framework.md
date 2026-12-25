# GameUI framework

`scripts/lib/game_ui.luau` is one small facade over the title's own UI surfaces:
the interaction prompt, the hint box, the vertical list menu, text labels,
minimap blips and map points of interest, and read-only radio state, plus the
VISE overlay image and WAV APIs when the build has them.

It is honest about the boundary. Everything below marked **Luau** works today
with the natives VISE already exposes. Everything marked **Native** needs the
future `vise.gameui` bridge described at the end; the facade exposes the same
call shape now and returns a clear `"native bridge not installed"` until then.
No addresses, hooks or guessed natives are added here.

- Quickstart: [below](#quickstart)
- Surface status: [surface matrix](#surface-matrix)
- Full API and provider contract: [API](#api)
- Limits and roadmap: [limits](#limits) and [roadmap](#roadmap)

---

## Quickstart

Put `game_ui.luau` (with `prompt_helpers.luau` and `list_menu_helpers.luau`) in
`scripts/lib/`, then:

```luau
local GameUI = require("game_ui")
local shown = false

-- Call once per tick. It polls live prompts, the list menu and any bridge.
vise.on_tick(function(_dt)
    GameUI.update()

    if shown or not vise.native.available() then
        return
    end
    shown = true -- first tick with natives; the game is in play

    -- The game's hint box (the one notice kind usable without the bridge).
    GameUI.hint("CRATE", "Press A to open it.")

    -- A world interaction prompt with a callback on the tick it is pressed.
    GameUI.prompt_at(120.5, -440.0, 14.2, "OPEN CRATE", function(prompt)
        GameUI.hint("CRATE", "It is open.")
    end)

    -- A page: hint + title list, one callback per pick.
    GameUI.ask({
        title = "CRATE",
        body = "What do you want to do?",
        options = { "Open", { text = "Locked", enabled = false }, "Leave" },
        on_select = function(index, label)
            GameUI.hint("CRATE", string.format("Picked %d: %s", index, tostring(label)))
        end,
    })
end)
```

Call these inside the tick (or from a hotkey handled in the tick), not at load
time: even the Luau surfaces call natives. `GameUI.update` is a no-op offline;
`GameUI.hint`/`prompt`/`menu` return their reason instead of erroring.

`GameUI.close_all()` removes the prompts, list menu, bridge objects, blips and
labels this module made. Call it when the mod turns off.

A runnable demo is
[`scripts/examples/game_ui_tour.luau`](../scripts/examples/game_ui_tour.luau)
(F7).

---

## Surface matrix

`GameUI.capabilities` reports the live answer at script load and again on every
`GameUI.update()`. A value is `"luau"` (works through the existing VISE natives),
`"native"` (the `vise.gameui` bridge supplies it), or `false` (not available).
A surface is `"native"` only when its complete provider set is present; a
partial bridge shows up in the detailed keys (`phone_apps`, `settings_rows`, ...).

| Surface | Usable today | Needs native bridge | Handbook |
| :--- | :--- | :--- | :--- |
| Hint box (`hint`, `notice("hint")`) | **Luau** | - | 7 |
| Notice kinds `tip`, `toast`, `banner`, `big`, `card`, `choice` | - | **Native** (`notice`) | 7 |
| HUD message types/cards (`hud.show`, `hud.clear`) | - | **Native** | 7 |
| Interaction prompt (`prompt`, `prompt_at`, `prompt_on`) | **Luau** | Optional (`prompt`) | 4 |
| Interaction group / menu beside a thing (`group`) | - | **Native** | 4 |
| List menu (`menu`, `close_menu`, `is_menu_open`) | **Luau** | Optional (`menu`) | 5 |
| Hint + list page (`ask`) | **Luau** | Optional (`ask`) | 4, 5 |
| Own page in the title UI (`page`, `close_page`) | - | **Native** | 3 |
| Own Scaleform movie (`movie`, `close_movie`) | - | **Native** | 3 |
| Phone apps/grid (`phone.app`, `phone.open`) | - | **Native** | 6 |
| Phone Contacts (`phone.contact`) | - | Requires `phone_contacts=ready` | 6 |
| Phone reminders (`phone.reminder`) | - | **Native** | 6 |
| WhatUp/messages (`phone.message`) | - | **Native** | 6 |
| Social feed/posts (`phone.post`) | - | **Native** | 6 |
| Phone wallpaper (`phone.wallpaper`) | - | **Native** | 6 |
| Phone pictures (`phone.picture`) | - | **Native** | 6 |
| Pause rows (`pause.row`, `pause.remove`) | - | **Native** | 5 |
| Settings rows/sections (`settings.row`, `settings.section`) | - | **Native** | 5 |
| Radio read (`radio.station`, `radio.genre`) | **Luau** | - | 9 |
| Radio station/tile (`radio.add_station`, `radio.set_tile`) | - | **Native** | 9 |
| Text labels (`set_label`, `label`, `clear_label`) | **Luau** | - | - |
| Minimap blips (`blip`, `remove_blip`) | **Luau** | - | 10 |
| Map categories, POIs and destination (`map.*`, `map.destination.*`) | **Luau** | - | 10 |
| Free-text labels on blips and POIs (`text`) | - | **Native** (`text_keys`) | 10 |
| Map blip styles (`map.style`, `map.remove_style`) | - | **Native** (`map_styles`) | 10 |
| Map blip sprites (`map.sprite`, `map.remove_sprite`) | - | **Native** (`map_sprites`) | 10 |
| Pause-map filter rows & groups (`map.row`, `map.remove_row`) | - | **Native** (`map_rows`) | 10 |
| Overlay image (`image`) | **Luau**, if this build has `vise.ui.draw_image` | - | 8 |
| Overlay sound (`sound`) | **Luau**, if this build has `vise.audio.play` | - | 9 |

Without the bridge `capabilities.notice` is `false` (the six notice kinds are
not installed) and `capabilities.hint` is `"luau"`; with it, `capabilities.notice`
is `"native"` while `capabilities.hint` stays `"luau"`. That is deliberate: the
hint box is not the tip/toast/banner/big/card/choice family and the native table
has no hint kind. The detailed capability keys are
`notice_kinds`, `phone_apps`, `phone_contacts`, `phone_reminders`, `phone_messages`, `phone_feed`,
`phone_wallpaper`, `phone_pictures`, `pause_rows`, `settings_rows`,
`radio_stations`, `text_keys`, `map_styles`, `map_sprites`, `map_sprite_swaps` and `map_rows`. `capabilities.map` is `"luau"` while the blip
natives are available and `false` otherwise.

### Why these surfaces need a bridge

The phone, radio wheel, pause menu, Settings app, HUD message manager and own
pages are not script commands with a safe public surface. The handbook shows
them as title UI-manager objects, data-bound app trees, retained widget lists or
Scaleform pages reached by hooks inside the game's UI code. Driving them from
Luau would mean adding addresses, struct layouts and code patches, and testing
them in-game; that is reverse-engineering work for a separate native PR, not
something this facade can fake. The bridge boundary below is what that PR would
implement.

---

## API

All facade calls are ordinary dot calls (prompt handles use `handle:method`).
`GameUI.hint` is `GameUI.notice` with the hint kind; `GameUI.label` is
`GameUI.set_label`.

### Core

| Call | Returns | Notes |
| :--- | :--- | :--- |
| `GameUI.capabilities` | table | `"luau"`, `"native"` or `false` per surface; refreshed on `update`. |
| `GameUI.update()` | - | Polls prompts and the list menu once, calls a bridge's `update`, and runs callbacks on this tick. |
| `GameUI.close_all()` | - | Bridge `close_all`, then prompts, menu, blips and labels this module made. |

`GameUI.update` must be called once per `vise.on_tick`. It is re-entrancy safe:
a callback may open or close a menu or a prompt. It uses one menu and one hint
at a time, as the title does.

### Notices and the hint box

```luau
GameUI.notice(kind, title, body, opts?) -> id | false?, err?
GameUI.hint(title, body, seconds?) -> id | false?, err?
```

`kind` is `"hint"`, `"tip"`, `"toast"`, `"banner"`, `"big"`, `"card"` or
`"choice"`. Without the bridge only `"hint"` works, through
`VISE::_SHOW_HINT`; every other kind returns `false, "native notice types not
installed"`. The native adapter accepts a picture path or key for `card`.
For `choice`, pass one to four answer labels as strings or `{ text = "..." }`
rows. Native answers cannot be disabled and have no custom hold duration.

```luau
local id, reason = GameUI.notice("choice", "Route", "Pick a stop", {
    seconds = 8,
    answers = { "Beach", "Downtown" },
    on_answer = function(slot, notice_id)
        vise.log("Notice " .. notice_id .. " picked " .. slot)
    end,
})
```

Call `GameUI.update()` each tick. The callback receives the one-based answer
slot and notice ID once. Clearing a notice, closing GameUI or reaching the
timeout removes its prompts without firing the callback. Choices use one
script timer each and default to eight seconds when `seconds` is zero or absent.
Call `GameUI.close_all()` before clearing all script timers. Without a callback
you can read the answer yourself with `vise.gameui.hud_poll(id)`.
`GameUI.hud.show("choice", ...)` accepts the same options.

The hint is UTF-8, at most 255 bytes per buffer, with no control characters.
`seconds` is 0..60 (0 means leave it up); the hint default is 6. `ask` uses 8.
There is no unverified "clear hint" native, so a hint left up is allowed to
expire; `close_all` does not force it away.

### Interaction prompts

```luau
GameUI.prompt(opts) -> handle?, err?
GameUI.prompt_at(x, y, z, text, on_press?) -> handle?, err?
GameUI.prompt_on(entity, text, offset?, on_press?) -> handle?, err?
GameUI.group(opts) -> handle?, err?
```

`opts` is `{ text = string, at = { x, y, z } | entity = <16-byte handle>,
offset = { x, y, z }?, on_press = function(handle)? }`. Give `at` or `entity`,
not both. A world point cannot be `0, 0, 0`. `on_press` runs from
`GameUI.update` on the tick the game reports the press.

A handle has:

```luau
handle:remove() -> boolean, err?
handle:set_text(text) -> boolean, err?
handle:exists() -> boolean
```

A prompt belongs to the game script VISE was ticking in; when it disappears
(for example on a save load) `exists` turns false and `update` drops it. Remove
your prompts when the mod turns off.

`group` is the title's interaction menu beside a thing. It takes
`{ heading, at | entity, offset?, options = { { text, enabled?, on_select } },
on_cancel? }`. It is bridge-only: without `vise.gameui.group` it returns
`nil, "native interaction groups not installed"`.

### List menu and pages

```luau
GameUI.menu(rows, opts) -> boolean, err?
GameUI.close_menu()
GameUI.is_menu_open() -> boolean
GameUI.ask(opts) -> boolean, err?
```

Rows are 1..12 of:

- a string of your words,
- a game text label as its joaat number,
- `{ text = words_or_label, enabled = false }` for a greyed row.

`opts` is `{ highlight?, stay_open?, on_select, on_cancel? }`. `on_select`
receives `(row, label)` once per pick; `label` is the original string or label
hash. `on_cancel` runs on B. A pick closes the menu unless `stay_open` is true.
`"blocked"` (A on a greyed row) is ignored by the facade.

The built-in `menu` and `ask` use the game's HUD list via
`list_menu_helpers`. Custom row text colour and menu or row text scale are
unsupported on 1.0.2.1. The game supplies the greyed style for
`enabled = false`; inline RAGE tokens and Scaleform HTML colour/size markup
are unverified in this list. See [the game's list menu](luau-cookbook.md#7-the-games-list-menu).

`ask` adds a hint (default 8 seconds) above the menu:

```luau
GameUI.ask({
    title = "GARAGE",
    body = "Choose a car.",
    seconds = 8,
    options = { "Sedan", { text = "Locked", enabled = false }, "Leave" },
    on_select = function(index, label) ... end,
    on_cancel = function() ... end,
})
```

`on_select` is called once. On cancel, the hint is left to expire.

Only the title's one HUD list exists: `menu` replaces a list this module has
open, and the game cannot tell us if another script replaced ours. Close your
list when the reason for it goes away. No native reads the highlight back, so
`list_menu_helpers` follows the d-pad itself.

### Own pages and movies

```luau
GameUI.page(opts) -> id?, err?
GameUI.close_page(id) -> boolean, err?
GameUI.movie(opts) -> id?, err?
GameUI.close_movie(id) -> boolean, err?
```

Bridge-only. `page` is the title's alert screen: heading, literal body, 1..5
buttons and one of its six backgrounds, drawn by the title. `movie` is a
Scaleform movie and is not installed yet. `page` takes
`{ id?, title?, body?, buttons?, priority?, background?, on_button? }`; buttons
are labels (or `{ text = ... }`), `priority` is 0..255, `background` is 1..6 (0 = none), and
`on_button(slot)` gets the pressed slot 1..5 and the page closes on that press.
If the native host temporarily refuses a page or group close, `GameUI.update()`
retries cleanup without delivering more selections. Pages and groups created
inside selection callbacks start polling on the next update.
`movie` takes `{ name, x?, y?, w?, h?, on_close? }`. `movie` returns
`"native movies not installed"` today.

### HUD messages

```luau
GameUI.hud.show(kind, title, body, opts?) -> id | false?, err?
GameUI.hud.clear(id) -> boolean, err?
GameUI.hud.status(id) -> "queued" | "shown" | "done" | nil, err?
GameUI.hud.empty() -> boolean, err?
```

Bridge-only for the HUD message manager's types and cards. `hud.show("hint", ...)`
falls back to the hint box, the same as `GameUI.hint`. The built-in native
adapter cannot query queue status. `hud.status` returns `nil` and `hud.empty`
returns `false`, both with an explanation. Other providers may expose status.

### Phone (bridge-only)

```luau
GameUI.phone.app(opts) -> id?, err?
GameUI.phone.contact(opts) -> id?, err?
GameUI.phone.open(app) -> boolean, err?
GameUI.phone.reminder(opts) -> id?, err?
GameUI.phone.message(opts) -> id?, err?
GameUI.phone.post(opts) -> id?, err?
GameUI.phone.wallpaper(opts_or_path) -> boolean, err?
GameUI.phone.picture(opts) -> id?, err?
GameUI.phone.remove(kind, id) -> boolean, err?
```

`kind` for `remove` is `"app"`, `"contact"`, `"reminder"`, `"message"`,
`"post"` or `"picture"`. Option shapes are in the provider contract below.

Apps that don't fit in the home grid's free slots go on pages of up to 16 (one
fewer for each stock app the game shows greyed out), up to 32 apps. Down on
the bottom row shows the next page and Up on the top row the one before (arrow
keys, a controller's D-pad or left stick), landing in the same column. Accept
launches an app through its existing `on_open` callback.

For a companion device, use `vise.gameui.phone.home_apps()`, `unlocked_apps()`,
`selected_app()` and `home_status()` on a script tick. Use `open_app(id_or_name)`
for ordinary custom apps while home inputs are enabled. `messages()` reads
saved message and thread hashes. Direct stock launch and reminder reads
remain unavailable on 1.0.2.1. See the [phone API and verification notes](ui/phone.md#reading-the-phone-from-a-script-tick).

`vise.gameui.phone.screen_state()` returns a `ViseGameUiPhoneState` (or `false`
and a reason). Fields match `vise_gameui_phone_state_v1`: `home_active`,
`home_fill_active`, `native_overlay_busy`, `focused_app_id`,
`focused_app_kind` (`"none"` / `"vise_app"` / `"native_overlay"` / `"stock_app"`),
`focused_tile_id`, `focused_slot`, `home_fill_generation`,
`home_clear_generation`, `home_change_generation`, `overlay_token`, and
`overlay_label`. Safe on the script tick and on UI/HUD callbacks.

`vise.gameui.phone.overlay_set(token, active, label?)` claims (`active = true`,
non-zero `token`, optional label of 0..63 UTF-8 bytes) or releases
(`active = false`) overlay ownership of the phone home screen. It returns
`true`, or `false` and a reason. The C entry is
`phone_overlay_set(ctx, token, active, label)` on `vise_gameui_api_v1`.

Check `GameUI.capabilities.phone_contacts == "native"` before registering a
contact. The bridge advertises `phone_contacts=ready` only when the required
symbols and hooks are available. Otherwise registration can return
`nil, "not_supported"`. Selection events identify the custom contact row.
[Phone Contacts findings](re-deep/phone-contacts-1.0.2.1.md)

A provider that supports Contacts returns a numeric id from
`GameUI.phone.contact({ name, subtitle?, picture?, on_call? })`. Pass that id
as `opts.id` when updating the registration. `picture` is a picture key.
`GameUI.update()` polls active registrations and invokes `on_call(id)` once
per consumed event. `GameUI.phone.remove("contact", id)` and
`GameUI.close_all()` release registrations. Raw Luau callers can use
`vise.gameui.phone_contact_add(name, subtitle?, picture?, id?)`,
`vise.gameui.phone_contact_remove(id)` and `vise.gameui.phone_contact_poll(id)`.
The raw poll returns the called id or `0` while idle.

### Pause and Settings (bridge-only)

```luau
GameUI.pause.row(opts) -> id?, err?
GameUI.pause.remove(id) -> boolean, err?
GameUI.settings.row(opts) -> id?, err?
GameUI.settings.section(opts) -> id?, err?
GameUI.settings.remove(id) -> boolean, err?
```

### Radio

```luau
GameUI.radio.station() -> u32?, err?    -- AUDIO::_GET_PLAYER_RADIO_STATION_HASH
GameUI.radio.genre() -> i32?, err?      -- AUDIO::GET_PLAYER_RADIO_STATION_GENRE
GameUI.radio.add_station(opts) -> id?, err?
GameUI.radio.remove_station(id) -> boolean, err?
GameUI.radio.set_tile(station, opts) -> boolean, err?
```

Read is Luau and works now. Adding a station, its name/tile, or its track list is
bridge-only: 1.0.2.1 has no string station setter in the exposed native set.

### Labels, blips, image and sound

```luau
GameUI.set_label(label, words) -> boolean, err?   -- label: name or joaat
GameUI.clear_label(label) -> boolean
GameUI.label = GameUI.set_label

GameUI.blip(opts) -> id?, err?
GameUI.remove_blip(id) -> boolean

GameUI.image(path, x, y, w, h, r, g, b, a) -> boolean
GameUI.sound(path) -> boolean
```

`set_label` words are 1..511 bytes (`VISE::_SET_TEXT_LABEL`, `text_label_max`), no control characters. Words stay until
cleared or the game exits; `close_all` clears labels this module set.

`blip` takes exactly one of `coords = { x, y, z }` or `entity = <16-byte
handle>`, plus optional `style` (default `0x85C4987B`), `color`, `sprite` and
`scale`. `color`/`sprite` are joaat hashes. `remove_blip` passes the id through a
4-byte buffer because `MAP::REMOVE_BLIP` takes an `i32*` out-ref and zeroes it.
`MAP::REMOVE_BLIP` only removes a blip the calling game script made, and VISE's
ticks run under more than one script. A blip the game left in place on the
tick of the call is tried again on every `GameUI.update` and goes on the next
tick under the script that made it, so `remove_blip`, `map.remove_poi` and
`map.clear` answer `true` for it. A script that unloads before that tick
leaves the blip on the map.

A blip can carry a label. `label` is a stock game text label name (hashed
with `vise.joaat`) or `u32` hash, as on POIs; `text` is the blip's own words
(see free-text labels below). Give one or neither; a `label` that is neither a
name nor a `u32` is refused.

`image` draws through `vise.ui.draw_image` from a `vise.ui.on_hud` /
`vise.ui.on_menu` callback, not from the tick. `sound` calls `vise.audio.play`.
Both return `false` when this build does not have the API.

### Map: categories, POIs and blips

```luau
GameUI.map.blip(coords, opts?) -> id?, err?
GameUI.map.remove_blip(id) -> boolean, err?
GameUI.map.category(name, opts?) -> boolean, err?
GameUI.map.poi(name, coords, category, opts?) -> id?, err?
GameUI.map.remove_poi(id) -> boolean, err?
GameUI.map.clear(category?) -> boolean, err?
GameUI.map.list_categories() -> { string }
GameUI.map.list_pois() -> { { id, name, coords, category } }
GameUI.map.open() -> boolean, err?
GameUI.map.close() -> boolean, err?
GameUI.map.destination.is_active() -> boolean
GameUI.map.destination.get() -> MapCoords?
GameUI.map.destination.set_coords(coords) -> boolean, err?
GameUI.map.destination.set_blip(blip_id) -> boolean, err?
GameUI.map.destination.set_poi(poi_id) -> boolean, err?
GameUI.map.destination.clear() -> boolean, err?
GameUI.map.style(name, opts?) -> style?, err?        -- native
GameUI.map.remove_style(name) -> boolean, err?       -- native
GameUI.map.sprite(name, opts) -> sprite?, err?       -- native
GameUI.map.remove_sprite(name) -> boolean, err?      -- native
GameUI.map.row(name, opts) -> row?, err?             -- native
GameUI.map.remove_row(name) -> boolean, err?         -- native
```

`map.style` makes a blip style of the mod's own and returns its hash, to pass as
`style` to `map.blip`, `GameUI.blip` or `map.category`: `parent` (a style of the
title's, default `BLIP_STYLE_SAFEHOUSE`), `sprite` (a stock sprite hash or a
custom sprite hash from `map.sprite`), `sprite_color` and `frame_color`
(`0xRRGGBB`), `size` or `scale` (`0.5..2.0`, default `1.0`), and an optional
`category` hash from `map.row`. `map.sprite` bakes an
image (`image` path under `scripts/` or raw `rgba`/`width`/`height`) into a
built-in shape (`circle`, `rounded`, `diamond`, `hexagon`, `shield`, `pin`),
custom PNG silhouette, stock frame (`safehouse`, `bank`), or bare square
(`none`), with `fit`, `rim`, `rim_color` and `ground` options (`GameUI.capabilities.map_sprites`).
`map.swap_sprite(stock, name)` makes one of the title's own sprites, such as
`"BLIP_EMOJI_TEMPERAMENT_01"`, draw a sprite made by `map.sprite` everywhere the title uses it
(`GameUI.capabilities.map_sprite_swaps`); a `nil` name puts the title's own back.
Use `map.row(name, { label = "Shops" })` for a pause-map filter row. Pass its hash
as `parent` to another `map.row` to create a nested group. With a custom `category`
and no explicit style parent, a blip appears only under its custom row or group.
Each script keeps the same hash for a given name across hot reloads. Different
scripts can reuse names independently. `GameUI.close_all` removes the script's
blips, then its styles, rows and sprites. Unloading releases any remaining holds.
Styles and sprites each have room for 64 names and 256 looks per session. See [docs/ui/map.md](ui/map.md).

`map.blip` is `GameUI.blip` with `coords` first; `opts` takes the same
`style`, `color`, `sprite`, `scale`, `label` and `text` options.
`map.category` registers or overrides a category: `label` (a stock game text
label name or `u32` hash), `text` (free text; not with `label`), `sprite`,
`style`, `colour` (also accepted as `color`) and `scale`. Setting `text` clears
the category's `label`, and setting `label` clears its `text`. Fields left out
keep their current value. `map.poi` names a point in a category; `opts.label` or
`opts.text` (not both) overrides the category's label, and `opts.persist`
(default `true`) saves it. A point with neither shows the category's label, if
it has one.

Built-in categories and their verified hashes:

| Category | Style | Colour | Sprite |
| :--- | :--- | :--- | :--- |
| `shops` | `BLIP_STYLE_WAYPOINT` `0x85C4987B` | `COLOR_YELLOW` `0x96085F9C` | none |
| `services` | `BLIP_STYLE_WAYPOINT` `0x85C4987B` | `COLOR_WHITE` `0x41DD2EAF` | none |
| `activities` | `BLIP_STYLE_WAYPOINT` `0x85C4987B` | `COLOR_RED` `0x333FC632` | none |
| `collectibles` | `BLIP_STYLE_WAYPOINT` `0x85C4987B` | `COLOR_YELLOW` `0x96085F9C` | none |
| `custom` | `BLIP_STYLE_WAYPOINT` `0x85C4987B` | `COLOR_WHITE` `0x41DD2EAF` | none |

`BLIP_STYLE_WAYPOINT` is the player waypoint style the game loads from its map
metadata (read from `[g_minimapMgr+0x118]`); it is the one style proven to draw
a world marker. `BLIP_STYLE_NORTH` is the radar compass and
`BLIP_STYLE_DEBUG_PINK` is debug-only: both return a handle but draw nothing.
Besides it, a style of a mod's own whose parent is the safehouse style
(`0xFA79D23F`) draws on the pause map and the radar: `map.style` makes one (see
[Map blip styles](ui/map.md)); the categories above keep `BLIP_STYLE_WAYPOINT`.
The three colours were read out of the binary (passed to
`HudColorMgr::GetColorByHash`). No shop, service or activity sprite hash is
verified in 1.0.2.1; the only verified sprites are the four compass sprites
(`BLIP_COMPASS_NORTH` `0xE6BBF69D`, `..._SOUTH` `0xD2A0A319`, `..._EAST`
`0xB1974EAE`, `..._WEST` `0x490F931E`). Those are not POI icons, so the built-in
categories set no sprite. Pass your own verified hash to `map.category` if you
have one.

Verified blip natives used or documented (build 1.0.2.1):

| Native | Hash | Signature | Use |
| :--- | :--- | :--- | :--- |
| `MAP::BLIP_ADD_FOR_COORDS` | `0x09692FFDAAB262AC` | `u32,v3->i32` | blip at a point |
| `MAP::BLIP_ADD_FOR_ENTITY` | `0x2591839EDC08B3D0` | `u32,h,u32,i32,v3,b->i32` | blip on an entity |
| `MAP::BLIP_ADD_FOR_RADIUS` | `0x15C345EFBC2ED6F4` | `u32,v3,f32,b->i32` | radius blip (not used) |
| `MAP::REMOVE_BLIP` | `0xB8555AB50D3C3625` | `u64->` | 4-byte out-ref |
| `MAP::DOES_BLIP_EXIST` | `0xBF7F4C4E327D05E8` | `i32->b` | re-add check at the origin |
| `MAP::GET_BLIP_COORDS` | `0x684259FCDFE3CE68` | `i32->v3` | re-add check |
| `MAP::SET_BLIP_SPRITE` | `0xF812ADA38B08B2CD` | `i32,u32,b->` | sprite hash |
| `MAP::_BLIP_SET_STYLE` | `0x67B53D6E12269B48` | `i32,u32->b` | style hash |
| `MAP::_BLIP_OVERRIDE_COLOUR` | `0xB8122E322D15FD34` | `i32,b,i32->b` | colour hash |
| `HUD::SET_BLIP_SCALE` | `0x84D05DA82C78BBE9` | `i32,f32->b` | scale |
| `MAP::_BLIP_SET_TEXT_BY_HASH` | `0xDDBB343E2839E45E` | `i32,u32->` | name/label |
| `MAP::_BLIP_OVERRIDE_FLASHING` | `0x432C7F795B63E048` | `i32,b,b->b` | flashing (not used) |
| `MAP::_PLAYER_ADD_ROUTE_TO_BLIP` | `0x0CC0B6F6B3F609C7` | `i32,i32->` | destination on blip (`kind = 0`) |
| `MAP::_SET_VERTICAL_INDICATOR_ON_BLIP` | `0xB4FE99E6417FB9C0` | `i32,b->b` | short range (not used) |
| `HUD::_SET_NEW_WAYPOINT_AT_COORD` | `0x43D5F41AED047FF0` | `f32,f32,f32,i32->` | coordinate destination (unpacked `f32`) |
| `MAP::IS_WAYPOINT_ACTIVE` | `0x3954A11BDFD4E440` | `->b` | destination active check |
| `MAP::_GET_WAYPOINT_COORDS` | `0x3C0878C4D64CF2F8` | `->v3` | destination coordinates |
| `MAP::SET_WAYPOINT_OFF` | `0xFDF2CBC60573BE17` | `->` | clear destination |

`opts.label` is a game text label, not free text: a `u32` hash or a label name
hashed with `vise.joaat`, which shows nothing unless the title already has that
label. `GameUI.set_label` can only rewrite labels the game already has.

**Free-text labels.** For arbitrary words, pass `text = "..."` (UTF-8, 1..255
bytes, no control characters). It needs the native bridge's text lookup hook
(`capabilities.text_keys == "native"`); without it `text` returns an error
instead of hashing the words. The words get a key from `vise.gameui.text_key`,
which the blip holds until it is gone: `remove_blip`, `map.remove_poi`,
`map.clear` and `close_all` give it back once the title removed the blip, and
the blip is still tracked (with its key) when the title refused, so the next
`GameUI.update` or `close_all` tries again. Reload and removal also attempt
cleanup. Blips the title still refuses to remove keep their words.

`text` is for names: a place's or a point's own words, not a value that
changes (a distance, a countdown, a score). Each different text keeps its key
and its words until the game exits, because the title may still be reading them
after the blip is gone, so every new text uses up one of 1024 keys for the rest
of the session. The same words again (another blip, a reload) reuse their key.
The 1024 are labels' own, apart from the bridge's page, row and station words,
so a full pool affects labels only. Past it, `vise.gameui.text_key` returns
`false, "out_of_memory"` and a blip or POI with new `text` returns `nil` and
that reason; words that have a key still get it, and blips placed already keep
their words.
Raw `vise.gameui.text_key` callers that unload without releasing also leave
their key referenced for the session.

**Changing words under a hash you choose.** `text_key` never changes the words
behind a key. `text_set` serves UTF-8 (1..255 bytes, no control characters)
under a caller-chosen hash, or replaces words it already serves. The first set
of a hash claims one of 512 session slots and runs on the script thread; later
sets work on any thread and keep the previous buffer until the set after it.

Luau (`sdk/luau/vise.d.luau`):

```luau
local ok, err = vise.gameui.text_set(hash, text) -- (hash: number, text: string) -> (boolean, string?)
local cleared, clear_err = vise.gameui.text_clear(hash) -- (hash: number) -> (boolean, string?)
```

`vise.gameui.text_set(hash, text)` returns `true` when the words are served.
It returns `false` and a reason for hash `0`, a hash the title already has
text under, a hash VISE owns, or once 4096 hashes are claimed. The hash is
cleared when the script unloads. `vise.gameui.text_clear(hash)` stops serving
a hash this script set and returns `false` plus a reason when it was not.

On `vise_gameui_api_v1` the C calls are `text_set(ctx, hash, text)` and
`text_clear(ctx, hash)`. `text_set` returns `VISE_ERR_INVALID_ARG` for hash
`0`, a hash the title already has text under, or a hash VISE owns, and
`VISE_ERR_OUT_OF_MEMORY` once 4096 hashes are claimed. `text_clear` returns
`VISE_ERR_NOT_FOUND` when the hash was not served. A later `text_set` reuses
the same slot. See [C ABI](ui/c-abi.md).

### Renaming the game's own words

`vise.gameui.text_override(hash, text)` is `text_set` for a hash the game has
words under too: the game shows yours until `text_clear(hash)` or until the
script unloads, then its own again. Screens read their words when they build,
so set them before the screen opens and clear them once it is gone. Only
hash `0` and VISE's own hashes are refused. The C call is
`text_override(ctx, hash, text)`.

```luau
-- The phone's Settings rows while a screen of yours is up.
vise.gameui.text_override(0xBF03BCA5, "Police") -- SETTINGSAPP_WALLPAPER
-- ...
vise.gameui.text_clear(0xBF03BCA5) -- "Wallpaper" again
```

### Taking a stock phone row's presses

`vise.gameui.phone.select_watch(hash, on?)` takes the phone's Select events
whose parameter is `hash` from the game: the stock row that sends it does
nothing, and `vise.gameui.phone.select_poll(hash)` returns its presses since
the last poll. Settings rows send the joaat of their row name:
`WALLPAPER` `0xE4985CC2`, `RINGTONE`, `PLUGIN_SCANNER` and `PLUGIN_CLONER`.
A watch is game-wide, so turn it on when your screen opens and off
(`select_watch(hash, false)`) when it closes; it is let go when the script
unloads. At most 16 hashes are watched at once. The C calls are
`phone_select_watch(ctx, hash, on)` and `phone_select_poll(ctx, hash, out_count)`.

```luau
local WALLPAPER = 0xE4985CC2
vise.gameui.phone.select_watch(WALLPAPER)
vise.on_tick(function()
    local n = vise.gameui.phone.select_poll(WALLPAPER)
    if type(n) == "number" and n > 0 then vise.log("first row pressed") end
end)
```

Custom POIs (default `persist = true`) are saved as JSON under the
`gameui_map_pois` key in `vise.storage`, at most 128. The script's total storage
byte limit still applies. If a point appears but the write fails, `map.poi`
returns its live id and a warning. A failed save after `remove_poi` or `clear`
returns `false` and a reason. The live changes remain visible until reload.
Points with `persist = false` require no storage writes. Coordinates and names are
validated before anything reaches a native. Saved POIs reload when
`game_ui.luau` is required and are added when natives are available.
`GameUI.update` checks their blips (about every 30 updates) with
`MAP::GET_BLIP_COORDS` and re-adds the missing ones, which covers a save load
or a world that comes back. `MAP::DOES_BLIP_EXIST` answers only for blips the
calling game script made, and VISE's ticks run under more than one script, so
it is asked only for a blip at `0, 0, 0`, which `GET_BLIP_COORDS` cannot tell
from a missing one. Only POIs are re-added, because their coords are
stored; a plain `GameUI.blip` stays the caller's to keep or remove.
`GameUI.close_all()` discards temporary points and hides saved points until the
next load. Saved points remain in `map.list_pois()` and count toward the limit.
New points appear immediately. Use `map.clear()` to delete saved points.

`map.destination` reads and drives the player's live map destination:
`set_coords(coords)` places a coordinate destination via
`HUD::_SET_NEW_WAYPOINT_AT_COORD` (the unpacked `f32` ABI; creates a separate
coordinate waypoint blip), whereas `set_blip(blip_id)` and `set_poi(poi_id)`
call `MAP::_PLAYER_ADD_ROUTE_TO_BLIP(0, blip_id)` to attach the destination
directly to an existing blip or POI (matching a manual `SET DESTINATION` pick on
a labelled POI: cyan destination ring, `REMOVE DESTINATION` hint, and the blip's
own hover label with no extra waypoint blip). `set_blip` forwards any valid
positive `i32` handle without calling the owner-scoped `MAP::DOES_BLIP_EXIST`;
`set_poi` rejects POIs that are hidden, not yet placed, or whose blip is
confirmed gone (persisted POIs loaded from storage need a `GameUI.update()` tick
before `set_poi` can route to them). Because the underlying natives return void,
`true` means the native call completed. `get()` checks `is_active()` first and
returns `nil` when inactive so the title's inactive `{0, 0, 0}` does not look
like a destination at the origin. `GameUI.close_all()` does not call
`MAP::SET_WAYPOINT_OFF`, so an independent player destination is left alone;
removing a mod's own blips still removes any blip that belonged to it, and a
script that owns a coordinate route can clear it explicitly with
`map.destination.clear()`.

`map.open` and `map.close` return `false` with a reason. There is no verified
way to open just the Map screen: the pause menu launches app `0x8646B488`, and
`UIAPPS::_PUSH_UI_NAVIGATION` takes a 20-byte navigation request, not an app
hash. `UIAPPS::_CLOSE_ALL_UIAPPS` is verified but closes every UI app, so it is
not used here.

---

## Native bridge contract (`vise.gameui`)

The future bridge exposes a plain table at `vise.gameui`. The facade reads the
table on every call; a bridge added later is picked up on the next `update`.
Every field is optional. A function is dot-called with exactly the arguments
shown and returns `(id, err?)` or `(ok, err?)`. `err` is a string when it fails.
The bridge must not throw; if it does, the facade catches it and returns the
error text.

| Provider function | Arguments | Returns |
| :--- | :--- | :--- |
| `notice(kind, title, body, opts)` | `kind` is `hint` or one of the six notice kinds; `opts = { seconds?, picture?, answers?, on_answer?, category? }` | `id, err?` |
| `hud_show(kind, title, body, opts)` | same as `notice` | `id, err?` |
| `hud_clear(id)` | message id | `ok, err?` |
| `hud_status(id)` | message id | `"queued"`, `"shown"` or `"done"`, err? |
| `hud_empty()` | - | `bool, err?` |
| `prompt(opts)` | `{ text, at = {x,y,z} or entity, offset?, on_press? }` | `handle, err?` |
| `group(opts)` | `{ heading, at or entity, offset?, options = { { text, enabled?, on_select } }, on_cancel? }` | `handle, err?` |
| `menu(rows, opts)` | same rows/options as `GameUI.menu` | `bool, err?` |
| `menu_close()` | - | `bool, err?` |
| `menu_open()` | - | `bool` |
| `ask(opts)` | same options as `GameUI.ask` | `bool, err?` |
| `page_show(opts)` | `{ id, title?, movie?, picture?, on_close? }` | `id, err?` |
| `page_close(id)` | page id | `bool, err?` |
| `movie_play(opts)` | `{ name, x?, y?, w?, h?, on_close? }` | `id, err?` |
| `movie_close(id)` | movie id | `bool, err?` |
| `phone_app(opts)` | `{ id, label, icon?, on_select? }` | `id, err?` |
| `phone_contact(opts)` | `{ id?, name, subtitle?, picture?, on_call? }` | `id, err?` |
| `phone_open(app)` | app id | `bool, err?` |
| `phone_reminder(opts)` | `{ title, body, icon?, due? }` | `id, err?` |
| `phone_message(opts)` | `{ conversation, sender, body, picture? }` | `id, err?` |
| `phone_post(opts)` | `{ author, body, picture? }` | `id, err?` |
| `phone_wallpaper(opts)` | `{ path }` or a path string | `bool, err?` |
| `phone_picture(opts)` | `{ path, name? }` | `id, err?` |
| `phone_remove(kind, id)` | `kind` is `app`, `contact`, `reminder`, `message`, `post` or `picture` | `bool, err?` |
| `pause_row(opts)` | `{ text, on_select?, enabled?, section? }` | `id, err?` |
| `pause_remove(id)` | row id | `bool, err?` |
| `settings_row(opts)` | `{ section, label, kind = toggle/choice/slider, value?, on_change? }` | `id, err?` |
| `settings_section(opts)` | `{ title, icon? }` | `id, err?` |
| `settings_remove(id)` | row/section id | `bool, err?` |
| `radio_add_station(opts)` | `{ name, genre?, icon?, tracks? }` | `id, err?` |
| `radio_remove_station(id)` | station id | `bool, err?` |
| `radio_set_tile(station, opts)` | station id, `{ picture?, label? }` | `bool, err?` |
| `update()` | - | - |
| `close_all()` | - | - |

A provider prompt/group handle must have `remove()`, `set_text(text)` and
`exists()` with the same meanings as the Luau handle. Prompt/menu/ask callbacks
are invoked by the provider, from `provider.update()`; `GameUI.update()` calls
that once per tick and wraps it in `pcall`. `provider.close_all()` must remove
every provider object the mod made, the way `GameUI.close_all()` removes the
Luau ones.

The facade does not route blips, labels, image or sound through the provider:
those already have working VISE APIs.

### Native adapter

`scripts/lib/game_ui_native.luau` maps the real `vise.gameui` table (HUD
notices, HUD types, groups, pages, phone, pause, Settings and radio) to the
provider contract above. The facade's `provider()` builds it on every call; it is used
only while `vise.gameui.available()` is true and the expected native functions
are present, so offline or partial hosts keep the Luau fallbacks unchanged.
`vise.gameui.generation()` returns a number that changes when the host clears
or replaces its native table. Rebinding the same table leaves it unchanged.
A mod that uses raw native IDs should compare this value across updates,
discard stale IDs and register its controls again when it changes. GameUI
forgets old registrations and the runtime detaches Settings callbacks, so the
new host can reuse IDs without receiving stale poll or cleanup requests.

Notice kinds, HUD types, groups, pages, phone entries, pause rows, Settings
sections/rows and radio stations/tiles are native when the bridge is there.

What stays Luau even with the bridge:

- **Hint box and `hint` fallbacks.** The native table has no hint kind, so
  `GameUI.hint`, `notice("hint")` and `hud.show("hint")` keep using
  `VISE::_SHOW_HINT`.
- **Interaction prompts with `at` or `entity`.** The native prompt is drawn at
  the player only, so `prompt`, `prompt_at` and `prompt_on` keep the Luau
  helper; `capabilities.prompt` stays `"luau"`.
- **List menu and `ask`.** No native list reader exists, so the title list menu
  stays Luau.

Native limits the adapter reports instead of faking: a group choice cannot be
`enabled = false`, a group cannot change its text after opening, a group has no
cancel signal (so `on_cancel` does not fire), pause rows do not report
presses, and a HUD message has no status read. Settings supports boolean switches
with an `on_change(enabled: boolean)` callback. Phone apps cannot be opened
programmatically. Apps and contacts can be removed.
Group positions (`at`/`entity`) are ignored because the native prompt is at the
player. `opts.category` is documented as ignored: the native record picks its
own category. Fields with no native counterpart are ignored too: pause row
`section`, station `genre`/`tracks`, tile `label`, phone reminder `due`/`icon`
and message `picture`. A picture path is loaded with `picture_load` only when
that native phase is present; otherwise pass an already loaded picture key, or
the call returns a reason. Phone pictures have no native remove, so the adapter
mints an id for the facade and `phone.remove("picture", id)` returns a reason.

---

## Behavior notes

- **One hint, one menu.** The title has one hint box (type 7) and one HUD list.
  A new hint replaces the old one; a new menu replaces the open list.
- **Callbacks run on the tick.** `on_press`, `on_select` and `on_cancel` are
  invoked from `GameUI.update`, not from a native. A callback may open or close
  another prompt or menu; the facade clears the event it is handling first, so
  a new menu survives the callback.
- **Prompt lifecycle.** A prompt is owned by the game script VISE is ticking in
  and disappears on a save load. `update` drops prompts whose `exists()` is
  false. Remove your own prompts when the mod turns off.
- **Offline.** `vise.native.available()` is checked before every native.
  Offline, prompts/menus/hints/labels/blips return their reason; `update` is a
  no-op; image/sound return `false` if the build lacks them.
- **Hot reload.** GameUI calls `close_all()` on script replacement and removal.
  It skips shutdown because native calls are unavailable then. Call `close_all()`
  when disabling a feature while the script stays loaded. A later call retries
  pause rows, Settings entries and radio stations the bridge could not release.
  Cleanup during unload is best effort because the old VM gets no more ticks.
- **Text bytes.** Hints, prompts, and free-text are UTF-8, at most 255 bytes,
  with no control characters. Text labels (`VISE::_SET_TEXT_LABEL` /
  `_GET_TEXT_LABEL`) are at most 511 bytes. The facade rejects an over-long
  string before a native sees it.
- **Menu rows of your words** borrow labels from `ListMenu.LABEL_POOL` while the
  list is open. Each row borrows one label. Long or changing words can fill the
  configured text store, so keep row words fixed.

---

## Native vs overlay

`GameUI` draws nothing itself. The hint box, the list menu, prompts, labels and
blips are the title's own UI surfaces, so they look and place themselves like
the game. `image` and `sound` are the exception: they use VISE's overlay and
WinMM APIs, are screen-space, and need an overlay/image/sound-capable build.

The bridge surfaces will still be the title's UI (pages, HUD cards, phone
pages, pause and Settings rows, the radio wheel), not an imitation drawn on the
VISE overlay.

---

## Limits

- List menu: at most 12 rows, about three visible at a time; the title's list
  only. No mouse focus.
- Hint: 255 bytes per title/body, one type-7 box at a time; no verified clear
  native, so let it expire.
- One menu; another script or a save load can replace it without notice.
- Interaction prompts: 255 bytes, no control characters; a prompt needs the
  profile's `hooks.interaction_text` for words.
- Labels: 511 bytes (`text_label_max`); one label can be lent to one menu row at a time.
- Blips: styles, colours and sprites are joaat hashes; `remove_blip` zeroes a
  4-byte out-ref.
- Free-text labels (`text`): the native bridge's text hook; 1..255 bytes; at
  most 1024 different texts a session (fewer where the title has its own texts
  under some of the pool's hashes), kept until the game exits. For names, not
  for values that change. A key is checked against the title's texts loaded
  when it is first used; a text table the title loads later is not.
- Map POIs: at most 128 saved; the built-in categories have no sprite because
  no POI sprite hash is verified.
- Radio: read-only in Luau. No string station setter in the exposed 1.0.2.1
  natives.
- Notice kinds, HUD types/cards, groups, pages, movies, phone, pause, Settings
  and radio stations are not available until the native bridge exists.
- `image`/`sound` only work on a build with `vise.ui.draw_image` /
  `vise.audio.play`; `image` must be called from a UI callback.
- No C++ changes, addresses or hooks are part of this framework.

---

## Roadmap

The bridge PRs follow the handbook's order, each tested in-game before the next:

1. **HUD messages/types** (`notice`, `hud.show/clear/status/empty`) - the HUD
   message manager and its 13 record types, including type 7 choice rows and
   type 12 cards.
2. **Prompts/groups** (`group`) - the title's interaction groups and their
   option rows.
3. **Pause/Settings rows** (`pause`, `settings`) - the pause app's row builder
   and the native Settings app's data-bound rows.
4. **Phone** (`phone`) - grid apps, reminders, WhatUp conversations, social
   feed posts, wallpaper and pictures.
5. **Radio wheel** (`radio.add_station`, `radio.set_tile`) - a station of ours
   and its wheel tile.
6. **Own Scaleform pages** (`page`, `movie`) - a page or movie of ours drawn by
   the title's UI pass.

Until then, `GameUI` keeps the same surface names and returns
`"native bridge not installed"` (or `"native notice types not installed"`) so a
mod can feature-detect with `GameUI.capabilities` and ship now.
