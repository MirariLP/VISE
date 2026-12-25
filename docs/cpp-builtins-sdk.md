# VISE C++20 Built-In Natives SDK (`vise_builtins.hpp`)

Header-only C++20 wrappers for all **165** VISE host-provided built-in natives (`VISE::_*`) across **21** namespaces.

- **Header:** [`sdk/include/vise_builtins.hpp`](../sdk/include/vise_builtins.hpp) (automatically includes [`vise.hpp`](../sdk/include/vise.hpp) and [`vise_story.hpp`](../sdk/include/vise_story.hpp))
- **CMake target:** `vise::sdk_cpp` (see [C/C++ SDK Quickstart](sdk-quickstart.md))
- **Dependencies:** C++20 standard library only (`<cstdint>`, `<optional>`); zero `<Windows.h>` dependency.

---

## Design & Conventions

### 1. Compile-Time Native Hash Constants

Every `VISE::_*` built-in native has a stable 64-bit ASCII-encoded `inline constexpr uint64_t` hash constant inside its namespace (for example, `vise::pools::get_capacity_hash = 0x56495345504C4350ull` for `"VISEPLCP"`). You can call the typed wrapper directly or pass the hash constant to `vise::Host::invoke_native` if you need custom marshaling.

### 2. `std::optional<T>` Error-Handling Contract

- Wrappers that return a value return `std::optional<T>` (`[[nodiscard]]`, `noexcept`).
- `std::nullopt` indicates a **transport or argument failure**: null required pointer, out-of-range buffer size, `host.invoke_native(...) != VISE_OK` (e.g. offline host or unready native), or fewer return cells than expected.
- A populated `std::optional<T>` carries the native's domain result (e.g. `0` for "not found", `-1` for "not ready", or `false` when the game declined the operation).
- Multi-value natives unpack into small value structs: `vise::spawn::TrackedCreateResult`, `vise::vehicle::VehicleParamInfo`, `vise::vehicle::PaintInfo`, `vise::phone::CallStateResult`, `vise::phone::SmsPollResult`, `vise::social::SocialEventResult`, `vise::story::FlowStatusInfo`, `vise::law::LawPedState`, and `vise::doors::DoorInfo`.
- Void-return natives (such as `vise::ui::set_interaction_prompt_text`) return `bool` (`true` when `invoke_native` returned `VISE_OK`).

### 3. `vise::NativeHandle` & `vise::Vec3`

GTA VI `1.0.2.1` entity handles are **16 bytes** (`{ uint64_t lo, hi }`), represented by `vise::NativeHandle` in [`vise.hpp`](../sdk/include/vise.hpp):

```cpp
vise::NativeHandle handle{};
if (handle.valid()) { // true when lo != 0 || hi != 0
    // Safe to pass to vise::vehicle, vise::pose, vise::pools, vise::spawn, etc.
}
```

World coordinates use `vise::Vec3{ float x, y, z }`.

### 4. Threading Contract

Call built-in native wrappers **only inside your `script_tick` callback** when `host.has_natives()` is `true`. Never call them during `vise_plugin_init`, `vise_plugin_shutdown`, or DX12 overlay/UI render callbacks; cache state on the script thread and read it from UI callbacks.

---

## Namespace Overview (21 Namespaces · 165 Built-In Natives)

| Namespace | Natives | Key Wrappers & Constants |
| :--- | :---: | :--- |
| `vise::subtitle` | 2 | `show`, `clear` |
| `vise::wardrobe` | 7 | `item_count`, `get_item`, `has_item`, `add_item` (overloaded for `uint32_t` or `vise::NativeHandle`), `grant`, `grant_v`, `slot_of` |
| `vise::spawn` | 10 | `create_ped`, `create_vehicle`, `create_object`, `create_ped_tracked`, `create_vehicle_tracked`, `create_object_tracked`, `create_result` (`TrackedCreateResult`), `create_release`, `give_item_to_ped` (`ItemGiveFit`), `set_entity_can_break` |
| `vise::vehicle` | 31 | Part params (`get/set_part_param_{f32,i32,bool}`, `reset_part_param`, `get_part_count`, `get_part_id_at`, `get_param_count`, `get_param_at` -> `VehicleParamInfo`); handling (`get/set_handling_f32`, `reset_handling_field`, `reset_handling`, `get_handling_field_{count,at,name_at}`); mod kits (`get_mod_kit_hash`, `get_mod_kit_group_count`, `get_mod_kit_item_{count,hash}`); plates, paints, presets & light groups (`set/get_plate_text`, `get_paint_count`, `get_paint_info_at` -> `PaintInfo`, `get_paint_rgb`, `get_preset_{count,at}`, `get_light_group_{count,at}`) |
| `vise::ui` | 5 | `show_hint`, `set_interaction_prompt_text`, `show_objective`, `clear_objective`, `add_text_message` |
| `vise::text` | 4 | `set_label`, `clear_label`, `get_label`, `set` |
| `vise::timecycle` | 3 | `set_var_override`, `clear_var_override`, `get_var` |
| `vise::gps` | 2 | `start_route`, `start_route_to_blip` |
| `vise::economy` | 6 | `add_cash`, `get_bank_balance`, `lx_bank`, `bank_credit`, `bank_room`, `bank_debit` + `pathset_wallet`, `pathset_bank`, `pathset_stash` |
| `vise::story` | 9 | Provided via `vise_story.hpp`: `run_flow`, `is_mission_active`, `flow_status` (`FlowStatusInfo`), `is_flow_running`, `active_node_count`, `active_node_at`, `active_nodes`, `refresh_flow`, `pass_node`, `save_write_count`, plus 266-node `missions` catalog & `find(...)` |
| `vise::items` | 15 | `info_find`, `info_count`, `info_hash_at`, `info_add`, `info_preload`, `own_kit`, `set_add_like`, `set_add_section`, `set_name`, `set_add_to_node`, `cost_set`, `cost_clear`, `load_outfit_collection`, `request_model_outfit`, `get_outfit_collection_item` |
| `vise::store` | 7 | `item_add`, `item_info`, `open_section`, `kit_loaded`, `item_show`, `racks_watch`, `counter_open` |
| `vise::phone` | 9 | `notify` (standard & timed), `play_sound`, `incoming_call`, `call_state` (`CallStateResult`), `end_call`, `sms_send`, `sms_set_replies`, `sms_poll_reply` (`SmsPollResult`), `sms_clear_thread` + notify/call/sound constants |
| `vise::social` | 10 | `register_profile`, `add_post`, `add_comment`, `set_like`, `poll_event` (`SocialEventResult`), `clear`, `snapshot`, `remove`, `set_image`, `set_interact` + `RecordKind`, `EventKind`, and profile/post/comment flags |
| `vise::runtime` | 2 | `game_image_base`, `game_memory` |
| `vise::pose` | 7 | `set_rotation`, `set_offset`, `set_scale`, `clear`, `clear_all`, `override_count`, `bone_count` |
| `vise::weapon` | 6 | `info_count`, `info_hash_at`, `info_get_u32`, `info_set_u32`, `info_reset`, `info_reset_all` |
| `vise::pools` | 6 | `get_capacity`, `get_count`, `snapshot`, `snapshot_at`, `find_nearest`, `count_in_radius` + `Kind::{ped, vehicle, object}` |
| `vise::weather` | 12 | `type_count`, `type_at`, `get/set/clear_snow_override`, `get_wetness`, `set/clear_wetness_override`, `set/clear_wind_direction_override`, `clock_get_ms_per_minute`, `clock_set_ms_per_minute` |
| `vise::law` | 6 | `get_ped_state` (`LawPedState`), `get_ped_flags`, `set_ped_flag`, `get_max_wanted`, `get_threat_state`, `get_ped_incident_id` |
| `vise::doors` | 6 | `get_count`, `snapshot`, `snapshot_at`, `get_info` (`DoorInfo`), `get_pos`, `find_nearest` |

---

## C++20 Plugin Snippets

All examples below assume you are inside a `script_tick` callback with a valid `vise::Host host` where `host.has_natives()` is `true`.

### `vise::spawn` — Tracked Vehicle Spawning

Queue an asynchronous spawn with `create_vehicle_tracked`, poll `create_result` across ticks until `TrackedState::ready`, then release the request slot with `create_release`:

```cpp
#include <vise_builtins.hpp>

struct PendingSpawn {
    uint32_t request_id = 0u;
    vise::NativeHandle vehicle{};
};

void tick_tracked_spawn(vise::Host host, PendingSpawn& state, uint64_t model_hash64,
                        vise::Vec3 pos, float heading_rad)
{
    if (state.request_id == 0u && !state.vehicle.valid()) {
        if (const auto req = vise::spawn::create_vehicle_tracked(host, model_hash64, pos, heading_rad);
            req && *req != 0u) {
            state.request_id = *req;
        }
        return;
    }

    if (state.request_id != 0u) {
        if (const auto res = vise::spawn::create_result(host, state.request_id)) {
            if (res->ready()) {
                state.vehicle = res->entity;
                (void)vise::spawn::create_release(host, state.request_id);
                state.request_id = 0u;
            } else if (res->status() == vise::spawn::TrackedState::failed) {
                (void)vise::spawn::create_release(host, state.request_id);
                state.request_id = 0u;
            }
        }
    }
}
```

### `vise::vehicle` — Handling & Part Parameter Tuning

Read and override live `f32` handling fields or vehicle part parameters, and restore them cleanly on unload:

```cpp
#include <vise_builtins.hpp>

void tune_vehicle_handling(vise::Host host, vise::NativeHandle veh, uint32_t field_hash)
{
    if (!veh.valid())
        return;

    if (const auto current = vise::vehicle::get_handling_f32(host, veh, field_hash)) {
        (void)vise::vehicle::set_handling_f32(host, veh, field_hash, *current * 1.25f);
    }

    // Enumerate installed part hashes on this vehicle
    if (const auto part_count = vise::vehicle::get_part_count(host, veh); part_count && *part_count > 0) {
        for (int32_t i = 0; i < *part_count; ++i) {
            const auto part_id = vise::vehicle::get_part_id_at(host, veh, i);
            (void)part_id;
        }
    }
}

void restore_vehicle_handling(vise::Host host, vise::NativeHandle veh)
{
    if (veh.valid())
        (void)vise::vehicle::reset_handling(host, veh);
}
```

### `vise::pools` — Pool Telemetry, Nearest Entity & Snapshots

Query guarded ped/vehicle/object pools without touching raw game memory:

```cpp
#include <vise_builtins.hpp>
#include <vector>

struct NearbySummary {
    int32_t peds_in_range = 0;
    int32_t vehs_in_range = 0;
    vise::NativeHandle nearest_vehicle{};
    std::vector<vise::NativeHandle> sampled_vehicles;
};

NearbySummary scan_nearby_entities(vise::Host host, vise::Vec3 player_pos,
                                   vise::NativeHandle player_veh, float radius = 80.0f)
{
    NearbySummary out{};

    if (const auto peds = vise::pools::count_in_radius(host, vise::pools::Kind::ped, player_pos, radius))
        out.peds_in_range = *peds;
    if (const auto vehs = vise::pools::count_in_radius(host, vise::pools::Kind::vehicle, player_pos, radius))
        out.vehs_in_range = *vehs;

    if (const auto nearest = vise::pools::find_nearest(host, vise::pools::Kind::vehicle,
                                                       player_pos, radius, player_veh);
        nearest && nearest->valid()) {
        out.nearest_vehicle = *nearest;
    }

    if (const auto count = vise::pools::snapshot(host, vise::pools::Kind::vehicle);
        count && *count > 0) {
        out.sampled_vehicles.reserve(static_cast<size_t>(*count));
        for (int32_t i = 0; i < *count; ++i) {
            if (const auto h = vise::pools::snapshot_at(host, vise::pools::Kind::vehicle, i);
                h && h->valid()) {
                out.sampled_vehicles.push_back(*h);
            }
        }
    }
    return out;
}
```

### `vise::pose` — Procedural Ped Bone Overrides

Apply local bone rotations, offsets, or scale overrides and clear them when finished:

```cpp
#include <vise_builtins.hpp>

void tilt_ped_bone(vise::Host host, vise::NativeHandle ped, int32_t bone_index)
{
    if (!ped.valid())
        return;

    if (const auto total = vise::pose::bone_count(host, ped); total && bone_index < *total) {
        // Degrees (rx, ry, rz) + blend weight [0..1]
        (void)vise::pose::set_rotation(host, ped, bone_index, 0.0f, 15.0f, 0.0f, 1.0f);
    }
}

void clear_ped_pose(vise::Host host, vise::NativeHandle ped)
{
    if (ped.valid())
        (void)vise::pose::clear_all(host, ped);
}
```

### `vise::weapon` — `CWeaponInfo` Field Inspection & Overrides

Inspect registered weapon hashes and override or reset `u32` fields on `CWeaponInfo`:

```cpp
#include <vise_builtins.hpp>

void override_weapon_field(vise::Host host, uint32_t weapon_hash,
                           uint32_t field_hash, uint32_t new_value)
{
    if (const auto prev = vise::weapon::info_get_u32(host, weapon_hash, field_hash)) {
        if (*prev != new_value)
            (void)vise::weapon::info_set_u32(host, weapon_hash, field_hash, new_value);
    }
}

void reset_all_weapon_overrides(vise::Host host)
{
    // Pass 0 to reset all weapons, or a specific weapon_hash for one weapon.
    (void)vise::weapon::info_reset_all(host, 0u);
}
```

### `vise::phone` — Notifications, SMS Threads & Calls

Push a phone notification, send an incoming SMS with reply choices, and poll for the player's reply:

```cpp
#include <vise_builtins.hpp>

void send_mission_sms(vise::Host host, uint32_t contact_id)
{
    (void)vise::phone::notify(host, contact_id, "Dispatcher", "New Job",
                              "Meet by the Vice City docks.", vise::phone::notify_sms);
    (void)vise::phone::play_sound(host, vise::phone::sound_notification);
    (void)vise::phone::sms_send(host, contact_id, "You ready to roll?",
                                vise::phone::sms_incoming);
    (void)vise::phone::sms_set_replies(host, contact_id, "On my way|Not right now");
}

void poll_mission_sms(vise::Host host, uint32_t contact_id)
{
    if (const auto poll = vise::phone::sms_poll_reply(host, contact_id);
        poll && poll->reply >= 0) {
        // 0 = "On my way", 1 = "Not right now"
        if (poll->reply == 0) {
            (void)vise::phone::incoming_call(host, contact_id, "Dispatcher", "Incoming Call");
        }
    }
}
```

### `vise::social` — In-Game Social Feed Profiles, Posts & Events

Register a profile, publish a post with a comment, and drain interaction events each tick:

```cpp
#include <vise_builtins.hpp>

void publish_social_post(vise::Host host)
{
    const auto profile_id = vise::social::register_profile(
        host, "vice_customs", "Vice Customs", "Daily builds from Leonida.",
        /*avatar_key=*/0u, /*followers=*/1240u, /*following=*/42u,
        /*contact_id=*/0u, /*contact_hash=*/0u, vise::social::profile_verified);
    if (!profile_id || *profile_id == 0u)
        return;

    const auto post_id = vise::social::add_post(
        host, *profile_id, /*image_key=*/0u,
        "Fresh twin-turbo tune ready for sunset runs.", "Vice Beach", "Just now", 18u);
    if (post_id && *post_id != 0u) {
        (void)vise::social::add_comment(host, *post_id, *profile_id,
                                        "vice_customs", "Drop by the garage anytime.");
    }
}

void drain_social_events(vise::Host host)
{
    while (const auto ev = vise::social::poll_event(host)) {
        if (ev->event_kind() == vise::social::EventKind::none)
            break;
        if (ev->event_kind() == vise::social::EventKind::post_liked) {
            // ev->primary_id is the liked post_id
        }
    }
}
```

### `vise::story` — Story Flow Catalog & Mission Jumps

Look up any of the 266 verified `1.0.2.1` story nodes via `vise::story::find`, trigger a flow jump, and poll active nodes:

```cpp
#include <vise_builtins.hpp>

void start_story_mission(vise::Host host, std::string_view mission_id_or_title)
{
    bool ambiguous = false;
    const vise::story::Mission* mission = vise::story::find(mission_id_or_title, ambiguous);
    if (!mission || ambiguous)
        return;

    if (const auto queued = vise::story::run_flow(host, mission->node); queued && *queued) {
        if (const auto st = vise::story::flow_status(host)) {
            const char* name = vise::story::status_name(st->status);
            host.log(VISE_LOG_INFO, name);
        }
    }
}
```

---

## See Also

- [C/C++ `.asi` SDK Quickstart](sdk-quickstart.md) — Plugin entry points, CMake setup, `vise-sdk-host`, and `<vise_game.hpp>`
- [C ABI Specification](abi.md) & [Natives ABI 1.1](natives-abi-1.1.md) — Low-level `vise_host_api_v1` and native call context
- [Story Flow & Save Protection](story-flow.md) — 266-node story graph and Luau `vise.story.*` bindings
