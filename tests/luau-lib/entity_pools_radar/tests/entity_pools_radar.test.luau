--!strict
local T = require("vise_test")

T.test("11_entity_pools_and_radar loads, scans faked entity pools, and emits telemetry cleanly", function()
    T.reset()

    -- Fake player ped, coords, heading, and current vehicle
    T.fake("PLAYER::PLAYER_PED_ID", "h", 1)
    T.fake("ENTITY::GET_ENTITY_COORDS", "v3", 100.0, 200.0, 15.0)
    T.fake("ENTITY::GET_ENTITY_HEADING", "f32", 0.0)
    T.fake("PED::IS_PED_IN_ANY_VEHICLE", "b", true)
    T.fake("PED::GET_VEHICLE_PED_IS_USING", "h", 10)

    -- Fake VISE pool natives
    T.fake_seq("VISE::_POOL_GET_CAPACITY", "i32", { 600, 700, 27500 })
    T.fake_seq("VISE::_POOL_GET_COUNT", "i32", { 24, 12, 850 })
    T.fake_seq("VISE::_POOL_COUNT_IN_RADIUS", "i32", { 5, 3 })
    T.fake("VISE::_POOL_FIND_NEAREST", "h", 20)
    T.fake("VISE::_POOL_SNAPSHOT", "i32", 2)
    T.fake_seq("VISE::_POOL_SNAPSHOT_AT", "h", { 1, 2, 10, 20 })

    -- Wait slightly past one SCAN_INTERVAL_SEC (150ms) so exactly one scan runs after fakes are installed
    T.wait(170)

    -- Trigger a telemetry snapshot via event and verify payload + log
    T.clear_events()
    vise.events.emit("pool_radar:snapshot")

    local evs = T.events("pool_radar:telemetry")
    T.equal(#evs, 1)
    local payload = evs[1].payload
    T.equal(payload.online, true)
    T.equal(payload.pool_ready, true)
    T.equal(payload.radius, 80)
    T.equal(payload.ped_count, 24)
    T.equal(payload.ped_capacity, 600)
    T.equal(payload.veh_count, 12)
    T.equal(payload.veh_capacity, 700)
    T.equal(payload.obj_count, 850)
    T.equal(payload.obj_capacity, 27500)
    T.equal(payload.nearby_peds, 5)
    T.equal(payload.nearby_vehs, 3)
    T.truthy(payload.nearest_veh_dist ~= nil)
    T.logged("pool_radar: pools P=24/600 V=12/700 O=850/27500")
end)

T.test("11_entity_pools_and_radar hotkeys adjust scan radius and toggle HUD", function()
    T.clear_events()

    -- Increase radius 80m -> 120m
    T.press("PageUp")
    T.wait(100)
    vise.events.emit("pool_radar:snapshot")
    local evs_up = T.events("pool_radar:telemetry")
    T.equal(evs_up[#evs_up].payload.radius, 120)

    -- Decrease radius 120m -> 80m -> 40m
    T.press("PageDown")
    T.wait(100)
    T.press("PageDown")
    T.wait(100)
    T.clear_events()
    vise.events.emit("pool_radar:snapshot")
    local evs_dn = T.events("pool_radar:telemetry")
    T.equal(evs_dn[#evs_dn].payload.radius, 40)

    -- Toggle HUD visibility
    T.press("F6")
    T.wait(100)
    T.logged("pool_radar: HUD hidden")

    T.press("F6")
    T.wait(100)
    T.logged("pool_radar: HUD shown")
end)
