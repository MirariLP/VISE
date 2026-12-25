--!strict
local T = require("vise_test")
local WardrobeShop = require("wardrobe_shop")

local GLOVE = 0x20F4D4A8
local ACCESSORIES = 0x022D877B
local WATCHES = 0xDBE270F9
local STORE_ROOT = 0x44C6B5A1
local STORE_WATCHES = 0xD5605A54
local CAPS = 0x2A8C895A
local JASON = 0x072B3FF4
local SLOT = 0x01ADD2EE

local function ready()
    T.fake("VISE::_ITEM_INFO_ADD", "i32", 1)
    T.fake("VISE::_ITEM_SET_NAME", "i32", 1)
    T.fake("VISE::_TEXT_SET", "i32", 1)
    T.fake("VISE::_ITEM_SET_ADD_SECTION", "i32", 1)
    T.fake("VISE::_ITEM_SET_ADD_LIKE", "i32", 1)
    T.fake("VISE::_ITEM_SET_ADD_TO_NODE", "i32", 1)
    T.fake("VISE::_STORE_ITEM_ADD", "i32", 1)
    T.fake("VISE::_ITEM_INFO_PRELOAD", "i32", 1)
    T.fake("VISE::_STORE_OPEN_SECTION", "i32", 1)
    T.fake("VISE::_STORE_COUNTER_OPEN", "i32", 1)
    T.fake("VISE::_STORE_RACKS_WATCH", "i32", 1)
    T.fake("VISE::_WARDROBE_SLOT_OF", "u32", SLOT)
    T.fake("VISE::_WARDROBE_GRANT", "i32", 0)
    T.fake("VISE::_WARDROBE_GRANT_V", "i32", 0)
    T.fake("VISE::_WARDROBE_HAS_ITEM", "b", false)
end

local function ask(op: string, payload: any?): any
    T.clear_events()
    vise.events.emit("ws:" .. op, payload or {})
    local found = T.events("ws:result")
    T.truthy(#found >= 1, op .. " reply")
    return found[1].payload
end

local function piece(id: string, section: string, price: number?, extra: { [string]: any }?): any
    local spec: { [string]: any } = {
        id = id,
        name = id,
        template = GLOVE,
        section = section,
        protagonist = "both",
        retry = false,
        description = id,
        label = id,
    }
    if price ~= nil then
        spec.price = price
    end
    if extra ~= nil then
        for key, value in extra do
            spec[key] = value
        end
    end
    return ask("register_item", spec)
end

local function nul_bytes(text: string): { number }
    local out = {}
    for i = 1, #text do
        out[i] = string.byte(text, i)
    end
    out[#text + 1] = 0
    return out
end

T.test("resolve_hash accepts integers, hex and names", function()
    T.equal(WardrobeShop.resolve_hash(1), 1)
    T.equal(WardrobeShop.resolve_hash("0x20F4D4A8"), GLOVE)
    T.equal(WardrobeShop.resolve_hash(0), nil)
    T.equal(WardrobeShop.resolve_hash("Vice Gloves"), vise.joaat("Vice Gloves"))
end)

T.test("a register made before the script thread is queued, then applied", function()
    WardrobeShop.hooks.native = {
        available = function()
            return true
        end,
        resolve = function()
            return "1"
        end,
        call = function()
            error("vise.native.call failed: unavailable")
        end,
    }
    local ok, item = WardrobeShop.register_item({
        id = "queued_glove",
        name = "Queued Glove",
        template = GLOVE,
        section = "Queue Gloves",
        retry = false,
    })
    T.equal(ok, true)
    T.equal(item.queued, true)
    T.equal(item.live, false)

    WardrobeShop.hooks.native = {
        available = function()
            return true
        end,
        resolve = function()
            return "1"
        end,
        call = function(_name: string)
            return 1
        end,
    }
    T.wait(200)
    T.equal(item.live, true)
    T.equal(item.queued, false)
    WardrobeShop.hooks.native = nil
end)

T.test("invalid specs fail before any native call", function()
    T.reset()
    ready()
    local missing = ask("register_item", {})
    T.equal(missing.ok, false)
    T.equal(missing.detail, "id required")

    local priced = ask("register_item", {
        id = "bad_price",
        template = GLOVE,
        section = "caps",
        price = -5,
        retry = false,
    })
    T.equal(priced.ok, false)
    T.equal(priced.detail, "invalid price")
    T.assert_not_called("VISE::_ITEM_INFO_ADD")
end)

T.test("offline hooks refuse registration without throwing", function()
    T.reset()
    ready()
    local result = ask("offline", {
        id = "offline_glove",
        name = "Offline Glove",
        template = GLOVE,
        section = "caps",
        retry = false,
    })
    T.equal(result.ok, false)
    T.equal(result.detail, "natives unavailable")
    T.assert_not_called("VISE::_ITEM_INFO_ADD")
end)

T.test("register_item names the item and is idempotent", function()
    T.reset()
    ready()
    local first = piece("named_glove", "caps", 40)
    T.equal(first.ok, true)
    T.equal(first.detail.live, true)
    T.equal(first.detail.hash, vise.joaat("vise_wear_named_glove"))
    T.equal(first.detail.section_key, CAPS)

    local names = T.calls("VISE::_ITEM_SET_NAME", "u64,buf")
    T.equal(#names, 1)
    T.equal(names[1][1], first.detail.hash)
    T.equal(names[1][2], nul_bytes("named_glove"))

    local nodes = T.calls("VISE::_ITEM_SET_ADD_TO_NODE", "u64,u64")
    T.equal(#nodes, 1)
    T.equal(nodes[1][1], CAPS)
    T.equal(nodes[1][2], first.detail.hash)
    T.assert_not_called("VISE::_ITEM_SET_ADD_SECTION")

    local second = piece("named_glove", "caps", 40)
    T.equal(second.ok, true)
    T.equal(second.detail.hash, first.detail.hash)
    T.assert_called("VISE::_ITEM_INFO_ADD", 1)
end)

T.test("a new section likes later items to its anchor", function()
    T.reset()
    ready()
    local first = piece("pair_a", "Pair Gloves", 80)
    local second = piece("pair_b", "Pair Gloves", 70)
    T.equal(first.ok, true)
    T.equal(second.ok, true)
    local key = vise.joaat("Pair Gloves")
    T.equal(first.detail.section_key, key)

    local sections = T.calls("VISE::_ITEM_SET_ADD_SECTION", "u64,u64,u64,u64")
    T.equal(#sections, 2)
    T.equal(sections[1][1], ACCESSORIES)
    T.equal(sections[1][2], key)
    T.equal(sections[1][3], WATCHES)
    T.equal(sections[1][4], first.detail.hash)
    T.equal(sections[2][1], STORE_ROOT)
    T.equal(sections[2][2], key)
    T.equal(sections[2][3], STORE_WATCHES)
    T.equal(sections[2][4], first.detail.hash)

    local likes = T.calls("VISE::_ITEM_SET_ADD_LIKE", "u64,u64")
    T.equal(#likes, 1)
    T.equal(likes[1][1], second.detail.hash)
    T.equal(likes[1][2], first.detail.hash)

    local collided = ask("register_item", {
        id = "pair_c",
        template = GLOVE,
        section = "Pair Gloves",
        hash = first.detail.hash,
        retry = false,
    })
    T.equal(collided.ok, false)
    T.equal(collided.detail, "hash already registered")
end)

T.test("watches are listed on the wardrobe node and the store node", function()
    T.reset()
    ready()
    local item = piece("watch_face", "watches", 200)
    T.equal(item.ok, true)
    T.equal(item.detail.section_key, STORE_WATCHES)
    local nodes = T.calls("VISE::_ITEM_SET_ADD_TO_NODE", "u64,u64")
    T.equal(#nodes, 2)
    T.equal(nodes[1][1], WATCHES)
    T.equal(nodes[2][1], STORE_WATCHES)
    T.assert_not_called("VISE::_ITEM_SET_ADD_SECTION")
end)

T.test("a list without memory is tried again", function()
    T.reset()
    ready()
    T.fake("VISE::_ITEM_SET_ADD_TO_NODE", "i32", -3)
    local item = piece("late_watch", "watches", 200, { retry = true })
    T.equal(item.ok, true)
    local first = #T.calls("VISE::_ITEM_SET_ADD_TO_NODE", "u64,u64")
    T.fake("VISE::_ITEM_SET_ADD_TO_NODE", "i32", 1)
    T.wait(5000)
    local after = #T.calls("VISE::_ITEM_SET_ADD_TO_NODE", "u64,u64")
    T.truthy(after > first, "tried again")
    T.wait(5000)
    T.equal(#T.calls("VISE::_ITEM_SET_ADD_TO_NODE", "u64,u64"), after)
end)

T.test("register_store watches racks once and overrides a price", function()
    T.reset()
    ready()
    local item = piece("rack_shirt", "shirts", 100)
    T.equal(item.ok, true)
    local store = ask("register_store", {
        id = "rack_shop",
        name = "Rack Shop",
        items = { "rack_shirt" },
        prices = { rack_shirt = 45 },
        counter = { x = 1.5, y = 2.5, z = 3.5, max_dist = 8 },
        seconds = 90,
    })
    T.equal(store.ok, true)
    T.equal(store.detail.section_key, 0x28ABCF3B)
    T.assert_called("VISE::_STORE_RACKS_WATCH", 1)

    local again = ask("register_store", {
        id = "rack_shop",
        items = { "rack_shirt" },
    })
    T.equal(again.ok, true)
    T.assert_called("VISE::_STORE_RACKS_WATCH", 1)

    local sales = T.calls("VISE::_STORE_ITEM_ADD", "u64,u64,u64")
    local saw = false
    for _, call in sales do
        if call[1] == item.detail.hash and call[2] == 45 and call[3] == GLOVE then
            saw = true
        end
    end
    T.equal(saw, true)

    local opened = ask("open", { id = "rack_shop" })
    T.equal(opened.ok, true)
    local sections = T.calls("VISE::_STORE_OPEN_SECTION", "u64,u64")
    T.equal(sections[1][1], 0x28ABCF3B)
    T.equal(sections[1][2], 90)
    local counters = T.calls("VISE::_STORE_COUNTER_OPEN", "f32,f32,f32,f32")
    T.equal(#counters, 1)
    T.near(counters[1][1], 1.5)
    T.near(counters[1][2], 2.5)
    T.near(counters[1][3], 3.5)
    T.near(counters[1][4], 8)
end)

T.test("purchase debits the wallet, grants, stores the flag and notifies", function()
    T.reset()
    ready()
    T.fake_seq("VISE::_ADD_CASH", "i64", { 500, 380 })
    local item = piece("buy_jacket", "shirts", 120)
    T.equal(item.ok, true)
    local result = ask("purchase", { id = "buy_jacket" })
    T.equal(result.ok, true)
    T.equal(result.detail.owned, true)
    T.equal(result.detail.equipped, true)

    local cash = T.calls("VISE::_ADD_CASH", "u32,i64")
    T.equal(#cash, 2)
    T.equal(cash[1][1], 0x96F2DE61)
    T.equal(cash[1][2], 0)
    T.equal(cash[2][1], 0x96F2DE61)
    T.equal(cash[2][2], -120)

    local grants = T.calls("VISE::_WARDROBE_GRANT", "u64,u64,u64")
    T.equal(#grants, 1)
    T.equal(grants[1][1], item.detail.hash)
    T.equal(grants[1][2], SLOT)
    T.equal(grants[1][3], 1)

    local callbacks = T.events("ws:cb")
    T.equal(#callbacks, 1)
    T.equal(callbacks[1].payload.id, "buy_jacket")
    T.equal(callbacks[1].payload.price, 120)
    local bought = T.events("vise.wardrobe_shop.purchased")
    T.equal(#bought, 1)
    T.equal(bought[1].payload.pay_with, "wallet")
    T.equal(bought[1].payload.price, 120)
    local equipped = T.events("vise.wardrobe_shop.equipped")
    T.equal(#equipped, 1)
    T.equal(equipped[1].payload.id, "buy_jacket")

    local data, exists = T.storage_read("pack")
    T.equal(exists, true)
    T.equal(data["owned:buy_jacket"], true)
end)

T.test("a BuckMe purchase goes through the game's own transaction", function()
    T.reset()
    ready()
    T.fake("VISE::_BANK_DEBIT", "i64", 120)
    T.fake("VISE::_BANK_CREDIT", "i64", 120)
    local item = piece("bank_jacket", "shirts", 120)
    T.equal(item.ok, true)
    local result = ask("purchase", { id = "bank_jacket", opts = { pay_with = "bank" } })
    T.equal(result.ok, true)
    local debits = T.calls("VISE::_BANK_DEBIT", "i64")
    T.equal(#debits, 1)
    T.equal(debits[1][1], 120)
    T.assert_not_called("VISE::_ADD_CASH")
    T.assert_not_called("VISE::_BANK_CREDIT")
    local bought = T.events("vise.wardrobe_shop.purchased")
    T.equal(#bought, 1)
    T.equal(bought[1].payload.pay_with, "bank")
end)

T.test("a BuckMe purchase is refused when BuckMe holds less", function()
    T.reset()
    ready()
    T.fake("VISE::_BANK_DEBIT", "i64", 0)
    T.fake("VISE::_BANK_CREDIT", "i64", 0)
    local item = piece("dear_jacket", "shirts", 900)
    T.equal(item.ok, true)
    local result = ask("purchase", { id = "dear_jacket", opts = { pay_with = "bank" } })
    T.equal(result.ok, false)
    T.equal(result.detail, "not enough cash")
    T.assert_not_called("VISE::_ADD_CASH")
    T.assert_not_called("VISE::_WARDROBE_GRANT")
end)

T.test("a BuckMe purchase that cannot be granted is paid back the same way", function()
    T.reset()
    ready()
    T.fake("VISE::_BANK_DEBIT", "i64", 75)
    T.fake("VISE::_BANK_CREDIT", "i64", 75)
    T.fake("VISE::_WARDROBE_GRANT", "i32", -1)
    T.fake("VISE::_WARDROBE_GRANT_V", "i32", -1)
    local item = piece("lost_hat", "hats", 75)
    T.equal(item.ok, true)
    local result = ask("purchase", { id = "lost_hat", opts = { pay_with = "bank" } })
    T.equal(result.ok, false)
    local credits = T.calls("VISE::_BANK_CREDIT", "i64")
    T.equal(#credits, 1)
    T.equal(credits[1][1], 75)
    T.assert_not_called("VISE::_ADD_CASH")
end)

T.test("a purchase callback can refuse before any cash moves", function()
    T.reset()
    ready()
    T.fake_seq("VISE::_ADD_CASH", "i64", { 500, 450 })
    local item = piece("refuse_me", "hats", 50)
    T.equal(item.ok, true)
    local result = ask("purchase", { id = "refuse_me" })
    T.equal(result.ok, false)
    T.equal(result.detail, "purchase cancelled")
    T.assert_not_called("VISE::_ADD_CASH")
    T.assert_not_called("VISE::_WARDROBE_GRANT")
    local callbacks = T.events("ws:cb")
    T.equal(#callbacks, 1)
    T.equal(#T.events("vise.wardrobe_shop.purchased"), 0)
end)

T.test("a protagonist filter blocks the purchase and does not debit", function()
    T.reset()
    ready()
    T.fake("PLAYER::_GET_PLAYER_CHARACTER_HASH", "u32", JASON)
    T.fake_seq("VISE::_ADD_CASH", "i64", { 800, 700 })
    local item = piece("lucia_dress", "shirts", 100, { protagonist = "lucia" })
    T.equal(item.ok, true)
    T.equal(item.detail.protagonist, "lucia")
    local result = ask("purchase", { id = "lucia_dress", opts = { pay_with = "cash" } })
    T.equal(result.ok, false)
    T.equal(result.detail, "wrong protagonist")
    T.assert_not_called("VISE::_ADD_CASH")
    T.assert_not_called("VISE::_WARDROBE_GRANT")
end)

T.test("grant, has and list see an owned item", function()
    T.reset()
    ready()
    local item = piece("owned_cap", "caps", nil)
    T.equal(item.ok, true)
    local before = ask("has", { id = "owned_cap" })
    T.equal(before.ok, true)
    T.equal(before.detail, false)

    local granted = ask("grant", { id = "owned_cap" })
    T.equal(granted.ok, true)
    T.equal(granted.detail.owned, true)
    T.equal(#T.events("vise.wardrobe_shop.equipped"), 0)

    local after = ask("has", { id = "owned_cap" })
    T.equal(after.detail, true)
    local listed = ask("list", {})
    T.equal(listed.ok, true)
    local found = false
    for _, row in listed.detail do
        if row.id == "owned_cap" and row.owned == true and row.live == true then
            found = true
        end
    end
    T.equal(found, true)

    local equipped = ask("equip", { id = "owned_cap" })
    T.equal(equipped.ok, true)
    local events = T.events("vise.wardrobe_shop.equipped")
    T.equal(#events, 1)
    T.equal(events[1].payload.id, "owned_cap")
    T.assert_called("VISE::_WARDROBE_GRANT", 1)
end)

T.test("a native wardrobe hit notifies purchase and equip", function()
    T.reset()
    ready()
    local item = piece("watch_hat", "hats", 15)
    T.equal(item.ok, true)
    T.fake("VISE::_WARDROBE_HAS_ITEM", "b", true)
    T.clear_events()
    T.wait(1000)
    local bought = T.events("vise.wardrobe_shop.purchased")
    local saw = false
    for _, event in bought do
        if event.payload.id == "watch_hat" and event.payload.pay_with == "game" then
            saw = true
        end
    end
    T.equal(saw, true)
    local equipped = T.events("vise.wardrobe_shop.equipped")
    local wore = false
    for _, event in equipped do
        if event.payload.id == "watch_hat" then
            wore = true
        end
    end
    T.equal(wore, true)
end)

T.test("unload drops preloads and ends the store redirect", function()
    T.reset()
    ready()
    local item = piece("cleanup_glove", "Cleanup Gloves", nil)
    T.equal(item.ok, true)
    T.equal(item.detail.preload, true)
    local removed = T.reload("pack")
    T.equal(removed, 1)

    local preloads = T.calls("VISE::_ITEM_INFO_PRELOAD", "u64,u64")
    local dropped = false
    for _, call in preloads do
        if call[1] == item.detail.hash and call[2] == 0 then
            dropped = true
        end
    end
    T.equal(dropped, true)

    local sections = T.calls("VISE::_STORE_OPEN_SECTION", "u64,u64")
    local ended = false
    for _, call in sections do
        if call[1] == 0 and call[2] == 0 then
            ended = true
        end
    end
    T.equal(ended, true)
end)
