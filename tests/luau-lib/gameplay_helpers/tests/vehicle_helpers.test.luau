--!strict
local T = require("vise_test")
local V = require("vehicle_helpers")

T.test("vehicle_helpers speed and heading conversions and formatting", function()
    T.near(V.mps_to_kmh(10), 36.0)
    T.near(V.kmh_to_mps(36), 10.0)
    T.near(V.mps_to_mph(10), 22.3694, 1e-3)
    T.near(V.mph_to_mps(22.3694), 10.0, 1e-3)
    T.near(V.kmh_to_mph(100), 62.1371, 1e-3)
    T.near(V.mph_to_kmh(62.1371), 100.0, 1e-2)

    T.near(V.rad_to_heading_deg(0), 0.0)
    T.equal(V.heading_cardinal(0), "N")
    T.expect(V.format_speed(10, false, 0)):to_contain("KM/H")
    T.expect(V.format_speed_from_kmh(100, true, 0)):to_contain("MPH")
    T.expect(V.format_heading(0)):to_contain("N")
    T.expect(V.format_telemetry(10, 0, false)):to_contain("KM/H")
end)

T.test("vehicle_helpers native state, boost, clean, and repair", function()
    local veh = T.handle(303)
    T.fake("ENTITY::DOES_ENTITY_EXIST", "b", true)
    T.fake("ENTITY::IS_ENTITY_A_VEHICLE", "b", true)
    T.fake("ENTITY::GET_ENTITY_SPEED", "f32", 20.0)
    T.fake("ENTITY::GET_ENTITY_HEADING", "f32", 1.5708)
    T.fake("VEHICLE::GET_IS_VEHICLE_ENGINE_RUNNING", "b", true)
    T.fake("VEHICLE::IS_VEHICLE_ON_ALL_WHEELS", "b", true)
    T.fake("VEHICLE::GET_VEHICLE_ENGINE_HEALTH", "f32", 750.0)

    T.equal(V.is_valid_vehicle(veh), true)
    local ok_s, smps = V.get_speed_mps(veh)
    T.equal(ok_s, true)
    T.near(smps, 20.0)
    local ok_k, skmh = V.get_speed_kmh(veh)
    T.equal(ok_k, true)
    T.near(skmh, 72.0)
    T.equal(V.is_engine_running(veh), true)
    T.equal(V.is_on_all_wheels(veh), true)
    local hinfo = V.get_health(veh)
    T.equal(hinfo.ok, true)
    T.near(hinfo.engine, 750.0)

    T.equal(V.apply_boost(veh, 5.0, 50.0, true), true)
    T.assert_called("VEHICLE::SET_VEHICLE_FORWARD_SPEED", 1)

    T.equal(V.clean(veh), true)
    T.assert_called("VEHICLE::SET_VEHICLE_DIRT_LEVEL", 1)

    T.equal(V.repair(veh, true, true), true)
    T.assert_called("VEHICLE::SET_VEHICLE_FIXED", 1)
end)

T.test("vehicle_helpers live handling introspection, get/set, and reset", function()
    T.reset()
    local veh = T.handle(404)

    T.equal(V.handling_available(), true)

    T.fake("VISE::_GET_VEHICLE_HANDLING_FIELD_COUNT", "i32", 2)
    T.fake_seq("VISE::_GET_VEHICLE_HANDLING_FIELD_AT", "u32", { 0xA32079A6, 0xC5135D47 })
    T.fake_seq("VISE::_GET_VEHICLE_HANDLING_FIELD_NAME_AT", "i32", { 8, 8 })
    T.fake_out_buf("VISE::_GET_VEHICLE_HANDLING_FIELD_NAME_AT", 2, "str", "fGravity")

    local fields = V.handling_fields()
    T.equal(#fields, 2)
    T.equal(fields[1].hash, 0xA32079A6)
    T.equal(fields[1].name, "fGravity")
    T.equal(fields[2].hash, 0xC5135D47)

    T.fake("VISE::_GET_VEHICLE_HANDLING_F32", "b,f32", true, 9.8)
    local ok_g1, grav = V.get_handling(veh, "fGravity")
    T.equal(ok_g1, true)
    T.near(grav, 9.8, 1e-4)

    local calls_get = T.calls("VISE::_GET_VEHICLE_HANDLING_F32", "h,u32")
    T.equal(#calls_get, 1)
    T.equal(calls_get[1][1], 404)
    T.equal(calls_get[1][2], vise.joaat("fGravity"))

    local ok_g2, grav_hex = V.get_handling(veh, "0xA32079A6")
    T.equal(ok_g2, true)
    T.near(grav_hex, 9.8, 1e-4)

    local ok_g3, grav_num = V.get_handling(veh, 0xA32079A6)
    T.equal(ok_g3, true)
    T.near(grav_num, 9.8, 1e-4)

    -- Invalid field/handle guards return false without calling native.
    local ok_bad, val_bad = V.get_handling(veh, 0)
    T.equal(ok_bad, false)
    T.near(val_bad, 0.0)
    local ok_bad2, _ = V.get_handling("", "fGravity")
    T.equal(ok_bad2, false)

    T.fake("VISE::_SET_VEHICLE_HANDLING_F32", "b", true)
    T.equal(V.set_handling(veh, "fGravity", 14.5), true)
    local calls_set = T.calls("VISE::_SET_VEHICLE_HANDLING_F32", "h,u32,f32")
    T.equal(#calls_set, 1)
    T.equal(calls_set[1][2], vise.joaat("fGravity"))
    T.near(calls_set[1][3], 14.5, 1e-4)

    -- Non-finite values are rejected client-side.
    T.equal(V.set_handling(veh, "fGravity", 0 / 0), false)
    T.equal(V.set_handling(veh, "fGravity", math.huge), false)
    T.equal(V.set_handling(veh, "fGravity", -math.huge), false)
    T.equal(#T.calls("VISE::_SET_VEHICLE_HANDLING_F32", "h,u32,f32"), 1)

    T.fake("VISE::_RESET_VEHICLE_HANDLING_FIELD", "b", true)
    T.equal(V.reset_handling_field(veh, "fGravity"), true)
    local calls_rf = T.calls("VISE::_RESET_VEHICLE_HANDLING_FIELD", "h,u32")
    T.equal(#calls_rf, 1)
    T.equal(calls_rf[1][2], vise.joaat("fGravity"))

    T.fake("VISE::_RESET_VEHICLE_HANDLING", "b", true)
    T.equal(V.reset_handling(veh), true)
    T.assert_called("VISE::_RESET_VEHICLE_HANDLING", 1)
end)

T.test("vehicle_helpers mod-kit catalog introspection", function()
    T.reset()
    local veh = T.handle(505)

    T.fake("VISE::_GET_VEHICLE_MOD_KIT_HASH", "u32", 0x11223344)
    T.equal(V.get_mod_kit_hash(veh), 0x11223344)
    T.equal(V.get_mod_kit_hash(""), 0)

    T.fake("VISE::_GET_VEHICLE_MOD_KIT_GROUP_COUNT", "i32", 3)
    T.equal(V.mod_kit_groups(0x11223344), 3)
    T.equal(V.mod_kit_groups("0x11223344"), 3)
    T.equal(V.mod_kit_groups(0), 0)

    T.fake("VISE::_GET_VEHICLE_MOD_KIT_ITEM_COUNT", "i32", 3)
    T.fake_seq("VISE::_GET_VEHICLE_MOD_KIT_ITEM_HASH", "u32", { 0xAAAA0001, 0, 0xAAAA0003 })
    local items = V.mod_kit_items(0x11223344, 1)
    T.equal(#items, 2)
    T.equal(items[1], 0xAAAA0001)
    T.equal(items[2], 0xAAAA0003)

    -- Negative group index or zero kit hash returns empty table without calling natives.
    T.equal(#V.mod_kit_items(0x11223344, -1), 0)
    T.equal(#V.mod_kit_items(0, 0), 0)
end)

T.test("vehicle_helpers part parameter discovery and typed accessors", function()
    T.reset()
    local veh = T.handle(606)

    T.equal(V.part_params_available(), true)

    T.fake("VISE::_GET_VEHICLE_PART_COUNT", "i32", 2)
    T.fake_seq("VISE::_GET_VEHICLE_PART_ID_AT", "u32", { 0x10101010, 0x20202020 })
    local parts = V.list_part_ids(veh)
    T.equal(#parts, 2)
    T.equal(parts[1], 0x10101010)
    T.equal(parts[2], 0x20202020)

    T.fake("VISE::_GET_VEHICLE_PARAM_COUNT", "i32", 2)
    T.fake_seq("VISE::_GET_VEHICLE_PARAM_AT", "u32,i32", {
        { 0x30303030, V.PartParamTag.F32 },
        { 0x40404040, V.PartParamTag.BOOL },
    })
    local params = V.list_params()
    T.equal(#params, 2)
    T.equal(params[1].hash, 0x30303030)
    T.equal(params[1].tag, V.PartParamTag.F32)
    T.equal(params[2].hash, 0x40404040)
    T.equal(params[2].tag, V.PartParamTag.BOOL)

    T.fake("VISE::_GET_VEHICLE_PART_PARAM_F32", "b,f32", true, 0.35)
    local ok_f, val_f = V.get_part_param_f32(veh, 0x10101010, 0x30303030)
    T.equal(ok_f, true)
    T.near(val_f, 0.35, 1e-4)

    T.fake("VISE::_SET_VEHICLE_PART_PARAM_F32", "b", true)
    T.equal(V.set_part_param_f32(veh, 0x10101010, 0x30303030, 0.75), true)

    T.fake("VISE::_GET_VEHICLE_PART_PARAM_I32", "b,i32", true, 42)
    local ok_i, val_i = V.get_part_param_i32(veh, 0x10101010, 0x50505050)
    T.equal(ok_i, true)
    T.equal(val_i, 42)

    T.fake("VISE::_SET_VEHICLE_PART_PARAM_I32", "b", true)
    T.equal(V.set_part_param_i32(veh, 0x10101010, 0x50505050, 7), true)

    T.fake("VISE::_GET_VEHICLE_PART_PARAM_BOOL", "b,b", true, true)
    local ok_b, val_b = V.get_part_param_bool(veh, 0x10101010, 0x40404040)
    T.equal(ok_b, true)
    T.equal(val_b, true)

    T.fake("VISE::_SET_VEHICLE_PART_PARAM_BOOL", "b", true)
    T.equal(V.set_part_param_bool(veh, 0x10101010, 0x40404040, false), true)

    T.fake("VISE::_RESET_VEHICLE_PART_PARAM", "b", true)
    T.equal(V.reset_part_param(veh, 0x10101010, 0x30303030), true)
    T.assert_called("VISE::_RESET_VEHICLE_PART_PARAM", 1)
end)
