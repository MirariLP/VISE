# Custom textures: your own images on a prop or weapon

VISE's built-in runtime texture-add plugin (`plugins/vise-textures.asi`) gives a cloned model its own images without modifying any game file:

- **`plugins/vise-textures.asi`** reads every `.dgtex` file under `<runner>/mods/textures/` at start-up and serves the added or replaced textures to the game through its DirectStorage texture-pool reads. When there are no `.dgtex` files it stays in standby and hooks nothing.
- **`scripts/stream-texture/stream_texture.py`** turns a PNG into a `.dgtex` file using a stock texture as the format/size template, and points a cloned `.zdr` model's shader 0 texture slots at the new texture names. It is the texture companion to [`scripts/stream-prop`](custom-props.md).

For a separate game installation, set `VISE_GAME_DIR` to the absolute folder containing `data/ttdb` before starting the launcher. Otherwise the plugin checks the executable folder, the runner’s sibling `game` folder, VODKA’s `gameDir` for VODKA installs, then the working directory. Check the `game folder` line in `vise.log` to confirm which location was selected.

The same `.dgtex` (DGTX v2) files work with the standalone `texswap.asi` plugin, but run only one of the two plugins at a time: both hook the same DirectStorage file/queue slots on `1.0.2.1`.

## 1. Build a donor model and look at its texture slots

Follow [Custom props](custom-props.md) to turn an OBJ into a model (`mods/stream/addon/<name>.zdr`). Then list the texture slots of its shader 0 (the body shader whose colours come from the donor slots):

```powershell
py -I scripts\stream-texture\stream_texture.py slots <runner>\mods\stream\addon\<name>.zdr
```

```text
shader 0 texture slots in donor.zdr:
  DiffuseTex   param 0xC8E8C282 key 0xE4311782DAE8CAB1 nameHash 0x87C58A72
  SpecularTex  param 0xC6F46E79 key 0xFB9893DAE764618E nameHash 0x4A87B5A8
  BumpTex      param 0x1E77BF4C key 0x4F0E7BD68C5AD561 nameHash 0x4E0E8B2C
```

The 64-bit key names a stock texture. Find which stock `.ttpf` pool holds it and its shape:

```powershell
py -I scripts\stream-texture\stream_texture.py find --game <game folder> --key 0xE4311782DAE8CAB1
```

```text
data\ttdb\props\ttdb_props_1_3.ttpf: index 9635 BC1_UNORM_SRGB 256x256 mips 7 mode 4
```

`list --pool <pool.ttpf> [--limit N]` prints every key, format, size, mip count and mode in a pool if you want to pick another template.

## 2. Turn PNGs into texture files

Add one `.dgtex` per texture slot you want to change. An `add` file appends a new texture to a stock pool; the tool hashes the asset name, adds a `_N` suffix when needed so the key sorts after the pool's last key, and keeps the pool shard rule (`key & shard_n == shard_i` for pools like `ttdb_props_1_3.ttpf`):

```powershell
py -I scripts\stream-texture\stream_texture.py add `
  --pool "<game>\data\ttdb\props\ttdb_props_1_3.ttpf" `
  --template 0xE4311782DAE8CAB1 `
  --png basecolor.png --name my_basecolor `
  --out "<runner>\mods\textures\my_basecolor.dgtex"
```

```text
added texture 'my_basecolor_25654' (key 0xFFFAAF03D8994415, nameHash 0xCE440FC1) 256x256 BC1_UNORM_SRGB mips 7 mode 4
wrote ...\mods\textures\my_basecolor.dgtex: 45056 bytes, 2 piece(s), template 0xE4311782DAE8CAB1 in data\ttdb\props\ttdb_props_1_3.ttpf
```

The template's width, height, format, mip count and pool mode are used for the new texture; the PNG is resized to them and encoded to the matching BC format (BC1, BC3, BC5 or BC7). Use `--normal-map` for BC5/BC7 normal maps so mips are renormalised. `--pool-rel` overrides the game-relative pool path stored in the file when `--pool` is not under `data\ttdb`.

`replace` changes an existing stock texture everywhere it is used instead of adding one:

```powershell
py -I scripts\stream-texture\stream_texture.py replace `
  --pool "<game>\data\ttdb\props\ttdb_props_1_3.ttpf" `
  --name <stock texture name> --png new.png --out "<runner>\mods\textures\my_replace.dgtex"
```

`replace` is global for that texture asset: prefer `add` + `slot` for a cloned model.

## 3. Point the cloned model's shader 0 slot at the new texture

Use the final texture name printed by `add` (including any `_N` suffix):

```powershell
py -I scripts\stream-texture\stream_texture.py slot "<runner>\mods\stream\addon\<name>.zdr" `
  --slot DiffuseTex --texture my_basecolor_25654
```

This edits the loose, uncompressed `.zdr` in place (`--out` writes elsewhere). Repeat for other filled slots (`SpecularTex`, `BumpTex`, or a `0x` parameter hash shown by `slots`). `slot` only changes shader 0; it expects the slot to already be filled on the donor shader (the donor's own texture stays there as the template). If you rebuild the `.zdr` with `stream-prop`, patch its slots again.

Some donor shaders multiply the body by a tint palette. On `prop_am_camera_action_01a` that slot is `TintPaletteTex` (parameter `0x2C8D7182`). Left on the donor palette, the whole prop draws dark grey even when `DiffuseTex` is the texture you added. Add a small white texture (a 4×4 white PNG on a 4×4 template is enough) and point `TintPaletteTex` at it.

Do not point a slot at a texture that was never added (or already exists in the game): the model then asks for a key its pool does not contain and draws untextured.

## 4. Run the game and check `vise.log`

Put the `.dgtex` files in `<runner>\mods\textures\` (subfolders are scanned recursively; when two files change the same pool key, the later path in sorted order wins) and start the game through VISE. Look for:

```text
[vise-textures] vise-textures 0.1.0 loaded (GTA VI 1.0.2.1 / VISE)
[vise-textures] textures folder: ...\mods\textures (1 .dgtex file(s))
[vise-textures] read 1 file(s), 0 MiB, in ... s
[vise-textures] data\ttdb\props\ttdb_props_1_3.ttpf:
[vise-textures]   adding FFFAAF03D8994415 (texture 10843) from my_basecolor.dgtex: 45056 bytes at address ...
[vise-textures]   pool ready: 0 replaced, 1 added, 45056 bytes of new data, chunk table ... -> ... words
[vise-textures] watching DirectStorage from ... s
[vise-textures] swapped the chunk table of data\ttdb\props\ttdb_props_1_3.ttpf
[vise-textures] served the keys of data\ttdb\props\ttdb_props_1_3.ttpf
[vise-textures] read FFFAAF03D8994415: bytes 0-4096 of its data
```

The pool record and chunk-table swap happen the first time the game opens that pool. Malformed `.dgtex` files are skipped with a reason in the log instead of breaking the other files. If the log says `DirectStorage hook not active: ...`, no texture files were applied. Delete the `.dgtex` files to undo; no game file is touched.

## How it works

- **Stock pools and templates.** A `.ttpf` pool holds an `ETPF` directory (texture count, 16-byte records with size/format/address, sorted 64-bit keys) and GPU-tiled pixel chunks. A new texture needs a record compatible with the game's binding, so `add` copies the record of a stock texture from the same pool (`--template`) and encodes the PNG with the same format, mip count and tiling. Each `.dgtex` carries that 16-byte template record, the 64-bit key, the pool path, the data and its chunk split.
- **Runtime serving.** `vise-textures.asi` loads `.dgtex` files, reads the stock pool directories from disk (it never writes them) and plans, per pool, a new `ETPF` header/records/keys list plus a longer chunk table that maps the new data past the end of the pool. When the game opens the pool file through DirectStorage, the plugin answers its index and new-data reads from memory and swaps the game's pool record to the extended chunk table. Because the game opens pools lazily, only pools that are actually used are ever touched.
- **Game image check.** The plugin asks the VISE host for the matched target image (`target_image`, ABI 1.2) and only hooks a GTA VI `1.0.2.1` image with the expected size and COFF timestamp; otherwise it logs standby and does nothing. A pool's stock directory layout is verified (sorted keys, chunk end word, counts, path containment) before anything is hooked.
- **DGTX v2 layout reference.** 512-byte header: `DGTX` magic at `0x00`, `u32` version `2` at `0x04`, `u32` action (`1` replace, `2` add) at `0x08`, `u32` alignment (`4096` or `65536`) at `0x0C`, `u64` key at `0x10`, 16-byte stock record template at `0x18`, `u32` data size at `0x28`, `u32` piece count (1-32) at `0x2C`, `u32` pieces at `0x30` (each a whole number of 4 KiB pages summing to the data size), `u16` pool path length and ASCII game-relative pool path at `0xB0`/`0xB2`. Tiled pixel data follows the header.

## Build and tests

```powershell
cmake --build build --config Release --target vise_textures_asi
ctest --test-dir build -C Release -R textures --output-on-failure
py -I scripts\test-stream-texture.py
```

`plugins/vise-textures/tests/texture_tests.cpp` covers `.dgtex` parsing/validation, pool planning (add/replace, key ordering, alignment gaps, duplicate keys, case-insensitive grouping) and stock pool directory reading; `tests/offline_smoke.cpp` loads the plugin in the offline host and checks its standby/unload logs. `scripts/test-stream-texture.py` covers the Python tool against synthetic pools and PNGs (no game files).

## Limits

- **Windows + GTA VI `1.0.2.1` only.** The DirectStorage hook uses the `1.0.2.1` import slot and object layouts, and the plugin refuses other images. The Python tooling runs anywhere.
- **Templates are matched exactly.** `add`/`replace` always encode to the template's width, height, format, mips and pool mode; to change those, pick a stock template with the shape you want. `replace` with a different format/size than the stock texture is logged by the plugin as a note and may not render.
- **Shader 0 only.** `slot` edits the first shader of the drawable. Other shaders or geometry material overrides are not touched by the tool.
- **New textures need a matching shader slot.** Adding a texture to a pool does not make a model use it; the cloned `.zdr` must reference the new key/name hash (via `slot`) and the game must open that pool for the texture to load. A weapon wrap needs no cloned model: there the key goes into the wrap's surface preset instead of a model slot, and `vise.weapon.register_wrap` does that ([weapon wraps](weapon-dyes.md#wraps)).
- **2 GiB of `.dgtex` files in total.** A single file can be up to 1 GiB. Files are read in path order; those that no longer fit are skipped, so the last folders lose their textures first. `vise.log` then shows `texture budget full: skipped ...` with the count and sizes. The data stays in RAM while the game runs, so keep sets as small as you can.
- **No live in-game pass was possible in the automated checks.** The offline tests and the Python tests pass, and the `.dgtex` layout matches the verified `texswap.asi` format, but rendering a texture on a model still needs a manual run in-game with `vise.log` checked as above.
