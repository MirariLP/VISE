-- World Moods (offline Story Mode).
-- One press sets the time, weather, traffic, crowds and clock speed together.
-- Open it from the VISE menu (Insert): Extensions & Custom Menus > World Moods.
--
-- The last mood is remembered. After a restart its weather, traffic, crowds and
-- clock speed come back, but the time of day is left alone.
-- Everything goes back to normal during missions, and returns afterwards.
--
-- Change the numbers below to taste, or copy a block to add a mood.
--   hour, minute   time of day it jumps to
--   weather        names to try, best first
--   traffic        1.0 = your normal traffic (0 to 3)
--   people         1.0 = your normal crowds (0 to 3)
--   clock          1.0 = normal speed, 0.25 = time passes four times slower

local MenuBridge = require("menu_bridge")

local MOODS = {
    {
        id = "rainy_night",
        name = "Rainy night drive",
        about = "11:30 PM, rain, light traffic, few people. The night lasts four times longer.",
        hour = 23, minute = 30,
        weather = { "rain", "thunder", "drizzle" },
        traffic = 0.6, people = 0.4, clock = 0.25,
    },
    {
        id = "busy_friday",
        name = "Busy Friday evening",
        about = "7:00 PM, clear sky, busy roads and full sidewalks. The heaviest mood for your PC.",
        hour = 19, minute = 0,
        weather = { "sunny", "clear", "highpressure" },
        traffic = 1.5, people = 1.5, clock = 0.5,
    },
    {
        id = "quiet_sunrise",
        name = "Quiet sunrise",
        about = "6:15 AM, light mist, almost empty streets. The sunrise lasts twice as long.",
        hour = 6, minute = 15,
        weather = { "misty", "fog", "clouds" },
        traffic = 0.35, people = 0.4, clock = 0.5,
    },
}

local BLEND_S = 6 -- seconds for the weather to change
local CHECK_S = 5 -- how often to make sure the weather is still the mood's

local by_id = {}
for _, mood in ipairs(MOODS) do
    by_id[mood.id] = mood
end

local mood = nil -- the mood that is on
local running = false -- false while a mission has the world to itself
local settled = 0 -- seconds in control since the game loaded
local normal_ms = nil -- the game's own clock speed
local sky = nil -- weather change in progress
local held = nil -- weather this mood is holding
local since_check, since_mission_check, since_poll = 0, 1, 0
local in_mission = false
local banner, banner_until, clock = "", 0, 0
local page = nil

local function say(text)
    banner, banner_until = text, clock + 6
    vise.log("world_moods: " .. text)
end

-- Call a game function; returns nil when it fails.
local function try(name, sig, ...)
    local r = { pcall(vise.native.call, name, sig, ...) }
    if not r[1] then
        return nil
    end
    return table.unpack(r, 2)
end

local function in_control()
    local ped = try("PLAYER::PLAYER_PED_ID", "->h")
    return ped ~= nil
        and vise.native.handle_valid(ped)
        and try("STREAMING::IS_PLAYER_SWITCH_IN_PROGRESS", "->b") ~= true
end

-- Weather ---------------------------------------------------------------------

local function sky_now()
    return try("MISC::GET_PREV_WEATHER_TYPE_HASH_NAME", "->u32"),
        try("MISC::GET_NEXT_WEATHER_TYPE_HASH_NAME", "->u32")
end

local function set_sky(from, to, amount)
    try("MISC::SET_CURR_WEATHER_STATE", "u32,u32,f32,b->", from, to, amount, true)
end

local function change_sky(m)
    local from = sky_now()
    held = nil
    sky = { names = m.weather, index = 1, from = from, amount = 0, checked = false }
end

local function update_sky(step)
    local name = sky.names[sky.index]
    if not name then
        sky = nil
        say("The weather could not be changed")
        return
    end
    local target = vise.joaat(name)
    local from = sky.from
    if not from or from == 0 then
        from = target
    end
    -- The game ignores a weather it does not have, so look before going on.
    if sky.amount > 0 and not sky.checked then
        local prev, nxt = sky_now()
        if prev ~= target and nxt ~= target then
            vise.log("world_moods: this game has no weather called " .. name)
            sky.index += 1
            sky.amount = 0
            return
        end
        sky.checked = true
    end
    sky.amount = math.min(sky.amount + step / BLEND_S, 1)
    if sky.amount < 1 then
        set_sky(from, target, sky.amount)
    else
        set_sky(target, target, 0)
        held = target
        sky, since_check = nil, 0
        vise.log("world_moods: weather is now " .. name)
    end
end

local function keep_sky()
    local prev, nxt = sky_now()
    if prev and prev ~= held and nxt ~= held then
        set_sky(held, held, 0)
    end
end

-- Traffic and crowds (the game forgets these every frame) ------------------------

local function traffic_cap(value)
    try("VEHICLE::_SET_VEHICLE_DENSITY_MULTIPLIER_CAP", "f32->", value)
end

local function keep_streets(m)
    local cars, people = m.traffic, m.people
    if cars ~= 1 then
        try("VEHICLE::SET_VEHICLE_DENSITY_MULTIPLIER_THIS_FRAME", "f32->", cars)
        try("VEHICLE::SET_RANDOM_VEHICLE_DENSITY_MULTIPLIER_THIS_FRAME", "f32->", cars)
        try("VEHICLE::_SET_VEHICLE_DENSITY_MULTIPLIER_ON_ROADS_THIS_FRAME", "f32->", cars)
        -- parked cars stay as they are
        try("VEHICLE::SET_PARKED_VEHICLE_DENSITY_MULTIPLIER_THIS_FRAME", "f32->", 1)
    end
    if people ~= 1 then
        try("PED::SET_PED_DENSITY_MULTIPLIER_THIS_FRAME", "f32->", people)
        if people < 1 then
            -- these two can only thin a crowd out
            try("PED::SET_SCENARIO_PED_DENSITY_MULTIPLIER_THIS_FRAME", "f32->", people)
            try("PED::_SET_WANDERING_PED_DENSITY_MULTIPLIER_THIS_FRAME", "f32->", people)
        end
    end
end

-- Clock -------------------------------------------------------------------------

local function set_clock_speed(speed)
    if not normal_ms then
        local ms = try("CLOCK::GET_MILLISECONDS_PER_GAME_MINUTE", "->i32")
        if not ms or ms < 1 or ms > 600000 then
            return
        end
        normal_ms = ms
    end
    local ms = math.clamp(math.round(normal_ms / speed), 1, 600000)
    try("CLOCK::_SET_MILLISECONDS_PER_GAME_MINUTE", "i32->", ms)
end

-- Turning moods on and off --------------------------------------------------------

local function world_to_normal()
    if not running then
        return
    end
    running = false
    sky, held = nil, nil
    try("MISC::_SET_WEATHER_TYPE_FROZEN", "b->", false)
    traffic_cap(1)
    if normal_ms then
        try("CLOCK::_SET_MILLISECONDS_PER_GAME_MINUTE", "i32->", normal_ms)
    end
end

local function world_to_mood(m, set_time)
    running = true
    if set_time then
        try("CLOCK::SET_CLOCK_TIME", "i32,i32,i32,b->", m.hour, m.minute, 0, false)
    end
    traffic_cap(math.max(1, m.traffic))
    set_clock_speed(m.clock)
    change_sky(m)
end

local function show_choice()
    for _, m in ipairs(MOODS) do
        page:set_toggle(m.id, mood == m)
    end
end

local remembered = by_id[vise.storage.get("mood")] -- waits until the game has settled
local pending = nil -- menu choice, carried out on the next tick

local function carry_out(choice)
    if choice.off then
        world_to_normal()
        mood, remembered = nil, nil
        vise.storage.set("mood", "none")
        say("World back to normal")
    elseif not in_control() then
        say("Wait until you can move, then try again")
    elseif in_mission then
        say("Finish or leave the mission first")
    else
        mood, remembered = choice.mood, nil
        vise.storage.set("mood", mood.id)
        world_to_mood(mood, true)
        say(mood.name)
    end
    show_choice()
end

local bridge = MenuBridge.new()
page = bridge:add_menu("world_moods", "World Moods",
    "One press sets the time, weather, traffic, crowds and clock speed. Your last mood is remembered.")
for _, m in ipairs(MOODS) do
    page:add_toggle(m.id, m.name, m.about, false, function(on)
        pending = if on then { mood = m } else { off = true }
    end)
end
page:add_action("normal", "Back to normal", "Gives the time, weather, traffic and crowds back to the game.", function()
    pending = { off = true }
end)

local synced = false

vise.on_tick(function(dt)
    if not vise.native.available() then
        return
    end
    local step = math.clamp(dt, 0, 0.25)
    clock += step

    since_mission_check += step
    if since_mission_check >= 0.5 then
        since_mission_check = 0
        in_mission = try("VISE::_IS_MISSION_ACTIVE", "->b") == true
        if not in_control() then
            settled = 0
        end
    end
    settled += step

    since_poll += step
    if since_poll >= 0.1 then
        since_poll = 0
        bridge:poll()
    end
    if pending then
        local choice = pending
        pending = nil
        carry_out(choice)
    end
    if not synced or bridge:is_dirty() then
        synced = true
        bridge:sync(true)
    end

    -- Bring the last mood back once the game has settled.
    if remembered and settled >= 5 and not in_mission then
        mood, remembered = remembered, nil
        show_choice()
        world_to_mood(mood, false)
        say(mood.name .. " (remembered)")
    end

    if not mood then
        return
    end
    if in_mission then
        if running then
            world_to_normal()
            vise.log("world_moods: paused for a mission")
        end
        return
    end
    if not running then
        if settled < 5 then
            return
        end
        world_to_mood(mood, false)
        vise.log("world_moods: mission over, mood is back")
    end

    keep_streets(mood)
    if sky then
        update_sky(step)
    elseif held then
        since_check += step
        if since_check >= CHECK_S then
            since_check = 0
            keep_sky()
        end
    end
end)

vise.on_unload(function()
    world_to_normal()
end)

if vise.ui.available() then
    vise.ui.on_hud(function()
        if clock < banner_until then
            vise.ui.draw_text(40, 70, banner, 1, 1, 1, 1)
        end
    end)
end

vise.log("world_moods: loaded. VISE menu > Extensions & Custom Menus > World Moods")
