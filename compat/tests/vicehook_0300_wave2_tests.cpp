#include <vise/compat/vicehook_host.hpp>
#include <vise/compat/vicehook_v030.h>
#include <vise/entity_pools.hpp>
#include <vise/vehicle_handling_natives.hpp>
#include <vise_natives.hpp>

#include "../vicehook/src/vicehook_raster.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <map>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace {

#define CHECK(expr)                                                                              \
    do {                                                                                         \
        if (!(expr)) {                                                                           \
            std::fprintf(stderr, "vicehook_0300_wave2_tests:%d: FAILED: %s\n", __LINE__, #expr); \
            return 1;                                                                            \
        }                                                                                        \
    } while (false)

using vise::core::NativeCallContext;

uint32_t f32_bits(float v) noexcept
{
    uint32_t b = 0u;
    std::memcpy(&b, &v, sizeof(b));
    return b;
}

float bits_f32(uint32_t b) noexcept
{
    float v = 0.0f;
    std::memcpy(&v, &b, sizeof(v));
    return v;
}

struct MockEntity {
    uint64_t a = 0u;
    uint64_t b = 0u;
    uint32_t script_thread = 0u;
};

struct Wave2Probe {
    vise::core::NativeRegistry natives;
    bool allow_off_thread_pools = false;
    DWORD script_tid = 0u;

    std::array<int, 3> pool_caps{600, 700, 2000};
    std::array<std::vector<MockEntity>, 3> pool_entities;
    std::array<std::vector<Entity>, 3> last_snapshots;
    uint32_t current_thread_id = 42u;
    std::unordered_map<uint32_t, uint32_t> thread_script_hashes{
        {42u, 0x11223344u},
        {77u, 0xAABBCCDDu},
        {99u, 0u}, // dead script thread still owning an entity
    };

    // Per-vehicle handling fields: key = (veh.a << 32) | field_hash
    static constexpr uint32_t kTopSpeedHash = 0xF4AD9F47u; // fInitialDriveMaxFlatVel
    static constexpr uint32_t kGravityHash = 0xA32079A6u;  // fGravity
    std::unordered_map<uint64_t, float> stock_handling;
    std::unordered_map<uint64_t, float> live_handling;
    std::vector<uint64_t> reset_calls;

    // HUD ABI 1.10 draw capture
    int grad_calls = 0;
    int grad_last_dir = -1;
    int clip_push_calls = 0;
    int clip_pop_calls = 0;
    int text_calls = 0;

    bool script_ok = false;
    bool handling_script_ok = false;

    static uint64_t vh_key(uint64_t veh_a, uint32_t field) noexcept
    {
        return (veh_a << 32u) | static_cast<uint64_t>(field);
    }
};

Wave2Probe* g_probe = nullptr;

uint32_t count_pe_exports(HMODULE mod) noexcept
{
    if (!mod)
        return 0u;
    const auto* base = reinterpret_cast<const uint8_t*>(mod);
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE)
        return 0u;
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE)
        return 0u;
    const auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
    if (dir.VirtualAddress == 0u || dir.Size == 0u)
        return 0u;
    const auto* exp = reinterpret_cast<const IMAGE_EXPORT_DIRECTORY*>(base + dir.VirtualAddress);
    return exp->NumberOfNames;
}

int test_raster_gradient_and_clip()
{
    using Cmd = vise::compat::CompatOverlayState::DrawCommand;
    using Kind = vise::compat::CompatOverlayState::CommandKind;

    // 1. Vertical gradient: top red -> bottom blue
    {
        Cmd g{};
        g.kind = Kind::gradient;
        g.x = 0.0f; g.y = 0.0f; g.w = 1.0f; g.h = 1.0f;
        g.rgba = 0xFF0000FFu;
        g.rgba_secondary = 0x0000FFFFu;
        g.gradient_across = 0;
        std::vector<uint8_t> rgba;
        CHECK(vise::compat::ViceHookRaster::paint_once({g}, 64u, 64u, rgba));
        const size_t top = (1u * 64u + 32u) * 4u;
        const size_t bot = (62u * 64u + 32u) * 4u;
        CHECK(rgba[top + 0] > 220u && rgba[top + 2] < 35u && rgba[top + 3] > 245u);
        CHECK(rgba[bot + 0] < 35u && rgba[bot + 2] > 220u && rgba[bot + 3] > 245u);
    }

    // 2. Horizontal gradient (across = 1) with rounded corners & inside outline
    {
        Cmd g{};
        g.kind = Kind::gradient;
        g.x = 0.0f; g.y = 0.0f; g.w = 1.0f; g.h = 1.0f;
        g.rgba = 0x00FF00FFu;
        g.rgba_secondary = 0xFFFFFFFFu;
        g.gradient_across = 1;
        g.corner_radius = 0.25f;
        g.stroke_width = 0.125f; // 8 px border on 64 px height
        std::vector<uint8_t> rgba;
        CHECK(vise::compat::ViceHookRaster::paint_once({g}, 64u, 64u, rgba));
        // Outer corner (0, 0) must be transparent because of corner_radius
        CHECK(rgba[3] < 20u);
        // Center (32, 32) must be transparent because line > 0 draws only the outline
        const size_t center = (32u * 64u + 32u) * 4u;
        CHECK(rgba[center + 3] < 10u);
        // Left border (3, 32) is green; right border (60, 32) is white
        const size_t left = (32u * 64u + 3u) * 4u;
        const size_t right = (32u * 64u + 60u) * 4u;
        CHECK(rgba[left + 1] > 220u && rgba[left + 0] < 50u && rgba[left + 3] > 240u);
        CHECK(rgba[right + 0] > 220u && rgba[right + 1] > 220u && rgba[right + 2] > 220u && rgba[right + 3] > 240u);
    }

    // 3. Clipping + nested clip intersection + clipEnd closing inner mask + stray clipEnd safety
    {
        // Outer mask covering entire frame (alpha = 255), stray clipEnd should NOT pop outer mask;
        // then clipBegin [0.25..0.75], inner clipBegin [0.50..1.00] -> intersection [0.50..0.75],
        // inner mask (alpha = 0) opened inside inner clip -> clipEnd closes BOTH inner mask and inner clip!
        Cmd mask_on{};
        mask_on.kind = Kind::mask_begin;
        mask_on.mask_w = 2u; mask_on.mask_h = 2u;
        mask_on.mask = {255u, 255u, 255u, 255u};

        Cmd stray_end{};
        stray_end.kind = Kind::clip_end;

        Cmd clip1{};
        clip1.kind = Kind::clip_begin;
        clip1.x = 0.25f; clip1.y = 0.0f; clip1.w = 0.50f; clip1.h = 1.0f;

        Cmd clip2{};
        clip2.kind = Kind::clip_begin;
        clip2.x = 0.50f; clip2.y = 0.0f; clip2.w = 0.50f; clip2.h = 1.0f;

        // Red rect fills whole screen; inside intersection [0.50..0.75] (x in [32..48])
        Cmd red{};
        red.kind = Kind::rect;
        red.x = 0.0f; red.y = 0.0f; red.w = 1.0f; red.h = 1.0f;
        red.rgba = 0xFF0000FFu;

        // Open an opaque-0 mask inside clip2, then close clip2 via clipEnd (must also pop mask_zero!)
        Cmd mask_zero{};
        mask_zero.kind = Kind::mask_begin;
        mask_zero.mask_w = 2u; mask_zero.mask_h = 2u;
        mask_zero.mask = {0u, 0u, 0u, 0u};

        Cmd end_clip2{};
        end_clip2.kind = Kind::clip_end;

        // Blue rect in [0.25..0.50] (x in [16..32]): should draw because clip1 is still active and mask_zero was closed!
        Cmd blue{};
        blue.kind = Kind::rect;
        blue.x = 0.0f; blue.y = 0.0f; blue.w = 0.50f; blue.h = 1.0f;
        blue.rgba = 0x0000FFFFu;

        // Additive light inside clip1 must draw nothing per ViceHook spec
        auto add_px = std::make_shared<vise::compat::CompatOverlayState::Pixels>();
        add_px->w = 2; add_px->h = 2; add_px->x0 = 0; add_px->y0 = 0; add_px->x1 = 1; add_px->y1 = 1;
        add_px->px = {0xFF00FF00u, 0xFF00FF00u, 0xFF00FF00u, 0xFF00FF00u}; // green premul BGRA
        Cmd add_cmd{};
        add_cmd.kind = Kind::image_additive;
        add_cmd.x = 0.25f; add_cmd.y = 0.0f; add_cmd.w = 0.25f; add_cmd.h = 1.0f;
        add_cmd.rgba = 0xFFFFFF80u;
        add_cmd.pixels = add_px;

        // Leave clip1 and mask_on intentionally unclosed to verify clean end-of-frame unwinding!
        std::vector<uint8_t> rgba;
        CHECK(vise::compat::ViceHookRaster::paint_once(
            {mask_on, stray_end, clip1, clip2, red, mask_zero, end_clip2, blue, add_cmd}, 64u, 32u, rgba));

        // x=8 (outside clip1): transparent
        CHECK(rgba[(16u * 64u + 8u) * 4u + 3] == 0u);
        // x=24 (inside clip1, left of clip2): pure blue, green channel stays 0 (additive suppressed inside clip!)
        const size_t p_blue = (16u * 64u + 24u) * 4u;
        CHECK(rgba[p_blue + 0] < 10u && rgba[p_blue + 1] < 10u && rgba[p_blue + 2] > 240u && rgba[p_blue + 3] > 240u);
        // x=40 (inside intersection of clip1 & clip2): pure red
        const size_t p_red = (16u * 64u + 40u) * 4u;
        CHECK(rgba[p_red + 0] > 240u && rgba[p_red + 2] < 10u && rgba[p_red + 3] > 240u);
        // x=56 (right of clip1): transparent
        CHECK(rgba[(16u * 64u + 56u) * 4u + 3] == 0u);
    }

    return 0;
}

int test_raster_styled_text()
{
    using Cmd = vise::compat::CompatOverlayState::DrawCommand;
    using Kind = vise::compat::CompatOverlayState::CommandKind;

    // Gradient fill (top red -> bottom blue) + green outline + offset blurred dark shadow
    vise::compat::ViceHookTextStyle st{};
    st.font = 1; // Impact (thick glyphs make pixel checks super clean)
    st.text_size = 0.45f;
    st.rgba = 0xFF0000FFu;
    st.rgba_bottom = 0x0000FFFFu;
    st.outline = 0.04f;
    st.outline_rgba = 0x00FF00FFu;
    st.shadow_x = 0.06f;
    st.shadow_y = 0.06f;
    st.shadow_blur = 0.03f;
    st.shadow_rgba = 0x000000FFu;
    st.align = 1; // center
    const int sid = vise::compat::vicehook_create_text_style(st);
    CHECK(sid >= 0);

    Cmd cmd{};
    cmd.kind = Kind::text_styled;
    cmd.text = "HI";
    cmd.x = 0.0f; cmd.y = 0.15f; cmd.w = 1.0f; cmd.h = 0.70f;
    cmd.text_style_id = sid;
    cmd.rgba = st.rgba;
    cmd.size_or_opacity = st.text_size;
    cmd.text_scale = 1.0f;

    std::vector<uint8_t> rgba;
    CHECK(vise::compat::ViceHookRaster::paint_once({cmd}, 256u, 128u, rgba));

    int red_top = 0, blue_bot = 0, green_outline = 0, dark_shadow = 0;
    for (uint32_t y = 0; y < 128u; ++y) {
        for (uint32_t x = 0; x < 256u; ++x) {
            const size_t i = (static_cast<size_t>(y) * 256u + x) * 4u;
            const uint8_t r = rgba[i + 0], g = rgba[i + 1], b = rgba[i + 2], a = rgba[i + 3];
            if (a < 32u)
                continue;
            if (y < 60u && r > 180u && b < 100u && g < 80u)
                ++red_top;
            if (y > 55u && b > 180u && r < 100u && g < 80u)
                ++blue_bot;
            if (g > 180u && r < 80u && b < 80u)
                ++green_outline;
            if (r < 30u && g < 30u && b < 30u && a >= 40u)
                ++dark_shadow;
        }
    }
    CHECK(red_top > 30);
    CHECK(blue_bot > 30);
    CHECK(green_outline > 50);
    CHECK(dark_shadow > 50);

    // Verify VH_TEXT_SHRINK keeps long text within a small box vertically
    vise::compat::ViceHookTextStyle shrink_st{};
    shrink_st.font = 0;
    shrink_st.text_size = 0.50f;
    shrink_st.rgba = 0xFFFFFFFFu;
    shrink_st.fit = VH_TEXT_SHRINK;
    shrink_st.line_spacing = 1.1f;
    shrink_st.tracking = 0.05f;
    shrink_st.no_kerning = 1;
    const int shrink_id = vise::compat::vicehook_create_text_style(shrink_st);
    CHECK(shrink_id >= 0);

    Cmd shrink_cmd{};
    shrink_cmd.kind = Kind::text_styled;
    shrink_cmd.text = "Shrink this multi word sentence inside the tight target box";
    shrink_cmd.x = 0.05f; shrink_cmd.y = 0.10f; shrink_cmd.w = 0.50f; shrink_cmd.h = 0.30f;
    shrink_cmd.text_style_id = shrink_id;
    shrink_cmd.rgba = 0xFFFFFFFFu;
    shrink_cmd.size_or_opacity = 0.50f;
    shrink_cmd.text_scale = 1.0f;
    std::vector<uint8_t> shrink_rgba;
    CHECK(vise::compat::ViceHookRaster::paint_once({shrink_cmd}, 256u, 128u, shrink_rgba));
    int lit_inside = 0, lit_below = 0;
    for (uint32_t y = 0; y < 128u; ++y) {
        for (uint32_t x = 0; x < 256u; ++x) {
            const uint8_t a = shrink_rgba[(static_cast<size_t>(y) * 256u + x) * 4u + 3];
            if (a > 64u) {
                if (y <= 60u)
                    ++lit_inside;
                else if (y > 80u)
                    ++lit_below;
            }
        }
    }
    CHECK(lit_inside > 40);
    CHECK(lit_below == 0);
    return 0;
}

void script_wave2_main()
{
    auto& p = *g_probe;
    p.script_tid = GetCurrentThreadId();
    bool ok = true;

    // 1. poolCapacity on script thread
    int used = -1, max = -1;
    ok = ok && !poolCapacity(VH_WORLD_PICKUPS, &used, &max) && used == 0 && max == 0;
    ok = ok && !poolCapacity(-1, &used, &max);
    ok = ok && poolCapacity(VH_WORLD_PEDS, &used, &max) && used == 3 && max == 600;
    ok = ok && poolCapacity(VH_WORLD_VEHICLES, &used, &max) && used == 2 && max == 700;
    ok = ok && poolCapacity(VH_WORLD_OBJECTS, nullptr, &max) && max == 2000;
    ok = ok && poolCapacity(VH_WORLD_OBJECTS, &used, nullptr) && used == 2;

    // 2. worldGetAll upgraded to VISE::_POOL_SNAPSHOT*
    ok = ok && worldGetAll(VH_WORLD_PICKUPS, nullptr, 0) == -1;
    ok = ok && worldGetAll(VH_WORLD_PEDS, nullptr, -1) == -1;
    ok = ok && worldGetAll(VH_WORLD_PEDS, nullptr, 1) == -1;
    ok = ok && worldGetAll(VH_WORLD_PEDS, nullptr, 0) == 3;
    Entity buf[4]{};
    ok = ok && worldGetAll(VH_WORLD_PEDS, buf, 2) == 3 && buf[0].a == 0x101u && buf[1].a == 0x102u && buf[2].a == 0u;
    ok = ok && worldGetAll(VH_WORLD_VEHICLES, buf, 4) == 2 && buf[0].a == 0x201u && buf[1].a == 0x202u;

    // 3. scriptSpawnCount & scriptSpawnCounts
    int cnt = -1, lim = -1;
    ok = ok && !scriptSpawnCount(VH_WORLD_PICKUPS, &cnt, &lim) && cnt == 0 && lim == 0;
    ok = ok && scriptSpawnCount(VH_WORLD_PEDS, &cnt, &lim) && cnt == 2 && lim == 120;
    ok = ok && scriptSpawnCount(VH_WORLD_VEHICLES, &cnt, &lim) && cnt == 1 && lim == 98;
    ok = ok && scriptSpawnCount(VH_WORLD_OBJECTS, &cnt, &lim) && cnt == 1 && lim == 0;
    ok = ok && scriptSpawnCount(VH_WORLD_PEDS, nullptr, &lim) && lim == 120;

    ok = ok && scriptSpawnCounts(nullptr, -1) == -1;
    ok = ok && scriptSpawnCounts(nullptr, 1) == -1;
    ok = ok && scriptSpawnCounts(nullptr, 0) == 3; // threads 42, 77, 99
    VhScriptSpawns rows[4]{};
    ok = ok && scriptSpawnCounts(rows, 2) == 3;
    ok = ok && rows[0].thread == 42u && rows[0].script == 0x11223344u &&
         rows[0].vehicles == 1 && rows[0].peds == 2 && rows[0].objects == 1;
    ok = ok && rows[1].thread == 77u && rows[1].script == 0xAABBCCDDu &&
         rows[1].vehicles == 1 && rows[1].peds == 0 && rows[1].objects == 0;
    ok = ok && scriptSpawnCounts(rows, 4) == 3;
    ok = ok && rows[2].thread == 99u && rows[2].script == 0u &&
         rows[2].vehicles == 0 && rows[2].peds == 0 && rows[2].objects == 1;

    // 4. vehicleHandlingGet / Set / Reset
    const Vehicle v1{0x5001u, 1u};
    const Vehicle v2{0x5002u, 1u};
    const Vehicle null_veh{0u, 0u};
    float val = -1.0f;
    ok = ok && !vehicleHandlingGet(v1, VH_HANDLING_TOP_SPEED, nullptr);
    ok = ok && !vehicleHandlingGet(null_veh, VH_HANDLING_TOP_SPEED, &val) && val == 0.0f;
    ok = ok && !vehicleHandlingGet(v1, 0u, &val);
    // Unmapped upstream fields honestly return FALSE (zero faking!)
    ok = ok && !vehicleHandlingGet(v1, VH_HANDLING_MASS, &val) && val == 0.0f;
    ok = ok && !vehicleHandlingSet(v1, VH_HANDLING_MASS, 2000.0f);
    ok = ok && !vehicleHandlingGet(v1, VH_HANDLING_GRIP, &val);
    ok = ok && !vehicleHandlingSet(v1, VH_HANDLING_BRAKE_BIAS, 0.5f);
    // Mapped VH_HANDLING_TOP_SPEED -> fInitialDriveMaxFlatVel round-trip
    ok = ok && vehicleHandlingGet(v1, VH_HANDLING_TOP_SPEED, &val) && std::fabs(val - 74.35f) < 1e-3f;
    ok = ok && !vehicleHandlingSet(v1, VH_HANDLING_TOP_SPEED, std::numeric_limits<float>::quiet_NaN());
    ok = ok && !vehicleHandlingSet(v1, VH_HANDLING_TOP_SPEED, 500.0f); // out of [0.1, 300]
    ok = ok && vehicleHandlingSet(v1, VH_HANDLING_TOP_SPEED, 110.0f);
    ok = ok && vehicleHandlingGet(v1, VH_HANDLING_TOP_SPEED, &val) && std::fabs(val - 110.0f) < 1e-3f;
    // Direct VISE verified field hash passthrough (fGravity)
    ok = ok && vehicleHandlingGet(v1, Wave2Probe::kGravityHash, &val) && std::fabs(val - 9.8f) < 1e-3f;
    ok = ok && vehicleHandlingSet(v1, Wave2Probe::kGravityHash, 4.5f);
    ok = ok && vehicleHandlingGet(v1, Wave2Probe::kGravityHash, &val) && std::fabs(val - 4.5f) < 1e-3f;
    // Single vehicle reset restores stock
    vehicleHandlingReset(v1);
    ok = ok && vehicleHandlingGet(v1, VH_HANDLING_TOP_SPEED, &val) && std::fabs(val - 74.35f) < 1e-3f;
    ok = ok && vehicleHandlingGet(v1, Wave2Probe::kGravityHash, &val) && std::fabs(val - 9.8f) < 1e-3f;
    // Null vehicle reset restores every tracked vehicle
    ok = ok && vehicleHandlingSet(v1, VH_HANDLING_TOP_SPEED, 90.0f);
    ok = ok && vehicleHandlingSet(v2, VH_HANDLING_TOP_SPEED, 95.0f);
    vehicleHandlingReset(null_veh);
    ok = ok && vehicleHandlingGet(v1, VH_HANDLING_TOP_SPEED, &val) && std::fabs(val - 74.35f) < 1e-3f;
    ok = ok && vehicleHandlingGet(v2, VH_HANDLING_TOP_SPEED, &val) && std::fabs(val - 60.0f) < 1e-3f;

    // 5. Layer recording with drawGradient + clipBegin/End + drawTextStyled
    VhTextStyle ts{};
    ts.size = sizeof(ts);
    ts.textSize = 0.03f;
    ts.rgba = 0xFFFFFFFFu;
    const int style_id = textStyleCreate(&ts);
    ok = ok && style_id >= 0;
    const int layer = layerBegin(0);
    ok = ok && layer > 0;
    clipBegin(0.1f, 0.1f, 0.4f, 0.4f);
    drawGradient(0.1f, 0.1f, 0.4f, 0.4f, 0xFF0000FFu, 0x0000FFFFu, 1, 0.01f, 0.0f);
    drawTextStyled("Hello Layer", 0.12f, 0.12f, 0.36f, 0.10f, style_id);
    clipEnd();
    layerEnd();
    layerDraw(layer, 0.05f, 0.05f);
    layerFree(layer);

    p.script_ok = ok;
    for (;;)
        WAIT(0);
}

void script_handling_owner_b()
{
    auto& p = *g_probe;
    const Vehicle v2{0x5002u, 1u};
    p.handling_script_ok = vehicleHandlingSet(v2, VH_HANDLING_TOP_SPEED, 123.0f) != FALSE;
    for (;;)
        WAIT(0);
}

} // namespace

int main()
{
    // Verify C++ struct layouts match upstream v0.30.0 ABI
    static_assert(sizeof(VhTextStyle) == 64u);
    static_assert(sizeof(VhScriptSpawns) == 20u);

    const HMODULE dll = GetModuleHandleW(L"ViceHook.dll");
    CHECK(dll != nullptr);
    wchar_t dll_path[32768]{};
    CHECK(GetModuleFileNameW(dll, dll_path, static_cast<DWORD>(std::size(dll_path))) > 0);

    // 1. Verify exact PE export count (273 = 5 host + 268 SDK) and exact ordinals 262..273.
    CHECK(count_pe_exports(dll) == 273u);
    CHECK(GetProcAddress(dll, "phoneMessageState") == GetProcAddress(dll, MAKEINTRESOURCEA(262)));

    constexpr const char* kWave2Exports[] = {
        "poolCapacity",         // @263
        "vehicleHandlingSet",   // @264
        "vehicleHandlingGet",   // @265
        "vehicleHandlingReset", // @266
        "drawGradient",         // @267
        "clipBegin",            // @268
        "clipEnd",              // @269
        "textStyleCreate",      // @270
        "drawTextStyled",       // @271
        "scriptSpawnCount",     // @272
        "scriptSpawnCounts",    // @273
    };
    static_assert(std::size(kWave2Exports) == 11u);
    for (size_t i = 0; i < std::size(kWave2Exports); ++i) {
        const auto by_name = GetProcAddress(dll, kWave2Exports[i]);
        const auto by_ord = GetProcAddress(dll, MAKEINTRESOURCEA(263u + i));
        CHECK(by_name != nullptr && by_name == by_ord);
    }

    // Skipped exports must NOT be falsely exported
    CHECK(GetProcAddress(dll, "weaponStatGet") == nullptr);
    CHECK(GetProcAddress(dll, "weaponStatSet") == nullptr);
    CHECK(GetProcAddress(dll, "weaponStatClear") == nullptr);
    CHECK(GetProcAddress(dll, "drawBlur") == nullptr);
    CHECK(getHookFeature("weaponStatGet") == -1);
    CHECK(getHookFeature("drawBlur") == -1);

    // 2. Feature probes before host attach
    CHECK(getHookFeature("drawGradient") == 1);
    CHECK(getHookFeature("clipBegin") == 1);
    CHECK(getHookFeature("clipEnd") == 1);
    CHECK(getHookFeature("textStyleCreate") == 1);
    CHECK(getHookFeature("drawTextStyled") == 1);
    CHECK(getHookFeature("poolCapacity") == 0);
    CHECK(getHookFeature("worldGetAll") == 0);
    CHECK(getHookFeature("scriptSpawnCount") == 0);
    CHECK(getHookFeature("scriptSpawnCounts") == 0);
    CHECK(getHookFeature("vehicleHandlingGet") == 0);
    CHECK(getHookFeature("vehicleHandlingSet") == 0);
    CHECK(getHookFeature("vehicleHandlingReset") == 0);

    // 3. textStyleCreate contract checks (null, short size, partial size, dedup, NaN, 256 cap)
    CHECK(textStyleCreate(nullptr) == -1);
    VhTextStyle bad_size{};
    bad_size.size = 4u;
    CHECK(textStyleCreate(&bad_size) == -1);
    VhTextStyle nan_st{};
    nan_st.size = sizeof(nan_st);
    nan_st.textSize = std::numeric_limits<float>::quiet_NaN();
    CHECK(textStyleCreate(&nan_st) == -1);

    struct ShortStyle {
        uint32_t size;
        int font;
        float textSize;
        uint32_t rgba;
    };
    ShortStyle partial{sizeof(ShortStyle), 2, 0.04f, 0xFFAA00FFu};
    VhTextStyle full{};
    full.size = sizeof(full);
    full.font = 2;
    full.textSize = 0.04f;
    full.rgba = 0xFFAA00FFu;
    const int id_partial = textStyleCreate(reinterpret_cast<const VhTextStyle*>(&partial));
    const int id_full = textStyleCreate(&full);
    CHECK(id_partial >= 0 && id_partial == id_full);

    // 4. Direct2D raster pixel tests for drawGradient, clipBegin/clipEnd, and drawTextStyled
    CHECK(test_raster_gradient_and_clip() == 0);
    CHECK(test_raster_styled_text() == 0);

    // 5. Off-script refusals before host attach
    int u = 9, m = 9;
    CHECK(!poolCapacity(VH_WORLD_PEDS, &u, &m) && u == 0 && m == 0);
    CHECK(worldGetAll(VH_WORLD_PEDS, nullptr, 0) == -1);
    CHECK(!scriptSpawnCount(VH_WORLD_PEDS, &u, &m));
    CHECK(scriptSpawnCounts(nullptr, 0) == -1);
    float hv = 9.0f;
    CHECK(!vehicleHandlingGet(Vehicle{1u, 1u}, VH_HANDLING_TOP_SPEED, &hv) && hv == 0.0f);
    CHECK(!vehicleHandlingSet(Vehicle{1u, 1u}, VH_HANDLING_TOP_SPEED, 50.0f));

    // 6. Wire up mock offline VISE host with Wave 1 pool + handling + script natives
    Wave2Probe p;
    g_probe = &p;
    p.pool_entities[VH_WORLD_PEDS] = {
        {0x101u, 1u, 42u},
        {0x102u, 1u, 42u},
        {0x103u, 1u, 0u}, // ambient ped
    };
    p.pool_entities[VH_WORLD_VEHICLES] = {
        {0x201u, 1u, 42u},
        {0x202u, 1u, 77u},
    };
    p.pool_entities[VH_WORLD_OBJECTS] = {
        {0x301u, 1u, 42u},
        {0x302u, 1u, 99u},
    };
    p.stock_handling[Wave2Probe::vh_key(0x5001u, Wave2Probe::kTopSpeedHash)] = 74.35f;
    p.stock_handling[Wave2Probe::vh_key(0x5001u, Wave2Probe::kGravityHash)] = 9.8f;
    p.stock_handling[Wave2Probe::vh_key(0x5002u, Wave2Probe::kTopSpeedHash)] = 60.0f;
    p.live_handling = p.stock_handling;

    CHECK(p.natives.register_native(
              vise::core::pool_get_capacity_hash,
              [](void* ctx, NativeCallContext& c) noexcept -> vise_status_t {
                  auto& pr = *static_cast<Wave2Probe*>(ctx);
                  if (!pr.allow_off_thread_pools && pr.script_tid != 0u &&
                      GetCurrentThreadId() != pr.script_tid) {
                      return VISE_ERR_UNAVAILABLE;
                  }
                  const int k = c.arg_i32(0);
                  c.set_return_i32(k >= 0 && k < 3 ? pr.pool_caps[static_cast<size_t>(k)] : 0);
                  return VISE_OK;
              },
              &p) == VISE_OK);

    CHECK(p.natives.register_native(
              vise::core::pool_get_count_hash,
              [](void* ctx, NativeCallContext& c) noexcept -> vise_status_t {
                  auto& pr = *static_cast<Wave2Probe*>(ctx);
                  if (!pr.allow_off_thread_pools && pr.script_tid != 0u &&
                      GetCurrentThreadId() != pr.script_tid) {
                      return VISE_ERR_UNAVAILABLE;
                  }
                  const int k = c.arg_i32(0);
                  c.set_return_i32(
                      k >= 0 && k < 3 ? static_cast<int32_t>(pr.pool_entities[static_cast<size_t>(k)].size()) : 0);
                  return VISE_OK;
              },
              &p) == VISE_OK);

    CHECK(p.natives.register_native(
              vise::core::pool_snapshot_hash,
              [](void* ctx, NativeCallContext& c) noexcept -> vise_status_t {
                  auto& pr = *static_cast<Wave2Probe*>(ctx);
                  const int k = c.arg_i32(0);
                  if (k < 0 || k >= 3) {
                      c.set_return_i32(0);
                      return VISE_OK;
                  }
                  auto& snap = pr.last_snapshots[static_cast<size_t>(k)];
                  snap.clear();
                  for (const auto& e : pr.pool_entities[static_cast<size_t>(k)])
                      snap.push_back(Entity{e.a, e.b});
                  c.set_return_i32(static_cast<int32_t>(snap.size()));
                  return VISE_OK;
              },
              &p) == VISE_OK);

    CHECK(p.natives.register_native(
              vise::core::pool_snapshot_at_hash,
              [](void* ctx, NativeCallContext& c) noexcept -> vise_status_t {
                  auto& pr = *static_cast<Wave2Probe*>(ctx);
                  const int k = c.arg_i32(0);
                  const int idx = c.arg_i32(1);
                  if (k >= 0 && k < 3 && idx >= 0 &&
                      static_cast<size_t>(idx) < pr.last_snapshots[static_cast<size_t>(k)].size()) {
                      const Entity e = pr.last_snapshots[static_cast<size_t>(k)][static_cast<size_t>(idx)];
                      c.set_return_u64(e.a, 0u);
                      c.set_return_u64(e.b, 1u);
                  } else {
                      c.set_return_u64(0u, 0u);
                      c.set_return_u64(0u, 1u);
                  }
                  return VISE_OK;
              },
              &p) == VISE_OK);

    CHECK(p.natives.register_native(
              vise::natives::ENTITY::GET_ENTITY_SCRIPT,
              [](void* ctx, NativeCallContext& c) noexcept -> vise_status_t {
                  auto& pr = *static_cast<Wave2Probe*>(ctx);
                  const uint64_t a = c.arg_u64(0);
                  const uint64_t b = c.arg_u64(1);
                  for (const auto& bucket : pr.pool_entities) {
                      for (const auto& e : bucket) {
                          if (e.a == a && e.b == b) {
                              c.set_return_u64(e.script_thread);
                              return VISE_OK;
                          }
                      }
                  }
                  c.set_return_u64(0u);
                  return VISE_OK;
              },
              &p) == VISE_OK);

    CHECK(p.natives.register_native(
              vise::natives::SCRIPT::GET_ID_OF_THIS_THREAD,
              [](void* ctx, NativeCallContext& c) noexcept -> vise_status_t {
                  c.set_return_u64(static_cast<Wave2Probe*>(ctx)->current_thread_id);
                  return VISE_OK;
              },
              &p) == VISE_OK);

    CHECK(p.natives.register_native(
              vise::natives::SCRIPT::GET_NAME_OF_SCRIPT_WITH_THIS_ID,
              [](void* ctx, NativeCallContext& c) noexcept -> vise_status_t {
                  auto& pr = *static_cast<Wave2Probe*>(ctx);
                  const uint32_t tid = static_cast<uint32_t>(c.arg_u64(0));
                  const auto it = pr.thread_script_hashes.find(tid);
                  c.set_return_u64(it != pr.thread_script_hashes.end() ? it->second : 0u);
                  return VISE_OK;
              },
              &p) == VISE_OK);

    CHECK(p.natives.register_native(
              vise::core::get_vehicle_handling_f32_hash,
              [](void* ctx, NativeCallContext& c) noexcept -> vise_status_t {
                  auto& pr = *static_cast<Wave2Probe*>(ctx);
                  const uint64_t key = Wave2Probe::vh_key(c.arg_u64(0), static_cast<uint32_t>(c.arg_u64(2)));
                  const auto it = pr.live_handling.find(key);
                  if (it == pr.live_handling.end()) {
                      c.set_return_u64(0u, 0u);
                      c.set_return_u64(0u, 1u);
                      return VISE_OK;
                  }
                  c.set_return_u64(1u, 0u);
                  c.set_return_u64(f32_bits(it->second), 1u);
                  return VISE_OK;
              },
              &p) == VISE_OK);

    CHECK(p.natives.register_native(
              vise::core::set_vehicle_handling_f32_hash,
              [](void* ctx, NativeCallContext& c) noexcept -> vise_status_t {
                  auto& pr = *static_cast<Wave2Probe*>(ctx);
                  const uint32_t field = static_cast<uint32_t>(c.arg_u64(2));
                  const float val = bits_f32(static_cast<uint32_t>(c.arg_u64(3)));
                  const uint64_t key = Wave2Probe::vh_key(c.arg_u64(0), field);
                  const auto it = pr.live_handling.find(key);
                  if (it == pr.live_handling.end() || !std::isfinite(val)) {
                      c.set_return_u64(0u);
                      return VISE_OK;
                  }
                  if (field == Wave2Probe::kTopSpeedHash && (val < 0.1f || val > 300.0f)) {
                      c.set_return_u64(0u);
                      return VISE_OK;
                  }
                  it->second = val;
                  c.set_return_u64(1u);
                  return VISE_OK;
              },
              &p) == VISE_OK);

    CHECK(p.natives.register_native(
              vise::core::reset_vehicle_handling_hash,
              [](void* ctx, NativeCallContext& c) noexcept -> vise_status_t {
                  auto& pr = *static_cast<Wave2Probe*>(ctx);
                  const uint64_t va = c.arg_u64(0);
                  pr.reset_calls.push_back(va);
                  for (const auto& [k, v] : pr.stock_handling) {
                      if ((k >> 32u) == va)
                          pr.live_handling[k] = v;
                  }
                  c.set_return_u64(1u);
                  return VISE_OK;
              },
              &p) == VISE_OK);

    vise::offline::Core core(nullptr, nullptr, true);
    core.set_native_registry(&p.natives);
    vise_vh_compat_services_v1 services{};
    services.size = sizeof(services);
    services.live_game = 1;
    services.ctx = &p;

    vise::compat::ViceHookHostAttachment attachment(core);
    CHECK(attachment.attach_from_path(dll_path, &services));

    // Dynamic feature probes now report 1
    CHECK(getHookFeature("poolCapacity") == 1);
    CHECK(getHookFeature("worldGetAll") == 1);
    CHECK(getHookFeature("scriptSpawnCount") == 1);
    CHECK(getHookFeature("scriptSpawnCounts") == 1);
    CHECK(getHookFeature("vehicleHandlingGet") == 1);
    CHECK(getHookFeature("vehicleHandlingSet") == 1);
    CHECK(getHookFeature("vehicleHandlingReset") == 1);

    const HMODULE modA = reinterpret_cast<HMODULE>(static_cast<uintptr_t>(0x3001));
    const HMODULE modB = reinterpret_cast<HMODULE>(static_cast<uintptr_t>(0x3002));
    scriptRegister(modA, script_wave2_main);
    scriptRegister(modB, script_handling_owner_b);
    CHECK(core.dispatch(0.016) == VISE_OK);
    CHECK(p.script_ok);
    CHECK(p.handling_script_ok);

    // Verify ABI 1.10 HUD fallback receives gradient + clip + text from the layerDraw call!
    CHECK(core.dispatch(0.016) == VISE_OK);
    vise_draw_api_v1 draw{};
    draw.size = sizeof(draw);
    draw.ctx = &p;
    draw.viewport_width = 1920.0f;
    draw.viewport_height = 1080.0f;
    draw.draw_rect_gradient = [](void* ctx, float, float, float, float,
                                 float, float, float, float,
                                 float, float, float, float, int32_t dir) noexcept {
        auto& pr = *static_cast<Wave2Probe*>(ctx);
        ++pr.grad_calls;
        pr.grad_last_dir = dir;
    };
    draw.push_clip_rect = [](void* ctx, float, float, float, float) noexcept {
        ++static_cast<Wave2Probe*>(ctx)->clip_push_calls;
    };
    draw.pop_clip_rect = [](void* ctx) noexcept {
        ++static_cast<Wave2Probe*>(ctx)->clip_pop_calls;
    };
    draw.draw_text = [](void* ctx, float, float, vise_str_view_t, float,
                        float, float, float, float, int32_t) noexcept {
        ++static_cast<Wave2Probe*>(ctx)->text_calls;
    };
    core.dispatch_hud(&draw);
    CHECK(p.grad_calls == 1 && p.grad_last_dir == VISE_GRADIENT_HORIZONTAL);
    CHECK(p.clip_push_calls == 1 && p.clip_pop_calls == 1);
    CHECK(p.text_calls == 1);

    // 7. Verify poolCapacity works from a background worker thread using the tick-populated cache
    //    even while direct off-thread native calls return VISE_ERR_UNAVAILABLE!
    bool bg_ok = false;
    std::thread bg([&] {
        int bg_used = -1, bg_max = -1;
        const bool peds_ok = poolCapacity(VH_WORLD_PEDS, &bg_used, &bg_max) != FALSE &&
                             bg_used == 3 && bg_max == 600;
        const bool vehs_ok = poolCapacity(VH_WORLD_VEHICLES, &bg_used, &bg_max) != FALSE &&
                             bg_used == 2 && bg_max == 700;
        const bool pick_fail = poolCapacity(VH_WORLD_PICKUPS, &bg_used, &bg_max) == FALSE;
        bg_ok = peds_ok && vehs_ok && pick_fail;
    });
    bg.join();
    CHECK(bg_ok);

    // 8. Verify plugin unload cleanup resets modB's vehicle handling override (v2: 123.0 -> 60.0)
    CHECK(std::fabs(p.live_handling[Wave2Probe::vh_key(0x5002u, Wave2Probe::kTopSpeedHash)] - 123.0f) < 1e-3f);
    CHECK(attachment.control().before_unload != nullptr);
    attachment.control().before_unload(modB);
    // Drain deferred handling reset on next script tick
    CHECK(core.dispatch(0.016) == VISE_OK);
    CHECK(std::fabs(p.live_handling[Wave2Probe::vh_key(0x5002u, Wave2Probe::kTopSpeedHash)] - 60.0f) < 1e-3f);

    // 9. Fill textStyleCreate up to 256 cap (deduplication still returns existing id!)
    int last_id = id_full;
    for (int i = 0; i < 300; ++i) {
        VhTextStyle s{};
        s.size = sizeof(s);
        s.textSize = 0.01f + static_cast<float>(i) * 0.001f;
        s.rgba = 0xFFFFFFFFu;
        const int r = textStyleCreate(&s);
        if (r >= 0) {
            last_id = r;
        } else {
            CHECK(last_id == 255);
            break;
        }
    }
    CHECK(last_id == 255);
    // Existing style still deduplicates even at capacity
    CHECK(textStyleCreate(&full) == id_full);
    // New unique style past 256 returns -1
    VhTextStyle overflow{};
    overflow.size = sizeof(overflow);
    overflow.textSize = 0.9999f;
    overflow.rgba = 0x123456FFu;
    CHECK(textStyleCreate(&overflow) == -1);

    attachment.detach();
    std::puts("ViceHook 0.30.0 Wave 2 compat exports and Direct2D tests: ok");
    return 0;
}
