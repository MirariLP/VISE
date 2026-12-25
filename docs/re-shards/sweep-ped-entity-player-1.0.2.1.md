# GTA VI Xbox Series 1.0.2.1 — Complete `PED`, `ENTITY` & `PLAYER` x64 Disassembly Sweep

Automated and `dumpbin`-verified 100% x64 stub disassembly sweep of every remaining unaudited native in **`PED`**, **`ENTITY`**, and **`PLAYER`** inside `game_scarlett_master.exe` (GTA VI Xbox Series `1.0.2.1`, read-only static analysis), cross-referenced against `ragetools/vi-natives` and `handlers.tsv`. Together with prior shards, all three core gameplay namespaces now reach **100.0% binary disassembly verification**.

## Executive Summary

- **Net-new disassembly-verified natives in this sweep:** **1,455** (`PED`: 772, `ENTITY`: 288, `PLAYER`: 395)
- **Combined core namespace coverage:** **1,720 / 1,720 (100.0%)**
- **Embedded 64-bit hash verification (`cmp dword ptr [rcx+10h], 0` + `js` + `movabs r64, imm64`):** **1,455 / 1,455 (100.0%)** matched `handlers.tsv` with zero `.pdata` lookup misses and zero script arg/return cell count mismatches
- **Confidence upgrades to `verified_disasm`:** **1,201** (out of 1,455 entries; remaining 254 already `corroborated`/`verified-high`)
- **Structured discrepancies vs `ragetools/vi-natives`:** **131** entries across **8** categories
- **Independent MSVC `dumpbin /disasm /range:...` spot-checks:** **30 / 30 PASS** on the top 30 highest-impact discrepancies

### 100.0% Namespace Completion Status

| Namespace | Total in `vi-natives` | Prior Shards | This Sweep | Combined Verified | Coverage |
| :--- | ---: | ---: | ---: | ---: | ---: |
| `PED` | 878 | 106 | 772 | 878 | **100.0%** |
| `ENTITY` | 382 | 94 | 288 | 382 | **100.0%** |
| `PLAYER` | 460 | 65 | 395 | 460 | **100.0%** |
| **Total** | **1,720** | **265** | **1,455** | **1,720** | **100.0%** |

## Key Binary Architecture & ABI Findings (`1.0.2.1`)

1. **64-Bit Model & Listener Hashes Declared as 32-Bit `Hash`/`int` (`21` natives — High Bug Risk):**
   - Core model natives across all three namespaces read full **64-bit `qword` hashes** (`MurmurHash3_x64_128`, impl `0x144F66DE0`), NOT 32-bit JOAAT `Hash`: `PLAYER::SET_PLAYER_MODEL` (`0x895CEAF912BFC7FF` @ `0x044FCDC0`, `mov rdx, qword ptr [rax+8]`), `PED::IS_PED_MODEL` (`0xCA75A408362AA4E5` @ `0x04BD11A0`, `mov rdi, qword ptr [rax+10h]`), `ENTITY::CREATE_MODEL_HIDE`, `CREATE_MODEL_HIDE_EXCLUDING_SCRIPT_OBJECTS`, `CREATE_MODEL_SWAP` (both `p2` and `p3`!), `REMOVE_MODEL_HIDE`, `REMOVE_MODEL_SWAP`, `IS_ENTITY_TOUCHING_MODEL`, `PIN_CLOSEST_MAP_ENTITY`, `WOULD_ENTITY_BE_OCCLUDED`, `GET_MATCHING_ENTITIES`, `_REGISTER_ENTITY_VISUAL_STATE_MODEL`, `_UPDATE_VISUAL_STATE_ON_ENTITY`, `PLAYER::_GET_STANDARD_NAME_HASH_FOR_PED_MODEL`, `_REQUEST_INTERACTION_ENTITY_MODEL_RELEASE`, and `_UNMARK_ACTIVE_MODEL`.
   - Blackboard listener tokens are also 64-bit (`PED::_ADD_LISTENER_TO_PED_BLACKBOARD_KEY` returns raw 64-bit `u64` via `mov qword ptr [rcx], rax` and `PED::_REMOVE_FROM_PED_BLACKBOARD_KEY_LISTENERS` reads 64-bit `mov rdx, qword ptr [rax+10h]`). Truncating them to 32-bit `int` corrupts listener handles.
2. **19 Confirmed Dead/NOOP Stubs (Including Legacy `corroborated` GTA V/RDR2 Natives):**
   - **7 pure 57-byte NOOPs** (profiler enter `0x140004B40` + exit `0x144D9DAB0`, zero arg reads, zero impl): `ENTITY::SET_ENTITY_CAN_ONLY_BE_DAMAGED_BY_SCRIPT_PARTICIPANTS`, `ENTITY::_SET_ENTITY_GHOSTED_FOR_TEAM`, `ENTITY::_ADD_ENTITY_CLEANUP_HANDLE`, `PLAYER::_SET_LOCAL_PLAYER_CONTROL_OVERRIDE`, `PLAYER::_REMOVE_LOCAL_PLAYER_CONTROL_OVERRIDE`, `PLAYER::_RELAY_TRACKED_STATE_CHANGE`, and `PLAYER::_REGISTER_GENERIC_MODEL_ACTIVE`.
   - **12 dead `PED` stubs** (11 resolve the `CPed*` handle via `0x14526E340` and discard it; `PED::IS_PED_AIMING_FROM_COVER` skips even the handle lookup): `IS_PED_AIMING_FROM_COVER`, `IS_PED_BEING_HOGTIED`, `IS_PED_DUCKING`, `IS_PED_GOING_INTO_COVER`, `_IS_LANDING`, `_IS_PED_COWERING` (all 6 write hardcoded `0` to `[ctx+8]`), plus `SET_PED_PLAYS_HEAD_ON_HORN_ANIM_WHEN_DIES_IN_VEHICLE`, `SET_PED_WETNESS_ENABLED_THIS_FRAME`, `SET_PED_PATH_CLIMB_COST_MODIFIER`, `REQUEST_PED_VISIBILITY_TRACKING`, `REMOVE_PED_PREFERRED_COVER_SET`, and `_SET_INTENSITY_OF_PED_REACTION`.
3. **3 Real-Callee Stubs Writing Hardcoded `0` Return (`const_return`):**
   - `PED::_ADD_PED_STAY_OUT_AREA` (`0x439346CDFF90167A` -> impl `0x144BEF7A0`), `PED::_ADD_PED_STAY_OUT_VOLUME` (`0x84CC840F164E97AD` -> impl `0x145B6C7B0`), and `ENTITY::_REMOVE_PARTICLE_FX_FROM_OWNED_ENTITY` (`0x8C2E59018695AB61` -> impl `0x143C29730`) all execute their implementation and then unconditionally store `mov qword ptr [rax], 0` to `[rsi+8]`.
4. **6 Concrete Parameter Type Mismatches (Float vs Int, Packed 64-Bit `Vector2`, Scenario Low-Qword Handle):**
   - `ENTITY::_SET_ENTITY_KINEMATIC_TARGET` (`0xEE259D14CBC7301B` @ `0x03C14490`, rated `exe-ghidra-consensus-3`): `flags` at `+0x40` is loaded as a **5th `float`** (`vmovss xmm0, dword ptr [rax+40h]`), NOT `int`.
   - **4 `PED` stubs load packed 64-bit `Vector2` (`vmovsd` + `vshufps xmm0, xmm0, xmm0, 4`)** where `vi-natives` declares scalar `float`: `PED::_CREATE_PED_WITH_FLAGS` (`+0x48`), `PED::_CREATE_PED_VARIANT` (`+0x48`), `PED::_CREATE_PED_POPULATION_SET` (`+0x48`), and `PED::_SET_PED_MELEE_ATTACK_TIMER` (`+0x10`). Similarly, `PLAYER::_GET_LOOK_DIRECTION` (`0x3531BD2E5850AD1F`) returns a packed 64-bit `Vector2` via `vmovsd qword ptr [rax], xmm0`.
   - `PED::IS_PED_USING_THIS_SCENARIO` (`0x4994306163ABFBE4` @ `0x0445FD30`): reads only the low 8-byte `qword` (`mov rdi, qword ptr [rax+10h]`) of the 16-byte scenario handle at `+0x10..+0x1F`.
5. **14 By-Value Struct Copy Stubs (13 AVX2 `vmovups ymm` + 1 `memcpy` 144-Byte Struct):**
   - `PLAYER::_REGISTER_INTERACTION_GROUP_FROM_STRUCT` (`0xD3CF049D2B06083D` @ `0x04504D60`) copies an **18-cell (144-byte)** struct via `memcpy` (`0x145F40560`, `r8d = 0x90`).
   - `PLAYER::_REGISTER_STANDALONE_INTERACTION_FROM_STRUCT` (`0x2B0F9CBA8D1367CD` @ `0x04505020`) copies **20 cells (160 bytes)** via 5 AVX2 `vmovups ymm` loads plus trailing `qword` (`+0xA0`) and `dword` (`+0xA8`).
   - All 11 `PLAYER::_ALTER_PLAYER_ACTION_*` natives copy a **48-byte (6-cell)** `ActionOverrideKey` struct via 2 overlapping `vmovups ymm` loads (`[rax+0x00]` and `[rax+0x10]`, with `_SET_LINKED_ENTITY` copying a second 64-byte struct at `[rax+0x30..+0x6F]`), and `PED::_ADD_POPULATION_BLOCKING_AREA` copies a **64-byte (8-cell)** struct via 2 `vmovups ymm` loads.
6. **8 Skipped Middle Slots & 11 Unused Trailing/All-Ignored Params (Caller Alignment Critical!):**
   - Callers MUST preserve full positional cell offsets for skipped middle slots (`PED::DETACH_CARRIABLE_ENTITY` skips `+0x10`, `PED::FORCE_PED_MOTION_STATE` skips `+0x18`, `PED::KNOCK_OFF_PED_PROP` skips `+0x10`, `PED::_CLEAR_GENERATED_SCENARIOS_IN_VOLUME` skips `+0x08`, `PED::_CLONE_PED_ASYNC` skips `+0x20`, `PED::_REACT_TO_PED` skips `+0x20`, `ENTITY::_SET_ENTITY_RENDER_TARGETS` skips `+0x18`, `PLAYER::_REGISTER_INTERACTION_DISPLAY_TARGET` skips `+0x00`).
   - `PLAYER::DISABLE_PLAYER_FIRING` (`0x2A060376D68F6D60`) and `PED::CREATE_GROUP` (`0xF011E5C26FC8F141`) ignore **100% of their declared parameters** and invoke their callees with zero script arguments.
7. **Confirmed `1.0.2.1` Primitive ABI Rules Across All 1,455 Stubs:**
   - **2-cell (16-byte) types:** `Entity`, `Ped`, `Vehicle`, `Object`, `Vector3` (verified 0/1,455 cell count discrepancies vs `handlers.tsv`). Handle resolvers observed: `0x14526E340` (`CPed*`/`CEntity*`, 490 stubs), `0x140350170` (`CEntity*`, 62 stubs), `0x140D35050` (3 stubs), `0x1407BA630` (`CVehicle*`, 1 stub).
   - **`Volume` is 1 cell (`i32`), NOT 16 bytes:** Confirmed across `PED::_GET_PED_DEFENSIVE_VOLUME` (`cdqe` -> `[rsi+8]`), `_ADD_PED_STAY_OUT_VOLUME`, `_ATTACH_VOLUME_TO_ENTITY`, `_DETACH_VOLUME_FROM_ENTITY`, `_CLEAR_GENERATED_SCENARIOS_IN_VOLUME`.
   - **`Player` index is 8-bit (`mov cl/dl, byte ptr [rax]`):** Confirmed across `PLAYER::*` stubs (99 stubs).
   - **Managed Script Pointers use GC Card-Table Write Barriers (`0x1FFFFF` / `0x1000000` / `shr r, 9`):** Confirmed on script callback/object/string refs (e.g. `PLAYER::_ADD_PLAYER_INTERACTIVE_FOCUS_PRESET_ON_ENTITY` `+0x20`/`+0x28`).

## PR-Ready Discrepancies vs `ragetools/vi-natives`

Total entries with concrete binary discrepancies: **131**

| Discrepancy Category | Count |
| :--- | ---: |
| `any_concrete_type_upgrade` | 54 |
| `u64_hash_vs_32bit` | 21 |
| `noop_stub` | 19 |
| `avx2_struct_by_value` | 14 |
| `unused_trailing_params` | 11 |
| `const_return` | 9 |
| `skipped_internal_slot` | 8 |
| `param_type_mismatch` | 6 |

| Hash | RVA | Name | Upstream Confidence | Upstream Sig | Verified Disasm Sig | Categories | Binary Evidence & Findings |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| `0xF011E5C26FC8F141` | `0x04BC8C20` | `PED::CREATE_GROUP` | `corroborated` | `(int p0) -> Entity` | `i32->h` | `unused_trailing_params` | [unused_trailing_params] Trailing parameter slot(s) unread/ignored by 1.0.2.1 x64 stub: p0(int)@+0x0. |
| `0x7E308D8712FF28D0` | `0x04BC9330` | `PED::DETACH_CARRIABLE_ENTITY` | `corroborated` | `(Entity p0, BOOL p1, BOOL p2) -> void` | `h,b,b->` | `skipped_internal_slot` | [skipped_internal_slot] Middle parameter slot(s) unread/skipped by 1.0.2.1 x64 stub: p1(BOOL)@+0x10. |
| `0xB0A8F2350D769A2F` | `0x04BCA100` | `PED::FORCE_PED_MOTION_STATE` | `corroborated` | `(Ped p0, Hash p1, BOOL p2, int p3, BOOL p4) -> BOOL` | `h,u32,b,i32,b->b` | `skipped_internal_slot` | [skipped_internal_slot] Middle parameter slot(s) unread/skipped by 1.0.2.1 x64 stub: p2(BOOL)@+0x18. |
| `0x95CCFF1AC6674ED8` | `0x04BCFC10` | `PED::IS_PED_AIMING_FROM_COVER` | `corroborated` | `(Ped p0) -> int` | `h->u64` | `noop_stub`, `const_return` | [noop_stub] Pure NOOP stub in 1.0.2.1 (no implementation callee; profiler enter/exit only, unconditionally writes constant 0 to [ctx+8]). Upstream vi-natives confidence: `corroborated`. [const_return] Writes hardcoded constant `0` to return slot `[ctx+8]` (upstream declares `int`). |
| `0x72E5B1FD17513080` | `0x044C0570` | `PED::IS_PED_BEING_HOGTIED` | `rage.tools model-verified-medium` | `(Ped p0) -> int` | `h->u64` | `noop_stub`, `const_return` | [noop_stub] Pure NOOP stub in 1.0.2.1 (no implementation callee; profiler enter/exit only, resolves ped/entity handle via 0x14526E340 then discards it, unconditionally writes constant 0 to [ctx+8]). Upstream vi-natives confidence: `rage.tools model-verified-medium`. [const_return] Writes hardcoded constant `0` to return slot `[ctx+8]` (upstream declares `int`). |
| `0xD694CD2B5ED980B4` | `0x04BD0190` | `PED::IS_PED_DUCKING` | `rage.tools model-verified-medium` | `(Ped p0) -> int` | `h->u64` | `noop_stub`, `const_return` | [noop_stub] Pure NOOP stub in 1.0.2.1 (no implementation callee; profiler enter/exit only, resolves ped/entity handle via 0x14526E340 then discards it, unconditionally writes constant 0 to [ctx+8]). Upstream vi-natives confidence: `rage.tools model-verified-medium`. [const_return] Writes hardcoded constant `0` to return slot `[ctx+8]` (upstream declares `int`). |
| `0xC81A652A609A243A` | `0x04BD06E0` | `PED::IS_PED_GOING_INTO_COVER` | `corroborated` | `(Ped p0) -> int` | `h->u64` | `noop_stub`, `const_return` | [noop_stub] Pure NOOP stub in 1.0.2.1 (no implementation callee; profiler enter/exit only, resolves ped/entity handle via 0x14526E340 then discards it, unconditionally writes constant 0 to [ctx+8]). Upstream vi-natives confidence: `corroborated`. [const_return] Writes hardcoded constant `0` to return slot `[ctx+8]` (upstream declares `int`). |
| `0xCA75A408362AA4E5` | `0x04BD11A0` | `PED::IS_PED_MODEL` | `corroborated` | `(Ped p0, Hash p1) -> BOOL` | `h,u64->b` | `u64_hash_vs_32bit` | [u64_hash_vs_32bit] p1@+0x10: vi-natives declares 32-bit `Hash` but stub reads full 64-bit `q64` (`mov rdi, qword ptr [rax + 0x10]`) |
| `0x4994306163ABFBE4` | `0x0445FD30` | `PED::IS_PED_USING_THIS_SCENARIO` | `corroborated` | `(Ped p0, Entity p1) -> BOOL` | `h,h->b` | `param_type_mismatch` | [param_type_mismatch] p1@+0x10: vi-natives 16B handle `Entity` but stub reads only 8-byte `q64` (`mov rdi, qword ptr [rax + 0x10]`) |
| `0xC99EA0B790287E95` | `0x04BD25E0` | `PED::KNOCK_OFF_PED_PROP` | `corroborated` | `(Ped p0, BOOL p1, BOOL p2, BOOL p3, BOOL p4) -> void` | `h,b,b,b,b->` | `skipped_internal_slot` | [skipped_internal_slot] Middle parameter slot(s) unread/skipped by 1.0.2.1 x64 stub: p1(BOOL)@+0x10. |
| `0x6210BAEAC5E57E0E` | `0x04BD44D0` | `PED::REMOVE_PED_PREFERRED_COVER_SET` | `rage.tools exe-behaviour+list-medium` | `(Ped p0) -> void` | `h->` | `noop_stub` | [noop_stub] Pure NOOP stub in 1.0.2.1 (no implementation callee; profiler enter/exit only, resolves ped/entity handle via 0x14526E340 then discards it). Upstream vi-natives confidence: `rage.tools exe-behaviour+list-medium`. |
| `0x391D6299CE2E948B` | `0x04460ED0` | `PED::REMOVE_SCENARIO_BLOCKING_AREA` | `corroborated` | `(int p0, BOOL p1) -> void` | `i32,b->` | `unused_trailing_params` | [unused_trailing_params] Trailing parameter slot(s) unread/ignored by 1.0.2.1 x64 stub: p1(BOOL)@+0x8. |
| `0x67DFC8F39FF4422D` | `0x04BD4980` | `PED::REQUEST_PED_VISIBILITY_TRACKING` | `rage.tools model-verified-medium` | `(Ped p0) -> void` | `h->` | `noop_stub` | [noop_stub] Pure NOOP stub in 1.0.2.1 (no implementation callee; profiler enter/exit only, resolves ped/entity handle via 0x14526E340 then discards it). Upstream vi-natives confidence: `rage.tools model-verified-medium`. |
| `0x6D678B0C53CF4581` | `0x04BDA240` | `PED::SET_PED_PATH_CLIMB_COST_MODIFIER` | `rage.tools model-verified-medium` | `(Ped p0, float p1) -> void` | `h,f32->` | `noop_stub` | [noop_stub] Pure NOOP stub in 1.0.2.1 (no implementation callee; profiler enter/exit only, resolves ped/entity handle via 0x14526E340 then discards it). Upstream vi-natives confidence: `rage.tools model-verified-medium`. |
| `0x58A512C26B26B40E` | `0x04BDA400` | `PED::SET_PED_PLAYS_HEAD_ON_HORN_ANIM_WHEN_DIES_IN_VEHICLE` | `corroborated` | `(Ped p0, BOOL p1) -> void` | `h,b->` | `noop_stub` | [noop_stub] Pure NOOP stub in 1.0.2.1 (no implementation callee; profiler enter/exit only, resolves ped/entity handle via 0x14526E340 then discards it). Upstream vi-natives confidence: `corroborated`. |
| `0xF84ACFE64AB7A1B6` | `0x04BDAB50` | `PED::SET_PED_WETNESS_ENABLED_THIS_FRAME` | `verified-medium` | `(Ped ped) -> void` | `h->` | `noop_stub` | [noop_stub] Pure NOOP stub in 1.0.2.1 (no implementation callee; profiler enter/exit only, resolves ped/entity handle via 0x14526E340 then discards it). Upstream vi-natives confidence: `verified-medium`. |
| `0xD0524070845C8EA8` | `0x04BC61A0` | `PED::_ADD_LISTENER_TO_PED_BLACKBOARD_KEY` | `rage.tools exe-ghidra-medium` | `(Ped p0, Hash key, Any* callback) -> int` | `h,u32,u64->u64` | `u64_hash_vs_32bit` | [u64_hash_vs_32bit] return: vi-natives declares 32-bit `int` but x64 stub writes full 64-bit `u64` (u64 (raw 64-bit mov [ret], rax)) |
| `0x439346CDFF90167A` | `0x04BC64B0` | `PED::_ADD_PED_STAY_OUT_AREA` | `rage.tools exe-behaviour-medium` | `(Ped p0, int p1) -> int` | `h,i32->u64` | `const_return` | [const_return] Calls impl 0x144BEF7A0 then discards return and writes hardcoded constant `0` to `[ctx+8]` (upstream declares `int`). |
| `0x84CC840F164E97AD` | `0x04BC6530` | `PED::_ADD_PED_STAY_OUT_VOLUME` | `rage.tools listing-guess` | `(Ped p0, Volume p1) -> int` | `h,i32->u64` | `const_return` | [const_return] Calls impl 0x145B6C7B0 then discards return and writes hardcoded constant `0` to `[ctx+8]` (upstream declares `int`). |
| `0xA9B6118CA4C44E16` | `0x04BC6630` | `PED::_ADD_POPULATION_BLOCKING_AREA` | `rage.tools estimate low` | `(Any p0, Any p1, Any p2, Any p3, Any p4, Any p5, Any p6, Any p7) -> int` | `u64,u64,u64,u64,u64,u64,u64,u64->i32` | `avx2_struct_by_value` | [avx2_struct_by_value] Copies struct by value via AVX2 `vmovups ymm` (2 YMM loads spanning +0x0..+0x40, 8 cells) before calling `0x144BEF750`. |
| `0x8E9AFE80626AEE27` | `0x04BF10B0` | `PED::_ADD_STREAMED_VEHICLE_ENTRY_REQUEST_FOR_PED` | `rage.tools iter2-medium` | `(Ped p0, Hash p1, Vehicle p2, int p3, int p4, Any p5) -> BOOL` | `h,u32,h,i32,i32,i32->b` | `any_concrete_type_upgrade` | [any_concrete_type_upgrade] p5@+0x38: Any -> i32/u32 |
| `0x6598E15722018E76` | `0x04BC6CB0` | `PED::_ARE_PED_TARGET_ACTION_DISABLE_FLAGS_SET` | `rage.tools exe-behaviour-medium` | `(Ped p0, Any p1) -> BOOL` | `h,u64->b` | `any_concrete_type_upgrade` | [any_concrete_type_upgrade] p1@+0x10: Any -> u64 |
| `0x886750AC410F0141` | `0x04BC7340` | `PED::_CAN_PED_PICK_UP_ITEM` | `rage.tools exe-ghidra-consensus` | `(Ped p0, Any item) -> BOOL` | `h,u64->b` | `any_concrete_type_upgrade` | [any_concrete_type_upgrade] item@+0x10: Any -> u64 |
| `0x86791FDDB8F1D6FA` | `0x04BC7530` | `PED::_CHANGE_PED_DEFERRED_VALUE` | `rage.tools exe-ghidra-consensus-3` | `(Ped p0, Any value, BOOL p2) -> void` | `h,u64,b->` | `any_concrete_type_upgrade` | [any_concrete_type_upgrade] value@+0x10: Any -> u64 |
| `0x1A24ECD6B3C636A5` | `0x0445CA30` | `PED::_CLEAR_GENERATED_SCENARIOS_IN_VOLUME` | `rage.tools iter1-medium` | `(Volume p0, BOOL p1, int p2) -> int` | `i32,b,i32->i32` | `skipped_internal_slot` | [skipped_internal_slot] Middle parameter slot(s) unread/skipped by 1.0.2.1 x64 stub: p1(BOOL)@+0x8. |
| `0x9DE5C2D4763927E9` | `0x04BC7FB0` | `PED::_CLEAR_PED_MELEE_ACTION_DISABLE_FLAGS` | `rage.tools exe-behaviour-medium` | `(Ped p0, Any p1) -> void` | `h,u64->` | `any_concrete_type_upgrade` | [any_concrete_type_upgrade] p1@+0x10: Any -> u64 |
| `0x0C6A7F2CD96BA89A` | `0x04BC8510` | `PED::_CLEAR_PED_TARGET_ACTION_DISABLE_MULTIPLE_FLAGS` | `rage.tools exe-ghidra-medium` | `(Ped p0, Any p1) -> void` | `h,u64->` | `any_concrete_type_upgrade` | [any_concrete_type_upgrade] p1@+0x10: Any -> u64 |
| `0x8028290CFD9E5C58` | `0x04BC8A50` | `PED::_CLONE_PED_ASYNC` | `rage.tools iter1-medium` | `(Ped p0, BOOL p1, BOOL p2, Any p3, BOOL p4, Any cancelToken, int typeHandle) -> Any` | `h,b,b,u64,b,u64,i32->u64` | `skipped_internal_slot`, `any_concrete_type_upgrade` | [skipped_internal_slot] Middle parameter slot(s) unread/skipped by 1.0.2.1 x64 stub: p3(Any)@+0x20. [any_concrete_type_upgrade] cancelToken@+0x30: Any -> u64; return: Any -> u64 (u64 (raw 64-bit mov [ret], rax)) |
| `0xC66E5C39D8F38065` | `0x04BF31A0` | `PED::_CREATE_ASYNC_PED_INSIDE_VEHICLE` | `rage.tools exe-behaviour-medium` | `(Vehicle p0, int p1, int p2, BOOL p3, BOOL p4, BOOL p5, Any p6, int p7) -> Any` | `h,i32,i32,b,b,b,u64,i32->u64` | `any_concrete_type_upgrade` | [any_concrete_type_upgrade] p6@+0x38: Any -> u64; return: Any -> u64 (u64 (raw 64-bit mov [ret], rax)) |
| `0x2871A7B6560A108E` | `0x04BC8E80` | `PED::_CREATE_PED_POPULATION_SET` | `rage.tools exe-ghidra-consensus-3` | `(Hash populationSet, Vector3 coords, float heading, BOOL p3, BOOL p4, BOOL p5, Any models, BOOL p7, float rotation, Any cancelToken, int typeHandle) -> Any` | `u32,v3,f32,b,b,b,u64,b,v2,u64,i32->u64` | `any_concrete_type_upgrade`, `param_type_mismatch` | [any_concrete_type_upgrade] models@+0x38: Any -> u64; cancelToken@+0x50: Any -> u64; return: Any -> u64 (u64 (raw 64-bit mov [ret], rax)) [param_type_mismatch] rotation@+0x48: vi-natives `float` vs x64 packed 64-bit `Vector2` (`vmovsd xmm0, qword ptr [rax + 0x48]` + `vshufps`) |
| `0xCF902F3C2A90438D` | `0x04BC8F60` | `PED::_CREATE_PED_VARIANT` | `rage.tools iter1-medium` | `(Hash p0, Vector3 p1, float p2, BOOL p3, BOOL p4, BOOL p5, Any p6, BOOL p7, float p8, Any p9, int p10) -> Any` | `u32,v3,f32,b,b,b,u64,b,v2,u64,i32->u64` | `any_concrete_type_upgrade`, `param_type_mismatch` | [any_concrete_type_upgrade] p6@+0x38: Any -> u64; p9@+0x50: Any -> u64; return: Any -> u64 (u64 (raw 64-bit mov [ret], rax)) [param_type_mismatch] p8@+0x48: vi-natives `float` vs x64 packed 64-bit `Vector2` (`vmovsd xmm0, qword ptr [rax + 0x48]` + `vshufps`) |
| `0x0565F19B487129C6` | `0x04BC9040` | `PED::_CREATE_PED_WITH_FLAGS` | `rage.tools iter1-medium` | `(Hash model, Vector3 coords, float heading, BOOL isNetwork, BOOL bScriptHostPed, BOOL p5, Any models, BOOL p7, float rotation, Any cancelToken, int typeHandle) -> Any` | `u32,v3,f32,b,b,b,u64,b,v2,u64,i32->u64` | `any_concrete_type_upgrade`, `param_type_mismatch` | [any_concrete_type_upgrade] models@+0x38: Any -> u64; cancelToken@+0x50: Any -> u64; return: Any -> u64 (u64 (raw 64-bit mov [ret], rax)) [param_type_mismatch] rotation@+0x48: vi-natives `float` vs x64 packed 64-bit `Vector2` (`vmovsd xmm0, qword ptr [rax + 0x48]` + `vshufps`) |
| `0x3E488E76D2A7A0E1` | `0x03CD1010` | `PED::_GET_COMBAT_GROUP_DEFINITION` | `rage.tools exe-behaviour-medium` | `(int p0, Any p1) -> BOOL` | `i32,u64->b` | `any_concrete_type_upgrade` | [any_concrete_type_upgrade] p1@+0x8: Any -> u64 |
| `0x21657BA953693A3B` | `0x03E85540` | `PED::_GET_EQUIPPED_ITEM_KIT_DATA_FOR_PED` | `verified-medium` | `(Ped ped) -> Any` | `h->u64` | `any_concrete_type_upgrade` | [any_concrete_type_upgrade] return: Any -> u64 (u64 (raw 64-bit mov [ret], rax)) |
| `0x80307B0A1C8EFD21` | `0x04BCC920` | `PED::_GET_PED_HAS_ANY_CARRIED_ENTITY` | `rage.tools exe-ghidra-medium` | `(Ped p0, BOOL p1, BOOL p2) -> BOOL` | `h,b,b->b` | `unused_trailing_params` | [unused_trailing_params] Trailing parameter slot(s) unread/ignored by 1.0.2.1 x64 stub: p2(BOOL)@+0x18. |
| `0xF70DA920004908BA` | `0x04BCD140` | `PED::_GET_PED_KNOWN_LOOT_TABLES` | `rage.tools iter2-medium` | `(Ped p0) -> Any` | `h->u64` | `any_concrete_type_upgrade` | [any_concrete_type_upgrade] return: Any -> u64 (u64 (raw 64-bit mov [ret], rax)) |
| `0x05EEB529A39B2789` | `0x04A85DC0` | `PED::_GET_SPORTS_PED_DATA` | `rage.tools exe-behaviour-medium` | `(Ped p0, Any p1) -> void` | `h,u64->` | `any_concrete_type_upgrade` | [any_concrete_type_upgrade] p1@+0x10: Any -> u64 |
| `0x4B0F7F64F0F68A14` | `0x04BCF950` | `PED::_IS_LANDING` | `rage.tools iter2-stub` | `(Ped p0) -> BOOL` | `h->u64` | `noop_stub`, `const_return` | [noop_stub] Pure NOOP stub in 1.0.2.1 (no implementation callee; profiler enter/exit only, resolves ped/entity handle via 0x14526E340 then discards it, unconditionally writes constant 0 to [ctx+8]). Upstream vi-natives confidence: `rage.tools iter2-stub`. [const_return] Writes hardcoded constant `0` to return slot `[ctx+8]` (upstream declares `BOOL`). |
| `0x0A8FE2EB4F79373F` | `0x04BCFFC0` | `PED::_IS_PED_COWERING` | `rage.tools listing-guess` | `(Ped p0) -> int` | `h->u64` | `noop_stub`, `const_return` | [noop_stub] Pure NOOP stub in 1.0.2.1 (no implementation callee; profiler enter/exit only, resolves ped/entity handle via 0x14526E340 then discards it, unconditionally writes constant 0 to [ctx+8]). Upstream vi-natives confidence: `rage.tools listing-guess`. [const_return] Writes hardcoded constant `0` to return slot `[ctx+8]` (upstream declares `int`). |
| `0xCB94482DD1E29278` | `0x044C1E60` | `PED::_REACT_TO_PED` | `rage.tools estimate low` | `(Ped p0, Ped p1, BOOL p2, BOOL p3) -> void` | `h,h,b,b->` | `skipped_internal_slot` | [skipped_internal_slot] Middle parameter slot(s) unread/skipped by 1.0.2.1 x64 stub: p2(BOOL)@+0x20. |
| `0x30F42CC01F24E325` | `0x04BD3EA0` | `PED::_REMOVE_FROM_PED_BLACKBOARD_KEY_LISTENERS` | `rage.tools estimate low` | `(Ped p0, int p1) -> void` | `h,u64->` | `u64_hash_vs_32bit` | [u64_hash_vs_32bit] p1@+0x10: vi-natives declares 32-bit `int` but stub reads 64-bit `q64` (`mov rdx, qword ptr [rax + 0x10]`) |
| `0x06CF752F2E7B4B9C` | `0x04BF8120` | `PED::_REQUEST_PED_TIMED_STATE` | `rage.tools exe-ghidra-consensus-3` | `(Ped p0, Hash state_hash, int duration) -> void` | `h,u64,i32->` | `u64_hash_vs_32bit` | [u64_hash_vs_32bit] state_hash@+0x10: vi-natives declares 32-bit `Hash` but stub reads full 64-bit `q64` (`mov rcx, qword ptr [rax + 0x10]`) |
| `0x72E02A6409A77DFF` | `0x04BD7310` | `PED::_SET_INTENSITY_OF_PED_REACTION` | `rage.tools iter2-stub` | `(Ped p0, float p1) -> void` | `h,f32->` | `noop_stub` | [noop_stub] Pure NOOP stub in 1.0.2.1 (no implementation callee; profiler enter/exit only, resolves ped/entity handle via 0x14526E340 then discards it). Upstream vi-natives confidence: `rage.tools iter2-stub`. |
| `0xA65DE3A60F3447F0` | `0x04BD7D80` | `PED::_SET_PED_BLACKBOARD_TIMER` | `rage.tools exe-behaviour-medium` | `(Ped p0, int p1, int p2, BOOL p3) -> void` | `h,i32,i32,b->` | `unused_trailing_params` | [unused_trailing_params] Trailing parameter slot(s) unread/ignored by 1.0.2.1 x64 stub: p3(BOOL)@+0x20. |
| `0x62B93B18D3732493` | `0x044C3990` | `PED::_SET_PED_ITEM_INTERACTION_OVERRIDE` | `rage.tools iter1-medium` | `(Ped p0, Any p1, BOOL p2, BOOL p3) -> void` | `h,u64,b,b->` | `any_concrete_type_upgrade` | [any_concrete_type_upgrade] p1@+0x10: Any -> u64 |
| `0x4370DDF79A0D1F61` | `0x04BD9BC0` | `PED::_SET_PED_MELEE_ACTION_DISABLE_MASK` | `rage.tools exe-ghidra-medium` | `(Ped p0, Any p1) -> void` | `h,u64->` | `any_concrete_type_upgrade` | [any_concrete_type_upgrade] p1@+0x10: Any -> u64 |
| `0xD97D0242193AB931` | `0x04BD9CA0` | `PED::_SET_PED_MELEE_ATTACK_TIMER` | `rage.tools exe-ghidra-consensus` | `(Ped p0, float timeRange, Hash attackType) -> void` | `h,v2,u32->` | `param_type_mismatch` | [param_type_mismatch] timeRange@+0x10: vi-natives `float` vs x64 packed 64-bit `Vector2` (`vmovsd xmm0, qword ptr [rax + 0x10]` + `vshufps`) |
| `0x75691FE93672D757` | `0x04BDA880` | `PED::_SET_PED_TARGET_ACTION_DISABLE_MASK` | `rage.tools exe-ghidra-medium` | `(Ped p0, Any p1) -> void` | `h,u64->` | `any_concrete_type_upgrade` | [any_concrete_type_upgrade] p1@+0x10: Any -> u64 |
| `0xC8DA141170B917D8` | `0x04BDBB90` | `PED::_SET_TEMPORARY_POP_CONTROL_SPHERE` | `rage.tools iter1-medium` | `(Vector3 p0, float p1, float p2) -> void` | `v3,f32,f32->` | `unused_trailing_params` | [unused_trailing_params] Trailing parameter slot(s) unread/ignored by 1.0.2.1 x64 stub: p2(float)@+0x18. |
| `0x04C3BBD9F967B74C` | `0x03C06BC0` | `ENTITY::CREATE_MODEL_HIDE` | `corroborated` | `(Vector3 p0, float p1, Hash p2, BOOL p3, BOOL p4) -> void` | `v3,f32,u64,b,b->` | `u64_hash_vs_32bit` | [u64_hash_vs_32bit] p2@+0x18: vi-natives declares 32-bit `Hash` but stub reads full 64-bit `q64` (`mov r8, qword ptr [rax + 0x18]`) |
| `0x65554E822EC9F6F5` | `0x03C06B50` | `ENTITY::CREATE_MODEL_HIDE_EXCLUDING_SCRIPT_OBJECTS` | `corroborated` | `(Vector3 p0, float p1, Hash p2, BOOL p3) -> void` | `v3,f32,u64,b->` | `u64_hash_vs_32bit` | [u64_hash_vs_32bit] p2@+0x18: vi-natives declares 32-bit `Hash` but stub reads full 64-bit `q64` (`mov r8, qword ptr [rax + 0x18]`) |
| `0xDF490A53EF4DDE7C` | `0x03C06C30` | `ENTITY::CREATE_MODEL_SWAP` | `corroborated` | `(Vector3 p0, float p1, Hash p2, Hash p3, BOOL p4) -> void` | `v3,f32,u64,u64,b->` | `u64_hash_vs_32bit` | [u64_hash_vs_32bit] p2@+0x18: vi-natives declares 32-bit `Hash` but stub reads full 64-bit `q64` (`mov r8, qword ptr [rax + 0x18]`); p3@+0x20: vi-natives declares 32-bit `Hash` but stub reads full 64-bit `q64` (`mov r9, qword ptr [rax + 0x20]`) |
| `0x92E8F3C3EA28A89F` | `0x03C0A3E0` | `ENTITY::GET_ENTITY_MAX_HEALTH` | `verified-high` | `(Entity p0, BOOL p1) -> int` | `h,b->i32` | `unused_trailing_params` | [unused_trailing_params] Trailing parameter slot(s) unread/ignored by 1.0.2.1 x64 stub: p1(BOOL)@+0x10. |
| `0xD6BD37C27B33065E` | `0x03C0B950` | `ENTITY::GET_MATCHING_ENTITIES` | `corroborated` | `(Volume p0, ItemSet p1, int p2, int p3, Hash p4, const char* p5) -> int` | `i32,i32,i32,i32,u64,u64->i32` | `u64_hash_vs_32bit` | [u64_hash_vs_32bit] p4@+0x20: vi-natives declares 32-bit `Hash` but stub reads full 64-bit `q64` (`mov r11, qword ptr [rax + 0x20]`) |
| `0x21468974D51C1437` | `0x03C0E610` | `ENTITY::IS_ENTITY_TOUCHING_MODEL` | `corroborated` | `(Entity p0, Hash p1) -> BOOL` | `h,u64->b` | `u64_hash_vs_32bit` | [u64_hash_vs_32bit] p1@+0x10: vi-natives declares 32-bit `Hash` but stub reads full 64-bit `q64` (`mov rdx, qword ptr [rax + 0x10]`) |
| `0x75B661AD90CF97DA` | `0x03C0FA70` | `ENTITY::PIN_CLOSEST_MAP_ENTITY` | `corroborated` | `(Hash p0, Vector3 p1, int p2) -> int` | `u64,v3,i32->i32` | `u64_hash_vs_32bit` | [u64_hash_vs_32bit] p0@+0x0: vi-natives declares 32-bit `Hash` but stub reads full 64-bit `q64` (`mov rcx, qword ptr [rax]`) |
| `0x8909DEC5C0C7567A` | `0x03C11140` | `ENTITY::REMOVE_MODEL_HIDE` | `corroborated` | `(Vector3 p0, float p1, Hash p2, BOOL p3) -> void` | `v3,f32,u64,b->` | `u64_hash_vs_32bit` | [u64_hash_vs_32bit] p2@+0x18: vi-natives declares 32-bit `Hash` but stub reads full 64-bit `q64` (`mov r8, qword ptr [rax + 0x18]`) |
| `0x5EB347E87DB1E3D9` | `0x03C111B0` | `ENTITY::REMOVE_MODEL_SWAP` | `corroborated` | `(Vector3 p0, float p1, Hash p2, Hash p3, BOOL p4) -> void` | `v3,f32,u64,u64,b->` | `u64_hash_vs_32bit` | [u64_hash_vs_32bit] p2@+0x18: vi-natives declares 32-bit `Hash` but stub reads full 64-bit `q64` (`mov r8, qword ptr [rax + 0x18]`); p3@+0x20: vi-natives declares 32-bit `Hash` but stub reads full 64-bit `q64` (`mov r9, qword ptr [rax + 0x20]`) |
| `0xBEA94C66007C50AC` | `0x03C133D0` | `ENTITY::SET_ENTITY_CAN_ONLY_BE_DAMAGED_BY_SCRIPT_PARTICIPANTS` | `rage.tools exe-behaviour+list-medium` | `(Entity p0, BOOL p1) -> void` | `h,b->` | `noop_stub` | [noop_stub] Pure NOOP stub in 1.0.2.1 (no implementation callee; profiler enter/exit only). Upstream vi-natives confidence: `rage.tools exe-behaviour+list-medium`. |
| `0x6C00D67ECAB9054D` | `0x03C18650` | `ENTITY::WOULD_ENTITY_BE_OCCLUDED` | `corroborated` | `(Hash p0, Vector3 p1, BOOL p2) -> BOOL` | `u64,v3,b->b` | `unused_trailing_params`, `u64_hash_vs_32bit` | [unused_trailing_params] Trailing parameter slot(s) unread/ignored by 1.0.2.1 x64 stub: p2(BOOL)@+0x18. [u64_hash_vs_32bit] p0@+0x0: vi-natives declares 32-bit `Hash` but stub reads full 64-bit `q64` (`mov rcx, qword ptr [rax]`) |
| `0x8800EF23D36DDD49` | `0x04A7E270` | `ENTITY::_ADD_ENTITY_CLEANUP_HANDLE` | `rage.tools iter2-stub` | `(Any p0) -> void` | `u64->` | `noop_stub` | [noop_stub] Pure NOOP stub in 1.0.2.1 (no implementation callee; profiler enter/exit only). Upstream vi-natives confidence: `rage.tools iter2-stub`. |
| `0x19ABD85B91CEBB7D` | `0x03C08B10` | `ENTITY::_GET_ALL_ENTITIES_WITH_TAG` | `rage.tools exe-behaviour-medium` | `(int p0, Any p1, int p2, Any* p3) -> Any` | `i32,u64,i32,u64->u64` | `any_concrete_type_upgrade` | [any_concrete_type_upgrade] p1@+0x8: Any -> u64; return: Any -> u64 (u64 (raw 64-bit mov [ret], rax)) |
| `0x69BBC28AFCC0AD86` | `0x03C08E50` | `ENTITY::_GET_CARRIABLE_ENTITY_LIST_FROM_PED` | `rage.tools exe-behaviour-medium` | `(Entity p0, int p1, Hash p2) -> Any` | `h,i32,u32->u64` | `any_concrete_type_upgrade` | [any_concrete_type_upgrade] return: Any -> u64 (u64 (raw 64-bit mov [ret], rax)) |
| `0x87A9219D7F7F889B` | `0x03C09BC0` | `ENTITY::_GET_ENTITY_CARRYING_FLAG` | `rage.tools listing-guess` | `(Entity p0, int p1) -> BOOL` | `h,u64->b` | `u64_hash_vs_32bit` | [u64_hash_vs_32bit] p1@+0x10: vi-natives declares 32-bit `int` but stub reads 64-bit `q64` (`mov rdx, qword ptr [rax + 0x10]`) |
| `0x06E02A93249AE9DD` | `0x03C0A1E0` | `ENTITY::_GET_ENTITY_ITEM_HAS_FLAGS` | `rage.tools exe-ghidra-medium` | `(Entity p0, Any flags) -> BOOL` | `h,u64->b` | `any_concrete_type_upgrade` | [any_concrete_type_upgrade] flags@+0x10: Any -> u64 |
| `0xF264E6DA6193AEFB` | `0x03C0B8C0` | `ENTITY::_GET_MATCHING_ENTITIES_IN_SCRIPT_AREA` | `rage.tools exe-ghidra-adjudicated` | `(int scriptArea, ItemSet itemset, int entityType, int flags, Any p4, const char* decorator) -> int` | `i32,i32,i32,i32,u64,u64->i32` | `any_concrete_type_upgrade` | [any_concrete_type_upgrade] p4@+0x20: Any -> u64 |
| `0x4CE7928F8528FBC5` | `0x04C13CC0` | `ENTITY::_GET_STORED_ENTITIES_OF_ENTITY` | `rage.tools iter2-medium` | `(Entity p0) -> Any` | `h->u64` | `any_concrete_type_upgrade` | [any_concrete_type_upgrade] return: Any -> u64 (u64 (raw 64-bit mov [ret], rax)) |
| `0x47923DFE602C8727` | `0x04BD3480` | `ENTITY::_PERSISTENCE_ADD_ENTITY` | `rage.tools estimate low` | `(Entity p0, Any p1) -> BOOL` | `h,u64->b` | `unused_trailing_params` | [unused_trailing_params] Trailing parameter slot(s) unread/ignored by 1.0.2.1 x64 stub: p1(Any)@+0x10. |
| `0x51ABEE187023A594` | `0x03C10310` | `ENTITY::_REGISTER_ENTITY_EVENT_HANDLER` | `rage.tools exe-behaviour-medium` | `(Entity p0, int p1, Any p2) -> Entity` | `h,i32,u64->h` | `any_concrete_type_upgrade` | [any_concrete_type_upgrade] p2@+0x18: Any -> u64 (gc_ptr/ref) |
| `0x47AD80BB81FD40B6` | `0x03C10210` | `ENTITY::_REGISTER_ENTITY_EVENT_HANDLER_DEFERRED` | `rage.tools iter2-medium` | `(Entity p0, Hash p1, Any p2) -> Entity` | `h,u32,u64->h` | `any_concrete_type_upgrade` | [any_concrete_type_upgrade] p2@+0x18: Any -> u64 (gc_ptr/ref) |
| `0x3FB8B0D662E10230` | `0x03C10410` | `ENTITY::_REGISTER_ENTITY_VISUAL_STATE_MODEL` | `rage.tools estimate low` | `(Hash p0) -> void` | `u64->` | `u64_hash_vs_32bit` | [u64_hash_vs_32bit] p0@+0x0: vi-natives declares 32-bit `Hash` but stub reads full 64-bit `q64` (`mov rcx, qword ptr [rax]`) |
| `0xF6EC0E721D91F1EA` | `0x03C10580` | `ENTITY::_REGISTER_INTERACTION_CALLBACK` | `rage.tools exe-ghidra-consensus` | `(Entity p0, Any callback) -> BOOL` | `h,u64->b` | `any_concrete_type_upgrade` | [any_concrete_type_upgrade] callback@+0x10: Any -> u64 (gc_ptr/ref) |
| `0xF73E2ACAF9E7A743` | `0x03C10760` | `ENTITY::_REGISTER_SCRIPT_ENTITY_EVENT_HANDLER` | `rage.tools iter2-medium` | `(Entity p0, Any p1, Hash p2) -> Entity` | `h,u64,u32->h` | `any_concrete_type_upgrade` | [any_concrete_type_upgrade] p1@+0x10: Any -> u64 |
| `0x4EEB383E9AF1CFD9` | `0x03C11090` | `ENTITY::_REMOVE_MAP_ENTITY_EXTENSION` | `rage.tools iter1-medium` | `(Any p0) -> void` | `u64->` | `any_concrete_type_upgrade` | [any_concrete_type_upgrade] p0@+0x0: Any -> u64 |
| `0x8C2E59018695AB61` | `0x03C11320` | `ENTITY::_REMOVE_PARTICLE_FX_FROM_OWNED_ENTITY` | `rage.tools estimate low` | `(Entity p0, int p1, BOOL p2) -> int` | `h,i32,b->u64` | `const_return` | [const_return] Calls impl 0x143C29730 then discards return and writes hardcoded constant `0` to `[ctx+8]` (upstream declares `int`). |
| `0xD03378EF82AED379` | `0x03C12250` | `ENTITY::_SET_ALL_ENTITY_CARRYING_FLAGS` | `rage.tools exe-ghidra-adjudicated` | `(Entity p0, Any flags) -> void` | `h,u64->` | `any_concrete_type_upgrade` | [any_concrete_type_upgrade] flags@+0x10: Any -> u64 |
| `0x58B21C715DBFC527` | `0x03C122B0` | `ENTITY::_SET_ALL_ENTITY_INTERACTION_FLAGS` | `rage.tools exe-ghidra-consensus-3` | `(Entity p0, Any flags) -> void` | `h,u64->` | `any_concrete_type_upgrade` | [any_concrete_type_upgrade] flags@+0x10: Any -> u64 |
| `0x30B8EEA2E700CEEF` | `0x03C13410` | `ENTITY::_SET_ENTITY_CARRYING_FLAG` | `rage.tools listing-guess` | `(Entity p0, int p1, BOOL p2) -> void` | `h,u64,b->` | `u64_hash_vs_32bit` | [u64_hash_vs_32bit] p1@+0x10: vi-natives declares 32-bit `int` but stub reads 64-bit `q64` (`mov rdx, qword ptr [rax + 0x10]`) |
| `0x26EA3D1B72750F90` | `0x04C16C20` | `ENTITY::_SET_ENTITY_GHOSTED_FOR_TEAM` | `rage.tools iter2-stub` | `(Entity p0, int p1, int p2, BOOL p3) -> void` | `h,i32,i32,b->` | `noop_stub` | [noop_stub] Pure NOOP stub in 1.0.2.1 (no implementation callee; profiler enter/exit only). Upstream vi-natives confidence: `rage.tools iter2-stub`. |
| `0xD2E2C85DC0E3A3EA` | `0x03C13F90` | `ENTITY::_SET_ENTITY_INTERACTION_FLAGS` | `rage.tools exe-ghidra-consensus` | `(Entity p0, Any flags, BOOL toggle) -> void` | `h,u64,b->` | `any_concrete_type_upgrade` | [any_concrete_type_upgrade] flags@+0x10: Any -> u64 |
| `0xEE259D14CBC7301B` | `0x03C14490` | `ENTITY::_SET_ENTITY_KINEMATIC_TARGET` | `rage.tools exe-ghidra-consensus-3` | `(Entity p0, Vector3 coords, float qx, float qy, float qz, float qw, int flags) -> void` | `h,v3,f32,f32,f32,f32,f32->` | `param_type_mismatch` | [param_type_mismatch] flags@+0x40: vi-natives `int` vs x64 `f32` (`vmovss xmm0, dword ptr [rax + 0x40]`) |
| `0x0E710EB3F36CCAC4` | `0x03C14A40` | `ENTITY::_SET_ENTITY_OWNER` | `rage.tools exe-behaviour-medium` | `(Entity p0, Any p1) -> void` | `h,u64->` | `any_concrete_type_upgrade` | [any_concrete_type_upgrade] p1@+0x10: Any -> u64 |
| `0x1490BD4CB4A1F498` | `0x03C14BC0` | `ENTITY::_SET_ENTITY_RENDER_TARGETS` | `rage.tools iter2-medium` | `(Entity p0, Any* p1, Any* p2, Any* p3, Any* p4, int p5, BOOL p6, BOOL p7) -> void` | `h,u64,u64,u64,u64,i32,b,b->` | `skipped_internal_slot` | [skipped_internal_slot] Middle parameter slot(s) unread/skipped by 1.0.2.1 x64 stub: p2(Any*)@+0x18. |
| `0x2182A6CDBAE7E971` | `0x03C16670` | `ENTITY::_SET_TRACKABLE_MAP_ENTITY_GROUP_ENABLED` | `rage.tools estimate low` | `(Any p0, BOOL p1) -> void` | `u64,b->` | `any_concrete_type_upgrade` | [any_concrete_type_upgrade] p0@+0x0: Any -> u64 |
| `0xC98DB4FF5D1D01DF` | `0x03C18410` | `ENTITY::_UPDATE_VISUAL_STATE_ON_ENTITY` | `rage.tools estimate low` | `(Entity p0, Hash p1, BOOL p2) -> void` | `h,u64,b->` | `u64_hash_vs_32bit` | [u64_hash_vs_32bit] p1@+0x10: vi-natives declares 32-bit `Hash` but stub reads full 64-bit `q64` (`mov rsi, qword ptr [rax + 0x10]`) |
| `0x2A060376D68F6D60` | `0x044FE3D0` | `PLAYER::DISABLE_PLAYER_FIRING` | `corroborated` | `(Any p0, BOOL p1) -> void` | `u64,b->` | `unused_trailing_params` | [unused_trailing_params] Trailing parameter slot(s) unread/ignored by 1.0.2.1 x64 stub: p0(Any)@+0x0, p1(BOOL)@+0x8. |
| `0x895CEAF912BFC7FF` | `0x044FCDC0` | `PLAYER::SET_PLAYER_MODEL` | `corroborated` | `(int p0, Hash p1, BOOL p2) -> void` | `i32,u64,b->` | `u64_hash_vs_32bit` | [u64_hash_vs_32bit] p1@+0x8: vi-natives declares 32-bit `Hash` but stub reads full 64-bit `q64` (`mov rdx, qword ptr [rax + 8]`) |
| `0xA12259A42077DD3A` | `0x04509330` | `PLAYER::START_PLAYER_TELEPORT` | `corroborated` | `(int p0, Vector3 p1, float p2, BOOL p3, BOOL p4, BOOL p5, BOOL p6, BOOL p7, BOOL p8) -> void` | `i32,v3,f32,b,b,b,b,b,b->` | `unused_trailing_params` | [unused_trailing_params] Trailing parameter slot(s) unread/ignored by 1.0.2.1 x64 stub: p8(BOOL)@+0x48. |
| `0x8D34043E3C6231B9` | `0x0450AC70` | `PLAYER::UPDATE_PLAYER_TELEPORT` | `corroborated` | `(int p0, BOOL p1) -> BOOL` | `i32,b->b` | `unused_trailing_params` | [unused_trailing_params] Trailing parameter slot(s) unread/ignored by 1.0.2.1 x64 stub: p1(BOOL)@+0x8. |
| `0x029900C58121D059` | `0x044FBED0` | `PLAYER::_ADD_INTERACTION_ENTITY_MODEL` | `rage.tools exe-ghidra-consensus-3` | `(Any model) -> void` | `u64->` | `any_concrete_type_upgrade` | [any_concrete_type_upgrade] model@+0x0: Any -> u64 |
| `0xB18B4F1089F9F7DD` | `0x044FC270` | `PLAYER::_ADD_PLAYER_DISCOVERABLE_SUPPRESSION` | `rage.tools iter1-high` | `(int player, Any key, int value) -> void` | `i32,u64,i32->` | `any_concrete_type_upgrade` | [any_concrete_type_upgrade] key@+0x8: Any -> u64 |
| `0xB7A6FCE3C95BF442` | `0x044FDD70` | `PLAYER::_ADD_PLAYER_INTERACTIVE_FOCUS_AREA_AT_COORDS` | `rage.tools exe-ghidra-medium` | `(int player, Vector3 coords, Hash preset, Any area, Any* params, Vector3 offset, Entity p6, int flags, float heading) -> void` | `i32,v3,u32,u64,u64,v3,h,i32,f32->` | `any_concrete_type_upgrade` | [any_concrete_type_upgrade] area@+0x20: Any -> u64 (gc_ptr/ref) |
| `0x1F402CF6851761F3` | `0x044FDA50` | `PLAYER::_ADD_PLAYER_INTERACTIVE_FOCUS_PRESET_AT_COORDS` | `rage.tools exe-behaviour-medium` | `(int p0, Vector3 p1, Hash p2, Any p3, Any* p4, Vector3 p5, Entity p6, int p7, float p8) -> void` | `i32,v3,u32,u64,u64,v3,h,i32,f32->` | `any_concrete_type_upgrade` | [any_concrete_type_upgrade] p3@+0x20: Any -> u64 (gc_ptr/ref) |
| `0x1C4C804DE367770C` | `0x044FDBD0` | `PLAYER::_ADD_PLAYER_INTERACTIVE_FOCUS_PRESET_ON_ENTITY` | `rage.tools exe-ghidra-medium` | `(int p0, Entity p1, Hash p2, Any p3, Any* p4, BOOL p5, Vector3 p6, Entity p7, int p8, float p9, Vector3 p10) -> void` | `i32,h,u32,u64,u64,b,v3,h,i32,f32,v3->` | `any_concrete_type_upgrade` | [any_concrete_type_upgrade] p3@+0x20: Any -> u64 (gc_ptr/ref) |
| `0xF7C6A5E3507AB2AC` | `0x044FC220` | `PLAYER::_ADD_TO_PLAYER_ALT_LIST` | `rage.tools exe-ghidra-consensus` | `(int player, Any key, int value) -> void` | `i32,u64,i32->` | `any_concrete_type_upgrade` | [any_concrete_type_upgrade] key@+0x8: Any -> u64 |
| `0xB15D6906AA057EBD` | `0x044FC340` | `PLAYER::_ALTER_PLAYER_ACTION_CLEAR_ALL_FLAGS` | `rage.tools iter2-medium` | `(Hash p0, Entity p1, Any p2, Vector3 p3) -> void` | `u64,u64,u64,u64,u64,u64->` | `avx2_struct_by_value` | [avx2_struct_by_value] Copies struct by value via AVX2 `vmovups ymm` (2 YMM loads spanning +0x0..+0x30, 6 cells) before calling `0x14451CCC0`. |
| `0xAE27153E35C785F7` | `0x044FC3A0` | `PLAYER::_ALTER_PLAYER_ACTION_CLEAR_ALL_OVERRIDES` | `rage.tools iter2-medium` | `(Hash p0, Entity p1, Any p2, Vector3 p3) -> void` | `u64,u64,u64,u64,u64,u64->` | `avx2_struct_by_value` | [avx2_struct_by_value] Copies struct by value via AVX2 `vmovups ymm` (2 YMM loads spanning +0x0..+0x30, 6 cells) before calling `0x14451CC30`. |
| `0x00E281C3F67257A4` | `0x044FC400` | `PLAYER::_ALTER_PLAYER_ACTION_CLEAR_FLAG` | `rage.tools iter2-high` | `(Hash p0, Entity p1, Any p2, Vector3 p3, int p4) -> void` | `u64,u64,u64,u64,u64,u64,i32->` | `avx2_struct_by_value` | [avx2_struct_by_value] Copies struct by value via AVX2 `vmovups ymm` (2 YMM loads spanning +0x0..+0x30, 6 cells) before calling `0x14451CB90`. |
| `0x9CC36EC490BF8052` | `0x044FC470` | `PLAYER::_ALTER_PLAYER_ACTION_CLEAR_LABEL` | `rage.tools iter2-high` | `(Hash p0, Entity p1, Any p2, Vector3 p3) -> void` | `u64,u64,u64,u64,u64,u64->` | `avx2_struct_by_value` | [avx2_struct_by_value] Copies struct by value via AVX2 `vmovups ymm` (2 YMM loads spanning +0x0..+0x30, 6 cells) before calling `0x14451CB00`. |
| `0xBFA8DF38322848BE` | `0x044FC4D0` | `PLAYER::_ALTER_PLAYER_ACTION_CLEAR_LINKED_ENTITY` | `rage.tools iter2-high` | `(Hash p0, Entity p1, Any p2, Vector3 p3) -> void` | `u64,u64,u64,u64,u64,u64->` | `avx2_struct_by_value` | [avx2_struct_by_value] Copies struct by value via AVX2 `vmovups ymm` (2 YMM loads spanning +0x0..+0x30, 6 cells) before calling `0x14451CA70`. |
| `0x68F80E1C8592CDC2` | `0x044FC530` | `PLAYER::_ALTER_PLAYER_ACTION_SET_CONTEXT` | `rage.tools estimate low` | `(Hash p0, Entity p1, Any p2, Vector3 p3, int p4, int p5) -> void` | `u64,u64,u64,u64,u64,u64,u64,i32->` | `avx2_struct_by_value` | [avx2_struct_by_value] Copies struct by value via AVX2 `vmovups ymm` (2 YMM loads spanning +0x0..+0x30, 6 cells) before calling `0x14451C9B0`. |
| `0x1371DE4D38730410` | `0x044FC5B0` | `PLAYER::_ALTER_PLAYER_ACTION_SET_COORDS` | `rage.tools exe-ghidra-medium` | `(int p0, Any p1, Any p2, Any p3, Any p4, Any p5, Vector3 p6) -> void` | `u64,u64,u64,u64,u64,u64,v3->` | `avx2_struct_by_value` | [avx2_struct_by_value] Copies struct by value via AVX2 `vmovups ymm` (2 YMM loads spanning +0x0..+0x30, 6 cells) before calling `0x14451C950`. |
| `0x8E837F46F857E020` | `0x044FC620` | `PLAYER::_ALTER_PLAYER_ACTION_SET_FLAG` | `rage.tools exe-ghidra-medium` | `(Any p0, Any p1, int p2, Any p3, Any p4, Any p5, int p6, BOOL p7) -> void` | `u64,u64,u64,u64,u64,u64,i32,b->` | `avx2_struct_by_value` | [avx2_struct_by_value] Copies struct by value via AVX2 `vmovups ymm` (2 YMM loads spanning +0x0..+0x30, 6 cells) before calling `0x14451C8A0`. |
| `0xA752236B2DB6B400` | `0x044FC690` | `PLAYER::_ALTER_PLAYER_ACTION_SET_HELP_TEXT` | `rage.tools estimate low` | `(Hash p0, Entity p1, Any p2, Vector3 p3, Any p4) -> void` | `u64,u64,u64,u64,u64,u64,u64->` | `avx2_struct_by_value` | [avx2_struct_by_value] Copies struct by value via AVX2 `vmovups ymm` (2 YMM loads spanning +0x0..+0x30, 6 cells) before calling `0x14451C7C0`. |
| `0x4A38EC146ADCB8B0` | `0x044FC760` | `PLAYER::_ALTER_PLAYER_ACTION_SET_LABEL` | `rage.tools estimate low` | `(Hash p0, Entity p1, Any p2, Vector3 p3, Any p4) -> void` | `u64,u64,u64,u64,u64,u64,u64->` | `avx2_struct_by_value` | [avx2_struct_by_value] Copies struct by value via AVX2 `vmovups ymm` (2 YMM loads spanning +0x0..+0x30, 6 cells) before calling `0x14451C6E0`. |
| `0x88DEDACFB3A4908C` | `0x044FC830` | `PLAYER::_ALTER_PLAYER_ACTION_SET_LINKED_ENTITY` | `rage.tools iter2-medium` | `(Hash p0, Entity p1, Any p2, Vector3 p3, Vector3 p4, Entity p5, Vector3 p6, Any p7, Any p8) -> void` | `u64,u64,u64,u64,u64,u64,u64,u64,u64,u64,u64,u64,u64,u64->` | `avx2_struct_by_value` | [avx2_struct_by_value] Copies struct by value via AVX2 `vmovups ymm` (4 YMM loads spanning +0x0..+0x70, 14 cells) before calling `0x14451C2D0`. |
| `0xA0A1CFBB9A79C349` | `0x044FCE20` | `PLAYER::_CHANGE_PLAYER_PERSCHAR_ASYNC` | `rage.tools exe-behaviour-medium` | `(Hash p0, BOOL p1, BOOL p2, BOOL p3, Any p4, int p5) -> Any` | `u32,b,b,b,u64,i32->u64` | `any_concrete_type_upgrade` | [any_concrete_type_upgrade] p4@+0x20: Any -> u64; return: Any -> u64 (u64 (raw 64-bit mov [ret], rax)) |
| `0xDA2DD28D9463378A` | `0x03C09650` | `PLAYER::_GET_DISCOVERABLE_NAME_HASH_FOR_MODEL` | `rage.tools exe-behaviour-medium` | `(Any p0) -> int` | `u64->i32` | `any_concrete_type_upgrade` | [any_concrete_type_upgrade] p0@+0x0: Any -> u64 |
| `0x3531BD2E5850AD1F` | `0x044FFFD0` | `PLAYER::_GET_LOOK_DIRECTION` | `rage.tools estimate low` | `() -> Any` | `->v2` | `any_concrete_type_upgrade` | [any_concrete_type_upgrade] return: Any -> v2 (v2_packed (vmovsd qword -> [ctx+8])) |
| `0xA55825FFCF7E16EF` | `0x04500D40` | `PLAYER::_GET_PLAYER_FITNESS_SETTINGS` | `rage.tools estimate low` | `(Any* p0) -> Any` | `u64->u64` | `any_concrete_type_upgrade` | [any_concrete_type_upgrade] return: Any -> u64 (u64 (raw 64-bit mov [ret], rax)) |
| `0x27BFC989DE9F7B5B` | `0x04500D90` | `PLAYER::_GET_PLAYER_FITNESS_TABLE_ENTRY_BY_ID` | `rage.tools estimate low` | `(Hash p0, int p1, Any* p2) -> Any` | `u32,i32,u64->u64` | `any_concrete_type_upgrade` | [any_concrete_type_upgrade] return: Any -> u64 (u64 (raw 64-bit mov [ret], rax)) |
| `0x2F989D7004B07C3F` | `0x04500DF0` | `PLAYER::_GET_PLAYER_FITNESS_TABLE_ENTRY_BY_LEVELS` | `rage.tools estimate low` | `(Hash p0, int p1, int p2, Any* p3) -> Any` | `u32,i32,i32,u64->u64` | `any_concrete_type_upgrade` | [any_concrete_type_upgrade] return: Any -> u64 (u64 (raw 64-bit mov [ret], rax)) |
| `0xCE0179A02562841D` | `0x04501E70` | `PLAYER::_GET_STANDARD_NAME_HASH_FOR_PED_MODEL` | `rage.tools estimate low` | `(Hash p0, int p1, int p2) -> Hash` | `u64,i32,i32->i32` | `u64_hash_vs_32bit` | [u64_hash_vs_32bit] p0@+0x0: vi-natives declares 32-bit `Hash` but stub reads full 64-bit `q64` (`mov rcx, qword ptr [rax]`) |
| `0x2C9D74213EE6EBC6` | `0x04504AD0` | `PLAYER::_REGISTER_GENERIC_INTERACTIVE_FOCUS` | `rage.tools exe-ghidra-medium` | `(Any data) -> Hash` | `u64->u32` | `any_concrete_type_upgrade` | [any_concrete_type_upgrade] data@+0x0: Any -> u64 |
| `0xCE0D593AE3BF0383` | `0x04504B30` | `PLAYER::_REGISTER_GENERIC_MODEL_ACTIVE` | `rage.tools r1-stub` | `(Hash p0) -> void` | `u32->` | `noop_stub` | [noop_stub] Pure NOOP stub in 1.0.2.1 (no implementation callee; profiler enter/exit only). Upstream vi-natives confidence: `rage.tools r1-stub`. |
| `0xFFE8FBF09FF2555D` | `0x04504CB0` | `PLAYER::_REGISTER_INTERACTION_DISPLAY_TARGET` | `rage.tools estimate low` | `(Any p0, int p1) -> void` | `u64,i32->` | `skipped_internal_slot` | [skipped_internal_slot] Middle parameter slot(s) unread/skipped by 1.0.2.1 x64 stub: p0(Any)@+0x0. |
| `0xD3CF049D2B06083D` | `0x04504D60` | `PLAYER::_REGISTER_INTERACTION_GROUP_FROM_STRUCT` | `rage.tools exe-behaviour-medium` | `(Any p0, Any p1, Any p2, Any p3, Any p4, Any p5, Any p6, Any p7, Any p8, Any p9, Any p10, Any p11, Any p12, Any p13, Any p14, Any p15, Any p16, Any p17) -> int` | `u64,u64,u64,u64,u64,u64,u64,u64,u64,u64,u64,u64,u64,u64,u64,u64,u64,u64->i32` | `avx2_struct_by_value` | [avx2_struct_by_value] Copies 144-byte (18-cell) struct by value from `[ctx]` via `memcpy` (`0x145F40560`) into stack buffer before calling `0x1445141E0`. |
| `0x2B0F9CBA8D1367CD` | `0x04505020` | `PLAYER::_REGISTER_STANDALONE_INTERACTION_FROM_STRUCT` | `rage.tools exe-behaviour-medium` | `(Any p0, Any p1, Any p2, Any p3, Any* p4, Any p5, Any p6, Any p7, Any* p8, Any p9, Any p10, Any p11, Any p12, Any p13, Any p14, Any p15, Any* p16, Any p17, Any p18, Any p19, Any* p20, int p21) -> int` | `u64,u64,u64,u64,u64,u64,u64,u64,u64,u64,u64,u64,u64,u64,u64,u64,u64,u64,u64,u64,u64,i32->i32` | `avx2_struct_by_value` | [avx2_struct_by_value] Copies struct by value via AVX2 `vmovups ymm` (5 YMM loads spanning +0x0..+0xA0, 20 cells) before calling `0x144513AD0`. |
| `0x52BAA7CC38F38D5B` | `0x04505370` | `PLAYER::_RELAY_TRACKED_STATE_CHANGE` | `rage.tools iter2-stub` | `(int p0) -> void` | `i32->` | `noop_stub` | [noop_stub] Pure NOOP stub in 1.0.2.1 (no implementation callee; profiler enter/exit only). Upstream vi-natives confidence: `rage.tools iter2-stub`. |
| `0x9C50EA5369F459D8` | `0x04C162D0` | `PLAYER::_REMOVE_LOCAL_PLAYER_CONTROL_OVERRIDE` | `rage.tools exe-ghidra-consensus` | `(Player player) -> void` | `i32->` | `noop_stub` | [noop_stub] Pure NOOP stub in 1.0.2.1 (no implementation callee; profiler enter/exit only). Upstream vi-natives confidence: `rage.tools exe-ghidra-consensus`. |
| `0x985271180EE35A67` | `0x04505680` | `PLAYER::_REMOVE_PLAYER_DISCOVERABLE_OVERRIDE` | `rage.tools exe-ghidra-medium` | `(int player, Any key, int value) -> void` | `i32,u64,i32->` | `any_concrete_type_upgrade` | [any_concrete_type_upgrade] key@+0x8: Any -> u64 |
| `0xEEDC4C8A4BC07989` | `0x045056D0` | `PLAYER::_REMOVE_PLAYER_DISCOVERABLE_SUPPRESSION` | `rage.tools exe-ghidra-medium` | `(int player, Any key, int value) -> void` | `i32,u64,i32->` | `any_concrete_type_upgrade` | [any_concrete_type_upgrade] key@+0x8: Any -> u64 |
| `0xE41ABC868C0EEA17` | `0x045057D0` | `PLAYER::_REQUEST_INTERACTION_ENTITY_MODEL_RELEASE` | `rage.tools iter2-medium` | `(Hash p0) -> void` | `u64->` | `u64_hash_vs_32bit` | [u64_hash_vs_32bit] p0@+0x0: vi-natives declares 32-bit `Hash` but stub reads full 64-bit `q64` (`mov rcx, qword ptr [rax]`) |
| `0x6C70E4773327B89A` | `0x04C16E40` | `PLAYER::_SET_LOCAL_PLAYER_CONTROL_OVERRIDE` | `rage.tools exe-ghidra-consensus` | `(Player player, BOOL toggle) -> void` | `i32,b->` | `noop_stub` | [noop_stub] Pure NOOP stub in 1.0.2.1 (no implementation callee; profiler enter/exit only). Upstream vi-natives confidence: `rage.tools exe-ghidra-consensus`. |
| `0x1932244C80CF42D2` | `0x045071F0` | `PLAYER::_SET_PLAYER_ACTION_LABEL_FOR_HASH` | `rage.tools estimate low` | `(int p0, Any p1, Hash p2, int p3) -> void` | `i32,u64,u32,i32->` | `any_concrete_type_upgrade` | [any_concrete_type_upgrade] p1@+0x8: Any -> u64 (gc_ptr/ref) |
| `0x9D082B7562BFD308` | `0x045073F0` | `PLAYER::_SET_PLAYER_ACTION_POINT_CONTEXT_NAME` | `rage.tools estimate low` | `(int p0, Any p1) -> void` | `i32,u64->` | `any_concrete_type_upgrade` | [any_concrete_type_upgrade] p1@+0x8: Any -> u64 (gc_ptr/ref) |
| `0xDA932CAEE92F54FB` | `0x045077B0` | `PLAYER::_SET_PLAYER_ACTION_PROMPT_LABEL_TEXT` | `rage.tools exe-ghidra-medium` | `(int action, Any text) -> void` | `i32,u64->` | `any_concrete_type_upgrade` | [any_concrete_type_upgrade] text@+0x8: Any -> u64 (gc_ptr/ref) |
| `0xD27A4E61E75152D3` | `0x04507960` | `PLAYER::_SET_PLAYER_ACTION_PROMPT_PROFILE` | `rage.tools estimate low` | `(int p0, Any p1) -> void` | `i32,u64->` | `any_concrete_type_upgrade` | [any_concrete_type_upgrade] p1@+0x8: Any -> u64 |
| `0x6176263D9ADFEB38` | `0x04507B10` | `PLAYER::_SET_PLAYER_ACTION_TARGET_AT_COORDS` | `rage.tools exe-ghidra-medium` | `(Hash type, Vector3 coords, Any flags) -> void` | `u32,v3,u64->` | `any_concrete_type_upgrade` | [any_concrete_type_upgrade] flags@+0x18: Any -> u64 |
| `0x6462C1BE6BD5B700` | `0x04507B70` | `PLAYER::_SET_PLAYER_ACTION_TARGET_ENTITY` | `rage.tools exe-ghidra-medium` | `(Hash type, Entity p1, Any flags) -> void` | `u32,h,u64->` | `any_concrete_type_upgrade` | [any_concrete_type_upgrade] flags@+0x18: Any -> u64 |
| `0x5FA7F3EA1E9AB816` | `0x0450A540` | `PLAYER::_UNMARK_ACTIVE_MODEL` | `rage.tools estimate low` | `(Hash p0) -> void` | `u64->` | `u64_hash_vs_32bit` | [u64_hash_vs_32bit] p0@+0x0: vi-natives declares 32-bit `Hash` but stub reads full 64-bit `q64` (`mov rcx, qword ptr [rax]`) |

## MSVC `dumpbin /disasm /range:...` Spot-Check Verification (30 / 30 PASS)

Every top discrepancy (all 6 `param_type_mismatch`, 7 key `noop_stub`, all 3 non-NOOP `const_return`, 5 `u64_hash_vs_32bit`, 3 `avx2_struct_by_value`/`memcpy`, 3 `skipped_internal_slot`, and 3 `unused_trailing_params`/`v2` return highlights) was independently re-disassembled with MSVC `dumpbin.exe /NOLOGO /DISASM /RANGE:...` against `game_scarlett_master.exe` with **30/30 exact matches**:

| # | Status | Name | Hash | VA Range | Insns | Verified Sig | Categories |
| ---: | :---: | :--- | :--- | :--- | ---: | :--- | :--- |
| 1 | **PASS** | `ENTITY::_SET_ENTITY_KINEMATIC_TARGET` | `0xEE259D14CBC7301B` | `0x143C14490..0x143C1451C` | 35 | `h,v3,f32,f32,f32,f32,f32->` | `param_type_mismatch` |
| 2 | **PASS** | `PED::_CREATE_PED_WITH_FLAGS` | `0x0565F19B487129C6` | `0x144BC9040..0x144BC9117` | 58 | `u32,v3,f32,b,b,b,u64,b,v2,u64,i32->u64` | `any_concrete_type_upgrade`, `param_type_mismatch` |
| 3 | **PASS** | `PED::_CREATE_PED_VARIANT` | `0xCF902F3C2A90438D` | `0x144BC8F60..0x144BC9037` | 58 | `u32,v3,f32,b,b,b,u64,b,v2,u64,i32->u64` | `any_concrete_type_upgrade`, `param_type_mismatch` |
| 4 | **PASS** | `PED::_CREATE_PED_POPULATION_SET` | `0x2871A7B6560A108E` | `0x144BC8E80..0x144BC8F57` | 58 | `u32,v3,f32,b,b,b,u64,b,v2,u64,i32->u64` | `any_concrete_type_upgrade`, `param_type_mismatch` |
| 5 | **PASS** | `PED::_SET_PED_MELEE_ATTACK_TIMER` | `0xD97D0242193AB931` | `0x144BD9CA0..0x144BD9D0A` | 29 | `h,v2,u32->` | `param_type_mismatch` |
| 6 | **PASS** | `PED::IS_PED_USING_THIS_SCENARIO` | `0x4994306163ABFBE4` | `0x14445FD30..0x14445FDAF` | 36 | `h,h->b` | `param_type_mismatch` |
| 7 | **PASS** | `PED::IS_PED_AIMING_FROM_COVER` | `0x95CCFF1AC6674ED8` | `0x144BCFC10..0x144BCFC59` | 21 | `h->u64` | `noop_stub`, `const_return` |
| 8 | **PASS** | `PED::IS_PED_BEING_HOGTIED` | `0x72E5B1FD17513080` | `0x1444C0570..0x1444C05DB` | 27 | `h->u64` | `noop_stub`, `const_return` |
| 9 | **PASS** | `PED::IS_PED_DUCKING` | `0xD694CD2B5ED980B4` | `0x144BD0190..0x144BD01FB` | 27 | `h->u64` | `noop_stub`, `const_return` |
| 10 | **PASS** | `PED::SET_PED_PLAYS_HEAD_ON_HORN_ANIM_WHEN_DIES_IN_VEHICLE` | `0x58A512C26B26B40E` | `0x144BDA400..0x144BDA460` | 25 | `h,b->` | `noop_stub` |
| 11 | **PASS** | `ENTITY::SET_ENTITY_CAN_ONLY_BE_DAMAGED_BY_SCRIPT_PARTICIPANTS` | `0xBEA94C66007C50AC` | `0x143C133D0..0x143C13409` | 16 | `h,b->` | `noop_stub` |
| 12 | **PASS** | `PLAYER::_SET_LOCAL_PLAYER_CONTROL_OVERRIDE` | `0x6C70E4773327B89A` | `0x144C16E40..0x144C16E79` | 16 | `i32,b->` | `noop_stub` |
| 13 | **PASS** | `PLAYER::_REMOVE_LOCAL_PLAYER_CONTROL_OVERRIDE` | `0x9C50EA5369F459D8` | `0x144C162D0..0x144C16309` | 16 | `i32->` | `noop_stub` |
| 14 | **PASS** | `PED::_ADD_PED_STAY_OUT_AREA` | `0x439346CDFF90167A` | `0x144BC64B0..0x144BC652E` | 35 | `h,i32->u64` | `const_return` |
| 15 | **PASS** | `PED::_ADD_PED_STAY_OUT_VOLUME` | `0x84CC840F164E97AD` | `0x144BC6530..0x144BC65AE` | 35 | `h,i32->u64` | `const_return` |
| 16 | **PASS** | `ENTITY::_REMOVE_PARTICLE_FX_FROM_OWNED_ENTITY` | `0x8C2E59018695AB61` | `0x143C11320..0x143C113A9` | 40 | `h,i32,b->u64` | `const_return` |
| 17 | **PASS** | `PLAYER::SET_PLAYER_MODEL` | `0x895CEAF912BFC7FF` | `0x1444FCDC0..0x1444FCE14` | 25 | `i32,u64,b->` | `u64_hash_vs_32bit` |
| 18 | **PASS** | `PED::IS_PED_MODEL` | `0xCA75A408362AA4E5` | `0x144BD11A0..0x144BD121F` | 36 | `h,u64->b` | `u64_hash_vs_32bit` |
| 19 | **PASS** | `ENTITY::CREATE_MODEL_SWAP` | `0xDF490A53EF4DDE7C` | `0x143C06C30..0x143C06C9A` | 30 | `v3,f32,u64,u64,b->` | `u64_hash_vs_32bit` |
| 20 | **PASS** | `PED::_ADD_LISTENER_TO_PED_BLACKBOARD_KEY` | `0xD0524070845C8EA8` | `0x144BC61A0..0x144BC6265` | 49 | `h,u32,u64->u64` | `u64_hash_vs_32bit` |
| 21 | **PASS** | `PED::_REMOVE_FROM_PED_BLACKBOARD_KEY_LISTENERS` | `0x30F42CC01F24E325` | `0x144BD3EA0..0x144BD3EF7` | 25 | `h,u64->` | `u64_hash_vs_32bit` |
| 22 | **PASS** | `PLAYER::_REGISTER_INTERACTION_GROUP_FROM_STRUCT` | `0xD3CF049D2B06083D` | `0x144504D60..0x144504DCD` | 31 | `u64,u64,u64,u64,u64,u64,u64,u64,u64,u64,u64,u64,u64,u64,u64,u64,u64,u64->i32` | `avx2_struct_by_value` |
| 23 | **PASS** | `PLAYER::_REGISTER_STANDALONE_INTERACTION_FROM_STRUCT` | `0x2B0F9CBA8D1367CD` | `0x144505020..0x1445050D6` | 40 | `u64,u64,u64,u64,u64,u64,u64,u64,u64,u64,u64,u64,u64,u64,u64,u64,u64,u64,u64,u64,u64,i32->i32` | `avx2_struct_by_value` |
| 24 | **PASS** | `PED::_ADD_POPULATION_BLOCKING_AREA` | `0xA9B6118CA4C44E16` | `0x144BC6630..0x144BC6699` | 30 | `u64,u64,u64,u64,u64,u64,u64,u64->i32` | `avx2_struct_by_value` |
| 25 | **PASS** | `PED::FORCE_PED_MOTION_STATE` | `0xB0A8F2350D769A2F` | `0x144BCA100..0x144BCA190` | 45 | `h,u32,b,i32,b->b` | `skipped_internal_slot` |
| 26 | **PASS** | `PED::_CLONE_PED_ASYNC` | `0x8028290CFD9E5C58` | `0x144BC8A50..0x144BC8AD3` | 36 | `h,b,b,u64,b,u64,i32->u64` | `skipped_internal_slot`, `any_concrete_type_upgrade` |
| 27 | **PASS** | `PLAYER::_REGISTER_INTERACTION_DISPLAY_TARGET` | `0xFFE8FBF09FF2555D` | `0x144504CB0..0x144504CF9` | 22 | `u64,i32->` | `skipped_internal_slot` |
| 28 | **PASS** | `PLAYER::DISABLE_PLAYER_FIRING` | `0x2A060376D68F6D60` | `0x1444FE3D0..0x1444FE40E` | 17 | `u64,b->` | `unused_trailing_params` |
| 29 | **PASS** | `PED::CREATE_GROUP` | `0xF011E5C26FC8F141` | `0x144BC8C20..0x144BC8C79` | 27 | `i32->h` | `unused_trailing_params` |
| 30 | **PASS** | `PLAYER::_GET_LOOK_DIRECTION` | `0x3531BD2E5850AD1F` | `0x1444FFFD0..0x144500029` | 27 | `->v2` | `any_concrete_type_upgrade` |

## Complete Disassembly-Verified Catalog (`1,455` Net-New Natives)

Full structured evidence (including `embedded_hash_va`, per-slot `[arg+off]` decode, and `impl_va`) is persisted in `F:\temp\gta6_re\shards\re_sweep_ped_entity_player.json`.

### `PED` (772 Net-New Verified Natives)

| Hash | RVA | Name | Verified Sig | Impl VA | Previous Confidence |
| :--- | :--- | :--- | :--- | :--- | :--- |
| `0x4D5D9DF525455468` | `0x04BC6910` | `PED::APPLY_PED_BLOOD_DAMAGE_BY_ZONE` | `h,f32,f32,f32,f32->` | `0x144BEF5D0` | `rage.tools layout+scripthook-vi` |
| `0x9EF2F8DE152BD21C` | `0x04BC71C0` | `PED::CAN_PED_IN_COMBAT_SEE_TARGET` | `h,h->b` | `0x144BEF1D0` | `corroborated` |
| `0x7D27C5CF626B8C34` | `0x04BC73B0` | `PED::CAN_PED_SEE_PED_CACHED` | `h,h->u32` | `0x144BEEE20` | `corroborated` |
| `0xE114E7D08D9DA933` | `0x04BC79F0` | `PED::CLEAR_FACIAL_IDLE_ANIM_OVERRIDE` | `h->` | `0x144BEEB10` | `corroborated` |
| `0xABF7260BA91C4873` | `0x04BC7C20` | `PED::CLEAR_PED_BLOOD_DAMAGE_BY_ZONE` | `h,i32->` | `0x144BEE7B0` | `corroborated` |
| `0x2B125D88CA7D6825` | `0x04BC7D90` | `PED::CLEAR_PED_DECORATIONS` | `h->` | `0x14586CE10` | `rage.tools context+layout` |
| `0x597BAD5A9A7A26AA` | `0x04BC7E70` | `PED::CLEAR_PED_ENV_DIRT` | `h->` | `0x14583C730` | `corroborated` |
| `0xE938BD84E5FBA373` | `0x04BC84B0` | `PED::CLEAR_PED_TARGET_ACTION_DISABLE_FLAG` | `h,i32->` | `0x144BEE3F0` | `rage.tools exe-behaviour+list` |
| `0x02A77F5F1904E205` | `0x04BC8820` | `PED::CLEAR_POP_CONTROL_SPHERE` | `->` | `0x144BEE1A0` | `rage.tools exe-behaviour+list` |
| `0x72FB8748ABF848D7` | `0x03CCFA70` | `PED::COUNT_PEDS_IN_COMBAT_WITH_TARGET` | `h,u32->i32` | `0x14208DDC0` | `corroborated` |
| `0xF54FF834CC94C2DF` | `0x03CCF9C0` | `PED::COUNT_PEDS_IN_COMBAT_WITH_TARGET_WITHIN_RADIUS` | `h,v3,f32,i32->i32` | `0x14208DE00` | `corroborated` |
| `0xCF8DF71A16CBEA4C` | `0x03C053B0` | `PED::CREATE_GRAVITY_WELL` | `i32,h,f32,f32,f32,f32,f32,f32,b->i32` | `0x143C37550` | `rage.tools layout` |
| `0xF011E5C26FC8F141` | `0x04BC8C20` | `PED::CREATE_GROUP` | `i32->h` | `0x144BEDC80` | `corroborated` |
| `0x7E308D8712FF28D0` | `0x04BC9330` | `PED::DETACH_CARRIABLE_ENTITY` | `h,b,b->` | `0x144BED430` | `corroborated` |
| `0x8E92571EF628502C` | `0x04BC93F0` | `PED::DETECT_PLAYER_SHOT_NEAR_PED` | `h,i32->b` | `0x144BED380` | `rage.tools context+layout` |
| `0x31DD415D8CC3782B` | `0x04BC9660` | `PED::DISABLE_PED_INJURED_ON_GROUND_BEHAVIOUR` | `h->` | `0x144BED120` | `corroborated` |
| `0x060BF4418394F3DD` | `0x04BC9780` | `PED::DOES_GROUP_EXIST` | `h->b` | `0x144BE7B90` | `corroborated` |
| `0xC5BC713F4A53174D` | `0x04BC9CC0` | `PED::FIND_ALL_ATTACHED_CARRIABLE_ENTITIES` | `h,i32->` | `0x142145C70` | `corroborated` |
| `0x4E2FDF60E29312C1` | `0x04BC9F20` | `PED::FORCE_ALL_HEADING_VALUES_TO_ALIGN` | `h->` | `0x144BEC890` | `rage.tools layout` |
| `0x0592F83B12C38952` | `0x04BC9F90` | `PED::FORCE_INSTANT_LEG_IK_SETUP` | `h->` | `0x144BEC820` | `corroborated` |
| `0xEDB7D5E5DDF7BC7F` | `0x04BC9FF0` | `PED::FORCE_PED_AI_AND_ANIMATION_UPDATE` | `h,b,b->` | `0x144BEC7B0` | `corroborated` |
| `0xB0A8F2350D769A2F` | `0x04BCA100` | `PED::FORCE_PED_MOTION_STATE` | `h,u32,b,i32,b->b` | `0x144BEC560` | `corroborated` |
| `0xF4B8DDDEE91BD17F` | `0x04BCA190` | `PED::FORCE_PED_TO_OPEN_PARACHUTE` | `h->` | `0x144BEC550` | `corroborated` |
| `0x697685707DB9A009` | `0x04BCA6F0` | `PED::GET_CARRIER_AS_MOUNT` | `h->h` | `0x142145BA0` | `rage.tools context+layout` |
| `0x58807E9B3CC54789` | `0x04BCA8C0` | `PED::GET_CLOSEST_PED` | `v3,f32,b,b,u64,b,b,b,b->b` | `0x144BEB910` | `corroborated` |
| `0xFAF7F6F5AD20075E` | `0x03CD0FA0` | `PED::GET_COMBAT_FLOAT` | `h,i32->f32` | `0x143CE3090` | `corroborated` |
| `0x6BFF5F4A3299015D` | `0x03CD1250` | `PED::GET_CURRENT_TARGET_FOR_PED` | `h->h` | `0x143CE2F30` | `corroborated` |
| `0xA35F65BA7219601C` | `0x04BCAE70` | `PED::GET_GROUP_SIZE` | `h,u64,u64->` | `0x144BEB500` | `corroborated` |
| `0x6042CBD2AB795862` | `0x04BCB490` | `PED::GET_JACK_TARGET` | `h->h` | `0x144BEB240` | `corroborated` |
| `0xED6802C6E75C1611` | `0x04BCB5B0` | `PED::GET_MELEE_TARGET_FOR_PED` | `h->h` | `0x144BEB080` | `corroborated` |
| `0x93E1FB3064ED723C` | `0x04BCDCA0` | `PED::GET_PEDS_JACKER` | `h->h` | `0x144BE94B0` | `corroborated` |
| `0x1343F329C80B52A9` | `0x04BCB8E0` | `PED::GET_PED_ACCURACY` | `h->i32` | `0x144BEA930` | `corroborated` |
| `0x2A016C13A3319724` | `0x04BCB9F0` | `PED::GET_PED_AS_GROUP_LEADER` | `h->h` | `0x144BEA870` | `corroborated` |
| `0x30DC1268AEBAAB7C` | `0x04BCBA60` | `PED::GET_PED_AS_GROUP_MEMBER` | `h,i32->h` | `0x144BEA7D0` | `corroborated` |
| `0x3807D83E3CB68889` | `0x04BCBAD0` | `PED::GET_PED_ATTITUDE` | `h,i32->b` | `0x144BEA770` | `rage.tools context+layout` |
| `0x6D246732B6ED201B` | `0x04BCBD60` | `PED::GET_PED_BLACKBOARD_SCRIPT_BOOL` | `h,i32->b` | `0x144BEA510` | `corroborated` |
| `0xBACEE1485D602FF2` | `0x04BCBDC0` | `PED::GET_PED_BLACKBOARD_SCRIPT_FLOAT` | `h,i32->f32` | `0x144BEA4A0` | `corroborated` |
| `0x67070F9848E46E4C` | `0x04BCBEB0` | `PED::GET_PED_BLACKBOARD_SCRIPT_INT` | `h,i32->i32` | `0x144BEA3D0` | `corroborated` |
| `0xBF1794B1E83F8039` | `0x04BCBF70` | `PED::GET_PED_BONE_COORDS` | `h,i32,v3->v3` | `0x144BEA2A0` | `corroborated` |
| `0x41A551CEC0BD72F7` | `0x04BCBFF0` | `PED::GET_PED_BONE_INDEX` | `h,i32->i32` | `0x144BEA240` | `corroborated` |
| `0x4D2D23A6E9001BD5` | `0x04BCC0F0` | `PED::GET_PED_CAUSE_OF_DEATH` | `h->u32` | `0x144BEA1B0` | `corroborated` |
| `0x03514C0A2156DBED` | `0x03CD2B20` | `PED::GET_PED_COMBAT_MOVEMENT` | `h->i32` | `0x143CE1C60` | `corroborated` |
| `0x2471D05F0626080D` | `0x03CD2BA0` | `PED::GET_PED_COMBAT_RANGE` | `h->i32` | `0x143CE1C30` | `corroborated` |
| `0x2D3AC8F409FE9A1E` | `0x04BCC240` | `PED::GET_PED_CURRENT_MOVE_BLEND_RATIO` | `h,u64,u64->b` | `0x144BE9FE0` | `corroborated` |
| `0x9226B32EC3F94787` | `0x03CDA120` | `PED::GET_PED_DEFENSIVE_AREA_POSITION` | `h,b->v3` | `0x143CDAF00` | `corroborated` |
| `0x68E5597FDCEE0EA2` | `0x04BCC780` | `PED::GET_PED_GRAPPLE_STATE` | `h->i32` | `0x144BE9B80` | `corroborated` |
| `0x4A74FBEAC42030DA` | `0x04BCCDB0` | `PED::GET_PED_IS_BEING_GRAPPLED` | `h->b` | `0x144BE9A10` | `corroborated` |
| `0x1106790C0F3A8B35` | `0x04BCCE30` | `PED::GET_PED_IS_DOING_COMBAT_ROLL` | `h->b` | `0x142145730` | `rage.tools layout+scripthook-vi` |
| `0xEE449C98F1661C40` | `0x04BCCF40` | `PED::GET_PED_IS_GRAPPLING` | `h->b` | `0x1421456D0` | `corroborated` |
| `0x42615B6328A69F09` | `0x04BDCFE0` | `PED::GET_PED_LAST_DAMAGE_BONE` | `h,u64->b` | `0x144BDD7A0` | `corroborated` |
| `0x8173B594DC070A03` | `0x04BCB640` | `PED::GET_PED_NEARBY_PEDS` | `h,u64,i32->` | `0x144BEAD50` | `corroborated` |
| `0x05DEF27D30079634` | `0x04BCB6A0` | `PED::GET_PED_NEARBY_VEHICLES` | `h,u64->` | `0x144BEAA60` | `corroborated` |
| `0x833686498630267D` | `0x04BCD4C0` | `PED::GET_PED_PARACHUTE_STATE` | `h->i32` | `0x142145540` | `corroborated` |
| `0x0A6AED2813CDC146` | `0x04BCD5C0` | `PED::GET_PED_QUALITY` | `h->u32` | `0x142145500` | `rage.tools context+layout` |
| `0xE84E1C71BD022F0F` | `0x04BCD640` | `PED::GET_PED_RELATIONSHIP_GROUP_DEFAULT_HASH` | `h->i32` | `0x144BE9630` | `corroborated` |
| `0x147B8D736C3749B2` | `0x04BCD860` | `PED::GET_PED_SOURCE_OF_DEATH` | `h->h` | `0x144BE9540` | `corroborated` |
| `0xCEE51675E1677E84` | `0x04BCD9C0` | `PED::GET_PED_TIME_OF_DEATH` | `h->u32` | `0x144BE9500` | `corroborated` |
| `0xF51D11EB6C918352` | `0x04BDD050` | `PED::GET_PED_TO_PLAYER_WEAPON_DAMAGE_MODIFIER` | `h->f32` | `0x144BDD770` | `rage.tools hash-proven` |
| `0xF1508EDE145A52C5` | `0x04BCE450` | `PED::GET_RELATIONSHIP_BETWEEN_PEDS` | `h,h->u32` | `0x142145170` | `corroborated` |
| `0x29BE432D90B37A53` | `0x04BCE880` | `PED::GET_SEAT_PED_IS_TRYING_TO_ENTER` | `h->i32` | `0x144BE8D40` | `corroborated` |
| `0x27C85A0306D96E51` | `0x04BF4FC0` | `PED::GET_VEHICLE_PED_IS_ENTERING` | `h,b->h` | `0x142146630` | `corroborated` |
| `0xECDECAA4EBA97F19` | `0x04BCEB40` | `PED::GIVE_PED_HASH_COMMAND` | `h,b,i32->` | `0x144BE8B40` | `rage.tools layout` |
| `0xBA8FE47081B718C3` | `0x04BCEBC0` | `PED::GIVE_PED_PICKUP_OBJECT` | `h,h,b->` | `0x144BE8AF0` | `rage.tools exe-behaviour+list` |
| `0x5E332FCB7AB4364E` | `0x04BCEE00` | `PED::HAS_MOTION_TYPE_ASSET_LOADED` | `u32,h->b` | `0x144BE8930` | `corroborated` |
| `0xF06B837EB8A6338C` | `0x04BCF1D0` | `PED::INSTANTLY_FILL_PED_POPULATION` | `->` | `0x1459A1450` | `corroborated` |
| `0x4DAD90609788D24D` | `0x04BCF450` | `PED::IS_ANY_HOSTILE_PED_NEAR_POINT` | `h,v3,f32->b` | `0x144BE8310` | `corroborated` |
| `0x01333AB0F11C0F28` | `0x04BCF900` | `PED::IS_INSTANTLY_FILL_PED_POPULATION_FINISHED` | `->b` | `0x144BE8110` | `corroborated` |
| `0x95CCFF1AC6674ED8` | `0x04BCFC10` | `PED::IS_PED_AIMING_FROM_COVER` | `h->u64` | **NOOP** | `corroborated` |
| `0x73934974EDACB3CB` | `0x04BCFB50` | `PED::IS_PED_A_PLAYER` | `h->b` | `0x142145070` | `corroborated` |
| `0x72E5B1FD17513080` | `0x044C0570` | `PED::IS_PED_BEING_HOGTIED` | `h->u64` | **NOOP** | `rage.tools model-verified-medium` |
| `0x20E676EC65B6801D` | `0x04BCFCC0` | `PED::IS_PED_BEING_JACKED` | `h->b` | `0x142145040` | `corroborated` |
| `0x2163A20D79C4DC10` | `0x04BCFD40` | `PED::IS_PED_BEING_STEALTH_KILLED` | `h->b` | `0x144BE8030` | `corroborated` |
| `0x4BEC7117B045331C` | `0x04BCFDC0` | `PED::IS_PED_BEING_STUNNED` | `h,i32->b` | `0x144BE7EE0` | `corroborated` |
| `0xB74019DCAC1734B0` | `0x04BCFF40` | `PED::IS_PED_CLIMBING` | `h->b` | `0x142144F70` | `corroborated` |
| `0xBABEDDB8459C2601` | `0x03CD4620` | `PED::IS_PED_DEFENSIVE_AREA_ACTIVE` | `h,b->b` | `0x143CE1090` | `corroborated` |
| `0x901064EEAAD847DB` | `0x04BD0090` | `PED::IS_PED_DIVING` | `h->b` | `0x142144F00` | `corroborated` |
| `0xE4070D404D3F7933` | `0x04BD0110` | `PED::IS_PED_DOING_DRIVEBY` | `h->b` | `0x144BE7E70` | `corroborated` |
| `0xD694CD2B5ED980B4` | `0x04BD0190` | `PED::IS_PED_DUCKING` | `h->u64` | **NOOP** | `rage.tools model-verified-medium` |
| `0x06D92CB2E2B94BE8` | `0x04BF5A00` | `PED::IS_PED_ENTERING_ANY_TRANSPORT` | `h->b` | `0x140D761A0` | `corroborated` |
| `0x91EFA767BEB9BE3D` | `0x04BD0360` | `PED::IS_PED_EVASIVE_DIVING` | `h,u64->b` | `0x144BE7D70` | `corroborated` |
| `0xF5ABA55C28E9B624` | `0x04BD03E0` | `PED::IS_PED_FACING_PED` | `h,h,f32->b` | `0x144BE7BE0` | `corroborated` |
| `0x0E3B205C046D5EFD` | `0x04BD0500` | `PED::IS_PED_FALLING` | `h->b` | `0x142144E40` | `corroborated` |
| `0x79213F09C1A6D2FB` | `0x04BD0480` | `PED::IS_PED_FALLING_OVER` | `h->b` | `0x142144E70` | `corroborated` |
| `0xA912A57F27C6BAF8` | `0x04BD0580` | `PED::IS_PED_FATALLY_INJURED` | `h->b` | `0x142144E00` | `corroborated` |
| `0xC7E07B7D44331FF4` | `0x04BD05E0` | `PED::IS_PED_FLEEING` | `h->b` | `0x142144D90` | `corroborated` |
| `0x4983A0AA5394A213` | `0x04BD0660` | `PED::IS_PED_GESTURING` | `h->b` | `0x144BE7BC0` | `rage.tools exe-behaviour+list-medium` |
| `0xA8DDB87144F9D4D4` | `0x04BF5B70` | `PED::IS_PED_GETTING_INTO_A_VEHICLE` | `h->b` | `0x144C07690` | `corroborated` |
| `0xC81A652A609A243A` | `0x04BD06E0` | `PED::IS_PED_GOING_INTO_COVER` | `h->u64` | **NOOP** | `corroborated` |
| `0x8346923F030C85BA` | `0x04BD08E0` | `PED::IS_PED_HEADING_TOWARDS_POSITION` | `h,v3,f32->b` | `0x144BE77F0` | `corroborated` |
| `0x566D8862467FF9E2` | `0x04BD0A10` | `PED::IS_PED_HUMAN` | `h->b` | `0x142144D20` | `corroborated` |
| `0x2BFDD4D201674F42` | `0x03CD4730` | `PED::IS_PED_INCAPACITATED` | `h->b` | `0x143CE1050` | `rage.tools iter1-official` |
| `0xF73BB8B4588F1292` | `0x04A893F0` | `PED::IS_PED_IN_ANY_BOAT` | `h->b` | `0x14213BF40` | `rage.tools exe-behaviour+list-medium` |
| `0x2B53008BA76E353A` | `0x04BD0A70` | `PED::IS_PED_IN_GROUP` | `h,b->b` | `0x144BE7780` | `corroborated` |
| `0xE152AEA6B1DF64D3` | `0x04BD0AF0` | `PED::IS_PED_IN_MELEE_COMBAT` | `h->b` | `0x142144CD0` | `corroborated` |
| `0xF0E3EDFF82317425` | `0x04BD0BF0` | `PED::IS_PED_IN_PARACHUTE_FREE_FALL` | `h->b` | `0x142144CC0` | `corroborated` |
| `0xE2049E25B51B006E` | `0x04BD0E20` | `PED::IS_PED_JACKING` | `h->b` | `0x142144C20` | `corroborated` |
| `0xFF5F4068312543A6` | `0x04BD0EA0` | `PED::IS_PED_JUMPING` | `h->b` | `0x144BE7660` | `corroborated` |
| `0xDFBB49C9BCC22001` | `0x04BF60D0` | `PED::IS_PED_JUMPING_OUT_OF_VEHICLE` | `h->b` | `0x144C06890` | `corroborated` |
| `0x809AA2B646E54C41` | `0x04BD0F20` | `PED::IS_PED_LANDING` | `h->b` | `0x145E8F0B0` | `rage.tools exe-behaviour+list-medium` |
| `0x8B7745B99260A055` | `0x04BD10A0` | `PED::IS_PED_MALE` | `h->b` | `0x142144BF0` | `corroborated` |
| `0xCA75A408362AA4E5` | `0x04BD11A0` | `PED::IS_PED_MODEL` | `h,u64->b` | `0x144BE74D0` | `corroborated` |
| `0x94C74948338D2A83` | `0x04BD1220` | `PED::IS_PED_ON_ANY_BIKE` | `h->b` | `0x142144BA0` | `inferred-high` |
| `0xA650C44D13A0991B` | `0x04BF5BF0` | `PED::IS_PED_ON_SPECIFIC_VEHICLE` | `h,h->b` | `0x144C06D20` | `rage.tools hash-proven` |
| `0x8671A054988DD514` | `0x04BF5C80` | `PED::IS_PED_ON_VEHICLE` | `h,b->b` | `0x144C069B0` | `rage.tools hash-proven` |
| `0xFEFB9B03C69ACE9A` | `0x04BF61E0` | `PED::IS_PED_OPENING_DOOR` | `h->b` | `0x144C06780` | `rage.tools exe-ghidra-medium-official` |
| `0x0667F0282335E6E2` | `0x04BD1300` | `PED::IS_PED_PERFORMING_MELEE_ACTION` | `h,i32,u32->b` | `0x144BE73C0` | `corroborated` |
| `0x273014C35F437051` | `0x04BD14F0` | `PED::IS_PED_READY_TO_RENDER` | `h->b` | `0x144BE7270` | `corroborated` |
| `0x739BA6AEDB4EFF39` | `0x04BD1550` | `PED::IS_PED_RELOADING` | `h->b` | `0x142144A40` | `corroborated` |
| `0x8A378F979DA488B2` | `0x04BD1630` | `PED::IS_PED_RESPONDING_TO_EVENT` | `h,u32->b` | `0x144BE7180` | `corroborated` |
| `0xBCC0D32988ADA440` | `0x04BD16B0` | `PED::IS_PED_RESPONDING_TO_THREAT` | `h->b` | `0x14150B3A0` | `corroborated` |
| `0x7D0DA88AD501AD08` | `0x04BD18B0` | `PED::IS_PED_RUNNING_MOBILE_PHONE_TASK` | `h,b->b` | `0x142144990` | `corroborated` |
| `0x124601077D955A79` | `0x04BF6260` | `PED::IS_PED_SITTING_IN_ANY_VEHICLE` | `h->b` | `0x145E8FC30` | `corroborated` |
| `0x86DCF03D57F755E2` | `0x04BF62C0` | `PED::IS_PED_SITTING_IN_VEHICLE` | `h,h->b` | `0x144C06670` | `corroborated` |
| `0x0B475DEBACF6BB09` | `0x04BD19B0` | `PED::IS_PED_STOPPED` | `h->b` | `0x142144950` | `corroborated` |
| `0xED6A4B3D621CD89C` | `0x04BD1AB0` | `PED::IS_PED_SWIMMING` | `h->b` | `0x1421448F0` | `corroborated` |
| `0xAC66D0CB3FDB7965` | `0x04BD1A30` | `PED::IS_PED_SWIMMING_UNDER_WATER` | `h->b` | `0x142144910` | `corroborated` |
| `0x201A0973BB2D72A2` | `0x04BF6470` | `PED::IS_PED_TRYING_TO_ENTER_A_LOCKED_VEHICLE` | `h->b` | `0x145E8FB70` | `corroborated` |
| `0x2F7A08BAFF18CB97` | `0x04BD1C70` | `PED::IS_PED_USING_ACTION_MODE` | `h->b` | `0x144BE6E30` | `corroborated` |
| `0x7F07AEBCA854B5CF` | `0x0445FC30` | `PED::IS_PED_USING_ANY_SCENARIO` | `h,b->b` | `0x1420F3240` | `corroborated` |
| `0xA837DD93CB2953EE` | `0x0445FCB0` | `PED::IS_PED_USING_SCENARIO_HASH` | `h,u32->b` | `0x144482C90` | `corroborated` |
| `0x4994306163ABFBE4` | `0x0445FD30` | `PED::IS_PED_USING_THIS_SCENARIO` | `h,h->b` | `0x144482C30` | `corroborated` |
| `0x0A8CF4A1EE838F2E` | `0x04BD1CD0` | `PED::IS_PED_VAULTING` | `h->b` | `0x140FC4250` | `corroborated` |
| `0x518ED3FC144DF729` | `0x04BD1DB0` | `PED::IS_PED_WANTING_TO_USE_ACTION_MODE` | `h->b` | `0x144BE6DB0` | `rage.tools exe-behaviour+list-medium` |
| `0xDD4B49BEFF1901C9` | `0x03C0F2C0` | `PED::IS_TRACKED_PED_VISIBILITY_PERCENTAGE_NOT_LESS_THAN` | `h,f32->b` | `0x143C2B4E0` | `rage.tools context+layout` |
| `0xD043456D3733248E` | `0x03C0F330` | `PED::IS_TRACKED_PED_VISIBLE` | `h->b` | `0x143C2B430` | `rage.tools exe-behaviour+list` |
| `0x03F6C255F1B3A65F` | `0x04BD2570` | `PED::IS_USING_SLIPSTREAM` | `h->b` | `0x144BE6AF0` | `rage.tools layout` |
| `0xC99EA0B790287E95` | `0x04BD25E0` | `PED::KNOCK_OFF_PED_PROP` | `h,b,b,b,b->` | `0x144BE69B0` | `corroborated` |
| `0x83D657BEBA443458` | `0x04BF6CB0` | `PED::KNOCK_PED_OFF_VEHICLE` | `h->` | `0x144C05E30` | `corroborated` |
| `0x5363FF121E19A357` | `0x04BD34E0` | `PED::PLAY_FACIAL_ANIM` | `h,i32,i32->` | `0x144BE5F00` | `corroborated` |
| `0x96ECCB0515355B5A` | `0x03E8EB90` | `PED::POPULATE_NOW` | `->` | `0x143E9A1A0` | `rage.tools model-verified-medium` |
| `0x2769FFACB6A9A4A5` | `0x04BD3C00` | `PED::REFRESH_CARRIED_PED_FOR_PED` | `h,i32,i32,b->` | `0x144BE5C20` | `rage.tools context+layout` |
| `0x407CAB016DDD0CFF` | `0x03CD57D0` | `PED::REGISTER_HATED_TARGETS_AROUND_PED` | `h,f32,b->` | `0x143CDFC00` | `corroborated` |
| `0x05CB045DD0DA2651` | `0x03CD5B20` | `PED::REGISTER_TARGET` | `h,h,b->` | `0x143CDF4C0` | `corroborated` |
| `0x07956039D15A7F34` | `0x03CD5C80` | `PED::RELEASE_PED_VISIBILITY_TRACKING` | `h->` | `0x143CDF470` | `rage.tools context+layout` |
| `0x89508FAC714D096F` | `0x04BD3F00` | `PED::REMOVE_GROUP` | `h->` | `0x145E8EF70` | `corroborated` |
| `0xEF8BAF568B2B1FD7` | `0x03CD5DF0` | `PED::REMOVE_PED_DEFENSIVE_AREA` | `h,b->` | `0x143CDF400` | `corroborated` |
| `0x6210BAEAC5E57E0E` | `0x04BD44D0` | `PED::REMOVE_PED_PREFERRED_COVER_SET` | `h->` | **NOOP** | `rage.tools exe-behaviour+list-medium` |
| `0x391D6299CE2E948B` | `0x04460ED0` | `PED::REMOVE_SCENARIO_BLOCKING_AREA` | `i32,b->` | `0x1459D3FA0` | `corroborated` |
| `0x756D65B62C8BFE28` | `0x04460F20` | `PED::REMOVE_SCENARIO_BLOCKING_AREAS` | `->` | `0x144481C80` | `corroborated` |
| `0x545B9DF63BF0C37A` | `0x04BD48A0` | `PED::REQUEST_PED_VEHICLE_VISIBILITY_TRACKING` | `h,b->` | `0x144BE5090` | `rage.tools model-verified-medium` |
| `0x67DFC8F39FF4422D` | `0x04BD4980` | `PED::REQUEST_PED_VISIBILITY_TRACKING` | `h->` | **NOOP** | `rage.tools model-verified-medium` |
| `0xE01E29BB0FF71F45` | `0x04BD4AB0` | `PED::RESERVE_AMBIENT_PEDS` | `i32->` | `0x144BE4540` | `rage.tools exe-behaviour+list` |
| `0x2570FD4B126A7D4C` | `0x04BD4A60` | `PED::RESERVE_AMBIENT_PEDS_TOTAL` | `i32->` | `0x144BE45A0` | `rage.tools exe-behaviour+list` |
| `0x2E29C3C0B91A9583` | `0x04BDD150` | `PED::RESET_AI_MELEE_WEAPON_DAMAGE_MODIFIER` | `->` | `0x144BDD730` | `corroborated` |
| `0x9572274444721730` | `0x04BF8190` | `PED::RESET_PED_LAST_VEHICLE` | `h->` | `0x144C042E0` | `corroborated` |
| `0x22BE8DAB99B9F212` | `0x04BDD200` | `PED::SET_AI_MELEE_WEAPON_DAMAGE_MODIFIER` | `f32->` | `0x144BDD6D0` | `corroborated` |
| `0xEA1AD9F269938B4E` | `0x04BD5960` | `PED::SET_ALLOW_LOCKON_TO_PED_IF_FRIENDLY` | `h,b->` | `0x144BE3C50` | `rage.tools exe-behaviour+list-medium` |
| `0x9268240B607556B2` | `0x04BD5CB0` | `PED::SET_BLOCKING_OF_NON_TEMPORARY_EVENTS` | `h,b->` | `0x1413CE0A0` | `corroborated` |
| `0xBB7A09AC66EE0B5D` | `0x04BD5C60` | `PED::SET_BLOCKING_OF_NON_TEMPORARY_EVENTS_FOR_AMBIENT_PEDS_THIS_FRAME` | `b->` | `0x144BE39B0` | `corroborated` |
| `0x8794E410D8CADCC5` | `0x04BD5ED0` | `PED::SET_CORPSE_RAGDOLL_FRICTION` | `h,f32->` | `0x144BE3800` | `verified-descriptive` |
| `0xFDB2AC92EFD1974D` | `0x04BD5F60` | `PED::SET_CREATE_RANDOM_COPS` | `b->` | `0x144BE37F0` | `corroborated` |
| `0xFBD03A3C4E6A0057` | `0x04BD6770` | `PED::SET_DRIVER_ABILITY` | `h,f32->` | `0x144BE3430` | `corroborated` |
| `0x35EFB1C358CE09F7` | `0x04BD6800` | `PED::SET_DRIVER_AGGRESSIVENESS` | `h,f32->` | `0x144BE33E0` | `corroborated` |
| `0xF15B4D68212A50A5` | `0x04BD6890` | `PED::SET_DRIVER_RACING_MODIFIER` | `h,f32->` | `0x144BE3390` | `corroborated` |
| `0xA3A703D13AD1F07A` | `0x04BD69B0` | `PED::SET_ENABLE_BOUND_ANKLES` | `h,b->` | `0x144BE32C0` | `corroborated` |
| `0x2A9ABD0520E5074A` | `0x04BD6B10` | `PED::SET_ENABLE_HANDCUFFS` | `h,b,b->` | `0x144BE31D0` | `corroborated` |
| `0x59A52021D56E49E8` | `0x04BD6B90` | `PED::SET_ENABLE_SCUBA` | `h,b->` | `0x144BE3170` | `rage.tools exe-behaviour+list-medium` |
| `0x508173E131D0A03C` | `0x04BD7040` | `PED::SET_GROUP_FORMATION` | `h,i32->` | `0x144BE2E90` | `corroborated` |
| `0xB3D736E9E262BAFF` | `0x04BD6FD0` | `PED::SET_GROUP_FORMATION_SPACING` | `h,f32,f32,f32->` | `0x144BE2EE0` | `corroborated` |
| `0x73011B1BBEFD387A` | `0x04BD70A0` | `PED::SET_GROUP_SEPARATION_RANGE` | `h,f32->` | `0x144BE2E40` | `corroborated` |
| `0x903113263CD8863E` | `0x04BD7220` | `PED::SET_IK_TARGET` | `h,i32,h,i32,v3,i32,i32,i32->` | `0x144BE2A80` | `corroborated` |
| `0xFE4B3F689A960CE5` | `0x03C146C0` | `PED::SET_LOOTING_FLAG` | `h,i32,b->` | `0x14194EA40` | `rage.tools hash-proven` |
| `0x3A50383585BB93AA` | `0x04BD7960` | `PED::SET_PED_ALERTNESS` | `h,i32->` | `0x144BE2560` | `rage.tools model-verified-medium` |
| `0x344739AAF8F29535` | `0x04BD7A70` | `PED::SET_PED_ARMOUR` | `h,i32->` | `0x144BE2430` | `rage.tools model-verified-medium` |
| `0xEC4B37BE93C4B292` | `0x04BD7EF0` | `PED::SET_PED_CAN_ARM_IK` | `h,b->` | `0x144BE1FA0` | `corroborated` |
| `0x2753BEA2BB08AA07` | `0x04BD7F70` | `PED::SET_PED_CAN_BE_INCAPACITATED` | `h,b->` | `0x144BE1F90` | `rage.tools exe-behaviour+list-medium` |
| `0xE4B883B7859ACA96` | `0x04BF8DA0` | `PED::SET_PED_CAN_BE_KNOCKED_OFF_VEHICLE` | `h,i32->` | `0x144C034C0` | `corroborated` |
| `0x067870A89C73FC4F` | `0x04BD80F0` | `PED::SET_PED_CAN_BE_TARGETED_WHEN_INJURED` | `h,b->` | `0x144BE1E80` | `corroborated` |
| `0xD3AACF233EE3E7F6` | `0x04BD8170` | `PED::SET_PED_CAN_HEAD_IK` | `h,b->` | `0x144BE1E40` | `corroborated` |
| `0x66DA58F19C8C2ECB` | `0x04BD81F0` | `PED::SET_PED_CAN_PLAY_AMBIENT_ANIMS` | `h,b->` | `0x142144800` | `corroborated` |
| `0xEADAB8BFF14FA7A2` | `0x04BD8250` | `PED::SET_PED_CAN_PLAY_AMBIENT_BASE_ANIMS` | `h,b->` | `0x144BE1DD0` | `corroborated` |
| `0xCDFA7FDB450DF3AB` | `0x04BD82B0` | `PED::SET_PED_CAN_PLAY_GESTURE_ANIMS` | `h,b,i32->` | `0x144BE1C20` | `corroborated` |
| `0xF9BCB98713B97913` | `0x04BD84A0` | `PED::SET_PED_CAN_USE_AUTO_CONVERSATION_LOOKAT` | `h,b->` | `0x144BE1A20` | `corroborated` |
| `0x137CC21DC9B20A99` | `0x04BD8580` | `PED::SET_PED_CAPSULE` | `h,f32,b->` | `0x144BE1990` | `corroborated` |
| `0xC5B50052BEC39389` | `0x03CD7FC0` | `PED::SET_PED_DEFENSIVE_AREA_DIRECTION` | `h,v3,b->` | `0x143CDD470` | `corroborated` |
| `0x7EBB327E03C24663` | `0x03CD80E0` | `PED::SET_PED_DEFENSIVE_AREA_VOLUME` | `h,i32,b,b,b->` | `0x143CDD3A0` | `corroborated` |
| `0xD557018F55A58131` | `0x04BD89B0` | `PED::SET_PED_DESIRED_HEADING` | `h,f32->` | `0x144BE1470` | `corroborated` |
| `0x3AF3ADE13DC2D490` | `0x04BD8AC0` | `PED::SET_PED_DIES_WHEN_INJURED` | `h,b->` | `0x144BE13E0` | `rage.tools model-verified` |
| `0x74A4D9418BADF123` | `0x04A90AF0` | `PED::SET_PED_ENABLE_WEAPON_BLOCKING` *(MISIDENTIFIED — DO NOT CALL)* | `h,b->` | `0x144AA0A60` | `binary-disproved (1.0.2.1): 0x144AA0A76 writes byte [CPedECS_C4B + 0x15fc] = arg1 (default 0); sole reader 0x1412F82E0 (called at 0x1412F80CB) forces bullet flag bit 0x1 (0x1412F8273: or dword [rsi+0xd8], 1) turning all shots into blanks — NOT safe wall-blocking toggle` |
| `0x5ED52756653A880A` | `0x03CD82C0` | `PED::SET_PED_FIRING_PATTERN` | `h,u32->` | `0x143CDD150` | `corroborated` |
| `0x837128368F5D2EEC` | `0x04BD8D60` | `PED::SET_PED_FLEE_ATTRIBUTES` | `h,i32,b->` | `0x142144740` | `rage.tools hash-proven` |
| `0x139430C3F4224726` | `0x04BF8E20` | `PED::SET_PED_GROUP_MEMBER_PASSENGER_INDEX` | `h,i32->` | `0x144C033A0` | `corroborated` |
| `0x2291AF73CC59F274` | `0x04BD9360` | `PED::SET_PED_IS_IGNORED_BY_AUTO_OPEN_DOORS` | `h,b->` | `0x144BE0E50` | `corroborated` |
| `0xF043FD1068E2C789` | `0x04BD95E0` | `PED::SET_PED_KEEP_TASK` | `h,b->` | `0x142144690` | `corroborated` |
| `0xF3E72068519FFBED` | `0x04BD96E0` | `PED::SET_PED_LASSO_HOGTIE_FLAG` | `h,i32,b->` | `0x144BE0CB0` | `corroborated` |
| `0x900601423C690A47` | `0x04BD9740` | `PED::SET_PED_LEG_IK_MODE` | `h,i32->` | `0x144BE0C50` | `corroborated` |
| `0xBD882D146BFE0D2D` | `0x04BD9930` | `PED::SET_PED_MAX_MOVE_BLEND_RATIO` | `h,f32->` | `0x144BE0BD0` | `rage.tools context+layout+scripthook-vi` |
| `0xF99DEEC2BC37AE96` | `0x04BD99C0` | `PED::SET_PED_MAX_TIME_IN_WATER` | `h,f32->` | `0x144BE0B80` | `corroborated` |
| `0xD7261ADD945BD73A` | `0x04BD9A50` | `PED::SET_PED_MAX_TIME_UNDERWATER` | `h,f32->` | `0x144BE0B70` | `corroborated` |
| `0x966C42A658E1B4E8` | `0x04BDA030` | `PED::SET_PED_MIN_MOVE_BLEND_RATIO` | `h,f32->` | `0x144BE04B0` | `rage.tools context+layout` |
| `0xACC25696A15377DC` | `0x03CD8340` | `PED::SET_PED_OWNS_ANIMAL` | `h,h,i32->` | `0x141C19CB0` | `rage.tools layout` |
| `0x6D678B0C53CF4581` | `0x04BDA240` | `PED::SET_PED_PATH_CLIMB_COST_MODIFIER` | `h,f32->` | **NOOP** | `rage.tools model-verified-medium` |
| `0x58A512C26B26B40E` | `0x04BDA400` | `PED::SET_PED_PLAYS_HEAD_ON_HORN_ANIM_WHEN_DIES_IN_VEHICLE` | `h,b->` | **NOOP** | `corroborated` |
| `0xAE786617524C0DF9` | `0x04BDA570` | `PED::SET_PED_RELATIONSHIP_GROUP_DEFAULT_HASH` | `h,u32->` | `0x1421445D0` | `corroborated` |
| `0x66F8AD239EB25FDD` | `0x03CD84D0` | `PED::SET_PED_SHOOT_RATE` | `h,i32->` | `0x143CDCEF0` | `corroborated` |
| `0x81C4E1157FDF6D4F` | `0x044622D0` | `PED::SET_PED_SHOULD_PLAY_COMBAT_SCENARIO_EXIT` | `h,v3,i32->b` | `0x14447EF50` | `corroborated` |
| `0x1F7B846F1396CA14` | `0x04462360` | `PED::SET_PED_SHOULD_PLAY_DIRECTED_NORMAL_SCENARIO_EXIT` | `h,v3->b` | `0x14447EEF0` | `corroborated` |
| `0xFE2D22B89D0252A1` | `0x044625F0` | `PED::SET_PED_SHOULD_PLAY_EMOTIONAL_SCENARIO_EXIT` | `h,v3,i32->b` | `0x14447ED60` | `rage.tools hash-proven` |
| `0x13CCE58F11127050` | `0x044623F0` | `PED::SET_PED_SHOULD_PLAY_FLEE_SCENARIO_EXIT` | `h,v3,i32->b` | `0x14447EE80` | `corroborated` |
| `0xADDBC5CF0E3FC5AC` | `0x04462480` | `PED::SET_PED_SHOULD_PLAY_IMMEDIATE_SCENARIO_EXIT` | `h->` | `0x14447EE60` | `corroborated` |
| `0xB0D524675C56D663` | `0x044624F0` | `PED::SET_PED_SHOULD_PLAY_NORMAL_SCENARIO_EXIT` | `h->` | `0x14447EE40` | `corroborated` |
| `0x6D68EE83B9C7FCBD` | `0x04462560` | `PED::SET_PED_SHOULD_PLAY_QUICK_SCENARIO_EXIT` | `h,v3,i32->b` | `0x14447EDD0` | `corroborated` |
| `0x8C68B7FB62CEAE5C` | `0x03CD8550` | `PED::SET_PED_SPHERE_DEFENSIVE_AREA` | `h,v3,f32,b,b,b->` | `0x141C3C6D0` | `corroborated` |
| `0x66E4AFB22913D6D9` | `0x04BDA820` | `PED::SET_PED_TARGET_ACTION_DISABLE_FLAG` | `h,i32->` | `0x141A0D2E0` | `rage.tools exe-behaviour+list` |
| `0x67DC25B5F8FC46F8` | `0x03CD8610` | `PED::SET_PED_TARGET_LOSS_RESPONSE` | `h,i32->` | `0x14208D870` | `corroborated` |
| `0xEE484EF528851B79` | `0x04BDD460` | `PED::SET_PED_TO_PLAYER_WEAPON_DAMAGE_MODIFIER` | `h,f32->` | `0x144BDD5E0` | `rage.tools hash-proven` |
| `0x1F04AC9828A5330A` | `0x04BDA960` | `PED::SET_PED_USING_ACTION_MODE` | `h,b,i32->` | `0x144BDFF80` | `corroborated` |
| `0xF84ACFE64AB7A1B6` | `0x04BDAB50` | `PED::SET_PED_WETNESS_ENABLED_THIS_FRAME` | `h->` | **NOOP** | `verified-medium` |
| `0x2DA8E55FBB349BB8` | `0x04BDAC40` | `PED::SET_PED_WETNESS_HEIGHT` | `h,f32->` | `0x144BDFDD0` | `verified-medium` |
| `0x6B8D5607011B5ABA` | `0x04BDC100` | `PED::SPAWNPOINTS_CANCEL_SEARCH` | `->` | `0x144BDE910` | `corroborated` |
| `0x73BB503D59CA3EE4` | `0x04BDC140` | `PED::SPAWNPOINTS_GET_NUM_SEARCH_RESULTS` | `->i32` | `0x144BDE900` | `corroborated` |
| `0x380A916FD7F381C5` | `0x04BDC0A0` | `PED::SPAWNPOINTS_GET_SEARCH_RESULT` | `i32,u64,u64,u64->` | `0x144BDE920` | `corroborated` |
| `0x69FFE0A1C398AF96` | `0x04BDC190` | `PED::SPAWNPOINTS_IS_SEARCH_ACTIVE` | `->b` | `0x144BDE8F0` | `corroborated` |
| `0xCD5AC2445A790414` | `0x04BDC1E0` | `PED::SPAWNPOINTS_IS_SEARCH_COMPLETE` | `->b` | `0x144BDE8E0` | `corroborated` |
| `0x57F5E86D0BBA2172` | `0x04BDC230` | `PED::SPAWNPOINTS_IS_SEARCH_FAILED` | `->b` | `0x144BDE8D0` | `corroborated` |
| `0x6F52AD9BD206FC73` | `0x04BDC280` | `PED::SPAWNPOINTS_START_SEARCH` | `v3,f32,f32,i32,f32,i32,f32,f32->` | `0x144BDE870` | `corroborated` |
| `0x5D6B73FD4A1FFE7F` | `0x04BDC3D0` | `PED::STOP_PED_WEAPON_FIRING_WHEN_DROPPED` | `h->` | `0x144BDE7F0` | `rage.tools model-verified-medium` |
| `0x38D4FA96D7A2C93A` | `0x04BDC590` | `PED::TIME_SINCE_PED_LAST_SHOT` | `h->f32` | `0x142144450` | `corroborated` |
| `0x588E4FFF067FF55E` | `0x04BDCD60` | `PED::WAS_PED_KILLED_BY_STEALTH` | `h->b` | `0x144BDD8A0` | `corroborated` |
| `0xC638CB8380F71D9F` | `0x04BDCDE0` | `PED::WAS_PED_KILLED_BY_TAKEDOWN` | `h->b` | `0x144BDD870` | `corroborated` |
| `0x153112DE9E89808C` | `0x04BDCE60` | `PED::WAS_PED_KNOCKED_OUT` | `h->b` | `0x140437440` | `corroborated` |
| `0x1F007AA6EE4B663E` | `0x04BDCEE0` | `PED::WAS_PED_SKELETON_UPDATED` | `h->b` | `0x140299090` | `corroborated` |
| `0xCBB3608EE82081CE` | `0x03C04290` | `PED::_ADD_ALWAYS_TRACKED_PED` | `h->b` | `0x143C39560` | `rage.tools estimate low` |
| `0x45E5B9B501DFA9A8` | `0x03CCD530` | `PED::_ADD_BUDDY_AREA` | `h,u64->` | `0x143CEB0D0` | `rage.tools exe-ghidra-consensus` |
| `0xEC9C32E731043EA8` | `0x04BF0A70` | `PED::_ADD_ITEM_TO_AI_GROUP_SECTION` | `h,u64,i32->` | `0x14599A920` | `rage.tools iter2-medium` |
| `0xD0524070845C8EA8` | `0x04BC61A0` | `PED::_ADD_LISTENER_TO_PED_BLACKBOARD_KEY` | `h,u32,u64->u64` | `0x144BEF9A0` | `rage.tools exe-ghidra-medium` |
| `0x4ADBA08B32C26691` | `0x04BF0AE0` | `PED::_ADD_MEMBER_TO_AI_GROUP` | `h,i32,h->` | `0x145B930B0` | `rage.tools exe-ghidra-medium` |
| `0xD7FEAF17C2AFD118` | `0x04BC6410` | `PED::_ADD_PED_DRUNKNESS` | `h,f32,f32->` | `0x144BEF7E0` | `rage.tools exe-ghidra-medium` |
| `0x439346CDFF90167A` | `0x04BC64B0` | `PED::_ADD_PED_STAY_OUT_AREA` | `h,i32->u64` | `0x144BEF7A0` | `rage.tools exe-behaviour-medium` |
| `0x84CC840F164E97AD` | `0x04BC6530` | `PED::_ADD_PED_STAY_OUT_VOLUME` | `h,i32->u64` | `0x145B6C7B0` | `rage.tools listing-guess` |
| `0x3CA1D725E547A8A6` | `0x04BC65B0` | `PED::_ADD_PED_TRAIT` | `h,u32->` | `0x144BEF760` | `rage.tools estimate low` |
| `0xA9B6118CA4C44E16` | `0x04BC6630` | `PED::_ADD_POPULATION_BLOCKING_AREA` | `u64,u64,u64,u64,u64,u64,u64,u64->i32` | `0x144BEF750` | `rage.tools estimate low` |
| `0x8E9AFE80626AEE27` | `0x04BF10B0` | `PED::_ADD_STREAMED_VEHICLE_ENTRY_REQUEST_FOR_PED` | `h,u32,h,i32,i32,i32->b` | `0x144C0FFF0` | `rage.tools iter2-medium` |
| `0xD8FF533273B5F9E3` | `0x044FC2C0` | `PED::_ADJUST_PED_INTELLIGENCE_STATE` | `h,i32->` | `0x14451CD50` | `rage.tools iter1-medium` |
| `0x6442E99B24BDFAB4` | `0x04A7E890` | `PED::_ALLOW_PED_UNDERWATER_WEAPON_USE` | `h,b->` | `0x144ABD990` | `rage.tools exe-ghidra-consensus-3` |
| `0x7CF9727F0F8AE43A` | `0x04BC68A0` | `PED::_APPLY_GROUP_FORMATION_FLAG` | `h,b->b` | `0x144BEF650` | `rage.tools estimate low` |
| `0x6C11AB8DA1BDF00D` | `0x04BC6AD0` | `PED::_ARE_ALL_RESERVED_AMBIENT_PEDS_READY` | `->b` | `0x144BEF520` | `rage.tools exe-behaviour-medium` |
| `0xAB7822DC01A10F2D` | `0x04BC6B20` | `PED::_ARE_BOTH_PEDS_IN_SAME_BUDDY_GROUP` | `h,h->b` | `0x144BEF510` | `rage.tools r1-medium` |
| `0xEB9DFBFC193F747E` | `0x04BC6BD0` | `PED::_ARE_PED_AWARE_OF_ENTITY` | `h,h->b` | `0x142145DD0` | `rage.tools exe-ghidra-consensus` |
| `0x184592ADA7D46AFB` | `0x04BC6C40` | `PED::_ARE_PED_MELEE_ACTION_DISABLE_FLAGS_SET` | `h,u64->b` | `0x144BEF450` | `rage.tools exe-behaviour-medium` |
| `0x6598E15722018E76` | `0x04BC6CB0` | `PED::_ARE_PED_TARGET_ACTION_DISABLE_FLAGS_SET` | `h,u64->b` | `0x144BEF3D0` | `rage.tools exe-behaviour-medium` |
| `0x7587D23F83FF303B` | `0x04BC6D30` | `PED::_ATTACH_VOLUME_TO_ENTITY` | `i32,h,v3,v3,i32,b->` | `0x1458C4630` | `rage.tools listing-guess` |
| `0xF9F92877E2DC2C08` | `0x04BC6E90` | `PED::_BLOCK_PED_CLEANUP_FOR_TIME` | `h,f32->` | `0x145E8F540` | `rage.tools exe-ghidra-consensus-3` |
| `0xC3085EDD7CED87A3` | `0x04BC6F20` | `PED::_BLOCK_PED_GETUP_FOR_TIME` | `h,i32->` | `0x144BEF370` | `rage.tools exe-ghidra-consensus` |
| `0xCB3636BCC4F7AAC1` | `0x04BC6FA0` | `PED::_BUDDY_ADD_PED` | `h,h->` | `0x144BEF330` | `rage.tools exe-ghidra-consensus` |
| `0x00D2F92BE706DCA6` | `0x04BC7040` | `PED::_BUDDY_CLEAR_PEDS` | `h->` | `0x144BEF300` | `rage.tools exe-ghidra-consensus` |
| `0x8453F121B238CB53` | `0x04BC70B0` | `PED::_BUDDY_REMOVE_PED` | `h,h->` | `0x144BEF2C0` | `rage.tools exe-ghidra-consensus` |
| `0x6ABA2E98BEFAF6EC` | `0x04BC74F0` | `PED::_CANCEL_INSTANTLY_FILL_PED_POPULATION` | `->` | `0x144BEED90` | `rage.tools exe-behaviour-medium` |
| `0xEFD6DB54B79843AA` | `0x04A7F7B0` | `PED::_CANCEL_PED_GAME_ACTION` | `h->` | `0x144ABBC30` | `rage.tools iter2-medium` |
| `0x350ECDB6FA14F4AE` | `0x03C05FA0` | `PED::_CAN_PED_CARRY_ANOTHER_ENTITY` | `h->b` | `0x143C36410` | `rage.tools exe-behaviour-medium` |
| `0x5C4FE9FEF1561534` | `0x04BC7150` | `PED::_CAN_PED_HEAR_TARGET_PED` | `h,h->b` | `0x144BEF220` | `rage.tools listing-guess` |
| `0xFA97E4101A5D2F1E` | `0x04BC7270` | `PED::_CAN_PED_PICK_UP_ENTITY` | `h,h->b` | `0x144BEF070` | `rage.tools exe-ghidra-medium` |
| `0x886750AC410F0141` | `0x04BC7340` | `PED::_CAN_PED_PICK_UP_ITEM` | `h,u64->b` | `0x144BEEEF0` | `rage.tools exe-ghidra-consensus` |
| `0x249E9AA3C3874C8E` | `0x04BC72E0` | `PED::_CAN_PED_PICK_UP_ITEM_BY_HASH` | `h,u32->b` | `0x144BEF020` | `rage.tools exe-ghidra-consensus` |
| `0x421D6E6469061F64` | `0x04BC7420` | `PED::_CAN_PED_SEE_TARGET_ENTITY` | `h,h->b` | `0x144BEEDA0` | `rage.tools exe-behaviour-medium` |
| `0x86791FDDB8F1D6FA` | `0x04BC7530` | `PED::_CHANGE_PED_DEFERRED_VALUE` | `h,u64,b->` | `0x144BEED80` | `rage.tools exe-ghidra-consensus-3` |
| `0x6428F39CE8F198F5` | `0x04BC7620` | `PED::_CHECK_PED_COMBAT_STATE` | `h,i32->b` | `0x144BEECF0` | `rage.tools iter2-medium` |
| `0x63864FBF4E83982E` | `0x04BF2830` | `PED::_CHECK_PED_VEHICLE_STATE` | `h,i32->b` | `0x144C0E320` | `rage.tools exe-ghidra-consensus-3` |
| `0x3F2BDF2ECE34FAD6` | `0x04BC76A0` | `PED::_CLEAN_PED_WEAPON` | `h->` | `0x144BEEC70` | `rage.tools estimate low` |
| `0x61911F28A157AEF7` | `0x04BC7700` | `PED::_CLEAR_ALL_PED_POPULATION` | `b,b,b->` | `0x144BEEC60` | `rage.tools r1-medium` |
| `0xBE805B0AA4322FE8` | `0x04BC7760` | `PED::_CLEAR_ALL_PED_STATES` | `h->` | `0x145BC35D0` | `rage.tools exe-ghidra-consensus` |
| `0xAB23D30A68850FA4` | `0x04BC7850` | `PED::_CLEAR_BUDDY_BLIP` | `h->` | `0x144BEEC30` | `rage.tools exe-ghidra-consensus` |
| `0x7C2F08A9C0A19B60` | `0x04BC78C0` | `PED::_CLEAR_CUSTOM_PHYSICS_FLAG_FOR_PED` | `h->` | `0x144BEEC00` | `rage.tools iter1-medium` |
| `0x0CB02CC860BE597F` | `0x04BC7930` | `PED::_CLEAR_DEFAULT_FLAG_OVERRIDES_FOR_PED` | `h->` | `0x144BEEBB0` | `rage.tools iter1-medium` |
| `0x25AB50A437E9F166` | `0x04BC7990` | `PED::_CLEAR_EXTENDED_FLAG_OVERRIDES_FOR_PED` | `h->` | `0x144BEEB60` | `rage.tools iter1-medium` |
| `0x1C20467F01ED5D89` | `0x04A7FA80` | `PED::_CLEAR_FORCED_FACING` | `h,b,b->` | `0x144ABB950` | `rage.tools iter2-medium` |
| `0x307E2A711E175731` | `0x0445C9E0` | `PED::_CLEAR_GENERATED_SCENARIOS_IN_SCRIPT_AREA` | `i32,i32->` | `0x141B0BF10` | `rage.tools iter2-medium` |
| `0x1A24ECD6B3C636A5` | `0x0445CA30` | `PED::_CLEAR_GENERATED_SCENARIOS_IN_VOLUME` | `i32,b,i32->i32` | `0x145B66760` | `rage.tools iter1-medium` |
| `0x6652173C0D388D13` | `0x04BC7AF0` | `PED::_CLEAR_HAND_TO_HAND_TASK_FLAG` | `h->` | `0x144BEE8A0` | `rage.tools estimate low` |
| `0x38CE207FD2689242` | `0x04BC7B60` | `PED::_CLEAR_IDLE_ATTENTION_TARGETS` | `h->` | `0x144BEE870` | `rage.tools estimate low` |
| `0x879D40B162C2AFA6` | `0x03CCE370` | `PED::_CLEAR_PED_COMBAT_GROUP` | `h->` | `0x143CEA820` | `rage.tools exe-ghidra-consensus` |
| `0x16949799D9A3FD3A` | `0x04BF3760` | `PED::_CLEAR_PED_COMBAT_STANCE` | `h->` | `0x144C0C290` | `rage.tools estimate low` |
| `0x32834DC6E05ECD34` | `0x03CCE3E0` | `PED::_CLEAR_PED_COMBAT_STYLE_MOD` | `h,u32->` | `0x143CEA7E0` | `rage.tools listing-guess` |
| `0x2705DD77A70824A4` | `0x04BC7E00` | `PED::_CLEAR_PED_DESIRED_LOCO_MOTION_TYPE` | `h->` | `0x144BEE720` | `rage.tools listing-guess` |
| `0x213B0A1D34B279B2` | `0x04BC7EE0` | `PED::_CLEAR_PED_MAX_MOVE_BLEND_RATIO` | `h->` | `0x144BEE6F0` | `rage.tools exe-behaviour` |
| `0x759F299DA10575C2` | `0x04BC8010` | `PED::_CLEAR_PED_MELEE_ACTION` | `h,u32->b` | `0x144BEE5E0` | `rage.tools exe-ghidra-medium` |
| `0x5117488EEC420EA9` | `0x04BC7F50` | `PED::_CLEAR_PED_MELEE_ACTION_DISABLE_FLAG` | `h,i32->` | `0x144BEE6A0` | `rage.tools exe-ghidra-medium` |
| `0x9DE5C2D4763927E9` | `0x04BC7FB0` | `PED::_CLEAR_PED_MELEE_ACTION_DISABLE_FLAGS` | `h,u64->` | `0x144BEE650` | `rage.tools exe-behaviour-medium` |
| `0xCF589DFC76C97EBE` | `0x04BC8110` | `PED::_CLEAR_PED_MELEE_RESPONSE_FLAG` | `h,i32->` | `0x144BEE530` | `rage.tools exe-ghidra-consensus` |
| `0xF2E666008D26ABD8` | `0x04BC8190` | `PED::_CLEAR_PED_MELEE_STATE` | `h->` | `0x144BEE500` | `rage.tools exe-ghidra-consensus` |
| `0x30C33E1C061B4932` | `0x04BC8090` | `PED::_CLEAR_PED_MELEE_STYLE_DAMAGE_PACK` | `h,u32,i32->` | `0x144BEE580` | `rage.tools exe-ghidra-consensus-3` |
| `0xE15FC0E50D632A34` | `0x04BC8200` | `PED::_CLEAR_PED_MIN_MOVE_BLEND_RATIO` | `h->` | `0x144BEE4D0` | `rage.tools exe-behaviour` |
| `0xA61F8F084BE6748A` | `0x04BC8270` | `PED::_CLEAR_PED_MOVE_RATE_OVERRIDE` | `h->` | `0x144BEE4A0` | `rage.tools exe-behaviour` |
| `0x778EAF02CB3EEEEB` | `0x04BC82E0` | `PED::_CLEAR_PED_OVERLAY_DAMAGE_BY_ZONE` | `h,i32->` | `0x145E8F4B0` | `rage.tools exe-ghidra-consensus` |
| `0x67CE305FCA5A9DD2` | `0x04BC8360` | `PED::_CLEAR_PED_PATH_PROFILE_OVERRIDE` | `h->` | `0x144BEE450` | `rage.tools exe-ghidra-consensus` |
| `0xD34A375954DCB0DA` | `0x04BC83C0` | `PED::_CLEAR_PED_SPECIFIC_DAMAGE_PACK` | `h,u32,b->` | `0x144BEE440` | `rage.tools exe-behaviour-medium` |
| `0xEBD9415696ACCF5C` | `0x04BC8440` | `PED::_CLEAR_PED_SWEAT` | `h->` | `0x145E8F480` | `rage.tools exe-behaviour` |
| `0x0C6A7F2CD96BA89A` | `0x04BC8510` | `PED::_CLEAR_PED_TARGET_ACTION_DISABLE_MULTIPLE_FLAGS` | `h,u64->` | `0x144BEE3A0` | `rage.tools exe-ghidra-medium` |
| `0xBA5FD42BD0178906` | `0x04BC8570` | `PED::_CLEAR_PED_WALK_STYLE` | `h->` | `0x144BEE330` | `rage.tools exe-behaviour-medium` |
| `0xFDF5C2281251A7EC` | `0x04BC85D0` | `PED::_CLEAR_PED_WEAR_DECALS_BY_ZONE` | `h,i32->` | `0x144BEE2E0` | `rage.tools estimate low` |
| `0x3063EDA694C26A7B` | `0x04BC87E0` | `PED::_CLEAR_POP_CLOCK_TIME_OVERRIDE` | `->` | `0x144BEE1B0` | `rage.tools estimate low` |
| `0xEB0E902B3EDC3D5C` | `0x04BC88E0` | `PED::_CLEAR_SAVED_STAT_CAPS_FOR_PED` | `h->` | `0x144BEE110` | `rage.tools estimate low` |
| `0x08584BD1E6D5028F` | `0x04BC8950` | `PED::_CLEAR_SCRIPTED_PED_STATE` | `h->` | `0x144BEE0E0` | `rage.tools exe-ghidra-consensus-3` |
| `0xBD6EFF58FEBCBE8E` | `0x04BF2A40` | `PED::_CLEAR_SECTION_OF_AI_GROUP` | `h,i32->` | `0x145E8FFB0` | `rage.tools estimate low` |
| `0x99C31C733F25BFC5` | `0x04A7FC40` | `PED::_CLEAR_SPORTS_PED_STATE` | `h->` | `0x144ABB7D0` | `rage.tools exe-ghidra-consensus` |
| `0x8028290CFD9E5C58` | `0x04BC8A50` | `PED::_CLONE_PED_ASYNC` | `h,b,b,u64,b,u64,i32->u64` | `0x144BEDDE0` | `rage.tools iter1-medium` |
| `0x70B3CB8CB7AB82B1` | `0x03CCF930` | `PED::_COUNT_PEDS_IN_COMBAT_WITH_TARGET_OF_FACTION` | `h,i32,u32->i32` | `0x143CE9A50` | `rage.tools exe-behaviour-medium` |
| `0x620D66EB6419777A` | `0x04BC8B40` | `PED::_COUNT_RELATIONSHIP_GROUP_MEMBERS_IN_AREA` | `i32,v3,f32,b->i32` | `0x141B7E7E0` | `rage.tools exe-behaviour-medium` |
| `0x4717A06054BEA8CB` | `0x04BC8BB0` | `PED::_COUNT_RELATIONSHIP_GROUP_MEMBERS_IN_COMBAT_IN_AREA` | `i32,v3,f32,b->i32` | `0x144BEDD50` | `rage.tools exe-behaviour-medium` |
| `0xC66E5C39D8F38065` | `0x04BF31A0` | `PED::_CREATE_ASYNC_PED_INSIDE_VEHICLE` | `h,i32,i32,b,b,b,u64,i32->u64` | `0x144C0C590` | `rage.tools exe-behaviour-medium` |
| `0xAAAFF85ECD474B49` | `0x03CCFF70` | `PED::_CREATE_COMBAT_GROUP` | `u64->` | `0x143CE9810` | `rage.tools exe-ghidra-consensus-3` |
| `0x9E922CE01563A2C8` | `0x04BF3240` | `PED::_CREATE_EMPTY_AI_GROUP` | `->h` | `0x1458742C0` | `rage.tools iter2-medium` |
| `0xA43BF4BA172830DA` | `0x04BC8C80` | `PED::_CREATE_PED_GROUP_WITH_FORMATION` | `u64,i32->h` | `0x144BEDB60` | `rage.tools exe-behaviour-medium` |
| `0x2871A7B6560A108E` | `0x04BC8E80` | `PED::_CREATE_PED_POPULATION_SET` | `u32,v3,f32,b,b,b,u64,b,v2,u64,i32->u64` | `0x14115AA20` | `rage.tools exe-ghidra-consensus-3` |
| `0xCF902F3C2A90438D` | `0x04BC8F60` | `PED::_CREATE_PED_VARIANT` | `u32,v3,f32,b,b,b,u64,b,v2,u64,i32->u64` | `0x144BEDA10` | `rage.tools iter1-medium` |
| `0x0565F19B487129C6` | `0x04BC9040` | `PED::_CREATE_PED_WITH_FLAGS` | `u32,v3,f32,b,b,b,u64,b,v2,u64,i32->u64` | `0x14115AB20` | `rage.tools iter1-medium` |
| `0xB43F5E0F3C2A7E5C` | `0x03C05470` | `PED::_DELETE_GRAVITY_WELL` | `i32,i32->` | `0x143C37520` | `rage.tools exe-behaviour-medium` |
| `0xE41AC3D7E6368A47` | `0x04BC9390` | `PED::_DETACH_VOLUME_FROM_ENTITY` | `i32,h->` | `0x144BED3D0` | `rage.tools listing-guess` |
| `0xDF8B1477D845EC92` | `0x03CD01D0` | `PED::_DID_PED_INITIATE_COMBAT` | `h->b` | `0x14208DD10` | `rage.tools iter2-medium` |
| `0x5885467E66E0494D` | `0x04BC9470` | `PED::_DISABLE_AI_FLAGS` | `h,i32->` | `0x144BED320` | `rage.tools estimate low` |
| `0x4B82B05DFBDE3A99` | `0x044FE320` | `PED::_DISABLE_PED_AMBIENT_INTERACTIONS` | `h,i32->` | `0x1420F4F40` | `rage.tools estimate low` |
| `0xD23837F020F51507` | `0x04BC95F0` | `PED::_DISABLE_PED_HEALTH_RECHARGE` | `h->` | `0x144BED150` | `rage.tools exe-behaviour-medium` |
| `0x3811EA41E678F3BF` | `0x03C054C0` | `PED::_DOES_GRAVITY_WELL_EXIST` | `i32,i32->b` | `0x143C374E0` | `rage.tools exe-behaviour-medium` |
| `0x7BC29BDDF6231CC4` | `0x04BFAB20` | `PED::_DOES_PED_AI_GROUP_SLOT_CONTAIN_HASH` | `h,u32,i32->b` | `0x144BFAD10` | `rage.tools iter2-medium` |
| `0xE986E78B94B9F40F` | `0x04BF37D0` | `PED::_DOES_PED_HAVE_COMBAT_STANCE` | `h->b` | `0x144C0C1C0` | `rage.tools estimate low` |
| `0xE69C8C59E50E965F` | `0x04BC9910` | `PED::_DOES_TRACKED_TARGET_MATCH_ENTITY` | `h,h->b` | `0x144BED010` | `rage.tools estimate low` |
| `0xED711D804A7D349C` | `0x044BDD00` | `PED::_DONT_BLOCK_PED_AMBIENT_LOOK_AT` | `h,b->` | `0x1444F6FB0` | `rage.tools estimate low` |
| `0xEB9443B72FDDEC28` | `0x04BF3530` | `PED::_DO_AI_GROUP_CLEANUP` | `u64,b->` | `0x1458061D0` | `rage.tools iter2-medium` |
| `0xBB80969118514B90` | `0x04BF2B10` | `PED::_EMPTY_AI_GROUP` | `h,b->` | `0x144C0E180` | `rage.tools iter2-medium` |
| `0xCCD4E15ECC8E3A8D` | `0x03CD0370` | `PED::_EMPTY_COMBAT_GROUP` | `u32->` | `0x143CE3B00` | `rage.tools iter1-high` |
| `0xD7E6EB2F7F2ABEB3` | `0x04BF3850` | `PED::_ENABLE_PED_COMBAT_STANCE` | `h,b->` | `0x144C0C180` | `rage.tools iter2-medium` |
| `0xAF4381759A6B481F` | `0x03C07E90` | `PED::_ENABLE_PED_GROUP_INDEPENDENCE` | `h->` | `0x143C34550` | `rage.tools exe-ghidra-consensus` |
| `0xEDFA1696DFAA29EF` | `0x04BC9BA0` | `PED::_FADE_PED_DAMAGE_BY_ZONE` | `h,i32,f32->` | `0x14178F660` | `rage.tools exe-ghidra-consensus-3` |
| `0xA7167B7E74C34F7E` | `0x04BC9C30` | `PED::_FAKE_SET_PED_LOCO_INJURED` | `h,b,f32->` | `0x144BECAA0` | `rage.tools listing-guess` |
| `0x13B739484ECAD9A9` | `0x04BF3930` | `PED::_FIND_BEST_TARGET_FOR_PED` | `h,b->h` | `0x144C0BE30` | `rage.tools iter2-medium` |
| `0xCE9DC6B2D62696E0` | `0x04BC9EA0` | `PED::_FORCE_AI_INCAPACITATION` | `h->b` | `0x144BEC910` | `rage.tools exe-ghidra-medium` |
| `0x8132D53686975CF3` | `0x04BC9E20` | `PED::_FORCE_AI_INCAPACITATION_LIMIT` | `h,i32->` | `0x144BEC960` | `rage.tools estimate low` |
| `0xA2BACC75E3178AAF` | `0x04BCA070` | `PED::_FORCE_PED_DEATH` | `h,h,u32->` | `0x144BEC6F0` | `rage.tools listing-guess` |
| `0xD4074D363491668F` | `0x04BCA200` | `PED::_FORCE_SET_PED_ARMOUR_ON_BODY_PART` | `h,f32,i32,b->` | `0x144BE2490` | `rage.tools exe-ghidra-medium` |
| `0xA68945DD236D8C26` | `0x04BCA450` | `PED::_GET_ACCURACY_AGAINST_LOCAL_PLAYER_MODIFIER` | `h->f32` | `0x144BEC190` | `rage.tools listing-guess` |
| `0x2242CB248FB41555` | `0x04BCA3D0` | `PED::_GET_ACTIVE_PED_BEHAVIOUR_HASH` | `h->i32` | `0x144BEC1D0` | `rage.tools exe-ghidra-consensus-3` |
| `0x96F1441FCF093B9A` | `0x04A82230` | `PED::_GET_BEST_ROUTE_TO_COORD_EXISTS` | `h,v3,f32->b` | `0x144AB40A0` | `rage.tools estimate low` |
| `0x0FCD5772D974C514` | `0x04BCA690` | `PED::_GET_BLOCKING_OF_NON_TEMPORARY_EVENTS` | `h->b` | `0x144BEBDE0` | `rage.tools listing-guess` |
| `0x0C76704333786CA0` | `0x04A822B0` | `PED::_GET_BLOCKING_STATE_IS_IDLE` | `h->b` | `0x144AB4030` | `rage.tools estimate low` |
| `0xABF64623D443A26C` | `0x04BCA760` | `PED::_GET_CHARACTER_BUDDIES` | `h,u64->i32` | `0x142145B10` | `rage.tools iter2-medium` |
| `0x3720BA1186BBC2A9` | `0x04BCA7E0` | `PED::_GET_CHARACTER_CARRYING_ENTITY` | `h->h` | `0x144BEBCA0` | `rage.tools exe-ghidra-medium` |
| `0x21FFB32BF647C197` | `0x04BCA850` | `PED::_GET_CHARACTER_CARRYING_PED` | `h->h` | `0x144BEBC20` | `rage.tools r1-medium` |
| `0x3E488E76D2A7A0E1` | `0x03CD1010` | `PED::_GET_COMBAT_GROUP_DEFINITION` | `i32,u64->b` | `0x143CE3060` | `rage.tools exe-behaviour-medium` |
| `0x2DCDECD1DE3C225A` | `0x03CD1070` | `PED::_GET_COMBAT_GROUP_SIZE` | `u32->u32` | `0x143CE3040` | `rage.tools iter2-medium` |
| `0x4B9A8E71926063E3` | `0x04A82A20` | `PED::_GET_CURRENTLY_HELD_ENTITY` | `h->h` | `0x144AB3490` | `rage.tools iter2-medium` |
| `0x28911C5889C05756` | `0x04BDCF60` | `PED::_GET_CURRENT_DEFENSE_AGAINST_PLAYERS_MODIFIER` | `h->f32` | `0x144BDD840` | `rage.tools exe-behaviour` |
| `0xF5F81D30CBD8EC18` | `0x04BCAAA0` | `PED::_GET_DAMAGE_MODIFIER_FOR_DAMAGE_TYPE` | `h,i32->f32` | `0x144BEB7D0` | `rage.tools exe-behaviour-medium` |
| `0xF2068B9D18FB0D3D` | `0x04BCAB30` | `PED::_GET_DAMAGE_TYPE_PROOF_FOR_PED` | `h,i32->b` | `0x144BEB790` | `rage.tools r1-medium` |
| `0xC2C6F549CEA56D14` | `0x04A82D00` | `PED::_GET_DEGREE_OF_PED_FOCUS_ON_ENTITY` | `h,h,v3,b->f32` | `0x144AB2AB0` | `rage.tools estimate low` |
| `0x060CE1CFB5EC3AE0` | `0x04BCABB0` | `PED::_GET_ENTITY_PED_IS_INTERACTING_WITH` | `h->h` | `0x144BEB6D0` | `rage.tools exe-ghidra-consensus-3` |
| `0x21657BA953693A3B` | `0x03E85540` | `PED::_GET_EQUIPPED_ITEM_KIT_DATA_FOR_PED` | `h->u64` | `0x143EB21E0` | `verified-medium` |
| `0x165C0B56704F11C7` | `0x04BCACA0` | `PED::_GET_EXTENDED_PED_CUFFED_STATE` | `h,b->b` | `0x144BEB610` | `rage.tools exe-ghidra-consensus` |
| `0xB0D3D66927F932D5` | `0x04BCAD20` | `PED::_GET_FIRST_ENTITY_PED_IS_CARRYING` | `h->h` | `0x144BEB5A0` | `rage.tools listing-guess` |
| `0x9F5C423BCDBE8347` | `0x04BCAF80` | `PED::_GET_HAS_PED_EVENT_MEMORY` | `h,i32->b` | `0x144BEB470` | `rage.tools exe-ghidra-medium` |
| `0x516A49E480F6F6A7` | `0x04BCB090` | `PED::_GET_HAS_PED_RECEIVED_EVENT` | `h,i32->b` | `0x144BEB420` | `rage.tools exe-behaviour` |
| `0x07451A88ADFCFC70` | `0x04BCB000` | `PED::_GET_HAS_PED_RECEIVED_EVENT_RECENTLY` | `h,i32,i32->b` | `0x142145AA0` | `rage.tools exe-behaviour-medium` |
| `0xFD2A24DE2B008690` | `0x04BCB1C0` | `PED::_GET_IS_PED_ALLOWED_TO_INTERACT` | `h->b` | `0x144BEB3E0` | `rage.tools exe-ghidra-consensus-3` |
| `0xA1619DB3AB5B9C6B` | `0x03CD2260` | `PED::_GET_IS_PED_ELIGIBLE_FOR_TRACKED_TYPE` | `h,u32->b` | `0x143CE1F20` | `rage.tools estimate low` |
| `0x9E8C9020C250ADBF` | `0x04BCB240` | `PED::_GET_IS_PED_HIGH` | `h->b` | `0x144BEB390` | `rage.tools exe-ghidra-consensus-3` |
| `0x1991F7DB3CDE4539` | `0x04BCB330` | `PED::_GET_IS_PED_INSULTING_PED` | `h,h->b` | `0x144BEB320` | `rage.tools exe-behaviour-medium` |
| `0xEDFEB46DCCEAAF4D` | `0x04BCB2A0` | `PED::_GET_IS_PED_IN_DISPUTE_WITH_PED` | `h,h->b` | `0x1421459E0` | `rage.tools listing-guess` |
| `0x14C1554868ED714E` | `0x04BCB3E0` | `PED::_GET_IS_PED_SAYING_HELLO_TO_PED` | `h,h->b` | `0x144BEB2B0` | `rage.tools exe-behaviour-medium` |
| `0x8822848B713C385E` | `0x03E86040` | `PED::_GET_ITEMSLOT_KIT_FOR_PED` | `h,i32->u32` | `0x143EB12B0` | `verified-high` |
| `0x1BAF6545A8D34CFD` | `0x04BCB520` | `PED::_GET_LAST_VEHICLE_PED_WAS_USING` | `h->h` | `0x142145990` | `rage.tools exe-behaviour-medium` |
| `0x70F28D9770A7C5A7` | `0x044FFC00` | `PED::_GET_LOCAL_PLAYER_IGNORED_BY_ENTITY` | `h->u32` | `0x144517CA0` | `rage.tools estimate low` |
| `0x44A2FA4AF7437839` | `0x04A84C10` | `PED::_GET_NUM_ACTIVE_BULLETS_FOR_PED` | `h->u32` | `0x144AAEC60` | `rage.tools iter2-medium` |
| `0x480901571F47CE59` | `0x04A84B90` | `PED::_GET_NUM_ACTIVE_BULLET_BATCHES_FOR_PED` | `h->u32` | `0x144AAECE0` | `rage.tools iter2-medium` |
| `0x356EA71DCEC88712` | `0x04BCB700` | `PED::_GET_NUM_FREE_SLOTS_IN_PED_POOL` | `->u32` | `0x14057A860` | `verified-high` |
| `0x9E355B979D21B90F` | `0x04BCB750` | `PED::_GET_NUM_RESERVED_AMBIENT_PEDS_DESIRED` | `->u32` | `0x144BEAA10` | `rage.tools listing-guess` |
| `0x887E6440A3E97AAD` | `0x04BCB7A0` | `PED::_GET_NUM_RESERVED_AMBIENT_PEDS_READY` | `->u32` | `0x144BEA9C0` | `rage.tools listing-guess` |
| `0x42FC214F767259A1` | `0x04BCB7F0` | `PED::_GET_OVERHEAD_OFFSET_FOR_PED` | `h->f32` | `0x144BEA970` | `rage.tools exe-ghidra-consensus-3` |
| `0xE8C86614412E22BD` | `0x04BCBB30` | `PED::_GET_PED_BLACKBOARD_AI_HASH` | `h,u32->u32` | `0x144BEA700` | `rage.tools exe-ghidra-medium` |
| `0x67D296BAB670D188` | `0x04BCBBB0` | `PED::_GET_PED_BLACKBOARD_BOOL` | `h,i32->b` | `0x144BEA6A0` | `rage.tools listing-guess` |
| `0xEE704BA1A91A72B2` | `0x04BCBC10` | `PED::_GET_PED_BLACKBOARD_FLOAT` | `h,i32->f32` | `0x144BEA640` | `rage.tools listing-guess` |
| `0x4406F5C340A186E4` | `0x04BCBC80` | `PED::_GET_PED_BLACKBOARD_HASH` | `h,i32->u32` | `0x144BEA5D0` | `rage.tools listing-guess` |
| `0xEA39920003C072AF` | `0x04BCBD00` | `PED::_GET_PED_BLACKBOARD_INT` | `h,i32->i32` | `0x144BEA570` | `rage.tools exe-behaviour` |
| `0x6816C417B7191100` | `0x04BCBE30` | `PED::_GET_PED_BLACKBOARD_SCRIPT_HASH` | `h,i32->u32` | `0x144BEA430` | `rage.tools exe-behaviour` |
| `0x4DDFB6DC7BD01457` | `0x04BCBF10` | `PED::_GET_PED_BLACKBOARD_SCRIPT_TIME` | `h,i32->u32` | `0x144BEA360` | `rage.tools exe-behaviour-medium` |
| `0xBBA013AE1394A641` | `0x04BCC070` | `PED::_GET_PED_BRAWLING_STYLE` | `h->i32` | `0x144BEA210` | `rage.tools listing-guess` |
| `0xBF2AA3CD5056E70C` | `0x03CD2AA0` | `PED::_GET_PED_COMBAT_GOAL` | `h->u32` | `0x143CE1CA0` | `rage.tools exe-behaviour-medium` |
| `0x294D59B6750719B8` | `0x04BCC1B0` | `PED::_GET_PED_CURRENT_FORMATION_INDEX` | `h,h->i32` | `0x144BEA070` | `rage.tools exe-ghidra-consensus-3` |
| `0x239BA7AE13BF1BFB` | `0x04BCC2D0` | `PED::_GET_PED_CURRENT_SPEED` | `h->f32` | `0x144BE9FA0` | `rage.tools exe-ghidra-consensus-3` |
| `0x0174F4B57710012A` | `0x04BCC350` | `PED::_GET_PED_DAMAGE_CLEANLINESS` | `h->i32` | `0x144BE9F30` | `rage.tools listing-guess` |
| `0x5F561C8939A0B416` | `0x04BCC3B0` | `PED::_GET_PED_DEFAULT_ARMOUR_ON_BODY_PART` | `h,i32->f32` | `0x144BE9F10` | `rage.tools iter2-medium` |
| `0x1B308158B82E9C5D` | `0x03CD2C20` | `PED::_GET_PED_DEFENSIVE_SCRIPT_AREA` | `h,b->u32` | `0x143CE1BE0` | `rage.tools exe-behaviour-medium` |
| `0xF87CC96410D19078` | `0x03CD2CA0` | `PED::_GET_PED_DEFENSIVE_VOLUME` | `h,b->i32` | `0x143CE1B90` | `rage.tools listing-guess` |
| `0x14F8F79AA4FE3262` | `0x04BCC440` | `PED::_GET_PED_DESIRED_HEADING` | `h->f32` | `0x144BE9EF0` | `rage.tools exe-behaviour-medium` |
| `0xE9FD50E9639E69CC` | `0x04BCC4C0` | `PED::_GET_PED_DIRT_LEVEL` | `h->f32` | `0x144BE9EB0` | `verified-medium` |
| `0xBC408BA01CA9B0AA` | `0x04BCC540` | `PED::_GET_PED_DRUNK_LEVEL` | `h->i32` | `0x144BE9E70` | `rage.tools exe-behaviour-medium` |
| `0xB91B80B6976DC1F1` | `0x04BCC5C0` | `PED::_GET_PED_FALL_HEIGHT_THRESHOLD` | `h->f32` | `0x144BE9E20` | `rage.tools exe-behaviour-medium` |
| `0x25561F473062A7F5` | `0x04BCC640` | `PED::_GET_PED_FLAG` | `h,i32->b` | `0x144BE9DC0` | `verified-medium` |
| `0xA037B6BDB9712179` | `0x04BCC6A0` | `PED::_GET_PED_GAMEPLAY_RESPONSE_FLAG` | `h,i32->b` | `0x144BE9D60` | `rage.tools iter2-medium` |
| `0x9DD62CE82F48514A` | `0x04BCC800` | `PED::_GET_PED_GRAPPLER` | `h->h` | `0x142145860` | `rage.tools listing-guess` |
| `0xF0290C1C8AC4EA52` | `0x04BCC700` | `PED::_GET_PED_GRAPPLE_ACTION` | `h->i32` | `0x144BE9C70` | `rage.tools exe-ghidra-medium` |
| `0x80307B0A1C8EFD21` | `0x04BCC920` | `PED::_GET_PED_HAS_ANY_CARRIED_ENTITY` | `h,b,b->b` | `0x144BE9B30` | `rage.tools exe-ghidra-medium` |
| `0x9B018BA07C9BDEA3` | `0x04BCC990` | `PED::_GET_PED_HAS_CARRIED_ENTITY_OF_TYPE` | `h,i32->b` | `0x144BE9AE0` | `rage.tools exe-ghidra-consensus-3` |
| `0x8576510E08CD8533` | `0x04BCC9F0` | `PED::_GET_PED_HAS_EVENT_MEMORY_WITHIN_TIME` | `h,i32,i32->b` | `0x144BE9A90` | `rage.tools exe-behaviour-medium` |
| `0xBB4954CB6B81BC0A` | `0x04BCCA80` | `PED::_GET_PED_HAS_INTERACTED_WITH_PLAYER` | `h,i32,i32,i32->b` | `0x142145800` | `rage.tools listing-guess` |
| `0x90E268493C66A2C6` | `0x04BCCB10` | `PED::_GET_PED_HAS_SIMPLE_PLAYER_MEMORY_CHANGED` | `h,i32,i32->b` | `0x1421457B0` | `rage.tools listing-guess` |
| `0x69E888B9B88DD7CB` | `0x04BCCBA0` | `PED::_GET_PED_HEALTH_COMPONENT_VALUE` | `h,i32->f32` | `0x144BE9A70` | `rage.tools exe-ghidra-consensus-3` |
| `0x7B4746AD264EF619` | `0x04BCCC30` | `PED::_GET_PED_HEALTH_STATE` | `h->u32` | `0x144BE9A50` | `rage.tools exe-behaviour-medium` |
| `0x8DEE048BE2B6E330` | `0x04BCCCB0` | `PED::_GET_PED_HEIGHT` | `h->f32` | `0x145E8F3A0` | `verified-high` |
| `0x277BE279758C4C86` | `0x03C0BF10` | `PED::_GET_PED_INTERACTION_ENTITY` | `h->h` | `0x143C2E150` | `rage.tools iter1-medium` |
| `0x4507736D2852C381` | `0x04BCCD30` | `PED::_GET_PED_INTERACTION_PERSONALITY` | `h->i32` | `0x142145770` | `rage.tools listing-guess` |
| `0x73E621B80D6D9247` | `0x04BCCEB0` | `PED::_GET_PED_IS_FOLLOWING_PED` | `h->h` | `0x144BE9980` | `rage.tools exe-behaviour-medium` |
| `0xCA018921C3D2107A` | `0x04BCCFC0` | `PED::_GET_PED_IS_INTERACTING_WITH_ENTITY` | `h->b` | `0x145876EA0` | `rage.tools iter2-medium` |
| `0x1A1EA23ED253F291` | `0x04BCD040` | `PED::_GET_PED_KILLER` | `h,u64->h` | `0x144BE97F0` | `rage.tools exe-ghidra-consensus-3` |
| `0x625203BDE08EB185` | `0x04BCD0D0` | `PED::_GET_PED_KNOCKED_OFF_HAT` | `h->h` | `0x144BE9760` | `rage.tools exe-ghidra-medium` |
| `0xF70DA920004908BA` | `0x04BCD140` | `PED::_GET_PED_KNOWN_LOOT_TABLES` | `h->u64` | `0x142145610` | `rage.tools iter2-medium` |
| `0x9B2B5774602469A3` | `0x04BCD1B0` | `PED::_GET_PED_MAX_ARMOUR_ON_BODY_PART` | `h,i32->f32` | `0x144BE9730` | `rage.tools r1-medium` |
| `0xD02624B2F79FC723` | `0x04BCD240` | `PED::_GET_PED_MAX_BASE_HEALTH` | `h->i32` | `0x144BE9710` | `rage.tools exe-ghidra-medium` |
| `0xC70D608404473FE8` | `0x04BCD3C0` | `PED::_GET_PED_MODE` | `h->i32` | `0x1421455E0` | `rage.tools exe-ghidra-consensus` |
| `0x9272C400555EBD7D` | `0x04BF4750` | `PED::_GET_PED_OWNING_AI_GROUP` | `h->h` | `0x145E8FEE0` | `rage.tools iter2-medium` |
| `0xD7A983AE08CAD2D6` | `0x04BCD540` | `PED::_GET_PED_PERSONALITY` | `h->u32` | `0x1413DF7B0` | `rage.tools exe-behaviour` |
| `0xBE6D5ABED21E81D5` | `0x044BF380` | `PED::_GET_PED_RIDING_VEHICLE` | `h,b->h` | `0x1444F56F0` | `rage.tools iter1-medium` |
| `0xD2089D29DD0ED348` | `0x04BCD700` | `PED::_GET_PED_ROLE` | `h->u32` | `0x144BE9600` | `rage.tools exe-ghidra-consensus-3` |
| `0x8D4CF3094A393F5F` | `0x04BCD780` | `PED::_GET_PED_SEARCH_STATE` | `h->i32` | `0x142145460` | `rage.tools exe-ghidra-consensus` |
| `0x3EBFABE9D5A7677E` | `0x04BCD940` | `PED::_GET_PED_SWEAT` | `h->f32` | `0x142145420` | `rage.tools exe-behaviour` |
| `0x6FC6758E4241EB7C` | `0x04BCDA20` | `PED::_GET_PED_TOTAL_ARMOUR` | `h->f32` | `0x145E8F2C0` | `rage.tools exe-ghidra-consensus-3` |
| `0x086F818A033CB95F` | `0x04BCDAA0` | `PED::_GET_PED_UNDERWATER_BREATH_CONSUMED` | `h->f32` | `0x1421453E0` | `rage.tools iter2-high` |
| `0x25E96F6F9C85BA19` | `0x04BCDB20` | `PED::_GET_PED_UNDERWATER_BREATH_REMAINING` | `h->f32` | `0x145E8F270` | `rage.tools exe-ghidra-consensus-3` |
| `0xF380A6478D1C5B1B` | `0x04A852A0` | `PED::_GET_PED_USABLE_ITEM_STATE` | `h->i32` | `0x144AAE860` | `rage.tools estimate low` |
| `0x63A9D53D4780C66D` | `0x04A85300` | `PED::_GET_PED_USE_ITEM_RECORD_STATE` | `h->i32` | `0x144AAE810` | `rage.tools estimate low` |
| `0x4C68AA237855126A` | `0x04BCDBA0` | `PED::_GET_PED_WETNESS_AMOUNT` | `h->f32` | `0x142145390` | `verified-high` |
| `0x0D0B08D30A857C71` | `0x04BCDC20` | `PED::_GET_PED_WETNESS_LEVEL` | `h->f32` | `0x145E8F230` | `verified-high` |
| `0xEC17EE9CC45CD0F3` | `0x04BCE2A0` | `PED::_GET_POINT_FOR_PED_ITEM_INTERACTION` | `h,u64,b->b` | `0x144BE9210` | `rage.tools iter1-medium` |
| `0xEF631C3EEEA7FB66` | `0x04BCE310` | `PED::_GET_POSITION_IN_FRONT_OF_PED` | `h,f32->v3` | `0x1421451C0` | `rage.tools exe-behaviour-medium` |
| `0x21C0E8FEBFE08354` | `0x04BCE500` | `PED::_GET_ROLE_AREA_AMBIENT_TYPE_OF_PED` | `h->i32` | `0x142145130` | `rage.tools iter2-medium` |
| `0xCBF4A825090C5505` | `0x04BCE650` | `PED::_GET_SCHEDULE_ACTIVITY_OF_PED` | `h->i32` | `0x144BE8FC0` | `rage.tools estimate low` |
| `0x5026F2526045E63E` | `0x04BCE800` | `PED::_GET_SCRIPTED_DYNAMIC_BEHAVIOUR_OF_PED` | `h->i32` | `0x144BE8DB0` | `rage.tools exe-behaviour-medium` |
| `0xFDAB495C21F6C315` | `0x04BCE8E0` | `PED::_GET_SPHERE_AROUND_PED_BONE_VISIBLE` | `h,i32,f32->b` | `0x144BE8CB0` | `rage.tools exe-behaviour-medium` |
| `0x05EEB529A39B2789` | `0x04A85DC0` | `PED::_GET_SPORTS_PED_DATA` | `h,u64->` | `0x144AAC860` | `rage.tools exe-behaviour-medium` |
| `0xBC06F313686F26B2` | `0x04A85E20` | `PED::_GET_SPORTS_PED_FLAG` | `h,i32->b` | `0x144AAC810` | `rage.tools exe-ghidra-medium` |
| `0xA65F76A47DA0922A` | `0x04BCE950` | `PED::_GET_STAMINA_DEPLETION_MULTIPLIER` | `h->f32` | `0x144BE8C40` | `rage.tools listing-guess` |
| `0x09CB540F1897814D` | `0x04BCE9C0` | `PED::_GET_STAMINA_RECHARGE_MULTIPLIER` | `h->f32` | `0x144BE8BD0` | `rage.tools listing-guess` |
| `0xF377EDDFD1720842` | `0x04BCEA30` | `PED::_GET_STORED_ARMOUR_ON_BODY_PART` | `h,i32->f32` | `0x144BE8BB0` | `rage.tools iter2-medium` |
| `0x722A762503ED00B8` | `0x04BCEAC0` | `PED::_GET_TIME_SINCE_PED_LAST_NOTICED` | `h,b->u32` | `0x144BE8B60` | `rage.tools exe-ghidra-consensus` |
| `0xD60941296D371535` | `0x04BDD0D0` | `PED::_GET_TOTAL_PED_DAMAGE_FROM_AI` | `h->f32` | `0x144BDD740` | `rage.tools listing-guess` |
| `0xB35BDC5ED8786CF9` | `0x04BCEC50` | `PED::_HAS_BUDDY_GROUP` | `h->b` | `0x1421450E0` | `rage.tools iter2-medium` |
| `0xD96A260621C6FB4D` | `0x04BCEDA0` | `PED::_HAS_EMOTIONAL_PRESET_LOADED` | `h,i32->b` | `0x144BE8A10` | `rage.tools exe-behaviour-medium` |
| `0x57EBCFE1329660B8` | `0x04BCEE60` | `PED::_HAS_PED_BEEN_ALERTED` | `h->b` | `0x144BE8900` | `rage.tools exe-ghidra-consensus` |
| `0x9EC01035D60317DA` | `0x04BCEEE0` | `PED::_HAS_PED_BEEN_SHOVED_RECENTLY` | `h,i32->b` | `0x144BE8860` | `rage.tools listing-guess` |
| `0x94781DCF48244D67` | `0x04BCEF40` | `PED::_HAS_PED_SHOT_RECENTLY` | `h,f32->b` | `0x144BE8810` | `rage.tools listing-guess` |
| `0x04446F6A2A65B4B4` | `0x04BCEFD0` | `PED::_HAS_RELATIONSHIP_GROUP_PED` | `h,i32->b` | `0x144BE87A0` | `rage.tools exe-behaviour-medium` |
| `0xB178F8B7600A064D` | `0x044BFA80` | `PED::_HAS_STARTED_WEAPON_ACTION` | `h->b` | `0x14192B180` | `rage.tools estimate low` |
| `0xB965429790489BBD` | `0x04BCF050` | `PED::_HOW_DRUNK_IS_PED` | `h->f32` | `0x145E8F180` | `rage.tools iter1-high` |
| `0xD9AFB32292EBFD3B` | `0x04BCF0D0` | `PED::_IN_DOWNED_MOTION_STATE` | `h->b` | `0x144BE8760` | `rage.tools iter1-medium` |
| `0xA5A0127C4208D043` | `0x04BCF2B0` | `PED::_IS_AI_DECISION_FLAG_SET` | `h,i32->b` | `0x144BE84E0` | `rage.tools exe-behaviour-medium` |
| `0x5CA5CEF4405ADB37` | `0x04BF5210` | `PED::_IS_AI_GROUP_SECTION_COMPLETE` | `h,i32->b` | `0x144C079F0` | `rage.tools iter2-medium` |
| `0x8AE0D845F1506E70` | `0x03E8B9D0` | `PED::_IS_ALERTED` | `h->b` | `0x143EA0360` | `rage.tools estimate low` |
| `0xE63EAC6E775AA9B4` | `0x04BCF4C0` | `PED::_IS_BLOODY` | `h->b` | `0x144BE8300` | `verified-medium` |
| `0x4EB19B40E527C81E` | `0x03CD3E60` | `PED::_IS_COMBAT_GOAL_VALID` | `i32->b` | `0x143CE13A0` | `rage.tools exe-behaviour-medium` |
| `0x97604F3347D5F23A` | `0x04BCF6C0` | `PED::_IS_DIRTY` | `h->b` | `0x144BE8170` | `verified-descriptive` |
| `0x58F42912BE725C5A` | `0x04BF5770` | `PED::_IS_EXECUTING_AI_GROUP_SECTION` | `h,i32->b` | `0x144C077E0` | `rage.tools iter1-medium` |
| `0x3FC6097E26843D85` | `0x04BCF7A0` | `PED::_IS_FRIENDLY_WITH_PED` | `h,h,b,b->b` | `0x144BE8140` | `rage.tools exe-behaviour-medium` |
| `0x8DB981B67C2A6B29` | `0x04BCF870` | `PED::_IS_INCAPACITATED` | `h,b,b->b` | `0x144BE8120` | `rage.tools estimate low` |
| `0xAF04EFE13F20E9E6` | `0x03E8BE50` | `PED::_IS_INVESTIGATING` | `h->b` | `0x143EA04F0` | `rage.tools estimate low` |
| `0x4B0F7F64F0F68A14` | `0x04BCF950` | `PED::_IS_LANDING` | `h->u64` | **NOOP** | `rage.tools iter2-stub` |
| `0x20FE5344A5BD5052` | `0x04BCFA60` | `PED::_IS_MUDDY_PED` | `h->b` | `0x144BE80D0` | `rage.tools exe-ghidra-consensus-3` |
| `0x2E7315027B8AAD03` | `0x04BCFBB0` | `PED::_IS_PED_ACTIVE` | `h,i32->b` | `0x140437210` | `rage.tools exe-behaviour-medium` |
| `0x4A3021953243129D` | `0x04BCFC60` | `PED::_IS_PED_AIMING` | `h->b` | `0x144BE8050` | `rage.tools exe-behaviour-medium` |
| `0x1DBE99FD7A931702` | `0x03E8C100` | `PED::_IS_PED_ALERTED` | `h->b` | `0x143EA0360` | `rage.tools estimate low` |
| `0xCC532654BF7AE433` | `0x03E8C080` | `PED::_IS_PED_A_COP` | `h->b` | `0x145DC3680` | `rage.tools exe-ghidra-consensus` |
| `0x77EB5C9408E69D2F` | `0x04BCFE40` | `PED::_IS_PED_BODY_STATE_PRESET_ACTIVE` | `h,u32->b` | `0x142144FD0` | `rage.tools estimate low` |
| `0x4972AD4AA69BCBDB` | `0x04BCFEC0` | `PED::_IS_PED_CLIMBING_LADDER` | `h->b` | `0x142144FA0` | `rage.tools listing-guess` |
| `0x0A8FE2EB4F79373F` | `0x04BCFFC0` | `PED::_IS_PED_COWERING` | `h->u64` | **NOOP** | `rage.tools listing-guess` |
| `0x2C947385734B6018` | `0x04BF5980` | `PED::_IS_PED_DOING_FORCED_ENTRY` | `h,i32->b` | `0x145E8FD80` | `rage.tools exe-behaviour-medium` |
| `0x8056C6514B649B62` | `0x04BD0200` | `PED::_IS_PED_DYING` | `h->b` | `0x142144EC0` | `rage.tools exe-ghidra-medium` |
| `0x10E774DDAF0EDB19` | `0x04BD02E0` | `PED::_IS_PED_EFFECTIVELY_DRUNK` | `h->b` | `0x142144E80` | `rage.tools exe-ghidra-medium` |
| `0x4A3A181499F79EF6` | `0x04BD0260` | `PED::_IS_PED_EFFECT_ACTIVE` | `h->b` | `0x144BE7E30` | `rage.tools iter2-medium` |
| `0xDC00F71BFBAAAB90` | `0x04BD0750` | `PED::_IS_PED_GROUP_ACTIVE` | `h->b` | `0x144BE7B90` | `rage.tools exe-ghidra-medium` |
| `0xD90C8057DCE6B7D1` | `0x04BD0990` | `PED::_IS_PED_HIDING` | `h->b` | `0x142144D70` | `rage.tools estimate low` |
| `0x24A8C3D71998EF09` | `0x04BF6050` | `PED::_IS_PED_INSIDE_VEHICLE_OF_TYPE` | `h,i32->b` | `0x142146480` | `rage.tools exe-behaviour-medium` |
| `0x47C1D415A88864AA` | `0x04BD0D20` | `PED::_IS_PED_INTIMIDATED` | `h->b` | `0x145E8F0E0` | `rage.tools listing-guess` |
| `0xADB747C08A7C562C` | `0x04BD0DA0` | `PED::_IS_PED_INVESTIGATING` | `h->b` | `0x142144C50` | `rage.tools listing-guess` |
| `0xE6F8F3C623772F98` | `0x04BD0B70` | `PED::_IS_PED_IN_NAVIGABLE_WATER` | `h->b` | `0x145E8F150` | `rage.tools listing-guess` |
| `0xAF04EE80F87F8954` | `0x04BD0C70` | `PED::_IS_PED_IN_RANGE_OF_HOSTILE_PED` | `h,v3,f32,b->b` | `0x144BE76A0` | `rage.tools exe-ghidra-medium` |
| `0xDD4463DDB0170BA1` | `0x04BD1020` | `PED::_IS_PED_LYING_DOWN` | `h->b` | `0x144BE7570` | `rage.tools exe-ghidra-consensus-3` |
| `0x103436A0113B31BA` | `0x04BD1120` | `PED::_IS_PED_MELEE_FLAG_SET` | `h,i32->b` | `0x144BE7530` | `rage.tools exe-ghidra-adjudicated` |
| `0xCDD971810F05C6DB` | `0x04BFAAC0` | `PED::_IS_PED_ON_VEHICLE_AND_IDLE` | `h->b` | `0x144BFADB0` | `rage.tools estimate low` |
| `0xEC62D94C3159124C` | `0x04BF5D00` | `PED::_IS_PED_OPERATING_STOLEN_VEHICLE` | `h,h->b` | `0x145E8FD10` | `rage.tools iter2-medium` |
| `0xBF558117C8A3D062` | `0x04BF5DB0` | `PED::_IS_PED_PART_OF_AI_GROUP` | `h->b` | `0x144C06960` | `rage.tools exe-ghidra-consensus-3` |
| `0x379EC409C764E2E7` | `0x04BD1390` | `PED::_IS_PED_PRESSING_HORN` | `h->b` | `0x144BE7370` | `rage.tools exe-ghidra-consensus-3` |
| `0xE635BEA1F614CD7F` | `0x04BD1470` | `PED::_IS_PED_READY_FOR_AMBIENT_TASK` | `h->b` | `0x144BE72C0` | `rage.tools estimate low` |
| `0x0743EC0CBF36EAA5` | `0x04BD15B0` | `PED::_IS_PED_RESPONDING_TO_ANY_EVENT` | `h->b` | `0x144BE71C0` | `rage.tools exe-behaviour-medium` |
| `0x10D1FB2EFD7EC52E` | `0x04BD1730` | `PED::_IS_PED_RIDING_ON_ENTITY` | `h,b->b` | `0x1421449E0` | `rage.tools estimate low` |
| `0x715BFA1C508041A0` | `0x044C0800` | `PED::_IS_PED_RIDING_ON_VEHICLE` | `h->b` | `0x145E53540` | `rage.tools exe-ghidra-consensus-3` |
| `0x72CA8A3B6BECD283` | `0x04BD1830` | `PED::_IS_PED_RUNNING_BEHAVIOUR` | `h->b` | `0x1421449B0` | `rage.tools exe-ghidra-medium` |
| `0x5342057DE5A227FD` | `0x04BD17B0` | `PED::_IS_PED_RUNNING_BEHAVIOUR_OF_TYPE` | `h,u32->b` | `0x144BE7120` | `rage.tools exe-ghidra-medium` |
| `0xEA1AD4B9D17F9CB9` | `0x04BF6340` | `PED::_IS_PED_STEALING_ANY_VEHICLE` | `h->b` | `0x140FD13D0` | `rage.tools exe-ghidra-consensus-3` |
| `0xBE80DABA3149E5B4` | `0x04BF63C0` | `PED::_IS_PED_STEALING_VEHICLE` | `h,h->b` | `0x145E8FBF0` | `rage.tools exe-ghidra-consensus-3` |
| `0x15E6BC7F1F299128` | `0x04BD1B30` | `PED::_IS_PED_TARGETTING_ANYTHING` | `h->b` | `0x144BE7040` | `rage.tools exe-ghidra-medium` |
| `0x85BB783A449A3082` | `0x04BD1BB0` | `PED::_IS_PED_TARGETTING_ENTITY` | `h,h,b->b` | `0x144BE6E70` | `rage.tools exe-behaviour-medium` |
| `0x2F6EB4591092CCC0` | `0x04BF64F0` | `PED::_IS_PED_USING_HAND_ITEM` | `h->b` | `0x144C06550` | `rage.tools estimate low` |
| `0x98D2B14C164B654D` | `0x04BF6570` | `PED::_IS_PED_USING_VEHICLE_RIDE_POINT` | `h,b->b` | `0x142146410` | `rage.tools iter1-medium` |
| `0x17786714AEFDCF83` | `0x04BD1D50` | `PED::_IS_PED_VISIBILITY_TRACKED` | `h->b` | `0x144BE6DF0` | `rage.tools listing-guess` |
| `0x4209689154932E5E` | `0x04BF65E0` | `PED::_IS_PERSISTENT_AI_GROUP_VALID` | `h->b` | `0x145F360D0` | `rage.tools estimate low` |
| `0x65E43BCA5614451F` | `0x04BD2070` | `PED::_IS_RAGDOLL_TIMER_ACTIVE_FOR_PED` | `h->b` | `0x144BE6CE0` | `rage.tools exe-ghidra-consensus-3` |
| `0x3A69476C51AFF0C9` | `0x04BD20F0` | `PED::_IS_REGISTERED_RELATIONSHIP_GROUP` | `i32->b` | `0x144BE6CA0` | `rage.tools exe-behaviour-medium` |
| `0xC74F6C5C007FC0BC` | `0x04BD21D0` | `PED::_IS_RELATIONSHIP_GROUP_ADDED` | `u32->b` | `0x144BE6CA0` | `rage.tools exe-ghidra-adjudicated` |
| `0xC7365979F2453563` | `0x04BD2230` | `PED::_IS_RELATIONSHIP_GROUP_AFFECTING_WANTED_LEVEL` | `i32->b` | `0x144BE6C50` | `rage.tools exe-behaviour-medium` |
| `0x6048892F1BEB51B4` | `0x04BD2290` | `PED::_IS_RESPONDING_TO_EVENTS` | `h->b` | `0x1421448A0` | `rage.tools estimate low` |
| `0x144626C96E5A0634` | `0x04460170` | `PED::_IS_SCENARIO_BLOCKING_AREA_VALID` | `i32->b` | `0x1417883C0` | `rage.tools listing-guess` |
| `0x9F0E5AAAC37EC2B4` | `0x044C0AF0` | `PED::_IS_SPORTS_PED_ACTIVE` | `h,b,b->b` | `0x1444F3EF0` | `rage.tools estimate low` |
| `0x80B98DC511564F4E` | `0x04BF6B30` | `PED::_IS_STREAMED_VEHICLE_ENTRY_REQUEST_LOADED` | `h,u32->b` | `0x144C06280` | `rage.tools iter2-medium` |
| `0x5D521227FB0FD2B6` | `0x044C10F0` | `PED::_LOAD_PED_ITEM_INTERACTION` | `h,i32,u32,i32->i32` | `0x1444F3640` | `rage.tools iter2-medium` |
| `0x75136DAA2702537E` | `0x04BD2670` | `PED::_LOAD_SAVED_STAT_CAPS_FOR_PED` | `h->` | `0x144BE69A0` | `rage.tools estimate low` |
| `0x0F03683D848CC760` | `0x04BF6F90` | `PED::_OVERRIDE_PED_CAN_REMOVE_HELMET` | `h,b->` | `0x144C05C70` | `rage.tools estimate low` |
| `0xE90E5163FC1F8EA4` | `0x04BD2CE0` | `PED::_PED_ADD_TO_RELATIONSHIP_GROUP` | `h,u32,b->` | `0x144BE6600` | `rage.tools iter1-medium` |
| `0x192B8E7233431AB2` | `0x04BD2D60` | `PED::_PED_APPLY_SPEECH_GESTURES` | `h,u32->` | `0x144BE64F0` | `rage.tools exe-ghidra-consensus-3` |
| `0x87B5595CE1FE8BFB` | `0x04BD2DE0` | `PED::_PED_APPLY_SPEECH_RELATIONSHIP` | `h,u32->b` | `0x144BE64B0` | `rage.tools listing-guess` |
| `0xAEAA97FF9C8439D2` | `0x04BD2E60` | `PED::_PED_BLACKBOARD_TRIGGER_EVENT` | `h,u32->` | `0x144BE6440` | `rage.tools exe-ghidra-consensus` |
| `0xD45080B26CA3091B` | `0x04BD2FE0` | `PED::_PED_CLEAR_LOCO_MOTION` | `h->` | `0x144BE6270` | `rage.tools listing-guess` |
| `0x302FF9A2AA99315B` | `0x04BD2EC0` | `PED::_PED_CLEAR_SIMPLE_PLAYER_MEMORY` | `h,i32->` | `0x144BE6400` | `rage.tools exe-ghidra-medium` |
| `0xB74A8687554FAF25` | `0x04BD2F40` | `PED::_PED_EMOTIONAL_PRESET_LOCO_MOTION` | `h,u32,h,i32,i32->` | `0x144BE62B0` | `rage.tools exe-ghidra-consensus` |
| `0xF9862919B940D57E` | `0x04BD3050` | `PED::_PED_GET_MOVE_BLEND_RATIO_FOR_SPEED` | `h,f32->f32` | `0x144BE6210` | `rage.tools exe-ghidra-medium` |
| `0xCA84E292EA0B8CD3` | `0x04BD30F0` | `PED::_PED_SET_INTERACTED_WITH_PLAYER` | `h,i32,i32->` | `0x144BE61C0` | `rage.tools exe-behaviour-medium` |
| `0xFE37866B9CC07C4C` | `0x04BD3170` | `PED::_PED_SET_RECEIVED_EVENT` | `h,i32->` | `0x144BE6180` | `rage.tools exe-behaviour-medium` |
| `0xCBD9917D3B6B3895` | `0x04BD31F0` | `PED::_PED_SET_SIMPLE_PLAYER_MEMORY` | `h,i32->` | `0x144BE6140` | `rage.tools listing-guess` |
| `0x21F60CB9D4B31E8F` | `0x04BD32E0` | `PED::_PED_UNAPPLY_SPEECH_RELATIONSHIP` | `h,u32->` | `0x144BE6100` | `rage.tools exe-ghidra-medium` |
| `0xF686A9B23F1B97C5` | `0x04BD3270` | `PED::_PED_UNREGISTER_THIS_SCRIPT` | `h->` | `0x1458BDCB0` | `rage.tools exe-ghidra-consensus-3` |
| `0xCA87839BF9056B37` | `0x04BD3360` | `PED::_PED_WAS_KILLED_BY_HEADSHOT` | `h->b` | `0x144BE60B0` | `rage.tools listing-guess` |
| `0x5002B783FE5F3AED` | `0x04BD3A00` | `PED::_PUSH_MOOD_ON_PED` | `h,u32->` | `0x145E8F060` | `rage.tools iter2-medium` |
| `0x516322E6F37A93FD` | `0x04BD3A80` | `PED::_PUSH_TEMPORARY_MOOD_ON_PED` | `h,u32->` | `0x144BE5D80` | `rage.tools iter2-medium` |
| `0x2479A6CCC3FDE36C` | `0x03C0FF50` | `PED::_QUERY_PED_ATTACHED_IN_LEFT_HAND` | `h,u64->b` | `0x143C2AA10` | `rage.tools exe-behaviour-medium` |
| `0xE50CC3D9642FC865` | `0x03C0FFC0` | `PED::_QUERY_PED_ATTACHED_IN_RIGHT_HAND` | `h,u64->b` | `0x143C2A890` | `rage.tools exe-behaviour-medium` |
| `0x44A9F41AFDE31DED` | `0x03C10030` | `PED::_QUERY_PED_ITEM_INTERACTION` | `h,u64->` | `0x143C2A5C0` | `rage.tools exe-ghidra-consensus` |
| `0xD8D8F1CE7E5BC02B` | `0x04504830` | `PED::_QUEUE_PED_PLAYER_PROXIMITY_REFRESH` | `h->` | `0x1445148B0` | `rage.tools estimate low` |
| `0xCB94482DD1E29278` | `0x044C1E60` | `PED::_REACT_TO_PED` | `h,h,b,b->` | `0x1444F20F0` | `rage.tools estimate low` |
| `0x5EBF4ADCC6B66A5A` | `0x04BD3B60` | `PED::_RECOGNISE_ENTITY_FOR_PED` | `h,h->` | `0x145B7E740` | `rage.tools estimate low` |
| `0x5C7123A3278C9102` | `0x03CD5830` | `PED::_REGISTER_HATED_TARGETS_IN_AREA` | `h,v3,f32,b->` | `0x143CDF980` | `rage.tools listing-guess` |
| `0x582CE5FAC780410F` | `0x03CD5AA0` | `PED::_REGISTER_PEDS_IN_AREA_AS_TARGETS` | `h,v3,f32,i32,b->` | `0x143CDF570` | `rage.tools exe-behaviour-medium` |
| `0xB31DFDF237EA0F9A` | `0x04BD3C90` | `PED::_REGISTER_PED_EVENT_CALLBACK` | `h,u32,u64->` | `0x144BE5BA0` | `rage.tools exe-ghidra-medium` |
| `0xA5E119F695244DFB` | `0x03CD5B90` | `PED::_REGISTER_TRACKED_PED_TYPE` | `u32->` | `0x143CDF4B0` | `rage.tools estimate low` |
| `0xEA9F883BDDE03F25` | `0x03C10A90` | `PED::_REMOVE_ALWAYS_TRACKED_PED` | `h->b` | `0x143C29FA0` | `rage.tools estimate low` |
| `0xACB7F5570B7A3CA0` | `0x03CD5D50` | `PED::_REMOVE_COMBAT_GROUP` | `u32->` | `0x145DAD550` | `rage.tools iter1-medium` |
| `0xB5420FA979ACD641` | `0x03C10D70` | `PED::_REMOVE_DECISION_MAKER_OVERRIDE` | `h->` | `0x142083710` | `rage.tools exe-behaviour-medium` |
| `0xFE57DAA503C454E7` | `0x04BD3D80` | `PED::_REMOVE_EMOTIONAL_PRESET_FROM_PED` | `h,i32->` | `0x144BE5B40` | `rage.tools exe-behaviour-medium` |
| `0xF3043095112DFF9F` | `0x04BD3DE0` | `PED::_REMOVE_FOLLOWER_FROM_PED` | `h,h,b,b->` | `0x144BE5A90` | `rage.tools estimate low` |
| `0x30F42CC01F24E325` | `0x04BD3EA0` | `PED::_REMOVE_FROM_PED_BLACKBOARD_KEY_LISTENERS` | `h,u64->` | `0x141BED850` | `rage.tools estimate low` |
| `0x604D19A4CFF22B27` | `0x04BD3F60` | `PED::_REMOVE_KNOCKED_OUT_STATE` | `h->` | `0x144BE5A30` | `rage.tools exe-behaviour-medium` |
| `0xAEE011216AFA9AF6` | `0x04BF7ED0` | `PED::_REMOVE_MEMBER_FROM_AI_GROUP` | `h,h,b->` | `0x144C044F0` | `rage.tools exe-behaviour-medium` |
| `0x9F1FFE9FE0A16300` | `0x04BF7E70` | `PED::_REMOVE_MEMBER_FROM_AI_GROUPS` | `h,b->` | `0x144C04560` | `rage.tools exe-ghidra-adjudicated` |
| `0x8D7996B61B2A921B` | `0x04BD3FC0` | `PED::_REMOVE_MOOD_FROM_PED` | `h,u32->` | `0x144BE5A20` | `rage.tools iter1-high` |
| `0xBB6F93202184D4BE` | `0x04BD4040` | `PED::_REMOVE_MOTION_TYPE_ASSET` | `u32,h->` | `0x144BE5970` | `rage.tools listing-guess` |
| `0xACC865CD59098413` | `0x04BD4210` | `PED::_REMOVE_PED_BLACKBOARD_BOOL` | `h,i32->` | `0x144BE5810` | `rage.tools listing-guess` |
| `0xE47FDF45BEEE761A` | `0x04BD4270` | `PED::_REMOVE_PED_BLACKBOARD_FLOAT` | `h,i32->` | `0x144BE57B0` | `rage.tools listing-guess` |
| `0xBDEA986FF1E8C879` | `0x04BD42D0` | `PED::_REMOVE_PED_BLACKBOARD_HASH` | `h,i32->` | `0x144BE57B0` | `rage.tools listing-guess` |
| `0x587EC1987E48ABD7` | `0x04BD4330` | `PED::_REMOVE_PED_BLACKBOARD_INT` | `h,i32->` | `0x144BE57B0` | `rage.tools listing-guess` |
| `0x8AC5E6383DD0BCAC` | `0x04BD4390` | `PED::_REMOVE_PED_BLACKBOARD_TIMER` | `h,i32->` | `0x144BE5750` | `rage.tools exe-behaviour-medium` |
| `0x3AE77C56ACC848DE` | `0x04BD4450` | `PED::_REMOVE_PED_FROM_MOUNT` | `h,b,b->` | `0x144BE55B0` | `rage.tools listing-guess` |
| `0x55F58B62FE399A9B` | `0x04BD4530` | `PED::_REMOVE_PED_STAY_OUT_AREA` | `h,i32->b` | `0x144BE5570` | `rage.tools exe-behaviour-medium` |
| `0x2D24BE0AF354BFB3` | `0x04BD45B0` | `PED::_REMOVE_PED_STAY_OUT_VOLUME` | `h,i32->b` | `0x144BE5520` | `rage.tools listing-guess` |
| `0x2FCC5740A93ADE31` | `0x04BD4630` | `PED::_REMOVE_PED_TRAIT` | `h,u32->` | `0x144BE54E0` | `rage.tools estimate low` |
| `0xC82C0A5EEAC6E363` | `0x04460E80` | `PED::_REMOVE_SCENARIO_BLOCKING_AREA_FROM_SCRIPT_AREA` | `i32->` | `0x144481CB0` | `rage.tools iter2-medium` |
| `0x25568505BB137518` | `0x04460F60` | `PED::_REMOVE_SCENARIO_BLOCKING_VOLUME` | `i32->` | `0x144481C70` | `rage.tools estimate low` |
| `0x134DBE063DED7CF7` | `0x04BF8080` | `PED::_REMOVE_STREAMED_VEHICLE_ENTRY_REQUEST_FOR_PED` | `h,u32->` | `0x144C04460` | `rage.tools r1-medium` |
| `0xC2735C01B8F8163D` | `0x03CD5E70` | `PED::_REMOVE_TARGET` | `h,h->` | `0x143CDF380` | `rage.tools listing-guess` |
| `0xDB77266A4B13AB46` | `0x04BD4750` | `PED::_REMOVE_TEMPORARY_MOOD_FROM_PED` | `h,u32->` | `0x144BE54C0` | `rage.tools iter2-medium` |
| `0x8C75F7D783AEE16E` | `0x03C11790` | `PED::_REPORT_EVENT_TO_PED` | `h,h,h,i32,u32,i32->` | `0x143C29520` | `rage.tools exe-ghidra-consensus` |
| `0x568CC7DB2DA2B00B` | `0x044C2220` | `PED::_REQUEST_AMBIENT_LOOK_AT_FOR_PED` | `h,b->` | `0x1444F1EE0` | `rage.tools estimate low` |
| `0x4C1B2FDA9FA72AB4` | `0x03C119D0` | `PED::_REQUEST_PED_ALL_PROPS_VISIBILITY` | `h,b->` | `0x143C293F0` | `rage.tools iter2-medium` |
| `0xD3DC4A2C27EBE4E7` | `0x03C11A30` | `PED::_REQUEST_PED_ATTACH_SLOT_PROPS_VISIBILITY` | `h,u64,b->` | `0x143C29240` | `rage.tools iter2-medium` |
| `0x8618285D86AEC909` | `0x044C23C0` | `PED::_REQUEST_PED_BEHAVIOUR` | `h,u32->` | `0x1444F1CE0` | `rage.tools iter2-medium` |
| `0x52E66EA0A3C3AA15` | `0x04BD47D0` | `PED::_REQUEST_PED_EMOTIONAL_PRESET` | `h,i32->` | `0x144BE53F0` | `rage.tools listing-guess` |
| `0x13CB5954F167AFCE` | `0x04BD4830` | `PED::_REQUEST_PED_FLINCH_AT_ENTITY` | `h,u32,h,f32->` | `0x144BE50F0` | `rage.tools iter2-medium` |
| `0x06CF752F2E7B4B9C` | `0x04BF8120` | `PED::_REQUEST_PED_TIMED_STATE` | `h,u64,i32->` | `0x144C04330` | `rage.tools exe-ghidra-consensus-3` |
| `0x656E61FC0815DAF4` | `0x04BD4920` | `PED::_REQUEST_PED_VIA_MOTION_TYPE_ASSET` | `u32,h->` | `0x144BE4FE0` | `rage.tools exe-ghidra-consensus` |
| `0x4A65139BDC9381C0` | `0x04A8D5D0` | `PED::_REQUEST_SPORTS_PED_ACTION_AT_COORD` | `h,v3,i32->` | `0x144AA4D30` | `rage.tools estimate low` |
| `0x45B71D2E50847A12` | `0x04BD4B00` | `PED::_RESET_BODY_PART_ARMOUR_FOR_PED` | `h->` | `0x144BE4530` | `rage.tools iter2-medium` |
| `0xDFF0F2C237224174` | `0x03CD60B0` | `PED::_RESET_BUDDY_AREAS` | `h->` | `0x143CDF0B0` | `rage.tools iter2-medium` |
| `0x93FD186DEF384C9D` | `0x04BD4B70` | `PED::_RESET_DAMAGE_TYPE_PROOF_FOR_PED` | `h,i32->` | `0x144BE4500` | `rage.tools r2-medium` |
| `0x6A46AA81E4012DFB` | `0x04BD4BF0` | `PED::_RESET_EFFECT_LEVEL_FOR_PED` | `h,b->` | `0x145E8EEE0` | `rage.tools iter1-medium` |
| `0x17E214FB5D7EA2AD` | `0x04BD4C70` | `PED::_RESET_HEALTH_RECHARGE_FOR_PED` | `h->` | `0x144BE44F0` | `rage.tools iter1-high` |
| `0x1634B203627201D2` | `0x04BD4CE0` | `PED::_RESET_PED_BRAWLING_STYLE` | `h->` | `0x144BE44A0` | `rage.tools exe-behaviour-medium` |
| `0x11F9F41C1A1C8E20` | `0x04BD4D50` | `PED::_RESET_PED_DRUNKNESS` | `h->` | `0x145E8EEC0` | `rage.tools exe-behaviour-medium` |
| `0xA87E58867CC7A463` | `0x04BD4DC0` | `PED::_RESET_PED_GESTURE_ANIMS` | `h->` | `0x144BE4460` | `rage.tools exe-ghidra-consensus` |
| `0x82BB5D1CB8C31D00` | `0x04BD4E30` | `PED::_RESET_PED_INJURY_STATE` | `h->` | `0x144BE4440` | `rage.tools exe-ghidra-consensus` |
| `0xB1F8CF64CD9B6CBB` | `0x04BD4EA0` | `PED::_RESET_PED_INVESTIGATION_PROFILE` | `h->` | `0x144BE4410` | `rage.tools estimate low` |
| `0x2DBA2FFFBC28D8D8` | `0x04BD4F10` | `PED::_RESET_PED_LIMB_HEALTH` | `h->` | `0x144BE4400` | `rage.tools exe-ghidra-consensus-3` |
| `0xB81803F7C1D71069` | `0x04BD4F80` | `PED::_RESET_PED_MAX_INJURY_LEVEL` | `h->` | `0x144BE43F0` | `rage.tools iter2-medium` |
| `0x70B54640DE6D2450` | `0x04BD4FF0` | `PED::_RESET_PED_MELEE_TARGET_RANGE` | `h->` | `0x144BE43B0` | `rage.tools iter2-high` |
| `0x54D7E080B8E64ED9` | `0x04BD5060` | `PED::_RESET_PED_MENTAL_STATE` | `h->` | `0x144BE43A0` | `rage.tools exe-ghidra-consensus` |
| `0xF83F8C7E731618B1` | `0x04BD50D0` | `PED::_RESET_PED_PERCEPTION_PROFILE` | `h->` | `0x145E8EE90` | `rage.tools iter2-medium` |
| `0x102CF7460E47B459` | `0x04469FD0` | `PED::_RESET_PED_SCENARIO_EXIT_BLEND` | `h->` | `0x14446BAF0` | `rage.tools exe-ghidra-consensus` |
| `0x48726646BBCF10AC` | `0x04BD5140` | `PED::_RESET_PED_SENSES_PROFILE` | `h->` | `0x144BE4370` | `rage.tools iter2-medium` |
| `0x76C62781469099DD` | `0x04BD5410` | `PED::_RESET_RECEIVED_DAMAGE_SCALE_FOR_PED` | `h->` | `0x144BE4290` | `rage.tools iter1-medium` |
| `0xE6FAEF125DAE0161` | `0x04BDD190` | `PED::_RESET_TOTAL_PED_DAMAGE_FROM_AI` | `h->` | `0x144BDD6E0` | `rage.tools exe-behaviour` |
| `0xFE4BBB412D32DD2E` | `0x04BD5480` | `PED::_RESET_TUNING_PRESET` | `->` | `0x141D6C090` | `rage.tools iter1-medium` |
| `0x645D354421E46E97` | `0x04BD5610` | `PED::_REVIVE_DYING_PED` | `h->` | `0x144BE3F60` | `rage.tools exe-behaviour-medium` |
| `0x78C7A7C05A6882F3` | `0x04BD57F0` | `PED::_SEND_SIGNAL_TO_PED` | `h,u32->` | `0x144BE3CE0` | `rage.tools exe-ghidra-consensus-3` |
| `0xE899752C3DD99559` | `0x04BD5870` | `PED::_SET_ACCURACY_AGAINST_LOCAL_PLAYER_MODIFIER` | `h,f32->` | `0x144BE3C90` | `rage.tools listing-guess` |
| `0x0CFD5B7FA2B4C3AC` | `0x03C121F0` | `PED::_SET_AI_BLOCKING_FLAGS` | `h,i32->` | `0x143C289B0` | `rage.tools exe-ghidra-consensus-3` |
| `0x2B88CDD863B13AF6` | `0x04A8DD60` | `PED::_SET_AI_PED_TASK_MODE` | `h,i32->` | `0x144AA4680` | `rage.tools exe-ghidra-consensus` |
| `0x67530AF895703165` | `0x04BD5900` | `PED::_SET_ALLOW_AMBIENT_REACTIONS` | `h,b->` | `0x145E8EE30` | `rage.tools exe-ghidra-consensus-3` |
| `0x88C196C67D49FB05` | `0x04BDD250` | `PED::_SET_ALLOW_PED_DAMAGE_MODIFIER_OVERRIDE` | `h,b->` | `0x144BDD6B0` | `rage.tools estimate low` |
| `0xC9B528B5CB1222A6` | `0x04BD59E0` | `PED::_SET_ATTENTION_TARGETS_FOR_PED` | `h,u64->` | `0x144BE3B50` | `rage.tools estimate low` |
| `0x97A08EC5E58CA267` | `0x04BDD2D0` | `PED::_SET_BIT_IN_PED_HEALTH_CONFIG_FLAGS` | `h,i32,b->` | `0x144BDD660` | `rage.tools exe-ghidra-adjudicated` |
| `0x18E46995002AB260` | `0x04BD5A60` | `PED::_SET_BLEEDING_WOUND_EFFECT_ON_PED` | `h,i32,i32,v3,v3,f32->` | `0x144BE3AB0` | `rage.tools exe-behaviour-medium` |
| `0xC753288C9B024633` | `0x04BD5B20` | `PED::_SET_BLOCK_EVENTS_FOR_BUDDY_PEDS` | `h,h,b,b->` | `0x144BE3A00` | `rage.tools estimate low` |
| `0xB60F8316E79B116D` | `0x04BD5BE0` | `PED::_SET_BLOCK_PED_REACTIONS` | `h,b->` | `0x144BE39C0` | `rage.tools estimate low` |
| `0x6D1F986F8011C5A2` | `0x04BD5D10` | `PED::_SET_BLOOD_POOLS_ENABLED_FOR_PED` | `h,b->` | `0x144BE3990` | `verified-medium` |
| `0x13066B13F0A0EA11` | `0x04BD5DF0` | `PED::_SET_BUDDY_STATE` | `h,i32->` | `0x144BE38C0` | `rage.tools exe-behaviour-medium` |
| `0xCFFBC2925714DF35` | `0x04A8E920` | `PED::_SET_CAN_PED_HOLD_SCRIPTED_REACTION` | `h,b->` | `0x144AA3650` | `rage.tools estimate low` |
| `0x969EC4B3DBF5952A` | `0x03CD6AB0` | `PED::_SET_CONTEXT_CONDITION_FOR_PED` | `h,u32->` | `0x145DAD3D0` | `rage.tools estimate low` |
| `0x02B214F5F961220E` | `0x04BDD350` | `PED::_SET_CURRENT_DEFENSE_AGAINST_PLAYERS_MODIFIER` | `h,f32->` | `0x144BDD630` | `rage.tools listing-guess` |
| `0x382010F8E2E729CB` | `0x04BD5FB0` | `PED::_SET_DAMAGE_MODIFIER_FOR_DAMAGE_TYPE` | `h,i32,f32->` | `0x144BE37B0` | `rage.tools exe-behaviour-medium` |
| `0x8260873322470EBB` | `0x04BD60D0` | `PED::_SET_DAMAGE_MODIFIER_FOR_WEAPON` | `h,u32,f32->` | `0x144BE3710` | `rage.tools exe-behaviour-medium` |
| `0x4D29D2CF663C93A0` | `0x04BD6040` | `PED::_SET_DAMAGE_MODIFIER_FOR_WEAPON_GROUP` | `h,u32,f32->` | `0x144BE3770` | `rage.tools exe-behaviour-medium` |
| `0xE25769A7AD5DB275` | `0x04BD6160` | `PED::_SET_DAMAGE_TYPE_DEFENSE_ENABLED` | `h,i32,b->` | `0x144BE36E0` | `rage.tools estimate low` |
| `0x2C5522121E4C41F8` | `0x04BD61E0` | `PED::_SET_DAMAGE_TYPE_ENABLED_FOR_ATTACKER` | `h,i32,b->` | `0x144BE36B0` | `rage.tools r1-medium` |
| `0x7E61DEB7D20A1709` | `0x03C12CC0` | `PED::_SET_DECISION_MAKER_OVERRIDE` | `h,u32->` | `0x142083610` | `rage.tools exe-behaviour-medium` |
| `0x519147A7E5AB0182` | `0x04BD65E0` | `PED::_SET_DISABLE_PED_GROUP_FOLLOW` | `h,b->` | `0x144BE3530` | `rage.tools exe-ghidra-consensus` |
| `0xD5EB02416EA6AA82` | `0x04BD6660` | `PED::_SET_DISABLE_PED_GROUP_FORMATION` | `h,b->` | `0x144BE3500` | `rage.tools estimate low` |
| `0xBF02DDDA499ADDB5` | `0x04BD66E0` | `PED::_SET_DOWNED_DURATION` | `h,f32->` | `0x144BE3480` | `rage.tools estimate low` |
| `0x4BAA8037E4C3064B` | `0x04BD6920` | `PED::_SET_EFFECT_LEVEL_FOR_PED` | `h,f32,b->` | `0x144BE3330` | `rage.tools iter2-medium` |
| `0xBF113FA5B6CEF325` | `0x04BD6A30` | `PED::_SET_ENABLE_BUDDY_MODE` | `h,b->` | `0x144BE3280` | `rage.tools exe-behaviour-medium` |
| `0x4E6F915D5756A313` | `0x04BD6AB0` | `PED::_SET_ENABLE_GROUP_FOLLOW` | `h,b->` | `0x144BE3240` | `rage.tools exe-ghidra-consensus` |
| `0x42048AA32DF5BD8A` | `0x04BD6BF0` | `PED::_SET_ENEMY_ALERT_LEVEL` | `h,i32->` | `0x144BE3140` | `rage.tools estimate low` |
| `0x9BA014F6206A6627` | `0x04BD6C70` | `PED::_SET_ENEMY_AWARENESS_LEVEL` | `h,i32->` | `0x144BE3110` | `rage.tools estimate low` |
| `0x08ADEC6B6C8DF312` | `0x04BD6CF0` | `PED::_SET_ENTITY_VULNERABLE_TO_EXECUTION` | `h,b->` | `0x144BE30E0` | `rage.tools estimate low` |
| `0xB9779FC2E144E599` | `0x04BD6D70` | `PED::_SET_FACTION_ENABLED` | `i32,b->` | `0x144BE3090` | `rage.tools exe-ghidra-consensus-3` |
| `0x2190BED3ECEB9AE7` | `0x04A8F850` | `PED::_SET_FORCED_FACING_ANGLE` | `h,f32,b->` | `0x144AA1FF0` | `rage.tools estimate low` |
| `0x6A27F4C73C40C1A5` | `0x04A8F8B0` | `PED::_SET_FORCED_FACING_COORDS` | `h,v3->` | `0x144AA1F90` | `rage.tools estimate low` |
| `0x1782B2A3176DB5F1` | `0x04A8F920` | `PED::_SET_FORCED_FACING_OBJECT` | `h,h->` | `0x144AA1F10` | `rage.tools estimate low` |
| `0xDFBB931DB8709466` | `0x04BD6E40` | `PED::_SET_FORMATION_AUTO_ASSIGN_POSITION` | `h,b->` | `0x144BE3030` | `rage.tools listing-guess` |
| `0x868F9DEF81AE7A46` | `0x04BD6EA0` | `PED::_SET_FORMATION_MODE` | `h,i32->` | `0x144BE2FD0` | `rage.tools exe-ghidra-consensus` |
| `0xA222228308F4B874` | `0x03E90680` | `PED::_SET_FRIEND_PED_MODE_FLAG` | `h,b->` | `0x143E963A0` | `rage.tools estimate low` |
| `0x90274C7480ABFF2E` | `0x04BD6F00` | `PED::_SET_GLOBAL_PED_BEHAVIOUR_OVERRIDE` | `b->` | `0x144BE2FC0` | `rage.tools exe-ghidra-consensus-3` |
| `0x851C5AEB9521BC54` | `0x04BD7100` | `PED::_SET_GROUP_UPDATE_FORMATION` | `h->` | `0x144BE2E00` | `rage.tools iter1-medium` |
| `0x72E02A6409A77DFF` | `0x04BD7310` | `PED::_SET_INTENSITY_OF_PED_REACTION` | `h,f32->` | **NOOP** | `rage.tools iter2-stub` |
| `0xB6F2FCB5C3519AD7` | `0x04BD7370` | `PED::_SET_INTERACTION_ITEM_FOR_PED` | `h,i32,i32->` | `0x144BE29E0` | `rage.tools estimate low` |
| `0x01FA1D628C520E9D` | `0x04BD73D0` | `PED::_SET_KNOCKED_OUT_STATE` | `h,b,b->` | `0x144BE2880` | `rage.tools exe-ghidra-consensus-3` |
| `0xDAF07979EB8FCFB3` | `0x04BD7450` | `PED::_SET_MAX_HEALTH_RECHARGE_PERCENT` | `h,f32->` | `0x144BE2830` | `rage.tools exe-ghidra-consensus` |
| `0x13F607AA1635F0E1` | `0x04A904F0` | `PED::_SET_MAX_POWER_FOR_SPORTS_PED` | `h,f32->` | `0x144AA1400` | `rage.tools estimate low` |
| `0x1DE2344762D1AE35` | `0x03E90C10` | `PED::_SET_MESH_WETNESS_LOCKED` | `h,b->` | `0x143E96040` | `verified-descriptive` |
| `0xE87223F8BC3B8547` | `0x03E90D20` | `PED::_SET_MISSION_ENTITY_DIRT_LEVEL` | `h,i32,i32->b` | `0x143E95EB0` | `verified-medium` |
| `0x895DCFB4698674C9` | `0x03E90D90` | `PED::_SET_MISSION_ENTITY_DIRT_PRESET` | `h,i32->b` | `0x143E95DF0` | `verified-medium` |
| `0xB51AA43C1C6F19CA` | `0x04BD74E0` | `PED::_SET_MISSION_TUNING_PRESET` | `u32->` | `0x144BE27B0` | `rage.tools iter2-medium` |
| `0x5C14911DCD0BCDF9` | `0x04506D30` | `PED::_SET_MODIFIER_FOR_DRIVER_RECKLESSNESS` | `h,f32->` | `0x1445121E0` | `rage.tools estimate low` |
| `0xCB20DACD0159ED93` | `0x04BD7650` | `PED::_SET_OVERRIDE_PED_DAMAGE_EFFECTS` | `h,b->` | `0x144BE2700` | `rage.tools iter2-medium` |
| `0x2BDC2796D016ECAD` | `0x04BD76D0` | `PED::_SET_OVERRIDE_PED_DAMAGE_PACKS` | `h,b->` | `0x144BE26E0` | `rage.tools exe-ghidra-consensus` |
| `0x4526E32722845699` | `0x04BD77A0` | `PED::_SET_PARTNER_PED_TARGET` | `h,h,b->b` | `0x144BE2610` | `rage.tools estimate low` |
| `0x378F4D204D7A52F1` | `0x04BD7860` | `PED::_SET_PED_ABILITY_PROFILE` | `h,u32->` | `0x144BE25F0` | `rage.tools exe-ghidra-consensus` |
| `0x9B68CBAF97FBC591` | `0x03CD78C0` | `PED::_SET_PED_ACCURACY_PROFILE` | `h,u32->` | `0x14208D9A0` | `rage.tools exe-behaviour` |
| `0x8D4C9CA7B13B15D0` | `0x03CD7940` | `PED::_SET_PED_AI_FLAGS` | `h,i32->` | `0x143CDD7C0` | `rage.tools estimate low` |
| `0xE734F08A346BFE06` | `0x04BD7BF0` | `PED::_SET_PED_BLACKBOARD_BOOL` | `h,i32,b,i32->` | `0x144BE2170` | `rage.tools listing-guess` |
| `0xB0141D42BC83F724` | `0x04BD7C60` | `PED::_SET_PED_BLACKBOARD_FLOAT` | `h,i32,f32,i32->` | `0x144BE2100` | `rage.tools listing-guess` |
| `0x30E9A1F2589D3629` | `0x04BD7CC0` | `PED::_SET_PED_BLACKBOARD_HASH` | `h,i32,i32,i32->` | `0x144BE2090` | `rage.tools listing-guess` |
| `0xB3C09450A0ACFEF3` | `0x04BD7D20` | `PED::_SET_PED_BLACKBOARD_INT` | `h,i32,i32,i32->` | `0x144BE2090` | `rage.tools listing-guess` |
| `0xA65DE3A60F3447F0` | `0x04BD7D80` | `PED::_SET_PED_BLACKBOARD_TIMER` | `h,i32,i32,b->` | `0x144BE2030` | `rage.tools exe-behaviour-medium` |
| `0xF7BC525D02CEA2CF` | `0x04BD7DE0` | `PED::_SET_PED_BLEEDOUT_TIME` | `h,f32->` | `0x144BE1FE0` | `rage.tools exe-ghidra-consensus` |
| `0xD7732A927457C33B` | `0x04BD7E70` | `PED::_SET_PED_BRAWLING_STYLE` | `h,u32->` | `0x1458A90C0` | `rage.tools listing-guess` |
| `0x20881BB60296BC49` | `0x04BD7FF0` | `PED::_SET_PED_CAN_BE_LASSOED` | `h,b->` | `0x144BE1F20` | `rage.tools listing-guess` |
| `0x7407071E26401238` | `0x04BD8070` | `PED::_SET_PED_CAN_BE_PULLED_OUT_OF_VEHICLE` | `h,b->` | `0x144BE1EB0` | `rage.tools estimate low` |
| `0xB296653CEE857CE8` | `0x04BD8500` | `PED::_SET_PED_CAN_USE_COVER` | `h,b->` | `0x144BE19E0` | `rage.tools estimate low` |
| `0x5024FE6DF99FBFD5` | `0x04BD8610` | `PED::_SET_PED_COLLISION_AVOIDANCE_RADIUS` | `h,f32->` | `0x144BE1930` | `rage.tools exe-ghidra-consensus-3` |
| `0x8F444F566DC75C26` | `0x03CD7AC0` | `PED::_SET_PED_COMBAT_BEHAVIOUR` | `h,u32->` | `0x143CDD760` | `rage.tools listing-guess` |
| `0x8CC3E571D2F493D1` | `0x03CD7B40` | `PED::_SET_PED_COMBAT_GOAL` | `h,i32->` | `0x143CDD710` | `rage.tools exe-ghidra-medium` |
| `0xBE1B8DA3428AAFFE` | `0x03CD7BC0` | `PED::_SET_PED_COMBAT_HASH` | `h,u32->` | `0x145DAD260` | `rage.tools iter1-medium` |
| `0x65906998C42CE8FF` | `0x03CD7C40` | `PED::_SET_PED_COMBAT_INFO` | `h,u32->` | `0x143CDD660` | `rage.tools exe-behaviour-medium` |
| `0x82DFA1E171C31EAE` | `0x03CD7EE0` | `PED::_SET_PED_CYLINDER_DEFENSIVE_AREA` | `h,v3,f32,f32,b,b,b->` | `0x143CDD4D0` | `rage.tools exe-behaviour-medium` |
| `0xFE57F85A8AD78DFE` | `0x04BD86D0` | `PED::_SET_PED_DAMAGE_CLEANLINESS` | `h,i32->` | `0x144BE1880` | `rage.tools listing-guess` |
| `0x84A34B66F4F04D1E` | `0x04BDD3E0` | `PED::_SET_PED_DAMAGE_MODIFIER_PROFILE` | `h,u32->` | `0x144BDD610` | `rage.tools exe-ghidra-consensus-3` |
| `0xC1ADE66288E969C9` | `0x04BD8730` | `PED::_SET_PED_DAMAGE_PROFILE` | `h,u32->` | `0x144BE1870` | `rage.tools exe-behaviour-medium` |
| `0xAFD758C5B0C02604` | `0x04BD87B0` | `PED::_SET_PED_DAMAGE_RULE` | `h,u32->` | `0x144BE1830` | `rage.tools exe-behaviour-medium` |
| `0x3E81CFC1C0233E07` | `0x04BD62E0` | `PED::_SET_PED_DAMAGE_TYPE_MODIFIER` | `h,i32,f32->` | `0x144BE3640` | `rage.tools exe-ghidra-consensus-3` |
| `0x762C1D88D60CAC6E` | `0x04BD8830` | `PED::_SET_PED_DEATH_PROFILE` | `h,u32->` | `0x144BE17A0` | `rage.tools estimate low` |
| `0xCC6FFA99B91E0EFC` | `0x03CD8050` | `PED::_SET_PED_DEFENSIVE_AREA_SHAPE` | `h,i32,b,b->` | `0x1418F8340` | `rage.tools exe-behaviour-medium` |
| `0x9BF4C613E7ABDE83` | `0x03CD8180` | `PED::_SET_PED_DEFENSIVE_SPHERE_ATTACHED_TO_ENTITY` | `h,h,v3,f32,b,b->` | `0x143CDD260` | `rage.tools iter1-high` |
| `0x27BE6103257184C7` | `0x03CD8240` | `PED::_SET_PED_DEPRIORITISED_TARGET` | `h,u32->` | `0x143CDD1D0` | `rage.tools estimate low` |
| `0x13334B63760A1852` | `0x04BD8A40` | `PED::_SET_PED_DESIRED_LOCO_MOTION_TYPE` | `h,i32->` | `0x144BE1420` | `rage.tools listing-guess` |
| `0x307E45B8298490C4` | `0x04BD8B40` | `PED::_SET_PED_DOWNED_FLAG` | `h,i32,b->` | `0x144BE13D0` | `rage.tools exe-ghidra-medium` |
| `0x9985AF28452D5CEE` | `0x04BD8BC0` | `PED::_SET_PED_DRIVES_FOR_GROUP` | `h,b->` | `0x144BE12D0` | `rage.tools exe-ghidra-consensus-3` |
| `0xA4FB052CBF9330AA` | `0x04BD8C40` | `PED::_SET_PED_DRUNKNESS` | `h,b,f32->` | `0x145E8EDB0` | `rage.tools listing-guess` |
| `0xCA1DD9726ADFE8A4` | `0x03C15A50` | `PED::_SET_PED_EVENT_REACTIONS_DISABLED` | `h,b->` | `0x143C24870` | `rage.tools estimate low` |
| `0x904A2993EA9F3327` | `0x04BD8CD0` | `PED::_SET_PED_FALL_HEIGHT_THRESHOLD` | `h,f32->` | `0x144BE12A0` | `rage.tools iter2-high` |
| `0x5B0D5C1759968CEC` | `0x04BD8DE0` | `PED::_SET_PED_FORCE_AIM` | `h,b->` | `0x144BE1260` | `rage.tools estimate low` |
| `0x1EA21DD31BB8EA95` | `0x04BD8E60` | `PED::_SET_PED_GAMEPLAY_FLAG` | `h,i32,b,b->` | `0x1421446D0` | `rage.tools estimate low` |
| `0x1E9DC3DD4AF70C88` | `0x04BD8ED0` | `PED::_SET_PED_GAMEPLAY_RESPONSE_FLAG` | `h,i32,b,b->` | `0x144BE11F0` | `rage.tools estimate low` |
| `0x1CE39AED1B36A1F5` | `0x04BD8FC0` | `PED::_SET_PED_GROUND_VEHICLE` | `h,h->` | `0x144BE1080` | `rage.tools exe-behaviour-medium` |
| `0xDC4745A9D456E737` | `0x04BD90D0` | `PED::_SET_PED_HEADSHOT_DAMAGE_MULTIPLIER` | `h,f32->` | `0x144BE1050` | `rage.tools listing-guess` |
| `0x07C52E35B40B2BFB` | `0x04BD91E0` | `PED::_SET_PED_HEALTH_SEGMENT_ENABLED` | `h,i32,b->` | `0x144BE0F90` | `rage.tools exe-ghidra-consensus-3` |
| `0xEA8C9C6AE5A5C392` | `0x04BD9260` | `PED::_SET_PED_HEALTH_SEGMENT_LOCKED` | `h,i32,b->` | `0x144BE0ED0` | `rage.tools exe-ghidra-consensus-3` |
| `0xA2EC0942BAD52D3C` | `0x04BD92E0` | `PED::_SET_PED_INVESTIGATION_PROFILE` | `h,u32->` | `0x144BE0E90` | `rage.tools estimate low` |
| `0xF06F288995004337` | `0x04BD93E0` | `PED::_SET_PED_IS_INTERRUPTIBLE` | `h,b->` | `0x144BE0E10` | `rage.tools estimate low` |
| `0x62B93B18D3732493` | `0x044C3990` | `PED::_SET_PED_ITEM_INTERACTION_OVERRIDE` | `h,u64,b,b->` | `0x1444EDAB0` | `rage.tools iter1-medium` |
| `0xA65A49DF750B91AE` | `0x04BD9460` | `PED::_SET_PED_JUDGEMENT_DIALOGUE_PARAMS` | `h,u32->` | `0x144BE0DC0` | `rage.tools estimate low` |
| `0xF8EFA055DB37D109` | `0x04BD94E0` | `PED::_SET_PED_JUDGEMENT_PERSONALITY` | `h,u32->` | `0x144BE0D90` | `rage.tools exe-ghidra-medium` |
| `0xBFAF3D9680FAF84A` | `0x04BD9560` | `PED::_SET_PED_KEEP_PARTNER_MOTION` | `h,b->` | `0x144BE0D50` | `rage.tools estimate low` |
| `0xEBAC1F71D1A4A2E0` | `0x04BD9660` | `PED::_SET_PED_KNOCKOUT_THRESHOLD` | `h,i32->` | `0x144BE0D30` | `rage.tools exe-ghidra-consensus` |
| `0xFACA287A3CDA126B` | `0x04BD98B0` | `PED::_SET_PED_MAX_INJURY_LEVEL` | `h,i32->` | `0x144BE0C30` | `rage.tools iter2-medium` |
| `0x0B0B2E48F90A640D` | `0x04BD9AE0` | `PED::_SET_PED_MELEE_ABILITY` | `h,u32->` | `0x144BE0AF0` | `rage.tools iter1-medium` |
| `0xC8E38BF83B750BDF` | `0x04BD9C20` | `PED::_SET_PED_MELEE_ACTION` | `h,u32->b` | `0x144BE07A0` | `rage.tools listing-guess` |
| `0x934298353F8068EE` | `0x04BD9B60` | `PED::_SET_PED_MELEE_ACTION_DISABLE_FLAG` | `h,i32->` | `0x141B2D760` | `rage.tools exe-behaviour-medium` |
| `0x4370DDF79A0D1F61` | `0x04BD9BC0` | `PED::_SET_PED_MELEE_ACTION_DISABLE_MASK` | `h,u64->` | `0x144BE0900` | `rage.tools exe-ghidra-medium` |
| `0xD97D0242193AB931` | `0x04BD9CA0` | `PED::_SET_PED_MELEE_ATTACK_TIMER` | `h,v2,u32->` | `0x144BE06F0` | `rage.tools exe-ghidra-consensus` |
| `0x68915BF02FAFDE5E` | `0x04BD9D10` | `PED::_SET_PED_MELEE_MOVESET` | `h,u32,i32->` | `0x144BE0680` | `rage.tools exe-ghidra-consensus-3` |
| `0x00B9ADCF9CDA1D8F` | `0x04BD9D90` | `PED::_SET_PED_MELEE_ONLY` | `h,b->` | `0x144BE0610` | `rage.tools iter1-medium` |
| `0xA57AD1B55EB4E1D8` | `0x04BD9E10` | `PED::_SET_PED_MELEE_REACTION_FLAG` | `h,i32->` | `0x144BE05C0` | `rage.tools exe-ghidra-consensus` |
| `0x3C237D14184A9CF6` | `0x04BD9E90` | `PED::_SET_PED_MELEE_TARGET_RANGE` | `h,f32->` | `0x144BE0560` | `rage.tools exe-ghidra-consensus` |
| `0x49BF8B0B044F142F` | `0x04BD9F20` | `PED::_SET_PED_MELEE_TRIGGER_RANGE` | `h,f32->` | `0x144BE0520` | `rage.tools exe-ghidra-consensus` |
| `0xD4284D0DB6C62766` | `0x04BD9FB0` | `PED::_SET_PED_MIN_INJURY_LEVEL` | `h,i32->` | `0x144BE0510` | `rage.tools iter1-medium` |
| `0xD1E1C64DF6DEA04F` | `0x04BDA0C0` | `PED::_SET_PED_MODE_TYPE` | `h,i32,b->` | `0x144BE0420` | `rage.tools exe-ghidra-medium` |
| `0xB666544A553F11C4` | `0x04BDA1C0` | `PED::_SET_PED_MOTION_FOCUS_ENTITY` | `h,h->` | `0x144BE0370` | `rage.tools estimate low` |
| `0xEE6A12B8EBB94842` | `0x04BDA2A0` | `PED::_SET_PED_PATH_PROFILE` | `h,u32->` | `0x144BE0310` | `rage.tools exe-behaviour-medium` |
| `0x6B61356A2F44E035` | `0x04BDA300` | `PED::_SET_PED_PERCEPTION_PROFILE` | `h,u32->` | `0x145A17CB0` | `rage.tools exe-ghidra-consensus` |
| `0x52D2DBC84749BCF1` | `0x04BDA380` | `PED::_SET_PED_PERSONALITY` | `h,u32->` | `0x145E8ECE0` | `rage.tools listing-guess` |
| `0x6FFAB5DFE61D6A06` | `0x03CD83D0` | `PED::_SET_PED_PLAYER_ALLY` | `h,b->` | `0x143CDCFF0` | `rage.tools estimate low` |
| `0x55B556B1A49A69CE` | `0x03CD8450` | `PED::_SET_PED_PRIORITY_TARGET` | `h,u32->` | `0x143CDCF60` | `rage.tools iter2-medium` |
| `0x12D28EC456982957` | `0x04BDA460` | `PED::_SET_PED_RAGDOLL_ON_COLLISION` | `h,b->` | `0x144BE02D0` | `verified-descriptive` |
| `0x575318448FBD32EA` | `0x04BDA630` | `PED::_SET_PED_ROLE` | `h,i32,i32->` | `0x142144540` | `rage.tools exe-ghidra-consensus` |
| `0x58A5FA329C21404B` | `0x04462270` | `PED::_SET_PED_SCENARIO_EXIT_BLEND` | `h,f32->` | `0x14447EFC0` | `rage.tools exe-ghidra-consensus` |
| `0x98BD55FC51470162` | `0x04BDA6B0` | `PED::_SET_PED_SENSES_PROFILE` | `h,u32->` | `0x144BE0250` | `rage.tools iter2-medium` |
| `0xC86FEA3B3089418C` | `0x044C3A50` | `PED::_SET_PED_SIDE_AIM_DIRECTION` | `h,i32->` | `0x1444EDA30` | `rage.tools estimate low` |
| `0x220270C5B0DFC3A8` | `0x04BDA730` | `PED::_SET_PED_STAMINA_ENABLED` | `h,b->` | `0x144BE01F0` | `rage.tools exe-ghidra-consensus-3` |
| `0x295DD86469A6A4C9` | `0x04BDBA80` | `PED::_SET_PED_SUPPRESS_LOW_LOD_RAGDOLL` | `h,b->` | `0x144BDF340` | `verified-descriptive` |
| `0xAAB2F810D2AA2CDC` | `0x03CD8690` | `PED::_SET_PED_TARGETING_PROFILE` | `h,u32->` | `0x143CDCEC0` | `rage.tools exe-ghidra-consensus-3` |
| `0x75691FE93672D757` | `0x04BDA880` | `PED::_SET_PED_TARGET_ACTION_DISABLE_MASK` | `h,u64->` | `0x144BE00D0` | `rage.tools exe-ghidra-medium` |
| `0x7C3F6121E0BB481D` | `0x03CD8710` | `PED::_SET_PED_TEMPORARY_ACCURACY` | `h,f32,i32->` | `0x143CDCE60` | `rage.tools iter2-medium` |
| `0x8667064CC3AD657D` | `0x03CD87A0` | `PED::_SET_PED_TEMPORARY_SHOOT_RATE` | `h,i32,i32->` | `0x143CDCE10` | `rage.tools exe-ghidra-consensus` |
| `0xAA6EFD3E734DAAC3` | `0x04BDA8E0` | `PED::_SET_PED_TO_DISABLE_RAGDOLL` | `h,b->` | `0x144BE0090` | `rage.tools iter2-medium` |
| `0x150500A642E44E63` | `0x04BDA9C0` | `PED::_SET_PED_VISUAL_WETNESS_RANGE` | `h,f32,f32->` | `0x144BDFF30` | `verified-descriptive` |
| `0x8FF7D24E3A0C8899` | `0x04BDAA60` | `PED::_SET_PED_WALK_STYLE` | `h,u32->` | `0x144BDFEB0` | `rage.tools iter2-high` |
| `0x8F175D3406300A44` | `0x04BDAAC0` | `PED::_SET_PED_WETNESS_AMOUNT` | `h,f32->` | `0x144BDFE50` | `verified-high` |
| `0xFD9C071918446FC4` | `0x04BDABB0` | `PED::_SET_PED_WETNESS_FADE_TARGET` | `h,f32->` | `0x144BDFE10` | `verified-high` |
| `0xEAC984ABE6E8C3C0` | `0x04BDB1A0` | `PED::_SET_PLAYER_GREET_DISABLED_FOR_PED` | `h,i32,i32->` | `0x144BDF870` | `rage.tools listing-guess` |
| `0x30C5016110C16335` | `0x04BDB220` | `PED::_SET_POP_CLOCK_TIME_OVERRIDE` | `i32,i32,i32->` | `0x144BDF840` | `rage.tools estimate low` |
| `0xB9C4B7B3F8775C43` | `0x04BDB270` | `PED::_SET_POP_CONTROL_SPHERE_PED_COUNT` | `i32->` | `0x144BDF830` | `rage.tools estimate low` |
| `0x70D4F90A3421A63B` | `0x04BDB320` | `PED::_SET_PROJECTILE_RANGE_FOR_PED` | `h,u32,f32->` | `0x144BDF760` | `rage.tools estimate low` |
| `0x33850F3023300CD0` | `0x04BDB510` | `PED::_SET_RELATIONSHIP_GROUP_MEMORY_TIME` | `u32,f32->` | `0x144BDF610` | `rage.tools exe-ghidra-medium` |
| `0x0AA5AD4EC65D03A5` | `0x04BDB460` | `PED::_SET_REMOVE_PED_NETWORKED` | `h,i32->` | `0x14190E9E0` | `rage.tools hash-rdr3-community` |
| `0x0309AB028BDB9FDC` | `0x04BDB560` | `PED::_SET_ROBBERY_IGNORES_PED` | `h,b->` | `0x144BDF5C0` | `rage.tools estimate low` |
| `0x3AC3AA15CAAC2F42` | `0x04BDB630` | `PED::_SET_SCRIPT_FORCED_REACTION_FLAG` | `h->` | `0x144BDF570` | `rage.tools estimate low` |
| `0x44BEF7812CAA1D0E` | `0x04BDB6E0` | `PED::_SET_SENSES_RANGE_MULTIPLIER` | `h,f32->b` | `0x144BDF510` | `rage.tools estimate low` |
| `0xD4CD8999683B8ADE` | `0x04BDB770` | `PED::_SET_SHOULD_GROUP_FORMATION_AUTO_ASSIGN` | `h,b->` | `0x144BDF4A0` | `rage.tools iter1-medium` |
| `0x560614D4B5362510` | `0x04BDB7D0` | `PED::_SET_SHOULD_PED_REACT_TO_EVENTS` | `h,b->` | `0x141A47840` | `rage.tools iter1-medium` |
| `0x9E756C70052AED9B` | `0x04A91330` | `PED::_SET_SPORTS_PED_CONTROL_SCALE` | `h,b,f32->` | `0x144AA0020` | `rage.tools estimate low` |
| `0x96FB48A4A6113751` | `0x04A91390` | `PED::_SET_SPORTS_PED_DATA` | `h,u64->` | `0x144A9FFC0` | `rage.tools exe-ghidra-adjudicated` |
| `0xFFE64C367C8FF442` | `0x04A913F0` | `PED::_SET_SPORTS_PED_ENABLED` | `h,b->` | `0x144A9FD50` | `rage.tools exe-ghidra-consensus-3` |
| `0xE56DFA02B0C7B1A4` | `0x04A91450` | `PED::_SET_SPORTS_PED_FLAG` | `h,i32,b->` | `0x144A9FCF0` | `rage.tools exe-behaviour-medium` |
| `0x45F42D03FD7184C4` | `0x04BDBA20` | `PED::_SET_STAGED_PED_FLAG` | `h->` | `0x144BDF370` | `rage.tools listing-guess` |
| `0xD9020AF1FD9C13AF` | `0x04BDB910` | `PED::_SET_STAMINA_REGEN_RATE` | `h,f32->` | `0x144BDF400` | `rage.tools iter1-medium` |
| `0x7D90D2B4E5F7B682` | `0x04BDB9A0` | `PED::_SET_STATE_DECISION_MAKER_OVERRIDE` | `h,b->` | `0x144BDF3C0` | `rage.tools iter1-medium` |
| `0xDBD39D942FA529E0` | `0x04BDBB00` | `PED::_SET_TARGET_PRIORITY_MULTIPLIER` | `h,f32->` | `0x144BDF2B0` | `rage.tools iter1-medium` |
| `0xC8DA141170B917D8` | `0x04BDBB90` | `PED::_SET_TEMPORARY_POP_CONTROL_SPHERE` | `v3,f32,f32->` | `0x144BDF280` | `rage.tools iter1-medium` |
| `0x46EC379F8C4906F8` | `0x04BDD4F0` | `PED::_SET_TOTAL_PED_DAMAGE_FROM_AI` | `h,f32->` | `0x144BDD580` | `rage.tools listing-guess` |
| `0xF14EF1058EFF53D6` | `0x04BDBBF0` | `PED::_SET_TOTAL_PED_DAMAGE_MODIFIER` | `h,f32->` | `0x144BDF250` | `rage.tools iter1-medium` |
| `0x5360C148C87FE2BC` | `0x04BDBC80` | `PED::_SET_WALK_AND_TALK_PARTNER` | `h,h,v3->` | `0x144BDF090` | `rage.tools iter1-medium` |
| `0x5A3D1D7221172CF5` | `0x04BDBD90` | `PED::_SET_WEAPON_GROUP_DAMAGE_BLOCKED` | `h,u32,b->` | `0x144BDF050` | `rage.tools iter1-medium` |
| `0xEAAB194FB3A80D82` | `0x04BDBE60` | `PED::_SHOOT_TRIGGER_AT_COORDS` | `h,v3,b,f32,i32,f32->h` | `0x144BDE9F0` | `rage.tools listing-guess` |
| `0x62F1DE37E51C3AF3` | `0x04BDBF40` | `PED::_SHOULD_PED_DEFER_INTERACTION` | `h,b->b` | `0x1421444B0` | `rage.tools estimate low` |
| `0xBCFB5D1318C82A0E` | `0x04BDC020` | `PED::_SHUN_PLAYER_FOR_TIME` | `h,i32,i32->` | `0x144BDE970` | `rage.tools estimate low` |
| `0xD26887942AEDDDC6` | `0x03C16BE0` | `PED::_SHUTDOWN_PED_BEHAVIOUR` | `h->` | `0x143C23290` | `rage.tools iter1-medium` |
| `0x0C193C41D7E53FD3` | `0x04A95800` | `PED::_START_PED_SCRIPTED_REACTION` | `h,b,i32->` | `0x144A9A9C0` | `rage.tools exe-ghidra-consensus` |
| `0x44AA727631184CF8` | `0x04BDC310` | `PED::_START_PED_WETNESS_EFFECT` | `h->` | `0x144BDE840` | `verified-descriptive` |
| `0x16CFD25ABCDDB94E` | `0x04A95980` | `PED::_STOP_PED_SCRIPTED_REACTION` | `h->` | `0x144A9A800` | `rage.tools exe-ghidra-consensus` |
| `0x485DD97F8E207DDE` | `0x04BDC440` | `PED::_SUPPRESS_PED_EVENT_GROUP` | `h,i32->` | `0x144BDE780` | `rage.tools exe-ghidra-medium` |
| `0xEB91589DF2AD15B8` | `0x04BDC4C0` | `PED::_SUPPRESS_PED_EVENT_TYPE` | `h,i32->` | `0x144BDE6F0` | `rage.tools exe-behaviour-medium` |
| `0x1747ECB9021335F9` | `0x04468AB0` | `PED::_TERMINATE_PED_SCENARIO_PROPS` | `h->b` | `0x14446D5D0` | `rage.tools estimate low` |
| `0xD4EBCC4AF61C873A` | `0x04BDC610` | `PED::_TOGGLE_PLAYER_PED_FLINCH` | `h,v3,f32->` | `0x144BDE000` | `rage.tools listing-guess` |
| `0x7021A23EF6E8E590` | `0x04BDC680` | `PED::_TRIGGER_PED_FLINCH_AT_COORD` | `h,v3,i32->` | `0x144BDDD80` | `rage.tools exe-ghidra-consensus` |
| `0xD23A06ED14825609` | `0x0446A5E0` | `PED::_TRIGGER_PED_ROBBERY_LOOT_TABLE` | `h,u32->` | `0x14446B070` | `rage.tools estimate low` |
| `0x79532B92071E7FE2` | `0x04BDC7C0` | `PED::_UNBLOCK_PED_EVENT_GROUP` | `h,i32->` | `0x144BDDB60` | `rage.tools exe-ghidra-medium` |
| `0x14D76F7A8AFEFF04` | `0x04BDC840` | `PED::_UNBLOCK_PED_EVENT_TYPE` | `h,i32->` | `0x144BDDAD0` | `rage.tools exe-ghidra-medium` |
| `0xEDF5173E2EC6C616` | `0x044CB5D0` | `PED::_UNBLOCK_PED_FLEE_TASK` | `h->` | `0x1444D26E0` | `rage.tools exe-ghidra-consensus-3` |
| `0x6D7347397E589D74` | `0x04BDC8C0` | `PED::_UNBLOCK_PED_GETUP` | `h->` | `0x144BDDAB0` | `rage.tools iter2-high` |
| `0xA69C6CB4B1160F03` | `0x03CD99C0` | `PED::_UNDO_ALL_TRACKED_PED_TYPES` | `->` | `0x143CDB780` | `rage.tools estimate low` |
| `0xC8464BDF931E95A6` | `0x03CD9AA0` | `PED::_UNLINK_TRACKED_PED_TYPE` | `u32->` | `0x143CDB6E0` | `rage.tools estimate low` |
| `0x93245F0797E99747` | `0x044CB6F0` | `PED::_UNLOAD_PED_ITEM_INTERACTION` | `h,i32->` | `0x1444D2600` | `rage.tools exe-ghidra-consensus-3` |
| `0xF2BC1ABE7FE3E12A` | `0x04BDC930` | `PED::_UNREGISTER_ENTITY_WITH_PED` | `h,h->` | `0x145BF56B0` | `rage.tools exe-ghidra-consensus-3` |
| `0xA695E3A53E47CFC5` | `0x04BDC9D0` | `PED::_UNREGISTER_PED_EVENT_CALLBACK` | `h,u32->` | `0x144BDDA40` | `rage.tools iter1-high` |
| `0x859AE38E82B18F59` | `0x04BDCA30` | `PED::_UNRESERVE_AMBIENT_PEDS` | `i32->` | `0x144BDD9D0` | `rage.tools listing-guess` |
| `0x726EE0B6994E3488` | `0x04BDCA80` | `PED::_UPDATE_BLEEDING_WOUND_EFFECT_ON_PED` | `h,f32->` | `0x144BDD960` | `rage.tools exe-ghidra-medium` |
| `0xCFAD082CABF447A9` | `0x04BDCB10` | `PED::_UPDATE_ENTITY_KNOWLEDGE_FOR_PED` | `h,h->` | `0x144BDD910` | `rage.tools estimate low` |
| `0xE651EE13D1357758` | `0x04BDCC30` | `PED::_UPDATE_PED_POPULATION_IN_POP_CONTROL_SPHERE` | `b->` | `0x144BDD900` | `rage.tools exe-ghidra-consensus-3` |
| `0x705DA09365327E60` | `0x04BDCCE0` | `PED::_WAS_PED_ALLOCATED_AS_AMBIENT` | `h->b` | `0x144BDD8D0` | `rage.tools estimate low` |

### `ENTITY` (288 Net-New Verified Natives)

| Hash | RVA | Name | Verified Sig | Impl VA | Previous Confidence |
| :--- | :--- | :--- | :--- | :--- | :--- |
| `0xB23102F044E65382` | `0x03C063A0` | `ENTITY::CLEAR_ENTITY_LAST_DAMAGE_ENTITY` | `h->` | `0x143C36110` | `corroborated` |
| `0x1220024A2C5E21A7` | `0x03C06400` | `ENTITY::CLEAR_ENTITY_LAST_WEAPON_DAMAGE` | `h->` | `0x143C360A0` | `rage.tools model-verified-medium` |
| `0x04C3BBD9F967B74C` | `0x03C06BC0` | `ENTITY::CREATE_MODEL_HIDE` | `v3,f32,u64,b,b->` | `0x143C35920` | `corroborated` |
| `0x65554E822EC9F6F5` | `0x03C06B50` | `ENTITY::CREATE_MODEL_HIDE_EXCLUDING_SCRIPT_OBJECTS` | `v3,f32,u64,b->` | `0x143C35A10` | `corroborated` |
| `0xDF490A53EF4DDE7C` | `0x03C06C30` | `ENTITY::CREATE_MODEL_SWAP` | `v3,f32,u64,u64,b->` | `0x143C358A0` | `corroborated` |
| `0x341ECCCD9DD4E67F` | `0x03C074B0` | `ENTITY::DOES_ENTITY_BELONG_TO_THIS_SCRIPT` | `h->b` | `0x143C35030` | `corroborated` |
| `0x5650E9B5DFB780F2` | `0x03C07570` | `ENTITY::DOES_ENTITY_HAVE_DRAWABLE` | `h->b` | `0x143C35010` | `corroborated` |
| `0x3C9102249E6EBDF6` | `0x03C08EC0` | `ENTITY::GET_CARRIABLE_ENTITY_STATE` | `h->u32` | `0x143C31630` | `corroborated` |
| `0x480B3D4C08C4EA8E` | `0x03C08F20` | `ENTITY::GET_CARRIABLE_FROM_ENTITY` | `i32,i32->b` | `0x143C31620` | `rage.tools layout` |
| `0x9EB040991466AE6B` | `0x03C09720` | `ENTITY::GET_ENTITY_ALBEDO` | `i32,i32,i32->i32` | `0x145BA7A20` | `rage.tools layout` |
| `0x61D7758C9D8ADFC7` | `0x03C09840` | `ENTITY::GET_ENTITY_ANIM_CURRENT_TIME` | `h,i32,i32->f32` | `0x143C31080` | `corroborated` |
| `0x0D0FFA028A20618C` | `0x03C09B60` | `ENTITY::GET_ENTITY_CAN_BE_DAMAGED` | `h->b` | `0x143C30B50` | `corroborated` |
| `0xBB8B4C8AD6921437` | `0x03C0A020` | `ENTITY::GET_ENTITY_HEIGHT` | `h,v3,b,b->f32` | `0x143C300A0` | `corroborated` |
| `0x5F709C16F2C4A451` | `0x03C09FB0` | `ENTITY::GET_ENTITY_HEIGHT_ABOVE_GROUND` | `h,b->f32` | `0x142084E30` | `verified-medium` |
| `0x92E8F3C3EA28A89F` | `0x03C0A3E0` | `ENTITY::GET_ENTITY_MAX_HEALTH` | `h,b->i32` | `0x143C2FDF0` | `verified-high` |
| `0x492847A4521D779D` | `0x03C0A5A0` | `ENTITY::GET_ENTITY_POPULATION_TYPE` | `h->u32` | `0x143C2FD10` | `corroborated` |
| `0x2EDAE1E0ED4ED0A7` | `0x03C0A660` | `ENTITY::GET_ENTITY_QUATERNION` | `v3,u64,u64,u64,u64->` | `0x143C2FAE0` | `rage.tools model-verified` |
| `0x5B4D4934A2E49B9E` | `0x03C0A820` | `ENTITY::GET_ENTITY_SCRIPT` | `h->i32` | `0x143C2F9E0` | `inferred-high` |
| `0xC02617CEB5883C08` | `0x03C0A970` | `ENTITY::GET_ENTITY_SUBMERGED_LEVEL` | `h->f32` | `0x1420849C0` | `corroborated` |
| `0x0BAB99D665EFF0E3` | `0x03C0B060` | `ENTITY::GET_IS_ANIMAL` | `h->b` | `0x142084930` | `corroborated` |
| `0x9F5C8751A026B099` | `0x03C0B3D0` | `ENTITY::GET_IS_PREDATOR` | `h->b` | `0x145887A90` | `rage.tools model-verified-medium` |
| `0x8F9A393434BD93EF` | `0x03C0B6C0` | `ENTITY::GET_LAST_ENTITY_TO_DAMAGE_ENTITY` | `h->h` | `0x143C2E740` | `rage.tools layout` |
| `0xD6BD37C27B33065E` | `0x03C0B950` | `ENTITY::GET_MATCHING_ENTITIES` | `i32,i32,i32,i32,u64,u64->i32` | `0x145B81710` | `corroborated` |
| `0xD3651963B68394E5` | `0x03C0BC90` | `ENTITY::GET_OFFSET_FROM_ENTITY_GIVEN_WORLD_COORDS` | `h,v3->v3` | `0x145B8F700` | `verified-high` |
| `0x4F1ED7B7E7660CD7` | `0x03C0BD10` | `ENTITY::GET_OFFSET_FROM_ENTITY_IN_WORLD_COORDS` | `h,v3->v3` | `0x141B4F130` | `verified-high` |
| `0x2DAFA3BA20273F5A` | `0x03C0BE80` | `ENTITY::GET_PED_INDEX_FROM_ENTITY_INDEX` | `h->h` | `0x143C2E1C0` | `rage.tools model-verified-medium` |
| `0xBFA0B5F8A7AE33B7` | `0x03C0CDE0` | `ENTITY::HAS_ANIM_EVENT_FIRED` | `h,u32->b` | `0x143C2D970` | `corroborated` |
| `0x7F32DC598C4489C7` | `0x03C0CF80` | `ENTITY::HAS_ENTITY_BEEN_DAMAGED_BY_ANY_OBJECT` | `h->b` | `0x143C2D890` | `corroborated` |
| `0xD2AD278166CB163B` | `0x03C0D050` | `ENTITY::HAS_ENTITY_BEEN_DAMAGED_BY_ANY_PED` | `h->b` | `0x143C2D7D0` | `corroborated` |
| `0x219A3BDC96A283D9` | `0x03C0D0B0` | `ENTITY::HAS_ENTITY_BEEN_DAMAGED_BY_ANY_VEHICLE` | `h->b` | `0x143C2D780` | `corroborated` |
| `0xEEBC537984918413` | `0x03C0D1A0` | `ENTITY::HAS_ENTITY_BEEN_DAMAGED_BY_ENTITY` | `h,h,b,b->b` | `0x1420844C0` | `corroborated` |
| `0x394591B3F36240B7` | `0x03C0D220` | `ENTITY::HAS_ENTITY_CLEAR_LOS_TO_COORD` | `h,v3,b,b->b` | `0x143C2D580` | `corroborated` |
| `0xD2DC5E5303200848` | `0x03C0D2C0` | `ENTITY::HAS_ENTITY_CLEAR_LOS_TO_ENTITY` | `h,h,b,b->b` | `0x143C2D500` | `corroborated` |
| `0x38B06F0020E78AE1` | `0x03C0D360` | `ENTITY::HAS_ENTITY_COLLIDED_WITH_ANYTHING` | `h->b` | `0x142084460` | `corroborated` |
| `0x5C8A0210F5D85AB9` | `0x03C0D940` | `ENTITY::IS_ENTITY_AN_OBJECT` | `h->b` | `0x143C2CCA0` | `corroborated` |
| `0xFD16B8E7A1A7CBD9` | `0x03C0D9A0` | `ENTITY::IS_ENTITY_AT_COORD` | `h,v3,v3,b,b,i32->b` | `0x143C2CB80` | `corroborated` |
| `0x7C85D8093FA80FD4` | `0x03C0DA40` | `ENTITY::IS_ENTITY_AT_ENTITY` | `h,h,v3,b,b,i32->b` | `0x143C2CA40` | `corroborated` |
| `0xB24B442EEC7E6F09` | `0x03C0D820` | `ENTITY::IS_ENTITY_A_MISSION_ENTITY` | `h->b` | `0x1420843F0` | `corroborated` |
| `0xD225B15A307E896E` | `0x03C0D880` | `ENTITY::IS_ENTITY_A_PED` | `h->b` | `0x1420843B0` | `corroborated` |
| `0xA03313B33C26950B` | `0x03C0D8E0` | `ENTITY::IS_ENTITY_A_VEHICLE` | `h->b` | `0x142084370` | `corroborated` |
| `0x18AFB44582A4E077` | `0x03C0DDB0` | `ENTITY::IS_ENTITY_DEAD` | `h->b` | `0x142084330` | `corroborated` |
| `0xB68DFF497791C813` | `0x03C0DED0` | `ENTITY::IS_ENTITY_IN_AIR` | `h->b` | `0x142084190` | `corroborated` |
| `0xF5E9E6C1F3D9CB3B` | `0x03C0DF30` | `ENTITY::IS_ENTITY_IN_AREA` | `h,v3,v3,b,b,i32->b` | `0x143C2C550` | `corroborated` |
| `0x53BB98DC221A3EDA` | `0x03C0E0A0` | `ENTITY::IS_ENTITY_IN_WATER` | `h->b` | `0x145B77FC0` | `corroborated` |
| `0x7B9BA9DBEBFE7717` | `0x03C0E260` | `ENTITY::IS_ENTITY_OCCLUDED` | `h->b` | `0x142083B40` | `corroborated` |
| `0x272487E09EC3EA2A` | `0x03C0E320` | `ENTITY::IS_ENTITY_ON_SCREEN` | `h->b` | `0x142083A50` | `corroborated` |
| `0x593B6EB7211B62A3` | `0x03C0E3E0` | `ENTITY::IS_ENTITY_PLAYING_ANIM` | `h,i32,i32,i32->b` | `0x143C2C2E0` | `corroborated` |
| `0x5F09479E79B97520` | `0x03C0E4C0` | `ENTITY::IS_ENTITY_STATIC` | `h->b` | `0x143C2C0C0` | `corroborated` |
| `0xB3C37BDC65DCFB59` | `0x03C0E5A0` | `ENTITY::IS_ENTITY_TOUCHING_ENTITY` | `h,h->b` | `0x14154EA70` | `corroborated` |
| `0x21468974D51C1437` | `0x03C0E610` | `ENTITY::IS_ENTITY_TOUCHING_MODEL` | `h,u64->b` | `0x143C2BF30` | `corroborated` |
| `0xBE5526B5EF621C25` | `0x03C0E6F0` | `ENTITY::IS_ENTITY_UPSIDEDOWN` | `h->b` | `0x143C2BE70` | `corroborated` |
| `0x1880CDE50DEC38DB` | `0x03C0E750` | `ENTITY::IS_ENTITY_VISIBLE_TO_SCRIPT` | `h->b` | `0x143C2BE50` | `corroborated` |
| `0x6AB078F6E00BBE28` | `0x03C0ED20` | `ENTITY::IS_MAP_ENTITY_PINNED` | `i32->b` | `0x143C2BB40` | `corroborated` |
| `0x75B661AD90CF97DA` | `0x03C0FA70` | `ENTITY::PIN_CLOSEST_MAP_ENTITY` | `u64,v3,i32->i32` | `0x1419F44C0` | `corroborated` |
| `0x6188D2D66A786EC4` | `0x03C0FBB0` | `ENTITY::PLACE_ENTITY_ON_GROUND_PROPERLY` | `h,b->b` | `0x145A19A90` | `corroborated` |
| `0x8909DEC5C0C7567A` | `0x03C11140` | `ENTITY::REMOVE_MODEL_HIDE` | `v3,f32,u64,b->` | `0x143C299B0` | `corroborated` |
| `0x5EB347E87DB1E3D9` | `0x03C111B0` | `ENTITY::REMOVE_MODEL_SWAP` | `v3,f32,u64,u64,b->` | `0x143C29970` | `corroborated` |
| `0xA1F17A1773FC3294` | `0x03C12190` | `ENTITY::SCRIPT_OVERRIDE_ENTITY_LOOT_TABLE_PERMANENT` | `h,u32->b` | `0x1458CA5D0` | `corroborated` |
| `0x057706287F9B98BB` | `0x03C12930` | `ENTITY::SET_CAN_AUTO_VAULT_ON_ENTITY` | `h,b->` | `0x143C28450` | `corroborated` |
| `0xF706C3B3DB512D59` | `0x03C129F0` | `ENTITY::SET_CAN_CLIMB_ON_ENTITY` | `h,b->` | `0x143C28400` | `corroborated` |
| `0xF7D1A79123E63D77` | `0x03C12F00` | `ENTITY::SET_ENTITY_AS_MISSION_ENTITY` | `h,b,b->` | `0x141852B70` | `corroborated` |
| `0x79B61FEAF10E504E` | `0x03C132B0` | `ENTITY::SET_ENTITY_CAN_BE_DAMAGED_BY_RELATIONSHIP_GROUP` | `h,b,u32->` | `0x143C27CC0` | `corroborated` |
| `0xD7B2F04892F60CD1` | `0x03C13370` | `ENTITY::SET_ENTITY_CAN_BE_TARGETED_WITHOUT_LOS` | `h,b->` | `0x145DAAA60` | `corroborated` |
| `0xBEA94C66007C50AC` | `0x03C133D0` | `ENTITY::SET_ENTITY_CAN_ONLY_BE_DAMAGED_BY_SCRIPT_PARTICIPANTS` | `h,b->` | **NOOP** | `rage.tools exe-behaviour+list-medium` |
| `0xBB34DE76F5A2E8F3` | `0x03C14430` | `ENTITY::SET_ENTITY_IS_TARGET_PRIORITY` | `h,b->` | `0x143C26840` | `corroborated` |
| `0xE2F865451423ED79` | `0x03C14580` | `ENTITY::SET_ENTITY_LIGHTS` | `h,b->` | `0x145EFB3B0` | `rage.tools iter1-official` |
| `0x92685101D5F8B3BF` | `0x03C147F0` | `ENTITY::SET_ENTITY_MAX_SPEED` | `h,f32->` | `0x143C26380` | `rage.tools model-verified` |
| `0x7C4165E239B1A688` | `0x03C148C0` | `ENTITY::SET_ENTITY_NOWEAPONDECALS` | `h,b->` | `0x143C26290` | `corroborated` |
| `0xCF6A2BCFB8CA6797` | `0x03C14980` | `ENTITY::SET_ENTITY_ONLY_DAMAGED_BY_PLAYER` | `h,b->` | `0x143C261F0` | `corroborated` |
| `0x0F522EFB93E0955D` | `0x03C149E0` | `ENTITY::SET_ENTITY_ONLY_DAMAGED_BY_RELATIONSHIP_GROUP` | `h,b,u32->` | `0x143C26190` | `corroborated` |
| `0x9FBD092A5F0B2ED2` | `0x03C14B60` | `ENTITY::SET_ENTITY_RENDER_SCORCHED` | `h,b->` | `0x143C26130` | `rage.tools model-verified-medium` |
| `0xC9AB631CDA6A22BD` | `0x03C12F70` | `ENTITY::SET_PED_AS_NO_LONGER_NEEDED` | `u64->` | `0x141556AA0` | `corroborated` |
| `0x79216EA6879A6E26` | `0x03C17410` | `ENTITY::STOP_ENTITY_ANIM` | `h,i32,i32,f32->` | `0x143C22710` | `corroborated` |
| `0x6C00D67ECAB9054D` | `0x03C18650` | `ENTITY::WOULD_ENTITY_BE_OCCLUDED` | `u64,v3,b->b` | `0x141DC2AE0` | `corroborated` |
| `0x8800EF23D36DDD49` | `0x04A7E270` | `ENTITY::_ADD_ENTITY_CLEANUP_HANDLE` | `u64->` | **NOOP** | `rage.tools iter2-stub` |
| `0xCB597BC119FC3BCE` | `0x03C046A0` | `ENTITY::_ADD_ENTITY_TAG` | `h,i32->` | `0x143C38D70` | `rage.tools exe-behaviour-medium` |
| `0xE949D65FD9A8E239` | `0x03C04700` | `ENTITY::_ADD_ENTITY_TO_CARRIABLE_ENTITY_LIST` | `h,h,i32->` | `0x143C38C90` | `rage.tools iter2-medium` |
| `0xAFC7210CE526DD54` | `0x03C04830` | `ENTITY::_ADD_ENTITY_TRACKING_TRAILS` | `h->` | `0x143C38B20` | `rage.tools listing-guess` |
| `0x6B50ABCAE5A23505` | `0x04BC6DC0` | `ENTITY::_BLOCK_ENTITY_INTERACTION` | `h,b->` | `0x144BEF3C0` | `rage.tools estimate low` |
| `0x0BB4E5BDAF5B995F` | `0x03C05DD0` | `ENTITY::_BLOCK_ENTITY_INTERACTIONS` | `b->` | `0x143C36720` | `rage.tools estimate low` |
| `0xB5E624F346D66A30` | `0x03C06000` | `ENTITY::_CLEAR_CARRIABLE_ENTITY_SOCKETS` | `h->` | `0x143C363C0` | `rage.tools iter2-medium` |
| `0x1EF22F2F686C14C4` | `0x03C06100` | `ENTITY::_CLEAR_ENTITY_INTERACTION_BLIP` | `h->` | `0x143C36350` | `rage.tools iter2-medium` |
| `0x90AC4FB7C2836E4D` | `0x03C06160` | `ENTITY::_CLEAR_ENTITY_INTERACTION_CONTEXT` | `h->` | `0x143C36300` | `rage.tools iter2-medium` |
| `0x71510E0E24F643D8` | `0x03C061C0` | `ENTITY::_CLEAR_ENTITY_INTERACTION_SLOT_ANIM` | `h,i32->` | `0x143C362B0` | `rage.tools exe-ghidra-consensus` |
| `0x5F1BAD05D88F4B02` | `0x03C06220` | `ENTITY::_CLEAR_ENTITY_INTERACTION_SLOT_MODE` | `h,i32->` | `0x143C36260` | `rage.tools exe-ghidra-consensus` |
| `0xD92FEE40335611E3` | `0x03C06280` | `ENTITY::_CLEAR_ENTITY_INTERACTION_SLOT_PROMPT` | `h,i32->` | `0x143C36210` | `rage.tools exe-ghidra-consensus` |
| `0x19438C0E76A3F5C0` | `0x03C062E0` | `ENTITY::_CLEAR_ENTITY_INTERACTION_SLOT_TYPE` | `h,i32->` | `0x143C361C0` | `rage.tools exe-ghidra-consensus` |
| `0x31FE5F2E6D38E5A1` | `0x03C06340` | `ENTITY::_CLEAR_ENTITY_INTERACTION_VARIANT` | `h->` | `0x143C36180` | `rage.tools r1-medium` |
| `0x3A650F2D87854D7D` | `0x03E830F0` | `ENTITY::_CLEAR_PROMPT_CHARACTER_FOR_ENTITY` | `h->` | `0x143EB8780` | `rage.tools estimate low` |
| `0x769471CF0B53E802` | `0x03E83150` | `ENTITY::_CLEAR_PROMPT_CHARACTER_HASH_FOR_ENTITY` | `h->` | `0x143EB8730` | `rage.tools estimate low` |
| `0x8AFBFE47C719B4D7` | `0x03C065F0` | `ENTITY::_CLEAR_SCRIPT_ENTITY_INTERACTION_TARGET` | `h->` | `0x143C35F90` | `rage.tools iter2-medium` |
| `0xCDE1A593D6456087` | `0x03C06D60` | `ENTITY::_CREATE_TRACK_TRAIL_FOR_ENTITY` | `h,u32,b,f32,f32,b,f32,f32,f32,f32,b,b->b` | `0x143C35520` | `rage.tools exe-ghidra-medium` |
| `0x50E65678F2F24D49` | `0x03C06F40` | `ENTITY::_DELETE_CARRIABLE` | `u64->` | `0x143C35470` | `rage.tools listing-guess` |
| `0x18DF83E9A16B15F6` | `0x03C06F90` | `ENTITY::_DELETE_ENTITY_DEFERRED` | `h->` | `0x143C353D0` | `rage.tools exe-ghidra-consensus` |
| `0x918BC0E7BB2C0EA6` | `0x03C078D0` | `ENTITY::_DOES_SIZE_OF_ENTITY_ON_SCREEN_EXCEED` | `h,f32->b` | `0x143C34DE0` | `rage.tools exe-behaviour-medium` |
| `0xF272CA4D7752933E` | `0x03C07940` | `ENTITY::_DOES_THREAD_OWN_THIS_ENTITY` | `h->b` | `0x141400AE0` | `rage.tools listing-guess` |
| `0x7CD027BC15860A21` | `0x03C08000` | `ENTITY::_ENSURE_ENTITY_IS_HIGH_PRIORITY` | `h,b,b->` | `0x143C344D0` | `rage.tools estimate low` |
| `0x8F48D5374B35B565` | `0x03C08070` | `ENTITY::_ENTITY_GET_DAMAGE_STATE` | `h->i32` | `0x143C34480` | `rage.tools estimate low` |
| `0x81BB2A5FADF18311` | `0x03C080D0` | `ENTITY::_ENTITY_IS_IN_ANY_SCRIPTED_SCENE` | `h->b` | `0x143C34190` | `rage.tools estimate low` |
| `0xDFBDBA6EC647BCFA` | `0x03C08130` | `ENTITY::_ENTITY_IS_RENDER_TARGET_OF_TYPE_READY` | `h,i32->b` | `0x143C34180` | `rage.tools estimate low` |
| `0x3197B0F710D26128` | `0x03C087E0` | `ENTITY::_FIND_ENTITY_LOOTING_PED` | `h->h` | `0x143C32970` | `rage.tools listing-guess` |
| `0xE3BB330878F7692A` | `0x04BCA4D0` | `ENTITY::_GET_ALL_ENTITIES_THAT_DAMAGED_ENTITY` | `h,u64,i32->` | `0x144BEC130` | `rage.tools exe-behaviour-medium` |
| `0x19ABD85B91CEBB7D` | `0x03C08B10` | `ENTITY::_GET_ALL_ENTITIES_WITH_TAG` | `i32,u64,i32,u64->u64` | `0x143C32140` | `rage.tools exe-behaviour-medium` |
| `0x80A59E1951907606` | `0x03C08C20` | `ENTITY::_GET_ARE_ANY_ENTITY_LIGHTS_ON` | `h->b` | `0x141533080` | `rage.tools iter1-medium` |
| `0xB40DF5812D83D419` | `0x03C08DF0` | `ENTITY::_GET_CARRIABLE_ENTITY_CARRY_TYPE` | `h->i32` | `0x1420851C0` | `rage.tools exe-behaviour-medium` |
| `0x69BBC28AFCC0AD86` | `0x03C08E50` | `ENTITY::_GET_CARRIABLE_ENTITY_LIST_FROM_PED` | `h,i32,u32->u64` | `0x143C31670` | `rage.tools exe-behaviour-medium` |
| `0x1B73B694CB0FF758` | `0x03C09480` | `ENTITY::_GET_CURRENT_OPTIMAL_CARRY_CONFIG` | `h,i32->i32` | `0x143C31250` | `rage.tools exe-ghidra-medium` |
| `0xF9ACE1E1A64A83B4` | `0x03C096B0` | `ENTITY::_GET_ENTITIES_NEAR_POINT` | `v3,f32,i32,i32->i32` | `0x141331700` | `rage.tools listing-guess` |
| `0xD0BFF476779E8E5E` | `0x03C09780` | `ENTITY::_GET_ENTITY_ALL_IN_VOLUME` | `i32,i32,i32->i32` | `0x145B816E0` | `rage.tools exe-ghidra-medium` |
| `0x191D55E268D66BAE` | `0x03C09A00` | `ENTITY::_GET_ENTITY_APPEARANCE_HASH` | `h->u32` | `0x143C30CD0` | `rage.tools iter2-medium` |
| `0x87A9219D7F7F889B` | `0x03C09BC0` | `ENTITY::_GET_ENTITY_CARRYING_FLAG` | `h,u64->b` | `0x143C30AC0` | `rage.tools listing-guess` |
| `0xB3F771DE11164B26` | `0x03C09C30` | `ENTITY::_GET_ENTITY_COLLIDING_ENTITY` | `h,u64,u64->b` | `0x142085090` | `rage.tools exe-behaviour-medium` |
| `0xD13F5B71C9A1B7B0` | `0x03C09D80` | `ENTITY::_GET_ENTITY_DAMAGE_FROM_ENTITY` | `h,h->f32` | `0x143C30A30` | `rage.tools exe-behaviour` |
| `0x5DC1ECAACB63CB15` | `0x03C09E00` | `ENTITY::_GET_ENTITY_FACTION` | `h->i32` | `0x142085000` | `rage.tools exe-behaviour-medium` |
| `0x32B9C4778D77BFAA` | `0x03C0A0B0` | `ENTITY::_GET_ENTITY_INTERACTING_ENTITY` | `h->h` | `0x143C2FFD0` | `rage.tools exe-ghidra-consensus-3` |
| `0xBA0B3E22173F9FD0` | `0x03C0A120` | `ENTITY::_GET_ENTITY_INTERACTION_ACTIVE` | `h,i32->b` | `0x142084DC0` | `rage.tools estimate low` |
| `0x84E5854E21FEB0E7` | `0x03C0A180` | `ENTITY::_GET_ENTITY_INTERACTION_ENABLED` | `h,i32->b` | `0x143C2FF70` | `rage.tools exe-behaviour-medium` |
| `0x06E02A93249AE9DD` | `0x03C0A1E0` | `ENTITY::_GET_ENTITY_ITEM_HAS_FLAGS` | `h,u64->b` | `0x142084D30` | `rage.tools exe-ghidra-medium` |
| `0x2DAD857725B788D7` | `0x03C0A250` | `ENTITY::_GET_ENTITY_LABEL_HASH` | `h->i32` | `0x143C2FF20` | `rage.tools exe-ghidra-adjudicated` |
| `0x5BEB396E809C3855` | `0x03C0A2B0` | `ENTITY::_GET_ENTITY_LOCAL_BOUNDING_BOX` | `h,u64,u64->` | `0x143C2FEC0` | `rage.tools exe-behaviour-medium` |
| `0xE956E86716429496` | `0x03C0A4C0` | `ENTITY::_GET_ENTITY_MOST_RECENT_DAMAGER` | `h->h` | `0x143C2FD80` | `rage.tools exe-behaviour-medium` |
| `0x2C729AAE36200A80` | `0x03C0A530` | `ENTITY::_GET_ENTITY_MOST_RECENT_OWNER_DATA` | `h,u64->b` | `0x142084BB0` | `rage.tools exe-ghidra-medium` |
| `0x7704EFEB6CA5CF55` | `0x03C0A6D0` | `ENTITY::_GET_ENTITY_RIGHT_VECTOR` | `h->v3` | `0x145DAB110` | `rage.tools exe-ghidra-medium` |
| `0xE85EAEBA0C025659` | `0x03C0AB20` | `ENTITY::_GET_ENTITY_WORLD_POSITION_OF_DIMENSIONS` | `v3,u64,u64->` | `0x145DAAF30` | `rage.tools listing-guess` |
| `0x6A3DF5ED54C0F230` | `0x04BCAED0` | `ENTITY::_GET_HAS_ENTITY_DAMAGED_ENTITY` | `h,h->b` | `0x144BEB4B0` | `rage.tools exe-behaviour-medium` |
| `0xD792AE61AEF08048` | `0x03C0AE40` | `ENTITY::_GET_HELD_ITEM_USES` | `h,u64->b` | `0x143C2F660` | `rage.tools estimate low` |
| `0x55B7A478431ADA8F` | `0x03E85C80` | `ENTITY::_GET_INFO_FOR_ITEM_ON_ENTITY` | `h,u64,u64->` | `0x1420A1880` | `rage.tools estimate low` |
| `0x29903C7A0C637A32` | `0x03C0AF60` | `ENTITY::_GET_INTERACTION_POINT_COORDS` | `h,u32,u64,u64,u64->b` | `0x143C2F2D0` | `rage.tools iter2-medium` |
| `0x90764633157666D2` | `0x03C0AFE0` | `ENTITY::_GET_INTERACTION_POINT_TRANSFORM` | `h,u32,u64,u64,b->b` | `0x143C2ECE0` | `rage.tools exe-ghidra-consensus` |
| `0x083361F73537FD2C` | `0x044BE810` | `ENTITY::_GET_INVENTORY_HASH_FROM_ENTITY` | `h->i32` | `0x1444F6190` | `rage.tools estimate low` |
| `0x9ED3B6563CB95AB9` | `0x03C0B0C0` | `ENTITY::_GET_IS_BIRD` | `h->b` | `0x143C2EC80` | `rage.tools listing-guess` |
| `0x7F09F2655807E344` | `0x03C0B120` | `ENTITY::_GET_IS_CARRIABLE_ENTITY_BLOCKED` | `h,b->b` | `0x143C2EC20` | `rage.tools estimate low` |
| `0xDBA0C219686F9FE8` | `0x03C0B190` | `ENTITY::_GET_IS_CARRYING_ENTITY` | `h->b` | `0x1420848F0` | `rage.tools estimate low` |
| `0xC422CF44DBFC497F` | `0x03C0B1F0` | `ENTITY::_GET_IS_CARRYING_SOMETHING` | `h->b` | `0x145DAAEF0` | `rage.tools estimate low` |
| `0x386EFFA38B75F0DE` | `0x03C0B250` | `ENTITY::_GET_IS_CROCODILIAN` | `h->b` | `0x14588A730` | `rage.tools estimate low` |
| `0x78CFC908AAEA8DE0` | `0x03C0B2B0` | `ENTITY::_GET_IS_DANGEROUS_ANIMAL` | `h->b` | `0x145DAAE90` | `rage.tools estimate low` |
| `0xCE42637BF7010096` | `0x03C0B310` | `ENTITY::_GET_IS_LARGE_ANIMAL` | `h->b` | `0x145DAAE30` | `rage.tools estimate low` |
| `0x57979A4864FDF531` | `0x03C0B370` | `ENTITY::_GET_IS_PICKED_UP` | `h->b` | `0x145DAADF0` | `rage.tools estimate low` |
| `0x0B9CD4714F596CF2` | `0x03C0B430` | `ENTITY::_GET_LAST_AMOUNT_OF_DAMAGE_FROM_ENTITY` | `h,h,u64->f32` | `0x14185A9E0` | `rage.tools exe-ghidra-medium` |
| `0x0576C0D444F18393` | `0x04A83DD0` | `ENTITY::_GET_LAST_DAMAGE_AMOUNT_BY_TYPE` | `h,u32,i32->f32` | `0x145A79980` | `rage.tools exe-behaviour-medium` |
| `0xFAEE8DE190FD4A1A` | `0x03E866B0` | `ENTITY::_GET_LEFTOVER_LOOT_CASH_AMOUNT` | `h->i32` | `0x145EFF4F0` | `rage.tools exe-ghidra-medium` |
| `0x3BFBC0CDD9318DB2` | `0x03C0B790` | `ENTITY::_GET_LINKED_INTERACTION_HASH_OF_ENTITY` | `h->u32` | `0x143C2E6A0` | `rage.tools iter1-medium` |
| `0xF264E6DA6193AEFB` | `0x03C0B8C0` | `ENTITY::_GET_MATCHING_ENTITIES_IN_SCRIPT_AREA` | `i32,i32,i32,i32,u64,u64->i32` | `0x141DB0860` | `rage.tools exe-ghidra-adjudicated` |
| `0x2B2BAEAC460E8369` | `0x03C0BA90` | `ENTITY::_GET_NORMALIZED_SCREEN_SIZE_OF_ENTITY` | `h,u64->b` | `0x143C2E5E0` | `rage.tools exe-ghidra-adjudicated` |
| `0xE692F121AA0A2CCA` | `0x03C0BB00` | `ENTITY::_GET_NUMBER_OF_ENTITIES_WITH_TAG` | `i32,i32,u64->u32` | `0x143C2E2C0` | `rage.tools exe-behaviour-medium` |
| `0x0A39FD3BB0CC7794` | `0x03C0BBC0` | `ENTITY::_GET_NUMBER_OF_FILLED_CARRY_SLOTS` | `h->u32` | `0x143C2E270` | `rage.tools exe-behaviour-medium` |
| `0x5EBD4F93250CD485` | `0x044BF1C0` | `ENTITY::_GET_OBJECT_ITEM_HASH` | `h->i32` | `0x1420F45B0` | `rage.tools exe-behaviour-medium` |
| `0x1717D2008BA47666` | `0x03C0BDE0` | `ENTITY::_GET_OWNED_ENTITY` | `h,i32,b->h` | `0x1420847D0` | `rage.tools exe-ghidra-medium` |
| `0x263380AB316081AC` | `0x03C0BF80` | `ENTITY::_GET_PHYSICAL_ENTITY_OF_PINNED_MAP_ENTITY` | `i32->h` | `0x143C2E070` | `rage.tools exe-ghidra-medium` |
| `0x447C2625B8CA1D5B` | `0x03C0C030` | `ENTITY::_GET_PINNED_MAP_ENTITY` | `i32->h` | `0x143C2DFC0` | `rage.tools listing-guess` |
| `0x0966BC4A9F574FC6` | `0x03C0C270` | `ENTITY::_GET_RENDERTARGET_HASH_OF_ENTITY` | `h,i32->u32` | `0x143C2DE30` | `rage.tools exe-behaviour-medium` |
| `0xC65CB2F2359E5F03` | `0x03C0C310` | `ENTITY::_GET_RENDERTARGET_HASH_OF_MAP_ENTITY` | `i32,i32->u32` | `0x143C2DDF0` | `rage.tools exe-behaviour-medium` |
| `0x4CE7928F8528FBC5` | `0x04C13CC0` | `ENTITY::_GET_STORED_ENTITIES_OF_ENTITY` | `h->u64` | `0x144C1ECC0` | `rage.tools iter2-medium` |
| `0x40685E48ED5D7DE5` | `0x04469460` | `ENTITY::_HAS_ANY_ACTIVE_PROP_CLAIM` | `h->b` | `0x14446CC60` | `rage.tools estimate low` |
| `0x5D24D958058FF276` | `0x03C0CF20` | `ENTITY::_HAS_ENTITY_BEEN_DAMAGED_BY_ANY_ENTITY` | `h->b` | `0x143C2D8F0` | `rage.tools exe-behaviour-medium` |
| `0x7907CD4D8D69CD89` | `0x03C0CFE0` | `ENTITY::_HAS_ENTITY_BEEN_DAMAGED_BY_ANY_OF_TYPE` | `h,i32,i32->b` | `0x143C2D830` | `rage.tools exe-behaviour-medium` |
| `0xA82B4234B92EEF97` | `0x04BCECD0` | `ENTITY::_HAS_ENTITY_BEEN_DAMAGED_BY_ENTITY_RECENTLY` | `h,h,i32,f32->b` | `0x144BE8A80` | `rage.tools exe-ghidra-medium` |
| `0x887F389DDD2CD743` | `0x03C0D110` | `ENTITY::_HAS_ENTITY_BEEN_DAMAGED_BY_ENTITY_WITH_DAMAGE_TYPE` | `h,h,i32,i32,b,b->b` | `0x143C2D5B0` | `rage.tools exe-behaviour-medium` |
| `0x93B20676CEE6B075` | `0x03C0D4F0` | `ENTITY::_HAS_ENTITY_MODEL_SLOT` | `h,i32->b` | `0x1418E0000` | `rage.tools exe-ghidra-consensus-3` |
| `0x2E3C18BC20C353DB` | `0x03C0D430` | `ENTITY::_HAS_ENTITY_TAG` | `h,i32->b` | `0x143C2D490` | `rage.tools exe-behaviour-medium` |
| `0x059C049A71EF20F0` | `0x03C0D6A0` | `ENTITY::_IS_ANY_ENTITY_NEAR_POINT` | `i32,v3,f32->b` | `0x143C2CD50` | `rage.tools exe-ghidra-consensus-3` |
| `0xB2170824FAB89C21` | `0x04BF4340` | `ENTITY::_IS_ENTITY_DESTROYED` | `h->b` | `0x144C084C0` | `rage.tools estimate low` |
| `0xA848BFF0F7C2B682` | `0x03C0DE10` | `ENTITY::_IS_ENTITY_FROZEN` | `h->b` | `0x1420842F0` | `rage.tools listing-guess` |
| `0xFD17A8A9721BE166` | `0x03C0DE70` | `ENTITY::_IS_ENTITY_FULLY_LOOTED` | `h->b` | `0x143C2C6D0` | `rage.tools listing-guess` |
| `0xAEB48D53CC973E22` | `0x03C0E100` | `ENTITY::_IS_ENTITY_INSIDE_SCRIPT_AREA` | `h,i32,i32->b` | `0x141BEE930` | `rage.tools exe-behaviour-medium` |
| `0x935E617EC43B0E02` | `0x03C0E170` | `ENTITY::_IS_ENTITY_INSIDE_VOLUME` | `h,i32,i32->b` | `0x143C2C370` | `rage.tools exe-behaviour-medium` |
| `0x07A22330A969A4B0` | `0x03C0DFD0` | `ENTITY::_IS_ENTITY_IN_BOUNDS_OF_SCRIPT_AREA` | `h,i32,i32->b` | `0x143C2C460` | `rage.tools exe-behaviour-medium` |
| `0xDEE7A3A2EA5A5AD9` | `0x044C0250` | `ENTITY::_IS_ENTITY_IN_ITEM_INTERACTION` | `h->b` | `0x1444F4310` | `rage.tools iter1-medium` |
| `0xB7CABC5805CB43F8` | `0x03C0E040` | `ENTITY::_IS_ENTITY_IN_WATER_PHYSICALLY` | `h->b` | `0x143C2C440` | `rage.tools exe-ghidra-medium` |
| `0x00536222C13D725E` | `0x03C0E1E0` | `ENTITY::_IS_ENTITY_LAST_DAMAGED_BY_ENTITY` | `h,h,b,b->b` | `0x142083F10` | `rage.tools exe-behaviour-medium` |
| `0x4B42F2AA7A8534F5` | `0x03C0E380` | `ENTITY::_IS_ENTITY_ON_TRAIN_TRACK` | `h->b` | `0x141662B70` | `rage.tools listing-guess` |
| `0x633C38B091D470EE` | `0x03C0E540` | `ENTITY::_IS_ENTITY_TIED_DOWN` | `h->b` | `0x143C2C050` | `rage.tools estimate low` |
| `0x0F04157E0D2A0329` | `0x03C0F450` | `ENTITY::_LAUNCH_ENTITY_TOWARDS_COORD` | `h,v3,f32->f32` | `0x143C2B040` | `rage.tools exe-behaviour-medium` |
| `0x977B4F1DC245AD87` | `0x03C0F910` | `ENTITY::_OVERRIDE_ENTITY_LOOT_TYPE` | `h,u32->` | `0x143C2ADA0` | `rage.tools exe-ghidra-consensus-3` |
| `0x44A83F2D92D708CB` | `0x04BF6F30` | `ENTITY::_OVERRIDE_ENTITY_PRESET` | `h,u32->` | `0x144C05CE0` | `rage.tools exe-ghidra-consensus-3` |
| `0x47923DFE602C8727` | `0x04BD3480` | `ENTITY::_PERSISTENCE_ADD_ENTITY` | `h,u64->b` | `0x144BE6010` | `rage.tools estimate low` |
| `0xBD3E412C555348BB` | `0x03C0FB50` | `ENTITY::_PIN_MAP_ENTITY` | `h->i32` | `0x143C2ACA0` | `rage.tools listing-guess` |
| `0x3980B5AE465105CB` | `0x03C0FAE0` | `ENTITY::_PIN_MAP_ENTITY_BY_GUID` | `h,v3,i32->i32` | `0x143C2AD00` | `rage.tools exe-behaviour-medium` |
| `0xFBAFD3343AD46B39` | `0x03CD5410` | `ENTITY::_PLACE_ENTITY_ON_GROUND_PROPERLY_DEFERRED` | `h,b->` | `0x14588D8B0` | `rage.tools exe-behaviour-medium` |
| `0xFB52909D66F4178B` | `0x03C0FDC0` | `ENTITY::_PREVENT_ENTITY_INTERACTION` | `h,b->` | `0x143C2AC10` | `rage.tools iter2-medium` |
| `0x51ABEE187023A594` | `0x03C10310` | `ENTITY::_REGISTER_ENTITY_EVENT_HANDLER` | `h,i32,u64->h` | `0x143C2A410` | `rage.tools exe-behaviour-medium` |
| `0x47AD80BB81FD40B6` | `0x03C10210` | `ENTITY::_REGISTER_ENTITY_EVENT_HANDLER_DEFERRED` | `h,u32,u64->h` | `0x143C2A4A0` | `rage.tools iter2-medium` |
| `0x3FB8B0D662E10230` | `0x03C10410` | `ENTITY::_REGISTER_ENTITY_VISUAL_STATE_MODEL` | `u64->` | `0x143C2A400` | `rage.tools estimate low` |
| `0xF6EC0E721D91F1EA` | `0x03C10580` | `ENTITY::_REGISTER_INTERACTION_CALLBACK` | `h,u64->b` | `0x143C2A360` | `rage.tools exe-ghidra-consensus` |
| `0x588B18CEA936D6EB` | `0x03C10650` | `ENTITY::_REGISTER_LOOTABLE_ENTITY` | `h->b` | `0x1420837D0` | `rage.tools exe-ghidra-consensus-3` |
| `0xF73E2ACAF9E7A743` | `0x03C10760` | `ENTITY::_REGISTER_SCRIPT_ENTITY_EVENT_HANDLER` | `h,u64,u32->h` | `0x143C2A250` | `rage.tools iter2-medium` |
| `0xE7140EE413B80B9F` | `0x03C10880` | `ENTITY::_RELEASE_CARRIABLE_ENTITY` | `u64,b->` | `0x143C2A1F0` | `rage.tools iter1-high` |
| `0x1F0EAFD4F24BE2A6` | `0x03C108D0` | `ENTITY::_RELEASE_ENTITY_VISIBILITY_TRACKING` | `h->` | `0x142083750` | `rage.tools iter1-high` |
| `0x7D8E439A8AB6C83D` | `0x03C10E30` | `ENTITY::_REMOVE_ENTITY_DAMAGE` | `h->` | `0x143C29C60` | `rage.tools exe-ghidra-consensus-3` |
| `0x35D23FD0882C75F8` | `0x03C10E90` | `ENTITY::_REMOVE_ENTITY_FOOTPATH_TRAIL` | `h->` | `0x143C29BF0` | `rage.tools iter2-medium` |
| `0x59133F0C1378BF4F` | `0x03C10EF0` | `ENTITY::_REMOVE_ENTITY_FROM_CARRIABLE_ENTITY_LIST` | `h,h,b->` | `0x143C29B60` | `rage.tools iter1-medium` |
| `0x28C3B21AA7D91029` | `0x03C10FC0` | `ENTITY::_REMOVE_ENTITY_FROM_TRACKING_TRAILS` | `h->` | `0x143C29B00` | `rage.tools exe-behaviour-medium` |
| `0xECD17734BC92760C` | `0x03C11030` | `ENTITY::_REMOVE_ENTITY_TAG` | `h,i32->` | `0x143C29AA0` | `rage.tools exe-behaviour-medium` |
| `0x4EEB383E9AF1CFD9` | `0x03C11090` | `ENTITY::_REMOVE_MAP_ENTITY_EXTENSION` | `u64->` | `0x143C29A00` | `rage.tools iter1-medium` |
| `0x8C2E59018695AB61` | `0x03C11320` | `ENTITY::_REMOVE_PARTICLE_FX_FROM_OWNED_ENTITY` | `h,i32,b->u64` | `0x143C29730` | `rage.tools estimate low` |
| `0x2A7A3A72438480BB` | `0x03C113B0` | `ENTITY::_REMOVE_PARTICLE_FX_FROM_OWNERS` | `h->b` | `0x143C29710` | `rage.tools estimate low` |
| `0x624ADDE2767A798D` | `0x03C1B2C0` | `ENTITY::_RENEW_ENTITY_ANIM_COMPONENT_TIMESTAMP` | `h->` | `0x143C1BB20` | `rage.tools estimate low` |
| `0x78CF3C612952D30F` | `0x04C163C0` | `ENTITY::_REQUEST_ENTITY_PROP_STATE_UPDATE` | `h,b,b,b->` | `0x144C1CAD0` | `rage.tools iter2-medium` |
| `0xC5B54E29C0F739E9` | `0x03C118D0` | `ENTITY::_REQUEST_ENTITY_VISIBILITY_TRACKING` | `h->` | `0x1420836C0` | `rage.tools listing-guess` |
| `0x522F748218065DE1` | `0x03C11D80` | `ENTITY::_RESET_ENTITY_DAMAGE_STATE` | `h->` | `0x143C28B90` | `rage.tools exe-ghidra-consensus` |
| `0x75EDE2B7C4BC2672` | `0x03C11E20` | `ENTITY::_RESET_LOCKON_POSITION_FOR_ENTITY` | `h->` | `0x143C28B20` | `rage.tools iter2-high` |
| `0x489EE2373C24DB9B` | `0x03C16B80` | `ENTITY::_SETUP_ENTITY_LOOT_CONFIG` | `h,u32->` | `0x1458CE420` | `rage.tools iter1-medium` |
| `0xD03378EF82AED379` | `0x03C12250` | `ENTITY::_SET_ALL_ENTITY_CARRYING_FLAGS` | `h,u64->` | `0x143C28920` | `rage.tools exe-ghidra-adjudicated` |
| `0x58B21C715DBFC527` | `0x03C122B0` | `ENTITY::_SET_ALL_ENTITY_INTERACTION_FLAGS` | `h,u64->` | `0x143C28890` | `rage.tools exe-ghidra-consensus-3` |
| `0x112DDA7969E67998` | `0x03C12310` | `ENTITY::_SET_ALL_ENTITY_LOOT_FLAGS` | `h,i32->` | `0x143C28810` | `rage.tools estimate low` |
| `0x2120C1A1A2CE9F84` | `0x03C12760` | `ENTITY::_SET_BEING_TOWED` | `h,b->` | `0x143C285A0` | `rage.tools iter1-medium` |
| `0x5A45C32091206DB5` | `0x03C12990` | `ENTITY::_SET_CAN_BE_ENTERED_BY_PLAYER` | `h,b->` | `0x142083660` | `rage.tools exe-ghidra-consensus-3` |
| `0x2142081B5B71B7FE` | `0x03C12A50` | `ENTITY::_SET_CARRIABLE_PICKUP_LIGHT` | `h,b->` | `0x143C283B0` | `rage.tools listing-guess` |
| `0x828B505A3C543043` | `0x03C12AB0` | `ENTITY::_SET_CARRYING_FLAGS_FOR_ENTITY` | `h,i32,b->` | `0x143C281D0` | `rage.tools exe-ghidra-consensus-3` |
| `0xFA503D9259C7B876` | `0x03C12B60` | `ENTITY::_SET_CONSTANT_FLAG_FOR_ENTITY` | `h->` | `0x143C28180` | `rage.tools estimate low` |
| `0xB07552FE99D2DBBD` | `0x044BCF60` | `ENTITY::_SET_ENTITIES_IN_AREA_RESET` | `i32->` | `0x1444F7BD0` | `rage.tools estimate low` |
| `0xB89B3E498232E254` | `0x03C13130` | `ENTITY::_SET_ENTITY_APPEARANCE_VISIBLE` | `h,b->` | `0x1420835D0` | `rage.tools estimate low` |
| `0x6F6F1BF6D2B4DF2C` | `0x03CD7120` | `ENTITY::_SET_ENTITY_AS_MISSION_ENTITY_DEFERRED` | `h,b,b->` | `0x143CDDDF0` | `rage.tools exe-behaviour-medium` |
| `0xF3A1FCE55EB613D3` | `0x03C131B0` | `ENTITY::_SET_ENTITY_BEHAVIOUR_FLAG` | `h,i32,b->` | `0x143C27D20` | `rage.tools exe-ghidra-consensus-3` |
| `0x03281C279D719709` | `0x03C130B0` | `ENTITY::_SET_ENTITY_BODY_STATE_HASH` | `h,i32->` | `0x143C27E60` | `verified-medium` |
| `0x6CAF7C79B4758F44` | `0x04C16AE0` | `ENTITY::_SET_ENTITY_CARRIABLE_FLAG` | `h,b->` | `0x145E906D0` | `rage.tools exe-ghidra-consensus` |
| `0x30B8EEA2E700CEEF` | `0x03C13410` | `ENTITY::_SET_ENTITY_CARRYING_FLAG` | `h,u64,b->` | `0x142083540` | `rage.tools listing-guess` |
| `0x41ED1695DFC41002` | `0x03C13640` | `ENTITY::_SET_ENTITY_COORDS_AND_HEADING` | `h,v3,f32,b,b,f32->` | `0x143C27A50` | `rage.tools listing-guess` |
| `0xA3DF0FC3F6E71CA9` | `0x03C135B0` | `ENTITY::_SET_ENTITY_COORDS_AND_HEADING_NO_OFFSET` | `h,v3,f32,b,b,f32->` | `0x141B74350` | `rage.tools listing-guess` |
| `0x15BCF836160842C5` | `0x03CD7190` | `ENTITY::_SET_ENTITY_COORDS_AND_HEADING_NO_OFFSET_DEFERRED` | `h,v3,f32,b,b,f32->` | `0x1458C0830` | `rage.tools exe-behaviour-medium` |
| `0x8A3BB2FCB3507760` | `0x03CD7220` | `ENTITY::_SET_ENTITY_COORDS_NO_OFFSET_DEFERRED` | `h,v3,b,b,b,f32->` | `0x1458D0700` | `rage.tools exe-behaviour-medium` |
| `0x9D8C4DD8A91F8CA2` | `0x03C13800` | `ENTITY::_SET_ENTITY_DISABLE_FIRE` | `h,b->` | `0x143C27A20` | `rage.tools hash-rdr3-community` |
| `0x194761E6759EF93A` | `0x03C13880` | `ENTITY::_SET_ENTITY_DISABLE_TARGETING` | `h,b->` | `0x143C27950` | `rage.tools estimate low` |
| `0xCA229D42023CE3E4` | `0x03C13940` | `ENTITY::_SET_ENTITY_FACTION` | `h,i32->b` | `0x1417EB040` | `rage.tools exe-behaviour-medium` |
| `0xBBFB173656E19306` | `0x03C139A0` | `ENTITY::_SET_ENTITY_FADE_IN` | `h->` | `0x143C27870` | `rage.tools listing-guess` |
| `0xA0C567B69BADE54D` | `0x03C13A00` | `ENTITY::_SET_ENTITY_FOOTPATH_TRAIL_VISIBLE` | `h,b->` | `0x143C27800` | `rage.tools exe-ghidra-consensus-3` |
| `0x700167729430A0C2` | `0x03C13A60` | `ENTITY::_SET_ENTITY_FULLY_LOOTED` | `h,b->` | `0x145DAA9C0` | `rage.tools listing-guess` |
| `0x26DDBE5C164B6E62` | `0x03C13AC0` | `ENTITY::_SET_ENTITY_GHOSTED` | `h,b->` | `0x145DAA970` | `rage.tools estimate low` |
| `0x26EA3D1B72750F90` | `0x04C16C20` | `ENTITY::_SET_ENTITY_GHOSTED_FOR_TEAM` | `h,i32,i32,b->` | **NOOP** | `rage.tools iter2-stub` |
| `0xA91FFB6553372997` | `0x03C13CD0` | `ENTITY::_SET_ENTITY_INTERACTION_BLIP` | `h,i32->` | `0x143C271E0` | `rage.tools exe-ghidra-consensus-3` |
| `0xDA24B7485219A805` | `0x03C13D30` | `ENTITY::_SET_ENTITY_INTERACTION_CONTEXT` | `h,u32->` | `0x143C270B0` | `rage.tools exe-ghidra-consensus-3` |
| `0x7B6D151AC33AA2EA` | `0x03C13DF0` | `ENTITY::_SET_ENTITY_INTERACTION_ENABLED` | `h,i32,b,b->` | `0x142083310` | `rage.tools exe-ghidra-consensus-3` |
| `0x8414D42F14B206A7` | `0x03C13E60` | `ENTITY::_SET_ENTITY_INTERACTION_END_ANIM` | `h,i32,u32->` | `0x143C26EC0` | `rage.tools estimate low` |
| `0x6FE4EF4D0BD57244` | `0x03C13F20` | `ENTITY::_SET_ENTITY_INTERACTION_ENTITY` | `h,h->` | `0x143C26CD0` | `rage.tools exe-ghidra-consensus` |
| `0xD2E2C85DC0E3A3EA` | `0x03C13F90` | `ENTITY::_SET_ENTITY_INTERACTION_FLAGS` | `h,u64,b->` | `0x142083280` | `rage.tools exe-ghidra-consensus` |
| `0xF3E7324A20472DA9` | `0x03C13FF0` | `ENTITY::_SET_ENTITY_INTERACTION_LOCKON_MODE` | `h,i32->` | `0x1458DB430` | `rage.tools exe-ghidra-consensus-3` |
| `0x47D1C2D7C2382381` | `0x03C14070` | `ENTITY::_SET_ENTITY_INTERACTION_MODE` | `h,i32,i32->` | `0x143C26C70` | `rage.tools iter2-medium` |
| `0x21B3BCF476A90367` | `0x044C2F50` | `ENTITY::_SET_ENTITY_INTERACTION_PERSONA` | `h,u32->` | `0x1444EED30` | `rage.tools estimate low` |
| `0xB814DD7D7D67D47D` | `0x03C140D0` | `ENTITY::_SET_ENTITY_INTERACTION_PROMPT` | `h,i32,u32->` | `0x143C26C10` | `rage.tools exe-ghidra-consensus` |
| `0xDCBB5EDFAD546A91` | `0x03C14130` | `ENTITY::_SET_ENTITY_INTERACTION_REQUIREMENT` | `h,i32,i32->` | `0x143C26BC0` | `rage.tools estimate low` |
| `0x204CB3441F2E2F57` | `0x03C14190` | `ENTITY::_SET_ENTITY_INTERACTION_STATE` | `h,i32->` | `0x143C26B70` | `rage.tools estimate low` |
| `0x945ACBE05BE60650` | `0x03C141F0` | `ENTITY::_SET_ENTITY_INTERACTION_STYLE` | `h,u32->` | `0x143C26B20` | `rage.tools exe-ghidra-consensus` |
| `0x4773360D08FBE3F7` | `0x03C14250` | `ENTITY::_SET_ENTITY_INTERACTION_TRIGGER_DISTANCE` | `h,i32,f32->` | `0x143C26AC0` | `rage.tools exe-ghidra-consensus` |
| `0xC04F27725C76C9D0` | `0x03C142B0` | `ENTITY::_SET_ENTITY_INTERACTION_TYPE` | `h,i32,u32->` | `0x143C26A70` | `rage.tools iter2-medium` |
| `0xF96D675C5F6AC723` | `0x03C14310` | `ENTITY::_SET_ENTITY_INTERACTION_VARIANT` | `h,u32,b->` | `0x143C26A20` | `rage.tools iter2-medium` |
| `0xEE259D14CBC7301B` | `0x03C14490` | `ENTITY::_SET_ENTITY_KINEMATIC_TARGET` | `h,v3,f32,f32,f32,f32,f32->` | `0x143C26490` | `rage.tools exe-ghidra-consensus-3` |
| `0x738FA490DB1C35C1` | `0x044C3000` | `ENTITY::_SET_ENTITY_OBJECT_INTERACTION_FLAG` | `h,b->` | `0x1444EEB20` | `rage.tools iter1-medium` |
| `0x2203B2465619270D` | `0x03C14920` | `ENTITY::_SET_ENTITY_ONLY_DAMAGED_BY_ALLIES` | `h,b->` | `0x143C26240` | `rage.tools estimate low` |
| `0x0E710EB3F36CCAC4` | `0x03C14A40` | `ENTITY::_SET_ENTITY_OWNER` | `h,u64->` | `0x1418CFF50` | `rage.tools exe-behaviour-medium` |
| `0x1490BD4CB4A1F498` | `0x03C14BC0` | `ENTITY::_SET_ENTITY_RENDER_TARGETS` | `h,u64,u64,u64,u64,i32,b,b->` | `0x143C24720` | `rage.tools iter2-medium` |
| `0xAC03F3022BA44764` | `0x03C14C80` | `ENTITY::_SET_ENTITY_ROTATION_PARALLEL_TO_LINE` | `h,v3,v3,b->` | `0x143C25EC0` | `rage.tools listing-guess` |
| `0x618BFCE29642D86F` | `0x03C14EB0` | `ENTITY::_SET_ENTITY_TARGETTABLE` | `h,b,i32->` | `0x145BBA090` | `rage.tools exe-behaviour-medium` |
| `0x3301ED661ADF9363` | `0x03C14DD0` | `ENTITY::_SET_ENTITY_TARGET_ASSIST_ENABLED` | `h,b->` | `0x143C25A70` | `rage.tools exe-ghidra-consensus-3` |
| `0x734164F8B4BC9453` | `0x03C14E30` | `ENTITY::_SET_ENTITY_THREAT_TIER` | `h,i32,b->` | `0x143C25A30` | `rage.tools exe-ghidra-medium` |
| `0x6DDF1206165E7BFC` | `0x03C15150` | `ENTITY::_SET_EXTRA_ITEM_FOR_CARRIABLE` | `h,u64->` | `0x143C25640` | `rage.tools iter1-medium` |
| `0x11F70E936A5BD8C4` | `0x03C151B0` | `ENTITY::_SET_EXTRA_ITEM_FOR_ENTITY` | `h,u64,i32,i32->` | `0x143C25270` | `rage.tools iter1-medium` |
| `0x44726F38EDF74992` | `0x044C33F0` | `ENTITY::_SET_INTERACTION_LOOT_TABLE` | `h,u32->` | `0x145E53200` | `rage.tools estimate low` |
| `0x38C4A028FEB899A0` | `0x03C154B0` | `ENTITY::_SET_INTERACTION_PRIORITY_FOR_ENTITY` | `h,i32->` | `0x143C24ED0` | `rage.tools iter2-medium` |
| `0xDB504285E131FEF9` | `0x03C15680` | `ENTITY::_SET_LIQUID_LEVEL_FOR_ENTITY` | `h,f32,f32->` | `0x143C24BD0` | `rage.tools exe-ghidra-consensus` |
| `0x65813967860DE210` | `0x03C156E0` | `ENTITY::_SET_LIQUID_TINT_INDEX_FOR_ENTITY` | `h,i32->` | `0x143C24B40` | `rage.tools iter1-high` |
| `0x46014ACA5080CF66` | `0x03C15740` | `ENTITY::_SET_LOCKON_POINT_OFFSET_FOR_ENTITY` | `h,v3->` | `0x143C24B10` | `rage.tools exe-ghidra-medium` |
| `0x9F697509DF5DBD25` | `0x03C157C0` | `ENTITY::_SET_LOCKON_POSITION_FOR_ENTITY` | `h,v3->` | `0x143C24AB0` | `rage.tools estimate low` |
| `0xBBBABB267446647A` | `0x03E90AC0` | `ENTITY::_SET_LOOT_CASH_AMOUNT` | `h,i32->b` | `0x14582A390` | `rage.tools exe-behaviour-medium` |
| `0x4D610E569969AA00` | `0x03C158E0` | `ENTITY::_SET_MATERIAL_FILL_LEVEL_FOR_ENTITY` | `h,i32,i32,f32->` | `0x143C249E0` | `rage.tools listing-guess` |
| `0x81DAE8386FD92B07` | `0x03C15940` | `ENTITY::_SET_MATERIAL_VECTOR_FOR_ENTITY` | `h,i32,u32,v3->` | `0x143C24930` | `rage.tools exe-ghidra-medium` |
| `0x2A600D742A318BD9` | `0x03C15B90` | `ENTITY::_SET_PORTABLE_ENTITY_CARRY_ENABLED` | `h,b->` | `0x143C24650` | `rage.tools iter1-medium` |
| `0x4A6560C618A11572` | `0x03C15BF0` | `ENTITY::_SET_PORTABLE_ENTITY_CARRY_OFFSET` | `h,v3,b,f32,b->` | `0x143C242A0` | `rage.tools estimate low` |
| `0xCA831A2D6C5430B0` | `0x03C15C70` | `ENTITY::_SET_PORTABLE_ENTITY_DROPPABLE` | `h,b->` | `0x143C241B0` | `rage.tools iter1-medium` |
| `0x0AFE63CD19E102C4` | `0x03C15CD0` | `ENTITY::_SET_PORTABLE_ENTITY_STEALABLE` | `h,b->` | `0x143C240C0` | `rage.tools iter1-medium` |
| `0xB565357909C05D62` | `0x03E91340` | `ENTITY::_SET_PROMPT_CHARACTER_HASH_FOR_ENTITY` | `h,u32->` | `0x14179BB00` | `rage.tools estimate low` |
| `0x8D895E22CC55EBB1` | `0x03C15EC0` | `ENTITY::_SET_SCRIPT_ENTITY_INTERACTION_TARGET` | `h,u64->` | `0x143C23F40` | `rage.tools iter1-medium` |
| `0x4B19141A09177B76` | `0x03C16120` | `ENTITY::_SET_SHOULD_ENTITY_BE_TARGETTABLE` | `h,b->` | `0x143C23D90` | `rage.tools iter2-medium` |
| `0xE6A2A7B65BB06E72` | `0x03C16220` | `ENTITY::_SET_SIGN_TEXT_DIGITS` | `h,i32,b,i32,i32,i32,i32,i32,i32,i32,i32->` | `0x143C237D0` | `rage.tools exe-ghidra-medium` |
| `0xF109D710F4ED27E7` | `0x03C162D0` | `ENTITY::_SET_SIGN_TEXT_LABEL` | `h,i32,u32->` | `0x143C23750` | `rage.tools exe-ghidra-medium` |
| `0x2182A6CDBAE7E971` | `0x03C16670` | `ENTITY::_SET_TRACKABLE_MAP_ENTITY_GROUP_ENABLED` | `u64,b->` | `0x143C23500` | `rage.tools estimate low` |
| `0xB47B9FED1E77D95E` | `0x03C16770` | `ENTITY::_SET_TRAFFIC_LIGHT_OVERRIDE` | `h,i32->` | `0x143C234B0` | `rage.tools exe-ghidra-medium` |
| `0x1C176B256983924E` | `0x04465490` | `ENTITY::_SYNC_GET_DATA_AT_ENTITY_INDEX` | `h,i32,u64->b` | `0x14447B240` | `rage.tools estimate low` |
| `0x6831EE4F62630BBA` | `0x044657A0` | `ENTITY::_SYNC_GET_REGISTERED_ENTITY_BY_KEY` | `u64,u64->b` | `0x1420F3050` | `rage.tools iter2-medium` |
| `0x6E175F50E7EE34E6` | `0x04465800` | `ENTITY::_SYNC_GET_REGISTERED_ENTITY_FROM_GUID` | `u64,u64->b` | `0x14101C3A0` | `rage.tools exe-ghidra-medium` |
| `0x7147E84E70E04AF7` | `0x03C17840` | `ENTITY::_TOGGLE_ENTITY_TARGET_FLAG` | `h,b->` | `0x143C22370` | `rage.tools estimate low` |
| `0xC812A8A62D46387A` | `0x03C17B00` | `ENTITY::_UNPIN_MAP_ENTITY` | `i32->` | `0x143C22000` | `rage.tools listing-guess` |
| `0x82DF070BC4BF6B97` | `0x03C17BE0` | `ENTITY::_UNREGISTER_ENTITY_EVENT_HANDLER` | `h,i32,h->` | `0x143C21E30` | `rage.tools exe-behaviour` |
| `0xE742272164C8B8F5` | `0x03C17B50` | `ENTITY::_UNREGISTER_ENTITY_EVENT_HANDLER_DEFERRED` | `h,i32,h->` | `0x143C21F10` | `rage.tools exe-ghidra-medium` |
| `0xBB7010A275BFF591` | `0x03C17C70` | `ENTITY::_UNREGISTER_SCRIPT_ENTITY_EVENT_HANDLER` | `h,i32,h->` | `0x143C21D70` | `rage.tools exe-behaviour-medium` |
| `0x6033F30EB6812EBD` | `0x03C17D80` | `ENTITY::_UNTRACK_ENTITY_DAMAGE_EVENTS` | `h->b` | `0x143C21C10` | `rage.tools estimate low` |
| `0xAE2EBD5AE0226149` | `0x03C18300` | `ENTITY::_UPDATE_RENDER_FLAGS_ON_ENTITY` | `h,i32,i32->` | `0x14156ADA0` | `rage.tools estimate low` |
| `0xC98DB4FF5D1D01DF` | `0x03C18410` | `ENTITY::_UPDATE_VISUAL_STATE_ON_ENTITY` | `h,u64,b->` | `0x143C217B0` | `rage.tools estimate low` |
| `0xD02B687D871EB9E6` | `0x03C184E0` | `ENTITY::_WAS_ENTITY_OWNED_BY_ENTITY` | `h,h->b` | `0x143C21740` | `rage.tools iter2-medium` |

### `PLAYER` (395 Net-New Verified Natives)

| Hash | RVA | Name | Verified Sig | Impl VA | Previous Confidence |
| :--- | :--- | :--- | :--- | :--- | :--- |
| `0xF4F8302A9720DDC6` | `0x0445C5A0` | `PLAYER::CHANGE_PLAYER_PED` | `i32,h,b,b->` | `0x144488250` | `rage.tools model-verified-medium` |
| `0x2A060376D68F6D60` | `0x044FE3D0` | `PLAYER::DISABLE_PLAYER_FIRING` | `u64,b->` | `0x14451A430` | `corroborated` |
| `0xC4007492FEC69C85` | `0x03C09590` | `PLAYER::GET_DISCOVERABLE_NAME_HASH_AND_TYPE_FOR_ENTITY` | `h,u64->i32` | `0x143C311C0` | `corroborated` |
| `0xF47CF152597E83EE` | `0x044FF1E0` | `PLAYER::GET_ENTITY_PLAYER_IS_FREE_AIMING_AT` | `i32,u64->b` | `0x1445188C0` | `corroborated` |
| `0x9021C1961FBF4B10` | `0x044FFB00` | `PLAYER::GET_LOCAL_PLAYER_AIM_STATE` | `->i32` | `0x145E53F60` | `rage.tools model-verified-medium` |
| `0x7B0EB0FC814EBD45` | `0x044FFB50` | `PLAYER::GET_LOCAL_PLAYER_GAMEPAD_AIM_STATE` | `->i32` | `0x145804C50` | `rage.tools model-verified-medium` |
| `0x3CD0DB1EC11E0857` | `0x04501370` | `PLAYER::GET_PLAYER_INTERACTION_TARGET_ENTITY` | `i32,u64,b,b->b` | `0x1420F4C30` | `corroborated` |
| `0x6637598F5199C222` | `0x045014D0` | `PLAYER::GET_PLAYER_TARGET_ENTITY` | `i32,u64->b` | `0x1420F4BB0` | `corroborated` |
| `0xC8DE3428BE5FEAE4` | `0x04502130` | `PLAYER::GET_TIME_SINCE_LAST_DEATH` | `->i32` | `0x144516230` | `rage.tools exe-behaviour+list` |
| `0x2914A92283CD0C67` | `0x04502180` | `PLAYER::GET_TIME_SINCE_LAST_NEAR_MISS` | `i32->i32` | `0x1445161F0` | `rage.tools exe-behaviour+list-medium` |
| `0x7BEA0023BBB4007C` | `0x045021E0` | `PLAYER::GET_TIME_SINCE_PLAYER_DROVE_AGAINST_TRAFFIC` | `i32->i32` | `0x1445161B0` | `rage.tools model-verified-medium` |
| `0x67F00F0822E9711A` | `0x04502240` | `PLAYER::GET_TIME_SINCE_PLAYER_DROVE_ON_PAVEMENT` | `i32->i32` | `0x144516170` | `rage.tools model-verified-medium` |
| `0xA165B007F6008060` | `0x045022A0` | `PLAYER::GET_TIME_SINCE_PLAYER_HIT_PED` | `i32->i32` | `0x144516130` | `rage.tools model-verified-medium` |
| `0x344BA8917949F47F` | `0x04502300` | `PLAYER::GET_TIME_SINCE_PLAYER_HIT_VEHICLE` | `i32->i32` | `0x1445160F0` | `rage.tools model-verified-medium` |
| `0xB41E31626C906982` | `0x04503140` | `PLAYER::IS_PLAYER_FREE_AIMING` | `i32->b` | `0x144515A10` | `corroborated` |
| `0x978EC2DA73983EE3` | `0x045030C0` | `PLAYER::IS_PLAYER_FREE_AIMING_AT_ENTITY` | `i32,h->b` | `0x144515A50` | `corroborated` |
| `0xA490FD69BDBE9F54` | `0x045031A0` | `PLAYER::IS_PLAYER_FREE_FOR_AMBIENT_TASK` | `i32->b` | `0x1420F49B0` | `rage.tools model-verified-medium` |
| `0xF06CA07CB9FA3991` | `0x04503370` | `PLAYER::IS_PLAYER_TARGETTING_ANYTHING` | `i32->b` | `0x1445158C0` | `corroborated` |
| `0xE9977585D8076023` | `0x045033D0` | `PLAYER::IS_PLAYER_TARGETTING_ENTITY` | `i32,h,b->b` | `0x1445157A0` | `corroborated` |
| `0x05963394343308C0` | `0x03E8F3C0` | `PLAYER::REPORT_POLICE_SPOTTED_PLAYER` | `h,i32->` | `0x143E99A80` | `corroborated` |
| `0x4D8B7D649E5D1135` | `0x04505C00` | `PLAYER::RESET_PLAYER_INPUT_GAIT` | `i32->` | `0x144512EC0` | `corroborated` |
| `0x8192C08DE98AD255` | `0x03E8FE80` | `PLAYER::SET_ALL_NEUTRAL_RANDOM_PEDS_FLEE_THIS_FRAME` | `h->` | `0x143E96F10` | `corroborated` |
| `0xD0E214F52A3E6759` | `0x03E90040` | `PLAYER::SET_ALL_RANDOM_PEDS_FLEE_THIS_FRAME` | `h->` | `0x143E96E80` | `corroborated` |
| `0x7042B9CCAD69C9EC` | `0x03E90440` | `PLAYER::SET_DISPATCH_COPS_FOR_PLAYER` | `i32,b->` | `0x143E966D0` | `rage.tools model-verified-medium` |
| `0x7C0C547C04BDE545` | `0x04507CC0` | `PLAYER::SET_PLAYER_CAN_LEAVE_PARACHUTE_SMOKE_TRAIL` | `i32,b->` | `0x144510DF0` | `rage.tools model-verified-medium` |
| `0x514D02F02A033E99` | `0x04507E70` | `PLAYER::SET_PLAYER_FORCED_AIM` | `i32,b,h,i32,b,b->` | `0x144510B10` | `corroborated` |
| `0xA029F63007796864` | `0x044FD720` | `PLAYER::SET_PLAYER_FORCED_ZOOM` | `i32,b->` | `0x14451B700` | `rage.tools model-verified-medium` |
| `0x7FB384F8DD8F14DF` | `0x04508020` | `PLAYER::SET_PLAYER_INVINCIBLE` | `i32,b->` | `0x1445109E0` | `rage.tools model-verified-medium` |
| `0x895CEAF912BFC7FF` | `0x044FCDC0` | `PLAYER::SET_PLAYER_MODEL` | `i32,u64,b->` | `0x14451BDA0` | `corroborated` |
| `0x77F2547ADB18F370` | `0x045080D0` | `PLAYER::SET_PLAYER_NOISE_MULTIPLIER` | `i32,f32->` | `0x144510840` | `rage.tools model-verified-medium` |
| `0x2DF725BF818561D3` | `0x04508120` | `PLAYER::SET_PLAYER_PARACHUTE_SMOKE_TRAIL_COLOR` | `i32,i32,i32,i32->` | `0x1445107B0` | `rage.tools model-verified` |
| `0x7E33202D1FBB8210` | `0x04508250` | `PLAYER::SET_PLAYER_SIMULATE_AIMING` | `i32,b->` | `0x144510500` | `corroborated` |
| `0xBFE18CFD29956BE0` | `0x04508580` | `PLAYER::SET_PLAYER_TARGETING_MODE` | `i32,b->` | `0x1445101A0` | `corroborated` |
| `0xBDD3BCAA05F3F9C3` | `0x04509100` | `PLAYER::SIMULATE_PLAYER_INPUT_GAIT` | `i32,f32,i32,f32,b,b->` | `0x14450F7D0` | `corroborated` |
| `0xA12259A42077DD3A` | `0x04509330` | `PLAYER::START_PLAYER_TELEPORT` | `i32,v3,f32,b,b,b,b,b,b->` | `0x141C2D220` | `corroborated` |
| `0x8D34043E3C6231B9` | `0x0450AC70` | `PLAYER::UPDATE_PLAYER_TELEPORT` | `i32,b->b` | `0x140B17160` | `corroborated` |
| `0xB3396977EDBC959E` | `0x044FBC10` | `PLAYER::_ADD_AMBIENT_BLOCKING_SPHERE` | `v3,f32->` | `0x14451D020` | `rage.tools iter2-medium` |
| `0x9280FD4026166EFA` | `0x044FBD50` | `PLAYER::_ADD_ENTITY_TO_WORLD_TRIGGER` | `h,i32->b` | `0x14451D010` | `rage.tools r1-high` |
| `0x916477ADD9DAFE41` | `0x044FBDD0` | `PLAYER::_ADD_INTERACTION_CONTEXT` | `i32,u32->` | `0x14451CFD0` | `rage.tools iter2-medium` |
| `0x0B4FE790A3F92FF0` | `0x044FBE20` | `PLAYER::_ADD_INTERACTION_ENTITY_CONTEXT` | `h,u32->b` | `0x14451CF80` | `rage.tools exe-behaviour-medium` |
| `0x029900C58121D059` | `0x044FBED0` | `PLAYER::_ADD_INTERACTION_ENTITY_MODEL` | `u64->` | `0x1417B81E0` | `rage.tools exe-ghidra-consensus-3` |
| `0xCD4EDA6803090AFB` | `0x044FBF20` | `PLAYER::_ADD_INTERACTION_GROUP_FLAG` | `i32,u32->` | `0x14451CF30` | `rage.tools exe-ghidra-medium` |
| `0xA484B343073ABC02` | `0x044FBFC0` | `PLAYER::_ADD_INTERACTION_OPTION` | `i32,u32->i32` | `0x1416F7D10` | `rage.tools exe-ghidra-medium` |
| `0x48226A6B6C29437C` | `0x044FBF70` | `PLAYER::_ADD_INTERACTION_OPTION_FLAG` | `i32,u32->` | `0x14451CEF0` | `rage.tools exe-ghidra-medium` |
| `0x664F7B66A047DC8C` | `0x03C04A10` | `PLAYER::_ADD_NON_TARGETABLE_ENTITY` | `h->` | `0x143C38850` | `rage.tools iter1-medium` |
| `0xB18B4F1089F9F7DD` | `0x044FC270` | `PLAYER::_ADD_PLAYER_DISCOVERABLE_SUPPRESSION` | `i32,u64,i32->` | `0x14451CD80` | `rage.tools iter1-high` |
| `0xB7A6FCE3C95BF442` | `0x044FDD70` | `PLAYER::_ADD_PLAYER_INTERACTIVE_FOCUS_AREA_AT_COORDS` | `i32,v3,u32,u64,u64,v3,h,i32,f32->` | `0x14451B040` | `rage.tools exe-ghidra-medium` |
| `0x53B7109E57A7520A` | `0x044FDEF0` | `PLAYER::_ADD_PLAYER_INTERACTIVE_FOCUS_AREA_ON_ENTITY` | `i32,h,u32,u64,u64,b,v3,h,i32,f32,v3->` | `0x14451AB20` | `rage.tools exe-ghidra-medium` |
| `0x1F402CF6851761F3` | `0x044FDA50` | `PLAYER::_ADD_PLAYER_INTERACTIVE_FOCUS_PRESET_AT_COORDS` | `i32,v3,u32,u64,u64,v3,h,i32,f32->` | `0x14451B3A0` | `rage.tools exe-behaviour-medium` |
| `0x1C4C804DE367770C` | `0x044FDBD0` | `PLAYER::_ADD_PLAYER_INTERACTIVE_FOCUS_PRESET_ON_ENTITY` | `i32,h,u32,u64,u64,b,v3,h,i32,f32,v3->` | `0x14451B1D0` | `rage.tools exe-ghidra-medium` |
| `0xB2320252A44A6C95` | `0x044FE090` | `PLAYER::_ADD_PLAYER_INTERACTIVE_FOCUS_TARGET_AT_COORDS` | `i32,v3,i32,v3,h,i32,f32->` | `0x14451A930` | `rage.tools exe-ghidra-medium` |
| `0x1D5E427E8092F3F2` | `0x044FE130` | `PLAYER::_ADD_PLAYER_INTERACTIVE_FOCUS_TARGET_ON_ENTITY` | `i32,h,i32,v3,h,i32->` | `0x14451A620` | `rage.tools exe-ghidra-medium` |
| `0x7242767019B55A14` | `0x044FC0D0` | `PLAYER::_ADD_RELATIONSHIP_EVENT` | `i32->` | `0x14451CE90` | `rage.tools exe-behaviour-medium` |
| `0x47843B2F01E68D8C` | `0x044FC120` | `PLAYER::_ADD_RELATIONSHIP_SCRIPT_EVENT` | `u32,u32->` | `0x14451CE80` | `rage.tools iter2-medium` |
| `0x708516B9C4A33070` | `0x044FC1C0` | `PLAYER::_ADD_STORY_CHARACTER_TEMPERAMENT_EVENT` | `i32,u32,h->` | `0x14451CE00` | `rage.tools iter2-medium` |
| `0xF7C6A5E3507AB2AC` | `0x044FC220` | `PLAYER::_ADD_TO_PLAYER_ALT_LIST` | `i32,u64,i32->` | `0x14451CDC0` | `rage.tools exe-ghidra-consensus` |
| `0xB15D6906AA057EBD` | `0x044FC340` | `PLAYER::_ALTER_PLAYER_ACTION_CLEAR_ALL_FLAGS` | `u64,u64,u64,u64,u64,u64->` | `0x14451CCC0` | `rage.tools iter2-medium` |
| `0xAE27153E35C785F7` | `0x044FC3A0` | `PLAYER::_ALTER_PLAYER_ACTION_CLEAR_ALL_OVERRIDES` | `u64,u64,u64,u64,u64,u64->` | `0x14451CC30` | `rage.tools iter2-medium` |
| `0x00E281C3F67257A4` | `0x044FC400` | `PLAYER::_ALTER_PLAYER_ACTION_CLEAR_FLAG` | `u64,u64,u64,u64,u64,u64,i32->` | `0x14451CB90` | `rage.tools iter2-high` |
| `0x9CC36EC490BF8052` | `0x044FC470` | `PLAYER::_ALTER_PLAYER_ACTION_CLEAR_LABEL` | `u64,u64,u64,u64,u64,u64->` | `0x14451CB00` | `rage.tools iter2-high` |
| `0xBFA8DF38322848BE` | `0x044FC4D0` | `PLAYER::_ALTER_PLAYER_ACTION_CLEAR_LINKED_ENTITY` | `u64,u64,u64,u64,u64,u64->` | `0x14451CA70` | `rage.tools iter2-high` |
| `0x68F80E1C8592CDC2` | `0x044FC530` | `PLAYER::_ALTER_PLAYER_ACTION_SET_CONTEXT` | `u64,u64,u64,u64,u64,u64,u64,i32->` | `0x14451C9B0` | `rage.tools estimate low` |
| `0x1371DE4D38730410` | `0x044FC5B0` | `PLAYER::_ALTER_PLAYER_ACTION_SET_COORDS` | `u64,u64,u64,u64,u64,u64,v3->` | `0x14451C950` | `rage.tools exe-ghidra-medium` |
| `0x8E837F46F857E020` | `0x044FC620` | `PLAYER::_ALTER_PLAYER_ACTION_SET_FLAG` | `u64,u64,u64,u64,u64,u64,i32,b->` | `0x14451C8A0` | `rage.tools exe-ghidra-medium` |
| `0xA752236B2DB6B400` | `0x044FC690` | `PLAYER::_ALTER_PLAYER_ACTION_SET_HELP_TEXT` | `u64,u64,u64,u64,u64,u64,u64->` | `0x14451C7C0` | `rage.tools estimate low` |
| `0x4A38EC146ADCB8B0` | `0x044FC760` | `PLAYER::_ALTER_PLAYER_ACTION_SET_LABEL` | `u64,u64,u64,u64,u64,u64,u64->` | `0x14451C6E0` | `rage.tools estimate low` |
| `0x88DEDACFB3A4908C` | `0x044FC830` | `PLAYER::_ALTER_PLAYER_ACTION_SET_LINKED_ENTITY` | `u64,u64,u64,u64,u64,u64,u64,u64,u64,u64,u64,u64,u64,u64->` | `0x14451C2D0` | `rage.tools iter2-medium` |
| `0xCE3B788D5B3C6F40` | `0x044FC8B0` | `PLAYER::_ARE_ANY_PEDS_SUSPICIOUS_OF_PLAYER` | `i32->b` | `0x1419DB3F0` | `rage.tools iter2-medium` |
| `0xCB97AF87361838B0` | `0x044FCBA0` | `PLAYER::_BLOCK_PLAYER_ACTIVITY_FLAGS` | `i32->` | `0x14451BEA0` | `rage.tools iter1-medium` |
| `0xA0A1CFBB9A79C349` | `0x044FCE20` | `PLAYER::_CHANGE_PLAYER_PERSCHAR_ASYNC` | `u32,b,b,b,u64,i32->u64` | `0x14451BCD0` | `rage.tools exe-behaviour-medium` |
| `0x0AB768C90340657C` | `0x044FCEA0` | `PLAYER::_CHANGE_PLAYER_TO_PED` | `i32,h,b,b,b->b` | `0x14451BC50` | `rage.tools exe-behaviour-medium` |
| `0x110A18B434463D0D` | `0x044FD040` | `PLAYER::_CLEAR_ALLOW_PLAYER_ACTION_VERB` | `u32->` | `0x14451BBC0` | `rage.tools iter2-medium` |
| `0x485EF7B40D5F9D9C` | `0x044FD180` | `PLAYER::_CLEAR_INTERACTION_FLAG` | `i32->` | `0x14451BB00` | `rage.tools iter2-medium` |
| `0xEE562930C77C6B6D` | `0x044FD7C0` | `PLAYER::_CLEAR_PLAYER_ACTION_COUNTER` | `->` | `0x14451B690` | `rage.tools estimate low` |
| `0xFCD4AB663A57F260` | `0x044FD880` | `PLAYER::_CLEAR_PLAYER_ACTION_FLAGS` | `->` | `0x14451B660` | `rage.tools estimate low` |
| `0xB9A521A73F697B8F` | `0x044FD220` | `PLAYER::_CLEAR_PLAYER_ACTION_ICON` | `i32->` | `0x14451BAA0` | `rage.tools r1-high` |
| `0xEB7B262E17C63AED` | `0x044FD270` | `PLAYER::_CLEAR_PLAYER_ACTION_LABEL_FOR_HASH` | `i32->` | `0x14451BA70` | `rage.tools r1-high` |
| `0xF93FE5615A3D1926` | `0x044FD2C0` | `PLAYER::_CLEAR_PLAYER_ACTION_POINT_APPEARANCE` | `i32->` | `0x14451BA40` | `rage.tools r1-medium` |
| `0x6AF9F7BD3763C8DE` | `0x044FD310` | `PLAYER::_CLEAR_PLAYER_ACTION_POINT_CHARACTER_VOICE` | `i32->` | `0x14451BA10` | `rage.tools r1-medium` |
| `0xD918A29DFF970F1C` | `0x044FD360` | `PLAYER::_CLEAR_PLAYER_ACTION_POINT_DIALOGUE_CONTEXT` | `i32->` | `0x14451B9E0` | `rage.tools r1-medium` |
| `0xE395CAB147DE2867` | `0x044FD3B0` | `PLAYER::_CLEAR_PLAYER_ACTION_PROMPT_KEY_COUNT` | `i32->` | `0x14451B990` | `rage.tools r1-medium` |
| `0xFD4934121AAD0D2C` | `0x044FD400` | `PLAYER::_CLEAR_PLAYER_ACTION_PROMPT_KIND_BLOCKED` | `i32->` | `0x14451B970` | `rage.tools r1-medium` |
| `0xBF64780B15DB456B` | `0x044FD4A0` | `PLAYER::_CLEAR_PLAYER_ACTION_PROMPT_LABEL` | `i32->` | `0x14451B910` | `rage.tools iter2-high` |
| `0x9D88EF5E0845B08C` | `0x044FD450` | `PLAYER::_CLEAR_PLAYER_ACTION_PROMPT_LABEL_TEXT` | `i32->` | `0x14451B940` | `rage.tools iter2-high` |
| `0x9DBF793AA7A8D112` | `0x044FD4F0` | `PLAYER::_CLEAR_PLAYER_ACTION_TARGET_AT_COORDS` | `u32,h->` | `0x14451B8E0` | `rage.tools exe-behaviour-medium` |
| `0xA3F8F2105652CAD0` | `0x044FD550` | `PLAYER::_CLEAR_PLAYER_ACTION_TARGET_ON_ENTITY` | `u32,h->` | `0x14451B870` | `rage.tools exe-ghidra-medium` |
| `0xCC6B9B7C4603EBF7` | `0x044FD5B0` | `PLAYER::_CLEAR_PLAYER_BEHAVIOUR_OVERRIDE_CAMERA` | `->` | `0x14451B850` | `rage.tools estimate low` |
| `0x2B3D885A120B181C` | `0x044FD5F0` | `PLAYER::_CLEAR_PLAYER_BEHAVIOUR_OVERRIDE_CONTROL` | `->` | `0x14451B830` | `rage.tools estimate low` |
| `0xCCFB5B184D9361EA` | `0x044FD680` | `PLAYER::_CLEAR_PLAYER_CHARACTER_STATE_REQUEST` | `u32,i32,u32->` | `0x14451B7E0` | `rage.tools exe-ghidra-medium` |
| `0x7BAA80094083D246` | `0x044FD630` | `PLAYER::_CLEAR_PLAYER_CHARACTER_STATE_REQUEST_FOR_ALL` | `i32,u32->` | `0x14451B820` | `rage.tools iter2-medium` |
| `0xBDC33D7F6BA9DD3A` | `0x044FECB0` | `PLAYER::_CLEAR_PLAYER_CHARACTER_STATE_REQUEST_SLOT` | `i32,i32->` | `0x144519F50` | `rage.tools estimate low` |
| `0x8362737567DEB4D1` | `0x044FD9B0` | `PLAYER::_CLEAR_PLAYER_MULTIPLIER_OVERRIDE` | `i32->` | `0x14451B560` | `rage.tools exe-ghidra-consensus-3` |
| `0xA0AE833CB17398C0` | `0x044FD770` | `PLAYER::_CLEAR_PLAYER_POSITION_OFFSET_FROM_VEHICLE` | `i32->` | `0x14451B6C0` | `rage.tools exe-ghidra-medium` |
| `0x7AB3709D6F72B48D` | `0x044FD6D0` | `PLAYER::_CLEAR_PLAYER_WALK_AND_TALK_TARGET` | `i32->` | `0x14451B790` | `rage.tools r1-medium` |
| `0x415CCE4D7FD22084` | `0x044FD800` | `PLAYER::_CLEAR_RELATIONSHIP_VALUE_LOWER_BOUND` | `->` | `0x14451B680` | `rage.tools r2-medium` |
| `0x1801667A89FC9FD1` | `0x044FD840` | `PLAYER::_CLEAR_RELATIONSHIP_VALUE_UPPER_BOUND` | `->` | `0x14451B670` | `rage.tools r2-medium` |
| `0xEF835089D65467A5` | `0x04BC9550` | `PLAYER::_DISABLE_FIGHT_ACTION_FLAGS` | `i32->` | `0x144BED200` | `rage.tools iter2-medium` |
| `0xC42B2DC782D405C1` | `0x044FE380` | `PLAYER::_DISABLE_PLAYER_ACTION_CATEGORIES` | `i32->` | `0x14451A4C0` | `rage.tools exe-ghidra-consensus-3` |
| `0x2C9322C3CB89E22B` | `0x044FE520` | `PLAYER::_DOES_LOCAL_PLAYER_HAVE_RECENT_EVENT_A` | `->b` | `0x14451A300` | `rage.tools exe-ghidra-consensus` |
| `0xCDF221B2A7A3610B` | `0x044FE570` | `PLAYER::_DOES_LOCAL_PLAYER_HAVE_RECENT_EVENT_B` | `->b` | `0x14451A2C0` | `rage.tools exe-ghidra-consensus` |
| `0x20C9AE54C0C7B553` | `0x04BC9AB0` | `PLAYER::_ENABLE_FIGHT_ACTION_FLAGS` | `i32->` | `0x144BECBB0` | `rage.tools iter2-medium` |
| `0x5BEA2E0B99571F5A` | `0x04BF3C60` | `PLAYER::_GET_CHARACTER_STAT_VALUE` | `u32,i32->i32` | `0x144C08FC0` | `rage.tools exe-behaviour-medium` |
| `0x4C4D76F1366EEE3A` | `0x044FF020` | `PLAYER::_GET_CURRENT_PLAYER_SCRIPT_AREA_OF_TYPE` | `u64,i32->b` | `0x1413BE360` | `rage.tools iter2-medium` |
| `0xB649EB465F68C63D` | `0x03C1AD50` | `PLAYER::_GET_DISCOVERABLE_LINKED_NAME_HASH` | `u32->u32` | `0x143C1BFC0` | `rage.tools exe-ghidra-consensus` |
| `0xDA2DD28D9463378A` | `0x03C09650` | `PLAYER::_GET_DISCOVERABLE_NAME_HASH_FOR_MODEL` | `u64->i32` | `0x1416D1E40` | `rage.tools exe-behaviour-medium` |
| `0x08B4C7DCDAD55422` | `0x03C1ADC0` | `PLAYER::_GET_DISCOVERABLE_NAME_STRING_FOR_ENTITY` | `h,b->u64` | `0x143C1BEC0` | `rage.tools exe-ghidra-medium` |
| `0x181FBBDEB92ED425` | `0x04BCAC40` | `PLAYER::_GET_ENTITY_PROMPT_TARGET_HASH` | `->u32` | `0x144BEB660` | `rage.tools estimate low` |
| `0xBBCAC00C33D6CC3C` | `0x044FF740` | `PLAYER::_GET_HAS_INTERACTION_BEEN_COMPLETED` | `i32->b` | `0x144517E20` | `rage.tools exe-behaviour-medium` |
| `0x84F88E65F88D0782` | `0x044FF7A0` | `PLAYER::_GET_HAS_PLAYER_DISCOVERED_CHARACTER_NAME_SP` | `i32,i32,u32->b` | `0x1420F4E20` | `rage.tools listing-guess` |
| `0xD77E69A98E3441C5` | `0x044FF800` | `PLAYER::_GET_IS_BLOCKED_ENTITY_FOR_PLAYER_INTERACTION` | `i32,h->b` | `0x145E53F80` | `rage.tools r1-medium` |
| `0x17E941E849DD4541` | `0x044FF880` | `PLAYER::_GET_IS_BLOCKED_ENTITY_FOR_PLAYER_TARGETING` | `i32,h->b` | `0x145857370` | `rage.tools r1-medium` |
| `0x5592CCAF054A92DA` | `0x044FF900` | `PLAYER::_GET_IS_BLOCKED_VEHICLE_FOR_PLAYER_TARGETING` | `i32,h->b` | `0x144517DC0` | `rage.tools iter2-medium` |
| `0xA76AA64F6CC38FB0` | `0x044FF980` | `PLAYER::_GET_IS_DISCOVERED_CHARACTER_NAME_KNOWN` | `i32,i32,i32->b` | `0x144517D60` | `rage.tools exe-behaviour-medium` |
| `0xECFE09382F8125E7` | `0x044FFA40` | `PLAYER::_GET_LOCAL_PLAYER_AIM_ASSIST_MODE` | `->u32` | `0x144517D40` | `rage.tools exe-ghidra-consensus-3` |
| `0x9914C97A3B571487` | `0x044FFAA0` | `PLAYER::_GET_LOCAL_PLAYER_AIM_ASSIST_TYPE` | `->u32` | `0x144517D20` | `rage.tools estimate low` |
| `0x78981250A8645F75` | `0x044FFBA0` | `PLAYER::_GET_LOCAL_PLAYER_HOLD_INTERACTION_PROGRESS` | `i32->f32` | `0x144516F10` | `rage.tools iter2-medium` |
| `0x53D9A003883D029E` | `0x044FFCC0` | `PLAYER::_GET_LOCAL_PLAYER_INPUT_FOR_INTERACTION` | `i32->i32` | `0x144517C10` | `rage.tools iter2-medium` |
| `0xDFE5F354C7FB0E05` | `0x044FFD20` | `PLAYER::_GET_LOCAL_PLAYER_INTERACTION_ACTIVE` | `u32->b` | `0x144517C00` | `rage.tools estimate low` |
| `0xAD3F87AD7F34AACB` | `0x044FFD80` | `PLAYER::_GET_LOCAL_PLAYER_INTERACTION_TYPE_IN_MASK` | `i32->b` | `0x144517AD0` | `rage.tools iter2-medium` |
| `0xC1E644041A135A95` | `0x044FFDE0` | `PLAYER::_GET_LOCAL_PLAYER_INTERACTIVE_FOCUS_EXISTS` | `i32->b` | `0x145E53F00` | `rage.tools iter2-medium` |
| `0xBD8101C828AA9FE6` | `0x044FFEA0` | `PLAYER::_GET_LOCAL_PLAYER_TARGET_OF_ITEM_INTERACTION` | `i32,u64->b` | `0x144517960` | `rage.tools iter2-medium` |
| `0x3531BD2E5850AD1F` | `0x044FFFD0` | `PLAYER::_GET_LOOK_DIRECTION` | `->v2` | `0x144517860` | `rage.tools estimate low` |
| `0x1B7E4CAC5E23FB0F` | `0x04500630` | `PLAYER::_GET_MINIGAME_INTERACTION_PROGRESS` | `i32->f32` | `0x144516E20` | `rage.tools estimate low` |
| `0xCE7040474F13BC24` | `0x045006F0` | `PLAYER::_GET_NET_RELATIONSHIP_SCORE` | `->i32` | `0x1445175E0` | `rage.tools estimate low` |
| `0xDDDB538E4C474272` | `0x03E86CF0` | `PLAYER::_GET_PLAYER_CHARACTER_SWAP_ACTIVE` | `->b` | `0x143EB0740` | `rage.tools estimate low` |
| `0xC60B3730990C83E4` | `0x04500AF0` | `PLAYER::_GET_PLAYER_CURRENT_FOCUS_ENTITY` | `i32,u64->b` | `0x1445173D0` | `rage.tools iter2-high` |
| `0xB845C964C7984C2E` | `0x04500B50` | `PLAYER::_GET_PLAYER_CURRENT_FOCUS_INFO` | `i32,u64->b` | `0x144517360` | `rage.tools exe-ghidra-consensus-3` |
| `0x16DB948F087643BE` | `0x04BF47C0` | `PLAYER::_GET_PLAYER_DEATH_TYPE` | `->i32` | `0x144C07FB0` | `rage.tools iter2-medium` |
| `0xA55825FFCF7E16EF` | `0x04500D40` | `PLAYER::_GET_PLAYER_FITNESS_SETTINGS` | `u64->u64` | `0x140930000` | `rage.tools estimate low` |
| `0x27BFC989DE9F7B5B` | `0x04500D90` | `PLAYER::_GET_PLAYER_FITNESS_TABLE_ENTRY_BY_ID` | `u32,i32,u64->u64` | `0x144517240` | `rage.tools estimate low` |
| `0x2F989D7004B07C3F` | `0x04500DF0` | `PLAYER::_GET_PLAYER_FITNESS_TABLE_ENTRY_BY_LEVELS` | `u32,i32,i32,u64->u64` | `0x144517210` | `rage.tools estimate low` |
| `0x446DD3A2601305CF` | `0x04500E50` | `PLAYER::_GET_PLAYER_GROUP_NUM_ACTIONS` | `i32->i32` | `0x1445171F0` | `rage.tools exe-behaviour-medium` |
| `0xE6BEECFBD2FD1986` | `0x04500EB0` | `PLAYER::_GET_PLAYER_GROUP_OPTION_BY_NAME` | `i32,u32->i32` | `0x14186DB90` | `rage.tools exe-ghidra-medium` |
| `0xBBCCC7479BF59946` | `0x04500F10` | `PLAYER::_GET_PLAYER_GROUP_OPTION_BY_VERB` | `i32,u32->i32` | `0x1445171B0` | `rage.tools exe-ghidra-medium` |
| `0xCA41C9B9C49CCCF3` | `0x04500F70` | `PLAYER::_GET_PLAYER_GROUP_OPTION_FROM_INDEX` | `i32,i32->i32` | `0x144517120` | `rage.tools exe-ghidra-medium` |
| `0xADD262B0CC2E22FE` | `0x04501040` | `PLAYER::_GET_PLAYER_HOLD_INPUT_PROGRESS` | `i32->f32` | `0x144517060` | `rage.tools exe-behaviour-medium` |
| `0xEDC25D1410AB9091` | `0x045010A0` | `PLAYER::_GET_PLAYER_HOLD_NAMED_INPUT_PROGRESS` | `i32,u32->f32` | `0x144516FA0` | `rage.tools exe-behaviour-medium` |
| `0xBF38FE57EEE3BFBE` | `0x04501100` | `PLAYER::_GET_PLAYER_HOLD_PROGRESS` | `i32->f32` | `0x144516DD0` | `rage.tools exe-ghidra-medium` |
| `0x13EB5E998516C3BA` | `0x045012C0` | `PLAYER::_GET_PLAYER_IDEAL_AIM_TARGET` | `i32,u64->b` | `0x144516C90` | `rage.tools iter2-medium` |
| `0x71A21D7AE3FF7F6C` | `0x04501260` | `PLAYER::_GET_PLAYER_IDEAL_AIM_TARGET_BONE` | `i32,u64->b` | `0x144516D00` | `rage.tools iter2-medium` |
| `0x0CDE8ACB5D22736D` | `0x045011F0` | `PLAYER::_GET_PLAYER_ID_FROM_PLAYER_CHARACTER_HASH` | `i32->u32` | `0x144516D70` | `rage.tools exe-behaviour` |
| `0x23E1FA79050558B9` | `0x04BCE380` | `PLAYER::_GET_PROMPT_TARGET_ENTITY` | `->h` | `0x144BE9180` | `rage.tools estimate low` |
| `0x3F087225A764EE54` | `0x04BCE3E0` | `PLAYER::_GET_PROSPECTIVE_ENTRY_VEHICLE` | `b,b->h` | `0x144BE9110` | `rage.tools estimate low` |
| `0x079CC8ACD422F8FD` | `0x04501810` | `PLAYER::_GET_RELATIONSHIP_STATE` | `->i32` | `0x145F184E0` | `rage.tools exe-ghidra-consensus` |
| `0x3BD829C2732F126A` | `0x045017B0` | `PLAYER::_GET_RELATIONSHIP_STAT_INT` | `i32->i32` | `0x1445169A0` | `rage.tools exe-behaviour-medium` |
| `0x1042FF45EADB37E1` | `0x04501860` | `PLAYER::_GET_RELATIONSHIP_TIER` | `->u32` | `0x145F184B0` | `rage.tools exe-ghidra-medium` |
| `0x90E741FD01D39097` | `0x045018B0` | `PLAYER::_GET_RELATIONSHIP_VALUE` | `->f32` | `0x145F18490` | `rage.tools exe-ghidra-medium` |
| `0xDAE6089FC1D93D22` | `0x04501CF0` | `PLAYER::_GET_SCRIPTED_INTERACTION_COOLDOWN_STATE` | `u32->u32` | `0x145A12400` | `rage.tools exe-ghidra-consensus-3` |
| `0x5E217FC139B197E3` | `0x04501CA0` | `PLAYER::_GET_SCRIPT_AREAS_PLAYER_IS_IN` | `i32,u64->` | `0x144516640` | `rage.tools exe-behaviour-medium` |
| `0x31E7474CF5A25DAC` | `0x04501D50` | `PLAYER::_GET_SPOT_LIGHT_INNER_ANGLE` | `i32->f32` | `0x144516610` | `rage.tools exe-behaviour-medium` |
| `0xFCF65A8A1F781AF0` | `0x04501DB0` | `PLAYER::_GET_SPOT_LIGHT_OUTER_ANGLE` | `i32->f32` | `0x1445165E0` | `rage.tools exe-behaviour-medium` |
| `0x5C2CB31B3FF34ADB` | `0x04501E10` | `PLAYER::_GET_STANDALONE_INTERACTION_ENTITY` | `->h` | `0x144516560` | `rage.tools estimate low` |
| `0xCE0179A02562841D` | `0x04501E70` | `PLAYER::_GET_STANDARD_NAME_HASH_FOR_PED_MODEL` | `u64,i32,i32->i32` | `0x144516470` | `rage.tools estimate low` |
| `0xD17899AA468EB30F` | `0x04501F40` | `PLAYER::_GET_STORED_INTERACTION_ENTITY` | `->h` | `0x144516310` | `rage.tools estimate low` |
| `0x8E7E5529D775CC9F` | `0x04501FA0` | `PLAYER::_GET_STORY_CHARACTER_TEMPERAMENT_CONDITION` | `u32->i32` | `0x1445162F0` | `rage.tools exe-ghidra-consensus-3` |
| `0x6FD083FFCF8D1155` | `0x04502000` | `PLAYER::_GET_STORY_CHARACTER_TEMPERAMENT_LEVEL` | `u32->i32` | `0x1445162C0` | `rage.tools exe-ghidra-medium` |
| `0xDBC5FD94E329B1B7` | `0x04502060` | `PLAYER::_GET_STORY_CHARACTER_TEMPERAMENT_VALUE` | `i32->f32` | `0x144516290` | `rage.tools exe-behaviour-medium` |
| `0x54EB353FB695866D` | `0x045020C0` | `PLAYER::_GET_SUSPICION_LEVEL_OF_PED` | `h->f32` | `0x144516250` | `rage.tools exe-ghidra-consensus` |
| `0x1AD78A0216DC5A93` | `0x04502360` | `PLAYER::_GET_TIME_SINCE_PLAYER_RAN_RED_LIGHT` | `i32->i32` | `0x1445160B0` | `rage.tools iter1-medium` |
| `0xBB8CF52675D3F118` | `0x04502490` | `PLAYER::_GLOBALLY_BLOCK_INTERACTION_BY_NAME` | `u32->` | `0x144515F70` | `rage.tools exe-behaviour-medium` |
| `0x1E2183CFA8476A5B` | `0x04502530` | `PLAYER::_GRANT_INTERACTION` | `i32->` | `0x1420F4B00` | `rage.tools exe-ghidra-consensus-3` |
| `0x2BE0C75F0255927C` | `0x045024E0` | `PLAYER::_GRANT_INTERACTION_GROUP` | `i32->` | `0x1420F4B20` | `rage.tools exe-ghidra-consensus-3` |
| `0xE269CCAD7058F5EE` | `0x045025D0` | `PLAYER::_HALT_INTERACTION` | `i32->` | `0x1420F4AE0` | `rage.tools exe-ghidra-consensus-3` |
| `0xEE180F2C60D99935` | `0x04502580` | `PLAYER::_HALT_INTERACTION_GROUP` | `i32->` | `0x145E53E50` | `rage.tools exe-ghidra-consensus-3` |
| `0xF1249BCCAA424A1E` | `0x04502620` | `PLAYER::_HAS_ACTIVE_GLOBAL_INTERACTION` | `->b` | `0x145F18480` | `rage.tools exe-ghidra-consensus-3` |
| `0x28C9D763666638E0` | `0x045026D0` | `PLAYER::_HAS_INTERACTION_TASK_STARTED` | `i32->b` | `0x144515E80` | `rage.tools estimate low` |
| `0x822CE9FAF9E9B7DE` | `0x04502730` | `PLAYER::_HAS_PLAYER_STORED_CURRENT_VEHICLE` | `b->b` | `0x144515E70` | `rage.tools estimate low` |
| `0x5CFF2D77BF7C43F5` | `0x04502840` | `PLAYER::_HOLD_INTERACTION` | `i32->` | `0x145E53E10` | `rage.tools iter1-medium` |
| `0xD54B365970D5FA20` | `0x045027F0` | `PLAYER::_HOLD_INTERACTION_CLEAR` | `i32->` | `0x145E53E30` | `rage.tools iter1-medium` |
| `0xAE493F570ABD521B` | `0x04502890` | `PLAYER::_IMPOSE_PLAYER_DOUBLE_RANGE_THIS_FRAME` | `i32->` | `0x144515DC0` | `rage.tools estimate low` |
| `0x9D6986B2C94D16FD` | `0x04502930` | `PLAYER::_INCLUDE_INTERACTION` | `i32->` | `0x145E53DF0` | `rage.tools exe-ghidra-consensus-3` |
| `0xD3A9B7AF2AB611C6` | `0x045028E0` | `PLAYER::_INCLUDE_INTERACTION_GROUP` | `i32->` | `0x144515DA0` | `rage.tools exe-ghidra-consensus-3` |
| `0x5960D85E51D7D4E1` | `0x045029D0` | `PLAYER::_INHIBIT_INTERACTION` | `i32->` | `0x1420F4AA0` | `rage.tools exe-ghidra-consensus-3` |
| `0xE8BB5A4A12A329E1` | `0x04502980` | `PLAYER::_INHIBIT_INTERACTION_GROUP` | `i32->` | `0x1420F4AC0` | `rage.tools exe-ghidra-consensus-3` |
| `0x4541F51EECC19AE1` | `0x04502A20` | `PLAYER::_INSERT_PLAYER_CONTENT_HOLD` | `u32->` | `0x144515D60` | `rage.tools iter1-medium` |
| `0x379D9C2ABBEBA368` | `0x04502B20` | `PLAYER::_IS_CUSTOM_LOCOMOTION_STATE_ACTIVE` | `->b` | `0x144515D40` | `rage.tools estimate low` |
| `0xC7F3EAEFAB7558ED` | `0x04502C20` | `PLAYER::_IS_GAMEPLAY_VEHICLE_LOCOMOTION_STATE_ACTIVE` | `->b` | `0x144515C90` | `rage.tools estimate low` |
| `0x81CF99FFBB51FFFD` | `0x04502BD0` | `PLAYER::_IS_GAME_MODE_STATE_ACTIVE` | `->b` | `0x144515CE0` | `rage.tools estimate low` |
| `0xFB7F68BFFB948678` | `0x04502E00` | `PLAYER::_IS_INCLUDED_IN_PED_INTERACTIVE_FOCUS` | `h->b` | `0x144515B70` | `rage.tools estimate low` |
| `0x8BA5CC8DCA89ED52` | `0x04502E80` | `PLAYER::_IS_INTERACTION_DISABLED` | `i32->b` | `0x144515B50` | `rage.tools exe-ghidra-medium` |
| `0x930F936E10AE013E` | `0x04502EE0` | `PLAYER::_IS_INTERACTION_GROUP_VALID` | `i32->b` | `0x140FE7210` | `rage.tools exe-behaviour-medium` |
| `0x3960C73EA0A64600` | `0x04502F40` | `PLAYER::_IS_INTERACTION_INACTIVE` | `i32->b` | `0x144515B20` | `rage.tools estimate low` |
| `0x127634E91716C1A1` | `0x04502FA0` | `PLAYER::_IS_INTERACTION_READY` | `i32,b->b` | `0x1420F4A70` | `rage.tools iter2-medium` |
| `0xBEBA30120A24985E` | `0x04502DA0` | `PLAYER::_IS_IN_USE_STORY_CHARACTER` | `u32->b` | `0x144515B90` | `rage.tools estimate low` |
| `0x6261B91049114534` | `0x04BD1FF0` | `PLAYER::_IS_PLAYER_AIMING_AT_PED` | `h,i32->b` | `0x141419310` | `rage.tools exe-ghidra-consensus-3` |
| `0x07A98578D6B1A671` | `0x04503200` | `PLAYER::_IS_PLAYER_IN_VEHICLE_TASK` | `i32->b` | `0x1445159E0` | `rage.tools estimate low` |
| `0xBD224F14ACBC17C1` | `0x04503260` | `PLAYER::_IS_PLAYER_IN_VEHICLE_USING_AUTO_DRIVE` | `->b` | `0x144515980` | `rage.tools estimate low` |
| `0x46FD9602CCD0A14E` | `0x0445FDB0` | `PLAYER::_IS_PLAYER_SPAWNED` | `->b` | `0x140229100` | `rage.tools iter1-medium` |
| `0xFC9DAA97C5BAA3B1` | `0x045034B0` | `PLAYER::_IS_PLAYER_THIRD_PERSON_AIMING` | `->b` | `0x144515790` | `rage.tools estimate low` |
| `0x61A08CBC8E835091` | `0x04503500` | `PLAYER::_IS_PLAYER_TRANSIENT_FLAG_SET` | `i32,i32->b` | `0x145E53D50` | `rage.tools exe-ghidra-medium` |
| `0xEC17F3A2877D9F8F` | `0x044FCC90` | `PLAYER::_IS_PLAYER_VEHICLE_AUTO_DRIVE_ALLOWED` | `->b` | `0x14451BE20` | `rage.tools estimate low` |
| `0x317FC19343F91A7B` | `0x04503560` | `PLAYER::_IS_PROTAGONIST_PED_READY_FOR_SWITCH` | `h->b` | `0x144515750` | `rage.tools estimate low` |
| `0xBFAB5EA7388E1A98` | `0x045035C0` | `PLAYER::_IS_PROTAGONIST_RELATIONSHIP_BELOW_GOOD` | `->b` | `0x144515730` | `rage.tools exe-ghidra-consensus` |
| `0x40077D8A2516D4DC` | `0x04503610` | `PLAYER::_IS_PROTAGONIST_RELATIONSHIP_GOOD_OR_BETTER` | `->b` | `0x144515710` | `rage.tools iter2-medium` |
| `0x618C23260BB535A9` | `0x04503660` | `PLAYER::_IS_PROTAGONIST_RELATIONSHIP_HIGH` | `->b` | `0x144515710` | `rage.tools exe-ghidra-consensus` |
| `0x7FDE211BF54D8DD8` | `0x045036B0` | `PLAYER::_IS_PROTAGONIST_RELATIONSHIP_LEVEL_LOCKED` | `->b` | `0x1445156F0` | `rage.tools exe-ghidra-consensus` |
| `0x760409C0C75079C0` | `0x04503700` | `PLAYER::_IS_PROTAGONIST_RELATIONSHIP_LEVEL_LOW` | `->b` | `0x145F18460` | `rage.tools exe-ghidra-consensus` |
| `0x0250A25D02FF11AC` | `0x04503750` | `PLAYER::_IS_PROTAGONIST_RELATIONSHIP_LEVEL_MAX` | `->b` | `0x1445156D0` | `rage.tools exe-ghidra-medium` |
| `0x2B97DF47AF6EA711` | `0x045037A0` | `PLAYER::_IS_PROTAGONIST_RELATIONSHIP_LEVEL_MEDIUM` | `->b` | `0x1445156B0` | `rage.tools exe-ghidra-consensus` |
| `0xA4C7A256FEF781ED` | `0x045037F0` | `PLAYER::_IS_PROTAGONIST_RELATIONSHIP_LEVEL_MIN` | `->b` | `0x144515690` | `rage.tools exe-ghidra-consensus` |
| `0xD91F18C8268DCF73` | `0x04503840` | `PLAYER::_IS_PROTAGONIST_RELATIONSHIP_LEVEL_SUPPRESSED` | `->b` | `0x144515670` | `rage.tools iter2-medium` |
| `0x66290311F0CBB909` | `0x04503890` | `PLAYER::_IS_PROTAGONIST_RELATIONSHIP_VALUE_MAXED` | `->b` | `0x144515660` | `rage.tools exe-ghidra-consensus` |
| `0x80DAB6C990766F75` | `0x04503AC0` | `PLAYER::_IS_STORY_CHARACTER_TEMPERAMENT_HIGH` | `u32->b` | `0x144515500` | `rage.tools exe-behaviour-medium` |
| `0x4C95611645602345` | `0x04503B20` | `PLAYER::_IS_STORY_CHARACTER_TEMPERAMENT_LOW` | `u32->b` | `0x1445154D0` | `rage.tools exe-behaviour-medium` |
| `0x6CCA5195C8F61FA8` | `0x04503B80` | `PLAYER::_IS_STORY_CHARACTER_TEMPERAMENT_MEDIUM` | `u32->b` | `0x144515480` | `rage.tools exe-behaviour-medium` |
| `0xCEB79E5C9BB2370A` | `0x04503BE0` | `PLAYER::_IS_STORY_CHARACTER_UNLOCKED` | `i32->b` | `0x144515460` | `rage.tools exe-ghidra-medium` |
| `0xAAA541CDE20D92EE` | `0x04503C40` | `PLAYER::_IS_STORY_PARTNER_PENDING` | `->b` | `0x144515450` | `rage.tools estimate low` |
| `0x792FBBF0DA35D0F9` | `0x04503E60` | `PLAYER::_LOCK_PROTAGONIST_RELATIONSHIP_LEVEL` | `->` | `0x144515230` | `rage.tools iter2-high` |
| `0x99F1DCCA3222B48B` | `0x04503EA0` | `PLAYER::_MARK_DISCOVERABLE_DISCOVERED` | `i32,i32,i32->` | `0x1445151F0` | `rage.tools exe-behaviour-medium` |
| `0xC4ED6B529523720E` | `0x04503EF0` | `PLAYER::_MARK_DISCOVERABLE_KNOWN` | `i32,i32,i32->` | `0x1445151A0` | `rage.tools exe-ghidra-medium` |
| `0x4FA3C27CD75EC409` | `0x04503F40` | `PLAYER::_MODIFY_INFINITE_TRAIL_VISION` | `h,i32,b->` | `0x144515150` | `rage.tools listing-guess` |
| `0x0F91BE31F8AE2B9E` | `0x04504080` | `PLAYER::_MODIFY_PLAYER_UI_PROMPT` | `i32,u32,i32,b->` | `0x144514F20` | `rage.tools listing-guess` |
| `0x0658B9CA5C24C812` | `0x04504010` | `PLAYER::_MODIFY_PLAYER_UI_PROMPT_FOR_PED` | `i32,h,u32,i32,b->` | `0x144514F70` | `rage.tools listing-guess` |
| `0xC8CDC967C4EE1412` | `0x045040E0` | `PLAYER::_NOTIFY_LOCAL_PLAYER_OF_COORDS_AND_HEADING` | `v3,b,f32,i32->` | `0x144514EC0` | `rage.tools estimate low` |
| `0x37C2A57BF1776B43` | `0x04BF6E10` | `PLAYER::_NOTIFY_PLAYER_ARRESTED` | `->` | `0x144C05DB0` | `rage.tools exe-ghidra-consensus-3` |
| `0x6E1B592683AFCE7D` | `0x04BF6E50` | `PLAYER::_NOTIFY_PLAYER_DIED` | `->` | `0x144C05DA0` | `rage.tools iter2-medium` |
| `0xEE600F22A0657B1F` | `0x04504150` | `PLAYER::_NOTIFY_PLAYER_OF_SCRIPT_AREA` | `i32,i32->` | `0x144514E70` | `rage.tools estimate low` |
| `0x0CF3C62C507E765A` | `0x045041A0` | `PLAYER::_OVERRIDE_FOCUS_MODE` | `b,i32->` | `0x144514E60` | `rage.tools estimate low` |
| `0x924B1FEF0B26A913` | `0x045041F0` | `PLAYER::_OVERRIDE_INTERACTION_MODE` | `b,i32->` | `0x144514E50` | `rage.tools estimate low` |
| `0xFB9613A8A15AECAF` | `0x04504240` | `PLAYER::_OVERRIDE_PLAYER_STATE_HASH` | `i32,u32->` | `0x144514E20` | `rage.tools exe-ghidra-consensus-3` |
| `0xD7A5B49889717E51` | `0x04504290` | `PLAYER::_OVERRIDE_SPECIAL_FOCUS_PRESET_FOR_PED` | `h,i32,u32->` | `0x144514DF0` | `rage.tools exe-ghidra-medium` |
| `0xD552A25ECFC8B5DD` | `0x04504310` | `PLAYER::_OVERRIDE_SPECIAL_FOCUS_TYPE_FOR_PED` | `h,u32->` | `0x144514DC0` | `rage.tools estimate low` |
| `0x5D4685E6C5EFEE4F` | `0x04504390` | `PLAYER::_PERMANENTLY_SUPPRESS_PROTAGONIST_RELATIONSHIP` | `->` | `0x144514DA0` | `rage.tools iter2-medium` |
| `0x5A61BC091BDB0458` | `0x03E8EA20` | `PLAYER::_PLAYER_GET_ITEM_EFFECTS` | `u32,u64->` | `0x141BCA530` | `rage.tools exe-ghidra-consensus` |
| `0x33C12DA87A6E1196` | `0x045044E0` | `PLAYER::_PLAYER_PED_SET_FLAG_ENABLED` | `i32,b->` | `0x144514B60` | `rage.tools estimate low` |
| `0x16CA1E254AE061BD` | `0x04504530` | `PLAYER::_PLAYER_SET_BREATH_PERCENT_REMAINING` | `i32,f32->` | `0x144514AE0` | `rage.tools exe-ghidra-consensus-3` |
| `0xB448D91A495F1B5F` | `0x04504900` | `PLAYER::_REENABLE_PLAYER_ACTION_CATEGORIES` | `->` | `0x144514840` | `rage.tools iter2-medium` |
| `0x11FC6C41BCF22916` | `0x04504990` | `PLAYER::_REGISTER_ENTITY_FOCUS_TARGET` | `u64->u32` | `0x145E53BB0` | `rage.tools estimate low` |
| `0x43248C3614268FBD` | `0x045049F0` | `PLAYER::_REGISTER_ENTITY_INTERACTION` | `u64,u64->i32` | `0x145BEE080` | `rage.tools exe-behaviour-medium` |
| `0xB25C555AF7717B77` | `0x04504A50` | `PLAYER::_REGISTER_ENTITY_INTERACTIVE_FOCUS` | `h->u32` | `0x1403123E0` | `rage.tools exe-ghidra-medium` |
| `0x2C9D74213EE6EBC6` | `0x04504AD0` | `PLAYER::_REGISTER_GENERIC_INTERACTIVE_FOCUS` | `u64->u32` | `0x141BE4E80` | `rage.tools exe-ghidra-medium` |
| `0xCE0D593AE3BF0383` | `0x04504B30` | `PLAYER::_REGISTER_GENERIC_MODEL_ACTIVE` | `u32->` | **NOOP** | `rage.tools r1-stub` |
| `0x45CF7A3B32D3D988` | `0x04504B70` | `PLAYER::_REGISTER_GENERIC_TARGET_FOR_PLAYER` | `i32,h->b` | `0x1445147C0` | `rage.tools exe-ghidra-medium` |
| `0x8A98AA610C184525` | `0x04504BF0` | `PLAYER::_REGISTER_INTERACTION_CANCELLED_CALLBACK` | `i32,u64->` | `0x141914D40` | `rage.tools exe-ghidra-medium` |
| `0x3E19E6E89A725429` | `0x04504C50` | `PLAYER::_REGISTER_INTERACTION_COMPLETION_CALLBACK` | `i32,u64->` | `0x144514750` | `rage.tools exe-ghidra-medium` |
| `0xFFE8FBF09FF2555D` | `0x04504CB0` | `PLAYER::_REGISTER_INTERACTION_DISPLAY_TARGET` | `u64,i32->` | `0x14450D1B0` | `rage.tools estimate low` |
| `0x40CFD84F380A3AC0` | `0x04504D00` | `PLAYER::_REGISTER_INTERACTION_END_CALLBACK` | `i32,u64->` | `0x1445146E0` | `rage.tools exe-behaviour-medium` |
| `0x4C941FA2C85614FE` | `0x04504DD0` | `PLAYER::_REGISTER_INTERACTION_GROUP` | `u32,v3,h,v3,b,b,i32,b,b->i32` | `0x144513DD0` | `rage.tools exe-behaviour-medium` |
| `0xD3CF049D2B06083D` | `0x04504D60` | `PLAYER::_REGISTER_INTERACTION_GROUP_FROM_STRUCT` | `u64,u64,u64,u64,u64,u64,u64,u64,u64,u64,u64,u64,u64,u64,u64,u64,u64,u64->i32` | `0x1445141E0` | `rage.tools exe-behaviour-medium` |
| `0x19FD7C058006B8CD` | `0x04504EA0` | `PLAYER::_REGISTER_INTERACTION_ON_TRIGGERED` | `i32,u64->` | `0x141834AE0` | `rage.tools exe-behaviour-medium` |
| `0x9F9B421BBF06A4A4` | `0x04504F00` | `PLAYER::_REGISTER_INTERACTION_ON_USE_BEGIN` | `i32,u64->` | `0x144513D60` | `rage.tools exe-ghidra-medium` |
| `0x738CECCD5D3E098C` | `0x04504F60` | `PLAYER::_REGISTER_INTERACTION_ON_USE_CHANGED` | `i32,u64->` | `0x1459939B0` | `rage.tools exe-ghidra-medium` |
| `0x5223E33416987939` | `0x04504FC0` | `PLAYER::_REGISTER_INTERACTION_ON_USE_ENDED` | `i32,u64->` | `0x144513CF0` | `rage.tools exe-behaviour-medium` |
| `0x80354D9FD1E3C19F` | `0x045050E0` | `PLAYER::_REGISTER_STANDALONE_INTERACTION` | `i32,v3,h,v3,b,b,i32,b->i32` | `0x144513750` | `rage.tools exe-behaviour-medium` |
| `0x2B0F9CBA8D1367CD` | `0x04505020` | `PLAYER::_REGISTER_STANDALONE_INTERACTION_FROM_STRUCT` | `u64,u64,u64,u64,u64,u64,u64,u64,u64,u64,u64,u64,u64,u64,u64,u64,u64,u64,u64,u64,u64,i32->i32` | `0x144513AD0` | `rage.tools exe-behaviour-medium` |
| `0x0E602F844822A017` | `0x04505310` | `PLAYER::_REGISTER_WORLD_TRIGGER_FROM_STRUCT` | `u64->u32` | `0x145A7D590` | `rage.tools estimate low` |
| `0x52BAA7CC38F38D5B` | `0x04505370` | `PLAYER::_RELAY_TRACKED_STATE_CHANGE` | `i32->` | **NOOP** | `rage.tools iter2-stub` |
| `0xC450180DA3DD9F1F` | `0x045053B0` | `PLAYER::_REMOVE_ALL_AMBIENT_BLOCKING_SPHERES` | `->` | `0x144513740` | `rage.tools exe-ghidra-medium` |
| `0x0BEF45D465F8523F` | `0x045053F0` | `PLAYER::_REMOVE_ALL_AMBIENT_NEARBY_BLOCKING_SPHERES` | `v3,f32->` | `0x144513720` | `rage.tools r1-medium` |
| `0xEA6D46237CA963C7` | `0x04505600` | `PLAYER::_REMOVE_ENTITY_FROM_WORLD_TRIGGER` | `h,i32->b` | `0x144513270` | `rage.tools r1-medium` |
| `0x9C50EA5369F459D8` | `0x04C162D0` | `PLAYER::_REMOVE_LOCAL_PLAYER_CONTROL_OVERRIDE` | `i32->` | **NOOP** | `rage.tools exe-ghidra-consensus` |
| `0x985271180EE35A67` | `0x04505680` | `PLAYER::_REMOVE_PLAYER_DISCOVERABLE_OVERRIDE` | `i32,u64,i32->` | `0x144513230` | `rage.tools exe-ghidra-medium` |
| `0xEEDC4C8A4BC07989` | `0x045056D0` | `PLAYER::_REMOVE_PLAYER_DISCOVERABLE_SUPPRESSION` | `i32,u64,i32->` | `0x1445131F0` | `rage.tools exe-ghidra-medium` |
| `0x19029EC4DFC9512D` | `0x04505720` | `PLAYER::_REMOVE_PLAYER_INTERACTION_CONTEXT` | `i32,u32->` | `0x1445131B0` | `rage.tools estimate low` |
| `0xE41ABC868C0EEA17` | `0x045057D0` | `PLAYER::_REQUEST_INTERACTION_ENTITY_MODEL_RELEASE` | `u64->` | `0x141626650` | `rage.tools iter2-medium` |
| `0x3F46B351D9994B21` | `0x04505820` | `PLAYER::_REQUEST_INTERACTION_GROUP_REMOVE_OPTION` | `i32,u32->` | `0x144513150` | `rage.tools exe-ghidra-medium` |
| `0xF0A78BF97A818BD1` | `0x04505870` | `PLAYER::_REQUEST_INTERACTION_GROUP_SETTING` | `i32,u32->` | `0x144513110` | `rage.tools exe-ghidra-consensus-3` |
| `0xCFA33217B89C90E4` | `0x045058C0` | `PLAYER::_REQUEST_INTERACTION_PRIORITY` | `i32,u32->` | `0x1445130D0` | `rage.tools exe-behaviour-medium` |
| `0x27E79D1ED3E8D4CB` | `0x044611D0` | `PLAYER::_REQUEST_SCRIPT_TAG_ENTRY` | `u32,u32,i32,b,b->` | `0x1444817A0` | `rage.tools estimate low` |
| `0xA99AE56F6F8C13AB` | `0x04505A10` | `PLAYER::_RESET_PED_UI_PROMPTS_FOR_PLAYER` | `i32,h->` | `0x144513000` | `rage.tools exe-ghidra-medium` |
| `0xCBF2E7041A83E514` | `0x04505AD0` | `PLAYER::_RESET_PLAYER_ACTIVE_CHARACTER_STATE` | `i32->` | `0x144512F80` | `rage.tools exe-ghidra-medium` |
| `0x05A8BB5E53B65B80` | `0x04505B20` | `PLAYER::_RESET_PLAYER_AUTO_DEPLOY_HEIGHT` | `i32->` | `0x144512F40` | `rage.tools estimate low` |
| `0xEB7F0F5F5731E5B8` | `0x04505B70` | `PLAYER::_RESET_PLAYER_BEHAVIOUR_OVERRIDE_FLAGS` | `->` | `0x144512F20` | `rage.tools estimate low` |
| `0xB7B70316C9EB9659` | `0x04505BB0` | `PLAYER::_RESET_PLAYER_HEALTH_RECHARGE` | `i32->` | `0x144512F00` | `rage.tools exe-ghidra-medium` |
| `0x5C6F8422C801AE63` | `0x04505CD0` | `PLAYER::_RESET_PLAYER_SPECIAL_ABILITY` | `h,i32->` | `0x144512E50` | `rage.tools exe-ghidra-medium` |
| `0xFBAEC2554BC03245` | `0x04505C50` | `PLAYER::_RESET_PLAYER_SPECIAL_ABILITY_PART` | `h,i32,i32->` | `0x144512E80` | `rage.tools exe-ghidra-consensus-3` |
| `0x4670BDA1B8A2937B` | `0x044C2610` | `PLAYER::_RESET_SCRIPTED_PLAYER_MOVE_SPEED_MULTIPLIER` | `->` | `0x1444F1400` | `rage.tools exe-behaviour-medium` |
| `0xEE166C178BAE6C3F` | `0x04505D50` | `PLAYER::_RESET_SNEAK_NOISE_MULTIPLIERS` | `i32->` | `0x144512E10` | `rage.tools estimate low` |
| `0xE5D63792B56C6889` | `0x04505DA0` | `PLAYER::_RESET_SNEAK_NOISE_RADIUS` | `i32->` | `0x144512DD0` | `rage.tools estimate low` |
| `0xA124491FF5466661` | `0x04505DF0` | `PLAYER::_RESET_SNEAK_PROXIMITY_MIN_DISTANCE` | `->` | `0x144512DC0` | `rage.tools r2-medium` |
| `0x5F097CD78E049BE2` | `0x04505E30` | `PLAYER::_RESET_VEHICLE_TYPES_SUPPRESSED` | `->` | `0x144512DB0` | `rage.tools iter2-medium` |
| `0xDAAF288E4A0E2383` | `0x04505E70` | `PLAYER::_RESTORE_PLAYER_STATE_HASH` | `i32->` | `0x144512D80` | `rage.tools iter1-medium` |
| `0x1F8E421B2B0BE4E2` | `0x04505EC0` | `PLAYER::_REVOKE_PLAYER_CONTENT_HOLD` | `u32->` | `0x144512D40` | `rage.tools iter2-medium` |
| `0xC29F49177ABF643A` | `0x044613F0` | `PLAYER::_REVOKE_SCRIPT_TAG_ENTRY` | `u32,i32->` | `0x144481410` | `rage.tools r2-medium` |
| `0x96B4308CDB2AFE46` | `0x04461C00` | `PLAYER::_SAVE_GET_PLAYER_RESPAWN_COORDS` | `->v3` | `0x14447F600` | `rage.tools estimate low` |
| `0xF48DDC9DEA4ABEAA` | `0x045090B0` | `PLAYER::_SETUP_INTERACTION_PARAMETERS` | `i32,u64->` | `0x14450F860` | `rage.tools estimate low` |
| `0x6C50D96D6EBF8E00` | `0x04505F10` | `PLAYER::_SET_AI_PLAYER_DEFENSE_MODIFIER_AGAINST_AI` | `i32,f32->` | `0x144512CF0` | `rage.tools listing-guess` |
| `0xF4450B5400C2BB2D` | `0x04505F60` | `PLAYER::_SET_ALLOWED_PLAYER_ACTION_VERB` | `u32->` | `0x144512CE0` | `rage.tools estimate low` |
| `0xE6402D985973A366` | `0x03C12370` | `PLAYER::_SET_ALLOW_PLAYER_MODE_BIT_2` | `i32,b->` | `0x143C287C0` | `rage.tools estimate low` |
| `0x1F25C3E7BBDD3228` | `0x03C123C0` | `PLAYER::_SET_ALLOW_PLAYER_MODE_BIT_3` | `i32,b->` | `0x143C28770` | `rage.tools estimate low` |
| `0x9E147BC5472B7FB4` | `0x03C12410` | `PLAYER::_SET_ALLOW_PLAYER_MODE_BIT_4` | `i32,b->` | `0x143C28720` | `rage.tools estimate low` |
| `0xC77B034AD5AFFB48` | `0x03C12460` | `PLAYER::_SET_ALLOW_PLAYER_MODE_FLAG_1` | `i32,b->` | `0x143C286D0` | `rage.tools estimate low` |
| `0xFB6FD02E5B5417ED` | `0x04506020` | `PLAYER::_SET_AMBIENT_REACTION_DURATION` | `h,f32->` | `0x144512A60` | `rage.tools estimate low` |
| `0xB75562FC1AFDD722` | `0x04506440` | `PLAYER::_SET_BLOCK_ENTITY_FOR_PLAYER_INTERACTION` | `i32,h,b->` | `0x14594CC90` | `rage.tools exe-ghidra-consensus-3` |
| `0x4FBF328F0E1881D9` | `0x045064C0` | `PLAYER::_SET_BLOCK_ENTITY_FOR_PLAYER_TARGETING` | `i32,h,b->` | `0x14594C9E0` | `rage.tools exe-ghidra-consensus-3` |
| `0xC9441974E6FA0BD7` | `0x04BF8730` | `PLAYER::_SET_CHARACTER_STAT_VALUE` | `i32,i32,i32->` | `0x144C03DC0` | `rage.tools exe-behaviour-medium` |
| `0xA0F0F71565FF603E` | `0x044C3120` | `PLAYER::_SET_FLOW_STEALTH_LEVEL` | `i32->` | `0x1444EEB00` | `rage.tools estimate low` |
| `0xDDB8A43E03C55389` | `0x03E90730` | `PLAYER::_SET_GAMEPLAY_DEATH_ARREST_REASON` | `i32->` | `0x1457E1C60` | `rage.tools estimate low` |
| `0x8157FC4FAB4EF884` | `0x04506260` | `PLAYER::_SET_GAMEPLAY_RESTRICTED_MODE` | `i32,b->` | `0x144512980` | `rage.tools estimate low` |
| `0xA9E47CBABF8E33DD` | `0x04506300` | `PLAYER::_SET_IDENTITY_DISCOVERY_FEED_ENABLED` | `b->` | `0x144512960` | `rage.tools estimate low` |
| `0x8D5494F147225499` | `0x04506350` | `PLAYER::_SET_INTERACTION_AREA_ACTIVE` | `i32,b->` | `0x144512950` | `rage.tools estimate low` |
| `0xEDDAD55304277265` | `0x045063A0` | `PLAYER::_SET_INTERACTION_FLAG` | `i32->` | `0x144512930` | `rage.tools exe-ghidra-medium` |
| `0x34F56E76DC3AA7C8` | `0x045063F0` | `PLAYER::_SET_IS_ACTION_MODE_FORCED_FOR_PLAYER` | `b->` | `0x144512910` | `rage.tools estimate low` |
| `0x9A6A856B3A41D3AB` | `0x04506590` | `PLAYER::_SET_IS_SWITCH_PARTNER_ACTIVE` | `b->` | `0x1445128E0` | `rage.tools exe-behaviour-medium` |
| `0x76399274BA3EB397` | `0x044C34B0` | `PLAYER::_SET_ITEM_EFFECT_METER_ACTIVE` | `i32,b,b->` | `0x1444EE250` | `rage.tools estimate low` |
| `0x6C70E4773327B89A` | `0x04C16E40` | `PLAYER::_SET_LOCAL_PLAYER_CONTROL_OVERRIDE` | `i32,b->` | **NOOP** | `rage.tools exe-ghidra-consensus` |
| `0xE0550C30FFE276C6` | `0x04506C30` | `PLAYER::_SET_LOCAL_PLAYER_STATE_FLAGS` | `i32,i32,b->` | `0x144512270` | `rage.tools exe-ghidra-consensus-3` |
| `0xBFECBD7BB26944AA` | `0x04506E80` | `PLAYER::_SET_PARACHUTE_AUTO_DEPLOY_HEIGHT_FOR_PLAYER` | `i32,f32->` | `0x144511C00` | `rage.tools estimate low` |
| `0x4D5F7DEC800379F1` | `0x04506ED0` | `PLAYER::_SET_PARTIAL_LOCKON_ENTITY` | `i32,h->` | `0x144511AD0` | `rage.tools estimate low` |
| `0xABFD1F427D5D3214` | `0x04506F50` | `PLAYER::_SET_PARTNER_PLAYER_CHARACTER_HASH` | `i32->` | `0x145F18440` | `rage.tools exe-behaviour-medium` |
| `0x105DBD64EA6217F7` | `0x04506FA0` | `PLAYER::_SET_PARTNER_PLAYER_PED` | `h->` | `0x144511AB0` | `rage.tools exe-ghidra-consensus-3` |
| `0xACD35AD2F75B0765` | `0x044C3A00` | `PLAYER::_SET_PED_PLAYER_CHANGE_LOCK` | `b->` | `0x1444EDA90` | `rage.tools estimate low` |
| `0xA57D0A7C46C570F5` | `0x03E90E40` | `PLAYER::_SET_PED_SWAP_ACTIVE` | `b->` | `0x143E95DD0` | `rage.tools estimate low` |
| `0xE7AB508CEB716DB9` | `0x04507150` | `PLAYER::_SET_PLAYER_ACTION_DISPLAY_INDEX` | `i32,i32->` | `0x14581D190` | `rage.tools exe-ghidra-consensus-3` |
| `0xD05CADA973CF184D` | `0x045071A0` | `PLAYER::_SET_PLAYER_ACTION_ICON` | `i32,u32->` | `0x1445119C0` | `rage.tools estimate low` |
| `0x1932244C80CF42D2` | `0x045071F0` | `PLAYER::_SET_PLAYER_ACTION_LABEL_FOR_HASH` | `i32,u64,u32,i32->` | `0x1445118B0` | `rage.tools estimate low` |
| `0xF4E59044312A85F6` | `0x045072B0` | `PLAYER::_SET_PLAYER_ACTION_NO_LONGER_NEEDED` | `i32->` | `0x144511890` | `rage.tools iter2-medium` |
| `0x15233839FD942F2F` | `0x04507300` | `PLAYER::_SET_PLAYER_ACTION_PAUSED` | `i32,b->` | `0x145E53AE0` | `rage.tools estimate low` |
| `0x476D759F624BD885` | `0x04507350` | `PLAYER::_SET_PLAYER_ACTION_POINT_APPEARANCE` | `i32,u32->` | `0x144511820` | `rage.tools estimate low` |
| `0xA8EB713BC9EADFD5` | `0x045073A0` | `PLAYER::_SET_PLAYER_ACTION_POINT_CHARACTER_VOICE` | `i32,u32->` | `0x1445117B0` | `rage.tools estimate low` |
| `0x9D082B7562BFD308` | `0x045073F0` | `PLAYER::_SET_PLAYER_ACTION_POINT_CONTEXT_NAME` | `i32,u64->` | `0x1445116D0` | `rage.tools estimate low` |
| `0x095E71ED26659C90` | `0x045074B0` | `PLAYER::_SET_PLAYER_ACTION_POINT_DIALOGUE_CONTEXT` | `i32,u32->` | `0x144511660` | `rage.tools estimate low` |
| `0x500B1E24F3ADC6D1` | `0x04507500` | `PLAYER::_SET_PLAYER_ACTION_PROMPT_HOLD_TIMING` | `i32,i32,i32->` | `0x1445115F0` | `rage.tools estimate low` |
| `0x5A42A88C8E7AD8BB` | `0x04507550` | `PLAYER::_SET_PLAYER_ACTION_PROMPT_INPUT_TIMING` | `i32,i32,i32->` | `0x144511580` | `rage.tools estimate low` |
| `0xF634C00BC3BB6355` | `0x045075A0` | `PLAYER::_SET_PLAYER_ACTION_PROMPT_INPUT_WINDOW` | `i32,i32->` | `0x144511510` | `rage.tools estimate low` |
| `0xFFF1E79D2F051FFC` | `0x045075F0` | `PLAYER::_SET_PLAYER_ACTION_PROMPT_INTERACT_DISTANCE` | `i32,f32->` | `0x14186A4F0` | `rage.tools estimate low` |
| `0x5A8ADE4B0F7A70F5` | `0x04507640` | `PLAYER::_SET_PLAYER_ACTION_PROMPT_KEY_COUNT` | `i32,i32->` | `0x144511490` | `rage.tools estimate low` |
| `0xD5BE0FA996E3E704` | `0x04507690` | `PLAYER::_SET_PLAYER_ACTION_PROMPT_KEY_MASH_PARAMS` | `i32,i32,f32,f32,i32,f32->` | `0x1445113B0` | `rage.tools estimate low` |
| `0x8858FA4DABAF01CF` | `0x04507700` | `PLAYER::_SET_PLAYER_ACTION_PROMPT_KEY_RHYTHM_PARAMS` | `i32,i32,f32,f32->` | `0x144511300` | `rage.tools estimate low` |
| `0x35C0E668B47569B5` | `0x04507760` | `PLAYER::_SET_PLAYER_ACTION_PROMPT_KIND_BLOCKED` | `i32->` | `0x1445112E0` | `rage.tools estimate low` |
| `0x6377BDA09140EF83` | `0x04507870` | `PLAYER::_SET_PLAYER_ACTION_PROMPT_LABEL` | `i32,u32->` | `0x144511250` | `rage.tools exe-ghidra-medium` |
| `0xDA932CAEE92F54FB` | `0x045077B0` | `PLAYER::_SET_PLAYER_ACTION_PROMPT_LABEL_TEXT` | `i32,u64->` | `0x1445112C0` | `rage.tools exe-ghidra-medium` |
| `0xD4F9C2B334B25C21` | `0x045078C0` | `PLAYER::_SET_PLAYER_ACTION_PROMPT_ORDER` | `i32,i32->` | `0x1420F4870` | `rage.tools estimate low` |
| `0x0F8559501E73048A` | `0x04507910` | `PLAYER::_SET_PLAYER_ACTION_PROMPT_PROCESS_HASH` | `i32,u32->` | `0x1445111E0` | `rage.tools estimate low` |
| `0xD27A4E61E75152D3` | `0x04507960` | `PLAYER::_SET_PLAYER_ACTION_PROMPT_PROFILE` | `i32,u64->` | `0x144511180` | `rage.tools estimate low` |
| `0x45D685814FA02FEC` | `0x045079B0` | `PLAYER::_SET_PLAYER_ACTION_PROMPT_PROGRESS` | `i32,f32->` | `0x144511120` | `rage.tools exe-ghidra-medium` |
| `0x6835F9ADE2D4DF71` | `0x04507A00` | `PLAYER::_SET_PLAYER_ACTION_PROMPT_RADIAL_PROGRESS` | `i32,b,f32,b,f32->` | `0x1445110B0` | `rage.tools exe-ghidra-consensus-3` |
| `0x9716FF6D86EA6F24` | `0x04507A70` | `PLAYER::_SET_PLAYER_ACTION_PROMPT_SCALE` | `i32,f32->` | `0x144511040` | `rage.tools estimate low` |
| `0x948B0AEE2B0AB789` | `0x04507AC0` | `PLAYER::_SET_PLAYER_ACTION_PROMPT_SLOT_HASH` | `i32,i32,u32->` | `0x144511010` | `rage.tools estimate low` |
| `0x6176263D9ADFEB38` | `0x04507B10` | `PLAYER::_SET_PLAYER_ACTION_TARGET_AT_COORDS` | `u32,v3,u64->` | `0x144510FD0` | `rage.tools exe-ghidra-medium` |
| `0x6462C1BE6BD5B700` | `0x04507B70` | `PLAYER::_SET_PLAYER_ACTION_TARGET_ENTITY` | `u32,h,u64->` | `0x144510F50` | `rage.tools exe-ghidra-medium` |
| `0xDE8BEF85898FC871` | `0x04507BD0` | `PLAYER::_SET_PLAYER_AUTOPILOT_DISABLED` | `b,b->` | `0x144510EC0` | `rage.tools estimate low` |
| `0x6BE770A989A03770` | `0x04507C30` | `PLAYER::_SET_PLAYER_BEHAVIOUR_OVERRIDE_CAMERA` | `->` | `0x144510EA0` | `rage.tools estimate low` |
| `0x54A7A9BEF9C3D1B2` | `0x04507C70` | `PLAYER::_SET_PLAYER_BEHAVIOUR_OVERRIDE_FLAGS` | `i32,b->` | `0x144510E30` | `rage.tools estimate low` |
| `0x109F8E3B535BA223` | `0x04507D10` | `PLAYER::_SET_PLAYER_CAN_PICKUP_HAT` | `i32,b->` | `0x144510DB0` | `rage.tools listing-guess` |
| `0x255C369E30953857` | `0x04507E00` | `PLAYER::_SET_PLAYER_COOPERATE_PROMPT_THIS_FRAME` | `i32,v3,b,b->` | `0x144510C60` | `rage.tools context+layout` |
| `0x920468BD6B92B932` | `0x04507EF0` | `PLAYER::_SET_PLAYER_HAS_DISCOVERED_CHARACTER_NAME_SP` | `i32,i32,u32,b,b->` | `0x14161FCF0` | `rage.tools listing-guess` |
| `0xB47AFE1F79A7F3AB` | `0x04507F50` | `PLAYER::_SET_PLAYER_HEALTH_BOOST_ACTIVE` | `h,b,b->` | `0x144510A60` | `rage.tools exe-ghidra-consensus-3` |
| `0xAC416AA38CE5CC87` | `0x04508070` | `PLAYER::_SET_PLAYER_LEAD_AND_CONVERSE_TARGET` | `i32,h,u64->` | `0x1445108A0` | `rage.tools iter2-medium` |
| `0x653DF80E741CFB2E` | `0x04508180` | `PLAYER::_SET_PLAYER_POSITION_OFFSET_FROM_VEHICLE` | `i32,h,v3,f32,f32->b` | `0x1445105A0` | `rage.tools iter2-medium` |
| `0xF6D6BFE6D03EA251` | `0x045083B0` | `PLAYER::_SET_PLAYER_SPECIAL_ABILITY_PARAMS` | `h,i32,u64->` | `0x144510330` | `rage.tools exe-ghidra-consensus` |
| `0x307EF1D689D879F5` | `0x03E90F70` | `PLAYER::_SET_PLAYER_STATE_DEAD` | `->` | `0x143E95D30` | `rage.tools exe-behaviour` |
| `0x9D9CD2CF2AE9AF0E` | `0x03E90FB0` | `PLAYER::_SET_PLAYER_STATE_PLAYING` | `->` | `0x1459447E0` | `rage.tools exe-behaviour` |
| `0x6880512C68E877A4` | `0x045084B0` | `PLAYER::_SET_PLAYER_STATUS_TIMER` | `i32,i32,i32->` | `0x1445101D0` | `rage.tools estimate low` |
| `0xE62D59D72E80E65E` | `0x04508500` | `PLAYER::_SET_PLAYER_TARGETABILITY_OF_ENTITY` | `h,i32->` | `0x1445101B0` | `rage.tools exe-ghidra-adjudicated` |
| `0xAE02983B35A67F71` | `0x04508620` | `PLAYER::_SET_PLAYER_WALK_AND_TALK_TARGET` | `i32,h,u64->` | `0x14450FFD0` | `rage.tools iter2-medium` |
| `0xDE0658B8A0336CC0` | `0x04508680` | `PLAYER::_SET_PLAYER_WORLD_TRIGGER_TARGET` | `i32,u64->` | `0x14450FEE0` | `rage.tools estimate low` |
| `0x3F29BC097139E9E0` | `0x04508860` | `PLAYER::_SET_RELATIONSHIP_STATE` | `i32->` | `0x14450FDD0` | `rage.tools r1-high` |
| `0xE511D254B392363D` | `0x04508950` | `PLAYER::_SET_RELATIONSHIP_VALUE` | `i32,u32->` | `0x14450FDC0` | `rage.tools r1-high` |
| `0x2A5FB5EBF1CD7145` | `0x045088B0` | `PLAYER::_SET_RELATIONSHIP_VALUE_LOWER_BOUND` | `i32->` | `0x145F18420` | `rage.tools r1-high` |
| `0xB73A05ABFF4ED420` | `0x04508900` | `PLAYER::_SET_RELATIONSHIP_VALUE_UPPER_BOUND` | `i32->` | `0x145F18400` | `rage.tools r1-high` |
| `0x80F03F9F84F9BF26` | `0x044C3BE0` | `PLAYER::_SET_SCRIPTED_PLAYER_MOVE_SPEED_MULTIPLIER` | `f32,b->` | `0x1444ED960` | `rage.tools exe-behaviour-medium` |
| `0x4C0C8FDC23977D64` | `0x04508AF0` | `PLAYER::_SET_SHOW_INFO_CARD` | `i32,b->` | `0x14450FCB0` | `rage.tools hash-rdr3-community` |
| `0xF876C0378780331F` | `0x045089A0` | `PLAYER::_SET_SNEAK_NOISE_MULTIPLIERS` | `i32,f32,f32->` | `0x14450FD60` | `rage.tools estimate low` |
| `0x3AF152C8B50EC629` | `0x04508A00` | `PLAYER::_SET_SNEAK_NOISE_RADIUS` | `i32,f32->` | `0x14450FD00` | `rage.tools estimate low` |
| `0x7CFBFA5CE1F132D0` | `0x04508A50` | `PLAYER::_SET_SNEAK_PROXIMITY_MIN_DISTANCE` | `f32->` | `0x14450FCF0` | `rage.tools estimate low` |
| `0x5FA523DCFF45CCC2` | `0x04508B40` | `PLAYER::_SET_SPECIAL_ABILITY_TYPE` | `h,i32,i32->` | `0x14450FC60` | `rage.tools listing-guess` |
| `0x52D6F505B13A14A4` | `0x04508AA0` | `PLAYER::_SET_SPOT_LIGHT_ACTIVE_INDEX` | `i32->` | `0x14450FCE0` | `rage.tools estimate low` |
| `0x58ED5B3D7759DB80` | `0x04508BC0` | `PLAYER::_SET_SPOT_LIGHT_INNER_ANGLE` | `i32,f32->` | `0x14450FC30` | `rage.tools r1-medium` |
| `0x7F915646B0FA53CA` | `0x04508C10` | `PLAYER::_SET_SPOT_LIGHT_OUTER_ANGLE` | `i32,f32->` | `0x14450FC00` | `rage.tools r1-medium` |
| `0xB99BA0E3611EFFBB` | `0x04508C60` | `PLAYER::_SET_STORY_CHARACTER_TEMPERAMENT_CONDITION` | `i32,i32->` | `0x14450FBE0` | `rage.tools exe-behaviour-medium` |
| `0x87AEEACD9CD27646` | `0x04508CB0` | `PLAYER::_SET_STORY_CHARACTER_TEMPERAMENT_STATE` | `u32,u32->` | `0x14450FBC0` | `rage.tools exe-ghidra-medium` |
| `0x7EC277E8679C958F` | `0x04508D00` | `PLAYER::_SET_STORY_CHARACTER_TEMPERAMENT_SUPPRESSED` | `u32,b->` | `0x14450FBA0` | `rage.tools exe-ghidra-consensus-3` |
| `0x4FA3A918D3A62600` | `0x04508D50` | `PLAYER::_SET_STORY_CHARACTER_TEMPERAMENT_VALUE` | `u32,f32->` | `0x14450FB70` | `rage.tools exe-behaviour-medium` |
| `0x57B35A271FB52BD2` | `0x04508DA0` | `PLAYER::_SET_TENSION_OVERRIDE` | `h,f32,b->` | `0x14450FAE0` | `rage.tools estimate low` |
| `0x30E8571B2AD85E6A` | `0x04508E00` | `PLAYER::_SET_TENSION_RANGE` | `h,f32,f32->` | `0x14450FA70` | `rage.tools iter2-medium` |
| `0xB99A6A1A02BBBC84` | `0x04508E60` | `PLAYER::_SET_THREAT_SYSTEM_ENABLED` | `b->` | `0x14450FA60` | `rage.tools estimate low` |
| `0x5B05B42C8B16249B` | `0x04508EB0` | `PLAYER::_SET_TIME_OF_LAST_ARREST_OR_DEATH` | `b->` | `0x145F183E0` | `rage.tools exe-behaviour-medium` |
| `0xDB92BB9C153F1B6B` | `0x04508FB0` | `PLAYER::_SET_VEHICLE_RESPONDS_TO_PLAYER` | `h,b->` | `0x14450FA00` | `rage.tools estimate low` |
| `0x6A9862855B3B2CB4` | `0x04509010` | `PLAYER::_SET_VEHICLE_TYPES_SUPPRESSED` | `u64->` | `0x14450F8E0` | `rage.tools exe-ghidra-consensus-3` |
| `0x0C6D702E1CFE82CE` | `0x045092D0` | `PLAYER::_START_PLAYER_SWITCH_SCENE` | `u64->b` | `0x14450F5E0` | `rage.tools iter1-medium` |
| `0x1FA587E85DE97A2A` | `0x04509410` | `PLAYER::_SUBSCRIBE_PED_TO_INTERACTIVE_FOCUS` | `h,b->` | `0x14450F5C0` | `rage.tools estimate low` |
| `0xC6BE24CDE9C138D4` | `0x04509490` | `PLAYER::_SWITCH_STORY_PARTNER_STATE` | `i32->` | `0x14450F5B0` | `rage.tools estimate low` |
| `0x644F42ECD6C19481` | `0x045094E0` | `PLAYER::_TOGGLE_GAME_MODE_STATE` | `b->` | `0x14450F5A0` | `rage.tools estimate low` |
| `0x16C336425232BA14` | `0x04509530` | `PLAYER::_TRIGGER_PLAYER_STORED_VEHICLE_REQUEST` | `u64->b` | `0x14450F560` | `rage.tools estimate low` |
| `0xFBF3B1BC86379A34` | `0x0450BD20` | `PLAYER::_UI_PROMPT_SET_PLAYER_PED_MODE` | `i32,b->` | `0x14450C3D0` | `rage.tools iter1-medium` |
| `0xD5763288B2950DA6` | `0x0450A370` | `PLAYER::_UNLINK_ENTITY_FOCUS_TARGET` | `i32->` | `0x145E539A0` | `rage.tools estimate low` |
| `0x0F47A25C1177B3F4` | `0x0450A3C0` | `PLAYER::_UNLINK_INTERACTIVE_FOCUS` | `u64->` | `0x1420F4860` | `rage.tools estimate low` |
| `0x4A921D6297615511` | `0x0450A410` | `PLAYER::_UNLINK_WORLD_TRIGGER` | `i32->` | `0x145E53990` | `rage.tools estimate low` |
| `0xC0A47B91D6754971` | `0x0450A4B0` | `PLAYER::_UNLOCK_PLAYER_ACTIVITY_FLAGS` | `i32->` | `0x14450D360` | `rage.tools iter2-medium` |
| `0x5FA7F3EA1E9AB816` | `0x0450A540` | `PLAYER::_UNMARK_ACTIVE_MODEL` | `u64->` | `0x14450D340` | `rage.tools estimate low` |
| `0x68BFF247DAC48441` | `0x0450A590` | `PLAYER::_UNMARK_ENTITY_AS_PLAYER_TARGET` | `i32,h->b` | `0x14450D2F0` | `rage.tools exe-behaviour-medium` |
| `0xC0AA44A215CB8933` | `0x0450A610` | `PLAYER::_UNREGISTER_INTERACTION_CANCEL_CALLBACK` | `i32,u64->` | `0x1419E7150` | `rage.tools exe-ghidra-consensus` |
| `0x4940038CC22DA48C` | `0x0450A670` | `PLAYER::_UNREGISTER_INTERACTION_CANDIDATE_ENTITY` | `h->b` | `0x14450D220` | `rage.tools exe-ghidra-consensus` |
| `0x1398B9B9FEC0649D` | `0x0450A6D0` | `PLAYER::_UNREGISTER_INTERACTION_COMPLETION_CALLBACK` | `i32,u64->` | `0x14450D1F0` | `rage.tools exe-behaviour-medium` |
| `0xA39FA4DD3F91F338` | `0x0450A730` | `PLAYER::_UNREGISTER_INTERACTION_DISPLAY_TARGET` | `i32->` | `0x14450D1B0` | `rage.tools estimate low` |
| `0xD00BBC05BA38C563` | `0x0450A780` | `PLAYER::_UNREGISTER_INTERACTION_GROUP` | `i32->` | `0x141761000` | `rage.tools exe-ghidra-medium` |
| `0x9AFBCFD872BA77EC` | `0x0450A7D0` | `PLAYER::_UNREGISTER_INTERACTION_ON_TRIGGERED` | `i32,u64->` | `0x14199BF30` | `rage.tools exe-behaviour-medium` |
| `0x9CC6DDA5C7E2C82E` | `0x0450A830` | `PLAYER::_UNREGISTER_INTERACTION_ON_USE_BEGIN` | `i32,u64->` | `0x145B058F0` | `rage.tools exe-ghidra-medium` |
| `0x85D46A373AFC11FC` | `0x0450A890` | `PLAYER::_UNREGISTER_INTERACTION_ON_USE_COMPLETED` | `i32,u64->` | `0x145A6EF50` | `rage.tools exe-ghidra-consensus` |
| `0x49C4F0018C4927CC` | `0x0450A8F0` | `PLAYER::_UNREGISTER_INTERACTION_ON_USE_END` | `i32,u64->` | `0x14450D180` | `rage.tools exe-behaviour-medium` |
| `0x00F6E2618E1D85F7` | `0x0450A950` | `PLAYER::_UNREGISTER_STANDALONE_INTERACTION` | `i32->` | `0x1414F49F0` | `rage.tools exe-behaviour-medium` |
| `0xF707E2C0E9A5A84B` | `0x0450AAF0` | `PLAYER::_UNSUBSCRIBE_PED_FROM_INTERACTIVE_FOCUS` | `h->` | `0x14450D130` | `rage.tools estimate low` |
| `0xB4C04754C63F26C5` | `0x0450AC00` | `PLAYER::_UPDATE_PLAYER_INTERACTIVE_FOCUS_PRESET` | `i32,v3,h,u32->` | `0x14450CD70` | `rage.tools exe-ghidra-adjudicated` |
| `0x1347937AA833A71A` | `0x0450AB60` | `PLAYER::_UPDATE_PLAYER_INTERACTIVE_FOCUS_PRESET_WITH_HEADING` | `i32,v3,h,b,u32,f32,v3->` | `0x14450CF80` | `rage.tools exe-ghidra-adjudicated` |
