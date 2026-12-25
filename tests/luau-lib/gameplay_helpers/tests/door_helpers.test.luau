--!strict
local T = require("vise_test")
local Door = require("door_helpers")

local function door_hex(id: number): string
    return string.format("0x%016X", id)
end

T.test("door_helpers pure flag predicates", function()
    T.equal(Door.is_locked(0x010010C3), true)
    T.equal(Door.is_locked(0x010010C2), false)
    T.equal(Door.is_locked(0x01036000), false)
    T.equal(Door.is_locked(nil), false)

    T.equal(Door.is_broken(0x00080000), true)
    T.equal(Door.is_broken(0x01081001), true)
    T.equal(Door.is_broken(0x00280000), false)
    T.equal(Door.is_broken(0x01036000), false)

    T.equal(Door.is_permanently_locked(0x01000001), true)
    T.equal(Door.is_permanently_locked(0x010010C3), false)

    local info = { flags = 0x00080001 }
    T.equal(Door.is_locked(info), true)
    T.equal(Door.is_broken(info), true)
    T.equal(Door.is_permanently_locked(info), false)
end)

T.test("door_helpers availability, count, list, get_info, get_pos, find_nearest", function()
    T.reset()
    T.equal(Door.available(), true)

    local id1 = door_hex(0x11112222)
    local id2 = door_hex(0x33334444)
    local id3 = door_hex(0x55556666)
    local id_near = door_hex(0x77778888)

    T.fake("VISE::_DOOR_GET_COUNT", "i32", 1250)
    T.equal(Door.count(), 1250)

    T.fake("VISE::_DOOR_SNAPSHOT", "i32", 3)
    T.fake_seq("VISE::_DOOR_SNAPSHOT_AT", "u64", { 0x11112222, 0x33334444, 0x55556666 })
    local ids = Door.list()
    T.equal(#ids, 3)
    T.equal(ids[1], id1)
    T.equal(ids[2], id2)
    T.equal(ids[3], id3)

    T.fake_seq("VISE::_DOOR_SNAPSHOT_AT", "u64", { 0x11112222, 0x33334444 })
    local capped = Door.list(2)
    T.equal(#capped, 2)

    T.fake("VISE::_DOOR_GET_INFO", "b,u32,f32,f32", true, 0x010010C3, 0.25, 1.0)
    local info = Door.get_info(id1)
    T.truthy(info ~= nil)
    if info ~= nil then
        T.equal(info.flags, 0x010010C3)
        T.near(info.open_ratio, 0.25)
        T.near(info.target_ratio, 1.0)
        T.equal(info.locked, true)
        T.equal(info.broken, false)
        T.equal(info.permanently_locked, false)
    end
    T.equal(Door.is_locked(id1), true)
    T.equal(Door.is_broken(id1), false)
    T.equal(Door.get_info("0x0000000000000000"), nil)

    T.fake("VISE::_DOOR_GET_POS", "b,v3", true, 12.5, -34.25, 6.0)
    local pos = Door.get_pos(id1)
    T.truthy(pos ~= nil)
    if pos ~= nil then
        T.near(pos.x, 12.5)
        T.near(pos.y, -34.25)
        T.near(pos.z, 6.0)
    end

    T.fake("VISE::_DOOR_GET_POS", "b,v3", false, 0, 0, 0)
    T.equal(Door.get_pos(id1), nil)

    T.fake("VISE::_DOOR_FIND_NEAREST", "u64", 0x77778888)
    T.equal(Door.find_nearest({ x = 10, y = 20, z = 5 }, 35), id_near)
    T.equal(Door.find_nearest(10, 20, 5, 35), id_near)
    T.equal(Door.find_nearest({ x = 10, y = 20, z = 5 }, 0), nil)
    T.equal(Door.find_nearest(nil, 25), nil)
end)

T.test("door_helpers unlock, lock, and set_open_ratio native composition", function()
    T.reset()

    local door_id = door_hex(0x22223333)

    -- Unlockable locked garage door (0x010010C3) calls _REQUEST_SET_DOOR_FLAGS(id, true, 1, 0, 0).
    T.fake("VISE::_DOOR_GET_INFO", "b,u32,f32,f32", true, 0x010010C3, 0.0, 0.0)
    T.equal(Door.unlock(door_id), true)
    local flag_calls = T.calls("OBJECT::_REQUEST_SET_DOOR_FLAGS", "u64,b,i32,i32,i32")
    T.equal(#flag_calls, 1)
    T.equal(flag_calls[1][1], 0x22223333)
    T.equal(flag_calls[1][2], true)
    T.equal(flag_calls[1][3], 1)
    T.equal(flag_calls[1][4], 0)
    T.equal(flag_calls[1][5], 0)

    -- Hard-locked 0x01000001 door is refused without issuing a flag request.
    T.fake("VISE::_DOOR_GET_INFO", "b,u32,f32,f32", true, 0x01000001, 0.0, 0.0)
    T.equal(Door.unlock(door_id), false)
    T.assert_called("OBJECT::_REQUEST_SET_DOOR_FLAGS", 1)

    -- Lock requests mask=1, value=1 (and supports custom mask).
    T.equal(Door.lock(door_id), true)
    T.equal(Door.lock(door_id, 0x200001), true)
    T.equal(Door.lock("0x0000000000000000"), false)
    local lock_calls = T.calls("OBJECT::_REQUEST_SET_DOOR_FLAGS", "u64,b,i32,i32,i32")
    T.equal(#lock_calls, 3)
    T.equal(lock_calls[2][3], 1)
    T.equal(lock_calls[2][4], 1)
    T.equal(lock_calls[3][3], 0x200001)
    T.equal(lock_calls[3][4], 1)

    -- set_open_ratio clamps ratio to [-1, 1] and defaults force=false, mode=2.
    T.equal(Door.set_open_ratio(door_id, 2.5), true)
    T.equal(Door.set_open_ratio(door_id, -3.0, true, 3), true)
    T.equal(Door.set_open_ratio("0x0000000000000000", 1.0), false)
    T.equal(Door.set_open_ratio(door_id, 0 / 0), false)
    local ratio_calls = T.calls("OBJECT::_SET_DOOR_OPEN_RATIO", "u64,f32,b,i32")
    T.equal(#ratio_calls, 2)
    T.equal(ratio_calls[1][1], 0x22223333)
    T.near(ratio_calls[1][2], 1.0)
    T.equal(ratio_calls[1][3], false)
    T.equal(ratio_calls[1][4], 2)
    T.near(ratio_calls[2][2], -1.0)
    T.equal(ratio_calls[2][3], true)
    T.equal(ratio_calls[2][4], 3)
end)
