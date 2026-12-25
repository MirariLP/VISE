--!strict
local T = require("vise_test")
local Draw = require("ui_kit_draw")

T.test("ui_kit_draw screen dimensions, frame lifecycle, and draw primitives", function()
    Draw.set_screen(1920, 1080)
    T.equal(Draw.width(), 1920)
    T.equal(Draw.height(), 1080)
    T.equal(type(Draw.full()), "boolean")

    Draw.begin_frame(0.016)
    Draw.set_alpha(0.75)
    Draw.rect(10, 20, 100, 40)
    Draw.round_rect(10, 70, 100, 40, 6)
    Draw.line(0, 0, 100, 100, 2)
    Draw.frame(5, 5, 50, 50, 1)
    Draw.end_frame()
    T.equal(type(Draw.backend()), "string")
end)

T.test("ui_kit_draw supplemental Unicode/CJK glyph atlas, wrapping, and truncation", function()
    local EXTRA = "0x000000000000CAFE"
    local need_calls: { string } = {}
    local atlas_polls = 0

    Draw.use("record")
    Draw.set_screen(1920, 1080)
    Draw.hooks.need_text = function(text: string)
        table.insert(need_calls, text)
        return true
    end
    Draw.hooks.glyph_atlas = function()
        atlas_polls += 1
        if atlas_polls == 1 then
            return nil, "building"
        end
        return {
            key = EXTRA,
            name = "vise_ui_kit_glyph_atlas",
            hash = 98765,
            width = 2048,
            height = 128,
            fonts = {
                {
                    face = "plain",
                    size = 36,
                    line = 44,
                    ascent = 35,
                    descent = 9,
                    pad = 2,
                    cap_top = 8,
                    cap = 26,
                    -- 你(0x4F60) 好(0x597D) 世(0x4E16) 界(0x754C) 안(0xC548) 녕(0xB155)
                    glyphs = {
                        0x4F60, 0, 0, 40, 48, 0, 36,
                        0x597D, 41, 0, 40, 48, 0, 36,
                        0x4E16, 82, 0, 40, 48, 0, 36,
                        0x754C, 123, 0, 40, 48, 0, 36,
                        0xC548, 164, 0, 40, 48, 0, 36,
                        0xB155, 205, 0, 40, 48, 0, 36,
                    },
                },
            },
            shapes = {},
            icons = {},
        }
    end

    -- ASCII is immediately ready; CJK is not ready until the supplemental atlas arrives.
    T.equal(Draw.text_ready("Hello"), true)
    T.equal(Draw.text_ready("你好世界"), false)
    T.equal(Draw.need_text("你好世界안녕"), false)
    T.equal(#need_calls >= 1, true)

    -- First frame starts building ("building"); next frame (>0.05s) loads the atlas.
    Draw.begin_frame(0.1)
    T.equal(atlas_polls, 1)
    T.equal(Draw.text_ready("你好世界"), false)

    Draw.begin_frame(0.1)
    T.equal(atlas_polls, 2)
    T.equal(Draw.text_ready("你好世界안녕"), true)
    T.equal(Draw.text_ready(), true)

    -- Drawing mixed Latin + Chinese + Korean emits glyphs from the supplemental atlas.
    local w, h = Draw.text("A你好안녕", 10, 20, { size = 36 })
    T.equal(w > 140 and h > 30, true)
    local extra_count = 0
    for _, piece in ipairs(Draw.state.record) do
        if piece[10] == EXTRA and piece[11] == 98765 then
            extra_count += 1
        end
    end
    T.equal(extra_count, 4)

    -- Space-less CJK paragraph wraps cleanly across multiple lines when exceeding wrap width.
    local _, wrap_h = Draw.text("你好世界你好世界", 10, 20, { size = 36, wrap = 100, measure = true })
    local single_h = Draw.line_height(36)
    T.equal(wrap_h >= single_h * 3, true)

    -- max_width cuts CJK text with ellipsis.
    Draw.begin_frame(0.1)
    Draw.text("你好世界", 10, 20, { size = 36, max_width = 90 })
    T.equal(#Draw.state.record >= 2 and #Draw.state.record < 4, true)

    -- Non-BMP codepoints (e.g. emoji U+1F697) are skipped rather than stalling text_ready().
    local calls_before_emoji = #need_calls
    local emoji = "\240\159\154\151"
    T.equal(Draw.text_ready("你好" .. emoji), true)
    T.equal(Draw.need_text("你好" .. emoji), true)
    T.equal(#need_calls, calls_before_emoji)

    -- A cross-script atlas revision event refreshes a cached atlas key so a
    -- second script rebuilding the shared glyph atlas does not leave this
    -- script drawing from a released texture key.
    local EXTRA2 = "0x000000000000BEEF"
    Draw.hooks.glyph_atlas = function()
        atlas_polls += 1
        return {
            key = EXTRA2,
            name = "vise_ui_kit_glyph_atlas",
            hash = 98766,
            width = 2048,
            height = 128,
            fonts = {
                {
                    face = "plain",
                    size = 36,
                    line = 44,
                    ascent = 35,
                    descent = 9,
                    pad = 2,
                    cap_top = 8,
                    cap = 26,
                    glyphs = {
                        0x4F60, 0, 0, 40, 48, 0, 36,
                        0x597D, 41, 0, 40, 48, 0, 36,
                    },
                },
            },
            shapes = {},
            icons = {},
        }
    end
    if vise ~= nil and vise.events ~= nil and vise.events.emit ~= nil then
        local polls_before_sync = atlas_polls
        vise.events.emit("vise.ui_kit.glyph_atlas", { key = EXTRA2 })
        Draw.begin_frame(0.016)
        T.equal(atlas_polls, polls_before_sync + 1)
        Draw.text("你好", 10, 20, { size = 36 })
        local rev2_count = 0
        for _, piece in ipairs(Draw.state.record) do
            if piece[10] == EXTRA2 and piece[11] == 98766 then
                rev2_count += 1
            end
        end
        T.equal(rev2_count, 2)
    end

    Draw.hooks.need_text = nil
    Draw.hooks.glyph_atlas = nil
    Draw.use(nil)
end)
