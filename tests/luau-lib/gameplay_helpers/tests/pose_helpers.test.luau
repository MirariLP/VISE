--!strict
local T = require("vise_test")
local Pose = require("pose_helpers")

T.test("pose_helpers available path with mocked natives", function()
    T.reset()
    local ped = T.handle(404)

    T.equal(Pose.available(), true)

    T.fake("VISE::_PED_BONE_SET_ROTATION", "b", true)
    T.fake("VISE::_PED_BONE_SET_OFFSET", "b", true)
    T.fake("VISE::_PED_BONE_SET_SCALE", "b", true)
    T.fake("VISE::_PED_BONE_CLEAR", "b", true)
    T.fake("VISE::_PED_BONE_CLEAR_ALL", "b", true)
    T.fake("VISE::_PED_BONE_OVERRIDE_COUNT", "i32", 3)
    T.fake("VISE::_PED_BONE_COUNT", "i32", 128)

    T.equal(Pose.set_rotation(ped, 12, 15.0, -30.0, 45.0), true)
    local rot_calls = T.calls("VISE::_PED_BONE_SET_ROTATION", "h,i32,f32,f32,f32,f32")
    T.equal(#rot_calls, 1)
    T.equal(rot_calls[1][1], 404)
    T.equal(rot_calls[1][2], 12)
    T.near(rot_calls[1][3], 15.0, 1e-4)
    T.near(rot_calls[1][4], -30.0, 1e-4)
    T.near(rot_calls[1][5], 45.0, 1e-4)
    T.near(rot_calls[1][6], 1.0, 1e-4)

    T.equal(Pose.set_offset(ped, 12, 0.05, 0.1, -0.02, 0.5), true)
    local off_calls = T.calls("VISE::_PED_BONE_SET_OFFSET", "h,i32,f32,f32,f32,f32")
    T.equal(#off_calls, 1)
    T.near(off_calls[1][6], 0.5, 1e-4)

    T.equal(Pose.set_scale(ped, 12, 1.2, 1.2, 1.2, 0.75), true)
    T.assert_called("VISE::_PED_BONE_SET_SCALE", 1)

    T.equal(Pose.override_count(ped), 3)
    T.equal(Pose.bone_count(ped), 128)

    T.equal(Pose.clear(ped, 12), true)
    T.assert_called("VISE::_PED_BONE_CLEAR", 1)

    T.equal(Pose.clear_all(ped), true)
    T.assert_called("VISE::_PED_BONE_CLEAR_ALL", 1)
end)

T.test("pose_helpers apply_table and argument guards", function()
    T.reset()
    local ped = T.handle(505)

    T.fake("VISE::_PED_BONE_SET_ROTATION", "b", true)
    T.fake("VISE::_PED_BONE_SET_OFFSET", "b", true)
    T.fake("VISE::_PED_BONE_SET_SCALE", "b", true)

    local ok, applied = Pose.apply_table(ped, {
        [7] = { rot = { 10, 20, 30 }, offset = { x = 0.01, y = 0.02, z = 0.03 }, blend = 0.8 },
        [15] = { scale = { 1.1, 1.1, 1.1 } },
    })
    T.equal(ok, true)
    T.equal(applied, 3)
    T.assert_called("VISE::_PED_BONE_SET_ROTATION", 1)
    T.assert_called("VISE::_PED_BONE_SET_OFFSET", 1)
    T.assert_called("VISE::_PED_BONE_SET_SCALE", 1)

    -- Invalid ped, negative bone, or out-of-range blend must be rejected without calling natives.
    T.equal(Pose.set_rotation("", 0, 0, 0, 0), false)
    T.equal(Pose.set_rotation(ped, -1, 0, 0, 0), false)
    T.equal(Pose.set_rotation(ped, 1, 0, 0, 0, 1.5), false)
    T.equal(Pose.set_offset(ped, 1, 0, 0, 0, -0.1), false)
    T.equal(Pose.clear(ped, -2), false)
    T.equal(Pose.override_count(""), 0)
    T.equal(Pose.bone_count(""), 0)
    T.assert_called("VISE::_PED_BONE_SET_ROTATION", 1)
    T.assert_called("VISE::_PED_BONE_SET_OFFSET", 1)
end)

T.test("pose_helpers graceful unavailable fallback", function()
    T.reset()
    local ped = T.handle(606)

    Pose.hooks.available = function()
        return false
    end

    T.equal(Pose.available(), false)
    T.equal(Pose.set_rotation(ped, 1, 10, 20, 30), false)
    T.equal(Pose.set_offset(ped, 1, 0.1, 0.2, 0.3), false)
    T.equal(Pose.set_scale(ped, 1, 1.5, 1.5, 1.5), false)
    T.equal(Pose.clear(ped, 1), false)
    T.equal(Pose.clear_all(ped), false)
    T.equal(Pose.override_count(ped), 0)
    T.equal(Pose.bone_count(ped), 0)

    local ok, applied = Pose.apply_table(ped, { [1] = { rot = { 1, 2, 3 } } })
    T.equal(ok, false)
    T.equal(applied, 0)

    T.assert_not_called("VISE::_PED_BONE_SET_ROTATION")
    T.assert_not_called("VISE::_PED_BONE_CLEAR_ALL")

    Pose.hooks.available = nil
    T.equal(Pose.available(), true)
end)
