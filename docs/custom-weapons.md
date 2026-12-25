# Custom weapons: register a full standalone weapon at runtime

`vise.weapon.register(opts)` registers a **new standalone weapon** on GTA VI `1.0.2.1`: its own weapon hash and weaponspec/item hash, its own display name, its own icon swap, and its own native identity when granted, equipped, saved and dropped. It doesn't relabel a stock carrier.

This works from a normal Luau script on a script tick — no archive rebuild or loader needed.

```luau
local ok, info = vise.weapon.register({
    name = "weapon_melee_katana",                  -- new weapon hash (JOAAT of the string)
    spec = "weaponspec_melee_katana_default",      -- new weaponspec + ITEMDATABASE item hash
    template = "weaponspec_melee_machete_default", -- stock weapon/spec to clone stats/model from
    label = "Katana",                              -- display name everywhere the label is looked up
    icon = "weaponspec_melee_katana_default",      -- new icon texture name (MM3-64 key)
})

if ok then
    -- Give it with the normal give path; the item hash is info.spec_hash (== info.item_hash).
    vise.native.call("VISE::_GIVE_ITEM_TO_PED", "h,u32,i32->i32", ped, info.item_hash, 1)
else
    vise.log("weapon refused: " .. tostring(info))
end
```

`vise.weapon.can_register()` is true once the registration bridge and the 1.0.2.1 weapon/weaponspec catalogs are available; the read-only catalog queries (`vise.weapon.catalog`, `find`, `ammo_catalog`, `default_ammo`) keep working as before. `is_registered(key)`, `registered_count()` and `list_registered()` inspect what this session registered.

## What `register` does

1. **Clones both weapon registries.** The game keeps a weapon's definition in two offset-heap catalogs over the item-database base: `CWeaponInfo` keyed by the `weapon_*` hash, and the weaponspec catalog keyed by the `weaponspec_*` hash (also the shop/inventory item hash). VISE clones the template's row in each catalog into game-allocated memory (inside the offset window), rewrites the keys, points the new weaponspec row at the new `CWeaponInfo` row, and publishes both offset tables sorted by key. The template's rows and offset arrays are never changed.
2. **Clones the item record and UI data.** The new weaponspec/item hash gets the template's ITEMDATABASE item record and UI entry (name labels, raw records, tint) through the game's own sorted tables, so `FILLOUT_UI_DATA`, localization, wheel/inventory lookups and item validity see it.
3. **Serves the label.** When `label` is given, VISE serves those words for the new weaponspec hash and for the cloned item name-label text hash on the game's text paths (both the plain text lookup and the title's LocalizedText path). The label follows the weapon to the wheel, inventory, shops and dropped pickups.
4. **Swaps the icon key.** When `icon` is given, VISE computes its 64-bit texture-pool key (MurmurHash3 x64-128 low half of the lower-cased name, the same key `scripts/stream-texture` uses) and replaces the stock icon key inside the cloned item UI raw records. Pass the stock template as a `weaponspec_*` name string (for example `"weaponspec_melee_machete_default"`), or set `template_icon`, so VISE also knows the stock icon key to replace. `info.icon_swapped` reports how many 8-byte keys were replaced.
5. **Keeps drops native.** Nothing about drop handlers is replaced: the cloned weaponspec/item and its label/icon make a dropped pickup carry the new weapon/spec hash, name and icon, and picking it up returns the same custom weapon. `droppable = true` is the default; passing `false` is refused on `1.0.2.1`.

Call `register` on a script tick (the game script thread). The same request again is success and keeps the first registration; a different hash/identity for a weapon or spec already registered, or a hash that collides with a stock row, is refused. At most 32 custom weapons are registered per session; rows stay until VISE shuts down (when the original catalog headers are restored).

## Options and result

| Option | Required | Meaning |
| --- | --- | --- |
| `name` | yes | New weapon hash (`CWeaponInfo` key). A string is JOAAT32-hashed (not a hex literal); a number is the u32 hash. `0` is refused, and stock/registered collisions are refused. |
| `spec` | no | New weaponspec hash (weaponspec catalog key and ITEMDATABASE item hash). Defaults to the `name` hash. A string is JOAAT32-hashed. |
| `template` | yes | Stock weapon hash or weaponspec hash/name to clone stats/model/behavior metadata from. A string that is a `weaponspec_*` name also gives VISE the stock icon key automatically. |
| `label` | no | Display name, 1–255 UTF-8 bytes, no control characters. When omitted the template's display name stays. |
| `icon` | no | New icon: a plain string is the texture name (MM3-64 key); a `"0x..."` string or number is an explicit 64-bit texture key; `false` keeps the template icon. |
| `template_icon` | no | Stock icon texture name/key found in the cloned UI raw records and replaced by `icon`. Defaults to the `template` string when that is a `weaponspec_*` name. |
| `droppable` | no | Default `true`. Drops are native and use the new identity; `false` is refused. |

On success `register` returns `(true, info)`:

| Field | Meaning |
| --- | --- |
| `weapon_hash` | New `CWeaponInfo` key. |
| `spec_hash` / `item_hash` | New weaponspec and ITEMDATABASE item hash (the hash to grant, drop and label). |
| `template_weapon_hash` / `template_spec_hash` | Resolved stock template pair. |
| `label`, `label_text` | Display name (or nil) and the item name-label text hash (`0` without a label). |
| `icon`, `icon_key`, `template_icon_key` | Texture name given, new 64-bit key as `"0x..."` text, and the replaced stock key. |
| `icon_swapped` | How many stock icon keys were replaced in the cloned UI raw records. |
| `droppable` | Always `true`. |

`spec` and `name` accept strings or numbers in the same way as other VISE hash-taking APIs: strings are names hashed with `vise.joaat` (case-insensitive), numbers are the u32 hash itself.

## Adding the icon texture

The icon key VISE bakes into the new item's UI data is the MM3-64 key of the `icon` name. To give the weapon its own art, add that texture to the game's UI texture pool with VISE's built-in runtime texture plugin, exactly like a prop texture:

```powershell
py -I scripts\stream-texture\stream_texture.py add `
  --pool "<game>\data\ttdb\ui\ttdb_ui.ttpf" `
  --template weaponspec_melee_machete_default `
  --name weaponspec_melee_katana_default `
  --png katana_icon.png `
  --out "<runner>\mods\textures\weaponspec_melee_katana_default.dgtex"
```

- `add` hashes the new texture name with MM3-64 and adds it to `data/ttdb/ui/ttdb_ui.ttpf`; the name must match the `icon` option (case-insensitively, `\` folded to `/`).
- The tool adds a `_N` suffix and rewrites the name when the key would sort before the pool's last key or collide; if it prints a suffixed name, pass that printed name to `icon` instead.
- Card textures follow the game's stock `GRID_SML_L_WPN_*` naming layer; the stock template's UI raw records carry the inventory/wheel icon key, and this API swaps that key. Whether the title derives a separate card texture name from the new weaponspec automatically is not yet verified live; keep the stock card look or supply a texture using the same `stream_texture.py add` flow and verify in-game.
- Without an `icon`, the new weapon keeps the template's icon.

## Granting, equipping and dropping

Use the normal native paths on the new hashes:

- Give: `VISE::_GIVE_ITEM_TO_PED` with `info.item_hash` (the weaponspec hash), the same call used for stock weapons. `WEAPON::HAS_PED_GOT_WEAPON` and selection resolve the new hash after the game's give task finishes a few frames later.
- Equip/readback: `WEAPON::SET_CURRENT_PED_WEAPON` / `GET_SELECTED_PED_WEAPON` use the new weapon/spec row; `WEAPON::IS_WEAPON_VALID` and group queries see it through the cloned `CWeaponInfo` row.
- Drop: the game's own `WEAPON::MAKE_PED_DROP_WEAPON` and drop-all paths create a pickup whose identity is the new weapon/spec; its name comes from the served label and its icon key from the cloned UI data.

`vise.shop.add_item` can list the new item hash in shops separately if you want a stock shop entry; shop stock is not changed by `register`.

## Limits and risks

- **Template behavior, model and metadata are shared.** The new rows clone the template's pointers to its read-only `CWeaponInfo` info object, weaponspec descriptor and component list. Stats, hit timing, animations, audio, model and attachments are the template's; this API is for a new identity, label, icon and drop behavior, not new hit timing or a custom model. A custom held/dropped mesh still needs a model swap or data/archive work as before.
- **Only the 1.0.2.1 build is mapped.** `can_register()` is false on another build. Allocation uses the game's allocator and requires the new row addresses to lie within the item-database base's 32-bit offset window; registration returns an error rather than publishing a bad offset if not.
- **Not yet verified in a live game session.** All catalog/UI/text code is statically verified against `game_scarlett_master.exe` and covered by synthetic offline tests, but the full end-to-end run (grant, wheel/inventory icon and card rendering, shop listing, drop/pickup, save/load with a brand-new hash) needs live testing on a disposable save. A brand-new weapon hash is not known to the title before the script runs, so items saved before the script registers may be dropped on load as with other mod items.
- **Icons and cards.** Icon key swapping relies on the stock item UI raw records containing the template's icon texture key. If a template's raw records don't hold that key, `icon_swapped` is 0 and the game's own spec-name resolution (or adding a card texture per convention) still applies; verify the wheel/inventory card and pickup icon live.
- **Registrations last until VISE shuts down and are session-only.** The same request re-run after a hot reload is idempotent; different requests on the same hashes are refused, and VISE restores the original catalog headers at shutdown.

See also [Weapon dyes, palettes and wraps](weapon-dyes.md), [Custom textures](custom-textures.md), [Luau cookbook](luau-cookbook.md), and the runnable example `scripts/examples/custom_weapon_demo.luau`.
