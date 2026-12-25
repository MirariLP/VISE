# Custom Ped & Character Model Swaps on VISE

VISE supports non-destructive custom character and ped swaps without modifying `.rpf` archives, keeping your game files clean and making swaps toggleable or removable at any time via **VISE Manager** or `mods/stream/`.

Two complementary pipelines are included under [`scripts/lib/body_rig.luau`](../scripts/lib/body_rig.luau) and [`scripts/stream-ped/`](../scripts/stream-ped/):

1. **Modular Bone-Rig Swaps (`BodyRig` + `ped_rig_pack.py`) — Works Today on 1.0.2.1:**
   Splits any rigid or articulated character mesh (Roblox R15 / R6, Minecraft, LEGO, mecha, mascot, armor suits) into per-bone local-origin `.zdr` + `.ztyp` add-on drawables streamed by `vise-vfs`, attaches each limb to the ped's live animated skeleton bones via `BodyProp`, and hides the stock ped body cleanly with `ENTITY::SET_ENTITY_ALPHA` once the rig is worn.
2. **Skinned Drawable Foundation (`skinned_drawable.py` + `vise-vfs` `zdd` headroom):**
   Offline RAGE9 SOA vertex-buffer encoder (`BlendWeights` channels 16/17, `BlendIndices` channels 20/21), `grmModel` bone palette (`Palette::Hashes` / `Palette::Own`) remapper, and `pgDictionary` (`.zdd`) entry donor-cloner for smooth-skinned organic character swaps.

> **No game bytes are shipped with VISE.** Just like [Custom Props](custom-props.md), building `.zdr` / `.zdd` binaries requires a donor asset extracted from your own GTA VI installation using OpenRAGE.

---

## Why VISE Does Not Use `PLAYER::SET_PLAYER_MODEL` or `BUILD_PED` Hooks

On GTA VI build `1.0.2.1`:

- `PLAYER::SET_PLAYER_MODEL` writes a 16-slot ring buffer that has no active reader in `.text`.
- Globally hooking `BUILD_PED` for `player_jason` (`0xFBF1DAE41545B75D`) or `player_lucia` (`0x6B13B6B43F959856`) breaks prologue and mission rebuilds.
- Overwriting `PERSCHAR` config state risks corrupting story saves.

Keeping the player's stock `player_jason` archetype, PersChar, inventory, and wardrobe intact while streaming custom drawables through `vise-vfs` and `vise-textures` avoids save corruption and lets mods toggle cleanly live in-game.

---

## Quick Start: Building & Running the Roblox R15 Jason Pack

### 1. Generate the 3D Mesh + UV Atlas (or Bring Your Own `.glb`)

```powershell
# Generate the built-in procedural 1.80m Roblox R15 Jason GLB + 512x512 atlas PNG
python scripts/stream-ped/roblox_jason_preset.py --out D:\Temp\roblox_jason
```

You can also bring any Blender-exported glTF 2.0 `.glb` rigged with standard GTA humanoid joint names (`SKEL_Pelvis`, `SKEL_Spine3`, `SKEL_Head`, `SKEL_L_UpperArm`, `SKEL_L_Forearm`, `SKEL_L_Hand`, `SKEL_R_UpperArm`, `SKEL_R_Forearm`, `SKEL_R_Hand`, `SKEL_L_Thigh`, `SKEL_L_Calf`, `SKEL_L_Foot`, `SKEL_R_Thigh`, `SKEL_R_Calf`, `SKEL_R_Foot`).

### 2. Pack Into a One-Folder VISE Mod Package

Extract the donor prop (`Prop_Am_Camera_Action_01a.#dr` and `am_electronics.#typ` — see [Custom Props](custom-props.md)) from your own install, then run:

```powershell
python scripts/stream-ped/ped_rig_pack.py `
  --preset roblox_jason `
  --id roblox_jason `
  --donor-dr path\to\Prop_Am_Camera_Action_01a.#dr `
  --donor-typ path\to\am_electronics.#typ `
  --out <runner>\packages
```

This emits a self-contained one-folder package under `<runner>\packages\roblox_jason\`:

- `vise.mod.json` (standard `vise.mod.v1` manifest; `entry` is optional for asset-only packs)
- `ped_rig.json` (bone pivot map, bounds, part names)
- `scripts/main.luau` (short Luau entrypoint calling `require("body_rig")`)
- `stream/addon/roblox_jason_<part>.zdr` & `.ztyp` (loaded directly by `vise-vfs` — zero copying into `mods/stream/`)
- `textures/*.dgtex` (loaded directly by `vise-textures`; reference atlas PNGs can be baked via [Custom Textures](custom-textures.md))

No file duplication is needed: `vise-vfs` and `vise-textures` discover active `packages/<id>/stream/` (preserving `addon/` early add-on detection) and `packages/<id>/textures/` automatically. Enable or disable the entire rig atomically by moving the folder between `<runner>\packages\roblox_jason\` and `<runner>\packages\.disabled\roblox_jason\`.

### 3. Minimal Luau Script (`BodyRig`)

```luau
local BodyRig = require("body_rig")

local rig = BodyRig.roblox_r15({
    id = "roblox_jason",
    model_prefix = "roblox_jason",
    target_models = { "player_jason" },
    suspend_in_cutscene = true,
})

vise.on_tick(function(dt)
    rig:update(dt)
end)

vise.on_unload(function(reason)
    rig:remove(reason)
end)
```

See the full toggleable example in [`scripts/examples/ped_rig_roblox.luau`](../scripts/examples/ped_rig_roblox.luau).

---

## `BodyRig` Runtime Safety Guarantees

- **Safe hiding:** The ped stays completely visible until at least `min_worn_to_hide` parts are confirmed attached (`BodyProp:is_worn()`). Missing stream files will never turn Jason invisible.
- **Hybrid bone resolution:** Resolves each bone via `PED::GET_PED_BONE_INDEX`, `ENTITY::GET_ENTITY_BONE_INDEX_BY_NAME` with `vise.joaat`, and spatial fallback scanning via `ENTITY::GET_WORLD_POSITION_OF_ENTITY_BONE`, caching resolved indices per ped model in `vise.storage`.
- **Automatic restoration:** Switching characters (e.g. Jason to Lucia), entering a cutscene (`ANIMSCENE::_IS_CUTSCENE_PLAYING`), toggling off (`rig:toggle()`), or hot-reloading/unloading the script restores ped alpha and deletes every attached limb cleanly.
- **Pool headroom:** `vise-vfs` logs `zdr`, `zdd`, `zft`, `ztyp`, and `ztd` pool headroom at startup so pack authors can verify available slots on build `1.0.2.1`.

---

## Phase 2: Skinned `.zdr` / `.zdd` Donor-Clone (`skinned_drawable.py`)

For organic smooth-skinned characters (up to 4 or 8 bone influences per vertex), [`scripts/stream-ped/skinned_drawable.py`](../scripts/stream-ped/skinned_drawable.py) extends [`scripts/stream-prop/drawable_write.py`](../scripts/stream-prop/drawable_write.py) with:

- `pgDictionary` (`.zdd`) entry lookup by 32-bit name hash (`codes[]` sorted ascending)
- `grmModel` bone palette parser (`Palette::Hashes` u32 JOAAT table vs `Palette::Own` bitmask) and joint-name remapper
- SOA skinned channel writers for RAGE9 `BlendWeights` (channels 16 & 17, `0x1C` 4×u8 normalized) and `BlendIndices` (channels 20 & 21, `0x1E` 4×u8, `0x0C` 4×u16, `0x03` 4×u32, `0x3E` 1×u8, `0x39` 1×u16)
- Full GFX pointer relocation, FNV-1a 64 geometry hash update (`& ~0xFF`), and uncompressed `RSC8` output for `vise-vfs`

See also: [Custom Props](custom-props.md), [Custom Textures](custom-textures.md), [Modding Guide](modding-guide.md).
