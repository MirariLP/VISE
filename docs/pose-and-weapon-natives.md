# Ped Bone Pose & Weapon Info Built-In Natives

VISE exposes **13 built-in `VISE::_*` natives** for GTA VI `1.0.2.1` covering two subsystems:

1. **Ped Skeletal Bone Pose Overrides (7 natives):** Driven directly through VISE's verified `1.0.2.1` `AnimPose` FK pass (`0x04DA5740`, `AnimPoseApiExt`), so Luau scripts, C++ `.asi` plugins, and ViceHook mods share one coordinated pose service.
2. **Live Weapon Catalog & `CWeaponInfo` / `CWeaponInfoSpec` Inspection & Mutation (6 natives):** Fault-guarded access to the live `1.0.2.1` weapon catalog (`0x0A922FC0`, item DB `0x0AB83EC0`, vtable RVA `0x063EA430`, type tag `0xE3F5F1A0`) with automatic stock-value backup and one-call restoration.

High-level wrappers are available in both:
- **Luau stdlib:** [`scripts/lib/pose_helpers.luau`](../scripts/lib/pose_helpers.luau) (`require("pose_helpers")`) and [`scripts/lib/weapon_helpers.luau`](../scripts/lib/weapon_helpers.luau) (`require("weapon_helpers")`)
- **C++20 SDK:** [`sdk/include/vise_builtins.hpp`](../sdk/include/vise_builtins.hpp) (`vise::pose::*` and `vise::weapon::*`)

> **Threading contract:** All 13 natives must be invoked on the game script thread (inside `vise.on_tick` in Luau, or `on_tick` in C++). Never call them from DX12 render callbacks (`vise.ui.*`).

---

## 1. Complete Native Reference (13 Built-Ins)

### Ped Bone Pose Natives (`VISE::_PED_BONE_*`)

| Native Name | Hash | Luau Signature | Description |
| :--- | :---: | :--- | :--- |
| `VISE::_PED_BONE_SET_ROTATION` | `0x5649534550425352` | `h,i32,f32,f32,f32,f32->b` | Applies an intrinsic XYZ Euler rotation override (degrees) to `(ped, bone_index)` with blend weight `[0.0, 1.0]`. |
| `VISE::_PED_BONE_SET_OFFSET` | `0x564953455042534F` | `h,i32,f32,f32,f32,f32->b` | Applies a local translation offset `(ox, oy, oz)` in meters to `(ped, bone_index)` with blend weight `[0.0, 1.0]`. |
| `VISE::_PED_BONE_SET_SCALE` | `0x5649534550425353` | `h,i32,f32,f32,f32,f32->b` | Applies a local scale `(sx, sy, sz)` to `(ped, bone_index)` with blend weight `[0.0, 1.0]`. |
| `VISE::_PED_BONE_CLEAR` | `0x564953455042434C` | `h,i32->b` | Removes all override channels on a single `bone_index` for `ped`. |
| `VISE::_PED_BONE_CLEAR_ALL` | `0x5649534550424341` | `h->b` | Removes every bone override on `ped`. |
| `VISE::_PED_BONE_OVERRIDE_COUNT` | `0x5649534550424F43` | `h->i32` | Returns active override count on `ped`, or `-1` when unavailable/invalid. |
| `VISE::_PED_BONE_COUNT` | `0x5649534550424354` | `h->i32` | Returns total skeleton bone count for `ped`, or `-1` when unavailable/invalid. |

### Weapon Info Natives (`VISE::_WEAPON_INFO_*`)

| Native Name | Hash | Luau Signature | Description |
| :--- | :---: | :--- | :--- |
| `VISE::_WEAPON_INFO_COUNT` | `0x5649534557494354` | `->i32` | Returns registered weapon count in the live `1.0.2.1` catalog, or `-1` when unavailable. |
| `VISE::_WEAPON_INFO_HASH_AT` | `0x5649534557494841` | `i32->u32` | Returns the `u32` weapon hash at 0-based `index`, or `0` if out of range. |
| `VISE::_WEAPON_INFO_GET_U32` | `0x5649534557494755` | `u32,u32->b,u32` | Reads `(found, value)` for `(weapon_hash, field_hash)` from verified `CWeaponInfo` / `CWeaponInfoSpec`. |
| `VISE::_WEAPON_INFO_SET_U32` | `0x5649534557495355` | `u32,u32,u32->b` | Writes `value` to a verified writable field on `weapon_hash`, automatically recording the stock value on first write. |
| `VISE::_WEAPON_INFO_RESET` | `0x5649534557495253` | `u32,u32->b` | Restores one modified `(weapon_hash, field_hash)` back to its recorded stock value. |
| `VISE::_WEAPON_INFO_RESET_ALL` | `0x5649534557495241` | `u32->b` | Restores all modified fields for `weapon_hash`, or across **all** weapons when `weapon_hash == 0`. |

---

## 2. Binary-Verified `CWeaponInfo` / `CWeaponInfoSpec` Fields

Only fields with 100% binary-verified `1.0.2.1` offsets are exposed. Field hashes are case-insensitive ASCII JOAAT32 (`vise.joaat` / `vise::core::weapon_field_joaat`):

| `Weapon.FIELDS` Constant | Field Name | JOAAT32 Hash | Offset & Type | Access | Notes |
| :--- | :--- | :---: | :--- | :---: | :--- |
| `Weapon.FIELDS.GROUP_HASH` | `group_hash` | `0x31A9E426` | `spec + 0x2C` (`u32`) | R/W | Weapon group hash (`GROUP_*`). |
| `Weapon.FIELDS.CARRY_CLASS` | `carry_class` | `0x42CC7C4B` | `spec + 0x30` (`u32`) | R/W | Validated to `1..3`: `1` = class-1, `2` = shortarm, `3` = longarm. |
| `Weapon.FIELDS.INFINITE_AMMO_FLAG` | `infinite_ammo_flag` | `0x1592A493` | `spec + 0x208` (`u32`) | R/W | Flag checked by `SET_PED_INFINITE_AMMO`. |
| `Weapon.FIELDS.WEAPON_FLAGS` | `weapon_flags` | `0xFC7124C4` | `spec + 0x348` (`u32`) | R/W | Weapon bitfield (bit 10 longarm/shortarm, `0x410` handedness). |
| `Weapon.FIELDS.SUBLETHAL` | `sublethal` | `0x18DFD508` | `spec + 0x362` bit 5 (`u8` bit) | R/W | Accepts `0` or `1`; preserves the other 7 bits of the byte. |
| `Weapon.FIELDS.DEFAULT_AMMO` | `default_ammo` | `0xE66BD2F8` | `info + 0x110 -> slots[0] + 0x28 -> ammo + 0x20` (`u32`) | R/O | Default ammo hash (`0` when weapon has no ammo slots). |
| `Weapon.FIELDS.AMMO_SLOT_COUNT` | `ammo_slot_count` | `0xDA5756D2` | `info + 0x118` (`u16`) | R/O | Number of ammo slots on `CWeaponInfo`. |

Writes to read-only fields (`DEFAULT_AMMO`, `AMMO_SLOT_COUNT`) or out-of-range values (`carry_class` outside `1..3`, `sublethal` > `1`) are safely rejected and return `false`.

---

## 3. Luau Usage (`pose_helpers` & `weapon_helpers`)

### Ped Bone Pose (`scripts/lib/pose_helpers.luau`)

```luau
--!strict
local Pose = require("pose_helpers")
local H = require("vise_helpers")

local applied = false

vise.on_tick(function()
    if not Pose.available() then
        return
    end
    local ped = H.player_ped()
    if ped == nil then
        return
    end

    if not applied then
        -- Apply multiple bones and channels in one call:
        local ok, count = Pose.apply_table(ped, {
            [12] = { rot = { 0, 15, 0 }, blend = 0.85 },
            [15] = { offset = { x = 0.0, y = 0.02, z = 0.0 }, scale = { 1.1, 1.1, 1.1 } },
        })
        if ok then
            vise.log(string.format("Applied %d pose channels (skeleton has %d bones)", count, Pose.bone_count(ped)))
            applied = true
        end
    end
end)

vise.on_unload(function(reason)
    if reason ~= "shutdown" and Pose.available() then
        local ped = H.player_ped()
        if ped ~= nil then
            Pose.clear_all(ped)
        end
    end
end)
```

### Weapon Info (`scripts/lib/weapon_helpers.luau`)

```luau
--!strict
local Weapon = require("weapon_helpers")

local patched = false

vise.on_tick(function()
    if patched or not Weapon.available() then
        return
    end

    -- Enumerate catalog size and read verified fields (accepts names or u32 hashes):
    local total = Weapon.count()
    local carry = Weapon.get_u32("WEAPON_PISTOL", Weapon.FIELDS.CARRY_CLASS)
    local ammo = Weapon.get_u32("WEAPON_PISTOL", "DEFAULT_AMMO")
    vise.log(string.format("Catalog=%d pistol carry_class=%s default_ammo=%s", total, tostring(carry), tostring(ammo)))

    -- Toggle sublethal mode on a weapon (stock value is backed up automatically):
    if Weapon.set_u32("WEAPON_PISTOL", Weapon.FIELDS.SUBLETHAL, 1) then
        patched = true
    end
end)

vise.on_unload(function(reason)
    if reason ~= "shutdown" and patched and Weapon.available() then
        -- Restore modified fields back to their stock 1.0.2.1 values:
        Weapon.reset("WEAPON_PISTOL", Weapon.FIELDS.SUBLETHAL)
        patched = false
    end
end)
```

---

## 4. C++20 Usage (`vise::pose` & `vise::weapon`)

Include `<vise_builtins.hpp>` (which wraps all 13 natives with `std::optional` return values):

```cpp
#include <vise_builtins.hpp>
#include <vise/pose_weapon_natives.hpp> // or define JOAAT32 field hashes directly

void on_tick(vise::Host host, vise::NativeHandle ped)
{
    // Ped bone pose override (Euler XYZ degrees, blend = 1.0f):
    if (auto bones = vise::pose::bone_count(host, ped); bones && *bones > 12) {
        (void)vise::pose::set_rotation(host, ped, 12, 0.0f, 15.0f, 0.0f, 0.85f);
        (void)vise::pose::set_scale(host, ped, 12, 1.05f, 1.05f, 1.05f, 1.0f);
    }

    // Live weapon catalog inspection & verified field write/reset:
    constexpr uint32_t kPistolHash = 0x1B06D571u; // JOAAT32("weapon_pistol")
    constexpr uint32_t kFieldSublethal = 0x18DFD508u; // JOAAT32("sublethal")

    if (auto val = vise::weapon::info_get_u32(host, kPistolHash, kFieldSublethal)) {
        if (*val == 0u) {
            (void)vise::weapon::info_set_u32(host, kPistolHash, kFieldSublethal, 1u);
        }
    }
}
```

---

## 5. Bone Override Safety Notes

- **Channel merging per bone:** Setting rotation, offset, and scale on the same `(ped, bone_index)` merges channels in VISE's per-bone cache so setting scale does not wipe an active rotation override on that bone. Calling `clear(ped, bone_index)` removes all channels for that bone.
- **Blend range & finiteness:** `blend` must lie in `[0.0, 1.0]`, and all vector components must be finite (`NaN` / `±Inf` are rejected before touching the AnimPose hook).
- **Index bounds:** `bone_index` must be `>= 0`. Query `Pose.bone_count(ped)` before iterating bones so out-of-range indices are never submitted.
- **Always clean up on unload:** Register a `vise.on_unload` handler (checking `reason ~= "shutdown"`) to call `Pose.clear_all(ped)` and `Weapon.reset_all()` so hot-reloading or removing a script leaves no stale skeletal distortion or weapon spec edits. VISE also restores all modified weapon fields automatically during host shutdown.
- **Graceful degradation:** Both `pose_helpers` and `weapon_helpers` check native availability before every call and return safe defaults (`false`, `0`, `{}`, or `nil`) when running against older hosts or offline environments without the pose/weapon hooks.
