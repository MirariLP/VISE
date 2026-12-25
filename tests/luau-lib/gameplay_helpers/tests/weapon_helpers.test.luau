--!strict
local T = require("vise_test")
local Weapon = require("weapon_helpers")

T.test("weapon_helpers verified field constants match vise.joaat", function()
    T.equal(Weapon.FIELDS.GROUP_HASH, vise.joaat("group_hash"))
    T.equal(Weapon.FIELDS.CARRY_CLASS, vise.joaat("carry_class"))
    T.equal(Weapon.FIELDS.INFINITE_AMMO_FLAG, vise.joaat("infinite_ammo_flag"))
    T.equal(Weapon.FIELDS.WEAPON_FLAGS, vise.joaat("weapon_flags"))
    T.equal(Weapon.FIELDS.SUBLETHAL, vise.joaat("sublethal"))
    T.equal(Weapon.FIELDS.DEFAULT_AMMO, vise.joaat("default_ammo"))
    T.equal(Weapon.FIELDS.AMMO_SLOT_COUNT, vise.joaat("ammo_slot_count"))
end)

T.test("weapon_helpers catalog enumeration and field read/write/reset", function()
    T.reset()
    T.equal(Weapon.available(), true)

    T.fake("VISE::_WEAPON_INFO_COUNT", "i32", 3)
    T.fake_seq("VISE::_WEAPON_INFO_HASH_AT", "u32", { 0x11111111, 0x22222222, 0x33333333 })

    T.equal(Weapon.count(), 3)
    local hashes = Weapon.list()
    T.equal(#hashes, 3)
    T.equal(hashes[1], 0x11111111)
    T.equal(hashes[2], 0x22222222)
    T.equal(hashes[3], 0x33333333)
    T.equal(Weapon.hash_at(-1), 0)

    -- Read using string weapon name + FIELDS constant and string field name.
    T.fake("VISE::_WEAPON_INFO_GET_U32", "b,u32", true, 3)
    local carry = Weapon.get_u32("WEAPON_CARBINERIFLE", Weapon.FIELDS.CARRY_CLASS)
    T.equal(carry, 3)

    local carry_by_name = Weapon.get_u32(0x11111111, "CARRY_CLASS")
    T.equal(carry_by_name, 3)

    local get_calls = T.calls("VISE::_WEAPON_INFO_GET_U32", "u32,u32")
    T.equal(#get_calls, 2)
    T.equal(get_calls[1][1], vise.joaat("WEAPON_CARBINERIFLE"))
    T.equal(get_calls[1][2], Weapon.FIELDS.CARRY_CLASS)
    T.equal(get_calls[2][1], 0x11111111)
    T.equal(get_calls[2][2], Weapon.FIELDS.CARRY_CLASS)

    -- Missing field returns nil.
    T.fake("VISE::_WEAPON_INFO_GET_U32", "b,u32", false, 0)
    T.equal(Weapon.get_u32("WEAPON_PISTOL", "sublethal"), nil)

    -- Write, reset single field, reset single weapon, and reset all weapons.
    T.fake("VISE::_WEAPON_INFO_SET_U32", "b", true)
    T.equal(Weapon.set_u32("WEAPON_PISTOL", "SUBLETHAL", 1), true)
    local set_calls = T.calls("VISE::_WEAPON_INFO_SET_U32", "u32,u32,u32")
    T.equal(#set_calls, 1)
    T.equal(set_calls[1][1], vise.joaat("WEAPON_PISTOL"))
    T.equal(set_calls[1][2], Weapon.FIELDS.SUBLETHAL)
    T.equal(set_calls[1][3], 1)

    T.fake("VISE::_WEAPON_INFO_RESET", "b", true)
    T.equal(Weapon.reset("WEAPON_PISTOL", Weapon.FIELDS.SUBLETHAL), true)
    T.assert_called("VISE::_WEAPON_INFO_RESET", 1)

    T.fake("VISE::_WEAPON_INFO_RESET_ALL", "b", true)
    T.equal(Weapon.reset_all("WEAPON_PISTOL"), true)
    T.equal(Weapon.reset_all(), true)
    local reset_all_calls = T.calls("VISE::_WEAPON_INFO_RESET_ALL", "u32")
    T.equal(#reset_all_calls, 2)
    T.equal(reset_all_calls[1][1], vise.joaat("WEAPON_PISTOL"))
    T.equal(reset_all_calls[2][1], 0)

    -- Invalid arguments rejected before calling native.
    T.equal(Weapon.get_u32(0, Weapon.FIELDS.CARRY_CLASS), nil)
    T.equal(Weapon.set_u32("", "CARRY_CLASS", 2), false)
    T.equal(Weapon.reset_all(""), false)
end)

T.test("weapon_helpers graceful unavailable fallback", function()
    T.reset()

    Weapon.hooks.available = function()
        return false
    end

    T.equal(Weapon.available(), false)
    T.equal(Weapon.count(), 0)
    T.equal(Weapon.hash_at(0), 0)
    T.equal(#Weapon.list(), 0)
    T.equal(Weapon.get_u32("WEAPON_PISTOL", Weapon.FIELDS.CARRY_CLASS), nil)
    T.equal(Weapon.set_u32("WEAPON_PISTOL", Weapon.FIELDS.SUBLETHAL, 1), false)
    T.equal(Weapon.reset("WEAPON_PISTOL", Weapon.FIELDS.SUBLETHAL), false)
    T.equal(Weapon.reset_all(), false)

    T.assert_not_called("VISE::_WEAPON_INFO_COUNT")
    T.assert_not_called("VISE::_WEAPON_INFO_GET_U32")
    T.assert_not_called("VISE::_WEAPON_INFO_SET_U32")

    Weapon.hooks.available = nil
    T.equal(Weapon.available(), true)
end)
