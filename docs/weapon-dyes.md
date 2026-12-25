# Weapon dyes, palettes and wraps: add your own to the weapon Cosmetics

Three Luau functions add new entries to the weapon Cosmetics menus on game build `1.0.2.1`, each with its own name, price and preview tile in the shop menu. The stock entries stay as they are, and no game file is changed.

| Function | Menu | What you give it | Tried in game |
| --- | --- | --- | --- |
| [`vise.weapon.register_dye`](#dyes) | Colors > Dye | a colour | yes: shown, bought, right colour, still owned after a restart |
| [`vise.weapon.register_palette`](#palettes) | Palettes | dyes you registered | yes: shown, bought, looks right on the weapon, still owned after a reload |
| [`vise.weapon.register_wrap`](#wraps) | Wraps | a texture | yes: shown, bought, looks right on the weapon, still owned after a reload |

The option [`section`](#a-subtab-of-your-own) is tried in game for all three.

## The same for all three

- Call the function once when the script starts. VISE puts the entry into the game as soon as the game's tables are loaded.
- `name` is the id: 1-48 characters of `a-z`, `0-9`, `_`. The item hashes are made from it, so a renamed entry is a new one. Start it with the name of your mod.
- `label` is the name in the shop: 1-64 UTF-8 bytes, no control characters, no space at either end.
- `section` is optional: [a subtab of your own](#a-subtab-of-your-own).
- `price` is optional, in dollars, 0-10000000. The default is the price of the stock entries.
- The result is `(true, info)` or `(false, reason)`. `info.ready` is false at first; `list_dyes()`, `list_palettes()` and `list_wraps()` return the entries of this session with their current state.
- The same `name` again changes the entry in place, so you can tune it in a hot-reloaded script.
- When the game loads one of its tables again, VISE puts the entries back within about a second.
- At most 16 dyes, 16 palettes and 16 wraps, all mods together.

### A subtab of your own

The game splits these menus into subtabs. Without `section` an entry goes right after the stock one it is cloned from:

| Menu | Stock subtabs | Without `section` |
| --- | --- | --- |
| Dye, for every weapon part | Classic, Colorful, Premium, Special | Colorful, after Cobalt |
| Palettes | Classic only, so the menu shows no tabs | after the stock palette with the same finish |
| Wraps | Signature, Classic, Modern, Bonus | the subtab of the stock wrap in `like`; Signature by default |

With `section = "My Colours"` it goes into a new subtab with that title, after the stock ones. The title follows the rules of `label`; entries with the same title in the same menu share the subtab. A changed `section` counts from the next game start at the latest: an entry that is in a menu stays there until the game loads its shop menus again. Where VISE cannot make the subtab, the entry goes next to the stock ones and `vise.log` says so.

A section is made with the same natives as [a clothing mod's section in the wardrobe](native-wardrobe-store.md#menu-lists-item-sets).

## Dyes

`vise.weapon.register_dye(opts)` adds a **new colour** to the Dye menu. Every weapon that takes the stock Cobalt dye takes the new one.

```luau
local ok, info = vise.weapon.register_dye({
    name = "my_mod_ember",  -- id: a-z, 0-9 and _; keep it, saves refer to it
    label = "Ember",        -- name shown in the shop
    color = "#FF5A1F",
    price = 250,
    section = "My Colours", -- optional: a subtab of your own
})
if not ok then
    vise.log("dye refused: " .. tostring(info))
end
```

That is the whole mod.

### Options and result

| Option | Required | Meaning |
| --- | --- | --- |
| `name`, `label` | yes | [See above](#the-same-for-all-three). |
| `color` | yes | `"#RRGGBB"`, or a number `0xRRGGBB`. |
| `price` | no | Default 115, the price of the stock Cobalt dye. |
| `section` | no | Title of [a subtab of your own](#a-subtab-of-your-own). |

`info` has `name`, `label`, `color`, `price`, `items` (the item hash of each of the six paint zones) and `ready`.

### What it does

A stock dye is six shop items, one per paint zone. For each of them VISE clones the Cobalt item:

1. **Colour record and colour item** (catalogs at RVA `0x08568288` and `0x0A922F88`): a new colour with your RGB and a new item that uses it, in game-allocated memory. The stock rows are not changed.
2. **Zone lists** (`0x085683E8`): the new item goes into every list that has the Cobalt item, which is what makes a weapon accept it.
3. **Shop:** item record, name, menu lists (next to Cobalt, or in your `section`) and price, as for other mod items ([store natives](native-wardrobe-store.md)). The game's purchase check refuses items without an unlock record; VISE answers it for mod items.
4. **Preview tile:** a row with your colour in the game's loaded table of these tiles, which it calls swatches (`shop_swatches`, `0x08D479F8`). Nothing is replaced on disk, so it works together with a mod that ships its own `shop_swatches`.

If a table does not have the expected shape, VISE changes nothing and says so in `vise.log`.

## Palettes

A palette paints a whole weapon at once with dyes you registered before. The dyes are sold on their own too.

```luau
vise.weapon.register_palette({
    name = "my_mod_sunset",
    label = "Sunset",
    main = "my_mod_ember",    -- a dye registered before this call
    accent = "my_mod_night",  -- optional
    polymer = "my_mod_gold",  -- optional, see below
    metallic = true,          -- optional
})
```

| Option | Required | Meaning |
| --- | --- | --- |
| `name`, `label` | yes | [See above](#the-same-for-all-three). |
| `main` | yes | `name` of the dye for the main parts. It must be registered in this session, like the other dyes here, else the result is `(false, "register its dyes first")`. |
| `accent` | no | `name` of the dye for the small parts and the furniture. Without it they get the dark colours of the stock palettes. |
| `secondary`, `minor`, `internal`, `polymer` | no | `name` of a dye for [one kind of part](#a-colour-for-each-part). |
| `metallic` | no | `true` for the metallic finish of the stock Bronzed palette, otherwise the matte one of Overgrowth. |
| `section` | no | Title of [a subtab of your own](#a-subtab-of-your-own). |
| `price` | no | Default 25, the stock price. |

`info` has `name`, `label`, `price`, `item` (hash of the shop bundle) and `ready`.

A stock palette is a shop bundle: a list of paint items. VISE copies the stock bundle's records (`+0x18`, `+0x90` and `+0xD8` of the shop data at `0x0ABB9AA8`), puts your dyes in place of its paint, and adds name, menu entry, price and preview tile. A weapon stores the dyes, not the palette, so a save needs only the dyes.

### A colour for each part

A palette can have up to five colours, one for each entry of the game's Colors menu that takes dyes:

| Colors menu | Option | Without it |
| --- | --- | --- |
| Primary Frame | `main` | required |
| Secondary Parts & Attachments | `secondary` | `main` |
| Minor Parts & Fixings | `minor` | `accent` |
| Internal Mechanisms | `internal` | `accent` |
| Polymer Furniture | `polymer` | `accent` |

Not every weapon has all of these parts. Wood Furniture has stains instead of dyes; a palette leaves it to the stock palette it is made from. The preview tile shows `main` and the first two other colours, with `metallic` only the first.

## Wraps

A wrap is a repeating picture over the whole weapon. The picture is a texture that `vise-textures.asi` adds to the game ([custom textures](custom-textures.md)):

```text
python scripts/stream-texture/stream_texture.py add --pool "<game>/data/ttdb/weapons/weapon_liveries.ttpf" \
    --template 0x881F432D634DDD2D --png hearts.png --name my_mod_hearts --out hearts.dgtex
```

The template is the texture of the stock wrap "Spring is Coming": 512 x 512, so draw a seamless tile of that size. Put the `.dgtex` in `mods/textures/<your mod>/` and use the key the tool prints:

```luau
vise.weapon.register_wrap({
    name = "my_mod_hearts",
    label = "Hearts",
    texture = "0xFFFA32FBA4E34FDE", -- vise-validate: model-hash
})
```

The key is a string because Luau numbers cannot hold 64 bits. The comment tells `validate-luau-scripts.py` that it is not a native hash.

| Option | Required | Meaning |
| --- | --- | --- |
| `name`, `label` | yes | [See above](#the-same-for-all-three). |
| `texture` | yes | Texture key, `"0x"` and 16 hex digits. |
| `like` | no | Item hash of the stock wrap to copy, one that is in the Wraps menu; it decides scale, finish and tint. Default `0xE62F53EC`, "Spring is Coming", which shows the picture's own colours. |
| `section` | no | Title of [a subtab of your own](#a-subtab-of-your-own). |
| `price` | no | Default 825, the stock price. |

`info` has `name`, `label`, `price`, `item` (hash of the shop item) and `ready`. A changed `like` counts from the next game start.

VISE clones the stock wrap's item with its pattern and finish records (same catalogs as the dyes) and its surface preset (map at `*(0x08D47538) + 0x10`), and points the copy at your texture. The stock wrap must use exactly one texture of its own. The wrap goes on sale only once its look is in the game; until then `vise.log` says that it waits.

## Saves

A weapon keeps its custom look in the save. VISE makes the items exist again when the save loads, before any script has run:

| | What the saved weapon refers to | Where VISE keeps it |
| --- | --- | --- |
| Dye | the dye's items | `vise_weapon_dyes.txt` |
| Palette | the items of its dyes, not the palette | nothing of its own: its dyes are in `vise_weapon_dyes.txt` |
| Wrap | the wrap's item | `vise_weapon_wraps.txt`; its `.dgtex` must stay installed too |

Both files are next to `vise_core.dll`. After you remove the mod, its dyes, palettes and wraps are no longer sold, but weapons that already have them keep them. To drop dyes or wraps for good, repaint such weapons first, then delete the file.

## If something is missing

Look in `vise.log`:

| Line | Meaning |
| --- | --- |
| `weapon dye '...' added to the Dye menu`, `weapon palette '...' added to the Palettes menu`, `weapon wrap '...' added to the Wraps menu` | done |
| `...: shop side waits (<step> <result>)` | not on sale yet; VISE tries again every second, or every five. Result `-1`, and `price 2`: a shop table is not loaded yet. `-3`: no memory for some of the menus. `price 3`: the item already has a price that is not from its registration (another mod set it); it is kept, and the entry does not get `ready` before the next game start. `price 4`: VISE cannot set prices in this game build, so nothing goes on sale |
| `... not added: ...` | refused. For a palette, `bundle -3` means that the game already uses its hash (choose another `name`), and `-4` or `-5` that there was no memory or the stock palette looks different than expected |
| `...: section '...' is only in N of M menus` | in the other menus of that kind the section could not be made; there the entry is next to the stock ones, or not at all when this game build has no such menu |
| `... could not be read; it is left as it is` | `vise_weapon_dyes.txt` or `vise_weapon_wraps.txt` exists but could not be read; VISE does not write to it before the next start, so new entries are not kept for the save |
| `... not written; a weapon may lose its dye or wrap at the next start` | VISE could not write these two files; check that its folder is writable |
| `weapon wrap '...' still waits: ...` | no weapon tables, or the stock wrap in `like` was not found or has no usable look |
| `...: no menu for section '...'` | the entry went next to the stock one instead |
| `weapon dyes: faulted, off until restart` | an error in the game's tables; please report it with the log |

A wrap that is sold but shows the wrong picture or none: check that the `.dgtex` is in `mods/textures/` and that its key is the one in the script.
