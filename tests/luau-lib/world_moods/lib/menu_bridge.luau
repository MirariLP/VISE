-- Test stand-in: the real bridge, with clicks sent by the tests instead of the menu's file.
local Real = require("menu_bridge_real")
local Wrapped = setmetatable({}, { __index = Real })
function Wrapped.new()
    local bridge = Real.new()
    local seq, clicks = 0, {}
    vise.events.on("test:click", function(c) table.insert(clicks, c) end)
    vise.events.on("test:dump", function() for _, item in ipairs(bridge._menus[1]._items) do vise.log("ROW " .. item.id .. "=" .. tostring(item.value)) end end)
    function bridge.poll(self)
        local c = table.remove(clicks, 1)
        if c then
            seq += 1
            self:dispatch_command_json(string.format('{"session":"s","seq":%d,"menu_id":"world_moods","item_id":"%s","type":"%s","value":%s}',
                seq, c.id, c.kind or "toggle", if c.on == false then "false" else "true"))
        end
    end
    return bridge
end
return Wrapped
