--!strict
-- VISE 1.0 SDK Example: Live Vehicle Part Parameter Introspection & Tuning
-- (`scripts/examples/vehicle_parts_tuning.luau`)
--
-- Showcases VISE's runtime vehicle part & parameter natives on GTA VI 1.0.2.1:
--   * VISE::_GET_VEHICLE_PART_COUNT      (h->i32)
--   * VISE::_GET_VEHICLE_PART_ID_AT      (h,i32->u32)
--   * VISE::_GET_VEHICLE_PARAM_COUNT     (->i32)
--   * VISE::_GET_VEHICLE_PARAM_AT        (i32->u32,i32)
--   * VISE::_GET_VEHICLE_PART_PARAM_F32  (h,u32,u32->b,f32)
--   * VISE::_SET_VEHICLE_PART_PARAM_F32  (h,u32,u32,f32->b)
--   * VISE::_RESET_VEHICLE_PART_PARAM    (h,u32,u32->b)
--
-- Controls (while seated in a vehicle):
--   * F9        : Inspect the current vehicle's parts and live float parameters.
--   * Shift+F9  : Scale the first active float parameter by +10% (demonstrates live set).
--   * Ctrl+F9   : Reset every parameter modified by this script back to its default.
--   * Or emit `vehicle_parts_tuning:inspect`, `:nudge`, or `:reset` on `vise.events`.

local TAG_BOOL = 1
local TAG_F32 = 2
local TAG_U32 = 3
local TAG_I32 = 4

local MAX_PARTS_TO_SCAN = 32
local MAX_PARAMS_TO_SCAN = 128

type ModifiedParam = {
    part_id: number,
    param_hash: number,
    original: number,
}

local modified: { ModifiedParam } = {}
local pending_action: ("inspect" | "nudge" | "reset")? = nil
local warned_unavailable = false

local function part_params_ready(): boolean
    if not vise.native.available() then
        return false
    end
    return vise.native.resolve("VISE::_GET_VEHICLE_PART_COUNT") ~= nil
        and vise.native.resolve("VISE::_GET_VEHICLE_PART_ID_AT") ~= nil
        and vise.native.resolve("VISE::_GET_VEHICLE_PARAM_COUNT") ~= nil
        and vise.native.resolve("VISE::_GET_VEHICLE_PARAM_AT") ~= nil
        and vise.native.resolve("VISE::_GET_VEHICLE_PART_PARAM_F32") ~= nil
        and vise.native.resolve("VISE::_SET_VEHICLE_PART_PARAM_F32") ~= nil
        and vise.native.resolve("VISE::_RESET_VEHICLE_PART_PARAM") ~= nil
end

local function current_player_vehicle(): any?
    local ok_ped, ped = pcall(vise.native.call, "PLAYER::PLAYER_PED_ID", "->h")
    if not ok_ped or not vise.native.handle_valid(ped) then
        return nil
    end
    local ok_veh, veh = pcall(vise.native.call, "PED::GET_VEHICLE_PED_IS_USING", "h,b->h", ped, false)
    if not ok_veh or not vise.native.handle_valid(veh) then
        return nil
    end
    local ok_ex, exists = pcall(vise.native.call, "ENTITY::DOES_ENTITY_EXIST", "h->b", veh)
    if not ok_ex or not exists then
        return nil
    end
    return veh
end

local function collect_f32_params(): { number }
    local f32_params: { number } = {}
    local ok_cnt, param_count = pcall(vise.native.call, "VISE::_GET_VEHICLE_PARAM_COUNT", "->i32")
    if not ok_cnt or type(param_count) ~= "number" or param_count <= 0 then
        return f32_params
    end

    local limit = math.min(param_count, MAX_PARAMS_TO_SCAN)
    for i = 0, limit - 1 do
        local ok_at, param_hash, tag = pcall(vise.native.call, "VISE::_GET_VEHICLE_PARAM_AT", "i32->u32,i32", i)
        if ok_at and type(param_hash) == "number" and param_hash ~= 0 and tag == TAG_F32 then
            table.insert(f32_params, param_hash)
        end
    end
    return f32_params
end

local function find_first_live_f32(veh: any): (number?, number?, number?, number)
    local ok_parts, part_count = pcall(vise.native.call, "VISE::_GET_VEHICLE_PART_COUNT", "h->i32", veh)
    if not ok_parts or type(part_count) ~= "number" or part_count <= 0 then
        return nil, nil, nil, 0
    end

    local f32_params = collect_f32_params()
    local scan_parts = math.min(part_count, MAX_PARTS_TO_SCAN)
    for p = 0, scan_parts - 1 do
        local ok_pid, part_id = pcall(vise.native.call, "VISE::_GET_VEHICLE_PART_ID_AT", "h,i32->u32", veh, p)
        if ok_pid and type(part_id) == "number" and part_id ~= 0 then
            for _, param_hash in ipairs(f32_params) do
                local ok_get, found, val = pcall(
                    vise.native.call,
                    "VISE::_GET_VEHICLE_PART_PARAM_F32",
                    "h,u32,u32->b,f32",
                    veh,
                    part_id,
                    param_hash
                )
                if ok_get and found == true and type(val) == "number" then
                    return part_id, param_hash, val, part_count
                end
            end
        end
    end
    return nil, nil, nil, part_count
end

local function inspect_vehicle(veh: any)
    local ok_parts, part_count = pcall(vise.native.call, "VISE::_GET_VEHICLE_PART_COUNT", "h->i32", veh)
    local ok_params, param_count = pcall(vise.native.call, "VISE::_GET_VEHICLE_PARAM_COUNT", "->i32")
    local n_parts = if ok_parts and type(part_count) == "number" then part_count else 0
    local n_params = if ok_params and type(param_count) == "number" then param_count else 0

    local counts = { [TAG_BOOL] = 0, [TAG_F32] = 0, [TAG_U32] = 0, [TAG_I32] = 0 }
    local limit = math.min(n_params, MAX_PARAMS_TO_SCAN)
    for i = 0, limit - 1 do
        local ok_at, _, tag = pcall(vise.native.call, "VISE::_GET_VEHICLE_PARAM_AT", "i32->u32,i32", i)
        if ok_at and type(tag) == "number" and counts[tag] ~= nil then
            counts[tag] += 1
        end
    end

    local part_id, param_hash, sample_val = find_first_live_f32(veh)
    vise.log(
        string.format(
            "[vehicle_parts_tuning] parts=%d params=%d (f32=%d, i32=%d, u32=%d, bool=%d)",
            n_parts,
            n_params,
            counts[TAG_F32],
            counts[TAG_I32],
            counts[TAG_U32],
            counts[TAG_BOOL]
        )
    )
    if part_id ~= nil and param_hash ~= nil and sample_val ~= nil then
        vise.log(
            string.format(
                "[vehicle_parts_tuning] sample f32 part=0x%08X param=0x%08X value=%.4f",
                part_id,
                param_hash,
                sample_val
            )
        )
    end
end

local function nudge_first_f32(veh: any)
    local part_id, param_hash, current_val = find_first_live_f32(veh)
    if part_id == nil or param_hash == nil or current_val == nil then
        vise.log("[vehicle_parts_tuning] no live f32 part parameter found on current vehicle")
        return
    end

    local target_val = if math.abs(current_val) > 1e-4 then current_val * 1.10 else 0.10
    local ok_set, applied = pcall(
        vise.native.call,
        "VISE::_SET_VEHICLE_PART_PARAM_F32",
        "h,u32,u32,f32->b",
        veh,
        part_id,
        param_hash,
        target_val
    )
    if not ok_set or not applied then
        vise.log("[vehicle_parts_tuning] failed to set f32 part parameter")
        return
    end

    local already_tracked = false
    for _, item in ipairs(modified) do
        if item.part_id == part_id and item.param_hash == param_hash then
            already_tracked = true
            break
        end
    end
    if not already_tracked then
        table.insert(modified, {
            part_id = part_id,
            param_hash = param_hash,
            original = current_val,
        })
    end

    local ok_read, read_ok, updated_val = pcall(
        vise.native.call,
        "VISE::_GET_VEHICLE_PART_PARAM_F32",
        "h,u32,u32->b,f32",
        veh,
        part_id,
        param_hash
    )
    local shown = if ok_read and read_ok and type(updated_val) == "number" then updated_val else target_val
    vise.log(
        string.format(
            "[vehicle_parts_tuning] tuned part=0x%08X param=0x%08X %.4f -> %.4f",
            part_id,
            param_hash,
            current_val,
            shown
        )
    )
end

local function reset_all_modified(veh: any)
    if #modified == 0 then
        vise.log("[vehicle_parts_tuning] no modified parameters to reset")
        return
    end

    local reset_count = 0
    for _, item in ipairs(modified) do
        local ok_rst, did_reset = pcall(
            vise.native.call,
            "VISE::_RESET_VEHICLE_PART_PARAM",
            "h,u32,u32->b",
            veh,
            item.part_id,
            item.param_hash
        )
        if ok_rst and did_reset then
            reset_count += 1
        end
    end
    table.clear(modified)
    vise.log("[vehicle_parts_tuning] reset " .. tostring(reset_count) .. " part parameter(s) to default")
end

vise.events.on("vehicle_parts_tuning:inspect", function()
    pending_action = "inspect"
end)

vise.events.on("vehicle_parts_tuning:nudge", function()
    pending_action = "nudge"
end)

vise.events.on("vehicle_parts_tuning:reset", function()
    pending_action = "reset"
end)

vise.on_tick(function()
    local input = vise.input
    if input ~= nil and input.just_pressed("F9") then
        if input.is_down("CTRL") then
            pending_action = "reset"
        elseif input.is_down("SHIFT") then
            pending_action = "nudge"
        else
            pending_action = "inspect"
        end
    end

    if pending_action == nil then
        return
    end
    local action = pending_action
    pending_action = nil

    if not part_params_ready() then
        if not warned_unavailable then
            warned_unavailable = true
            vise.log("[vehicle_parts_tuning] vehicle part parameter natives unavailable on this host")
        end
        return
    end

    local veh = current_player_vehicle()
    if veh == nil then
        vise.log("[vehicle_parts_tuning] enter a vehicle before running '" .. action .. "'")
        return
    end

    if action == "inspect" then
        inspect_vehicle(veh)
    elseif action == "nudge" then
        nudge_first_f32(veh)
    elseif action == "reset" then
        reset_all_modified(veh)
    end
end)

vise.on_unload(function(reason)
    if reason ~= "shutdown" and #modified > 0 and part_params_ready() then
        local veh = current_player_vehicle()
        if veh ~= nil then
            reset_all_modified(veh)
        end
    end
    table.clear(modified)
end)

vise.log("[vehicle_parts_tuning] ready (F9 = inspect, Shift+F9 = +10% tune, Ctrl+F9 = reset)")
