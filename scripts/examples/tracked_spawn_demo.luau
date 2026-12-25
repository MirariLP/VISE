--!strict
-- VISE 1.0 SDK Example: Tracked Async Entity Spawning (`scripts/examples/tracked_spawn_demo.luau`)
--
-- Showcases `VISE::_CREATE_VEHICLE_TRACKED`, `VISE::_CREATE_PED_TRACKED`,
-- `VISE::_CREATE_RESULT`, and `VISE::_CREATE_RELEASE` on GTA VI 1.0.2.1.
--
-- Unlike fire-and-forget spawns, tracked spawns return a non-zero u32 request ID
-- that resolves to the exact 16-byte entity handle once the game's async spawn
-- task completes — with zero nearby-entity or model-matching guesswork.
--
-- Controls:
--   * Press F7 in-game to spawn a tracked vehicle ahead of the player.
--   * Press F8 in-game to spawn a tracked ped beside the player.
--   * Or emit `tracked_spawn_demo:spawn_vehicle` / `tracked_spawn_demo:spawn_ped`
--     on `vise.events` with an optional `{ model = "..." }` payload.

local DEFAULT_VEHICLE_MODEL = "caracara4x4"
local DEFAULT_PED_MODEL = "a_m_y_beach_01"

local STATE_UNKNOWN = 0
local STATE_PENDING = 1
local STATE_READY = 2
local STATE_FAILED = 3

type PendingSpawn = {
    req_id: number,
    kind: "vehicle" | "ped",
    model: string,
    elapsed: number,
}

local pending: { PendingSpawn } = {}
local spawned_count = 0
local warned_unavailable = false

local function tracked_api_ready(): boolean
    if not vise.native.available() then
        return false
    end
    return vise.native.resolve("VISE::_CREATE_RESULT") ~= nil
        and vise.native.resolve("VISE::_CREATE_RELEASE") ~= nil
        and vise.native.resolve("VISE::_CREATE_VEHICLE_TRACKED") ~= nil
        and vise.native.resolve("VISE::_CREATE_PED_TRACKED") ~= nil
end

local function release_request(req_id: number)
    if req_id > 0 then
        pcall(vise.native.call, "VISE::_CREATE_RELEASE", "u32->", req_id)
    end
end

local function player_spawn_pose(forward_dist: number, side_dist: number): (number?, number?, number?, number?)
    local ok_ped, ped = pcall(vise.native.call, "PLAYER::PLAYER_PED_ID", "->h")
    if not ok_ped or not vise.native.handle_valid(ped) then
        return nil, nil, nil, nil
    end
    local ok_pos, x, y, z = pcall(vise.native.call, "ENTITY::GET_ENTITY_COORDS", "h,b->v3", ped, true)
    if not ok_pos or type(x) ~= "number" or type(y) ~= "number" or type(z) ~= "number" then
        return nil, nil, nil, nil
    end
    local ok_hdg, heading = pcall(vise.native.call, "ENTITY::GET_ENTITY_HEADING", "h->f32", ped)
    local hdg = if ok_hdg and type(heading) == "number" then heading else 0.0

    -- Heading on GTA VI 1.0.2.1 is in radians.
    local fx = -math.sin(hdg)
    local fy = math.cos(hdg)
    local rx = math.cos(hdg)
    local ry = math.sin(hdg)

    local sx = x + fx * forward_dist + rx * side_dist
    local sy = y + fy * forward_dist + ry * side_dist
    local sz = z + 0.5
    return sx, sy, sz, hdg
end

local function enqueue_tracked_spawn(kind: "vehicle" | "ped", model_name: string)
    if not tracked_api_ready() then
        if not warned_unavailable then
            warned_unavailable = true
            vise.log("[tracked_spawn_demo] tracked spawn natives unavailable on this host")
        end
        return
    end

    local forward = if kind == "vehicle" then 6.0 else 3.0
    local side = if kind == "vehicle" then 0.0 else 2.0
    local sx, sy, sz, heading = player_spawn_pose(forward, side)
    if sx == nil or sy == nil or sz == nil or heading == nil then
        vise.log("[tracked_spawn_demo] player ped unavailable; skipping " .. kind .. " spawn")
        return
    end

    local native_name = if kind == "vehicle"
        then "VISE::_CREATE_VEHICLE_TRACKED"
        else "VISE::_CREATE_PED_TRACKED"
    local model_hash = vise.mm3_64(model_name)

    local ok, req_id = pcall(
        vise.native.call,
        native_name,
        "u64,v3,f32->u32",
        model_hash,
        sx,
        sy,
        sz,
        heading
    )
    if not ok or type(req_id) ~= "number" or req_id == 0 then
        vise.log("[tracked_spawn_demo] " .. kind .. " spawn refused for model '" .. model_name .. "'")
        return
    end

    table.insert(pending, {
        req_id = req_id,
        kind = kind,
        model = model_name,
        elapsed = 0.0,
    })
    vise.log(
        "[tracked_spawn_demo] queued " .. kind .. " '" .. model_name .. "' (req=" .. tostring(req_id) .. ")"
    )
end

local queued_vehicle_model: string? = nil
local queued_ped_model: string? = nil

vise.events.on("tracked_spawn_demo:spawn_vehicle", function(payload)
    if type(payload) == "table" and type(payload.model) == "string" and #payload.model > 0 then
        queued_vehicle_model = payload.model
    else
        queued_vehicle_model = DEFAULT_VEHICLE_MODEL
    end
end)

vise.events.on("tracked_spawn_demo:spawn_ped", function(payload)
    if type(payload) == "table" and type(payload.model) == "string" and #payload.model > 0 then
        queued_ped_model = payload.model
    else
        queued_ped_model = DEFAULT_PED_MODEL
    end
end)

vise.on_tick(function(dt: number)
    local input = vise.input
    if input ~= nil then
        if input.just_pressed("F7") then
            queued_vehicle_model = DEFAULT_VEHICLE_MODEL
        end
        if input.just_pressed("F8") then
            queued_ped_model = DEFAULT_PED_MODEL
        end
    end

    if queued_vehicle_model ~= nil then
        local model = queued_vehicle_model
        queued_vehicle_model = nil
        enqueue_tracked_spawn("vehicle", model)
    end
    if queued_ped_model ~= nil then
        local model = queued_ped_model
        queued_ped_model = nil
        enqueue_tracked_spawn("ped", model)
    end

    if #pending == 0 then
        return
    end

    local idx = 1
    while idx <= #pending do
        local entry = pending[idx]
        entry.elapsed += if dt > 0 then dt else 0.0

        local ok, state, handle = pcall(vise.native.call, "VISE::_CREATE_RESULT", "u32->i32,h", entry.req_id)
        if not ok then
            release_request(entry.req_id)
            table.remove(pending, idx)
        elseif state == STATE_PENDING then
            idx += 1
        elseif state == STATE_READY then
            spawned_count += 1
            local valid = vise.native.handle_valid(handle)
            vise.log(
                "[tracked_spawn_demo] "
                    .. entry.kind
                    .. " '"
                    .. entry.model
                    .. "' ready (req="
                    .. tostring(entry.req_id)
                    .. ", handle_valid="
                    .. tostring(valid)
                    .. ", total="
                    .. tostring(spawned_count)
                    .. ")"
            )
            -- Release the request slot without deleting the spawned entity.
            release_request(entry.req_id)
            vise.events.emit("tracked_spawn_demo:ready", {
                req_id = entry.req_id,
                kind = entry.kind,
                model = entry.model,
                handle_valid = valid,
            })
            table.remove(pending, idx)
        elseif state == STATE_FAILED or state == STATE_UNKNOWN then
            vise.log(
                "[tracked_spawn_demo] "
                    .. entry.kind
                    .. " '"
                    .. entry.model
                    .. "' ended with state="
                    .. tostring(state)
                    .. " (req="
                    .. tostring(entry.req_id)
                    .. ")"
            )
            release_request(entry.req_id)
            table.remove(pending, idx)
        else
            idx += 1
        end
    end
end)

vise.on_unload(function(reason)
    -- Release any in-flight tracked request IDs on hot-reload or removal.
    if reason ~= "shutdown" then
        for _, entry in ipairs(pending) do
            release_request(entry.req_id)
        end
    end
    table.clear(pending)
end)

vise.log("[tracked_spawn_demo] ready (F7 = tracked vehicle, F8 = tracked ped)")
