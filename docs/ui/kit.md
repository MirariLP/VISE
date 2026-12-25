# UI kit: your own screens, in the game's own look

[Back to the UI docs index](README.md)

`scripts/lib/ui_kit.luau` lets a mod show its own menus, settings, help pages
and questions that look like the game's: the pause menu, the purple Settings
and Help pages, the map section's pages and the full-screen alert, each
measured on the game's own screens (GTA VI 1.0.2.1). For what the game already
draws (tips, notices, the alert band, the list a fridge opens), the kit calls
the game, so those are the real thing.

Mods change what is on a screen (rows, words, pictures, tabs), not how it
looks: sizes and colours are the game's. Where the game has more than one look
(a pause page or a purple page, the alert's art or your own picture), those are
the choices.

The kit is Luau: it draws with `GRAPHICS::_DRAW_SCRIPT_SPRITE_WITH_UV` and
`vise.gameui.picture_load`. What it needs from VISE's core:

- **The sprite draws load.** VISE looks 64 bytes into a native's handler when
  it checks it at load, not 32. The sprite draws save XMM registers before
  their argument check (at byte 36), so VISE used to skip them ("stub hash
  mismatch") and a call came back `not_found`. 14 more of the profile's
  natives load, the four sprite draws among them; nothing else changes.
- **The game's own font and button icons**, read from the player's game while
  it runs (`vise.gameui.game_atlas`), and **the game's own menu textures**
  (`vise.gameui.texture_set`). See
  [Text, fonts and the game's pictures](#text-fonts-and-the-games-pictures).

Every screen and piece, with a picture and its code: [gallery.md](gallery.md).

## Try it

1. Install this VISE as usual. The kit is the `ui_kit*.luau` files and
   `ui_kit_atlas.png` in `scripts/lib`; they belong in the game's `scripts\lib`
   folder with VISE's other libraries. Players need nothing else: no tool to
   run and no game file to extract.
2. Copy `scripts/examples/ui_kit_hello.luau` into the game's `scripts` folder.
   For the examples that show pictures, copy the folder
   `scripts/examples/ui_kit_examples` there too.
3. Start the game. **F5** (or **LB + D-pad right**) opens the example's menu,
   and **F7** (or **LB + RB**) opens the Mods page that every script using the
   kit shares. The arrows or the D-pad move, **Enter / A** picks and
   **Backspace / B** goes back ([Controls](#controls)).
4. `vise.log` says which look is on screen:

   | Line | Means |
   |---|---|
   | `ui_kit: drawing with game (game sprites)` | the kit draws with the game's sprites |
   | `game ui atlas: built 2048x1024 from the game's files: 8 fonts, 976 glyphs, 39 icons ...`, then `ui_kit: text and buttons now in the game's own font and icons` | the game's own font and button icons are in use, a few seconds after the first frame |
   | `ui_kit: the game's look is not ready (<why>): the kit's own font and buttons for now` | the kit's own Roboto atlas and stand-ins; `<why>` says what VISE could not read or make |

To build your own screen, start from [Quick start](#quick-start) below and pick
pieces from the [gallery](gallery.md).

## Quick start

```lua
local UI = require("ui_kit")

local menu = UI.menu("Hello", {
    UI.action("Say Hello", function() UI.notify("Hello from a VISE menu.") end),
    UI.toggle("Night Mode", false, function(on) UI.notify(if on then "On." else "Off.") end),
    UI.action("Close", function(m) m:close() end),
})

UI.open_with(menu, { key = "F5", pad = { "LB", "DPAD_RIGHT" } })
vise.on_tick(UI.tick)
```

Call `UI.tick(dt)` once per tick from your own `vise.on_tick`; it reads input,
runs the open screens and draws them.

## One Mods menu for every mod

```lua
UI.register("Delivery Jobs", menu, { desc = "Deliveries across the city, with a timer." })
```

`UI.register(name, screen or function, { desc? })` puts your mod on the **Mods**
page, which every script that uses the kit shares: **F7** (or **LB + RB**)
opens it, with every registered mod by name and its description. Picking one
opens its screen (or calls its function); **B** from a mod opened there goes
back to the list. Players get one key for every mod, and a mod can still have
its own key with `UI.open_with`.

The scripts' kits tell each other their lists on the `vise.ui_kit.mods` event,
and one of them shows the page. A script that is unloaded or reloaded leaves
the list. `UI.mods()` returns the names; `UI.open_mods()` opens the page from
your own code; `UI.mods_key` and `UI.mods_pad` change the keys (set them
before the first `UI.register`, the same in every script).

## Examples

Each file in `scripts/examples` is one use case.

| Script | Shows | Opens with |
|---|---|---|
| `ui_kit_hello.luau` | the smallest menu: a pause page, a toggle, a tip | F5 / LB + D-pad right |
| `ui_kit_pause.luau` | the pause menu's home: the VI logo, rows with icons, a sub-page | F6 / LB + D-pad left |
| `ui_kit_settings.luau` | a Settings page: tabs, toggles, choices, sliders, saved values, restore defaults | F7 / LB + D-pad up |
| `ui_kit_help.luau` | a Help page: topics, text with button pictures and bold words, a link box | F3 / LB + D-pad down |
| `ui_kit_catalogue.luau` | the map section's look: a profile sheet, picture cards, a log with filters | F4 / RB + D-pad up |
| `ui_kit_dialogs.luau` | the full-screen alert, yes/no and pick-one questions, the game's notices | F11 / LB + X |
| `ui_kit_world.luau` | the game's own list menu with your rows | End / RB + D-pad down |
| `ui_kit_quick.luau` | the kit's own screens: a quick-pick wheel, and text entry to name your car | Home / RB + D-pad right |
| `ui_kit_hud.luau` | the kit's HUD pieces: an info panel with a meter, a countdown, an objective, a hold prompt, a checklist, subtitles, a label in the world, a busy spinner | F9 / RB + D-pad left |

Each example is also on the shared Mods page (F7 / LB + RB). The pictures they use are in `scripts/examples/ui_kit_examples/`. VISE runs 8
scripts a folder unless `max_scripts` in `vise.ini` says more, so install the
examples a few at a time.

## Pause screens

```lua
local game = UI.menu("Game", { UI.action("Save Game", save), UI.action("Load Game", load) },
    { footer = "Build 1.0" })

local home = UI.pause({
    rows = {
        UI.action("Map", nil, { icon = "menu_map" }),
        UI.submenu("Game", game, { icon = "menu_game" }),
        UI.action("Settings", nil, { icon = "menu_settings" }),
    },
    hints = { { "alt", "Photo Studio" } },
})
```

`UI.pause{ rows, ... }` is the pause menu's home (the VI logo, rows with
icons); `UI.menu(title, rows, opts)` is a sub-page (a title, rows with lines
under them). While one is open the game's own pause look plays over the world
(blurred and darker); if the game can't play it, the world is dimmed instead.

Options: `save` (rows with an `id` keep their value between sessions, in
`vise.storage`), `footer` (a line at the bottom), `hints` (more button hints:
`{ { "alt", "Favourite" } }`), `on_open`, `on_close`,
`on_key(screen, action, row)` (for `alt` and `extra`).

Methods: `open`, `close`, `add(row, at?)`, `set_rows`, `clear`, `get(id)`,
`value(id)`, `set_value(id, v)`, `current()`, `select(i)`.

## Rows

```lua
UI.action(label, function(screen, row) end, opts)
UI.toggle(label, value, function(on) end, opts)
UI.slider(label, { min, max, step, value }, function(v) end)
UI.choice(label, { "Light", "Normal", "Heavy" }, index, function(text, index) end, opts)
UI.submenu(label, screen, opts)
UI.header(label)            -- a section heading, skipped by the highlight
UI.info(label, text, opts)  -- a label and a value, not selectable
```

A row may also have `id`, `icon` (a kit image: `menu_map`, `star` ...),
`disabled`, `locked`, `hidden`, `desc` (the text a page shows beside it) and
`detail` (see pages). A row can be a plain table too:
`{ "Label", function(screen, row) end }` or `{ "Label", other_screen }`.

## Purple pages: Settings and Help

```lua
local page = UI.page({
    title = "Example Mod",
    save = "my_mod_settings",
    tabs = {
        { name = "General", rows = {
            UI.header("World"),
            UI.toggle("Clear Skies", false, nil, { id = "skies", desc = "Keeps the weather clear." }),
            UI.action("Using This Menu", nil, { detail = {
                body = "Press {A} to pick a row and {B} to go back.\n\n**Tip:** {LB} and {RB} change tab.",
            } }),
        } },
        { name = "About", rows = { UI.action("Version", nil, { locked = true, desc = "Version 1.0" }) } },
    },
    hints = { { "extra", "Restore Defaults" } },
    on_key = function(page, action, row) end,
})
```

The title and a tab bar (LB / RB or Q / E change tab), the rows on the left and
the highlighted row's detail on the right, over the purple palm backdrop. A
row's `detail = { title?, icon?, body?, box? }` (or its `desc`) fills the right
side. In `body`, `**bold words**` are bold and `{A}`, `{B}`, `{X}`, `{Y}`,
`{LB}`, `{RB}`, `{LT}`, `{RT}`, `{LS}`, `{RS}`, `{L3}`, `{R3}`, `{DPAD}`, `{VIEW}`,
`{MENU}` and the directions (`{DPAD_UP}`, `{LS_LEFT}`, `{RS_UD}` ...) are the
game's button pictures, each a word of its own (`{A}.` is not one). `box = UI.info_box{ image?, text, link? }`
puts the dark box of Settings > Account under it.

`page:list()` is the shown tab's list (`value(id)`, `set_value(id, v)` ...);
`page:add_tab(tab)` adds a tab and returns its list.

### The map section's look

`bar = "top"` draws the map section instead: no title, the tab names in a dark
bar at the top. Its tabs may be rows, or:

```lua
{ name = "Profile", image = "pics/me.png", sheet = { title = "Sam Ortega", rows = {
    { label = "Rank", value = "Sergeant", icon = "star" },
} } },
{ name = "Weather", cards = {
    { label = "Clear", image = "pics/clear.png", on_select = function(card, page) end },
} },
{ name = "Log", filters = { "All", "Calls" }, empty = "Nothing here yet.", rows = {
    { text = "Call: a fight outside the diner.", filter = "Calls" },
} },
```

A sheet scrolls with Up / Down; cards are picked with Left / Right and A calls
`on_select`; a log shows the chosen filter's entries (the first filter shows
all). An image is a kit image name, a picture file under the scripts folder, or a package
`@/assets/...` path; `crop = { u1, v1, u2, v2 }` shows part of a picture.

## Alerts and questions

```lua
UI.alert({ title = "Shift Over", body = "Head back to the station.",
    hints = { { "A", "Got it" } }, on_close = function(action) end })
UI.confirm("Sell the Car?", "The car goes for good.", function(yes) end)
UI.choose("Where To?", "Pick a drop-off point.", { "Docks", "Airport", "Hills" }, function(i, text) end)
```

The game's full-screen alert: the title in capitals over a thin rule, the body
under it, the alert screen's art over its navy gradient, the button hints at
the bottom right. `background = false` leaves the art out; a picture path puts
your own art in its place. `UI.confirm` answers on A (yes) or B (no);
`UI.choose` takes up to three options on A, X and Y, and B (nil). A question
takes the controls until it is answered.

## The game's own pieces

```lua
UI.notify("A new job is waiting.")                       -- the game's tip
UI.notify("A fight on 5th.", { title = "Dispatch" })     -- the game's card
UI.notify("Shift started", { kind = "banner" })          -- "toast", "banner", "big"
UI.band({ title = "Backup?", body = "Call for backup?", answers = { "Yes", "No" },
    on_answer = function(i, text) end })
local list = UI.list({ rows = { "Grab a Coffee", { text = "Use the Phone", enabled = false } },
    on_select = function(i, row) end, on_back = function() end })
```

The game draws these, so they look and sound as its own: notices through
VISE's game UI bridge, the list through the list-menu natives
(`list_menu_helpers`). Each returns `false, why` where the game isn't there
(the offline host, another build). `UI.open_with(fn, { key, pad })` calls a
function on a key, which suits a list: it has no screen to open.

## Controls

| Action | Pad | Keyboard |
|---|---|---|
| move | D-pad (held: repeats) | arrows |
| select / change | A | Enter |
| back / close | B | Backspace |
| change a slider or choice | D-pad left/right | left/right |
| change tab (pages), page up / down (pause) | LB / RB | Q / E |
| extra actions (`alt`, `extra`) | X / Y | Space / F |

Menu buttons are read through the game's own control actions, so any pad the
game reads works, PlayStation pads included. The hints show the names for the
device used last. `UI.input.bind("accept", { "RETURN", "SPACE" })` changes the
keys of an action.

### Blocking the game under a menu

`UI.menu()`, `UI.pause`, `UI.page`, `UI.alert`, `UI.wheel` and `UI.keyboard`
already switch the game's own actions off while they are open. On the first
tick with natives, `ui_kit_game` installs a block: each tick `UI.tick` calls
`UI.input.block_game()`, which calls `PAD::DISABLE_CONTROL_ACTION` on pad 0
for the gameplay hashes in that file's `BLOCK` list (walk, sprint, jump,
attack, aim, weapons, phone, camera, vehicle, context and the rest of that
list). The third argument is `false`. The block stays on after the screen
closes until every menu button (`accept`, `back`, `alt`, `extra`, the four
directions, `tab_left`, `tab_right`) has been let go, so the closing press
does not reach the game.

`UI.busy()` is true while any menu, page or alert is on the stack. It goes
false as soon as the last one closes, even if the button-release hold is
still running. To stop an action the list does not cover, call
`PAD::DISABLE_CONTROL_ACTION(0, hash, true)` every tick while `UI.busy()` is
true (`true` also disables the related actions; the kit's own list passes
`false`):

```lua
vise.on_tick(function(dt)
    UI.tick(dt)
    if UI.busy() then
        vise.native.call("PAD::DISABLE_CONTROL_ACTION", "i32,u32,b->", 0, hash, true)
    end
end)
```

`PAD::DISABLE_ALL_CONTROL_ACTIONS(0)` locks every control on pad 0, including
the ones the kit reads. Use it only when your screen reads the keyboard or
XInput, or turn the menu actions back on the same tick. Call it from your
tick, after `UI.tick`.

A screen that is not a kit menu calls `UI.input.block_game()` itself, once
per tick, for as long as it should own those actions. A hold prompt does the
same only while its button is held, with `block = true`:

```lua
UI.hold("extra", "Hold to Drop the Cargo", { time = 1.5, block = true, on_done = drop })
```

`block` does nothing while the prompt is only showing.

Every script has its own copy of the kit. When one opens a screen it says so on
the `vise.ui_kit.focus` event and the others close theirs: the newest screen
has the controls, as in the game.

## Your own pieces

Any table with `update(self, dt)` (false closes it) and `draw(self, on_top)`
opens like a screen (`UI.open_with`, `UI.focus`). `UI.hud(function(dt) end)`
draws something every tick without taking the controls (`:hide()`, `:show()`,
`:remove()`). Pieces to draw with, in the game's faces and pictures:
`UI.text(text, x, y, { size, face = "plain"/"bold"/"condensed"/"heavy", color,
align, tracking, max_width })`, `UI.hints(list, right_x?, cap_top?)`,
`UI.image(path, x, y, w, h)`, `UI.anchor`, `UI.width`, `UI.height`, and
`UI.parts` (the screens' own parts) and `UI.draw` underneath.
`UI.look` holds every measured size and colour, to read.

Positions are in UI units: the screen is 1080 high and as wide as its aspect
ratio makes it (1920 at 16:9).

## Compact density mode (1440p / 4K)

By default the kit uses `"normal"` density (1:1 measurements from GTA VI at
1080p). On 1440p and 4K displays, modders can switch to `"compact"` density for
tighter row spacing, smaller button hints, narrower side panels, more visible
rows per screen, and sleeker HUD boxes — or `"auto"` to switch automatically
based on the detected screen height:

```lua
local UI = require("ui_kit")
UI.set_density("compact")      -- always use compact 1440p/4K spacing
UI.set_density("auto")         -- "compact" when screen height >= 1440, "normal" otherwise
UI.set_density("auto", 2160)   -- "compact" only at 4K+
UI.set_density("normal")       -- restore exact 1:1 game-measured spacing
```

`UI.density()` returns the active effective density (`"normal"` or `"compact"`),
and `UI.density_mode()` returns the configured mode (`"normal"`, `"compact"`, or
`"auto"`). Switching back to `"normal"` restores the baseline measurements
losslessly.

`UI.hooks.sound(name)` is called with `nav`, `select`, `back` and `tab` on menu
presses. No front-end sound ids are known for this build, so it is not set:
the screens are silent unless your mod sets it.

## A quick-pick wheel and text entry

Two screens of the kit's own, for things the game has no screen for. They
open like any screen (`UI.open_with`, `UI.focus`, `:open()`) and take the
controls while open.

```lua
local wheel = UI.wheel({ "Map", "Phone", "Radio", "Horn" }, function(i, item) end, { title = "Quick Actions" })
UI.open_with(wheel, { key = "HOME", pad = { "RB", "DPAD_RIGHT" } })

UI.keyboard({ title = "Name Your Car", max = 16, on_done = function(text) end }):open()
```

- **`UI.wheel(items, on_pick, opts?)`**: a ring of choices, the first at the top
  and the rest clockwise (8 read best). The left stick or the D-pad / arrows
  point; **A** picks (`on_pick(index, item)`) and closes; **B** closes.
  Items are text or `{ label = text }`; `title` shows in the middle;
  `.selected` is the one pointed at.
- **`UI.keyboard(opts)`**: a field and a keyboard of keys. **D-pad** and **A**
  type, **X** deletes, **Y** is done (`on_done(text)`), **B** cancels
  (`on_cancel()`). The first letter, and each after a space, is a capital;
  the Shift key makes the next one a capital. A real keyboard types too:
  letters, digits, space, Backspace, Enter (done) and Esc (cancel), while the
  menu buttons rest for a moment. Options: `title`, `value`, `max` (24),
  `numeric` (digits only). `:type(text)` adds text as if typed. With
  `vise-mnk`, keys it maps to the pad still reach the game while you type.

## Ready-made HUD pieces

For things the game has no screen of its own for, the kit has a few pieces
in its look: the pause panel's colour, its pink, its condensed titles. None
takes the controls, and each hides while one of the kit's screens is open
(the game hides its HUD under its menus too). Each but the bar returns a
handle with `:hide()`, `:show()` and `:remove()`.

```lua
local panel = UI.panel({ title = "Delivery", value = "1 / 3",       -- top right
    lines = { "Pick-up: the airport", { "Fragile cargo", UI.look.colors.pink } },
    meter = { 0.8, "Cargo", "80%" } })
panel:set({ value = "2 / 3", accent = false })                       -- change any field
local timer = UI.timer(90, { label = "Time Left", on_done = function() end })  -- top centre
local goal = UI.objective("Take the van to the **docks**.", { time = 8 })      -- bottom centre
UI.hold("extra", "Hold to Drop the Cargo", { time = 1.5, on_done = function() end })
UI.hud(function() UI.bar(100, 600, 300, 0.5, { label = "Fuel", value = "50%" }) end)
UI.label(car, "Your Car", { distance = true })                       -- over a handle or a place
local talk = UI.subtitles()
talk:say("Boss", "Get it to the docks.")                             -- then the next line, in turn
local saving = UI.spinner("Saving")                                  -- bottom right
local jobs = UI.checklist({ title = "Jobs", items = { "Find the van", "Drop the cargo" } })
jobs:check(1)
```

| Piece | What it is | Options and handle |
|---|---|---|
| `UI.panel(opts)` | an info box at a screen corner: a title, a value on its right, lines, a meter (`meter = { 0.7, "Cargo", "70%" }`, or `{ fraction, label, value }` named) | `anchor` (`"top_right"`, under the game's money), `width` (520), `margin`, `below` (64 at the top right), `accent` (`false` greys the bar, or a colour); `:set(fields)`, `:size()` |
| `UI.bar(x, y, w, fraction, opts?)` | a meter, drawn now (call it from a `UI.hud` function) | `label`, `value`, `color`, `height`; returns its height |
| `UI.timer(seconds, opts?)` | a countdown; its time turns pink near the end | `label`, `anchor` (`"top"`), `warn` (10 s), `on_done`; `:set(s)`, `:pause()`, `:resume()`, `.left` |
| `UI.objective(text, opts?)` | a line on a dark band near the bottom; `**words**` in pink; fades out after its time | `time` (8 s, `math.huge` keeps it), `bottom`; `:set(text, time?)`, `:showing()` |
| `UI.hold(action, label, opts?)` | "hold a button" in the hints' look, a pink bar filling while it is held | `time` (1 s), `on_done` (once a hold), `block` (keeps the game off the kit's menu buttons while its button is held; not while it only shows), `right_x`, `cap_top`; `.progress` |

| `UI.label(target, text, opts?)` | a label over a person or car (a handle) or a place (`{ x, y, z }`): a dark box, a pink diamond at the point | `distance` (the player's distance under the words, `.detail`), `max_distance`, `height` (1.1 m over a handle), `color`; `:set(fields)` |
| `UI.subtitles(opts?)` | lines at the bottom, one after another, the speaker's name in pink; long lines wrap | `bottom`, `max_width` (1000); `:say(speaker?, text, time?)` (time: as long as it takes to read), `:current()`, `:clear()` |
| `UI.spinner(text, opts?)` | "SAVING" with a turning ring, where the button hints go | `right_x`, `cap_top`; `:set(text)` |
| `UI.checklist(opts)` | a list to tick off in a box (left middle): to do, done (a pink tick), failed (a cross) | `title`, `items` (text or `{ text, state }`: `true` done, `false` failed, `nil` to do), `anchor`, `width` (440); `:check(i, state?)`, `:uncheck(i)`, `:add(text)` |

Labels, subtitles and the spinner hide under the kit's screens like the rest.
A label is not drawn off screen, behind the camera or past `max_distance`.

A hold prompt reads its button itself while no screen is open, so pick one the
player isn't using for something else then (`extra`, Y / F, is a good choice).

## Text, fonts and the game's pictures

There is no text-drawing native, so the kit draws text as sprites from a
texture atlas: one picture holds the letters and the shapes, and a Luau file
says where each one is.

- In the tree: Roboto Medium (Apache License 2.0), made with
  `py scripts/make-ui-kit-atlas.py --ttf Roboto-Medium.ttf`, and the kit's own
  drawn stand-ins for the game's pictures.
- In the game's own look, nothing to install or build: while the game runs,
  VISE builds a second atlas from the game's own files (its menu fonts and
  controller button icons, read in memory as the game opens them while it
  starts; see `vise.gameui.game_atlas` in [pictures.md](pictures.md)), and the
  kit switches to it when it is ready, a few seconds after the first frame. The kit's menu pictures (tab
  icons, the lock, the selected row, the page backgrounds) are the game's own
  textures, which the kit asks the game to load with
  `vise.gameui.texture_set` and gives back 10 s after it stops drawing them.
  A temporarily unavailable release retries once a second. If the host replaces
  its GameUI bridge, the kit clears its cached pictures, fonts and texture sets
  and chooses a drawing backend again on the next frame.
  Until then, and wherever VISE can't reach them, the kit draws with its own
  atlas and stand-ins, and logs once why. Nothing from the game is ever
  written to disk or shipped.
- **Chinese, Japanese, Korean, Cyrillic and other non-Latin text.** The game's
  Latin atlas holds 122 characters per font. Call `UI.need_text("車庫 價格 ...")`
  (or `Draw.need_text(...)`) at startup with your localized strings so VISE
  builds a shared on-demand supplemental Unicode glyph atlas (BMP codepoints up
  to `U+FFFF`, rasterized from system fonts via `vise.gameui.need_text` /
  `vise.gameui.glyph_atlas`; see [pictures.md](pictures.md#supplemental-unicode-and-cjk-glyph-atlas)).
  Any non-Latin character drawn later is also queued automatically, and when
  another `ui_kit` script expands the shared atlas, peers refresh to the new
  revision on the next frame. `UI.text_ready(text)` returns `true` once every
  BMP character in `text` is ready to draw (so a script can stay in English
  until then), and `UI.text_ready()` with no argument returns `true` when no
  glyph build is pending. `Draw.measure`, `max_width` truncation, and `wrap`
  measure supplemental glyphs and wrap space-less CJK lines across characters.

## Limits

- **Sprites per frame.** The game draws at most 400 script sprites a frame,
  shared with every game script; extra ones are dropped without a word. Each
  letter is one sprite. The kit stops at 360 and logs how close it came. A
  page as full as the game's own Settings page (a long list, a detail text
  and the hints) comes to about 625, and in game its lower part goes
  missing. The examples need 105 to 351; keep yours in that range. A row
  description or detail body stops drawing at the 360th sprite, so keep it to
  about 200 characters.
- **Pictures.** `picture_load` holds 64 pictures for all scripts together, up
  to 2048 pixels a side. The kit's own atlas takes one and the game atlas
  another. Both are 2048x1024: in game a 2048x2048 picture was refused (the
  game takes a texture's memory as one block), so keep big pictures to that
  size or smaller.
- **Every frame.** Sprites last one frame. If VISE ticks slower than the game
  draws, a frame without a tick has no UI (a flicker). The default
  `game_tick = frame` ticks on every game frame; with `game_tick = fixed`, keep
  `tick_hz` at the game's frame rate or more.
- **Fallback.** Where the game's draw is not there (another game build, the
  offline host, a VISE without the 64-byte handler check), the kit draws with
  the VISE overlay instead (when `enable_overlay` is on), or records.
- **The pause look** is one effect for the whole game: a script that crashes
  with a pause screen open leaves the world dark until the next pause screen
  closes. Reloading or removing the script stops it.

## Previews and tests

- `py scripts/ui-kit-preview.py <script> <scene.txt> <out dir> --host <vise-offline-demo.exe>`
  runs a script in the offline host and renders PNGs of its frames, with a
  scene file of keys and waits (`key F5`, `wait 0.5`, `shot name`).
- `vise_luau_ecosystem_tests ui_kit` (in `ctest`: `ctest -R '^vise\.offline\.luau_ecosystem_ui_kit$'`) drives the screens with scripted
  input (rows, saving, sub-pages, pages and tabs, cards, alerts, questions, the
  game's pieces through stand-ins, the pause look) and loads every `ui_kit_`
  example.
