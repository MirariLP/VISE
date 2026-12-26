#include "compat_overlay.hpp"

#include <shvi/shvi.hpp>
#include <vicehook/main.h>
#include <vicehook/nativecaller.h>
#include <vise_compat.hpp>
#include <vise/cash.hpp>
#include <vise/compat/shvi_bridge.hpp>
#include <vise/compat/vicehook_host.hpp>
#include <vise/native_registry.hpp>
#include <vise/offline_core.hpp>

#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#ifdef _WIN32
int test_vicehook_091();
int test_vicehook_010();
int test_vicehook_p0();
int test_vicehook_0142_parity();
int test_vicehook_0150();
int test_vicehook_overlay_layer();
int test_vicehook_keyboard_search();
int test_vicehook_keyboard_imports();
#endif

namespace {

using vise::compat::CompatOverlayState;
using vise::compat::ShviPluginBridge;
using vise::core::NativeCallContext;
using vise::core::NativeRegistry;
using vise::offline::Core;

int fail(const char* msg)
{
    std::fprintf(stderr, "VISE compat stress tests failed: %s\n", msg);
    return 1;
}

struct MockHudRecorder {
    int rect_calls = 0;
    int outline_calls = 0;
    int text_calls = 0;
    float first_rect_x = 0.0f;
    float first_rect_y = 0.0f;
    float first_rect_w = 0.0f;
    float first_rect_h = 0.0f;
    std::vector<std::string> texts;
};

void VISE_CALL mock_draw_rect(void* ctx, float x, float y, float w, float h,
                              float /*r*/, float /*g*/, float /*b*/, float /*a*/,
                              float /*rounding*/) noexcept
{
    auto& rec = *static_cast<MockHudRecorder*>(ctx);
    if (rec.rect_calls == 0) {
        rec.first_rect_x = x;
        rec.first_rect_y = y;
        rec.first_rect_w = w;
        rec.first_rect_h = h;
    }
    ++rec.rect_calls;
}

void VISE_CALL mock_draw_rect_outline(void* ctx, float /*x*/, float /*y*/, float /*w*/, float /*h*/,
                                      float /*r*/, float /*g*/, float /*b*/, float /*a*/,
                                      float /*rounding*/, float /*thickness*/) noexcept
{
    auto& rec = *static_cast<MockHudRecorder*>(ctx);
    ++rec.outline_calls;
}

void VISE_CALL mock_draw_line(void* /*ctx*/, float /*x1*/, float /*y1*/, float /*x2*/, float /*y2*/,
                              float /*r*/, float /*g*/, float /*b*/, float /*a*/,
                              float /*thickness*/) noexcept
{
}

void VISE_CALL mock_draw_text(void* ctx, float /*x*/, float /*y*/, vise_str_view_t text,
                              float /*font_scale*/, float /*r*/, float /*g*/, float /*b*/,
                              float /*a*/, int32_t /*align*/) noexcept
{
    auto& rec = *static_cast<MockHudRecorder*>(ctx);
    ++rec.text_calls;
    if (text.data && text.len > 0u)
        rec.texts.emplace_back(text.data, text.len);
}

void VISE_CALL mock_measure_text(void* /*ctx*/, vise_str_view_t /*text*/, float /*font_scale*/,
                                 float* out_w, float* out_h) noexcept
{
    if (out_w)
        *out_w = 80.0f;
    if (out_h)
        *out_h = 14.0f;
}

vise_draw_api_v1 make_mock_draw_api(MockHudRecorder& rec) noexcept
{
    vise_draw_api_v1 api{};
    api.size = sizeof(api);
    api.ctx = &rec;
    api.viewport_width = 1920.0f;
    api.viewport_height = 1080.0f;
    api.draw_rect = &mock_draw_rect;
    api.draw_rect_outline = &mock_draw_rect_outline;
    api.draw_line = &mock_draw_line;
    api.draw_text = &mock_draw_text;
    api.measure_text = &mock_measure_text;
    return api;
}

vise_status_t mock_clock_hours(void* /*user*/, NativeCallContext& ctx) noexcept
{
    ctx.set_return_i32(21);
    return VISE_OK;
}

vise_status_t mock_weighted_sum(void* /*user*/, NativeCallContext& ctx) noexcept
{
    const int64_t a = ctx.arg_i64(0);
    const int64_t b = ctx.arg_i64(1);
    const int64_t c = ctx.arg_i64(2);
    const int64_t d = ctx.arg_i64(3);
    ctx.set_return_i64(a + (b * 2) + (c * 3) + (d * 4));
    return VISE_OK;
}

// --- Cross-platform ScriptHook-VI ABI & lifecycle stress tests ---

struct ShviStressState {
    int load_calls = 0;
    int unload_calls = 0;
    int fiber_a_iters = 0;
    int fiber_b_iters = 0;
    int tick_a_calls = 0;
    int tick_b_calls = 0;
    int key_calls = 0;
    uint32_t last_vk = 0u;
    int last_down = -1;
    int healthy_present_calls = 0;
    int self_unreg_present_calls = 0;
    int32_t clock_hour = -1;
    int64_t weighted_sum = 0;
    uint32_t string_hash = 0u;
    int invalid_arg_checks_ok = 0;
    int unsupported_checks_ok = 0;
};

ShviStressState g_shvi_stress{};
int g_shvi_mod_a = 0;
int g_shvi_mod_b = 0;

int strict_shvi_load_reject_only(const shvi_api* api)
{
    if (!api || !shvi_api_compatible(api))
        return SHVI_E_ABI_MISMATCH;
    return SHVI_OK;
}

int shvi_load_returns_abi_mismatch(const shvi_api* /*api*/)
{
    return SHVI_E_ABI_MISMATCH;
}

void shvi_partial_script(void* /*user*/)
{
    shvi::wait(0u);
}

void shvi_partial_tick(void* /*user*/) {}

int shvi_load_partial_then_fail(const shvi_api* api)
{
    if (!api)
        return SHVI_E_INVALID_ARG;
    shvi::api() = api;
    (void)api->script_register(&g_shvi_mod_a, &shvi_partial_script, nullptr);
    (void)api->tick_register(&g_shvi_mod_a, &shvi_partial_tick, nullptr);
    return SHVI_E_FAILED;
}

void shvi_stress_fiber_a(void* /*user*/)
{
    for (;;) {
        ++g_shvi_stress.fiber_a_iters;
        if (g_shvi_stress.fiber_a_iters == 1) {
            g_shvi_stress.clock_hour =
                shvi::invoke<int32_t>(shvi::sdk::EngineHash("GET_CLOCK_HOURS"));
            g_shvi_stress.weighted_sum = shvi::invoke<int64_t>(
                0x1122334455667788ull, int64_t{1}, int64_t{2}, int64_t{3}, int64_t{4});
            g_shvi_stress.string_hash =
                shvi::invoke<uint32_t>(shvi::sdk::EngineHash("STRING_HASH"), "vice_city");
            shvi::invoke<void>(shvi::sdk::EngineHash("UI_DRAW_RECT"),
                               0.10f, 0.15f, 0.25f, 0.10f, uint32_t{0x112233FFu});
            shvi::invoke<void>(shvi::sdk::EngineHash("UI_DRAW_TEXT"),
                               "SHVI Stress HUD", 0.12f, 0.17f, 0.025f, int32_t{0},
                               uint32_t{0xFFFFFFFFu}, int32_t{0});
        }
        shvi::wait(0u);
    }
}

void shvi_stress_fiber_b(void* /*user*/)
{
    for (;;) {
        ++g_shvi_stress.fiber_b_iters;
        shvi::wait(35u);
    }
}

void shvi_stress_tick_a(void* /*user*/)
{
    ++g_shvi_stress.tick_a_calls;
}

void shvi_stress_tick_b(void* /*user*/)
{
    ++g_shvi_stress.tick_b_calls;
}

void shvi_stress_key(uint32_t vk, int is_down, void* /*user*/)
{
    ++g_shvi_stress.key_calls;
    g_shvi_stress.last_vk = vk;
    g_shvi_stress.last_down = is_down;
}

void shvi_present_healthy(const shvi_present_info* /*info*/, void* /*user*/)
{
    ++g_shvi_stress.healthy_present_calls;
}

void shvi_present_self_unregister(const shvi_present_info* /*info*/, void* /*user*/)
{
    ++g_shvi_stress.self_unreg_present_calls;
    (void)shvi::present_unregister(&shvi_present_self_unregister, nullptr);
}

void shvi_present_faulting(const shvi_present_info* /*info*/, void* /*user*/)
{
    // Non-null, page-aligned unmapped address: raises SIGSEGV / ACCESS_VIOLATION
    // caught by invoke_guarded without tripping UBSan's null-deref check.
    const volatile auto* unmapped =
        reinterpret_cast<const volatile uint64_t*>(static_cast<uintptr_t>(0x1000u));
    (void)*unmapped;
}

int shvi_stress_load(const shvi_api* api)
{
    if (!api || !shvi_api_compatible(api))
        return SHVI_E_ABI_MISMATCH;

    shvi::api() = api;
    ++g_shvi_stress.load_calls;

    // Validate invalid-arg and unsupported contract responses.
    const bool invalid_ok =
        (api->script_register(nullptr, &shvi_stress_fiber_a, nullptr) == SHVI_E_INVALID_ARG) &&
        (api->script_register(&g_shvi_mod_a, nullptr, nullptr) == SHVI_E_INVALID_ARG) &&
        (api->tick_register(nullptr, &shvi_stress_tick_a, nullptr) == SHVI_E_INVALID_ARG) &&
        (api->tick_register(&g_shvi_mod_a, nullptr, nullptr) == SHVI_E_INVALID_ARG) &&
        (api->keyboard_register(nullptr, nullptr) == SHVI_E_INVALID_ARG) &&
        (api->present_register(nullptr, nullptr) == SHVI_E_INVALID_ARG) &&
        (api->present_unregister(nullptr, nullptr) == SHVI_E_INVALID_ARG) &&
        (api->present_unregister(&shvi_present_healthy, nullptr) == SHVI_E_INVALID_ARG) &&
        (api->input_block(0xFFFFu) == SHVI_E_INVALID_ARG) &&
        (api->notify(nullptr, 1000) == SHVI_E_INVALID_ARG) &&
        (api->notify("", 1000) == SHVI_E_INVALID_ARG) &&
        (api->game_call(nullptr, 0u, nullptr, 0u, nullptr) == SHVI_E_INVALID_ARG);
    g_shvi_stress.invalid_arg_checks_ok = invalid_ok ? 1 : 0;

    void* orig = reinterpret_cast<void*>(static_cast<uintptr_t>(1u));
    uint64_t dummy_pin = 99u;
    const bool unsup_ok =
        (api->world_get_all(SHVI_ENTITY_PED, nullptr, 0) == SHVI_E_UNSUPPORTED) &&
        (api->script_function_call(0u, 0u, nullptr, 0u, nullptr, 0u) == SHVI_E_UNSUPPORTED) &&
        (api->script_object_pin(1u, &dummy_pin) == SHVI_E_UNSUPPORTED && dummy_pin == 0u) &&
        (api->script_object_unpin(1u) == SHVI_E_UNSUPPORTED) &&
        (api->script_context_enter(1u) == SHVI_E_UNSUPPORTED) &&
        (api->script_context_leave() == SHVI_E_UNSUPPORTED) &&
        (api->game_call(reinterpret_cast<void*>(&shvi_partial_tick), SHVI_CALL_SCRIPT_HEAP,
                        nullptr, 0u, nullptr) == SHVI_E_UNSUPPORTED) &&
        (api->game_hook(&g_shvi_mod_a, reinterpret_cast<void*>(&shvi_partial_tick),
                        reinterpret_cast<void*>(&shvi_partial_tick), &orig) ==
             SHVI_E_UNSUPPORTED &&
         orig == nullptr) &&
        (api->game_unhook(reinterpret_cast<void*>(&shvi_partial_tick)) == SHVI_E_UNSUPPORTED);
    g_shvi_stress.unsupported_checks_ok = unsup_ok ? 1 : 0;

    if (api->script_register(&g_shvi_mod_a, &shvi_stress_fiber_a, nullptr) != SHVI_OK)
        return SHVI_E_FAILED;
    if (api->script_register(&g_shvi_mod_b, &shvi_stress_fiber_b, nullptr) != SHVI_OK)
        return SHVI_E_FAILED;
    if (api->tick_register(&g_shvi_mod_a, &shvi_stress_tick_a, nullptr) != SHVI_OK)
        return SHVI_E_FAILED;
    if (api->tick_register(&g_shvi_mod_b, &shvi_stress_tick_b, nullptr) != SHVI_OK)
        return SHVI_E_FAILED;
    if (api->keyboard_register(&shvi_stress_key, nullptr) != SHVI_OK)
        return SHVI_E_FAILED;
    if (api->present_register(&shvi_present_healthy, nullptr) != SHVI_OK)
        return SHVI_E_FAILED;
    if (api->present_register(&shvi_present_healthy, nullptr) != SHVI_E_INVALID_ARG)
        return SHVI_E_FAILED;
    if (api->present_register(&shvi_present_self_unregister, nullptr) != SHVI_OK)
        return SHVI_E_FAILED;
    if (api->present_register(&shvi_present_faulting, nullptr) != SHVI_OK)
        return SHVI_E_FAILED;

    return SHVI_OK;
}

void shvi_stress_unload()
{
    ++g_shvi_stress.unload_calls;
    if (const shvi_api* a = shvi::api(); a && a->module_unregister) {
        a->module_unregister(&g_shvi_mod_a);
        a->module_unregister(&g_shvi_mod_b);
    }
    shvi::api() = nullptr;
}

int test_shvi_abi_handshake()
{
    const shvi_api& full = ShviPluginBridge::api_table();
    if (!shvi_api_compatible(&full))
        return fail("full ABI 1.14 table failed shvi_api_compatible");
    if (full.abi_major != 1u || full.abi_minor != 14u || full.size != sizeof(shvi_api))
        return fail("full SHVI table header version/size mismatch");

    // Exhaustive ABI 1.0 .. 1.14 size boundary negotiation checks.
    struct AbiMilestone {
        uint16_t minor;
        uint32_t size;
    };
    const std::array<AbiMilestone, 15> milestones = {{
        {0u,  static_cast<uint32_t>(offsetof(shvi_api, keyboard_register) + sizeof(full.keyboard_register))},
        {1u,  static_cast<uint32_t>(offsetof(shvi_api, tick_register) + sizeof(full.tick_register))},
        {2u,  static_cast<uint32_t>(offsetof(shvi_api, entity_ptr) + sizeof(full.entity_ptr))},
        {3u,  static_cast<uint32_t>(offsetof(shvi_api, static_ptr) + sizeof(full.static_ptr))},
        {4u,  static_cast<uint32_t>(offsetof(shvi_api, present_unregister) + sizeof(full.present_unregister))},
        {5u,  static_cast<uint32_t>(offsetof(shvi_api, native_exists) + sizeof(full.native_exists))},
        {6u,  static_cast<uint32_t>(offsetof(shvi_api, script_function_call) + sizeof(full.script_function_call))},
        {7u,  static_cast<uint32_t>(offsetof(shvi_api, script_object_unpin) + sizeof(full.script_object_unpin))},
        {8u,  static_cast<uint32_t>(offsetof(shvi_api, hud_help_clear) + sizeof(full.hud_help_clear))},
        {9u,  static_cast<uint32_t>(offsetof(shvi_api, script_task_is_completed) + sizeof(full.script_task_is_completed))},
        {10u, static_cast<uint32_t>(offsetof(shvi_api, script_owner_tick) + sizeof(full.script_owner_tick))},
        {11u, static_cast<uint32_t>(offsetof(shvi_api, draw_image) + sizeof(full.draw_image))},
        {12u, static_cast<uint32_t>(offsetof(shvi_api, ped_create) + sizeof(full.ped_create))},
        {13u, static_cast<uint32_t>(offsetof(shvi_api, game_image) + sizeof(full.game_image))},
        {14u, static_cast<uint32_t>(sizeof(shvi_api))},
    }};

    for (std::size_t i = 0; i < milestones.size(); ++i) {
        shvi_api probe = full;
        probe.abi_major = SHVI_ABI_MAJOR;
        probe.abi_minor = milestones[i].minor;
        probe.size = milestones[i].size;

        if (i > 0u && milestones[i].size <= milestones[i - 1u].size)
            return fail("SHVI ABI milestone sizes are not strictly increasing");

        const int expect_compat = (i == milestones.size() - 1u) ? 1 : 0;
        if (shvi_api_compatible(&probe) != expect_compat)
            return fail("shvi_api_compatible mismatch across ABI 1.0..1.14");

        if (SHVI_API_HAS(&probe, keyboard_register) != 1)
            return fail("ABI >= 1.0 must report keyboard_register available");
        if (SHVI_API_HAS(&probe, tick_register) != (milestones[i].minor >= 1u ? 1 : 0))
            return fail("ABI 1.1 tick_register boundary mismatch");
        if (SHVI_API_HAS(&probe, present_register) != (milestones[i].minor >= 4u ? 1 : 0))
            return fail("ABI 1.4 present_register boundary mismatch");
        if (SHVI_API_HAS(&probe, native_exists) != (milestones[i].minor >= 5u ? 1 : 0))
            return fail("ABI 1.5 native_exists boundary mismatch");
        if (SHVI_API_HAS(&probe, hud_subtitle_show) != (milestones[i].minor >= 8u ? 1 : 0))
            return fail("ABI 1.8 hud_subtitle_show boundary mismatch");
        if (SHVI_API_HAS(&probe, script_owner_tick) != (milestones[i].minor >= 10u ? 1 : 0))
            return fail("ABI 1.10 script_owner_tick boundary mismatch");
        if (SHVI_API_HAS(&probe, notify) != (milestones[i].minor >= 11u ? 1 : 0))
            return fail("ABI 1.11 notify boundary mismatch");
        if (SHVI_API_HAS(&probe, ped_create) != (milestones[i].minor >= 12u ? 1 : 0))
            return fail("ABI 1.12 ped_create boundary mismatch");
        if (SHVI_API_HAS(&probe, game_image) != (milestones[i].minor >= 13u ? 1 : 0))
            return fail("ABI 1.13 game_image boundary mismatch");
        if (SHVI_API_HAS(&probe, game_unhook) != (milestones[i].minor >= 14u ? 1 : 0))
            return fail("ABI 1.14 game_unhook boundary mismatch");
    }

    // Null, wrong major, and forward-compatible larger size checks.
    if (shvi_api_compatible(nullptr) != 0)
        return fail("shvi_api_compatible(nullptr) must return 0");
    if (strict_shvi_load_reject_only(nullptr) != SHVI_E_ABI_MISMATCH)
        return fail("strict shvi_plugin_load(nullptr) did not return SHVI_E_ABI_MISMATCH");

    shvi_api wrong_major = full;
    wrong_major.abi_major = 2u;
    if (shvi_api_compatible(&wrong_major) != 0 ||
        strict_shvi_load_reject_only(&wrong_major) != SHVI_E_ABI_MISMATCH) {
        return fail("wrong ABI major was not rejected");
    }

    shvi_api zero_major = full;
    zero_major.abi_major = 0u;
    if (shvi_api_compatible(&zero_major) != 0 ||
        strict_shvi_load_reject_only(&zero_major) != SHVI_E_ABI_MISMATCH) {
        return fail("zero ABI major was not rejected");
    }

    shvi_api truncated = full;
    truncated.abi_minor = 0u;
    truncated.size = milestones[0].size;
    if (strict_shvi_load_reject_only(&truncated) != SHVI_E_ABI_MISMATCH)
        return fail("truncated ABI 1.0 table was not rejected by strict plugin");

    shvi_api future_minor = full;
    future_minor.abi_minor = 15u;
    future_minor.size = static_cast<uint32_t>(sizeof(shvi_api) + 16u);
    if (shvi_api_compatible(&future_minor) != 1 ||
        strict_shvi_load_reject_only(&future_minor) != SHVI_OK) {
        return fail("forward-compatible ABI 1.15 table was rejected");
    }

    // Bridge-level rejection tests: null load_fn, ABI mismatch, and partial-init failure cleanup.
    Core core(nullptr, nullptr, true);
    {
        ShviPluginBridge null_bridge(core, "null-load", {}, nullptr, nullptr);
        Core::Plugin session(core);
        if (null_bridge.start(session) != VISE_ERR_INVALID_ARG)
            return fail("ShviPluginBridge with null load_fn must return VISE_ERR_INVALID_ARG");
    }
    {
        ShviPluginBridge mismatch_bridge(
            core, "abi-mismatch", {}, &shvi_load_returns_abi_mismatch, nullptr);
        Core::Plugin session(core);
        if (mismatch_bridge.start(session) != VISE_ERR_ABI_MISMATCH)
            return fail("SHVI_E_ABI_MISMATCH must map to VISE_ERR_ABI_MISMATCH");
        if (core.script_count() != 0u || core.hud_count() != 0u || core.key_count() != 0u)
            return fail("failed ABI mismatch bridge leaked Core resources");
    }
    {
        ShviPluginBridge fail_bridge(
            core, "partial-fail", {}, &shvi_load_partial_then_fail, nullptr);
        Core::Plugin session(core);
        if (fail_bridge.start(session) != VISE_ERR_INTERNAL)
            return fail("SHVI_E_FAILED must map to VISE_ERR_INTERNAL");
        if (core.script_count() != 0u || core.hud_count() != 0u || core.key_count() != 0u)
            return fail("partial-init failure leaked Core resources");
    }

    return 0;
}

int test_shvi_lifecycle_stress()
{
    NativeRegistry registry;
    (void)registry.register_native(0x0101010101010101ull, &mock_clock_hours, nullptr,
                                   "CLOCK::GET_CLOCK_HOURS");
    (void)registry.register_native(0x1122334455667788ull, &mock_weighted_sum, nullptr,
                                   "MATH::WEIGHTED_SUM");

    Core core(nullptr, nullptr, true);
    core.set_native_registry(&registry);

    // Execute 3 full load -> run -> partial unregister -> unload/reload cycles.
    for (int cycle = 1; cycle <= 3; ++cycle) {
        g_shvi_stress = ShviStressState{};

        auto bridge = std::make_unique<ShviPluginBridge>(
            core, "shvi-stress", std::filesystem::path{}, &shvi_stress_load, &shvi_stress_unload);
        auto session = std::make_unique<Core::Plugin>(core);

        if (bridge->start(*session) != VISE_OK)
            return fail("ShviPluginBridge::start failed during reload cycle");
        if (g_shvi_stress.load_calls != 1)
            return fail("shvi_stress_load count mismatch");
        if (g_shvi_stress.invalid_arg_checks_ok != 1 || g_shvi_stress.unsupported_checks_ok != 1)
            return fail("SHVI invalid_arg or unsupported contract checks failed");

        // Tick 1 (16ms): both fibers run iter 1, both ticks run once.
        if (core.dispatch(0.016) != VISE_OK)
            return fail("SHVI stress tick 1 failed");
        // Tick 2 (20ms): fiber_a (WAIT 0) runs iter 2, fiber_b (WAIT 35) stays yielded.
        if (core.dispatch(0.020) != VISE_OK)
            return fail("SHVI stress tick 2 failed");
        // Tick 3 (20ms -> total 40ms >= 35ms): fiber_a runs iter 3, fiber_b runs iter 2.
        if (core.dispatch(0.020) != VISE_OK)
            return fail("SHVI stress tick 3 failed");

        if (g_shvi_stress.fiber_a_iters != 3 || g_shvi_stress.fiber_b_iters != 2)
            return fail("SHVI staggered multi-fiber scheduling counts mismatch");
        if (g_shvi_stress.tick_a_calls != 3 || g_shvi_stress.tick_b_calls != 3)
            return fail("SHVI multi-tick invocation counts mismatch");
        if (g_shvi_stress.clock_hour != 21 || g_shvi_stress.weighted_sum != 30 ||
            g_shvi_stress.string_hash != vise::core::joaat("vice_city")) {
            return fail("SHVI native invocation results mismatch during stress cycle");
        }

        // Dispatch keyboard events.
        if (core.dispatch_key(0x74u /* VK_F5 */, true, 0u) != VISE_OK ||
            core.dispatch_key(0x74u /* VK_F5 */, false, 0u) != VISE_OK) {
            return fail("SHVI stress key dispatch failed");
        }
        if (g_shvi_stress.key_calls != 2 || g_shvi_stress.last_vk != 0x74u ||
            g_shvi_stress.last_down != 0) {
            return fail("SHVI stress keyboard callback counts/state mismatch");
        }

        // Verify SHVI notify capping (7 notifications -> capped at CompatOverlayState::max_notifications).
        for (int i = 0; i < 7; ++i) {
            const std::string msg = "SHVI Toast #" + std::to_string(i);
            if (ShviPluginBridge::api_table().notify(msg.c_str(), 4000) != SHVI_OK)
                return fail("SHVI stress notify failed");
        }
        if (bridge->overlay_stats().active_notifications != CompatOverlayState::max_notifications)
            return fail("SHVI stress notify did not cap active notifications");

        // Dispatch HUD render to confirm synthetic UI_DRAW_RECT + UI_DRAW_TEXT queued cleanly.
        MockHudRecorder hud_rec{};
        const auto draw_api = make_mock_draw_api(hud_rec);
        if (core.dispatch_hud(&draw_api) != VISE_OK)
            return fail("SHVI stress HUD dispatch failed");
        if (hud_rec.rect_calls < 1 || hud_rec.text_calls < 1)
            return fail("SHVI stress overlay draw commands missing");

        // Dispatch present twice:
        // Pass 1: healthy runs, self-unregister removes itself safely, faulting is isolated & removed.
        // Pass 2: only healthy remains (count == 1) and runs again!
        shvi_present_info pinfo{};
        pinfo.struct_size = sizeof(pinfo);
        pinfo.width = 1920u;
        pinfo.height = 1080u;
        bridge->dispatch_present(pinfo);
        if (bridge->registered_present_count() != 1u)
            return fail("dispatch_present did not drop self-unregistered and faulting callbacks");
        bridge->dispatch_present(pinfo);
        if (g_shvi_stress.healthy_present_calls != 2 ||
            g_shvi_stress.self_unreg_present_calls != 1) {
            return fail("dispatch_present callback counts mismatch");
        }

        // Partial module_unregister(&g_shvi_mod_a): mod_a stops while mod_b keeps running!
        ShviPluginBridge::api_table().module_unregister(&g_shvi_mod_a);
        if (core.dispatch(0.040) != VISE_OK)
            return fail("SHVI stress post-partial-unregister tick failed");
        if (g_shvi_stress.fiber_a_iters != 3 || g_shvi_stress.tick_a_calls != 3)
            return fail("mod_a callbacks continued firing after module_unregister");
        if (g_shvi_stress.fiber_b_iters != 3 || g_shvi_stress.tick_b_calls != 4)
            return fail("mod_b callbacks stopped unexpectedly when unregistering mod_a");

        // Clean unload.
        session->stop();
        session.reset();
        bridge.reset();

        if (g_shvi_stress.unload_calls != 1)
            return fail("shvi_plugin_unload was not called on session stop");
        if (core.script_count() != 0u || core.key_count() != 0u || core.hud_count() != 0u)
            return fail("Core resources leaked after SHVI unload");

        // Extra tick after unload must not invoke any stale tick/fiber callbacks.
        const int saved_tick_b = g_shvi_stress.tick_b_calls;
        const int saved_fiber_b = g_shvi_stress.fiber_b_iters;
        if (core.dispatch(0.050) != VISE_OK)
            return fail("post-unload Core::dispatch failed");
        if (g_shvi_stress.tick_b_calls != saved_tick_b ||
            g_shvi_stress.fiber_b_iters != saved_fiber_b) {
            return fail("stale SHVI callbacks fired after unload");
        }
    }

    return 0;
}

// --- Windows ViceHook.dll deep stress & reentrancy tests ---
#ifdef _WIN32

std::filesystem::path loaded_vicehook_dll_path()
{
    HMODULE mod = GetModuleHandleW(L"ViceHook.dll");
    if (!mod)
        return {};
    wchar_t buf[MAX_PATH * 2]{};
    const DWORD len = GetModuleFileNameW(mod, buf, static_cast<DWORD>(std::size(buf)));
    if (len == 0u || len >= std::size(buf))
        return {};
    return std::filesystem::path(buf, buf + len);
}

struct VhFiberStressState {
    std::atomic<int> a_iters{0};
    std::atomic<int> b_iters{0};
    std::atomic<int> c_iters{0};
    std::atomic<int> cancelled_pending_iters{0};
};

VhFiberStressState g_vh_fibers{};

void vh_fiber_a()
{
    for (;;) {
        g_vh_fibers.a_iters.fetch_add(1, std::memory_order_relaxed);
        WAIT(0);
    }
}

void vh_fiber_b()
{
    for (;;) {
        g_vh_fibers.b_iters.fetch_add(1, std::memory_order_relaxed);
        WAIT(30);
    }
}

void vh_fiber_c()
{
    for (;;) {
        g_vh_fibers.c_iters.fetch_add(1, std::memory_order_relaxed);
        WAIT(50);
    }
}

void vh_fiber_cancelled_before_spawn()
{
    g_vh_fibers.cancelled_pending_iters.fetch_add(1, std::memory_order_relaxed);
    WAIT(0);
}

int test_vicehook_fibers_stress()
{
    const auto dll_path = loaded_vicehook_dll_path();
    if (dll_path.empty())
        return fail("ViceHook.dll not loaded in stress test process");

    g_vh_fibers.a_iters.store(0);
    g_vh_fibers.b_iters.store(0);
    g_vh_fibers.c_iters.store(0);
    g_vh_fibers.cancelled_pending_iters.store(0);

    Core core(nullptr, nullptr, true);
    vise::compat::ViceHookHostAttachment vh_host(core);
    if (!vh_host.attach_from_path(dll_path))
        return fail("ViceHookHostAttachment::attach_from_path failed");

    const HMODULE mod1 = reinterpret_cast<HMODULE>(static_cast<uintptr_t>(0x1001u));
    const HMODULE mod2 = reinterpret_cast<HMODULE>(static_cast<uintptr_t>(0x1002u));
    const HMODULE mod3 = reinterpret_cast<HMODULE>(static_cast<uintptr_t>(0x1003u));

    // Null-guard checks must be safe no-ops.
    scriptRegister(nullptr, &vh_fiber_a);
    scriptRegister(mod1, nullptr);
    scriptUnregister(nullptr);

    // Register 3 active fibers + 1 fiber unregistered before its first spawn tick.
    scriptRegister(mod1, &vh_fiber_a);
    scriptRegisterAdditionalThread(mod1, &vh_fiber_b);
    scriptRegister(mod2, &vh_fiber_c);
    scriptRegister(mod3, &vh_fiber_cancelled_before_spawn);
    scriptUnregister(mod3);

    vise_vh_compat_stats_v1 stats{};
    if (!vh_host.query_stats(stats) || stats.pending_scripts != 3u || stats.active_scripts != 0u)
        return fail("expected 3 pending scripts and 0 active before first tick");

    // Tick 1 (+16ms): bridge_tick spawns A, B, C and Core runs iter 1 of each.
    if (core.dispatch(0.016) != VISE_OK)
        return fail("ViceHook fiber tick 1 failed");
    if (g_vh_fibers.a_iters.load() != 1 || g_vh_fibers.b_iters.load() != 1 ||
        g_vh_fibers.c_iters.load() != 1 || g_vh_fibers.cancelled_pending_iters.load() != 0) {
        return fail("ViceHook tick 1 fiber counts mismatch");
    }

    // Tick 2 (+20ms): A resumes (WAIT 0); B (20 < 30) & C (20 < 50) stay yielded.
    if (core.dispatch(0.020) != VISE_OK)
        return fail("ViceHook fiber tick 2 failed");
    if (g_vh_fibers.a_iters.load() != 2 || g_vh_fibers.b_iters.load() != 1 ||
        g_vh_fibers.c_iters.load() != 1) {
        return fail("ViceHook tick 2 interleaved WAIT counts mismatch");
    }

    // Tick 3 (+15ms -> 35ms total): A resumes (iter 3), B resumes (35 >= 30, iter 2), C waits (35 < 50).
    if (core.dispatch(0.015) != VISE_OK)
        return fail("ViceHook fiber tick 3 failed");
    if (g_vh_fibers.a_iters.load() != 3 || g_vh_fibers.b_iters.load() != 2 ||
        g_vh_fibers.c_iters.load() != 1) {
        return fail("ViceHook tick 3 interleaved WAIT counts mismatch");
    }

    // Tick 4 (+20ms -> 55ms total for C): A iter 4, B waits (20 < 30), C resumes (55 >= 50, iter 2).
    if (core.dispatch(0.020) != VISE_OK)
        return fail("ViceHook fiber tick 4 failed");
    if (g_vh_fibers.a_iters.load() != 4 || g_vh_fibers.b_iters.load() != 2 ||
        g_vh_fibers.c_iters.load() != 2) {
        return fail("ViceHook tick 4 interleaved WAIT counts mismatch");
    }

    // Teardown mod1 mid-flight while A and B are yielded inside WAIT(...).
    scriptUnregister(mod1);
    if (core.dispatch(0.060) != VISE_OK)
        return fail("ViceHook tick 5 after mod1 unregister failed");
    if (!vh_host.query_stats(stats) || stats.active_scripts != 1u || stats.pending_scripts != 0u)
        return fail("expected exactly 1 active script (mod2) after mod1 teardown");
    if (g_vh_fibers.a_iters.load() != 4 || g_vh_fibers.b_iters.load() != 2)
        return fail("mod1 fibers ran after scriptUnregister(mod1)");
    if (g_vh_fibers.c_iters.load() != 3)
        return fail("mod2 fiber did not continue after mod1 teardown");

    // Cleanly tear down mod2 as well.
    scriptUnregister(mod2);
    if (core.dispatch(0.060) != VISE_OK)
        return fail("ViceHook tick 6 after mod2 unregister failed");
    if (!vh_host.query_stats(stats) || stats.active_scripts != 0u || stats.pending_scripts != 0u)
        return fail("ViceHook scripts leaked after tearing down all modules");
    if (g_vh_fibers.c_iters.load() != 3)
        return fail("mod2 fiber ran after scriptUnregister(mod2)");

    vh_host.detach();
    if (core.script_count() != 0u || core.key_count() != 0u || core.hud_count() != 0u)
        return fail("Core resources leaked after ViceHook detach");
    return 0;
}

struct VhKeyStressState {
    int h1_calls = 0;
    int h2_calls = 0;
    int h3_calls = 0;
    int h4_calls = 0;
    BOOL h3_last_was_down = FALSE;
    BOOL h3_last_is_up = FALSE;
    BOOL h4_last_with_alt = FALSE;
};

VhKeyStressState g_vh_keys{};

void vh_key_h4(DWORD /*key*/, WORD /*rep*/, BYTE /*scan*/, BOOL /*ext*/,
               BOOL isWithAlt, BOOL /*wasDown*/, BOOL /*isUp*/)
{
    ++g_vh_keys.h4_calls;
    g_vh_keys.h4_last_with_alt = isWithAlt;
}

void vh_key_h2(DWORD /*key*/, WORD /*rep*/, BYTE /*scan*/, BOOL /*ext*/,
               BOOL /*alt*/, BOOL /*wasDown*/, BOOL /*isUp*/)
{
    ++g_vh_keys.h2_calls;
}

void vh_key_h1_reentrant(DWORD /*key*/, WORD /*rep*/, BYTE /*scan*/, BOOL /*ext*/,
                         BOOL /*alt*/, BOOL /*wasDown*/, BOOL /*isUp*/)
{
    ++g_vh_keys.h1_calls;
    // Mutate handler list DURING active dispatch: unregister self + peer, register new handler.
    keyboardHandlerUnregister(&vh_key_h1_reentrant);
    keyboardHandlerUnregister(&vh_key_h2);
    keyboardHandlerRegister(&vh_key_h4);
}

void vh_key_h3(DWORD /*key*/, WORD /*rep*/, BYTE /*scan*/, BOOL /*ext*/,
               BOOL /*alt*/, BOOL wasDownBefore, BOOL isUpNow)
{
    ++g_vh_keys.h3_calls;
    g_vh_keys.h3_last_was_down = wasDownBefore;
    g_vh_keys.h3_last_is_up = isUpNow;
}

int test_vicehook_keyboard_reentrant()
{
    const auto dll_path = loaded_vicehook_dll_path();
    if (dll_path.empty())
        return fail("ViceHook.dll not loaded for keyboard stress test");

    g_vh_keys = VhKeyStressState{};

    Core core(nullptr, nullptr, true);
    vise::compat::ViceHookHostAttachment vh_host(core);
    if (!vh_host.attach_from_path(dll_path))
        return fail("ViceHookHostAttachment failed for keyboard stress test");

    // Null guards + deduplication.
    keyboardHandlerRegister(nullptr);
    keyboardHandlerUnregister(nullptr);
    keyboardHandlerRegister(&vh_key_h1_reentrant);
    keyboardHandlerRegister(&vh_key_h1_reentrant); // duplicate ignored
    keyboardHandlerRegister(&vh_key_h2);
    keyboardHandlerRegister(&vh_key_h3);

    vise_vh_compat_stats_v1 stats{};
    if (!vh_host.query_stats(stats) || stats.keyboard_handlers != 3u)
        return fail("expected 3 deduplicated ViceHook keyboard handlers");

    // Event 1: key down (VK_F5 + Alt). h1 mutates registry mid-dispatch safely via snapshot.
    if (core.dispatch_key(VK_F5, true, VISE_KEY_MOD_ALT) != VISE_OK)
        return fail("dispatch_key event 1 failed");
    if (g_vh_keys.h1_calls != 1 || g_vh_keys.h3_calls != 1 || g_vh_keys.h4_calls != 0)
        return fail("unexpected handler call counts during reentrant dispatch");
    if (!vh_host.query_stats(stats) || stats.keyboard_handlers != 2u)
        return fail("expected 2 handlers (h3, h4) remaining after reentrant mutation");

    // Event 1b: duplicate non-repeat key down must be dropped (prevents flicker / double-fire).
    if (core.dispatch_key(VK_F5, true, VISE_KEY_MOD_ALT) != VISE_OK)
        return fail("dispatch_key duplicate down failed");
    if (g_vh_keys.h3_calls != 1 || g_vh_keys.h4_calls != 0)
        return fail("duplicate non-repeat key down was not suppressed");

    // Event 1c: explicit repeat while held must still deliver with was_down_before=TRUE.
    if (core.dispatch_key(VK_F5, true, VISE_KEY_MOD_ALT | VISE_KEY_MOD_REPEAT) != VISE_OK)
        return fail("dispatch_key repeat down failed");
    if (g_vh_keys.h3_calls != 2 || g_vh_keys.h4_calls != 1 ||
        g_vh_keys.h3_last_was_down != TRUE || g_vh_keys.h3_last_is_up != FALSE) {
        return fail("explicit repeat key down did not deliver expected flags");
    }

    // Event 2: key up (VK_F5 + Alt). Only h3 and h4 should fire.
    const int h2_after_event1 = g_vh_keys.h2_calls;
    if (core.dispatch_key(VK_F5, false, VISE_KEY_MOD_ALT) != VISE_OK)
        return fail("dispatch_key event 2 failed");
    if (g_vh_keys.h1_calls != 1 || g_vh_keys.h2_calls != h2_after_event1)
        return fail("unregistered keyboard handlers fired on subsequent event");
    if (g_vh_keys.h3_calls != 3 || g_vh_keys.h4_calls != 2)
        return fail("surviving/newly registered keyboard handlers did not fire on event 2");
    if (g_vh_keys.h3_last_was_down != TRUE || g_vh_keys.h3_last_is_up != TRUE ||
        g_vh_keys.h4_last_with_alt != TRUE) {
        return fail("keyboard transition flags mismatch on event 2");
    }

    // Event 2b: redundant key up while already up must be dropped.
    if (core.dispatch_key(VK_F5, false, VISE_KEY_MOD_ALT) != VISE_OK)
        return fail("dispatch_key duplicate up failed");
    if (g_vh_keys.h3_calls != 3 || g_vh_keys.h4_calls != 2)
        return fail("redundant key up was not suppressed");

    // Clean up remaining handlers and verify 0 invocations afterward.
    keyboardHandlerUnregister(&vh_key_h3);
    keyboardHandlerUnregister(&vh_key_h4);
    if (!vh_host.query_stats(stats) || stats.keyboard_handlers != 0u)
        return fail("keyboard handlers remained registered after unregister");
    if (core.dispatch_key(VK_F5, true, 0u) != VISE_OK)
        return fail("dispatch_key event 3 failed");
    if (g_vh_keys.h3_calls != 3 || g_vh_keys.h4_calls != 2)
        return fail("keyboard handlers fired after full unregistration");

    vh_host.detach();
    return 0;
}

struct VhCashMockState {
    int calls = 0;
    int64_t return_balance = 250000;
};

vise_status_t mock_vh_add_cash(void* user, NativeCallContext& ctx) noexcept
{
    auto& st = *static_cast<VhCashMockState*>(user);
    ++st.calls;
    ctx.set_return_i64(st.return_balance);
    return VISE_OK;
}

vise_status_t mock_vh_entity_vec_echo(void* /*user*/, NativeCallContext& ctx) noexcept
{
    // Expects Entity (cells 0..1) + Vector3 (cells 2..3), returns swapped Entity with packed z bits.
    const uint64_t ent_a = ctx.arg_u64(0);
    const uint64_t ent_b = ctx.arg_u64(1);
    const uint64_t vec_xy = ctx.arg_u64(2);
    const uint64_t vec_zw = ctx.arg_u64(3);
    ctx.set_return_u64(ent_a ^ vec_xy, 0);
    ctx.set_return_u64(ent_b ^ vec_zw, 1);
    return VISE_OK;
}

vise_status_t mock_vh_float_scale(void* /*user*/, NativeCallContext& ctx) noexcept
{
    const uint32_t raw = static_cast<uint32_t>(ctx.arg_u64(0) & 0xFFFFFFFFull);
    float v = 0.0f;
    std::memcpy(&v, &raw, sizeof(v));
    const float out = v * 2.5f;
    uint32_t out_raw = 0u;
    std::memcpy(&out_raw, &out, sizeof(out_raw));
    ctx.set_return_u64(out_raw, 0);
    return VISE_OK;
}

vise_status_t mock_vh_bool_not(void* /*user*/, NativeCallContext& ctx) noexcept
{
    ctx.set_return_u64((ctx.arg_u64(0) == 0u) ? 1ull : 0ull, 0);
    return VISE_OK;
}

struct VhNativeOverlayFiberCtx {
    static constexpr uint64_t kHashWeighted = 0x1020304050607080ull;
    static constexpr uint64_t kHashEntVec   = 0x2030405060708090ull;
    static constexpr uint64_t kHashFloat    = 0x30405060708090A0ull;
    static constexpr uint64_t kHashBool     = 0x405060708090A0B0ull;
    static constexpr uint64_t kHashMissing  = 0xDEADBEEFCAFEBABEull;

    NativeRegistry* registry = nullptr;
    VhCashMockState* cash_state = nullptr;
    const void* expected_base = nullptr;
    int stage = 0;
    const char* failure = nullptr;
};

VhNativeOverlayFiberCtx g_vh_native_ctx{};

void vh_natives_overlay_fiber()
{
    auto& c = g_vh_native_ctx;

    // 1. Metadata & nativeExists checks.
    if (getGameVersion() != 1794606036u || getHookVersion() != 0x002200u ||
        getGameBase() != c.expected_base) {
        c.failure = "ViceHook metadata getters mismatch";
        WAIT(0);
        return;
    }
    if (nativeExists(VhNativeOverlayFiberCtx::kHashWeighted) != TRUE ||
        nativeExists(VhNativeOverlayFiberCtx::kHashMissing) != FALSE ||
        nativeExists(0u) != FALSE) {
        c.failure = "ViceHook nativeExists mismatch";
        WAIT(0);
        return;
    }

    // 2. Raw nativeInit / nativePush64 / nativeCall roundtrip + >32 arg clamp + zero/missing hash.
    nativeInit(VhNativeOverlayFiberCtx::kHashWeighted);
    nativePush64(10u);
    nativePush64(20u);
    nativePush64(30u);
    nativePush64(40u);
    uint64_t* raw_ret = nativeCall();
    if (!raw_ret || static_cast<int64_t>(raw_ret[0]) != (10 + 40 + 90 + 160)) {
        c.failure = "raw nativeInit/nativePush64/nativeCall roundtrip mismatch";
        WAIT(0);
        return;
    }

    nativeInit(VhNativeOverlayFiberCtx::kHashWeighted);
    for (uint32_t i = 0; i < VISE_NATIVE_MAX_ARGS + 8u; ++i)
        nativePush64(1u);
    raw_ret = nativeCall();
    if (!raw_ret || static_cast<int64_t>(raw_ret[0]) != 10) {
        c.failure = "over-pushed nativePush64 did not clamp safely";
        WAIT(0);
        return;
    }

    nativeInit(0u);
    raw_ret = nativeCall();
    if (!raw_ret || raw_ret[0] != 0u) {
        c.failure = "zero-hash nativeCall must return zeroed buffer";
        WAIT(0);
        return;
    }

    nativeInit(VhNativeOverlayFiberCtx::kHashMissing);
    raw_ret = nativeCall();
    if (!raw_ret || raw_ret[0] != 0u) {
        c.failure = "missing-hash nativeCall must return zeroed buffer";
        WAIT(0);
        return;
    }

    // 3. Typed vh::invoke roundtrip (scalar, float, bool, 16-byte Entity + Vector3 marshaling).
    const int64_t sum = vh::invoke<int64_t>(
        VhNativeOverlayFiberCtx::kHashWeighted, int64_t{5}, int64_t{6}, int64_t{7}, int64_t{8});
    if (sum != (5 + 12 + 21 + 32)) {
        c.failure = "vh::invoke<int64_t> roundtrip mismatch";
        WAIT(0);
        return;
    }

    const float scaled = vh::invoke<float>(VhNativeOverlayFiberCtx::kHashFloat, 4.0f);
    if (std::fabs(scaled - 10.0f) > 0.001f) {
        c.failure = "vh::invoke<float> roundtrip mismatch";
        WAIT(0);
        return;
    }

    if (vh::invoke<bool>(VhNativeOverlayFiberCtx::kHashBool, false) != true ||
        vh::invoke<bool>(VhNativeOverlayFiberCtx::kHashBool, true) != false) {
        c.failure = "vh::invoke<bool> roundtrip mismatch";
        WAIT(0);
        return;
    }

    const Entity ent_in{0x1111222233334444ull, 0x5555666677778888ull};
    const Vector3 vec_in{1.5f, -2.5f, 3.25f, 0.0f};
    uint64_t vec_cells[2]{};
    std::memcpy(vec_cells, &vec_in, sizeof(vec_in));
    const Entity ent_out = vh::invoke<Entity>(VhNativeOverlayFiberCtx::kHashEntVec, ent_in, vec_in);
    if (ent_out.a != (ent_in.a ^ vec_cells[0]) || ent_out.b != (ent_in.b ^ vec_cells[1])) {
        c.failure = "vh::invoke 16-byte Entity + Vector3 roundtrip mismatch";
        WAIT(0);
        return;
    }

    // 4. Overlay queuing: drawRect / drawText / showNotification.
    drawRect(0.10f, 0.20f, 0.30f, 0.40f, 0x11223300u);  // alpha 0 -> ignored
    drawRect(0.10f, 0.20f, -0.10f, 0.40f, 0x112233FFu); // negative width -> ignored
    drawRect(0.10f, 0.20f, 0.30f, 0.40f, 0x445566FFu);  // valid
    drawText(nullptr, 0.1f, 0.1f, 0.02f, 0xFFFFFFFFu, 0); // null -> ignored
    drawText("Stress Banner", 0.15f, 0.25f, 0.03f, 0xFFFFFFFFu, 1); // valid
    for (int i = 0; i < 7; ++i) {
        const std::string msg = "VH Toast #" + std::to_string(i);
        showNotification(msg.c_str());
    }
    showNotification(nullptr);
    showNotification("");

    // 5. addStoryCash positive, negative refusal, and missing native.
    c.cash_state->return_balance = 500000;
    if (addStoryCash() != TRUE || c.cash_state->calls != 1) {
        c.failure = "addStoryCash positive case failed";
        WAIT(0);
        return;
    }

    c.cash_state->return_balance = -1;
    if (addStoryCash() != FALSE || c.cash_state->calls != 2) {
        c.failure = "addStoryCash refusal case did not return FALSE";
        WAIT(0);
        return;
    }

    (void)c.registry->unregister_native(vise::core::cash_native_hash);
    if (addStoryCash() != FALSE) {
        c.failure = "addStoryCash with unregistered native did not return FALSE";
        WAIT(0);
        return;
    }

    c.stage = 1;
    for (;;) {
        WAIT(100);
    }
}

int test_vicehook_natives_overlay()
{
    const auto dll_path = loaded_vicehook_dll_path();
    if (dll_path.empty())
        return fail("ViceHook.dll not loaded for native/overlay test");

    std::array<uint8_t, 128> fake_image{};
    VhCashMockState cash_state{};

    NativeRegistry registry;
    (void)registry.register_native(VhNativeOverlayFiberCtx::kHashWeighted, &mock_weighted_sum,
                                   nullptr, "MATH::WEIGHTED");
    (void)registry.register_native(VhNativeOverlayFiberCtx::kHashEntVec, &mock_vh_entity_vec_echo,
                                   nullptr, "ENTITY::ECHO");
    (void)registry.register_native(VhNativeOverlayFiberCtx::kHashFloat, &mock_vh_float_scale,
                                   nullptr, "MATH::SCALE");
    (void)registry.register_native(VhNativeOverlayFiberCtx::kHashBool, &mock_vh_bool_not, nullptr,
                                   "LOGIC::NOT");
    (void)registry.register_native(vise::core::cash_native_hash, &mock_vh_add_cash, &cash_state,
                                   vise::core::cash_native_name);

    Core core(nullptr, nullptr, true);
    core.set_native_registry(&registry);
    core.set_target_image(reinterpret_cast<uint64_t>(fake_image.data()), fake_image.size(),
                          1794606036u, "1.0.2.1");

    vise::compat::ViceHookHostAttachment vh_host(core);
    if (!vh_host.attach_from_path(dll_path))
        return fail("ViceHookHostAttachment failed for native/overlay test");

    g_vh_native_ctx = VhNativeOverlayFiberCtx{};
    g_vh_native_ctx.registry = &registry;
    g_vh_native_ctx.cash_state = &cash_state;
    g_vh_native_ctx.expected_base = fake_image.data();

    const HMODULE mod = reinterpret_cast<HMODULE>(static_cast<uintptr_t>(0x2001u));
    scriptRegister(mod, &vh_natives_overlay_fiber);

    // Tick 1 spawns and runs the fiber (invoking natives and queuing draw commands).
    if (core.dispatch(0.016) != VISE_OK)
        return fail("ViceHook native/overlay tick 1 failed");
    if (g_vh_native_ctx.failure)
        return fail(g_vh_native_ctx.failure);
    if (g_vh_native_ctx.stage != 1)
        return fail("ViceHook native/overlay fiber did not reach completion stage");

    // Tick 2 commits pending draw commands to the published frame.
    if (core.dispatch(0.016) != VISE_OK)
        return fail("ViceHook overlay commit tick failed");

    vise_vh_compat_stats_v1 stats{};
    if (!vh_host.query_stats(stats) || stats.overlay_commands != 2u ||
        stats.active_notifications != CompatOverlayState::max_notifications) {
        return fail("ViceHook overlay stats mismatch after commit");
    }

    MockHudRecorder hud_rec{};
    const auto draw_api = make_mock_draw_api(hud_rec);
    if (core.dispatch_hud(&draw_api) != VISE_OK)
        return fail("ViceHook Core::dispatch_hud failed");
    const int expected_rects = 1 + static_cast<int>(CompatOverlayState::max_notifications);
    const int expected_texts = 1 + static_cast<int>(CompatOverlayState::max_notifications);
    if (hud_rec.rect_calls != expected_rects || hud_rec.text_calls != expected_texts)
        return fail("ViceHook overlay render rect/text call counts mismatch");
    if (std::fabs(hud_rec.first_rect_x - (0.10f * 1920.0f)) > 0.5f ||
        std::fabs(hud_rec.first_rect_y - (0.20f * 1080.0f)) > 0.5f) {
        return fail("ViceHook normalized rect coordinates did not scale to viewport");
    }
    if (hud_rec.texts.empty() || hud_rec.texts[0] != "Stress Banner")
        return fail("ViceHook overlay first text mismatch");

    scriptUnregister(mod);
    (void)core.dispatch(0.016);
    vh_host.detach();
    return 0;
}

#endif // _WIN32

} // namespace

int main(int argc, char** argv)
{
    const std::string_view scenario = (argc > 1 && argv[1]) ? std::string_view(argv[1]) : "all";

    if (scenario == "all" || scenario == "shvi_abi_handshake") {
        if (int rc = test_shvi_abi_handshake(); rc != 0)
            return rc;
    }
    if (scenario == "all" || scenario == "shvi_lifecycle_stress") {
        if (int rc = test_shvi_lifecycle_stress(); rc != 0)
            return rc;
    }
#ifdef _WIN32
    if (scenario == "all" || scenario == "vicehook_keyboard_imports") {
        if (int rc = test_vicehook_keyboard_imports(); rc != 0)
            return rc;
    }
    if (scenario == "all" || scenario == "vicehook_keyboard_search") {
        if (int rc = test_vicehook_keyboard_search(); rc != 0)
            return rc;
    }
    if (scenario == "all" || scenario == "vicehook_fibers") {
        if (int rc = test_vicehook_fibers_stress(); rc != 0)
            return rc;
    }
    if (scenario == "all" || scenario == "vicehook_keyboard_reentrant") {
        if (int rc = test_vicehook_keyboard_reentrant(); rc != 0)
            return rc;
    }
    if (scenario == "all" || scenario == "vicehook_natives_overlay") {
        if (int rc = test_vicehook_natives_overlay(); rc != 0)
            return rc;
    }
    if (scenario == "all" || scenario == "vicehook_091") {
        if (int rc = test_vicehook_091(); rc != 0)
            return rc;
    }
    if (scenario == "all" || scenario == "vicehook_010") {
        if (int rc = test_vicehook_010(); rc != 0)
            return rc;
    }
    if (scenario == "all" || scenario == "vicehook_p0") {
        if (int rc = test_vicehook_p0(); rc != 0)
            return rc;
    }
    if (scenario == "all" || scenario == "vicehook_0142") {
        if (int rc = test_vicehook_0142_parity(); rc != 0)
            return rc;
    }
    if (scenario == "all" || scenario == "vicehook_0150") {
        if (int rc = test_vicehook_0150(); rc != 0)
            return rc;
    }
    if (scenario == "all" || scenario == "vicehook_overlay_layer") {
        if (int rc = test_vicehook_overlay_layer(); rc != 0)
            return rc;
    }
#endif
    return 0;
}
