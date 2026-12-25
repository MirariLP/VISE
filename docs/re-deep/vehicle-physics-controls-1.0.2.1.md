# GTA VI Xbox Series `1.0.2.1` — Vehicle Physics, Handling, Nitrous/Fuel, Doors/Windows/Seats, Lights/Sirens & Repair (`VEHICLE::`) Deep Static RE

Direct static reverse-engineering reference verified against `game_scarlett_master.exe` (Xbox Series `1.0.2.1`, PE64 `ImageBase=0x140000000`, `SizeOfImage=0x0B06D000`, `TimeDateStamp=0x6AF783D4`) and [`profiles/natives.1.0.2.1.json`](../../profiles/natives.1.0.2.1.json).

Machine-readable companion catalog: [vehicle-physics-controls-1.0.2.1.json](vehicle-physics-controls-1.0.2.1.json).

---

## Executive Summary

1. **Critical Breaking GTA V -> GTA VI `1.0.2.1` `VEHICLE::` ABI & Scale Changes (Direct x64 Proof):**
   - **All `Vehicle` & `Ped` script handles are 16-byte `scrGuid` values** (2 consecutive `scrValue` cells, loaded with `vmovups xmm0, [rax+off]`); all `VEHICLE::` stubs synchronize on `g_VehicleScriptLock` (`0x0AAD44E0` via `0x00004B40` / `0x04D9DAB0`).
   - **Normalized `[0.0f .. 1.0f]` Health Scale (NOT `0..1000.0f`!):** `SET_VEHICLE_ENGINE_HEALTH` (`0x04A9D900`), `SET_VEHICLE_BODY_HEALTH` (`0x04A9EE20`), and `SET_VEHICLE_PETROL_TANK_HEALTH` (`0x04A9CA40`) all execute `vsubss xmm2, 1.0f, xmm1` (`damage = 1.0f - health`) against `GlobalECS_G15` part-group hashes **`0xC647B0E0`** (engine), **`0x7570E9F7`** (body), and **`0x1A5B72CC`** (petrol tank). Passing GTA V's `1000.0f` passes `-999.0f` damage. Their getters return `1.0f - relativeDamage`.
   - **Normalized `[0.0f .. 1.0f]` Dirt Level (Corrects Prior `0..15` Assumption):** `SET_VEHICLE_DIRT_LEVEL` (`0x05E8B700`) strictly rejects values `< 0.0f` or **`> 1.0f`** (`0x05E8B737..0x05E8B749`: `vucomiss 1.0f, xmm6; jb return`) before writing `CVehicleECS_C16 + 0xA4`. Passing GTA V's `15.0f` is silently discarded.
   - **`SET_VEHICLE_LIGHTS` Rejects Modes `3` & `4` (Corrects Prior `0..4` Assumption):** `0x058E0259` checks `cmp edi, 3; setae al` and exits on `mode >= 3` or `mode == 0`. Only **`mode = 1` (off)** and **`mode = 2` (on)** act on headlight hash `0xC6A2C4F2` in `CVehicleECS_C1C`. Use `VEHICLE::_SET_VEHICLE_ALL_LIGHTS_ON` (`0x330984446DA4D737`) for forced all-lights-on.
   - **Changed Signatures & Extra Parameters:**
     - `SET_VEHICLE_FORWARD_SPEED` adds a **3rd parameter** (`+0x18 BOOL r8b`).
     - `SET_VEHICLE_ON_GROUND_PROPERLY` changed from `(Vehicle, float)` to **`(Vehicle[16B], BOOL +0x10, i32 +0x18, BOOL +0x20)`**.
     - `SET_VEHICLE_OUT_OF_CONTROL` adds a **4th parameter**: **`+0x20 Ped culprit (16B scrGuid)`**.
     - `EXPLODE_VEHICLE` ignores `+0x10`, uses **`+0x18 BOOL bUseLastDamageCulprit`**, and takes **`+0x20 Entity culprit (16B scrGuid)`**.
     - `SET_VEHICLE_BRAKE` takes **`+0x10 f32 brakeAmount`** (not `BOOL`).
     - `GET_VEHICLE_MODEL_NUMBER_OF_SEATS` and `GET_VEHICLE_CLASS_FROM_NAME` take **64-bit MurmurHash3 (`u64`)** model hashes (`0x000BF810`), NOT 32-bit JOAAT.
   - **`IS_VEHICLE_EXTRA_TURNED_ON` (`0xDAE82BAE3137EEBD`) Does NOT Check Vehicle Extras:** Its implementation (`0x04AA7860`) sits directly beside `IS_VEHICLE_DOOR_FULLY_OPEN` / `IS_VEHICLE_DOOR_DAMAGED` / `_IS_VEHICLE_DOOR_BROKEN`, resolves `CVehicleECS_C0F` (`CVehicleDoorsAndWindowsComponent`), looks up a `CVehicleDoor` by `doorId` via `0x051F88F0`, and returns bit `17` (`0x20000`, `byte[door + 0x5A] & 2`).
   - **Exhaustive Stubbed No-Op Audit Across All `699` `VEHICLE::` Natives:** Exactly **5** natives are pure lock/unlock no-ops — notably **`SET_VEHICLE_DOORS_LOCKED_FOR_ALL_PLAYERS`** (`0x04A92EF0`) and **`SET_VEHICLE_DOORS_LOCKED_FOR_PLAYER`** (`0x04A92FA0`, replaced by live **`_SET_VEHICLE_DOORS_LOCKED_FOR_PED`** `0x04A92F30`).
   - **Confirmed Removed Classic GTA V Natives:** `SET_VEHICLE_DEFORMATION_FIXED` (use `SET_VEHICLE_FIXED` / `_SET_CLEAR_VEHICLE_DAMAGE` / `_SET_VEHICLE_DEFORMATION_DISABLED`), `FIX_VEHICLE_WINDOW` (use `SET_VEHICLE_FIXED` or `ROLL_UP_WINDOW`), `SET_VEHICLE_NUMBER_PLATE_TEXT`, `SET_VEHICLE_COLOURS`, `SET_VEHICLE_CUSTOM_PRIMARY_COLOUR`, `SET_VEHICLE_CUSTOM_SECONDARY_COLOUR`, `SET_VEHICLE_EXTRA`, and `SET_VEHICLE_LIVERY` (replaced by `CVehicleModComponent` shop items via `_ADD_MOD_ITEM_TO_VEHICLE`).
2. **Real Multi-Tank Fuel & Nitrous Systems (`CVehicleECS_C12` — `CVehiclePowertrainComponent`):**
   - Nitrous fields live at `+0xA4` (`m_nitrousLevel`), `+0xA8` (`m_nitrousCapacity` — write `> 0` via `_OVERRIDE_NITROUS_CAPACITY` to enable nitrous on any vehicle), and `+0xAC` (`m_bNitrousActive`).
   - Fuel tanks live at `+0xC4` (`m_numFuelTanks`) and `+0xC8` (`CFuelTank*`, stride `0x14`: `+0x00 capacity`, `+0x04 level`, `+0x08 minLevelFraction`), exposed by `_GET_VEHICLE_PETROL_CAPACITY_AND_LEVEL`, `_SET_PETROL_LEVEL_FRACTION`, and `_SET_MIN_PETROL_LEVEL_FRACTION` (passing `1.0f` locks fuel permanently full).
3. **Dual Door/Window Index Spaces & 10 Binary-Extracted `parEnumData` Tables:**
   - **CRITICAL:** Internal PSO `parEnumData` enums **`eDoorId`** (`0xD632957F` @ `.data:0x06BB7940`, `0..11`) and **`eWindowId`** (`0x14B10183` @ `.data:0x06BB7960`, `0..11`) use **different orderings** from the script natives!
     - Script door natives match `CVehicleDoor + 0x60` using classic GTA V **`0..5`** (`0=FL, 1=FR, 2=RL, 3=RR, 4=Bonnet, 5=Boot/Cargo`), proven directly by `_SET_CARGO_COMPARTMENT_OPEN` (`0x04AA3320`) and `_SET_CARGO_COMPARTMENT_LOCKED` (`0x04AA3529`) passing constant `r8d = 5`.
     - Script window natives translate `0..11` through `.rdata:0x066CEA70` (`0..7` match GTA V: `LF, RF, LR, RR, LM, RM, WINDSCREEN, WINDSCREEN_R`; `8..11` map to 4 new GTA VI windows `eHierarchyId 89..92`).
     - Script tyre natives translate `0..7` through `.rdata:0x066CEA50` (`[30, 31, 34, 35, 32, 33, 30, 32]` -> `VEH_WHEEL_LF/RF/LM1/RM1/LR/RR`).
   - **`eVehicleClass`** (`0x320E22C4` @ `.data:0x06C0B258`) expanded from 23 to **30** classes (`0..29`, adding `VC_BUGGY=22`, `VC_CART=23`, 5 new classes `24..28`, `VC_PICKUP=29`).
   - **`SET_VEHICLE_DOORS_LOCKED`** (`0x00FC5030`) expanded from `0..10` to **`0..20` (`0x00..0x14`)**.

---

## 1. `CVehicle` ECS Subsystem Architecture (`1.0.2.1`)

```mermaid
flowchart TD
    V["Vehicle (16B scrGuid)<br/>CVehicleECS::Resolver 0x00D35050"] --> H["CVehicle*<br/>+0x20 ModelInfo | +0x30 type==2<br/>+0x9C ecsHandle | +0xFA VehicleType (0..14)"]
    H --> C01["CVehicleECS_C01 (0x04DB7A10)<br/>Physics & Deformation<br/>+0x448 gravity | +0x44C fwdSpeed<br/>+0x460 topSpeedPct | +0x284 deformScale"]
    H --> C0C["CVehicleECS_C0C (0x04EC2D10)<br/>Control & Cheat Power<br/>+0xB8 cheatPower | +0xFC flags<br/>bit1 Burnout | bit5 ReduceGrip"]
    H --> C12["CVehicleECS_C12 (0x050572A0)<br/>CVehiclePowertrainComponent<br/>+0x10 engineFlags | +0xA4..AC Nitrous<br/>+0xC4/+0xC8 CFuelTank[] (stride 0x14)"]
    H --> C0F["CVehicleECS_C0F (0x04F1BF10)<br/>Doors & Windows<br/>+0x24 count | +0x30 CVehicleDoor[] (0xC0)<br/>+0x40 indivLock | +0x58 flags | +0x60 id"]
    H --> G3F["GlobalECS_G3F (0x000F7490 / 0x04EB3780)<br/>Locks & Seats<br/>+0x40 CSeatManager | +0xF4C lockStatus (0..20)<br/>+0xF54/+0xF58 perPedLocks | +0xF74 undriveable"]
    H --> G15["GlobalECS_G15 (0x05049640)<br/>Part Damage & Flags<br/>+0x10 flags (1, 14, 20) | +0x268 lastFixMs<br/>0xC647B0E0 Eng | 0x7570E9F7 Body | 0x1A5B72CC Tank"]
    H --> C1C["CVehicleECS_C1C (0x04E9DBE0) & C11 / C09<br/>Lights, Sirens & Audio<br/>C1C lights/sirenState | C11+0x18 bit5 sirenOn<br/>C09+0x18 bit35 mutedSirens"]
    H --> C32["CVehicleECS_C32 (0x0515D910)<br/>Wheels & Tyres<br/>+0x10 bit5 bulletproof | +0xC8 LUT<br/>CWheel+0xBDC bulletproof | +0x1190 dmg"]
```

---

## 2. Complete `VEHICLE::` Control & Physics ABI Audit (`90` Audited Entries)

All argument layouts list exact byte offsets inside `scrNativeCallContext::args` (`8`-byte `scrValue` cells; `Vehicle` / `Ped` / `Entity` `scrGuid` handles occupy `16` bytes / `2` cells). Every `VEHICLE::` stub acquires `g_VehicleScriptLock` (`0x0AAD44E0`) via `0x00004B40` and releases it via tail-jump `0x04D9DAB0`.

### 2.1 Speed, Physics & Handling (`14` Active)

| Native | Hash | Stub RVA | Impl -> Core RVA | Exact `scrValue*` Arg Layout | Return | Status & GTA V -> VI Diff |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| `SET_VEHICLE_FORWARD_SPEED` | `0x60ED09180606D50B` | `0x04A933C0` | `0x0213B820` -> `0x001E38C0` | `+0x00 Vehicle (16B)`, `+0x10 f32 speedMps`, **`+0x18 BOOL bFlag`** | `void` | **ACTIVE — BREAKING:** New 3rd `BOOL` arg (`r8b`). Writes `C01+0x44C` & flags `+0x222`/`+0x225` when deferred or `C25+0x6F4&0x10`; tests `veh+0xFA` mask `0x62` (plane/heli/blimp). |
| `MODIFY_VEHICLE_TOP_SPEED` | `0x8B353295CA526C73` | `0x04A8BE20` | `0x04AA60F0` -> `0x0310FA10` -> `0x03D52930` | `+0x00 Vehicle (16B)`, `+0x10 f32 pctDelta` | `void` | **ACTIVE:** Clamps `pctDelta` to **`[-99.0f, +100.0f]`** (`.rdata:0x0615B6C8`, `0x06159C58`) and writes `CVehicleECS_C01 + 0x460`. |
| `SET_VEHICLE_CHEAT_POWER_INCREASE` | `0xAD41E5E73182066B` | `0x04A92630` | `0x04A9E620` -> `0x010488A0` | `+0x00 Vehicle (16B)`, **`+0x10 f32 torqueBonusDelta (0.0f = stock)`** | `void` | **ACTIVE — ADDITIVE DELTA:** Read-modify-writes a 32B mod block (`float[0]=torqueBonusDelta`, alongside grip/nitro bitflag bonuses) to `CVehicleECS_C0C + 0xB8..+0xD7` and sets `C0C + 0xD9 = 1`. Powertrain consumer (`0x0004A04E`) computes `motor[+0xBC] = max(torqueBonusDelta + topSpeedPct * 0.01f, 0.0f)` and `torqueMult = (1.0f + motor[+0xBC]) * max(1.0f - damage, 0.0f)`. Passing `1.0f` leaves `2.0x` torque permanently (`0.0f` = stock), and `MODIFY_VEHICLE_TOP_SPEED(+pct)` already contributes `+pct * 0.01f` engine torque (plus divides `finalDriveRatio` across all gears including Reverse). Call only on state transitions, never per-frame. |
| `SET_VEHICLE_ON_GROUND_PROPERLY` | `0xFE1F80AD8D9CCCDA` | `0x04A94020` | `0x00F26720` -> `0x00F26870` | `+0x00 Vehicle (16B)`, **`+0x10 BOOL b1`**, **`+0x18 i32 nFlags`**, **`+0x20 BOOL b3`** | `BOOL` | **ACTIVE — BREAKING:** Replaced GTA V's `f32 p1=5.0f` with `(BOOL, i32, BOOL)`. Pass `(veh, 0, 0, 0)` for default snap. |
| `SET_VEHICLE_OUT_OF_CONTROL` | `0x6F3C6EA75E7D4D13` | `0x04A94090` | `0x04A9CA90` -> `0x01B2C4A0` | `+0x00 Vehicle (16B)`, `+0x10 BOOL killDriver`, `+0x18 BOOL explodeOnImpact`, **`+0x20 Ped culprit (16B)`** | `void` | **ACTIVE — BREAKING:** Adds 4th arg `Ped culprit (16B scrGuid)` (pass `{0,0}` if none). Sets `G15+0x10` bit `14` (`0x0E`). |
| `SET_VEHICLE_REDUCE_GRIP` | `0x119635536CC86D8E` | `0x04A94350` | `0x04A9C890` | `+0x00 Vehicle (16B)`, `+0x10 BOOL toggle` | `void` | **ACTIVE:** Directly toggles bit `5` (`0x20`) of `CVehicleECS_C0C + 0xFC`. |
| `SET_VEHICLE_GRAVITY` | `0x588ADBCC60B33179` | `0x04A934E0` | `0x04A9D5B0` -> `0x011D9480` | `+0x00 Vehicle (16B)`, `+0x10 BOOL enabled` | `void` | **ACTIVE:** Passes `9.8f` (`0x0615D670`) or `0.0f`, scales via `C17` sub-handling gravity mult, writes `CVehicleECS_C01 + 0x448`. |
| `SET_VEHICLE_MAX_SPEED` | `0xD264EE6C33562751` | `0x04A93D30` | `0x04A9CDC0` -> `0x010483D0` | `+0x00 Vehicle (16B)`, `+0x10 f32 maxSpeedMps` | `void` | **ACTIVE:** Updates global speed-limiter list `0x0A4A2A00` (lock `0x07C747E8`, vehicle pool `0x0ABBE8C8`). |
| `_OVERRIDE_VEHICLE_MAX_SPEED` | `0xA647587907CCC565` | `0x04A8C3B0` | `0x04AA5AD0` -> `0x03D52950` -> `0x03D52930` | `+0x00 Vehicle (16B)`, `+0x10 f32 targetMps` | `void` | **ACTIVE (NEW):** Computes `deltaPct` vs `CHandlingData[C10+0x18]+0x9C` via curve `0x053816E0`, clamps `[-99, +100]`, writes `C01 + 0x460`. |
| `_SET_CUSTOM_VEHICLE_SPEED_MULTIPLIERS` | `0x1B9C1D158B720C17` | `0x04A8ED60` | `0x04AA2DC0` -> `0x01155000` | `+0x00 Vehicle (16B)`, `+0x10 f32 m0`, `+0x18 f32 m1`, `+0x20 f32 m2` | `void` | **ACTIVE (NEW):** Writes `m0/m1/m2` to `CVehicleECS_C11 + 0xCD0/+0xCD4/+0xCD8` and sets `byte [C11 + 0x3078] |= 2`. |
| `GET_VEHICLE_ESTIMATED_MAX_SPEED` | `0x6EAD60F401AD0CBB` | `0x04A866B0` | `0x04AABD90` -> `0x053816E0` | `+0x00 Vehicle (16B)` | `f32` | **ACTIVE:** Evaluates `[C10+0x8C] * [CHandlingData+0x9C]` through piecewise curve `0x053816E0` (knots `.rdata:0x061F7AE0`/`0x061F7B00`, max `134.112 m/s` = `300 mph`). |
| `SET_VEHICLE_HANDBRAKE` | `0x3B1668EF6E41AE51` | `0x04A93540` | `0x05E8B6B0` -> `0x05299B00` | `+0x00 Vehicle (16B)`, `+0x10 BOOL toggle` | `void` | **ACTIVE:** Applies control input modifier `0x281E61A5` (`1.0f`/`0.0f`) on `CVehicleECS_C0C`. |
| `SET_VEHICLE_BURNOUT` | `0x7DC679BC88D6D0F1` | `0x04A920F0` | `0x04A9ED50` -> `0x03D1F540` | `+0x00 Vehicle (16B)`, `+0x10 BOOL toggle` | `void` | **ACTIVE:** Toggles bit `1` (`0x02`) of `CVehicleECS_C0C + 0xFC`; if `true`, releases handbrake (`0x05299B00(C0C, 0)`). |
| `SET_VEHICLE_BRAKE` | `0xA1F1DEE0AEDBD5CF` | `0x04A92090` | `0x04A9EDB0` -> `0x05299B70` | `+0x00 Vehicle (16B)`, **`+0x10 f32 brakeAmount`** | `void` | **ACTIVE — CHANGED:** Takes **`f32`** (not `BOOL`); applies control input modifier `0x0E83633C` on `CVehicleECS_C0C`. |

### 2.2 Nitrous, Boost & Fuel / Petrol System (`11` Active)

| Native | Hash | Stub RVA | Impl -> Core RVA | Exact `scrValue*` Arg Layout | Return | Status & Notes |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| `_HAS_NITROUS` | `0xCAC43A3DF62352DD` | `0x04A88170` | `0x04AA94D0` | `+0x00 Vehicle (16B)` | `BOOL` | **ACTIVE (NEW):** Returns `float [CVehicleECS_C12 + 0xA8] > 0.0f`. |
| `IS_NITROUS_ACTIVE` | `0x6A3A984C13B3B0E7` | `0x04A89130` | `0x04AA8320` | `+0x00 Vehicle (16B)` | `BOOL` | **ACTIVE (NEW):** Returns `byte [CVehicleECS_C12 + 0xAC]`. |
| `_SET_NITROUS_LEVEL` | `0xF8608BD96BB7A1E7` | `0x04A907B0` | `0x04AA0F10` | `+0x00 Vehicle (16B)`, `+0x10 f32 normalizedLevel` | `void` | **ACTIVE (NEW):** Writes `[C12 + 0xA4] = normalizedLevel * [C12 + 0xA8]`. |
| `_OVERRIDE_NITROUS_CAPACITY` | `0x20040CD6E8318D64` | `0x04A8C300` | `0x04AA5B50` | `+0x00 Vehicle (16B)`, `+0x10 f32 capacity` | `void` | **ACTIVE (NEW):** Writes `[C12 + 0xA8] = capacity`. Setting `> 0.0f` grants nitrous to any powertrain vehicle. |
| `_SET_NITROUS_AI_ENABLED` | `0x9399B76927E69743` | `0x04A90730` | `0x04AA0F70` -> `0x008A3B20` | `+0x00 Vehicle (16B)`, `+0x10 BOOL enabled`, `+0x18..+0x30 struct[28B]` | `BOOL` | **ACTIVE (NEW):** Finds task `0x1DF` in `CVehicleECS_C2C + 0x78`; writes `enabled` (`+0x5D8`) + 28B config (`+0x5DC..+0x5F7`). |
| `_GET_VEHICLE_PETROL_CAPACITY_AND_LEVEL` | `0x9D3825FF88C2ACF0` | `0x04A86FC0` | `0x0213C420` -> `0x04E686A0` / `0x0004A6B0` | `+0x00 Vehicle (16B)`, `+0x10 f32* outCap`, `+0x18 f32* outLevel` | `void` | **ACTIVE (NEW):** Sums `CFuelTank[0..C12+0xC4-1]` (stride `0x14` at `C12+0xC8`): `+0x00 cap`, `+0x04 level`. |
| `_SET_PETROL_LEVEL_FRACTION` | `0x27AF2B2CB362AC7B` | `0x04A90D90` | `0x05929C50` -> `0x05929CE0` | `+0x00 Vehicle (16B)`, `+0x10 f32 fraction` | `void` | **ACTIVE (NEW):** Rejects `< 0.0f` or `> 1.0f`; sets every fuel tank level = `fraction * capacity` via `0x0004A980`. |
| `_SET_MIN_PETROL_LEVEL_FRACTION` | `0x6B5AE56CDDA2D72A` | `0x04A905B0` | `0x04AA1320` -> `0x03D31940` -> `0x03D2E540` | `+0x00 Vehicle (16B)`, `+0x10 f32 minFraction` | `void` | **ACTIVE (NEW):** Clamps `[0.0f, 1.0f]`, writes `[tank+0x08]`, raises `[tank+0x04] >= minFrac * cap`. Pass `1.0f` for infinite fuel! |
| `SET_VEHICLE_PETROL_TANK_HEALTH` | `0x1C4136B3954D6E71` | `0x04A94170` | `0x04A9CA40` -> `0x05B3B140` | `+0x00 Vehicle (16B)`, **`+0x10 f32 normHealth [0..1]`** | `void` | **ACTIVE — BREAKING:** Computes `damage = 1.0f - normHealth` on `G15` part group `0x1A5B72CC` (NOT `0..1000`!). |
| `GET_VEHICLE_PETROL_TANK_HEALTH` | `0x92AF6741E1A564CA` | `0x04A87020` | `0x04AAA890` -> `0x01733D90` | `+0x00 Vehicle (16B)` | `f32` | **ACTIVE — BREAKING:** Returns `1.0f - relativeDamage` (`[0.0f..1.0f]`) for `G15` part group `0x1A5B72CC`. |
| `_OVERRIDE_VEHICLE_PETROL_TANK_HEALTH` | `0x3D3EFDBC5EF45AE0` | `0x04A8C410` | `0x04AA5A70` | `+0x00 Vehicle (16B)`, `+0x10 f32 overrideHp` | `void` | **ACTIVE (NEW):** Directly writes `float [CVehicleECS_C2E + 0x244] = overrideHp`. |

### 2.3 Repair, Health, Damage & Tyres (`18` Active, `1` Removed)

| Native | Hash | Stub RVA | Impl -> Core RVA | Exact `scrValue*` Arg Layout | Return | Status & GTA V -> VI Diff |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| `SET_VEHICLE_FIXED` | `0x562E51A9867EED7D` | `0x04A93300` | `0x04A9D780` -> `0x01D1B1C0` | `+0x00 Vehicle (16B)` | `void` | **ACTIVE:** Stamps `g_GameTimeMs` into `G15+0x268` (`0x05EF43C0`), then runs full repair on `C01`, `C0F` (doors/windows), and `G15` (`0x05B65960`). |
| `SET_VEHICLE_DEFORMATION_FIXED` | — | — | — | — | — | **REMOVED:** Absent from `1.0.2.1`. Use `SET_VEHICLE_FIXED` or `_SET_VEHICLE_DEFORMATION_DISABLED`. |
| `_SET_CLEAR_VEHICLE_DAMAGE` | `0x46E0930180CA6E6F` | `0x04A8EAB0` | `0x04A9D780` -> `0x01D1B1C0` | `+0x00 Vehicle (16B)` | `void` | **ACTIVE (NEW):** Exact binary alias calling the identical `0x04A9D780` implementation as `SET_VEHICLE_FIXED`. |
| `_SET_VEHICLE_DEFORMATION_DISABLED` | `0xDD0FC4180A6C4582` | `0x04A92830` | `0x04A9E3D0` -> `0x03D524C0` | `+0x00 Vehicle (16B)`, `+0x10 BOOL disabled` | `void` | **ACTIVE (NEW):** `true` -> `0x00FDD150` (`C01+0x584 |= 2`, clears deform); `false` -> `0x00DB6370` (restores via `C01+0x3C0`). |
| `_SET_VEHICLE_DEFORMATION_SCALE` | `0x900563B76B45FEF7` | `0x04A92890` | `0x05E8B790` -> `0x00FB00B0` | `+0x00 Vehicle (16B)`, `+0x10 f32 scale` | `void` | **ACTIVE (NEW):** Writes `float [CVehicleECS_C01 + 0x284] = scale` inside 36B deform config `C01+0x278..+0x298`. |
| `SET_VEHICLE_ENGINE_HEALTH` | `0x74B9AB107423A466` | `0x04A93100` | `0x04A9D900` -> `0x05B3B140` | `+0x00 Vehicle (16B)`, **`+0x10 f32 normHealth [0..1]`** | `void` | **ACTIVE — BREAKING:** Computes `damage = 1.0f - normHealth` on `G15` part group `0xC647B0E0` (NOT `-4000..1000`!). |
| `GET_VEHICLE_ENGINE_HEALTH` | `0xBC4DDF7E6F240053` | `0x04A865D0` | `0x01733D60` -> `0x01733D90` | `+0x00 Vehicle (16B)` | `f32` | **ACTIVE — BREAKING:** Returns `1.0f - relativeDamage` (`[0.0f..1.0f]`) for `G15` part group `0xC647B0E0`. |
| `SET_VEHICLE_BODY_HEALTH` | `0x0D73985FAA33551B` | `0x04A91FD0` | `0x04A9EE20` -> `0x05B3B140` | `+0x00 Vehicle (16B)`, **`+0x10 f32 normHealth [0..1]`** | `void` | **ACTIVE — BREAKING:** Computes `damage = 1.0f - normHealth` on `G15` part group `0x7570E9F7` (NOT `0..1000`!). |
| `GET_VEHICLE_BODY_HEALTH` | `0x81CC3E91BDEEC47A` | `0x04A86150` | `0x01A9C9C0` -> `0x01733D90` | `+0x00 Vehicle (16B)` | `f32` | **ACTIVE — BREAKING:** Normalized `[0..1]` adjusted by installed `CVehicleECS_C1E` armor mod factor (`max(0.2f, armorMod)`). |
| `_GET_VEHICLE_PERCENT_HEALTH` | `0x1721E2C44D50D142` | `0x04A86EE0` | `0x05B94DF0` -> `0x01DA8D70` | `+0x00 Vehicle (16B)`, `+0x10 BOOL bInclCat2` | `f32` | **ACTIVE (NEW):** Aggregates `G15+0x14C/+0x150` part-damage records (stride `0x20`). |
| `SET_VEHICLE_UNDRIVEABLE` | `0x8EC5D56B9177B454` | `0x04A94DA0` | `0x058F61C0` -> `0x00DB01A0` | `+0x00 Vehicle (16B)`, `+0x10 BOOL undriveable` | `void` | **ACTIVE:** Updates bit `1` of `GlobalECS_G3F + 0xF74` (gated by `byte [G3F + 0xF80] == 1`). |
| `SET_VEHICLE_TYRES_CAN_BURST` | `0xCAEF901A142F5B16` | `0x04A94D40` | `0x04A9BB90` | `+0x00 Vehicle (16B)`, `+0x10 BOOL canBurst` | `void` | **ACTIVE:** Pass `false` for bulletproof tyres (`CVehicleECS_C32 + 0x10` bit `5` = `0x20`). Re-enabling respects `C17` sub-handling `+0x208` bit `1`. |
| `_SET_VEHICLE_TYRE_BULLETPROOF` | `0x066BB7701A1F08A3` | `0x04A94C10` | `0x04A9BEF0` -> `0x0552ACC0` | `+0x00 Vehicle (16B)`, `+0x10 i32 tyreIdx (0..7)`, `+0x18 BOOL bulletproof` | `void` | **ACTIVE (NEW):** Maps `tyreIdx` via `.rdata:0x066CEA50` -> `CWheel*`, writes `byte [CWheel + 0xBDC] = bulletproof`. |
| `SET_VEHICLE_TYRE_FIXED` | `0xE96DF8FD94B93678` | `0x04A94CE0` | `0x04A9BD80` -> `0x01363800` | `+0x00 Vehicle (16B)`, `+0x10 i32 tyreIdx (0..7)` | `void` | **ACTIVE:** Maps `tyreIdx` via `.rdata:0x066CEA50` -> `CWheel*`, clears damage at `CWheel+0x1190`, `+0x10B0..+0x1154`. |
| `SET_VEHICLE_STRONG` | `0x36077FC254CEAAEA` | `0x04A949C0` | `0x01B2C450` -> `0x01B2C4A0` | `+0x00 Vehicle (16B)`, `+0x10 BOOL strong` | `void` | **ACTIVE:** Sets bit `20` (`0x14`, mask `0x100000`) of `GlobalECS_G15 + 0x10`. |
| `SET_VEHICLE_CAN_BE_VISIBLY_DAMAGED` | `0x17EEABE3B407ECE5` | `0x04A92270` | `0x04A9EB50` -> `0x01B2C4A0` | `+0x00 Vehicle (16B)`, `+0x10 BOOL canBeDamaged` | `void` | **ACTIVE:** Sets bit `1` (`0x02`) of `GlobalECS_G15 + 0x10` (default `1`). |
| `SET_VEHICLE_DIRT_LEVEL` | `0x116EA2F58A73CB9F` | `0x04A92AA0` | `0x05E8B700` -> `0x00967B90` | `+0x00 Vehicle (16B)`, **`+0x10 f32 dirtLevel [0..1]`** | `void` | **ACTIVE — BREAKING:** Strictly rejects `< 0.0f` or **`> 1.0f`** (NOT `0..15`!). Writes `CVehicleECS_C16 + 0xA4`. |
| `EXPLODE_VEHICLE` | `0x13A896288A231261` | `0x04A81600` | `0x04AB5E70` -> `0x02B869C0` | `+0x00 Vehicle (16B)`, **`+0x10 UNUSED`**, **`+0x18 BOOL bUseLastCulprit`**, **`+0x20 Entity culprit (16B)`** | `void` | **ACTIVE — BREAKING:** Ignores `+0x10`; `+0x18` reads culprit from `G16+0x10`; otherwise resolves `+0x20` 16B `Entity`. |
| `_SHIELD_VEHICLE_PROOFS` | `0x05ACF97CB2FF90DC` | `0x04A954A0` | `0x04A9B010` -> `0x003DD960` | `+0x00 Vehicle (16B)`, `+0x10 BOOL bClearShield` | `void` | **ACTIVE (NEW):** Inverts arg1 (`xor bl, 1`) and writes bit `13` (`0x0D`) of `GlobalECS_G17 + 0x10`. |

### 2.4 Doors, Windows, Seats & Locks (`24` Active, `2` Stubbed No-Op, `1` Removed)

| Native | Hash | Stub RVA | Impl -> Core RVA | Exact `scrValue*` Arg Layout | Return | Status & GTA V -> VI Diff |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| `SET_VEHICLE_DOORS_LOCKED` | `0xF8A2AA2669087595` | `0x04A92FE0` | `0x00FC4FD0` -> `0x00FC5030` | `+0x00 Vehicle (16B)`, `+0x10 i32 lockStatus (0..20)` | `void` | **ACTIVE — EXPANDED:** Accepts **`0..20` (`0x00..0x14`)** (was `0..10` in GTA V). Writes `G3F + 0xF4C`. State `11` (`0xB`) propagates to doors; `5/7/20` set `C12+0x10` bit `13` immobilizer; `>=2` stamps `C1D+0x80`. |
| `GET_VEHICLE_DOOR_LOCK_STATUS` | `0xB0DB962C379802EB` | `0x04A86480` | `0x04AABFF0` | `+0x00 Vehicle (16B)` | `i32` | **ACTIVE:** Reads `dword [GlobalECS_G3F + 0xF4C]`. |
| `SET_VEHICLE_INDIVIDUAL_DOORS_LOCKED` | `0x6A33BF09560E28AE` | `0x04A93910` | `0x05E8B5C0` -> `0x005D24E0` | `+0x00 Vehicle (16B)`, `+0x10 i32 doorIdx (0..5)`, `+0x18 i32 lockStatus` | `void` | **ACTIVE:** Sets `G3F` status to `11` (`0xB`), finds `CVehicleDoor` via `0x0099B8C0`, writes `[door + 0x40] = lockStatus`. |
| `SET_VEHICLE_DOORS_LOCKED_FOR_ALL_PLAYERS` | `0x56B70723DC7E6882` | `0x04A92EF0` | — | *(UNREAD)* | `void` | **STUBBED NO-OP:** Lock + unlock immediate return (`sz=0x39`). Use `SET_VEHICLE_DOORS_LOCKED`. |
| `SET_VEHICLE_DOORS_LOCKED_FOR_PLAYER` | `0x047290F0CA65715E` | `0x04A92FA0` | — | *(UNREAD)* | `void` | **STUBBED NO-OP:** Lock + unlock immediate return (`sz=0x39`). Replaced by `_SET_VEHICLE_DOORS_LOCKED_FOR_PED`. |
| `_SET_VEHICLE_DOORS_LOCKED_FOR_PED` | `0x88EA2F09E464074E` | `0x04A92F30` | `0x05B355A0` | `+0x00 Vehicle (16B)`, `+0x10 Ped (16B)`, `+0x20 BOOL locked` | `void` | **ACTIVE (NEW):** Updates per-ped lock array on `GlobalECS_G3F + 0xF54/+0xF58`. |
| `SET_VEHICLE_DOOR_OPEN` | `0x5B98DBEDAAF31C6D` | `0x04A92E20` | `0x04A9DAD0` -> `0x04A9DB30` | `+0x00 Vehicle (16B)`, `+0x10 i32 doorIdx (0..5)`, `+0x18 BOOL loose`, `+0x20 BOOL instant` | `void` | **ACTIVE:** Matches `CVehicleDoor + 0x60` (`0..5`, NOT `eDoorId 0..11`). Opens via `0x005D2E20` / `0x01ABA480`. |
| `SET_VEHICLE_DOOR_SHUT` | `0xE02F15F695C3DB46` | `0x04A92E90` | `0x04A9D9C0` -> `0x04A9DA10` | `+0x00 Vehicle (16B)`, `+0x10 i32 doorIdx (0..5)`, `+0x18 BOOL instant` | `void` | **ACTIVE:** Skips broken doors (`[door+0x58]&0x40000` or `[door->+8+0x18]&1`); shuts via `0x005D4080` or `0x01ABA480`. |
| `SET_VEHICLE_DOORS_SHUT` | `0xA4EE0DA55B00329B` | `0x04A93040` | `0x01ABA3B0` | `+0x00 Vehicle (16B)`, `+0x10 BOOL instant` | `void` | **ACTIVE:** Iterates all `C0F + 0x24` doors (stride `0xC0`), shutting each via `0x005D4080+0x012B0C80` or `0x01ABA480`. |
| `SET_VEHICLE_DOOR_BROKEN` | `0x5E39287F699930DF` | `0x04A92BC0` | `0x04A9E090` -> `0x05C1AE50` | `+0x00 Vehicle (16B)`, `+0x10 i32 doorIdx (0..5)`, `+0x18 BOOL deleteDoor` | `void` | **ACTIVE:** Sets `G15 + 0x78 |= 4` and detaches/deletes door via `0x05C1AE50`. |
| `GET_NUMBER_OF_VEHICLE_DOORS` | `0x187C68171888220C` | `0x04A84E20` | `0x04AAEB60` | `+0x00 Vehicle (16B)` | `i32` | **ACTIVE:** Reads `dword [CVehicleECS_C0F + 0x24]`. |
| `_DOES_VEHICLE_HAVE_DOOR` | `0x668E1BDBC2DA5019` | `0x04A80EF0` | `0x04AB67D0` -> `0x051F88F0` | `+0x00 Vehicle (16B)`, `+0x10 i32 doorIdx (0..5)` | `BOOL` | **ACTIVE (NEW):** Returns `FindDoor(C0F, doorIdx) != nullptr`. |
| `GET_VEHICLE_DOOR_ANGLE_RATIO` | `0x098A5D55219FEBD4` | `0x04A86410` | `0x04AAC040` -> `0x051F88F0` | `+0x00 Vehicle (16B)`, `+0x10 i32 doorIdx (0..5)` | `f32` | **ACTIVE:** Clamps `float [door->+8 + 0x08]` to `[0.0f, 1.0f]`. |
| `IS_VEHICLE_DOOR_DAMAGED` | `0x1CCF9BB8A9653CFA` | `0x04A89F80` | `0x04AA79A0` -> `0x051F88F0` | `+0x00 Vehicle (16B)`, `+0x10 i32 doorIdx (0..5)` | `BOOL` | **ACTIVE:** Checks `([door+0x58]&0x20100)==0x20000` OR bit `18` (`0x40000`) OR `[door->+8 + 0x18] & 1`. |
| `IS_VEHICLE_DOOR_FULLY_OPEN` | `0xC3856EF8851E6EEB` | `0x04A89FE0` | `0x04AA78D0` -> `0x051F88F0` | `+0x00 Vehicle (16B)`, `+0x10 i32 doorIdx (0..5)` | `BOOL` | **ACTIVE:** Checks broken flags OR open ratio `[door->+8 + 0x08]` threshold. |
| `SMASH_VEHICLE_WINDOW` | `0x6E20D1C36CF323AE` | `0x04A95660` | `0x04A9ABB0` -> `0x02B89070` | `+0x00 Vehicle (16B)`, `+0x10 i32 winIdx (0..11)` | `void` | **ACTIVE — EXPANDED:** Maps `0..11` via `.rdata:0x066CEA70` (`0..7` = GTA V; `8..11` = 4 new GTA VI windows). Requires `veh+0xFA <= 6`. |
| `FIX_VEHICLE_WINDOW` | — | — | — | — | — | **REMOVED:** Absent from `1.0.2.1`. Use `SET_VEHICLE_FIXED` (full repair) or `ROLL_UP_WINDOW` (for rolled-down unbroken windows). |
| `ROLL_DOWN_WINDOW` | `0x295C2A6C00FD3840` | `0x04A8DA70` | `0x05AAC740` -> `0x05AAC780` | `+0x00 Vehicle (16B)`, `+0x10 i32 winIdx (0..11)` | `void` | **ACTIVE:** Maps `winIdx` via `.rdata:0x066CEA70` -> `0x01549FC0` on `CVehicleECS_C0F`. |
| `ROLL_DOWN_WINDOWS` | `0x96BAA334B9DDFC73` | `0x04A8DAD0` | `0x0576A680` -> `0x0576A6C0` | `+0x00 Vehicle (16B)` | `void` | **ACTIVE:** Iterates `CVehicleLayoutInfo + 0x844` rollable windows using `G3F + 0xF40` layout variant. |
| `ROLL_UP_WINDOW` | `0xDA11EA31D6B94BA3` | `0x04A8DB30` | `0x04AA4950` -> `0x05AAC780` | `+0x00 Vehicle (16B)`, `+0x10 i32 winIdx (0..11)` | `void` | **ACTIVE:** Maps `winIdx` via `.rdata:0x066CEA70` -> `0x02093850` on `CVehicleECS_C0F`. |
| `REMOVE_VEHICLE_WINDOW` | `0xEA0D220E8BA0EA5D` | `0x04A8D2D0` | `0x04AA5090` -> `0x03D52630` | `+0x00 Vehicle (16B)`, `+0x10 i32 winIdx (0..11)` | `void` | **ACTIVE:** Updates `C0F` and detaches glass frag via `GlobalECS_G29 + 0x18`. Requires `veh+0xFA <= 6`. |
| `_EJECT_VEHICLE_WINDOW` | `0x68DE53D66EC185BE` | `0x04A81320` | `0x04AB6480` -> `0x02B89070` | `+0x00 Vehicle (16B)`, `+0x10 i32 winIdx (0..11)` | `void` | **ACTIVE (NEW):** Same pipeline as `SMASH_VEHICLE_WINDOW` with eject threshold `[0x0AAEC048]`. |
| `IS_VEHICLE_WINDOW_INTACT` | `0xC1FA4ED3F186EF59` | `0x04A8ABD0` | `0x04AA6B30` -> `0x04EC0400` | `+0x00 Vehicle (16B)`, `+0x10 i32 winIdx (0..11)` | `BOOL` | **ACTIVE:** Checks `C0F` rolled state, `GlobalECS_G29` glass frag, and `C01 + 0x128` collider. |
| `IS_VEHICLE_SEAT_FREE` | `0x355B131B1FAD3E4E` | `0x04A8A720` | `0x05E8BB50` -> `0x04DB6390` | `+0x00 Vehicle (16B)`, `+0x10 i32 seatIdx (-2..14)` | `BOOL` | **ACTIVE:** Internal `idx = seatIdx + 1` (`-1` driver -> `0`; `-2` loops `1..totalSeats-1`) against `GlobalECS_G3F + 0x40`. |
| `GET_PED_IN_VEHICLE_SEAT` | `0x8F49AC9944BF22DD` | `0x04A85110` | `0x04AAE900` -> `0x002A6520` | `+0x00 Vehicle (16B)`, `+0x10 i32 seatIdx (-1..14)` | `Ped (16B)` | **ACTIVE:** Clamps `(seatIdx+1) < 16` (`max 16 seats`), resolves `CPed*` via `0x04DB6390(G3F+0x40, idx)`, returns **16-byte `Ped` `scrGuid`**. |
| `GET_VEHICLE_MAX_NUMBER_OF_PASSENGERS` | `0xEA19D1F9563AA0E3` | `0x04A84370` | `0x0213C8A0` -> `0x04DB6280` | `+0x00 Vehicle (16B)` | `i32` | **ACTIVE:** Returns `byte [CVehicleLayoutInfo + 0x83D] - 1`. |
| `GET_VEHICLE_MODEL_NUMBER_OF_SEATS` | `0x00C5E83C65A878C9` | `0x04A86CF0` | `0x05E8BE60` -> `0x000BF810` | **`+0x00 u64 modelHash (MM3-64)`** | `i32` | **ACTIVE — BREAKING:** Takes **64-bit MurmurHash3** model hash. Checks `MI_TYPE_VEHICLE == 5` (`+0x99 & 7`), reads `[[info+0xF8]+0x845]`. |
| `_GET_DRIVER_SEAT_INDEX` | `0x6CAB093019D8AB2F` | `0x04BF3F30` | `0x04C08990` | `+0x00 Vehicle (16B)` | `i32` | **ACTIVE (NEW):** Returns `int8_t [GlobalECS_G3F + 0x40] - 1` (`-1` for standard driver seat). |

### 2.5 Appearance, Lights, Sirens, Plates, Engine & Class (`12` Active, `6` Removed)

| Native | Hash | Stub RVA | Impl -> Core RVA | Exact `scrValue*` Arg Layout | Return | Status & GTA V -> VI Diff |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| `SET_VEHICLE_LIGHTS` | `0x6AD351829D60F5F1` | `0x04A93C10` | `0x058E01F0` -> `0x058E0240` | `+0x00 Vehicle (16B)`, **`+0x10 i32 mode (1=off, 2=on)`** | `void` | **ACTIVE — BREAKING:** Rejects `mode >= 3` and ignores `mode == 0`! Only `1` (off) and `2` (on) work on `C1C` hash `0xC6A2C4F2`. |
| `SET_VEHICLE_FULLBEAM` | `0x9408EC238C9C66B2` | `0x04A93480` | `0x04A9D610` -> `0x04A9D660` | `+0x00 Vehicle (16B)`, `+0x10 BOOL toggle` | `void` | **ACTIVE:** Calls `0x0006BE10` on `CVehicleECS_C1C` with fullbeam hash `0xE3A0BAC9` (`.rdata:0x06700B8C`). |
| `SET_VEHICLE_SIREN` | `0xBF8DB1700AE93DC1` | `0x04A94660` | `0x04A9C510` | `+0x00 Vehicle (16B)`, `+0x10 BOOL toggle` | `void` | **ACTIVE:** Toggles bit `5` (`0x20`) of `CVehicleECS_C11 + 0x18` and invokes listener `[C11+0x38](C11+0x20, 0x45)`. |
| `SET_VEHICLE_HAS_MUTED_SIRENS` | `0xA8F21F3C1960BF50` | `0x04A93600` | `0x0213B6B0` -> `0x04EC35F0` | `+0x00 Vehicle (16B)`, `+0x10 BOOL muted` | `void` | **ACTIVE:** Atomically toggles bit `35` (`0x23` -> `C09+0x1C` bit `3`) in `CVehicleECS_C09`. |
| `_SET_EMERGENCY_VEHICLE_SIREN_STATE` | `0x23E82748BCEE97B8` | `0x04A8F360` | `0x04AA26A0` -> `0x019B8100` | `+0x00 Vehicle (16B)`, `+0x10 i32 state (0..5)`, `+0x18 i32 subMode (0..2)`, `+0x20 i32 p3` | `void` | **ACTIVE (NEW):** Granular siren state controller on `CVehicleECS_C1C`. |
| `SET_VEHICLE_ENGINE_ON` | `0x3465D18749B305EB` | `0x04A93160` | `0x01B8A8E0` -> `0x01B8A940` | `+0x00 Vehicle (16B)`, `+0x10 BOOL value`, `+0x18 BOOL instantly`, `+0x20 BOOL disableAutoStart` | `void` | **ACTIVE:** Updates `CVehicleECS_C12` via `0x00407EE0` (on) / `0x05883D30` (off), touching `C12+0x10` & `C12+0x58 |= 4`. |
| `GET_IS_VEHICLE_ENGINE_RUNNING` | `0xD33613CFE552CF8A` | `0x04A839C0` | `0x04AB1900` | `+0x00 Vehicle (16B)` | `BOOL` | **ACTIVE:** Returns `(byte [CVehicleECS_C12 + 0x10] & 4) >> 2`. |
| `GET_VEHICLE_PLATE_TYPE` | `0x326D86CE4371B078` | `0x04A87090` | `0x04AAA7A0` | `+0x00 Vehicle (16B)` | `i32 (0..3)` | **ACTIVE:** Queries `CVehicleECS_C1E + 0x46C/+0x470`; returns `eVehiclePlateType` (`0..3`, default `3 = VPT_NONE`). |
| `_RESET_VEHICLE_NUMBER_PLATE_TEXT` | `0x627BE048D91DF1C7` | `0x04A8D8A0` | `0x04AA4AB0` -> `0x03D45840` | `+0x00 Vehicle (16B)` | `void` | **ACTIVE (NEW):** Resets plate text via `GlobalECS_G40` (`CVehicleModComponent + 0x508`) & `CVehicleECS_C16`. |
| `IS_VEHICLE_EXTRA_TURNED_ON` | `0xDAE82BAE3137EEBD` | `0x04A8A040` | `0x04AA7860` -> `0x051F88F0` | `+0x00 Vehicle (16B)`, **`+0x10 i32 doorId`** | `BOOL` | **ACTIVE — CRITICAL ANOMALY:** Does **NOT** check vehicle extras! Reads `(byte [CVehicleDoor + 0x5A] & 2) >> 1` (bit `17` / `0x20000` on `CVehicleECS_C0F`). |
| `GET_VEHICLE_CLASS` | `0xB9A1D69F41F0839E` | `0x04A862E0` | `0x04AAC1F0` | `+0x00 Vehicle (16B)` | `i32 (0..29)` | **ACTIVE — EXPANDED:** Returns `byte [*(CBaseModelInfo**)(veh + 0x20) + 0x3DA] & 0x1F` (`eVehicleClass 0..29`). |
| `GET_VEHICLE_CLASS_FROM_NAME` | `0x295D8BE7A3545C70` | `0x04A86280` | `0x04AAC230` -> `0x000BF810` | **`+0x00 u64 modelHash (MM3-64)`** | `i32 (0..29)` | **ACTIVE — BREAKING:** Takes **64-bit MurmurHash3** model hash; returns `byte [info + 0x3DA] & 0x1F`. |
| `SET_VEHICLE_NUMBER_PLATE_TEXT` | — | — | — | — | — | **REMOVED:** Absent in `1.0.2.1`. Plate string state sits at `CVehicleModComponent + 0x508`. |
| `SET_VEHICLE_COLOURS` | — | — | — | — | — | **REMOVED:** Replaced by `VEHICLE::_ADD_MOD_ITEM_TO_VEHICLE` paint shop items (`PAINT1_COLOUR 0xFDB508CB`, `PAINT2_COLOUR 0x96853611`, `PAINT3_COLOUR 0x5A3D8325`). |
| `SET_VEHICLE_CUSTOM_PRIMARY_COLOUR` | — | — | — | — | — | **REMOVED:** Replaced by shop paint items (`g_PaintCatalog 0x0A922F70`; query RGB via `_GET_PURCHASABLE_PAINT_RGB`). |
| `SET_VEHICLE_CUSTOM_SECONDARY_COLOUR` | — | — | — | — | — | **REMOVED:** Replaced by shop paint items in slot `PAINT2_COLOUR` (`0x96853611`). |
| `SET_VEHICLE_EXTRA` | — | — | — | — | — | **REMOVED:** Replaced by `CVehicleModComponent` propset/utility items (`PROPSET_EXTERIOR`, `PROPSET_INTERIOR`, `UTILITY`, `CARGO`). |
| `SET_VEHICLE_LIVERY` | — | — | — | — | — | **REMOVED:** Replaced by shop mod items enumerated from `g_ModKitCatalog` (`0x0A922F20`). |

### 2.6 Complete List of All Stubbed No-Op `VEHICLE::` Natives (`5 / 699`)

Full `.pdata`-bounded disassembly scan of all **699** `VEHICLE::` stubs in `profiles/natives.1.0.2.1.json` confirms that **only 5** are pure lock/unlock no-ops:

| Native | Hash | Stub RVA | Size | Replacement |
| :--- | :--- | :--- | :--- | :--- |
| `VEHICLE::DETACH_VEHICLE_FROM_ANY_TOW_TRUCK` | `0x2A6CF278FD7300BD` | `0x04A80750` | `0x49` | `DETACH_VEHICLE_FROM_TOW_TRUCK` |
| `VEHICLE::SET_DISABLE_RANDOM_TRAINS_THIS_FRAME` | `0x178990082BD779FC` | `0x04A8EFB0` | `0x39` | `SET_RANDOM_TRAINS` |
| `VEHICLE::SET_VEHICLE_DOORS_LOCKED_FOR_ALL_PLAYERS` | `0x56B70723DC7E6882` | `0x04A92EF0` | `0x39` | `SET_VEHICLE_DOORS_LOCKED` |
| `VEHICLE::SET_VEHICLE_DOORS_LOCKED_FOR_PLAYER` | `0x047290F0CA65715E` | `0x04A92FA0` | `0x39` | `_SET_VEHICLE_DOORS_LOCKED_FOR_PED` (`0x88EA2F09E464074E`) |
| `VEHICLE::_GET_IS_VEHICLE_STUCK` | `0x0F6BB7512E461A16` | `0x04A83BA0` | `0x49` | `IS_VEHICLE_STUCK_TIMER_UP` / `IS_VEHICLE_STUCK_ON_ROOF` |

---

## 3. Script Lookup Tables & Binary `parEnumData` Extraction (`.data` / `.rdata`)

All `parEnumData` descriptors in `game_scarlett_master.exe` are `0x20`-byte structs in `.data` (`+0x00 valuesPtr -> .rdata`, `+0x18 u32 nameHash`, `+0x1C u16 count`, `+0x1E u16 flags`) pointing to `12`-byte `{ u32 atLiteralStringHash, i32 value, u32 pad }` entries in `.rdata`. Both type and member names use **case-sensitive `atLiteralStringHash`** (`joaat_cs`).

### 3.1 Script-to-Engine Index Mapping Tables (Direct `.rdata` & `.text` Proof)

| Subsystem | Binary Proof | Exact Script Index Mapping |
| :--- | :--- | :--- |
| **Doors (`SET_VEHICLE_DOOR_*`)** | `0x0099B8C0` / `0x051F88F0` (`[door+0x60] == id`); `_SET_CARGO_COMPARTMENT_OPEN` (`0x04AA3320`) & `_LOCKED` (`0x04AA3529`) pass **`r8d = 5`** | **`0`**=FL (`DSIDE_F`), **`1`**=FR (`PSIDE_F`), **`2`**=RL (`DSIDE_R`), **`3`**=RR (`PSIDE_R`), **`4`**=Hood (`BONNET`), **`5`**=Boot/Cargo (`BOOT`). *(NOT the 0..11 `eDoorId` metadata table!)* |
| **Windows (`SMASH_*`, `ROLL_*`, `REMOVE_*`, `_EJECT_*`, `IS_*_INTACT`)** | `.rdata:0x066CEA70` (12 `i32` -> `eHierarchyId` @ `.rdata:0x06200020`) | `0`->`83` (`VEH_WINDOW_LF`), `1`->`84` (`RF`), `2`->`85` (`LR`), `3`->`86` (`RR`), `4`->`87` (`LM`), `5`->`88` (`RM`), `6`->`81` (`VEH_WINDSCREEN`), `7`->`82` (`VEH_WINDSCREEN_R`), **`8..11`**->`89..92` (`0x4AC9B499`, `0x47292248`, `0x755889B2`, `0x2BF36BDD`). |
| **Tyres / Wheels (`SET_VEHICLE_TYRE_FIXED`, `_SET_VEHICLE_TYRE_BULLETPROOF`)** | `.rdata:0x066CEA50` (8 `i32` -> `eHierarchyId` via `0x0552ACC0`) | `0`->`30` (`VEH_WHEEL_LF`), `1`->`31` (`VEH_WHEEL_RF`), `2`->`34` (`VEH_WHEEL_LM1`), `3`->`35` (`VEH_WHEEL_RM1`), `4`->`32` (`VEH_WHEEL_LR`), `5`->`33` (`VEH_WHEEL_RR`), `6`->`30` (bike front), `7`->`32` (bike rear). |
| **Seats (`IS_VEHICLE_SEAT_FREE`, `GET_PED_IN_VEHICLE_SEAT`)** | `0x05E8BB99` / `0x04AAE92C` (`inc edi`; `cmp edi, 0x10`) | `internalIdx = scriptSeatIdx + 1`: `-2` (`VS_ANY_PASSENGER` -> loops `1..N-1`), `-1` (`VS_DRIVER` -> `0`), `0..14` (passengers -> `1..15`, max **16** seats). |
| **Locks (`SET_VEHICLE_DOORS_LOCKED`)** | `0x00FC5040` (`cmp edx, 0x14; ja ret`) | Expanded **`0..20`**: `0`=None, `1`=Unlocked, `2..20`=Locked variants (`5`/`7`/`20` set `C12+0x10` bit `13` immobilizer; `11`/`0xB` = `CARLOCK_PARTIALLY` propagating to `[door+0x40]`). |

### 3.2 `eDoorId` (`0xD632957F` @ `.data:0x06BB7940` -> `.rdata:0x06503250`, 13 Entries)

| Value | Enumerator Name (100% Verified) | Hash (`atLiteralStringHash`) |
| :---: | :--- | :--- |
| `-1` | `VEH_EXT_DOOR_INVALID_ID` | `0x872E72B8` |
| `0` | `VEH_EXT_DOOR_DSIDE_F` | `0x4777412F` |
| `1` | `VEH_EXT_DOOR_DSIDE_M` | `0xC6173E71` |
| `2` | `VEH_EXT_DOOR_DSIDE_M1` | `0xA1A30A32` |
| `3` | `VEH_EXT_DOOR_DSIDE_M2` | `0xD1C3EA77` |
| `4` | `VEH_EXT_DOOR_DSIDE_R` | `0x45E3BE0C` |
| `5` | `VEH_EXT_DOOR_PSIDE_F` | `0xAF8B490A` |
| `6` | `VEH_EXT_DOOR_PSIDE_M` | `0x700649F5` |
| `7` | `VEH_EXT_DOOR_PSIDE_M1` | `0xA28462EE` |
| `8` | `VEH_EXT_DOOR_PSIDE_M2` | `0x91CDC181` |
| `9` | `VEH_EXT_DOOR_PSIDE_R` | `0x66F637D9` |
| `10` | `VEH_EXT_BONNET` | `0xAC1B2F6D` |
| `11` | `VEH_EXT_BOOT` | `0x9550236C` |

### 3.3 `eWindowId` (`0x14B10183` @ `.data:0x06BB7960` -> `.rdata:0x06503300`, 13 Entries)

| Value | Enumerator Name | Hash (`atLiteralStringHash`) |
| :---: | :--- | :--- |
| `-1` | *(invalid sentinel)* | `0x6672F16F` |
| `0` | `VEH_EXT_WINDSCREEN` | `0x595F80BE` |
| `1` | `VEH_EXT_WINDSCREEN_R` | `0xDFFDC915` |
| `2` | `VEH_EXT_WINDOW_LF` | `0xF1706C45` |
| `3` | `VEH_EXT_WINDOW_RF` | `0xE4D7BA88` |
| `4` | `VEH_EXT_WINDOW_LR` | `0xC8031967` |
| `5` | `VEH_EXT_WINDOW_RR` | `0x2A5BC583` |
| `6` | `VEH_EXT_WINDOW_LM` | `0x837F9065` |
| `7` | `VEH_EXT_WINDOW_RM` | `0xAA254514` |
| `8..11` | *(4 new GTA VI window slots)* | `0x01B05B19`, `0x11735A9A`, `0x3FCCD755`, `0xA1E07B6A` |

### 3.4 `eVehicleClass` (`0x320E22C4` @ `.data:0x06C0B258` -> `.rdata:0x065035D0`, 30 Entries)

| Value | Name | Hash | Value | Name | Hash | Value | Name | Hash |
| :---: | :--- | :--- | :---: | :--- | :--- | :---: | :--- | :--- |
| `0` | `VC_COMPACT` | `0xCC62076E` | `10` | `VC_INDUSTRIAL` | `0xDE345BB1` | `20` | `VC_COMMERCIAL` | `0x8E9724BC` |
| `1` | `VC_SEDAN` | `0x61D88A7A` | `11` | `VC_UTILITY` | `0xB058210A` | `21` | `VC_RAIL` | `0x77CE24AB` |
| `2` | `VC_SUV` | `0x8B005219` | `12` | `VC_VAN` | `0xE129CF6E` | `22` | **`VC_BUGGY`** | `0x6EB53CDE` |
| `3` | `VC_COUPE` | `0x3BB999B8` | `13` | `VC_CYCLE` | `0xCA6E3DDA` | `23` | **`VC_CART`** | `0xAECD52F6` |
| `4` | `VC_MUSCLE` | `0xBF84838A` | `14` | `VC_BOAT` | `0xD65C5DB9` | `24` | *(new VI class)* | `0xBC6B6985` |
| `5` | `VC_SPORT_CLASSIC` | `0x466A15EE` | `15` | `VC_HELICOPTER` | `0x5C5AB04E` | `25` | *(new VI class)* | `0xE859C5EA` |
| `6` | `VC_SPORT` | `0x668550C5` | `16` | `VC_PLANE` | `0xFC3D23F7` | `26` | *(new VI class)* | `0x7A82E7BF` |
| `7` | `VC_SUPER` | `0x6CCE8989` | `17` | `VC_SERVICE` | `0x7FBDB26C` | `27` | *(new VI class)* | `0xA5312107` |
| `8` | `VC_MOTORCYCLE` | `0x192EAD8E` | `18` | `VC_EMERGENCY` | `0x1624E771` | `28` | *(new VI class)* | `0xC3E4F1AC` |
| `9` | `VC_OFF_ROAD` | `0x10260399` | `19` | `VC_MILITARY` | `0xAE8E0738` | `29` | **`VC_PICKUP`** | `0x0AFA3D72` |

### 3.5 Additional Extracted Vehicle `parEnumData` Tables

- **`VehicleType`** (`0x4858D8D5` @ `.data:0x06D70CF8` -> `.rdata:0x06503180`, 16 entries, runtime `CVehicle + 0xFA`): `-1`=`VEHICLE_TYPE_NONE`, `0`=`CAR`, `1`=`PLANE`, `2`=`QUADBIKE`, `3`=`DRAFT`, `4`=`0x338F4A42`, `5`=`HELI`, `6`=`BLIMP`, `7`=`BIKE`, `8`=`BICYCLE`, `9`=`BOAT`, **`10`=`VEHICLE_TYPE_CANOE` (`0xE5DFCBCA`)**, `11`=`0x5D4092D1`, `12`=`TRAIN`, `13`=`0xB1ECF129`, `14`=`0xD5B10876`.
- **`eVehiclePlateType`** (`0xACAF8D56` @ `.data:0x06BB79E0` -> `.rdata:0x06503590`, 4 entries, 100% verified): `0`=`VPT_FRONT_AND_BACK_PLATES` (`0x33F43B66`), `1`=`VPT_FRONT_PLATES` (`0x3B13B1A3`), `2`=`VPT_BACK_PLATES` (`0x47CCA31A`), `3`=`VPT_NONE` (`0xC4C43467`).
- **`eVehicleWheelType`** (`0x6ABCD159` @ `.data:0x06BB79C0` -> `.rdata:0x06503510`, 9 entries): `0`=`VWT_SPORT`, `1`=`VWT_MUSCLE`, `2`=`VWT_LOWRIDER`, `3`=`VWT_SUV`, `4`=`VWT_OFFROAD`, `5`=`VWT_TUNER`, `6`=`VWT_BIKE`, `7`=`VWT_HIEND`, `8`=`0x2BAAB8C2`.
- **`eVehicleColorType`** (`0x92DA87D7` @ `.data:0x06BB7A40` -> `.rdata:0x06503A50`, 8 entries, 100% verified): `0`=`VCT_METALLIC`, `1`=`VCT_CLASSIC`, `2`=`VCT_PEARLESCENT`, `3`=`VCT_MATTE`, `4`=`VCT_METALS`, `5`=`VCT_CHROME`, `6`=`VCT_NONE`, `7`=`VCT_MAX`.
- **`eSwankness`** (`0x29AB9AA4` @ `.data:0x06BB7980` -> `.rdata:0x065033B0`, 6 entries): `SWANKNESS_0..5`.
- **`eDriveType`** (`0x1130FE8B` @ `.data:0x0686E198` -> `.rdata:0x061C0180`, 4 entries): `0`=`DRIVE_TYPE_NONE`, `1..3`=`0x93C71872`, `0xBD4CBB95`, `0xC9609EEC`.
- **`eVehicleModType`** (`0x8CE79DF3` @ `.data:0x06BB7A20` -> `.rdata:0x065038C0`, 32 entries): `0..16`=`VMT_SPOILER..VMT_ARMOUR`, `17..22` uncracked, `23..28`=`VMT_NITROUS..VMT_XENON_LIGHTS`, `29`=`0x5B639A2C`, `30`=`VMT_WHEELS`, `31`=`VMT_WHEELS_REAR_OR_HYDRAULICS`.

Full entry hashes and offsets for all 10 tables are in [vehicle-physics-controls-1.0.2.1.json](vehicle-physics-controls-1.0.2.1.json).

---

## 4. `CVehicle`, `CVehicleECS_*` & `GlobalECS_*` Field Offset Map (`1.0.2.1`)

Every component getter below takes `uint32_t ecsHandle = *(uint32_t*)(vehPtr + 0x9C)` (domain `CVehicleECS`, tag `0x40000`, resolver `0x00D35050`).

### 4.1 `CVehicle` & `CVehicleModelInfo` Core Offsets

| Struct | Offset | Type | Field | Binary Proof |
| :--- | :--- | :--- | :--- | :--- |
| `CVehicle` | `+0x20` | `CVehicleModelInfo*` | `m_modelInfo` | `0x04AAC219`, `0x0576A6FB` |
| `CVehicle` | `+0x30` | `u8` | `m_entityType` (`== 2` for vehicles) | `0x00FC505A` |
| `CVehicle` | `+0x31` | `u8` | `m_entityFlags` (bit `0` = deferred speed) | `0x0213B873` |
| `CVehicle` | `+0x9C` | `u32` | `m_ecsHandle` | `0x0213B85E`, `0x04AA94F9` |
| `CVehicle` | `+0xFA` | `u8` | `m_vehicleType` (`VehicleType` `0..14`) | `0x0213B87C`, `0x03D52976`, `0x04A9ABDC` |
| `CVehicleModelInfo` | `+0x60` | `u64` | `m_modelHash` (`MurmurHash3_x64_128`) | `0x04AABE11` |
| `CVehicleModelInfo` | `+0x99` | `u8` | `m_modelTypeBits` (`& 7 == 5` -> `MI_TYPE_VEHICLE`) | `0x05E8BE76` |
| `CVehicleModelInfo` | `+0xF8` | `CVehicleLayoutInfo*` | `m_layoutInfo` (`+0x00` boneMap, `+0x83D` totalSeats, `+0x844` rollableWindows, `+0x845` modelSeats) | `0x05E8BE84`, `0x04DB628E`, `0x0576A702` |
| `CVehicleModelInfo` | `+0x3DA` | `u8` | `m_vehicleClassBits` (`& 0x1F` -> `eVehicleClass 0..29`) | `0x04AAC21D`, `0x04AAC25D` |

### 4.2 Touched `CVehicleECS_*` & `GlobalECS_*` Components (`16` Mapped)

| Component | Getter RVA(s) | Inferred Role | Verified Offsets & Bitfields | Binary Proof |
| :--- | :--- | :--- | :--- | :--- |
| **`CVehicleECS_C01`** | `0x04DB7A10`, `0x01345CA0` | Physics & Deformation | `+0x08` tagged `CVehicle*`; `+0x128` window collider; `+0x222` bit `6` / `+0x225` bit `2` speed flags; `+0x284` `f32 deformScale`; `+0x3C0` deform buffers; **`+0x448` `f32 gravity`**; **`+0x44C` `f32 pendingFwdSpeed`**; **`+0x460` `f32 topSpeedModPct`** (`[-99,100]`); `+0x584` bit `1` deform disabled | `0x0213B8A7`, `0x011D95C8`, `0x03D52941`, `0x00FB00B7`, `0x00FDD175` |
| **`CVehicleECS_C09`** | `0x04EC34B0`, `0x00AE2980` | Vehicle Audio | `+0x18` atomic `u32[]` audio flags — **bit `35` (`0x23` -> `+0x1C` bit `3`) = `m_bHasMutedSirens`** | `0x0213B6DA`, `0x04EC3604` |
| **`CVehicleECS_C0C`** | `0x04EC2D10` | Control & Cheat Power | `+0x5C/+0x60` control modifiers (brake `0x0E83633C`, handbrake `0x281E61A5`); **`+0xB8` 32B mod block (`float[0] = f32 cheatPowerBonus`, `0.0f = stock`, stacks additively with `C01+0x460 * 0.01f` into `motor[+0xBC]`; `+0xD9 = 1` active)**; **`+0xFC` `u32` flags (bit `1` Burnout, bit `5` ReduceGrip)** | `0x010488A4`, `0x0004A04E`, `0x03D1F540`, `0x04A9C8CC` |
| **`CVehicleECS_C0F`** | `0x04F1BF10`, `0x00AE2BE0` | Doors & Windows | `+0x24` `i32 doorCount`; `+0x30` `CVehicleDoor*` (stride `0xC0`: `+0x08 statePtr[+0x08 openRatio, +0x18 flags]`, **`+0x40 indivLock`**, **`+0x58 flags`** [bit `1` unlatched, bit `17` `0x20000` damaged/extra-query, bit `18` `0x40000` broken], **`+0x60 scriptDoorId`**) | `0x0099B8C9`, `0x005D24E0`, `0x04AA79A0`, `0x04AA7860` |
| **`CVehicleECS_C10`** | `0x05056860` | Handling & Top Speed | `+0x18` `CHandlingData*` (`+0x9C = f32 fInitialDriveMaxFlatVel`); `+0x8C` `f32 maxSpeedScale` | `0x03D529DB`, `0x04AABDE3` |
| **`CVehicleECS_C11`** | `0x04E24670`, `0x04F3F580` | State, Siren & Custom Speed | **`+0x18` bit `5` (`0x20`) = `m_bSirenOn`** (listener `+0x38`); `+0xCD0/+0xCD4/+0xCD8` `f32[3]` custom speed mults (`+0x3078 |= 2`) | `0x04A9C54C`, `0x04AA2E14` |
| **`CVehicleECS_C12`** | `0x050572A0`, `0x00A57F00` | `CVehiclePowertrainComponent` (Engine, Nitrous, Fuel) | **`+0x10` `u32 engineFlags`** (bit `2` running, bits `6..7` ignition, bit `13` `0x2000` lock immobilizer); `+0x58` ctrl flags; **`+0xA4` `f32 nitrousLevel`**; **`+0xA8` `f32 nitrousCapacity`**; **`+0xAC` `u8 nitrousActive`**; **`+0xC4` `u32 numFuelTanks`**; **`+0xC8` `CFuelTank*`** (stride `0x14`: `+0x00 cap`, `+0x04 level`, `+0x08 minFrac`) | `0x04AB1939`, `0x04AA9509`, `0x04AA0F5B`, `0x0213C46A`, `0x03D2E559` |
| **`CVehicleECS_C16`** | `0x04EC8C40` | Dirt & Shaders | `+0x3D` lock flag; **`+0xA4` `f32 exteriorDirtLevel` (`[0..1]`)**; `+0xAC` `f32 interiorDirtLevel` | `0x00967BDE`, `0x00967C20` |
| **`CVehicleECS_C17`** | `0x04FE37F0`, `0x01943A10` | Sub-Handling Map | `+0x28/+0x30/+0x38` Swiss-table (gravity mult `+0x40` bits `0..1`; innate bulletproof tyres `+0x208` bit `1`) | `0x011D94CD`, `0x04A9BBEE` |
| **`CVehicleECS_C1C`** | `0x04E9DBE0` | Lights & Emergency Siren | Controllers `0x019B8E40` (`SET_VEHICLE_LIGHTS`, hash `0xC6A2C4F2`), `0x0006BE10` (`FULLBEAM`, `0xE3A0BAC9`), `0x019B8100` (`_SET_EMERGENCY_VEHICLE_SIREN_STATE`) | `0x058E0251`, `0x04A9D670`, `0x04AA26E4` |
| **`CVehicleECS_C1E` / `G40`** | `0x04E68150` / `0x04E681D0` | `CVehicleModComponent` | `+0x2E0` fittedModKitHash; `+0x304/+0x308` installedMods; `+0x46C/+0x470` plateType entries; `+0x508` plateTextPtrOrHash | `0x04AAA835`, `0x03D458E0` |
| **`CVehicleECS_C2E`** | `0x0502B780` | Petrol Override | `+0x244` `f32 m_overridePetrolTankHealth` | `0x04AA5AB3` |
| **`CVehicleECS_C32`** | `0x0515D910` | Wheels & Tyres | **`+0x10` bit `5` (`0x20`) = `m_bTyresBulletproof`**; `+0x94/+0x98` `CWheel**`; `+0xC8` `u8[22]` `eHierarchyId-0x1E` LUT (`CWheel+0xBDC = u8 bulletproof`; `+0x1190 = u64 damageFlags`) | `0x04A9BC99`, `0x04A9BF4B`, `0x0552ACCE` |
| **`GlobalECS_G15`** | `0x05049640`, `0x04DB7B80` | Part Damage & Flags | **`+0x10` `u32[]` flags** (bit `1` `CanBeVisiblyDamaged`, bit `14` `OutOfControlExplode`, bit `20` `Strong`); `+0x78` bit `2` door broken; `+0x14C/+0x150` parts (stride `0x20`); `+0x268` `lastFixTimeMs`. Part groups: `0xC647B0E0` (engine), `0x7570E9F7` (body), `0x1A5B72CC` (petrol tank) | `0x01B2C586`, `0x05EF43C6`, `0x04A9D911` |
| **`GlobalECS_G17`** | `0x003DDB40` | Entity Proofs | `+0x10` `u32` proof flags — bit `13` (`0x0D`) = inverted `_SHIELD_VEHICLE_PROOFS` | `0x04A9B061`, `0x003DD97F` |
| **`GlobalECS_G3F`** | `0x000F7490`, `0x04EB3780` | `CVehicleLockAndSeatComponent` | `+0x08` tagged `CVehicle*`; `+0x40` `CSeatManager` (`+0x40` byte = `driverSeat+1`; `0x04DB6390` occupant lookup); `+0xF40` seat layout; **`+0xF4C` `i32 lockStatus (0..20)`**; `+0xF54/+0xF58` per-ped lock list; **`+0xF74` bit `1` = `Undriveable`** (gated by `+0xF80 == 1`) | `0x00FC50CF`, `0x05E8BBAF`, `0x00DB01C8` |

---

## 5. Safe Trainer & Modding Recipes (`1.0.2.1`)

- **Full Instant Repair + Spotless Clean:** Call `VEHICLE::SET_VEHICLE_FIXED(veh)` (`0x562E51A9867EED7D`), `VEHICLE::SET_VEHICLE_DIRT_LEVEL(veh, 0.0f)` (`0x116EA2F58A73CB9F` — keep in `[0.0f, 1.0f]`!), and `VEHICLE::_RESET_ALL_VEHICLE_DIRT(veh)` (`0x64F3F1110638A77E`).
- **God-Mode / Indestructible Vehicle:** Call `VEHICLE::SET_VEHICLE_STRONG(veh, true)`, `VEHICLE::SET_VEHICLE_CAN_BE_VISIBLY_DAMAGED(veh, false)`, `VEHICLE::_SET_VEHICLE_DEFORMATION_DISABLED(veh, true)`, `VEHICLE::SET_VEHICLE_TYRES_CAN_BURST(veh, false)`, and `VEHICLE::_SHIELD_VEHICLE_PROOFS(veh, false)` (inverted flag — `false` sets bit `13`!).
- **Enable & Refill Nitrous on Any Vehicle + Infinite Fuel:** Call `VEHICLE::_OVERRIDE_NITROUS_CAPACITY(veh, 100.0f)` (`0x20040CD6E8318D64`), `VEHICLE::_SET_NITROUS_LEVEL(veh, 1.0f)` (`0xF8608BD96BB7A1E7`), and `VEHICLE::_SET_MIN_PETROL_LEVEL_FRACTION(veh, 1.0f)` (`0x6B5AE56CDDA2D72A`).
- **Set Engine / Body / Petrol Tank Health:** Always pass **`[0.0f .. 1.0f]`** (`1.0f` = full health, `0.0f` = destroyed), never GTA V's `1000.0f`!
- **Speed Boost / Top Speed:** Use `VEHICLE::SET_VEHICLE_FORWARD_SPEED(veh, speedMps, 0)` (include the mandatory 3rd `BOOL` cell!), `VEHICLE::MODIFY_VEHICLE_TOP_SPEED(veh, pct)` (clamped `[-99.0f, +100.0f]`; already adds `+pct * 0.01f` engine torque and divides `finalDriveRatio` across all gears including Reverse), and `VEHICLE::SET_VEHICLE_CHEAT_POWER_INCREASE(veh, torqueBonusDelta)` (`0.0f` = stock additive torque delta; subtract `max(0.0f, pct * 0.01f)` when combining with `MODIFY_VEHICLE_TOP_SPEED` to avoid double-stacking, and pass `0.0f` to reset).
- **Open/Close Doors & Smash Windows Safely:** Use GTA V script door indices `0..5` (`0=FL, 1=FR, 2=RL, 3=RR, 4=Bonnet, 5=Boot`) and script window indices `0..11` (`0..7` match GTA V; `8..11` for extra GTA VI windows) — never pass the raw `eDoorId` (`0..11`) or `eWindowId` (`0=Windscreen`) metadata enum values directly to script natives!

## In-game results

What happened when these natives were called in the running game (build `1.0.2.1`, offline single player, 2026-12) is in:

- [vehicles-driving-traffic](vehicles-driving-traffic-1.0.2.1.md): control inputs, steering, rotation, driving tasks and traffic lights
