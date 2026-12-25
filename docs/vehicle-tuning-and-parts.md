# Vehicle Tuning, Part Parameters & Mod-Kit Introspection (`1.0.2.1`)

VISE exposes three sets of binary-verified `1.0.2.1` built-in natives for live vehicle customization, physics tuning, and catalog inspection:

1. **Vehicle Part Parameters** (`VISE::_*_VEHICLE_PART_PARAM*`, `_GET_VEHICLE_PART_*`, `_GET_VEHICLE_PARAM_*`) — safe typed read/write/reset and live discovery for `VEHICLE::_SET_VEHICLE_PART_PARAMETER` across stock and add-on vehicles.
2. **Live Vehicle Handling & Physics** (`VISE::_*_VEHICLE_HANDLING*`) — per-vehicle float tuning across 18 verified `CVehicleECS` / `CHandlingData` / wheel-height fields with automatic stock-baseline tracking and one-call reset.
3. **Mod-Kit Catalog Introspection** (`VISE::_GET_VEHICLE_MOD_KIT_*`) — read-only inspection of a vehicle's fitted mod kit, group count, and per-group item hashes.

All three systems are available in both **Luau** (via `require("vehicle_helpers")` in [`scripts/lib/vehicle_helpers.luau`](../scripts/lib/vehicle_helpers.luau), typed in [`sdk/luau/vise_stdlib.d.luau`](../sdk/luau/vise_stdlib.d.luau)) and **C++20** (via `vise::vehicle` in [`sdk/include/vise_builtins.hpp`](../sdk/include/vise_builtins.hpp)).

> **Threading rule:** Call every native-backed vehicle helper inside `vise.on_tick` (Luau) or a registered script tick callback (C++). Do not invoke natives from overlay render callbacks or background threads.

---

## 1. Vehicle Part Parameters (`_SET_VEHICLE_PART_PARAMETER`)

### Why VISE Wraps the Raw Native

In GTA VI `1.0.2.1`, `VEHICLE::_SET_VEHICLE_PART_PARAMETER` (`0x610E49FFC0081A6C`, signature `h,u32,u32,u64->b`) does **not** take a raw float or integer as its 4th argument. Its 4th argument is a pointer to a RAGE typed value box (`{ void* typeObject; payload; }`) validated by the script-heap dirty-page guard (`shr rcx, 9`). Passing a raw scalar or stack address fails or faults. See [docs/re-deep/vehicle-part-params-1.0.2.1.md](re-deep/vehicle-part-params-1.0.2.1.md) for the full disassembly.

VISE's typed setters handle this safely for you: they obtain a game-allocated script-heap box via `VEHICLE::_GET_VEHICLE_PART_PARAMETER`, verify the parameter's runtime value tag, update the payload at `box+0x08` under SEH fault guards, and pass that box back to `VEHICLE::_SET_VEHICLE_PART_PARAMETER` on the same tick.

### How Part IDs & Parameter IDs Work (Stock & Add-on Vehicles)

There is **no compile-time enum** of seat-position or steering-wheel parameter IDs in `game_scarlett_master.exe` `1.0.2.1`:

- **Part IDs (`part_id: u32`)** are per-model 32-bit hashes read dynamically from each vehicle's archetype part array (`archetype+0x14C` count, `archetype+0x150` array, stride `0x20`). Because VISE reads the live archetype table directly, **add-on vehicles** (such as [Vehicle Forge add-ons](vehicle-addons.md)) work automatically with no hardcoded model tables.
- **Parameter IDs (`param_id: u32`) and Value Types (`tag: i32`)** are populated at runtime into the title's parameter hash map (`0x0A020CD8` buckets, `0x0A020CE0` count). Each descriptor carries a 4-bit type tag:

| Tag | Constant (`Vehicle.PartParamTag`) | C++ (`vise::vehicle::PartParamTag`) | Value Type | Accessor Pair |
| :---: | :--- | :--- | :--- | :--- |
| `0` | `UNKNOWN` | `unknown` | Unrecognized / invalid | — |
| `1` | `BOOL` | `boolean` | 1-byte boolean | `get_part_param_bool` / `set_part_param_bool` |
| `2` | `F32` | `f32` | 32-bit float | `get_part_param_f32` / `set_part_param_f32` |
| `3` | `U32` | `u32` | 32-bit unsigned int | `get_part_param_i32` / `set_part_param_i32` |
| `4` | `I32` | `i32` | 32-bit signed int | `get_part_param_i32` / `set_part_param_i32` |

- **Reset behavior:** `VISE::_RESET_VEHICLE_PART_PARAM` forwards directly to `VEHICLE::_SET_VEHICLE_PARAMETER_TO_DEFAULT` (`0xD525D75318B2353C`), restoring that `(part_id, param_id)` back to its archetype default without allocating a value box.
- **Scope note (seat / steering wheel vs. ped posture):** `_SET_VEHICLE_PART_PARAMETER` only controls parameters actually registered on the vehicle's archetype parts and runtime parameter map. Float values are not clamped by the native writer itself. If you need to adjust a seated occupant's body/head/hand posture independently of vehicle part parameters, use VISE's ped bone overrides (`VISE::_PED_BONE_SET_OFFSET`, `VISE::_PED_BONE_SET_ROTATION`, `VISE::_PED_BONE_CLEAR`, or `vise.anim.pose.set` / `vise.anim.pose.clear` in Luau).

### Built-in Part Parameter Natives

| Native Name | Signature | Luau (`vehicle_helpers`) | C++20 (`vise::vehicle`) |
| :--- | :--- | :--- | :--- |
| `VISE::_GET_VEHICLE_PART_COUNT` | `h->i32` | `Vehicle.get_part_count(veh)` | `get_part_count(host, veh)` |
| `VISE::_GET_VEHICLE_PART_ID_AT` | `h,i32->u32` | `Vehicle.get_part_id_at(veh, idx)` / `Vehicle.list_part_ids(veh)` | `get_part_id_at(host, veh, idx)` |
| `VISE::_GET_VEHICLE_PARAM_COUNT` | `->i32` | `Vehicle.get_param_count()` | `get_param_count(host)` |
| `VISE::_GET_VEHICLE_PARAM_AT` | `i32->u32,i32` | `Vehicle.get_param_at(idx)` / `Vehicle.list_params(max?)` | `get_param_at(host, idx)` |
| `VISE::_GET_VEHICLE_PART_PARAM_F32` | `h,u32,u32->b,f32` | `Vehicle.get_part_param_f32(veh, part, param)` | `get_part_param_f32(host, veh, part, param)` |
| `VISE::_SET_VEHICLE_PART_PARAM_F32` | `h,u32,u32,f32->b` | `Vehicle.set_part_param_f32(veh, part, param, val)` | `set_part_param_f32(host, veh, part, param, val)` |
| `VISE::_GET_VEHICLE_PART_PARAM_I32` | `h,u32,u32->b,i32` | `Vehicle.get_part_param_i32(veh, part, param)` | `get_part_param_i32(host, veh, part, param)` |
| `VISE::_SET_VEHICLE_PART_PARAM_I32` | `h,u32,u32,i32->b` | `Vehicle.set_part_param_i32(veh, part, param, val)` | `set_part_param_i32(host, veh, part, param, val)` |
| `VISE::_GET_VEHICLE_PART_PARAM_BOOL` | `h,u32,u32->b,b` | `Vehicle.get_part_param_bool(veh, part, param)` | `get_part_param_bool(host, veh, part, param)` |
| `VISE::_SET_VEHICLE_PART_PARAM_BOOL` | `h,u32,u32,b->b` | `Vehicle.set_part_param_bool(veh, part, param, val)` | `set_part_param_bool(host, veh, part, param, val)` |
| `VISE::_RESET_VEHICLE_PART_PARAM` | `h,u32,u32->b` | `Vehicle.reset_part_param(veh, part, param)` | `reset_part_param(host, veh, part, param)` |

### Luau Example: Discover, Read, Modify & Reset Part Parameters

```luau
--!strict
local Vehicle = require("vehicle_helpers")

local last_part: number? = nil
local last_param: number? = nil

vise.on_tick(function()
    if not Vehicle.part_params_available() then
        return
    end

    local veh = Vehicle.current_vehicle()
    if not veh then
        return
    end

    -- F7: enumerate parts & active f32 parameters on the current vehicle (stock or add-on)
    if vise.input.just_pressed("F7") then
        local parts = Vehicle.list_part_ids(veh)
        local params = Vehicle.list_params()
        vise.log(string.format("Vehicle has %d archetype parts, %d runtime params", #parts, #params))

        for _, part_id in ipairs(parts) do
            for _, p in ipairs(params) do
                if p.tag == Vehicle.PartParamTag.F32 then
                    local ok, val = Vehicle.get_part_param_f32(veh, part_id, p.hash)
                    if ok then
                        vise.log(string.format("  part=0x%08X param=0x%08X f32=%.3f", part_id, p.hash, val))
                        last_part = part_id
                        last_param = p.hash
                    end
                elseif p.tag == Vehicle.PartParamTag.BOOL then
                    local ok, val = Vehicle.get_part_param_bool(veh, part_id, p.hash)
                    if ok then
                        vise.log(string.format("  part=0x%08X param=0x%08X bool=%s", part_id, p.hash, tostring(val)))
                    end
                elseif p.tag == Vehicle.PartParamTag.I32 or p.tag == Vehicle.PartParamTag.U32 then
                    local ok, val = Vehicle.get_part_param_i32(veh, part_id, p.hash)
                    if ok then
                        vise.log(string.format("  part=0x%08X param=0x%08X i32=%d", part_id, p.hash, val))
                    end
                end
            end
        end
    end

    -- F8: write a new f32 value to the last discovered float parameter
    if vise.input.just_pressed("F8") and last_part and last_param then
        local ok = Vehicle.set_part_param_f32(veh, last_part, last_param, 0.5)
        vise.log(string.format("set_part_param_f32(0x%08X, 0x%08X, 0.5) -> %s", last_part, last_param, tostring(ok)))
    end

    -- F9: restore that parameter back to its archetype default
    if vise.input.just_pressed("F9") and last_part and last_param then
        local ok = Vehicle.reset_part_param(veh, last_part, last_param)
        vise.log(string.format("reset_part_param(0x%08X, 0x%08X) -> %s", last_part, last_param, tostring(ok)))
    end
end)
```

### C++20 Example: Enumerate & Tune Part Parameters

```cpp
#include <vise_builtins.hpp>
#include <vise_game.hpp>

void inspect_and_reset_parts(vise::Host host, vise::NativeHandle veh)
{
    const auto part_count = vise::vehicle::get_part_count(host, veh).value_or(0);
    const auto param_count = vise::vehicle::get_param_count(host).value_or(0);

    for (int32_t i = 0; i < part_count; ++i) {
        const uint32_t part_id = vise::vehicle::get_part_id_at(host, veh, i).value_or(0u);
        if (part_id == 0u)
            continue;

        for (int32_t j = 0; j < param_count; ++j) {
            const auto info = vise::vehicle::get_param_at(host, j);
            if (!info || info->param_hash == 0u)
                continue;

            if (info->tag == vise::vehicle::PartParamTag::f32) {
                if (const auto cur = vise::vehicle::get_part_param_f32(host, veh, part_id, info->param_hash)) {
                    (void)vise::vehicle::set_part_param_f32(host, veh, part_id, info->param_hash, *cur);
                    (void)vise::vehicle::reset_part_param(host, veh, part_id, info->param_hash);
                }
            }
        }
    }
}
```

---

## 2. Live Vehicle Handling & Physics Tuning

VISE provides 7 built-in natives for reading, writing, and resetting 18 binary-verified `1.0.2.1` vehicle handling & physics fields directly on live vehicles.

- **Key resolution:** Every field accepts either its case-insensitive JOAAT32 hash (matches `vise.joaat("fGravity")`) or its case-sensitive literal JOAAT32 hash (`vise.joaat_lit("fGravity")`). In Luau, `Vehicle.get_handling`, `Vehicle.set_handling`, and `Vehicle.reset_handling_field` also accept the field name string directly (e.g. `"fGravity"`) or a `"0x..."` hex string.
- **Range & safety:** Non-finite values (`NaN`, `±inf`) and out-of-range values are rejected without writing. All memory reads and writes run through `VirtualQuery` + SEH fault guards.
- **Automatic baseline & reset semantics:**
  - The first successful `set_handling` on a `(vehicle, field)` records the stock value (and any companion enable-bit state such as `C0C+0xD9` or `C11+0x3078` bit 1) in a bounded per-vehicle table (up to 512 active vehicles, LRU-evicted).
  - `reset_handling_field(veh, field)` restores that single field back to its recorded stock value and companion flag (only clearing `C11+0x3078` bit 1 once no other `fCustomSpeedMult*` override remains on that component).
  - `reset_handling(veh)` restores every modified field on `veh` in one call. If `veh` has no recorded overrides, it returns `true`.
  - **Shared `CHandlingData` note:** `fInitialDriveMaxFlatVel` lives in `CHandlingData+0x9C` (shared across vehicles of the same model/handling entry). VISE deduplicates the stock baseline per `CHandlingData*` address so resetting restores the original stock value rather than an intermediate override.
  - **Wheel suspension height note:** `fSuspensionHeightFL/FR/LR/RR` update both the wheel runtime height (`0x024F1DD0`) and the visual wheel height (`0x053D5CF0`). Writes are refused if the vehicle has the native lowered-suspension flag (`CVehicleECS_C32+0x10` bit 0) set.

### Supported 1.0.2.1 Handling & Physics Fields (18 Verified)

| Field Name | Canonical Hash (`vise.joaat`) | Storage (`1.0.2.1`) | Valid Range | Notes |
| :--- | :---: | :--- | :---: | :--- |
| `fInitialDriveMaxFlatVel` | `0xF4AD9F47` | `CHandlingData+0x9C` (via `C10+0x18`) | `[0.1, 300.0]` | Shared per `CHandlingData*` |
| `fMaxSpeedScale` | `0x69D41173` | `CVehicleECS_C10+0x8C` | `[0.0, 10.0]` | Per-vehicle max-speed multiplier |
| `fTopSpeedModifierPct` | `0xC5135D47` | `CVehicleECS_C01+0x460` | `[-99.0, 100.0]` | Top-speed modifier percentage |
| `fGravity` | `0xA32079A6` | `CVehicleECS_C01+0x448` | `[-100.0, 100.0]` | Per-vehicle gravity acceleration |
| `fDeformationScale` | `0xC7B6A129` | `CVehicleECS_C01+0x284` | `[0.0, 10.0]` | Crash mesh deformation multiplier |
| `fCheatPowerIncrease` | `0x8BF3CD78` | `CVehicleECS_C0C+0xB8` (`+0xD9` active) | `[0.1, 20.0]` | Uses game native `0xAD41E5E73182066B` when available |
| `fCustomSpeedMult0` | `0x4F14ACE9` | `CVehicleECS_C11+0xCD0` (`+0x3078` bit 1) | `[0.0, 10.0]` | Auto-enables custom speed bit on write |
| `fCustomSpeedMult1` | `0x3C528765` | `CVehicleECS_C11+0xCD4` (`+0x3078` bit 1) | `[0.0, 10.0]` | Auto-enables custom speed bit on write |
| `fCustomSpeedMult2` | `0xF4697790` | `CVehicleECS_C11+0xCD8` (`+0x3078` bit 1) | `[0.0, 10.0]` | Auto-enables custom speed bit on write |
| `fNitrousLevel` | `0xA7726941` | `CVehicleECS_C12+0xA4` | `[0.0, 10000.0]` | Live nitrous charge level |
| `fNitrousCapacity` | `0xDCF98A34` | `CVehicleECS_C12+0xA8` | `[0.0, 10000.0]` | Nitrous tank capacity |
| `fExteriorDirtLevel` | `0xA27B84A8` | `CVehicleECS_C16+0xA4` | `[0.0, 1.0]` | Normalized exterior dirt `[0..1]` |
| `fInteriorDirtLevel` | `0x28E04A93` | `CVehicleECS_C16+0xAC` | `[0.0, 1.0]` | Normalized interior dirt `[0..1]` |
| `fPetrolTankHealthOverride` | `0xEB31A771` | `CVehicleECS_C2E+0x244` | `[0.0, 10000.0]` | Petrol tank health override |
| `fSuspensionHeightFL` | `0x472E4DCB` | `CVehicleECS_C32` wheel `30` (FL) | `[-1.0, 1.0]` | Runtime + visual height |
| `fSuspensionHeightFR` | `0xEFED9F47` | `CVehicleECS_C32` wheel `31` (FR) | `[-1.0, 1.0]` | Runtime + visual height |
| `fSuspensionHeightLR` | `0x1E61EC83` | `CVehicleECS_C32` wheel `32` (LR) | `[-1.0, 1.0]` | Runtime + visual height |
| `fSuspensionHeightRR` | `0xF5CA94E9` | `CVehicleECS_C32` wheel `33` (RR) | `[-1.0, 1.0]` | Runtime + visual height |

For broader GTA VI `1.0.2.1` vehicle physics and ECS layout context, see [docs/re-deep/vehicle-physics-controls-1.0.2.1.md](re-deep/vehicle-physics-controls-1.0.2.1.md).

### Built-in Handling Natives

| Native Name | Signature | Luau (`vehicle_helpers`) | C++20 (`vise::vehicle`) |
| :--- | :--- | :--- | :--- |
| `VISE::_GET_VEHICLE_HANDLING_FIELD_COUNT` | `->i32` | `Vehicle.handling_fields()` | `get_handling_field_count(host)` |
| `VISE::_GET_VEHICLE_HANDLING_FIELD_AT` | `i32->u32` | `Vehicle.handling_fields()` | `get_handling_field_at(host, idx)` |
| `VISE::_GET_VEHICLE_HANDLING_FIELD_NAME_AT` | `i32,buf,i32->i32` | `Vehicle.handling_fields()` | `get_handling_field_name_at(host, idx, buf, sz)` |
| `VISE::_GET_VEHICLE_HANDLING_F32` | `h,u32->b,f32` | `Vehicle.get_handling(veh, field)` | `get_handling_f32(host, veh, hash)` |
| `VISE::_SET_VEHICLE_HANDLING_F32` | `h,u32,f32->b` | `Vehicle.set_handling(veh, field, val)` | `set_handling_f32(host, veh, hash, val)` |
| `VISE::_RESET_VEHICLE_HANDLING_FIELD` | `h,u32->b` | `Vehicle.reset_handling_field(veh, field)` | `reset_handling_field(host, veh, hash)` |
| `VISE::_RESET_VEHICLE_HANDLING` | `h->b` | `Vehicle.reset_handling(veh)` | `reset_handling(host, veh)` |

### Luau Example: Live Handling Tune & Reset

```luau
--!strict
local Vehicle = require("vehicle_helpers")

vise.on_tick(function()
    if not Vehicle.handling_available() then
        return
    end

    local veh = Vehicle.current_vehicle()
    if not veh then
        return
    end

    -- F6: apply a high-downforce, lowered street tune
    if vise.input.just_pressed("F6") then
        Vehicle.set_handling(veh, "fGravity", 14.5)
        Vehicle.set_handling(veh, "fCheatPowerIncrease", 1.8)
        Vehicle.set_handling(veh, "fTopSpeedModifierPct", 25.0)
        Vehicle.set_handling(veh, "fSuspensionHeightFL", -0.06)
        Vehicle.set_handling(veh, "fSuspensionHeightFR", -0.06)
        Vehicle.set_handling(veh, "fSuspensionHeightLR", -0.05)
        Vehicle.set_handling(veh, "fSuspensionHeightRR", -0.05)

        local ok, g = Vehicle.get_handling(veh, "fGravity")
        if ok then
            vise.log(string.format("Street tune applied (fGravity=%.2f)", g))
        end
    end

    -- F7: dump all 18 handling fields on the current vehicle
    if vise.input.just_pressed("F7") then
        for _, field in ipairs(Vehicle.handling_fields()) do
            local ok, val = Vehicle.get_handling(veh, field.hash)
            if ok then
                vise.log(string.format("  %s (0x%08X) = %.3f", field.name, field.hash, val))
            end
        end
    end

    -- F8: restore every modified handling field back to stock
    if vise.input.just_pressed("F8") then
        if Vehicle.reset_handling(veh) then
            vise.log("Restored stock handling")
        end
    end
end)
```

### C++20 Example: Live Handling Tune & Reset

```cpp
#include <vise_builtins.hpp>
#include <vise_game.hpp>

void apply_low_gravity_tune(vise::Host host, vise::NativeHandle veh)
{
    constexpr uint32_t kGravityHash = 0xA32079A6u; // vise.joaat("fGravity")
    if (const auto before = vise::vehicle::get_handling_f32(host, veh, kGravityHash)) {
        (void)vise::vehicle::set_handling_f32(host, veh, kGravityHash, *before * 0.5f);
    }
}

void restore_stock_handling(vise::Host host, vise::NativeHandle veh)
{
    (void)vise::vehicle::reset_handling(host, veh);
}
```

---

## 3. Mod-Kit Catalog Introspection

GTA VI `1.0.2.1` stores vehicle mod kits in `g_ModKitCatalog` (`0x0A922F20`) and each vehicle's fitted kit hash on `CVehicleECS_C1E` (`CVehicleModComponent+0x2E0`). See [docs/re-deep/player-swap-and-mods-1.0.2.1.md](re-deep/player-swap-and-mods-1.0.2.1.md) for the catalog layout.

VISE exposes 4 read-only natives to inspect a vehicle's fitted mod kit and enumerate every group and item hash without mutating the game's catalog vectors:

| Native Name | Signature | Luau (`vehicle_helpers`) | C++20 (`vise::vehicle`) |
| :--- | :--- | :--- | :--- |
| `VISE::_GET_VEHICLE_MOD_KIT_HASH` | `h->u32` | `Vehicle.get_mod_kit_hash(veh)` | `get_mod_kit_hash(host, veh)` |
| `VISE::_GET_VEHICLE_MOD_KIT_GROUP_COUNT` | `u32->i32` | `Vehicle.mod_kit_groups(kit_hash)` | `get_mod_kit_group_count(host, kit)` |
| `VISE::_GET_VEHICLE_MOD_KIT_ITEM_COUNT` | `u32,i32->i32` | `Vehicle.mod_kit_items(kit_hash, group)` | `get_mod_kit_item_count(host, kit, grp)` |
| `VISE::_GET_VEHICLE_MOD_KIT_ITEM_HASH` | `u32,i32,i32->u32` | `Vehicle.mod_kit_items(kit_hash, group)` | `get_mod_kit_item_hash(host, kit, grp, idx)` |

### Luau Example: List Installed Vehicle's Mod-Kit Groups & Items

```luau
--!strict
local Vehicle = require("vehicle_helpers")

vise.on_tick(function()
    if not vise.input.just_pressed("F10") then
        return
    end
    local veh = Vehicle.current_vehicle()
    if not veh then
        return
    end

    local kit_hash = Vehicle.get_mod_kit_hash(veh)
    if kit_hash == 0 then
        vise.log("Vehicle has no fitted mod kit")
        return
    end

    local group_count = Vehicle.mod_kit_groups(kit_hash)
    vise.log(string.format("Mod kit 0x%08X has %d groups", kit_hash, group_count))
    for g = 0, group_count - 1 do
        local items = Vehicle.mod_kit_items(kit_hash, g)
        vise.log(string.format("  group %d: %d items", g, #items))
        for _, item_hash in ipairs(items) do
            vise.log(string.format("    item 0x%08X", item_hash))
        end
    end
end)
```

### C++20 Example: Inspect a Vehicle's Mod Kit

```cpp
#include <vise_builtins.hpp>

void dump_mod_kit(vise::Host host, vise::NativeHandle veh)
{
    const uint32_t kit = vise::vehicle::get_mod_kit_hash(host, veh).value_or(0u);
    if (kit == 0u)
        return;

    const int32_t groups = vise::vehicle::get_mod_kit_group_count(host, kit).value_or(0);
    for (int32_t g = 0; g < groups; ++g) {
        const int32_t count = vise::vehicle::get_mod_kit_item_count(host, kit, g).value_or(0);
        for (int32_t i = 0; i < count; ++i) {
            const uint32_t item = vise::vehicle::get_mod_kit_item_hash(host, kit, g, i).value_or(0u);
            (void)item;
        }
    }
}
```
