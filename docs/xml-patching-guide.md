# Layered XML / Meta Patches (`.vpatch.json`)

`vise-vfs` can change a stock `.meta` or `.xml` by applying small patch files instead of shipping a whole copy. Several mods can touch the same document. Nobody repacks an `.rpf`. The game still opens the normal virtual path (`common:/…`, `platform:/…`).

This sits next to Layer 1 loose overrides. A full file under `mods/common/…` still works, and it is described in [vfs-modding-guide.md](vfs-modding-guide.md). A patch is the better default when you only need to change a few fields.

## Why a patch beats a copied file

A copied `handling` document is the whole file. Two mods that each ship a copy cannot both win, and every game update forces you to re-copy. A `.vpatch.json` is the list of edits. Mods that touch different attributes all apply. Mods that touch the same attribute resolve in a fixed order, and `vise.log` names the winner. Uninstall is deleting the patch folder.

The image does not keep plaintext copies of those documents in `common.rpf` or `data.rpf` (both are RPF9, magic on disk `9FPR`). Paths it does name are catalogued in [re-deep/rpf-tuning-catalog-1.0.2.1.md](re-deep/rpf-tuning-catalog-1.0.2.1.md). A patch `target` must be the virtual path the game passes to `GetDevice`, including the suffix the game appended.

## Where to put the files

```text
<runner>/mods/patches/<mod_name>/<anything>.vpatch.json
<runner>/mods/<mod_name>/patches/<anything>.vpatch.json
<runner>/packages/<id>/patches/<anything>.vpatch.json
```

All three locations are read (both startup and live Rescan). `<mod_name>` is the loose folder name; `<id>` is an active one-folder package with `vise.mod.json` (its patches are tracked as `@pkg/<id>/patches/...`). Patch files are not loose overrides: `vise-vfs` does not publish them as `patches:/…` or `<mod_name>:/patches/…`.

Generated files go to `mods/.vise_cache/<hash>.meta` and preset toggle state goes to `mods/.vise_presets.json` (created on demand even in package-only installs so package folders stay read-only). Leave `.vise_cache/` alone; it is rebuilt on rescan. Paths longer than **250 bytes** are skipped, same rule as Layer 1. Keep the runner path short (`D:\GTA6\Larp\bin\` is plenty).

Turn a loose patch mod off by moving its folder to `mods/patches/.disabled/<mod_name>/`, a unified package off by moving `packages/<id>/` to `packages/.disabled/<id>/`, or a single file off by setting `"enabled": false`. Then rescan.

## Rescan

`F4` or `Insert` → **Extensions & Custom Menus** → **VISE VFS (mods/ & stream/)** → **Rescan mods/ & mods/stream/**.

Startup reads the patch folders too. After a rescan, `vise.log` gets one line:

```text
[vise-vfs] patch scan: 3 file(s), 2 target(s), 1 conflict(s), 0 binary-skip(s)
```

A binary `.ymt` (or any file whose header is `RSC8`, `RBF0`, or `PSIN`) is not text. The patch is skipped and the stock file loads. The log says so. Text ops on those containers wait until a later reader exists.

## Schema `vise.xml_patch.v1`

UTF-8 JSON. One object. Unknown top-level fields are ignored. `schema`, `id`, `target`, and `ops` are required.

| Field | Required | Meaning |
| :--- | :---: | :--- |
| `schema` | yes | Exactly `vise.xml_patch.v1`. |
| `id` | yes | Stable id, `[A-Za-z0-9][A-Za-z0-9._-]{0,63}`. Used in logs and as the sort key. |
| `target` | yes | Virtual path the game opens, e.g. `common:/data/control/prompts.meta`. Case and slash direction do not matter. |
| `priority` | no | Integer, default `0`. Higher runs later and wins. |
| `enabled` | no | Default `true`. `false` drops the whole file. |
| `preset` | no | Pause / Extensions toggle. See below. |
| `ops` | yes | Array of op objects, in order. Empty is legal and does nothing. |

`xpath` is a short absolute path, not full XPath.

- `/Root/Child/Field`
- `/Root/Item[@type='WITNESS']` pins one attribute on that element
- `/Root/Sub[0]` is a zero-based index among elements with that name
- No `//`, no wildcards, no functions, no `|`

Attribute filters compare the attribute's text, case-sensitive.

### Ops

Every op has `"op"` and `"xpath"`. A failed op is logged and skipped. Later ops in the same file still run.

| `op` | Fields | Effect |
| :--- | :--- | :--- |
| `set_attr` | `attr`, `value` | Set an attribute that already exists. Missing attribute is an error. |
| `add_attr` | `attr`, `value` | Add an attribute that does not exist yet. An existing one is an error. |
| `scale_attr` | `attr`, `factor` | Multiply the current number by `factor`. Runs on the value left by earlier ops. Non-numeric text is an error. |
| `set_text` | `value` | Replace the element's text. |
| `bitset_set` | `attr`, `bit` | Set bit `bit` (0..63) on an integer attribute. |
| `bitset_clear` | `attr`, `bit` | Clear that bit. |
| `append_child` | `xml` | Parse `xml` as one element and append it to the node. |
| `remove_node` | | Remove the matched element. |
| `upsert_item` | `key_attr`, `key`, `attrs` | Find a direct child whose `key_attr` equals `key`. If it exists, set each entry in `attrs`. If it does not, append a child with that attribute and those attrs. |

`value` and `key` are strings in the file even when they are numbers. `factor` is a JSON number. `bit` is an integer. `attrs` is an object of string values. `xml` is a string you write. It is your element, not a copy of a game file.

### Order and conflicts

Files are sorted by `priority` (low to high), then `id`, then the patch path. Inside a file, `ops` run from first to last. The later write wins.

A conflict is two ops that set the same attribute, or a `bitset_set` and a `bitset_clear` on the same bit. The log names both mods and the values. Ops on different attributes are not conflicts, even on the same element. `scale_attr` uses whatever number is there at that moment, so a later scale sees an earlier `set_attr`.

If someone also drops a full loose file on that virtual path, that file is the base and the patches still apply on top. The game reads the cached result, not the loose file and not a second copy of the archive.

## Handling

The image names the handling stem `common:/data/ai/DefaultVehicleAiHandlingEntry`. It does not store `handling.meta`. Field names live inside the document, which is not plaintext in the RPF. Once you know a field is text, scale it:

```json
{
  "schema": "vise.xml_patch.v1",
  "id": "drift-pack",
  "target": "common:/data/ai/DefaultVehicleAiHandlingEntry",
  "priority": 200,
  "ops": [
    {
      "op": "scale_attr",
      "xpath": "/CHandlingData/fInitialDriveForce",
      "attr": "value",
      "factor": 1.15
    },
    {
      "op": "set_attr",
      "xpath": "/CHandlingData/fInitialDriveMaxFlatVel",
      "attr": "value",
      "value": "165.0"
    }
  ]
}
```

Put it at `mods/patches/drift-pack/handling.vpatch.json`. A second mod with `priority` 100 that also sets `fInitialDriveMaxFlatVel` loses to this one, and `vise.log` says `drift-pack` won. If the stock file is `RBF0` or `PSIN`, the log says the patch was skipped instead of writing a broken file.

A tune document opened through `%sdata/tune/%s.meta` uses the filled-in path as `target`, for example `common:/data/tune/myvehicle.meta` when that is the path `GetDevice` sees.

## `dlclist.xml`

The format in the image is `common:/data/levels/%s/dlclist.xml`. For Americas that is `common:/data/levels/americas/dlclist.xml`. Register one pack without replacing the list:

```json
{
  "schema": "vise.xml_patch.v1",
  "id": "vice-traffic",
  "target": "common:/data/levels/americas/dlclist.xml",
  "priority": 50,
  "ops": [
    {
      "op": "upsert_item",
      "xpath": "/SExtraTitleUpdateData/dlcExtraTitleUpdate",
      "key_attr": "dlc",
      "key": "dlcpacks:/vice_traffic/",
      "attrs": {
        "dlc": "dlcpacks:/vice_traffic/",
        "enabled": "true"
      }
    }
  ]
}
```

`upsert_item` updates that `dlc` if another mod already appended it, and inserts it otherwise. `append_child` is the blunt version when you do not have a key:

```json
{
  "op": "append_child",
  "xpath": "/SExtraTitleUpdateData",
  "xml": "<Item type=\"SExtraTitleUpdateMount\" dlc=\"dlcpacks:/vice_traffic/\" enabled=\"true\" />"
}
```

Use your own pack name. Do not paste the game's list into the patch.

## Wanted and witness flags

`1.0.2.1`'s image has no `wanted`, `witness`, `police`, or `law` virtual path. The catalog domain `wanted_law` is empty. If the game opens a tune file for this, the `target` is whatever `GetDevice` receives (often the `%sdata/tune/%s.meta` pattern once both slots are filled). Confirm the path from `vise.log` with **Verbose Redirect Logging** on, then patch flags with bits instead of replacing the mask:

```json
{
  "schema": "vise.xml_patch.v1",
  "id": "quiet-witnesses",
  "target": "common:/data/tune/wanted.meta",
  "priority": 100,
  "preset": {
    "label": "Quiet witnesses",
    "blurb": "Clears the witness-report bit and sets the ignore-witness bit on the ambient law flags.",
    "default_on": true
  },
  "ops": [
    {
      "op": "bitset_set",
      "xpath": "/CWanted/Flags",
      "attr": "value",
      "bit": 24
    },
    {
      "op": "bitset_clear",
      "xpath": "/CWanted/Flags",
      "attr": "value",
      "bit": 25
    },
    {
      "op": "set_attr",
      "xpath": "/CWanted/Item[@type='WITNESS']",
      "attr": "enabled",
      "value": "false"
    }
  ]
}
```

`target` above is the shape of a tune path, not a string found in the executable. Change it to the path your log shows. Bit 24 and bit 25 are the patch author's choice of flag bits. `set_attr` fails cleanly if `enabled` is not already on that element. Use `add_attr` to create it.

`remove_node` drops a node a later mod might have edited. Prefer `bitset_*` and `set_attr` for flags so other mods can still compose.

## Presets on the Pause menu

Add `preset` when the player should flip the mod without deleting files. One folder with one or more patch files that share a label is one preset. `default_on` controls the first boot. After that, the toggle is remembered for the session and reapplied on rescan.

The row shows up in two places:

- **Extensions & Custom Menus → VISE VFS**, as a toggle named by `label`.
- The game Pause menu, under **VISE Plugins**, when the host has the `pause_menu` capability. Accept toggles it. The label is at most 255 bytes.

`blurb` is the Extensions description. Turning the preset off drops its ops and rebuilds the cache. The `.vpatch.json` stays where it is.

## Shipping it in a unified one-folder package

A patch mod (optionally paired with scripts, native plugins, `stream/`, `textures/`, or `overrides/`) can ship as one self-contained `packages/<id>/` directory with zero duplication into `mods/`. In `vise.mod.v1` (`packages/<id>/vise.mod.json`), `entry` is optional — omit it for a patch-only or asset-only package:

```text
packages/quiet_witnesses/
├── vise.mod.json
├── patches/
│   ├── preset.json          # optional vise.xml_preset.v1 toggle manifest
│   └── wanted.vpatch.json   # loaded directly by vise-vfs as @pkg/quiet_witnesses/patches/...
└── scripts/
    └── main.luau            # optional; omit "entry" in vise.mod.json if unused
```

```json
{
  "schema": "vise.mod.v1",
  "id": "quiet_witnesses",
  "name": "Quiet Witnesses",
  "version": "1.0.0"
}
```

Disable or uninstall the entire mod atomically by moving `packages/quiet_witnesses/` to `packages/.disabled/quiet_witnesses/` (or deleting that one folder). Preset toggle state (`mods/.vise_presets.json`) and merged XML output (`mods/.vise_cache/`) remain under `mods/` so the package directory stays clean and read-only.

Do not ship `xinput1_4.dll`, `vise_core.dll`, `vise.ini`, or anything from `mods/.vise_cache`.

## Safety

Same rules as Layer 1 in [vfs-modding-guide.md](vfs-modding-guide.md):

- No symlinks, no `..`, no control characters.
- 250-byte UTF-8 cap on the cache path `fiDeviceLocal` will open.
- `mods/stream/` stays Layer 2. Do not put `.vpatch.json` there.
- A binary header is skipped, not rewritten.
- Conflicts are ordered and written to `vise.log`. They do not crash the load.
