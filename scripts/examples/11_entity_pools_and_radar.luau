--!strict
-- Entity Pools & Mini-Radar Telemetry HUD (GTA VI 1.0.2.1)
-- Demonstrates VISE's guarded entity pool APIs from `scripts/lib/world_helpers.luau`
-- paired with a screen-space `vise.ui.on_hud` mini-radar & pool telemetry card:
--   - World.pool_available()
--   - World.get_all_peds(max_count)
--   - World.get_all_vehicles(max_count)
--   - World.get_nearest_vehicle(pos, radius, exclude)
--   - World.count_peds_in_radius(pos, radius)
--   - World.count_vehicles_in_radius(pos, radius)
--   - World.pool_stats()
--
-- Threading Contract:
--   * All `vise.native.call` and `World.*` pool queries run strictly inside `vise.on_tick`.
--   * `vise.ui.on_hud` reads only cached Luau tables and draws 2D primitives.
--
-- Hotkeys:
--   F6       : Toggle Mini-Radar & Pool HUD
--   PageUp   : Increase radar scan radius (40m -> 80m -> 120m -> 200m)
--   PageDown : Decrease radar scan radius
--   End      : Log & broadcast a `"pool_radar:telemetry"` snapshot event

local World = require("world_helpers")

type RadarBlip = {
    dx: number,
    dy: number,
    is_nearest: boolean,
}

type TelemetrySnapshot = {
    online: boolean,
    pool_ready: boolean,
    radius: number,
    ped_count: number,
    ped_capacity: number,
    veh_count: number,
    veh_capacity: number,
    obj_count: number,
    obj_capacity: number,
    nearby_peds: number,
    nearby_vehs: number,
    nearest_veh_dist: number?,
    plotted_peds: number,
    plotted_vehs: number,
}

local RADII = { 40, 80, 120, 200 }
local MAX_SCAN_PEDS = 48
local MAX_SCAN_VEHICLES = 48
local SCAN_INTERVAL_SEC = 0.15

local hud_visible = true
local radius_index = 2 -- default 80m
local scan_accum = SCAN_INTERVAL_SEC -- scan immediately on first tick

local ped_blips: { RadarBlip } = {}
local veh_blips: { RadarBlip } = {}

local state: TelemetrySnapshot = {
    online = false,
    pool_ready = false,
    radius = RADII[radius_index],
    ped_count = 0,
    ped_capacity = 0,
    veh_count = 0,
    veh_capacity = 0,
    obj_count = 0,
    obj_capacity = 0,
    nearby_peds = 0,
    nearby_vehs = 0,
    nearest_veh_dist = nil,
    plotted_peds = 0,
    plotted_vehs = 0,
}

local function world_to_radar(
    px: number,
    py: number,
    heading_rad: number,
    ex: number,
    ey: number,
    radius: number
): (number?, number?)
    local wx = ex - px
    local wy = ey - py
    local dist_sq = wx * wx + wy * wy
    if dist_sq > radius * radius then
        return nil, nil
    end

    -- Rotate world offset into player-heading-up radar space.
    -- In GTA VI 1.0.2.1, ENTITY::GET_ENTITY_HEADING returns radians CCW from +Y (North).
    local cos_h = math.cos(heading_rad)
    local sin_h = math.sin(heading_rad)
    local rx = (wx * cos_h + wy * sin_h) / radius
    local ry = (-wx * sin_h + wy * cos_h) / radius

    -- Clamp to unit circle for visual safety.
    local mag = math.sqrt(rx * rx + ry * ry)
    if mag > 1.0 then
        rx /= mag
        ry /= mag
    end
    return rx, ry
end

local function read_entity_coords(entity: string): (boolean, number, number, number)
    local ok, x, y, z = pcall(vise.native.call, "ENTITY::GET_ENTITY_COORDS", "h,b->v3", entity, true)
    if ok and type(x) == "number" and type(y) == "number" and type(z) == "number" then
        return true, x, y, z
    end
    return false, 0, 0, 0
end

local function emit_telemetry(log_summary: boolean)
    local payload = {
        online = state.online,
        pool_ready = state.pool_ready,
        radius = state.radius,
        ped_count = state.ped_count,
        ped_capacity = state.ped_capacity,
        veh_count = state.veh_count,
        veh_capacity = state.veh_capacity,
        obj_count = state.obj_count,
        obj_capacity = state.obj_capacity,
        nearby_peds = state.nearby_peds,
        nearby_vehs = state.nearby_vehs,
        nearest_veh_dist = state.nearest_veh_dist,
        plotted_peds = state.plotted_peds,
        plotted_vehs = state.plotted_vehs,
    }
    vise.events.emit("pool_radar:telemetry", payload)
    if log_summary then
        local nearest_str = if state.nearest_veh_dist ~= nil
            then string.format("%.1fm", state.nearest_veh_dist)
            else "none"
        vise.log(string.format(
            "pool_radar: pools P=%d/%d V=%d/%d O=%d/%d | r=%dm nearby P=%d V=%d | nearest_veh=%s",
            state.ped_count,
            state.ped_capacity,
            state.veh_count,
            state.veh_capacity,
            state.obj_count,
            state.obj_capacity,
            state.radius,
            state.nearby_peds,
            state.nearby_vehs,
            nearest_str
        ))
    end
end

local function scan_world()
    local radius = RADII[radius_index]
    state.radius = radius

    if not vise.native.available() then
        state.online = false
        state.pool_ready = false
        state.nearby_peds = 0
        state.nearby_vehs = 0
        state.nearest_veh_dist = nil
        state.plotted_peds = 0
        state.plotted_vehs = 0
        table.clear(ped_blips)
        table.clear(veh_blips)
        return
    end

    state.online = true
    local pool_ready = World.pool_available()
    state.pool_ready = pool_ready

    local stats = World.pool_stats()
    state.ped_count = stats.peds.count
    state.ped_capacity = stats.peds.capacity
    state.veh_count = stats.vehicles.count
    state.veh_capacity = stats.vehicles.capacity
    state.obj_count = stats.objects.count
    state.obj_capacity = stats.objects.capacity

    local ok_ped, player_ped = pcall(vise.native.call, "PLAYER::PLAYER_PED_ID", "->h")
    if not ok_ped or not vise.native.handle_valid(player_ped) then
        table.clear(ped_blips)
        table.clear(veh_blips)
        state.plotted_peds = 0
        state.plotted_vehs = 0
        state.nearest_veh_dist = nil
        return
    end

    local ok_pos, px, py, pz = read_entity_coords(player_ped)
    if not ok_pos then
        return
    end

    local ok_hdg, heading = pcall(vise.native.call, "ENTITY::GET_ENTITY_HEADING", "h->f32", player_ped)
    local heading_rad = if ok_hdg and type(heading) == "number" then heading else 0.0

    local player_veh: string? = nil
    local ok_in_veh, in_veh = pcall(vise.native.call, "PED::IS_PED_IN_ANY_VEHICLE", "h,b->b", player_ped, false)
    if ok_in_veh and in_veh == true then
        local ok_veh, veh = pcall(vise.native.call, "PED::GET_VEHICLE_PED_IS_USING", "h,b->h", player_ped, false)
        if ok_veh and vise.native.handle_valid(veh) then
            player_veh = veh
        end
    end

    local origin = { x = px, y = py, z = pz }
    state.nearby_peds = World.count_peds_in_radius(origin, radius)
    state.nearby_vehs = World.count_vehicles_in_radius(origin, radius)

    local nearest_veh = World.get_nearest_vehicle(origin, radius, player_veh)
    state.nearest_veh_dist = nil
    if nearest_veh ~= nil then
        local ok_nv, vx, vy, vz = read_entity_coords(nearest_veh)
        if ok_nv then
            local dx = vx - px
            local dy = vy - py
            local dz = vz - pz
            state.nearest_veh_dist = math.sqrt(dx * dx + dy * dy + dz * dz)
        end
    end

    table.clear(ped_blips)
    for _, ped in ipairs(World.get_all_peds(MAX_SCAN_PEDS)) do
        if ped ~= player_ped then
            local ok_e, ex, ey = read_entity_coords(ped)
            if ok_e then
                local rx, ry = world_to_radar(px, py, heading_rad, ex, ey, radius)
                if rx ~= nil and ry ~= nil then
                    table.insert(ped_blips, { dx = rx, dy = ry, is_nearest = false })
                end
            end
        end
    end

    table.clear(veh_blips)
    for _, veh in ipairs(World.get_all_vehicles(MAX_SCAN_VEHICLES)) do
        if veh ~= player_veh then
            local ok_e, ex, ey = read_entity_coords(veh)
            if ok_e then
                local rx, ry = world_to_radar(px, py, heading_rad, ex, ey, radius)
                if rx ~= nil and ry ~= nil then
                    table.insert(veh_blips, {
                        dx = rx,
                        dy = ry,
                        is_nearest = (nearest_veh ~= nil and veh == nearest_veh),
                    })
                end
            end
        end
    end

    state.plotted_peds = #ped_blips
    state.plotted_vehs = #veh_blips
end

if not vise.native.available() then
    vise.log("pool_radar: offline mode (natives unavailable)")
end

vise.events.on("pool_radar:snapshot", function()
    emit_telemetry(true)
end)

vise.on_tick(function(dt: number)
    if vise.input.just_pressed("F6") then
        hud_visible = not hud_visible
        vise.log("pool_radar: HUD " .. (if hud_visible then "shown" else "hidden"))
    end
    if vise.input.just_pressed("PageUp") then
        radius_index = math.min(#RADII, radius_index + 1)
        state.radius = RADII[radius_index]
        scan_accum = SCAN_INTERVAL_SEC
    elseif vise.input.just_pressed("PageDown") then
        radius_index = math.max(1, radius_index - 1)
        state.radius = RADII[radius_index]
        scan_accum = SCAN_INTERVAL_SEC
    end
    if vise.input.just_pressed("End") then
        emit_telemetry(true)
    end

    scan_accum += dt
    if scan_accum >= SCAN_INTERVAL_SEC then
        scan_accum = 0.0
        scan_world()
    end
end)

vise.ui.on_hud(function()
    if not hud_visible then
        return
    end

    local vw, _vh = vise.ui.viewport_size()
    local card_w = 236
    local radar_size = 168
    local card_h = radar_size + 114
    local margin = 20
    local x0 = if vw > card_w + margin * 2 then vw - card_w - margin else margin
    local y0 = margin

    -- Outer panel
    vise.ui.draw_rect(x0, y0, card_w, card_h, 0.05, 0.07, 0.11, 0.86, 8.0)
    vise.ui.draw_rect_outline(x0, y0, card_w, card_h, 0.22, 0.65, 0.88, 0.65, 8.0, 1.2)

    local header = string.format("ENTITY POOL RADAR (%dm)", state.radius)
    vise.ui.draw_text(x0 + 12, y0 + 10, header, 0.45, 0.90, 1.0, 1.0)

    -- Radar scope box
    local rx0 = x0 + math.floor((card_w - radar_size) * 0.5)
    local ry0 = y0 + 32
    local cx = rx0 + radar_size * 0.5
    local cy = ry0 + radar_size * 0.5
    local half = radar_size * 0.5 - 6

    vise.ui.draw_rect(rx0, ry0, radar_size, radar_size, 0.03, 0.05, 0.08, 0.92, 6.0)
    vise.ui.draw_rect_outline(rx0, ry0, radar_size, radar_size, 0.18, 0.42, 0.56, 0.60, 6.0, 1.0)

    -- Crosshairs & half-range inner guide
    vise.ui.draw_line(cx, ry0 + 4, cx, ry0 + radar_size - 4, 0.16, 0.34, 0.44, 0.45, 1.0)
    vise.ui.draw_line(rx0 + 4, cy, rx0 + radar_size - 4, cy, 0.16, 0.34, 0.44, 0.45, 1.0)
    vise.ui.draw_rect_outline(cx - half * 0.5, cy - half * 0.5, half, half, 0.14, 0.30, 0.40, 0.35, 2.0, 1.0)

    -- Plot nearby peds (emerald green)
    for _, blip in ipairs(ped_blips) do
        local bx = cx + blip.dx * half
        local by = cy - blip.dy * half
        vise.ui.draw_rect(bx - 2, by - 2, 4, 4, 0.28, 0.92, 0.55, 0.95, 2.0)
    end

    -- Plot nearby vehicles (cyan, with amber highlight for nearest)
    for _, blip in ipairs(veh_blips) do
        local bx = cx + blip.dx * half
        local by = cy - blip.dy * half
        if blip.is_nearest then
            vise.ui.draw_rect_outline(bx - 5, by - 5, 10, 10, 1.0, 0.78, 0.20, 1.0, 2.0, 1.5)
            vise.ui.draw_rect(bx - 3, by - 3, 6, 6, 1.0, 0.82, 0.25, 1.0, 1.0)
        else
            vise.ui.draw_rect(bx - 3, by - 3, 6, 6, 0.25, 0.82, 1.0, 0.95, 1.0)
        end
    end

    -- Center player marker
    vise.ui.draw_rect(cx - 3, cy - 3, 6, 6, 1.0, 1.0, 1.0, 1.0, 2.0)

    -- Pool telemetry footer
    local ty = ry0 + radar_size + 10
    if not state.online then
        vise.ui.draw_text(x0 + 12, ty, "Status: OFFLINE (no natives)", 0.85, 0.65, 0.35, 1.0)
    elseif not state.pool_ready then
        vise.ui.draw_text(x0 + 12, ty, "Status: Pool natives unavailable", 0.85, 0.65, 0.35, 1.0)
    else
        vise.ui.draw_text(
            x0 + 12,
            ty,
            string.format("Peds %d/%d  Vehs %d/%d", state.ped_count, state.ped_capacity, state.veh_count, state.veh_capacity),
            0.85,
            0.92,
            0.98,
            1.0
        )
    end

    vise.ui.draw_text(
        x0 + 12,
        ty + 18,
        string.format("Objs %d/%d | Near P:%d V:%d", state.obj_count, state.obj_capacity, state.nearby_peds, state.nearby_vehs),
        0.70,
        0.82,
        0.90,
        1.0
    )

    local nearest_line = if state.nearest_veh_dist ~= nil
        then string.format("Nearest Veh: %.1f m", state.nearest_veh_dist)
        else "Nearest Veh: none in range"
    vise.ui.draw_text(x0 + 12, ty + 36, nearest_line, 1.0, 0.84, 0.36, 1.0)
    vise.ui.draw_text(x0 + 12, ty + 54, "F6 HUD | PgUp/Dn Range | End Log", 0.55, 0.64, 0.72, 0.95)
end)

vise.on_unload(function(reason: string)
    table.clear(ped_blips)
    table.clear(veh_blips)
    vise.log("pool_radar: unloaded (" .. reason .. ")")
end)
