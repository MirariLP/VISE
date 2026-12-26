# Map blip styles

[Back to the UI docs index](README.md)

`map_style_add` and `map_style_remove` (Luau `vise.gameui.map.style_add/style_remove`, facade
`GameUI.map.style` and `GameUI.map.remove_style`) give a mod blip styles of its own. On build
`1.0.2.1`, blips of two styles of ours have been seen beside the stock safehouse blip on the radar
and on the zoomed pause map, each with its own sprite colour and plate, one of them gone after its
style was removed, and the rest back after a hot reload. Not seen yet: a filter row that hides the
safehouse hiding ours with it (under the two rows tried, all of them stayed on the map).

The title draws a blip from its style, not from the blip: adding a blip names a style, and the
style supplies the sprite, the colours and the category that the pause map's filters test. A style
of ours can override its parent's sprite, colours and icon size on the map and radar. The title's
filters show the blip where they show its parent unless you set a custom `category` and omit
`parent`.

```luau
local GameUI = require("game_ui")
local map = GameUI.map

local style = map.style("my_mod_lookout", {
    parent = 0xFA79D23F,       -- BLIP_STYLE_SAFEHOUSE, also the default
    sprite = 0xD6D67A87,       -- a stock sprite
    sprite_color = 0xFF8000,   -- 0xRRGGBB
    frame_color = 0x203040,
})
if style then
    map.blip({ x = 1960.5, y = 1571.4, z = 5.5 }, { style = style })
end
vise.on_unload(function() GameUI.close_all() end)
```

- `parent` defaults to `BLIP_STYLE_SAFEHOUSE` (`0xFA79D23F`) and must be a style in the title's
  table; a parent the table lacks answers `NOT_FOUND`, and a style of ours cannot be a parent.
- `sprite` is a stock or custom sprite hash (`map.sprite`); `0` (or none) keeps the parent's.
- `sprite_color` and `frame_color` are `0xRRGGBB`. Left out, the parent's colours stay, except when
  `sprite` is a custom sprite from `map.sprite`: its glyph colour defaults to white (`0xFFFFFF`) so
  the safehouse parent's dark glyph tint does not darken full-colour artwork.
- `size` scales the blip icon on the pause map and radar (`0.5..2.0`, default `1.0`). Pause-map
  list icons stay stock size. `GameUI.map.style` also accepts `scale` for this option. Use one spelling.
- `category` takes the hash of a [custom row or group](#pause-map-filter-rows-and-nested-groups).

## Custom sprites, shapes and frames

`map_sprite_add` and `map_sprite_remove` (Luau `vise.gameui.map.sprite_add/sprite_remove`, facade
`GameUI.map.sprite` and `GameUI.map.remove_sprite`, capability `GameUI.capabilities.map_sprites`)
bake an image into a 128x128 texture in the title's TxdStore and publish a `0x70`-byte sprite
record copied from the title's safehouse (`0x9386A142`) or bank (`0x8A7166BC`) record. Pass the
returned hash as `sprite` to `GameUI.map.style`.

```luau
local sprite = map.sprite("my_badge", {
    image = "my_mod/logo.png",
    shape = "pin",          -- circle | rounded | diamond | hexagon | shield | pin | <mask png>
    fit = "inside",         -- inside (default) | contain | cover
    rim = 8,                -- 0..32 in 128ths (default 8)
    rim_color = 0xFFFFFF,
})
if sprite then
    local style = map.style("my_pin", { sprite = sprite, size = 1.25 })
    if style then
        map.blip({ x = 1960.5, y = 1571.4, z = 5.5 }, { style = style })
    end
end
```

- `image` is a path inside `scripts/` (PNG, JPEG, BMP or GIF, decoded with WIC on Windows). From C
  or Luau you can also pass tight RGBA8888 bytes (`rgba`, `width`, `height`, 1..2048 per side).
  For a raw mask, set `shape = "silhouette"` and supply `mask_rgba`, `mask_width` and `mask_height`.
  File inputs have the same dimension limit and an `8 MiB` file size limit.
- `shape` and `frame` are mutually exclusive. Built-in shapes (`circle`, `rounded`, `diamond`,
  `hexagon`, `shield`, `pin`) and custom PNG silhouettes (`shape = "my_mod/mask.png"`) bake the
  outline, rim and thin dark outer edge with no stock plate. The sizing hook matches the head to
  stock markers. Without it, shapes draw at the title's default scale. A pin gets a head-only icon
  when the list call verifies. Otherwise the list uses the whole pin.
- For shapes, `fit = "inside"` keeps the entire image inside the outline. `"contain"` fits the image
  to the bounding box and clips it at the outline. `"cover"` fills that box and crops the excess.
  `ground` sets the padding colour for `"inside"` and `"contain"` and defaults to the top-left pixel.
- Frames ignore `fit`, `rim`, `rim_color` and `ground`. Both `frame = "safehouse"` (the Luau
  default) and `frame = "bank"` crop the image to cover the stock opening and keep its plate.
  `frame = "none"` fits the image into a bare square and pads it with the top-left pixel.
- Sprite hashes use `0x4D535052 + slot` (64 names, 256 immutable sprite versions per session, each
  with primary and secondary records and one texture, plus a list record and second texture for
  pins with list support). Secondary keys start at `+64` and belong to one version each.
- A `JumpHook` replaces the sprite lookup (`0x1CC3750`, 17 byte checks). It returns the head when called
  from the checked pause-map list call (`0x5A05D8D`, 3 byte checks). The aligned sprite setter
  (`0x13017A0`, 11 byte checks) uses a `JumpHook` with a 7-byte trampoline and scales blip icons
  only for the verified caller (`0x13016FC`). A sprite detour or picture store fault disables new
  sprites until the game restarts (`map_sprites=disabled`).

### Native display variants (Windows)

A map can show the same marker in several states at once, such as collected and
uncollected. A native renderer can prepare these images on the script thread
before the game pauses. Each variant keeps its own picture while other markers
continue to use the base sprite.

Resolve the optional `vise_world_map_variant_v1` export from `vise_core.dll`
at runtime (declaration in `vise/core_runtime.h`). Older builds lack the export.
The GameUI table and the Luau interface are unchanged.

1. Hold a base sprite with `map_sprite_add`. Keep that hold while using its variants.
2. Pass a zero-initialized `vise_gameui_map_sprite_v1` with `size`, the same `name`,
   tight RGBA8888 pixels, `width`, `height`, `shape = VISE_GAMEUI_MAP_SPRITE_FRAME_NONE`
   and a writable `out_revision`. Supply both output pointers. File paths, masks and
   flags are unsupported.
3. On `VISE_OK`, `record` points to the immutable primary sprite record. Its secondary
   record is available through the returned `key`. These are a pair. The key is
   reserved for secondary lookup and cannot be used as a stock sprite in
   `map_sprite_swap`. The revision identifies the variant and cannot be passed to
   `map_sprite_add` for restoration.

The first request allocates storage for up to 2,048 variants shared across the
runtime. Each distinct image for a base slot adds one texture. Repeated requests
for the same baked image reuse its record, including at capacity. A new image
beyond the limit returns `VISE_ERR_OUT_OF_MEMORY`. Variants consume no extra
named slots or standard sprite revisions and never replace the base's active image.

Records and textures are retained for the session. Prepare a finite set of states
and reuse them. Do not generate a new image each frame, free or modify a record,
or retain pointers across core shutdown. Release only the original sprite hold.

## Swapping a title sprite

`map_sprite_swap` (Luau `vise.gameui.map.sprite_swap`, facade `GameUI.map.swap_sprite`, capability
`GameUI.capabilities.map_sprite_swaps`) makes one of the title's own sprite hashes answer with one of
ours. The sprite lookup is the only place the title turns a sprite hash into a picture, so every
user of that hash draws ours: map blips, the pause map's filter list and `~BLIP_<name>~` icons in
text. The hash of `~BLIP_<name>~` is `joaat("BLIP_<name>")`.

```luau
local face = map.sprite("face", { image = "my_mod/face.png", frame = "none" })
if face then
    map.swap_sprite("BLIP_EMOJI_TEMPERAMENT_01", "face")   -- by name, or the hash 0x21E7915E
    -- ...
    map.swap_sprite("BLIP_EMOJI_TEMPERAMENT_01", nil)      -- the title's own again
end
```

- `stock` is a hash, or from Luau a name that the plugin hashes. A sprite hash of ours is refused.
  The sprite is one from `map_sprite_add` that is held (from Luau, one this script holds).
- One swap per stock hash and the last call wins, across scripts too. At most 32 swaps at once.
- A swap ends when it is put back (`sprite` 0 or `nil`), when its sprite's last hold goes, when
  map sprites start again (a core restart), and from Luau when the script that made it unloads. A
  reload keeps the swaps the new version makes and puts back the rest; a failed reload puts the
  running version's swaps back.
- A hash the title has no sprite for can be swapped too: it then draws ours instead of nothing.
- Swaps change no title data. With none in use the lookup for title hashes costs one atomic load.

| Result | When |
| --- | --- |
| `OK` | the swap is in place or put back |
| `INVALID_ARG` | `stock` is `0` or one of our sprite hashes |
| `NOT_FOUND` | the sprite is not held, or (sprite `0`) the stock hash has no swap (from Luau, none this script made) |
| `OUT_OF_MEMORY` | 32 swaps are in use; nothing changes |
| `UNAVAILABLE` / `NOT_SUPPORTED` | as for `map_sprite_add` |

## Names, holds and reloads

The same name gets the same hash back and replaces the style's fields. Each add holds the style
and each remove releases one hold; the style places blips while it is held, so a reloaded script
that adds its style while initializing keeps it when the old version's `GameUI.close_all()`
releases its own hold.

From C, names are shared by every caller. In Luau each script's names are its own: the plugin joins
the script's file name to them, so two scripts that both call a style `"lookout"` get two styles,
and every version of one script gets the same one. The 255-byte limit includes that prefix.
The plugin also keeps each script's holds:

- a script can release only holds it has (`not_found` otherwise);
- whatever a script still holds is released when it unloads, also when it is reloaded or removed
  without `GameUI.close_all()`;
- a failed reload releases its holds and restores the running script's styles and sprite versions
  without reopening image or mask files.

The facade keeps one hold per name per script. Remove a style's blips before the style: a blip of a
style with no holds drops out of the pause map's filters. `GameUI.close_all()` removes blips first,
then styles, nested groups, top-level rows and sprites.

## Limits and results

A blip keeps its style's hash and the address of the look it was given, so neither is ever given to
anything else while the game runs, core restarts included. That bounds a session:

- **64 names.** A name keeps its hash for the session, held or not. The 65th different name answers
  `OUT_OF_MEMORY`.
- **256 looks.** A look includes the parent, sprite, colours, scale, category and style hash used
  for filtering. Reapplying the same look reuses its record. Changing a colour every tick uses
  one record per new colour. At the 257th distinct look, `map_style_add` answers `OUT_OF_MEMORY`
  and the style keeps its current look.

| Result | When |
| --- | --- |
| `OK` | the style hash is written to `out_style` (`map_style_add`), or one hold is released |
| `INVALID_ARG` | a null style or output, `size` below `32` bytes (or below `40` with `VISE_GAMEUI_MAP_STYLE_SCALE` or `VISE_GAMEUI_MAP_STYLE_CATEGORY`), an empty name or one with a control character (from Luau also a NUL inside the string), unknown flags, a colour above `0xFFFFFF`, a scale outside `0.5..2.0`, a parent that is a style of ours, an invalid category hash, a remove of `0` |
| `NOT_FOUND` | a missing parent or inactive row or group, a remove of a hash with no hold (from Luau, one this script does not hold) |
| `OUT_OF_MEMORY` | the 65th name or the 257th look; nothing changes |
| `UNAVAILABLE` | off the script thread, the hooks are missing (including a non-default `scale` without the sizing hook), or an add follows a map fault. Removal still releases holds after a fault |
| `NOT_SUPPORTED` | not build `1.0.2.1`, or a byte check failed (including a non-default `scale` when the sizing checks failed); from Luau also a core whose table has no style calls |

`out_style` is `0` after any result but `OK`. With an older core, whose `vise_gameui_api_v1` ends
at `picture_bind` or at `text_key_release`, the Luau plugin still binds the bridge, and
`vise.gameui.map.style_add/style_remove` answer `not_supported`.

## What stays alive

- `vise_core` pins itself before the map detours go in and stays loaded until the game exits, so a
  title thread inside a detour or its stub never runs unloaded code. The hook classes never free a
  stub that went live.
- The records a blip holds (the style record and its sprite, category and colour components) live in a fixed
  pool in `vise_core` and are never changed or reused until the game exits.
- At shutdown, `game_ui_map_rows_stop`, `game_ui_map_stop` and `game_ui_map_sprites_stop` each
  wait up to `500 ms` for readers before the core removes the corresponding patches. If removal fails (`game ui: map hooks left
  in place`), the remaining detours use stock behaviour. A blip keeps its records but drops
  out of the filters.
- A core restart in the same game keeps the names and the pool and drops the old start's holds:
  the same name gets its hash back, and its blips show again once a script holds the style.

## How the title finds a style

Addresses for `1.0.2.1`, relative to the image base.

- Adding a blip searches the title's sorted style table (address at `0x999AA00`, `u16` count after
  it, 0x28-byte entries) with `0x13CAC80`: the lowest entry whose key is not below the asked key,
  by unsigned compare, answering that entry's `+8` when its key matches, or null. A null answer
  makes the add fail.
- Applying a style applies its parent first (looked up the same way), then hands each of its
  components to the blip, which keeps the component's address. A record is
  `{parent, group, ?, count, components}`; group `0` leaves the blip's other styles on.
- A sprite component is `{vtable 0x63161F0, key at +8}` (16 bytes, as the factory at `0x1FBDA90`
  makes it). A colour component is 24 bytes (the factory at `0x1FBDAC0`): vtable `0x63163C0`, a
  slot mask at `+8` (`0x08` the glyph, `0x10` the plate), the colour at `+0x10` with red in the low
  byte, raw at `+0x14`. Each factory's bytes are checked from its allocation, 4 bytes in, past its
  `sub rsp`.
- The map, the radar and the map's hover draw a blip only when the style set test (`0x2A5D460`)
  finds one of the blip's styles in the set the filter chose, through the set lookup at
  `0x1D6340`.

## The two style detours

- **The style search is replaced** with a `JumpHook` (its prologue branches, so nothing of it is
  moved): a hash of ours asked of the title's style table answers our record, every other search is
  the title's, ported in `title_style_search`. Hashes of ours are `0x4D53544C + slot`.
- **The style set test's call of the set lookup** (`0x2A5D487`) is retargeted with a `CallHook`: a
  stock filters check the parent style unless a custom category has no explicit parent. In that
  case they check the custom style itself. Custom filters match the category or its parent row.

Both install after the phone hooks, all or none, with the other threads suspended, since title
threads already run. 24 byte checks cover the search and its caller, the style apply, the sprite and
colour components and their draw, the style set test, its three callers and the set lookup; nothing
installs unless all 24 match (`game ui surfaces: ... map=ready (verified 24 of 24)`).

The detours take no lock: each slot's record pointer is an atomic that add and remove swap.
A fault in what a detour does differently from the title (answering our record, or asking the set
about the parent) turns map styles off until the game restarts: that call gets the title's own
answer, `vise.gameui.status()` says `map=disabled` and `GameUI.capabilities.map_styles` is `false`,
and from then on the search answers the title's keys only and the set test asks every hash as it
is.

A warning names the operation that faulted.

## Threading

Style, sprite and row calls run on the script thread and answer `UNAVAILABLE` elsewhere. The fault
guard covers the parent check in `map_style_add` and reads of the title's sprite table.

## Pause-map filter rows and nested groups

`map_row_add` and `map_row_remove` (Luau `vise.gameui.map.row_add/row_remove`, facade
`GameUI.map.row` and `GameUI.map.remove_row`) add custom filter rows to the pause map's left filter
list (`0x2E7CBED6 +0x18`, up to 7 active top-level rows alongside the title's 9) and 1-level-deep
nested groups inside a custom row's marker list.

```luau
local GameUI = require("game_ui")
local map = GameUI.map

local row = map.row("my_mod", { label = "My Mod", image = "icons/my_mod.png" })
local sub = if row then map.row("my_mod_sub", { label = "Subgroup", parent = row }) else nil
local pin = map.sprite("my_mod_pin", { image = "icons/my_mod.png", shape = "pin" })
local style = if sub and pin then map.style("my_mod_pin", {
    sprite = pin, scale = 1.25, category = sub,
}) else nil
if style then
    local placed = false
    vise.on_tick(function()
        if placed then
            return
        end
        local blip = map.blip({ x = 1960.5, y = 1571.4, z = 5.5 }, { style = style, text = "My Marker" })
        if blip then
            placed = true
        end
    end)
end
vise.on_unload(function() GameUI.close_all() end)
```

- Pass the returned row or group hash as `category` in `GameUI.map.style` (C
  `VISE_GAMEUI_MAP_STYLE_CATEGORY`). When `parent` style is omitted, blips of that style appear
  only under their custom filter row (and parent row when nested) instead of stock `Safehouses`.
- Optional `image` (PNG/JPEG/BMP/GIF inside `scripts/`) is fitted into a `128x128` texture with a
  `26px` transparent inset. By default its colours stay intact when focused; set `glyph = true`
  (`VISE_GAMEUI_MAP_ROW_GLYPH`) to keep only alpha and let the title tint it like stock glyphs.
  Nested groups cannot set an image or glyph.
- Changes to the top-level filter rows take effect the next time the pause map opens. A fault in
  the core map-row detours turns `map_rows` off until the game restarts (`map_rows=disabled`,
  `GameUI.capabilities.map_rows == false`). The optional row-colour hook degrades independently:
  if it does not install or faults, `map_rows` stays active and full-colour row icons fall back
  to the title's monochrome tinting.
