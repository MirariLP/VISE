-- VISE Luau Standard Library Type Definitions (`sdk/luau/vise_stdlib.d.luau`)
-- Typed interfaces for VISE's 24 flagship `scripts/lib/` modules (luau-lsp definition file).
--
-- VS Code setup (.vscode/settings.json):
--   "luau-lsp.types.definitionFiles": [
--     "sdk/luau/vise.d.luau",
--     "sdk/luau/vise_stdlib.d.luau"
--   ]
--
-- Usage in scripts:
--   local ViseHelpers: ViseHelpersModule = require("vise_helpers")
--   local Vehicle: VehicleHelpersModule = require("vehicle_helpers")
--   local GameUI: GameUiModule = require("game_ui")

-- ============================================================================
-- 1. scripts/lib/vise_helpers.luau
-- ============================================================================

type ViseTrackedSpawnStatus = "pending" | "ready" | "failed" | "timeout" | "released"

type ViseTrackedSpawnTask = {
    id: number,
    timeout: number,
    elapsed: number,
    done: boolean,
    status: ViseTrackedSpawnStatus,
    entity: string?,
    poll: (self: ViseTrackedSpawnTask, dt: number?) -> (ViseTrackedSpawnStatus, string?),
    release: (self: ViseTrackedSpawnTask) -> boolean,
}

type ViseHelpersModule = {
    KNOWN_MODEL_HASHES: { [string]: string },
    CAMERA_HASHES: { [string]: number },
    HUD_COLORS: { [string]: number },
    VEHICLE_LIGHTS: { [string]: number },
    WEAPON_CARRY_LIMITS: { [string]: number },
    CURRENCY_HASHES: { [string]: number },
    WEATHER_HASHES: { [string]: number },
    WATER_BOUNDS: { [string]: number },
    PedConfigFlag: { [string]: number },
    AcquaintanceType: { [string]: number },
    RELATIONSHIP_GROUPS: { [string]: number },
    TrackedSpawnState: { UNKNOWN: number, PENDING: number, READY: number, FAILED: number },
    DEFAULT_TRACKED_SPAWN_TIMEOUT_SEC: number,
    AUTO_DRIVE_SPEED: number,
    AUTO_DRIVE_MODE: number,
    AUTO_DRIVE_FLAGS: number,
    AUTO_DRIVE_STOP_RANGE: number,
    AUTO_DRIVE_STRAIGHT_DIST: number,
    SPRINT_BLEND_RATIO: number,
    clamp: (v: number, lo: number, hi: number) -> number,
    safe_dt: (dt: number, max_dt: number?) -> number,
    make_key_edge: () -> (number) -> boolean,
    model_hash64: (name: string) -> string,
    entity_exists: (handle: any) -> boolean,
    player_ped: () -> string?,
    current_vehicle: (ped: string?) -> string?,
    vehicle_rpm: (vehicle: string) -> (boolean, number),
    entity_coords: (entity: string, alive: boolean?) -> (boolean, number, number, number),
    entity_heading: (entity: string) -> (boolean, number),
    teleport_entity: (entity: string, x: number, y: number, z: number, heading: number?) -> boolean,
    set_weather: (weather_name: string?, transition_sec: number?) -> boolean,
    set_clock: (hour: number, minute: number?, second: number?, skip_time_event: boolean?) -> boolean,
    get_clock: () -> (boolean, number, number),
    entity_velocity: (entity: string, bone_idx: number?) -> (boolean, number, number, number),
    set_entity_health: (entity: string, health: number, respect_invincible: boolean?, p4: boolean?) -> boolean,
    set_wanted_level: (ped: string, level: number) -> boolean,
    get_wanted_level: (ped: string) -> (boolean, number),
    clear_wanted_level: (ped: string) -> boolean,
    set_ped_armour_zone: (ped: string, zone: number, value: number, apply_as_damage: boolean?) -> boolean,
    set_ped_armour_all_zones: (ped: string, per_zone_value: number) -> boolean,
    get_ped_total_armour: (ped: string) -> (boolean, number),
    clear_ped_tasks_immediately: (ped: string, clear_secondary: boolean?, reset_motion_state: boolean?) -> boolean,
    set_time_scale: (scale: number) -> boolean,
    create_camera: (cam_hash: number?, active: boolean?) -> number?,
    set_cam_coord: (cam: number, x: number, y: number, z: number, dirty_flag: boolean?) -> boolean,
    set_cam_rot: (cam: number, rx_rad: number, ry_rad: number, rz_rad: number, rot_order: number?, dirty_flag: boolean?) -> boolean,
    set_cam_fov: (cam: number, fov_deg: number) -> boolean,
    render_script_cams: (render: boolean, ease: boolean?, ease_time_ms: number?, force_relative_if_paused: boolean?, use_blend_out_struct: boolean?, rendering_options: number?) -> boolean,
    destroy_cam: (cam: number, destroy_all_threads: boolean?) -> boolean,
    is_waypoint_active: () -> boolean,
    get_waypoint_coords: () -> (boolean, number, number, number),
    set_new_waypoint_at_coord: (x: number, y: number, z: number, flags: number?) -> boolean,
    set_show_minimap_override: (show: boolean) -> boolean,
    load_scene_start_sphere: (x: number, y: number, z: number, radius: number?, flags: number?) -> boolean,
    is_load_scene_active: () -> boolean,
    is_load_scene_loaded: () -> boolean,
    load_scene_stop: () -> boolean,
    is_player_switch_in_progress: () -> boolean,
    set_vehicle_engine_health: (veh: string, norm_health: number) -> boolean,
    get_vehicle_engine_health: (veh: string) -> (boolean, number),
    set_vehicle_body_health: (veh: string, norm_health: number) -> boolean,
    set_vehicle_petrol_tank_health: (veh: string, norm_health: number) -> boolean,
    set_vehicle_dirt_level: (veh: string, dirt_level: number) -> boolean,
    repair_vehicle: (veh: string) -> boolean,
    set_vehicle_lights: (veh: string, mode: number) -> boolean,
    set_vehicle_all_lights_on: (veh: string, on: boolean) -> boolean,
    set_vehicle_forward_speed: (veh: string, speed_mps: number, flag: boolean?) -> boolean,
    set_vehicle_on_ground_properly: (veh: string, p1: boolean?, p2: number?, p3: boolean?) -> boolean,
    override_nitrous_capacity: (veh: string, capacity: number) -> boolean,
    set_nitrous_level: (veh: string, normalized_level: number) -> boolean,
    has_nitrous: (veh: string) -> boolean,
    is_nitrous_active: (veh: string) -> boolean,
    set_petrol_level_fraction: (veh: string, fraction: number) -> boolean,
    set_min_petrol_level_fraction: (veh: string, min_fraction: number) -> boolean,
    set_vehicle_doors_locked: (veh: string, lock_status: number) -> boolean,
    set_vehicle_doors_locked_for_ped: (veh: string, ped: string, locked: boolean) -> boolean,
    set_infinite_ammo_all: (ped: string, enabled: boolean) -> boolean,
    set_infinite_ammo_clip: (ped: string, enabled: boolean) -> boolean,
    get_inventory_id_from_ped: (ped: string) -> number?,
    set_longarm_carry_limit: (inv_id: number, limit: number) -> boolean,
    reset_longarm_carry_limit: (inv_id: number) -> boolean,
    set_outgoing_damage_multiplier: (ped: string, multiplier: number) -> boolean,
    set_explosive_ammo_cheat: (enabled: boolean, player_idx: number?) -> boolean,
    set_fire_ammo_cheat: (enabled: boolean, player_idx: number?) -> boolean,
    get_item_quantity_in_pathset: (inv_id: number, item_hash: number, pathset_hash: number) -> (boolean, number),
    get_currency_balance: (inv_id: number, pathset_hash: number?) -> (boolean, number),
    credit_bank_account: (amount: number) -> (boolean, number),
    get_bank_room: () -> (boolean, number),
    debit_bank_account: (amount: number) -> (boolean, number),
    is_night_time: () -> boolean,
    get_ms_per_game_minute: () -> (boolean, number),
    set_curr_weather_state: (prev_hash: number, next_hash: number, blend: number?, freeze: boolean?) -> boolean,
    set_wind_speed: (speed_mps: number) -> boolean,
    set_puddle_level_override: (level: number) -> boolean,
    remove_wetness: () -> boolean,
    override_ocean_beaufort_scale: (scale: number, immediate: boolean?) -> boolean,
    set_global_water_height_offset: (offset_meters: number) -> boolean,
    set_calmed_wave_height_scaler: (scaler: number) -> boolean,
    reset_water_grid_centre: () -> boolean,
    clear_water_effect_areas: () -> boolean,
    set_ped_config_flag: (ped: string, flag_id: number, value: boolean) -> boolean,
    get_ped_config_flag: (ped: string, flag_id: number) -> boolean,
    set_seatbelt: (ped: string, enabled: boolean) -> boolean,
    set_infinite_stamina: (ped: string, enabled: boolean) -> boolean,
    set_no_critical_hits: (ped: string, enabled: boolean) -> boolean,
    set_never_drown: (ped: string, enabled: boolean) -> boolean,
    set_no_ragdoll: (ped: string, enabled: boolean) -> boolean,
    set_vehicle_density_cap: (cap: number) -> boolean,
    set_vehicle_density_this_frame: (mult: number) -> boolean,
    set_random_vehicle_density_this_frame: (mult: number) -> boolean,
    set_parked_vehicle_density_this_frame: (mult: number) -> boolean,
    set_ped_density_this_frame: (mult: number) -> boolean,
    set_scenario_ped_density_this_frame: (mult: number) -> boolean,
    apply_ghost_town_this_frame: () -> boolean,
    apply_chaos_traffic_this_frame: (mult: number?) -> boolean,
    clear_area: (x: number, y: number, z: number, radius: number, clear_flags_hex: string?) -> boolean,
    get_ped_group_index: (ped: string) -> string?,
    set_ped_as_group_leader: (ped: string, group: string, force_replace: boolean?) -> boolean,
    set_ped_as_group_member: (ped: string, group: string) -> boolean,
    set_ped_never_leaves_group: (ped: string, enabled: boolean) -> boolean,
    set_relationship_between_groups: (rel_type: number, group1_hash: number, group2_hash: number) -> boolean,
    set_ped_relationship_group_hash: (ped: string, group_hash: number) -> boolean,
    get_ped_relationship_group_hash: (ped: string) -> (boolean, number),
    drive_vehicle_to_coord: (vehicle: string, x: number, y: number, z: number, speed: number?) -> boolean,
    apply_sprint_indoors: (ped: string, enabled: boolean, cap_held: boolean) -> (boolean, boolean),
    clear_ambient_blocking_spheres: () -> boolean,
    tracked_spawn_available: () -> boolean,
    create_ped_tracked: (model: string, x: number, y: number, z: number, heading_rad: number?) -> number,
    create_vehicle_tracked: (model: string, x: number, y: number, z: number, heading_rad: number?) -> number,
    create_object_tracked: (model: string, x: number, y: number, z: number, dynamic: boolean?) -> number,
    create_result: (request_id: number) -> (number, string?),
    create_release: (request_id: number) -> boolean,
    new_tracked_spawn: (request_id: number, timeout_sec: number?) -> ViseTrackedSpawnTask?,
    spawn_ped_tracked: (model: string, x: number, y: number, z: number, heading_rad: number?, timeout_sec: number?) -> ViseTrackedSpawnTask?,
    spawn_vehicle_tracked: (model: string, x: number, y: number, z: number, heading_rad: number?, timeout_sec: number?) -> ViseTrackedSpawnTask?,
    spawn_object_tracked: (model: string, x: number, y: number, z: number, dynamic: boolean?, timeout_sec: number?) -> ViseTrackedSpawnTask?,
    await_tracked_spawn: (request_id: number, max_frames: number?) -> (boolean, string?, string),
    cleanup: () -> boolean,
    register_unload_cleanup: () -> boolean,
}

-- ============================================================================
-- 2. scripts/lib/vehicle_helpers.luau
-- ============================================================================

type VehicleHealthInfo = {
    ok: boolean,
    engine: number,
    body: number,
    petrol: number,
    dirt: number,
    engine_pct: number,
    body_pct: number,
}

type VehiclePartParamInfo = {
    hash: number,
    tag: number,
}

type VehicleHandlingFieldInfo = {
    hash: number,
    name: string,
}

type StandoutVehicleVariantInfo = {
    model: string,
    display: string,
    category: string,
    preset_hash: number,
    spec: string,
}

type VehicleHelpersModule = {
    MPS_TO_KMH: number,
    MPS_TO_MPH: number,
    KMH_TO_MPH: number,
    DEFAULT_MAX_SPEED_MPS: number,
    MIN_FORWARD_SPEED_MPS: number,
    MAX_FORWARD_SPEED_MPS: number,
    PartParamTag: { UNKNOWN: number, BOOL: number, F32: number, U32: number, I32: number },
    STANDOUT_VARIANTS: { StandoutVehicleVariantInfo },
    mps_to_kmh: (mps: number) -> number,
    mps_to_mph: (mps: number) -> number,
    kmh_to_mps: (kmh: number) -> number,
    mph_to_mps: (mph: number) -> number,
    kmh_to_mph: (kmh: number) -> number,
    mph_to_kmh: (mph: number) -> number,
    rad_to_heading_deg: (heading_rad: number) -> number,
    heading_cardinal: (heading_rad: number) -> string,
    format_speed: (speed_mps: number, use_mph: boolean?, decimals: number?) -> string,
    format_speed_from_kmh: (kmh: number, use_mph: boolean?, decimals: number?) -> string,
    format_heading: (heading_rad: number) -> string,
    format_telemetry: (speed_mps: number, heading_rad: number, use_mph: boolean?) -> string,
    is_valid_vehicle: (veh: any) -> boolean,
    current_vehicle: (ped: string?) -> string?,
    get_speed_mps: (veh: string) -> (boolean, number),
    get_speed_kmh: (veh: string) -> (boolean, number),
    get_speed_mph: (veh: string) -> (boolean, number),
    get_heading_rad: (veh: string) -> (boolean, number),
    get_heading_deg: (veh: string) -> (boolean, number),
    is_engine_running: (veh: string) -> boolean,
    is_on_all_wheels: (veh: string) -> boolean,
    set_forward_speed: (veh: string, speed_mps: number, set_flag: boolean?) -> boolean,
    apply_boost: (veh: string, delta_mps: number, max_mps: number?, require_wheels: boolean?) -> (boolean, number),
    get_health: (veh: string) -> VehicleHealthInfo,
    clean: (veh: string) -> boolean,
    repair: (veh: string, clean_dirt: boolean?, restart_engine: boolean?) -> boolean,
    flip_upright: (veh: string) -> boolean,
    part_params_available: () -> boolean,
    get_part_param_f32: (veh: string, part_id: number | string, param: number | string) -> (boolean, number),
    set_part_param_f32: (veh: string, part_id: number | string, param: number | string, value: number) -> boolean,
    get_part_param_i32: (veh: string, part_id: number | string, param: number | string) -> (boolean, number),
    set_part_param_i32: (veh: string, part_id: number | string, param: number | string, value: number) -> boolean,
    get_part_param_bool: (veh: string, part_id: number | string, param: number | string) -> (boolean, boolean),
    set_part_param_bool: (veh: string, part_id: number | string, param: number | string, value: boolean) -> boolean,
    reset_part_param: (veh: string, part_id: number | string, param: number | string) -> boolean,
    get_part_count: (veh: string) -> number,
    get_part_id_at: (veh: string, index: number) -> number,
    list_part_ids: (veh: string) -> { number },
    get_param_count: () -> number,
    get_param_at: (index: number) -> (number, number),
    list_params: (max_entries: number?) -> { VehiclePartParamInfo },
    parse_model_preset: (spec: string) -> (boolean, string, number?),
    format_model_preset: (model: string, preset_hash: number?) -> string,
    find_standout_variant: (model_or_preset: string | number, preset_hash: number?) -> StandoutVehicleVariantInfo?,
    apply_preset: (veh: string, preset_hash: number | string) -> boolean,
    handling_available: () -> boolean,
    handling_fields: () -> { VehicleHandlingFieldInfo },
    get_handling: (veh: string, field_or_hash: number | string) -> (boolean, number),
    set_handling: (veh: string, field_or_hash: number | string, value: number) -> boolean,
    reset_handling_field: (veh: string, field_or_hash: number | string) -> boolean,
    reset_handling: (veh: string) -> boolean,
    get_mod_kit_hash: (veh: string) -> number,
    mod_kit_groups: (kit_hash: number | string) -> number,
    mod_kit_items: (kit_hash: number | string, group_index: number) -> { number },
}

-- ============================================================================
-- 3. scripts/lib/world_helpers.luau
-- ============================================================================

type WorldWeatherPreset = {
    name: string,
    label: string,
    hash: number,
}

type WorldHelpersModule = {
    AUTO_BEAUFORT: number,
    MIN_BEAUFORT: number,
    MAX_BEAUFORT: number,
    DEFAULT_TIME_SCALE: number,
    MIN_TIME_SCALE: number,
    MAX_TIME_SCALE: number,
    WEATHER_NAMES: { string },
    WEATHER_PRESETS: { WorldWeatherPreset },
    clamp_beaufort: (scale: number) -> number,
    clamp_time_scale: (scale: number) -> number,
    get_weather_preset: (name: string) -> WorldWeatherPreset?,
    weather_label: (name: string) -> string,
    beaufort_label: (scale: number) -> string,
    format_clock: (hours: number, minutes: number, seconds: number?, use_12h: boolean?) -> string,
    format_time_scale: (scale: number) -> string,
    get_clock: () -> (boolean, number, number, number),
    set_clock: (hours: number, minutes: number?, seconds: number?, immediate: boolean?) -> boolean,
    pause_clock: (paused: boolean) -> boolean,
    is_clock_paused: () -> (boolean, boolean),
    set_weather: (weather: string | number, frozen: boolean?, next_weather: (string | number)?, blend: number?) -> boolean,
    transition_weather: (weather: string | number, transition_sec: number?, persist: boolean?) -> boolean,
    reset_weather: () -> boolean,
    trigger_lightning: () -> boolean,
    set_ocean_beaufort: (scale: number, enabled: boolean?) -> boolean,
    reset_ocean_beaufort: () -> boolean,
    set_time_scale: (scale: number) -> (boolean, number),
    reset_time_scale: () -> boolean,
    cleanup_modified: () -> boolean,
    reset_all: () -> boolean,
    register_unload_cleanup: (restore_all_overrides: boolean?) -> boolean,
}

-- ============================================================================
-- 4. scripts/lib/body_rig.luau
-- ============================================================================

type BodyRigStatus = {
    enabled: boolean,
    active: boolean,
    loaded: number,
    total: number,
    failed: number,
}

type BodyRigHandle = {
    set_enabled: (self: BodyRigHandle, enabled: boolean) -> (),
    toggle: (self: BodyRigHandle) -> boolean,
    status: (self: BodyRigHandle) -> BodyRigStatus,
    update: (self: BodyRigHandle, dt: number, explicit_ped: any?) -> (),
    remove: (self: BodyRigHandle, reason: string?) -> (),
}

type BodyRigModule = {
    BONES: { [string]: any },
    new: (opts: { [string]: any }) -> BodyRigHandle,
    roblox_r15: (opts: { [string]: any }?) -> BodyRigHandle,
}

-- ============================================================================
-- 5. scripts/lib/body_prop.luau
-- ============================================================================

type BodyPropHandle = {
    is_worn: (self: BodyPropHandle) -> boolean,
    settled: (self: BodyPropHandle) -> boolean,
    update: (self: BodyPropHandle, dt: number, want: boolean, ped: string?) -> (),
    remove: (self: BodyPropHandle, reason: any?) -> (),
    forget: (self: BodyPropHandle) -> (),
    sweep: (self: BodyPropHandle) -> (),
}

type BodyPropModule = {
    hooks: { [string]: any },
    new: (opts: { [string]: any }) -> BodyPropHandle,
}

-- ============================================================================
-- 6. scripts/lib/ui_kit.luau
-- ============================================================================

type UiKitModule = {
    version: string,
    band: any,
    draw: any,
    hooks: any,
    input: any,
    list: any,
    look: any,
    need_text: (text: string) -> boolean,
    notify: any,
    parts: any,
    text_ready: (text: string?) -> boolean,
    focus: (f: any) -> (),
    unfocus: (f: any) -> (),
    replace: (old: any, new: any) -> (),
    busy: () -> boolean,
    world_dim: () -> boolean,
    close_all: () -> (),
    toggle: (label: string, value: boolean?, on_change: ((boolean) -> ())?) -> { [string]: any },
    slider: (label: string, o: { [string]: any }?, on_change: ((number) -> ())?) -> { [string]: any },
    choice: (label: string, options: { string }, index: number?, on_change: ((string, number) -> ())?) -> { [string]: any },
    submenu: (label: string, menu: any, opts: { [string]: any }?) -> { [string]: any },
    header: (label: string) -> { [string]: any },
    info: (label: string, text: string?, opts: { [string]: any }?) -> { [string]: any },
    action: (label: string, fn: ((any, any) -> ())?) -> { [string]: any },
    pause: (o: { [string]: any }) -> any,
    menu: (title: string, rows: { any }?, opts: { [string]: any }?) -> any,
    page: (o: { [string]: any }) -> any,
    info_box: (o: { [string]: any }) -> { [string]: any },
    alert: (o: { [string]: any }) -> any,
    confirm: (title: string, body: string, fn: (boolean) -> ()) -> any,
    choose: (title: string, body: string, options: { string }, fn: (number?, string?) -> ()) -> any,
    open_with: (target: any, opts: { [string]: any }) -> (),
    is_open: (target: any) -> boolean,
    toggle_open: (target: any) -> (),
    hud: (fn: (number) -> ()) -> (),
    text: (text: string, x: number, y: number, opts: { [string]: any }?) -> (number, number),
    image: (path: string, x: number, y: number, w: number, h: number, color: { number }?) -> (),
    hints: (list: { { any } }, right_x: number?, cap_top: number?) -> number,
    anchor: (where: string, w: number, h: number, margin: number?) -> (number, number),
    set_density: (mode: string, threshold_h: number?) -> string,
    density: () -> string,
    density_mode: () -> string,
    width: () -> number,
    height: () -> number,
    tick: (dt: number?) -> (),
    mods: () -> { string },
    open_mods: () -> any,
    register: (name: string, target: any, opts: { [string]: any }?) -> (),
}

-- ============================================================================
-- 7. scripts/lib/game_ui.luau
-- ============================================================================

type GameUiPhoneSubmodule = {
    app: (opts: { [string]: any }) -> (number?, string?),
    contact: (opts: { [string]: any }) -> (number?, string?),
    call_show: (opts: { [string]: any }) -> (number?, string?),
    call_update: (id: number, opts: { [string]: any }) -> (boolean, string?),
    call_end: (id: number?) -> (boolean, string?),
    call_state: () -> ({ [string]: any }?, string?),
    open: (app: string) -> (boolean, string?),
    reminder: (opts: { [string]: any }) -> (number?, string?),
    message: (opts: { [string]: any }) -> (number?, string?),
    post: (opts: { [string]: any }) -> (number?, string?),
    wallpaper: (opts: { [string]: any } | string) -> (boolean, string?),
    picture: (opts: { [string]: any }) -> (number?, string?),
    remove: (kind: string, id: number) -> (boolean, string?),
}

type GameUiMapSubmodule = {
    blip: (coords: { [any]: any }, opts: { [string]: any }?) -> (number?, string?),
    remove_blip: (id: number) -> (boolean, string?),
    style: (name: string, opts: { [string]: any }?) -> (number?, string?),
    remove_style: (name: string) -> (boolean, string?),
    sprite: (name: string, opts: { [string]: any }) -> (number?, string?),
    remove_sprite: (name: string) -> (boolean, string?),
    swap_sprite: (stock: string | number, name: string?) -> (boolean, string?),
    row: (name: string, opts: { [string]: any }) -> (number?, string?),
    remove_row: (name: string) -> (boolean, string?),
    category: (name: string, opts: { [string]: any }?) -> (boolean, string?),
    poi: (name: string, coords: { [any]: any }, category: string, opts: { [string]: any }?) -> (number?, string?),
    remove_poi: (id: number) -> (boolean, string?),
    clear: (category: string?) -> (boolean, string?),
    list_categories: () -> { string },
    list_pois: () -> { { [string]: any } },
    open: () -> (boolean, string?),
    close: () -> (boolean, string?),
    destination: {
        is_active: () -> boolean,
        get: () -> { x: number, y: number, z: number }?,
        set_coords: (coords: { [any]: any }) -> (boolean, string?),
        set_blip: (blip_id: number) -> (boolean, string?),
        set_poi: (poi_id: number) -> (boolean, string?),
        clear: () -> (boolean, string?),
    },
}

type GameUiModule = {
    capabilities: { [string]: any },
    hud: {
        show: (kind: string, title: string?, body: string?, opts: { [string]: any }?) -> (any?, string?),
        clear: (id: number) -> (boolean, string?),
        status: (id: number) -> (string?, string?),
        empty: () -> (boolean, string?),
    },
    phone: GameUiPhoneSubmodule,
    pause: {
        row: (opts: { [string]: any }) -> (number?, string?),
        remove: (id: number) -> (boolean, string?),
    },
    settings: {
        row: (opts: { [string]: any }) -> (number?, string?),
        section: (opts: { [string]: any }) -> (number?, string?),
        remove: (id: number) -> (boolean, string?),
    },
    radio: {
        station: () -> (number?, string?),
        genre: () -> (number?, string?),
        add_station: (opts: { [string]: any }) -> (number?, string?),
        remove_station: (id: number) -> (boolean, string?),
        set_tile: (station: number, opts: { [string]: any }) -> (boolean, string?),
    },
    map: GameUiMapSubmodule,
    label: any,
    notice: (kind: string, title: string?, body: string?, opts: { [string]: any }?) -> (any?, string?),
    hint: (title: string, body: string, seconds: number?) -> (any?, string?),
    prompt: (opts: { [string]: any }) -> (any?, string?),
    prompt_at: (x: number, y: number, z: number, text: string, on_press: ((handle: any) -> ())?, opts: { [string]: any }?) -> (any?, string?),
    prompt_on: (entity: string, text: string, offset: { [any]: any }?, on_press: ((handle: any) -> ())?, opts: { [string]: any }?) -> (any?, string?),
    group: (opts: { [string]: any }) -> (any?, string?),
    menu: (rows: { any }, opts: { [string]: any }?) -> (boolean, string?),
    close_menu: () -> (),
    is_menu_open: () -> boolean,
    ask: (opts: { [string]: any }) -> (boolean, string?),
    page: (opts: { [string]: any }) -> (number?, string?),
    close_page: (id: number) -> (boolean, string?),
    movie: (opts: { [string]: any }) -> (number?, string?),
    close_movie: (id: number) -> (boolean, string?),
    blip: (opts: { [string]: any }) -> (number?, string?),
    remove_blip: (id: number) -> boolean,
    set_label: (label: string | number, words: string) -> (boolean, string?),
    clear_label: (label: string | number) -> boolean,
    image: (path: string, x: number, y: number, w: number, h: number, r: number, g: number, b: number, a: number) -> boolean,
    sound: (path: string) -> boolean,
    update: () -> (),
    close_all: () -> (),
}

-- ============================================================================
-- 8. scripts/lib/phone_app.luau
-- ============================================================================

type PhoneAppLiveCanvas = {
    is_valid: (self: PhoneAppLiveCanvas) -> boolean,
    clear: (self: PhoneAppLiveCanvas, r: number, g: number, b: number, a: number?) -> (),
    set_pixel: (self: PhoneAppLiveCanvas, x: number, y: number, r: number, g: number, b: number, a: number?) -> (),
    fill_rect: (self: PhoneAppLiveCanvas, x: number, y: number, w: number, h: number, r: number, g: number, b: number, a: number?) -> (),
    present: (self: PhoneAppLiveCanvas) -> boolean,
    draw: (self: PhoneAppLiveCanvas, x: number, y: number, w: number, h: number, r: number?, g: number?, b: number?, a: number?) -> boolean,
    draw_in_phone: (self: PhoneAppLiveCanvas, padding: number?, r: number?, g: number?, b: number?, a: number?) -> boolean,
    destroy: (self: PhoneAppLiveCanvas) -> boolean,
}

type PhoneAppInstance = {
    set_rows: (self: PhoneAppInstance, rows: { any }) -> (),
    move_selection: (self: PhoneAppInstance, delta: number) -> (),
    adjust_selected: (self: PhoneAppInstance, delta: number) -> (),
    activate_selected: (self: PhoneAppInstance) -> (),
    handle_input: (self: PhoneAppInstance) -> string?,
    draw: (self: PhoneAppInstance, custom_body: ((x: number, y: number, w: number, h: number) -> ())?) -> (),
}

type PhoneAppModule = {
    DEFAULT_RECT: { x: number, y: number, w: number, h: number },
    register_home: (opts: { [string]: any }) -> (number?, string?),
    screen_pixels: (fallback: { x: number, y: number, w: number, h: number }?) -> { x: number, y: number, w: number, h: number },
    calibrate: (x: number, y: number, w: number, h: number) -> (boolean, string?),
    create_canvas: (width: number, height: number) -> PhoneAppLiveCanvas?,
    create_app: (opts: { [string]: any }) -> PhoneAppInstance,
}

-- ============================================================================
-- 9. scripts/lib/phone_comms.luau
-- ============================================================================

type PhoneCommsContactHandle = {
    notify: (self: PhoneCommsContactHandle, body: string, opts: any?) -> (boolean, string?),
    send_text: (self: PhoneCommsContactHandle, text: string, opts: any?) -> (boolean, string?),
    send_reply: (self: PhoneCommsContactHandle, reply_id_or_text: string) -> (boolean, string?),
    open_thread: (self: PhoneCommsContactHandle) -> (boolean, string?),
    call_incoming: (self: PhoneCommsContactHandle, opts: any?) -> (boolean, string?),
    start_call: (self: PhoneCommsContactHandle, opts: any?) -> (boolean, string?),
    answer: (self: PhoneCommsContactHandle) -> (boolean, string?),
    decline: (self: PhoneCommsContactHandle) -> (boolean, string?),
    hangup: (self: PhoneCommsContactHandle) -> (boolean, string?),
    call_info: (self: PhoneCommsContactHandle) -> any,
    get_thread: (self: PhoneCommsContactHandle) -> { any },
    unread_count: (self: PhoneCommsContactHandle) -> number,
    mark_read: (self: PhoneCommsContactHandle) -> (),
    remove: (self: PhoneCommsContactHandle) -> (boolean, string?),
}

type PhoneCommsModule = {
    contact: (spec: { [string]: any }) -> PhoneCommsContactHandle,
    find: (id: string) -> PhoneCommsContactHandle?,
    notify: (contact: any, body: string, opts: any?) -> (boolean, string?),
    send_sms: (contact: any, text: string, opts: any?) -> (boolean, string?),
    incoming_call: (contact: any, opts: any?) -> (boolean, string?),
    hub_rows: () -> { any },
    screen: () -> string,
    open_messages: () -> (boolean, string?),
    mount_messages_app: (opts: any?) -> (boolean, string?),
    clear: () -> (),
    tick: (dt: number) -> (),
}

-- ============================================================================
-- 10. scripts/lib/social_feed.luau
-- ============================================================================

type SocialFeedPostHandle = {
    like: (self: SocialFeedPostHandle, on: any) -> boolean,
    save: (self: SocialFeedPostHandle, on: any) -> boolean,
    add_comment: (self: SocialFeedPostHandle, spec: any) -> (any?, string?),
    get_comments: (self: SocialFeedPostHandle) -> { any },
    remove: (self: SocialFeedPostHandle) -> boolean,
}

type SocialFeedProfileHandle = {
    post: (self: SocialFeedProfileHandle, spec: any) -> (SocialFeedPostHandle?, string?),
    set_followers: (self: SocialFeedProfileHandle, followers: any, following: any) -> boolean,
    link_contact: (self: SocialFeedProfileHandle, contact_id: any) -> boolean,
    set_followed: (self: SocialFeedProfileHandle, on: any) -> boolean,
    remove: (self: SocialFeedProfileHandle) -> boolean,
}

type SocialFeedModule = {
    configure: (opts: any?) -> (),
    profile: (spec: any) -> (SocialFeedProfileHandle?, string?),
    post: (spec: any) -> (SocialFeedPostHandle?, string?),
    mount: () -> boolean,
    unmount: () -> (),
    open: () -> boolean,
    close: () -> (),
    is_open: () -> boolean,
    clear: () -> (),
    tick: (dt: number?) -> (),
    draw: () -> (),
    rows: () -> { any },
    posts: (tab: string?) -> { SocialFeedPostHandle },
    profiles: () -> { SocialFeedProfileHandle },
    state: () -> { [string]: any },
    move: (delta: number) -> (),
    move_tab: (delta: number) -> (),
    activate: () -> boolean,
    back: () -> (),
    quick: (action: string) -> boolean,
    focus_post: (id: string) -> boolean,
    focus_kind: (kind: string, nth: number?) -> boolean,
    compose_type: (text: string) -> boolean,
    compose_submit: () -> boolean,
    compose_cancel: () -> (),
}

-- ============================================================================
-- 11. scripts/lib/npc_director.luau
-- ============================================================================

type NpcDirectorInstance = {
    track: (self: NpcDirectorInstance, ped: string, tag: string?) -> boolean,
    untrack: (self: NpcDirectorInstance, ped: string) -> boolean,
    spawn: (self: NpcDirectorInstance, opts: { [string]: any }) -> (string?, string?),
    spawn_async: (self: NpcDirectorInstance, opts: { [string]: any }, on_ready: ((ped: string?, err: string?) -> ())?) -> boolean,
    tick: (self: NpcDirectorInstance, dt_seconds: number?) -> (),
    peds: (self: NpcDirectorInstance, tag: string?) -> { string },
    count: (self: NpcDirectorInstance) -> number,
    pending_count: (self: NpcDirectorInstance) -> number,
    release: (self: NpcDirectorInstance, ped: string) -> boolean,
    delete: (self: NpcDirectorInstance, ped: string) -> boolean,
    release_all: (self: NpcDirectorInstance) -> number,
    cleanup: (self: NpcDirectorInstance, mode: ("delete" | "release")?) -> number,
}

type NpcDirectorModule = {
    LOADOUTS: { [string]: number },
    PED_MODEL_HASHES: { [string]: string },
    hooks: { [string]: any },
    Director: { new: (opts: { [string]: any }?) -> NpcDirectorInstance },
    resolve_model_hash: (model: string) -> string?,
    request_model: (model: string, timeout_ms: number?) -> (boolean, string),
    release_model: (model_or_hash: string) -> boolean,
    clear_tasks: (ped: string, immediate: boolean?) -> boolean,
    set_ambient_wander: (ped: string, opts: { [string]: any }?) -> boolean,
    set_scenario: (ped: string, scenario: string | number, opts: { [string]: any }?) -> boolean,
    set_combat_target: (ped: string, target_ped: string, opts: { [string]: any }?) -> boolean,
    set_flee_from_player: (ped: string, threat_ped: string?, style_flags: number?) -> boolean,
    give_loadout: (ped: string, loadout: string | number, reason_hash: number?) -> boolean,
    spawn_ped: (opts: { [string]: any }, exclude: { [string]: boolean }?) -> (string?, string?),
}

-- ============================================================================
-- 12. scripts/lib/mission_flow.luau
-- ============================================================================

type MissionFlowContext = {
    data: { [string]: any },
    transition: (self: MissionFlowContext, next_state: string) -> boolean,
    fail: (self: MissionFlowContext, reason: string) -> boolean,
    complete: (self: MissionFlowContext, summary: any?) -> boolean,
    abort: (self: MissionFlowContext, reason: string?) -> boolean,
    track_entity: (self: MissionFlowContext, handle: string, opts: { [string]: any }?) -> boolean,
    untrack_entity: (self: MissionFlowContext, handle: string) -> boolean,
    track_blip: (self: MissionFlowContext, handle: number) -> boolean,
    untrack_blip: (self: MissionFlowContext, handle: number) -> boolean,
    track_cleanup: (self: MissionFlowContext, fn: () -> ()) -> (),
    dispose_resources: (self: MissionFlowContext, allow_natives: boolean?) -> (),
    elapsed_ms: (self: MissionFlowContext) -> number,
    total_elapsed_ms: (self: MissionFlowContext) -> number,
    timeout: (self: MissionFlowContext, ms: number, reason: string?) -> (),
    clear_timeout: (self: MissionFlowContext) -> (),
    remaining_ms: (self: MissionFlowContext) -> number?,
    guard_player_death: (self: MissionFlowContext, enabled: boolean?, reason: string?, grace_ms: number?) -> (),
    guard_abandon: (self: MissionFlowContext, x: number, y: number, z: number, max_distance: number, opts: { [string]: any }?) -> (),
    clear_abandon_guard: (self: MissionFlowContext) -> (),
}

type MissionFlowInstance = {
    state: (self: MissionFlowInstance, state_name: string, hooks: { [string]: any }) -> MissionFlowInstance,
    start: (self: MissionFlowInstance, initial_state: string, initial_data: { [string]: any }?) -> boolean,
    transition: (self: MissionFlowInstance, next_state: string) -> boolean,
    fail: (self: MissionFlowInstance, reason: string) -> boolean,
    complete: (self: MissionFlowInstance, summary: any?) -> boolean,
    abort: (self: MissionFlowInstance, reason: string?) -> boolean,
    tick: (self: MissionFlowInstance, dt_seconds: number?) -> (),
    is_running: (self: MissionFlowInstance) -> boolean,
    status: (self: MissionFlowInstance) -> string,
    current_state: (self: MissionFlowInstance) -> string?,
    last_reason: (self: MissionFlowInstance) -> string?,
    last_summary: (self: MissionFlowInstance) -> any,
    elapsed_ms: (self: MissionFlowInstance) -> number,
    stage_elapsed_ms: (self: MissionFlowInstance) -> number,
    context: (self: MissionFlowInstance) -> MissionFlowContext,
}

type MissionFlowModule = {
    hooks: { [string]: any },
    new: (name: string, opts: { [string]: any }?) -> MissionFlowInstance,
}

-- ============================================================================
-- 13. scripts/lib/wardrobe_shop.luau
-- ============================================================================

type WardrobeShopModule = {
    hooks: { [string]: any },
    resolve_hash: (value: string | number) -> number?,
    available: () -> boolean,
    register_item: (spec: any) -> (boolean, any),
    register_store: (spec: any) -> (boolean, any),
    grant_item: (item_id: string) -> (boolean, any),
    equip_item: (item_id: string) -> (boolean, any),
    purchase: (item_id: string, opts: any?) -> (boolean, any),
    has_item: (item_id: string) -> boolean,
    list_items: () -> { any },
    open_store: (store_id: string) -> (boolean, any),
    close_store: () -> (boolean, string?),
    on_purchase: (fn: (any, number) -> ()) -> number,
    off_purchase: (token: number) -> boolean,
    cleanup: () -> number,
}

-- ============================================================================
-- 14. scripts/lib/shop.luau
-- ============================================================================

type ShopModule = {
    hooks: { [string]: any },
    resolve_hash: (value: string | number) -> number?,
    catalog_available: () -> boolean,
    add_item: (item: string | number, opts: { [string]: any }?) -> (boolean, number | string),
    remove_item: (item: string | number) -> boolean,
    clear: () -> number,
    observed_count: () -> number,
    observed_collections: () -> { { [string]: any } },
    is_item_blocked: (item: string | number) -> boolean?,
    is_key_valid: (item: string | number, cost_type: number?) -> boolean?,
    is_award_disabled: (award: string | number, cost_type: number?) -> boolean?,
    is_intrinsic_item: (item: string | number, cost_type: number?) -> boolean?,
    shop_overrides_count: (item: string | number, cost_type: number?) -> number?,
    acquire_costs_count: (item: string | number, cost_type: number?) -> number?,
    has_tag: (item: string | number, tag: string | number, cost_type: number?) -> boolean?,
    item_pathset: (item: string | number, slot_hash: (string | number)?) -> number?,
    item_category: (item: string | number) -> number?,
    release_collection: (collection_id: number) -> boolean,
    set_sell_shop_hashes: (h0: string | number, h1: string | number, h2: string | number) -> boolean,
    notify_menu_toggled: (is_open: boolean) -> boolean,
}

-- ============================================================================
-- 15. scripts/lib/xml_patch.luau
-- ============================================================================

type XmlPatchBuilder = {
    set_attr: (self: XmlPatchBuilder, path: string, attr: string, value: string) -> XmlPatchBuilder,
    scale_attr: (self: XmlPatchBuilder, path: string, attr: string, factor: number, min: number?, max: number?) -> XmlPatchBuilder,
    add_attr: (self: XmlPatchBuilder, path: string, attr: string, delta: number, min: number?, max: number?) -> XmlPatchBuilder,
    set_text: (self: XmlPatchBuilder, path: string, value: string) -> XmlPatchBuilder,
    bitset_set: (self: XmlPatchBuilder, path: string, mask_hex_or_int: string | number, attr: string?) -> XmlPatchBuilder,
    bitset_clear: (self: XmlPatchBuilder, path: string, mask_hex_or_int: string | number, attr: string?) -> XmlPatchBuilder,
    append_child: (self: XmlPatchBuilder, path: string, xml_fragment: string, dedupe_text: string?) -> XmlPatchBuilder,
    remove_node: (self: XmlPatchBuilder, path: string) -> XmlPatchBuilder,
    upsert_item: (self: XmlPatchBuilder, path: string, match_child: string, match_value: string, xml_fragment: string) -> XmlPatchBuilder,
    enabled: (self: XmlPatchBuilder, flag: boolean) -> XmlPatchBuilder,
    preset: (self: XmlPatchBuilder, label: string, blurb: string?, default_on: boolean?) -> XmlPatchBuilder,
    validate: (self: XmlPatchBuilder) -> (boolean, string?),
    to_table: (self: XmlPatchBuilder) -> { [string]: any },
    to_json: (self: XmlPatchBuilder, pretty: boolean?) -> string,
}

type XmlPatchModule = {
    normalize_target: (raw: string) -> string?,
    new: (mod_id: string, target_vfs_path: string, priority: number?) -> XmlPatchBuilder,
    detect_conflicts: (patches: { { [string]: any } }) -> { { [string]: any } },
}

-- ============================================================================
-- 16. scripts/lib/spawn_hooks.luau
-- ============================================================================

type SpawnHooksKind = "ped" | "vehicle" | "any"

type SpawnHooksModule = {
    resolve_hash: (model: string | number) -> string?,
    available: () -> boolean,
    is_enabled: () -> boolean,
    set_enabled: (enabled: boolean) -> boolean,
    stats: () -> { [string]: any },
    block_model: (kind: SpawnHooksKind, models: string | number | { string | number }, opts: { [string]: any }?) -> (number | boolean, string?),
    replace_model: (kind: SpawnHooksKind, from_models: string | number | { string | number }, to_models: string | number | { string | number }, opts: { [string]: any }?) -> (number | boolean, string?),
    randomize_pool: (kind: SpawnHooksKind, pool: { string | number }, opts: { [string]: any }?) -> (number | boolean, string?),
    on_ped: (fn: (req: any) -> any) -> number?,
    on_vehicle: (fn: (req: any) -> any) -> number?,
    on_spawn: (fn: (req: any) -> any) -> number?,
    remove: (token: number) -> boolean,
    clear: () -> number,
    observe_peds: (fn: (event_payload: any) -> ()) -> number?,
    observe_vehicles: (fn: (event_payload: any) -> ()) -> number?,
}

-- ============================================================================
-- 17. scripts/lib/menu_bridge.luau
-- ============================================================================

type MenuBridgePage = {
    add_action: (self: MenuBridgePage, id: string, label: string, description: string?, callback: (() -> ())?) -> MenuBridgePage,
    add_toggle: (self: MenuBridgePage, id: string, label: string, description: string?, initial_value: boolean?, callback: ((boolean) -> ())?) -> MenuBridgePage,
    set_toggle: (self: MenuBridgePage, id: string, enabled: boolean) -> boolean,
    get_toggle: (self: MenuBridgePage, id: string) -> boolean,
    set_label: (self: MenuBridgePage, id: string, label: string) -> boolean,
}

type MenuBridgeInstance = {
    add_menu: (self: MenuBridgeInstance, id: string, title: string, description: string?) -> MenuBridgePage,
    to_json: (self: MenuBridgeInstance) -> string,
    is_dirty: (self: MenuBridgeInstance) -> boolean,
    sync: (self: MenuBridgeInstance, force: boolean?) -> boolean,
    dispatch_command_json: (self: MenuBridgeInstance, raw_json: string) -> { [string]: any }?,
    poll: (self: MenuBridgeInstance) -> { [string]: any }?,
}

type MenuBridgeModule = {
    sanitize_id: (raw: string) -> string,
    sanitize_text: (raw: string, max_len: number?) -> string,
    escape_json: (text: string) -> string,
    encode_json: (value: any) -> string,
    parse_command: (raw_json: string) -> { [string]: any }?,
    bind_key: (key: string | number, opts: { [string]: any }?) -> () -> boolean,
    new: () -> MenuBridgeInstance,
}

-- ============================================================================
-- 18. scripts/lib/audio.luau
-- ============================================================================

type AudioModule = {
    hooks: { [string]: any },
    bank_register: (name: string | number) -> boolean,
    bank_loaded: (name: string | number) -> boolean,
    bank_unregister: (name: string | number) -> boolean,
    bank_wait: (name: string | number, timeout_ms: number?) -> boolean,
    engine_bind: (vehicle: string | number, opts: { [string]: any }) -> number?,
    engine_unbind: (id: number) -> boolean,
    register_model_engine: (model: string, opts: { [string]: any }) -> boolean,
    unregister_model_engine: (model: string) -> boolean,
    active_player_bind: () -> number?,
    tick_player_engine: () -> boolean,
    start_watcher: () -> boolean,
    cleanup: () -> (),
}

-- ============================================================================
-- 19. scripts/lib/debug_draw.luau
-- ============================================================================

type DebugDrawModule = {
    line: (from: any, to: any, opts: { [string]: any }?) -> (),
    box: (center: any, size: number | { number }, opts: { [string]: any }?) -> (),
    sphere: (center: any, radius: number, opts: { [string]: any }?) -> (),
    point: (at: any, opts: { [string]: any }?) -> (),
    text: (at: any, text: any, opts: { [string]: any }?) -> (),
    watch: (name: string, value: any) -> (),
    unwatch: (name: string) -> (),
    clear: () -> (),
    set_enabled: (on: boolean) -> (),
    enabled: () -> boolean,
}

-- ============================================================================
-- 20. scripts/lib/entity_meta.luau
-- ============================================================================

type EntityMetaPruneReason = "dead" | "expired" | "cleared" | "unloaded"

type EntityMetaStore = {
    set: (self: EntityMetaStore, entity: string, key: string, value: any, opts: { [string]: any }?) -> boolean,
    patch: (self: EntityMetaStore, entity: string, fields: { [string]: any }, opts: { [string]: any }?) -> boolean,
    get: (self: EntityMetaStore, entity: string, key: string, default: any?) -> any,
    has: (self: EntityMetaStore, entity: string, key: string?) -> boolean,
    delete: (self: EntityMetaStore, entity: string, key: string) -> boolean,
    all: (self: EntityMetaStore, entity: string) -> { [string]: any }?,
    keys: (self: EntityMetaStore, entity: string) -> { string },
    entities: (self: EntityMetaStore, filter_key: string?, filter_value: any?) -> { string },
    count: (self: EntityMetaStore) -> number,
    clear_entity: (self: EntityMetaStore, entity: string, reason: EntityMetaPruneReason?) -> boolean,
    clear_all: (self: EntityMetaStore) -> number,
    on_prune: (self: EntityMetaStore, fn: (entity: string, data: { [string]: any }, reason: EntityMetaPruneReason) -> ()) -> () -> (),
    bind_id: (self: EntityMetaStore, entity: string, stable_id: string) -> boolean,
    entity_for_id: (self: EntityMetaStore, stable_id: string) -> string?,
    forget_id: (self: EntityMetaStore, stable_id: string) -> boolean,
    save: (self: EntityMetaStore, storage_key: string?) -> boolean,
    load: (self: EntityMetaStore, storage_key: string?) -> number,
    prune: (self: EntityMetaStore, opts: { prune_dead: boolean? }?) -> number,
    tick: (self: EntityMetaStore, dt: number?) -> number,
}

type EntityMetaModule = {
    default: EntityMetaStore,
    hooks: { [string]: any },
    scope: (namespace: string?, opts: { [string]: any }?) -> EntityMetaStore,
    set: (entity: string, key: string, value: any, opts: { [string]: any }?) -> boolean,
    patch: (entity: string, fields: { [string]: any }, opts: { [string]: any }?) -> boolean,
    get: (entity: string, key: string, default: any?) -> any,
    has: (entity: string, key: string?) -> boolean,
    delete: (entity: string, key: string) -> boolean,
    all: (entity: string) -> { [string]: any }?,
    keys: (entity: string) -> { string },
    entities: (filter_key: string?, filter_value: any?) -> { string },
    count: () -> number,
    clear_entity: (entity: string, reason: EntityMetaPruneReason?) -> boolean,
    clear_all: () -> number,
    on_prune: (fn: (entity: string, data: { [string]: any }, reason: EntityMetaPruneReason) -> ()) -> () -> (),
    bind_id: (entity: string, stable_id: string) -> boolean,
    entity_for_id: (stable_id: string) -> string?,
    forget_id: (stable_id: string) -> boolean,
    save: (storage_key: string?) -> boolean,
    load: (storage_key: string?) -> number,
    prune: (opts: { prune_dead: boolean? }?) -> number,
    tick: (dt: number?) -> number,
}

-- ============================================================================
-- 21. scripts/lib/anim_graph.luau
-- ============================================================================

type AnimGraphInstance = {
    is_running: (self: AnimGraphInstance) -> boolean,
    state: (self: AnimGraphInstance, layer_name: string?) -> string?,
    phase: (self: AnimGraphInstance, layer_name: string?) -> number?,
    get_float: (self: AnimGraphInstance, key: string) -> number?,
    get_bool: (self: AnimGraphInstance, key: string) -> boolean?,
    is_triggered: (self: AnimGraphInstance, key: string) -> boolean,
    set_float: (self: AnimGraphInstance, key: string, value: number) -> boolean,
    set_bool: (self: AnimGraphInstance, key: string, value: boolean) -> boolean,
    trigger: (self: AnimGraphInstance, key: string) -> boolean,
    reset_trigger: (self: AnimGraphInstance, key: string) -> boolean,
    set_ped: (self: AnimGraphInstance, ped: any?) -> boolean,
    start: (self: AnimGraphInstance, ped: any?) -> boolean,
    tick: (self: AnimGraphInstance, dt: number?) -> (),
    stop: (self: AnimGraphInstance) -> (),
    attach: (self: AnimGraphInstance, ped: any) -> boolean,
    set_param: (self: AnimGraphInstance, key: string, value: any) -> boolean,
    get_param: (self: AnimGraphInstance, key: string) -> any,
    force_state: (self: AnimGraphInstance, name: string, layer_name: string?) -> boolean,
    cancel: (self: AnimGraphInstance, layer_name: string?) -> boolean,
    restore: (self: AnimGraphInstance) -> boolean,
    current_state: (self: AnimGraphInstance) -> string?,
    state_time: (self: AnimGraphInstance) -> number,
    step: (self: AnimGraphInstance, dt: number?) -> (),
    destroy: (self: AnimGraphInstance) -> (),
}

type AnimGraphModule = {
    hooks: { [string]: any },
    live_count: () -> number,
    new: (def: { [string]: any }?) -> AnimGraphInstance,
}

-- ============================================================================
-- 22. scripts/lib/vise_test.luau
-- ============================================================================

type ViseTestModule = {
    fake: (native: string, kind: string, ...any) -> (),
    fake_out_buf: (native: string, arg_index: number, kind: string, ...any) -> (),
    fake_seq: (native: string, kind: string, results: { any }) -> (),
    events: (name: string?) -> { { name: string, payload: any } },
    clear_events: () -> (),
    unfake: (native: string) -> (),
    reset: () -> (),
    calls: (native: string, signature: string?) -> { { any } },
    log_count: (text: string) -> number,
    logged: (text: string, message: string?) -> (),
    handle: (id: number) -> string,
    hold: (key: string) -> (),
    release: (key: string) -> (),
    press: (key: string) -> (),
    pad_hold: (name: string) -> (),
    pad_release: (name: string) -> (),
    pad_press: (name: string) -> (),
    pad_axis: (name: string, value: number) -> (),
    reload: (script_name: string?) -> number,
    storage_seed: (script_stem: string, data: { [string]: any }) -> (),
    storage_read: (script_stem: string) -> ({ [string]: any }, boolean),
    wait: (ms: number) -> (),
    equal: (actual: any, expected: any, message: string?) -> (),
    near: (actual: number, expected: number, tolerance: number?, message: string?) -> (),
    truthy: (value: any, message: string?) -> (),
    fail: (message: string) -> (),
    call_count: (native_name: string) -> number,
    assert_called: (native_name: string, expected_count: number?, message: string?) -> (),
    assert_not_called: (native_name: string, message: string?) -> (),
    expect: (actual: any) -> any,
    test: (name: string, fn: () -> ()) -> (),
}

-- ============================================================================
-- 23. scripts/lib/pose_helpers.luau
-- ============================================================================

type PoseVec3 = {
    x: number?,
    y: number?,
    z: number?,
    [number]: number,
}

type PoseBoneSpec = {
    rot: PoseVec3?,
    offset: PoseVec3?,
    scale: PoseVec3?,
    blend: number?,
}

type PoseHelpersModule = {
    hooks: { [string]: any },
    available: () -> boolean,
    set_rotation: (ped: string, bone_index: number, rx_deg: number, ry_deg: number, rz_deg: number, blend: number?) -> boolean,
    set_offset: (ped: string, bone_index: number, ox: number, oy: number, oz: number, blend: number?) -> boolean,
    set_scale: (ped: string, bone_index: number, sx: number, sy: number, sz: number, blend: number?) -> boolean,
    clear: (ped: string, bone_index: number) -> boolean,
    clear_all: (ped: string) -> boolean,
    override_count: (ped: string) -> number,
    bone_count: (ped: string) -> number,
    apply_table: (ped: string, overrides: { [number]: PoseBoneSpec }) -> (boolean, number),
}

-- ============================================================================
-- 24. scripts/lib/weapon_helpers.luau
-- ============================================================================

type WeaponFieldHashes = {
    GROUP_HASH: number,
    CARRY_CLASS: number,
    INFINITE_AMMO_FLAG: number,
    WEAPON_FLAGS: number,
    SUBLETHAL: number,
    DEFAULT_AMMO: number,
    AMMO_SLOT_COUNT: number,
}

type WeaponHelpersModule = {
    FIELDS: WeaponFieldHashes,
    CARRY_CLASS: { CLASS_1: number, SHORTARM: number, LONGARM: number },
    hooks: { [string]: any },
    available: () -> boolean,
    count: () -> number,
    hash_at: (index: number) -> number,
    list: () -> { number },
    get_u32: (weapon_or_hash: string | number, field_or_hash: string | number) -> number?,
    set_u32: (weapon_or_hash: string | number, field_or_hash: string | number, value: number) -> boolean,
    reset: (weapon_or_hash: string | number, field_or_hash: string | number) -> boolean,
    reset_all: (weapon_or_hash: (string | number)?) -> boolean,
}

-- Registry mapping canonical `require("<name>")` module names to their typed interfaces.
type ViseStdlibModules = {
    vise_helpers: ViseHelpersModule,
    vehicle_helpers: VehicleHelpersModule,
    world_helpers: WorldHelpersModule,
    body_rig: BodyRigModule,
    body_prop: BodyPropModule,
    ui_kit: UiKitModule,
    game_ui: GameUiModule,
    phone_app: PhoneAppModule,
    phone_comms: PhoneCommsModule,
    social_feed: SocialFeedModule,
    npc_director: NpcDirectorModule,
    mission_flow: MissionFlowModule,
    wardrobe_shop: WardrobeShopModule,
    shop: ShopModule,
    xml_patch: XmlPatchModule,
    spawn_hooks: SpawnHooksModule,
    menu_bridge: MenuBridgeModule,
    audio: AudioModule,
    debug_draw: DebugDrawModule,
    entity_meta: EntityMetaModule,
    anim_graph: AnimGraphModule,
    vise_test: ViseTestModule,
    pose_helpers: PoseHelpersModule,
    weapon_helpers: WeaponHelpersModule,
}
