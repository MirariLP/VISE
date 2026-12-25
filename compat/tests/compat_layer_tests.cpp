#include "compat_test_config.hpp"

#include "compat_overlay.hpp"

#include <shvi/shvi.hpp>
#include <vicehook/main.h>
#include <vise_compat.hpp>
#include <vise/cash.hpp>
#include <vise/compat/shvi_bridge.hpp>
#include <vise/compat/vicehook_host.hpp>
#ifdef _WIN32
#  include "plugin_binary.hpp"
#endif
#include <vise/hud_hint.hpp>
#include <vise/native_registry.hpp>
#include <vise/objective_text.hpp>
#include <vise/offline_core.hpp>
#include <vise/offline_plugin_manager.hpp>
#include <vise/ped_spawn.hpp>
#include <vise/vehicle_create.hpp>

#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

extern "C" int vise_compat_c11_header_check(void);

namespace {

using vise::compat::CompatOverlayState;
using vise::core::NativeCallContext;
using vise::core::NativeRegistry;
using vise::offline::Core;
using vise::offline::PluginManager;

int fail(const char* msg)
{
    std::fprintf(stderr, "VISE compat tests failed: %s\n", msg);
    return 1;
}

class ScopedTempDir {
public:
    ScopedTempDir() = default;
    ~ScopedTempDir()
    {
        if (!path_.empty()) {
            std::error_code ec;
            std::filesystem::remove_all(path_, ec);
        }
    }

    bool create(std::string_view prefix)
    {
        std::error_code ec;
        const auto base = std::filesystem::temp_directory_path(ec);
        if (ec)
            return false;
        const auto stamp = static_cast<unsigned long long>(
            std::chrono::steady_clock::now().time_since_epoch().count());
        for (unsigned attempt = 0; attempt < 128u; ++attempt) {
            const auto candidate =
                base / (std::string(prefix) + "-" + std::to_string(stamp) + "-" +
                        std::to_string(attempt));
            if (std::filesystem::create_directory(candidate, ec) && !ec) {
                path_ = candidate;
                return true;
            }
            ec.clear();
        }
        return false;
    }

    const std::filesystem::path& path() const noexcept { return path_; }

private:
    std::filesystem::path path_;
};

struct MockHudRecorder {
    int rect_calls = 0;
    int outline_calls = 0;
    int text_calls = 0;
    float last_rect_x = 0.0f;
    float last_rect_y = 0.0f;
    float last_rect_w = 0.0f;
    float last_rect_h = 0.0f;
    std::vector<std::string> texts;
};

void VISE_CALL mock_draw_rect(void* ctx, float x, float y, float w, float h,
                              float /*r*/, float /*g*/, float /*b*/, float /*a*/,
                              float /*rounding*/) noexcept
{
    auto& rec = *static_cast<MockHudRecorder*>(ctx);
    ++rec.rect_calls;
    rec.last_rect_x = x;
    rec.last_rect_y = y;
    rec.last_rect_w = w;
    rec.last_rect_h = h;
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
        *out_w = 100.0f;
    if (out_h)
        *out_h = 16.0f;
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

int test_overlay_unit()
{
    CompatOverlayState overlay;

    // Alpha == 0 and invalid dimensions are skipped.
    overlay.add_rect(0.1f, 0.2f, 0.3f, 0.4f, 0xFF000000u);
    overlay.add_rect(0.1f, 0.2f, -0.3f, 0.4f, 0xFF0000FFu);
    overlay.add_rect(0.1f, 0.2f, 0.5f, 0.25f, 0x112233FFu);
    overlay.add_text("Hello Overlay", 0.25f, 0.50f, 0.03f, 0xFFFFFFFFu, VISE_TEXT_ALIGN_CENTER);

    // Notifications stack up to 5.
    for (int i = 0; i < 7; ++i)
        overlay.push_notification("Toast #" + std::to_string(i), 5000);

    overlay.commit_frame();
    const auto st = overlay.stats();
    if (st.published_commands != 2u || st.pending_commands != 0u)
        return fail("overlay did not commit expected 2 draw commands");
    if (st.active_notifications != CompatOverlayState::max_notifications)
        return fail("overlay did not cap active notifications to 5");

    MockHudRecorder rec{};
    const auto draw_api = make_mock_draw_api(rec);
    overlay.render(&draw_api);
    if (rec.rect_calls != 1 + static_cast<int>(CompatOverlayState::max_notifications))
        return fail("unexpected rect draw count during overlay render");
    if (rec.text_calls != 1 + static_cast<int>(CompatOverlayState::max_notifications))
        return fail("unexpected text draw count during overlay render");
    if (rec.texts.empty() || rec.texts[0] != "Hello Overlay")
        return fail("overlay text content mismatch");

    // Texture registration against a real file + deduplication + draw_image callback + >256 textures.
    static_assert(CompatOverlayState::max_textures >= 1024u);
    static_assert(CompatOverlayState::max_draw_commands >= 8192u);

    ScopedTempDir tmp;
    if (!tmp.create("vise-compat-tex"))
        return fail("could not create temp dir for texture test");
    const auto tex_file = tmp.path() / "sample.png";
    {
        std::ofstream out(tex_file, std::ios::binary);
        out << "PNG";
    }
    int dummy_mod = 0;
    const uint32_t bad_id = overlay.register_texture(&dummy_mod, tmp.path(), "does_not_exist.png");
    if (bad_id != 0u)
        return fail("missing texture file should fail registration");
    const uint32_t good_id = overlay.register_texture(&dummy_mod, tmp.path(), "sample.png");
    if (good_id == 0u || !overlay.has_texture(good_id))
        return fail("existing texture file failed registration");
    // Repeated registration of the same normalized path must deduplicate.
    const uint32_t dup_id = overlay.register_texture(&dummy_mod, tmp.path(), "./sample.png");
    if (dup_id != good_id || overlay.stats().loaded_textures != 1u)
        return fail("duplicate texture registration did not deduplicate");

    // Verify draw_image callback preserves h == 0.0f for aspect-ratio auto height,
    // and offline fallback still renders an outline when draw_image_cb is null.
    overlay.begin_frame();
    if (!overlay.add_image(good_id, 0.1f, 0.2f, 0.25f, 0.0f, 0xFFFFFF80u))
        return fail("add_image failed for auto-height image");
    if (!overlay.add_image(good_id, 0.3f, 0.4f, 0.20f, 0.15f, 0xFFFFFFFFu))
        return fail("add_image failed for explicit-height image");
    overlay.commit_frame();

    struct ImageCall {
        std::string path;
        float x, y, w, h, r, g, b, a;
    };
    struct ImageRecorder {
        std::vector<ImageCall> calls;
    } img_rec{};
    const auto record_img = [](void* ctx, vise_str_view_t utf8_path,
                               float x, float y, float w, float h,
                               float r, float g, float b, float a) -> int {
        auto& ir = *static_cast<ImageRecorder*>(ctx);
        ir.calls.push_back(ImageCall{
            utf8_path.data ? std::string(utf8_path.data, utf8_path.len) : std::string{},
            x, y, w, h, r, g, b, a});
        return 1;
    };
    MockHudRecorder img_hud{};
    const auto img_draw_api = make_mock_draw_api(img_hud);
    overlay.render(&img_draw_api, record_img, &img_rec);
    if (img_rec.calls.size() != 2u || img_hud.outline_calls != 0)
        return fail("draw_image callback was not used exclusively when provided");
    if (img_rec.calls[0].path.find("sample.png") == std::string::npos ||
        std::fabs(img_rec.calls[0].x - (0.1f * 1920.0f)) > 0.5f ||
        std::fabs(img_rec.calls[0].y - (0.2f * 1080.0f)) > 0.5f ||
        std::fabs(img_rec.calls[0].w - (0.25f * 1920.0f)) > 0.5f ||
        img_rec.calls[0].h != 0.0f) {
        return fail("auto-height draw_image callback did not preserve h == 0.0f");
    }
    if (std::fabs(img_rec.calls[1].w - (0.20f * 1920.0f)) > 0.5f ||
        std::fabs(img_rec.calls[1].h - (0.15f * 1080.0f)) > 0.5f) {
        return fail("explicit-height draw_image callback dimensions mismatch");
    }

    // Offline fallback without draw_image callback renders placeholder outlines.
    MockHudRecorder offline_hud{};
    const auto offline_draw_api = make_mock_draw_api(offline_hud);
    overlay.render(&offline_draw_api);
    if (offline_hud.outline_calls != 2)
        return fail("offline render without draw_image callback did not draw fallback outlines");

    // Verify >256 textures can be registered (Kerosene loads 200+ glyphs + theme art).
    for (int i = 0; i < 300; ++i) {
        const std::string fname = "glyph_" + std::to_string(i) + ".png";
        {
            std::ofstream out(tmp.path() / fname, std::ios::binary);
            out << "PNG";
        }
        if (overlay.register_texture(&dummy_mod, tmp.path(), fname) == 0u)
            return fail("failed to register >256 textures in CompatOverlayState");
    }
    if (overlay.stats().loaded_textures != 301u)
        return fail("loaded_textures count mismatch after registering 301 textures");

    overlay.unregister_module_textures(&dummy_mod);
    if (overlay.has_texture(good_id) || overlay.stats().loaded_textures != 0u)
        return fail("unregister_module_textures did not remove all module textures");

    return 0;
}

vise_status_t dummy_native(void* /*user*/, NativeCallContext& ctx) noexcept
{
    ctx.set_return_i32(7);
    return VISE_OK;
}

int test_joaat_registry()
{
    NativeRegistry reg;
    if (reg.register_native(0xAAAABBBBCCCCDDDDull, &dummy_native, nullptr,
                            "CLOCK::GET_CLOCK_HOURS") != VISE_OK) {
        return fail("failed to register CLOCK::GET_CLOCK_HOURS");
    }
    const auto by_full = reg.find_hash_by_joaat(vise::core::joaat("CLOCK::GET_CLOCK_HOURS"));
    const auto by_bare = reg.find_hash_by_joaat(vise::core::joaat("GET_CLOCK_HOURS"));
    const auto by_lower = reg.find_hash_by_joaat(vise::core::joaat("get_clock_hours"));
    if (!by_full || *by_full != 0xAAAABBBBCCCCDDDDull)
        return fail("find_hash_by_joaat failed for full namespace name");
    if (!by_bare || *by_bare != 0xAAAABBBBCCCCDDDDull)
        return fail("find_hash_by_joaat failed for bare native name");
    if (!by_lower || *by_lower != 0xAAAABBBBCCCCDDDDull)
        return fail("find_hash_by_joaat failed for lowercase bare native name");

    if (reg.unregister_native(0xAAAABBBBCCCCDDDDull) != VISE_OK)
        return fail("failed to unregister native");
    if (reg.find_hash_by_joaat(vise::core::joaat("GET_CLOCK_HOURS")).has_value())
        return fail("stale bare JOAAT entry remained after unregister");
    return 0;
}

int test_sdk_headers()
{
    static_assert(sizeof(Entity) == 16);
    static_assert(sizeof(Vector3) == 16);
    static_assert(sizeof(VhPad) == 12);
    static_assert(sizeof(shvi_entity_ref) == 16);
    static_assert(SHVI_ABI_MAJOR == 1 && SHVI_ABI_MINOR == 14);
    static_assert(vise::compat::engine_hash("STRING_HASH") == shvi::sdk::EngineHash("STRING_HASH"));

    const auto& tbl = vise::compat::ShviPluginBridge::api_table();
    if (!shvi_api_compatible(&tbl))
        return fail("ShviPluginBridge api_table failed shvi_api_compatible");
    if (!SHVI_API_HAS(&tbl, game_unhook))
        return fail("SHVI_API_HAS(game_unhook) failed on ABI 1.14 table");
    if (vise_compat_c11_header_check() != 0)
        return fail("C11 compat header check failed");
    return 0;
}

struct MockShviStateMirror {
    int load_called;
    int unload_called;
    int abi_compatible;
    int game_name_ok;
    uint32_t game_build;
    int is_blocked;
    int tick_count;
    int fiber_iterations;
    int owner_tick_ok;
    int exists_bare;
    int exists_missing;
    int32_t clock_hours;
    int64_t add_result;
    uint32_t string_hash_result;
    int subtitle_rc;
    int help_rc;
    uint64_t help_id;
    int ped_rc;
    int key_events;
    uint32_t last_vk;
    int last_down;
    int present_dup_rc;
    int present_unreg_rc;
    int game_find_unique_ok;
    uint32_t game_find_unique_matches;
    int game_find_dup_null;
    uint32_t game_find_dup_matches;
    int game_call_ok;
    uint64_t game_call_result;
    int game_call_fault_rc;
    int notify_rc;
    int input_block_rc;
};

struct NativeCounters {
    int subtitle_calls = 0;
    int help_calls = 0;
    int ped_calls = 0;
    int veh_calls = 0;
    int cash_calls = 0;
    std::string last_subtitle;
    std::string last_help;
};

vise_status_t mock_get_clock_hours(void* /*user*/, NativeCallContext& ctx) noexcept
{
    ctx.set_return_i32(14);
    return VISE_OK;
}

vise_status_t mock_add_two(void* /*user*/, NativeCallContext& ctx) noexcept
{
    ctx.set_return_i64(ctx.arg_i64(0) + ctx.arg_i64(1));
    return VISE_OK;
}

#ifdef _WIN32
vise_status_t mock_get_entity(void* /*user*/, NativeCallContext& ctx) noexcept
{
    ctx.set_return_u64(0x1122334455667788ull, 0);
    ctx.set_return_u64(0x99AABBCCDDEEFF00ull, 1);
    return VISE_OK;
}
#endif

vise_status_t mock_show_objective(void* user, NativeCallContext& ctx) noexcept
{
    auto& c = *static_cast<NativeCounters*>(user);
    ++c.subtitle_calls;
    if (const auto* text = static_cast<const char*>(ctx.arg_ptr(0)))
        c.last_subtitle = text;
    ctx.set_return_i32(1);
    return VISE_OK;
}

vise_status_t mock_show_hint(void* user, NativeCallContext& ctx) noexcept
{
    auto& c = *static_cast<NativeCounters*>(user);
    ++c.help_calls;
    if (const auto* text = static_cast<const char*>(ctx.arg_ptr(1)))
        c.last_help = text;
    ctx.set_return_u64(9001u);
    return VISE_OK;
}

vise_status_t mock_create_ped(void* user, NativeCallContext& ctx) noexcept
{
    auto& c = *static_cast<NativeCounters*>(user);
    ++c.ped_calls;
    ctx.set_return_u64(0x5555000000000001ull, 0);
    ctx.set_return_u64(0x5555000000000002ull, 1);
    return VISE_OK;
}

#ifdef _WIN32
vise_status_t mock_create_vehicle(void* user, NativeCallContext& ctx) noexcept
{
    auto& c = *static_cast<NativeCounters*>(user);
    ++c.veh_calls;
    ctx.set_return_i32(1);
    return VISE_OK;
}

vise_status_t mock_add_cash(void* user, NativeCallContext& ctx) noexcept
{
    auto& c = *static_cast<NativeCounters*>(user);
    ++c.cash_calls;
    ctx.set_return_i64(250000);
    return VISE_OK;
}
#endif

int test_shvi_asi_integration()
{
    ScopedTempDir tmp;
    if (!tmp.create("vise-compat-shvi-test"))
        return fail("could not create temp dir for SHVI integration test");

    const auto plugin_dest = tmp.path() / "01-mock-shvi.asi";
    std::error_code ec;
    if (!std::filesystem::copy_file(std::filesystem::path(mock_shvi_fixture_path), plugin_dest,
                                    std::filesystem::copy_options::overwrite_existing, ec) ||
        ec) {
        return fail("could not copy mock SHVI fixture");
    }

    // Synthetic in-memory target image containing one unique pattern and two duplicates.
    std::array<uint8_t, 256> fake_image{};
    fake_image.fill(0x90u);
    fake_image[32] = 0xDEu;
    fake_image[33] = 0xADu;
    fake_image[34] = 0x42u;
    fake_image[35] = 0xBEu;
    fake_image[36] = 0xEFu;
    fake_image[80] = 0xAAu;
    fake_image[81] = 0xBBu;
    fake_image[82] = 0xCCu;
    fake_image[140] = 0xAAu;
    fake_image[141] = 0xBBu;
    fake_image[142] = 0xCCu;

    NativeCounters counters{};
    NativeRegistry registry;
    (void)registry.register_native(0x0101010101010101ull, &mock_get_clock_hours, nullptr,
                                   "CLOCK::GET_CLOCK_HOURS");
    (void)registry.register_native(0x1122334455667788ull, &mock_add_two, nullptr, "MATH::ADD_TWO");
    (void)registry.register_native(vise::core::objective_show_native_hash, &mock_show_objective,
                                   &counters, vise::core::objective_show_native_name);
    (void)registry.register_native(vise::core::hud_hint_native_hash, &mock_show_hint, &counters,
                                   vise::core::hud_hint_native_name);
    (void)registry.register_native(vise::core::ped_spawn_native_hash, &mock_create_ped, &counters,
                                   vise::core::ped_spawn_native_name);

    Core core(nullptr, nullptr, true);
    core.set_native_registry(&registry);
    core.set_target_image(reinterpret_cast<uint64_t>(fake_image.data()), fake_image.size(),
                          1794606036u, "1.0.2.1");

    PluginManager manager(core, {.shadow_copy = true});
    const auto report = manager.load_directory(tmp.path());
    if (report.loaded != 1u || !report.plain.empty() || !report.failures.empty())
        return fail("expected mock SHVI .asi to load as 1 managed plugin with 0 plain/failures");

    using GetStateFn = const MockShviStateMirror* (*)();
    const auto get_state = manager.find_loaded_symbol<GetStateFn>("mock_shvi_get_state");
    if (!get_state)
        return fail("could not locate mock_shvi_get_state export on loaded SHVI plugin");

    // Tick 1: starts fiber, runs iteration 1, yields 50ms.
    if (core.dispatch(0.016) != VISE_OK)
        return fail("Core::dispatch tick 1 failed");
    // Tick 2 (+20ms): fiber still waiting; tick callback increments again.
    if (core.dispatch(0.020) != VISE_OK)
        return fail("Core::dispatch tick 2 failed");
    // Tick 3 (+40ms -> total 60ms >= 50ms): fiber resumes for iteration 2!
    if (core.dispatch(0.040) != VISE_OK)
        return fail("Core::dispatch tick 3 failed");

    // Dispatch keyboard events.
    if (core.dispatch_key(0x73u /* VK_F4 */, true, 0u) != VISE_OK ||
        core.dispatch_key(0x73u /* VK_F4 */, false, 0u) != VISE_OK) {
        return fail("Core::dispatch_key failed");
    }

    // Dispatch HUD draw to verify UI_DRAW_RECT / UI_DRAW_TEXT / notify rendering.
    MockHudRecorder hud_rec{};
    const auto draw_api = make_mock_draw_api(hud_rec);
    if (core.dispatch_hud(&draw_api) != VISE_OK)
        return fail("Core::dispatch_hud failed");

    const MockShviStateMirror* st = get_state();
    if (!st)
        return fail("mock_shvi_get_state returned null");
    if (st->load_called != 1 || st->abi_compatible != 1 || st->game_name_ok != 1 ||
        st->game_build != 1794606036u || st->is_blocked != 0) {
        return fail("SHVI plugin load metadata check failed");
    }
    if (st->tick_count != 3)
        return fail("SHVI tick_register did not run 3 times");
    if (st->fiber_iterations != 2)
        return fail("SHVI fiber wait(50) did not resume cleanly on tick 3");
    if (st->owner_tick_ok != 1 || st->exists_bare != 1 || st->exists_missing != 0)
        return fail("SHVI owner_tick or native_exists check failed");
    if (st->clock_hours != 14 || st->add_result != 42)
        return fail("SHVI native invocation result mismatch");
    if (st->string_hash_result != vise::core::joaat("player_zero"))
        return fail("SHVI pure STRING_HASH fallback mismatch");
    if (st->subtitle_rc != SHVI_OK || counters.subtitle_calls != 1 ||
        counters.last_subtitle != "Mock Objective") {
        return fail("SHVI hud_subtitle_show bridge failed");
    }
    if (st->help_rc != SHVI_OK || st->help_id != 9001u || counters.help_calls != 1 ||
        counters.last_help != "Mock Help") {
        return fail("SHVI hud_help_show bridge failed");
    }
    if (st->ped_rc != SHVI_OK || counters.ped_calls != 1)
        return fail("SHVI ped_create bridge failed");
    if (st->key_events != 2 || st->last_vk != 0x73u || st->last_down != 0)
        return fail("SHVI keyboard_register did not receive expected key transitions");
    if (st->present_dup_rc != SHVI_E_INVALID_ARG || st->present_unreg_rc != SHVI_OK)
        return fail("SHVI present_register/unregister contract failed");
    if (st->game_find_unique_ok != 1 || st->game_find_unique_matches != 1u ||
        st->game_find_dup_null != 1 || st->game_find_dup_matches != 2u) {
        return fail("SHVI game_find unique/duplicate pattern scan failed");
    }
    if (st->game_call_ok != 1 || st->game_call_result != 42ull ||
        st->game_call_fault_rc != SHVI_E_FAILED) {
        return fail("SHVI game_call valid or fault-guarded check failed");
    }
    if (st->notify_rc != SHVI_OK || st->input_block_rc != SHVI_OK)
        return fail("SHVI notify or input_block check failed");
    if (hud_rec.rect_calls < 1 || hud_rec.text_calls < 1)
        return fail("SHVI UI_DRAW_RECT / UI_DRAW_TEXT / notify did not render via VISE HUD");

    // Verify clean unload invokes shvi_plugin_unload.
    manager.unload_all();
    if (core.script_count() != 0u || core.key_count() != 0u || core.hud_count() != 0u)
        return fail("SHVI unload did not clean up Core resources");
    return 0;
}

#if defined(_WIN32)
struct MockViceHookStateMirror {
    int attach_called;
    int detach_called;
    int primary_iterations;
    int aux_iterations;
    uint32_t game_version;
    uint32_t hook_version;
    int game_base_nonnull;
    int native_exists_known;
    int native_exists_unknown;
    int64_t add_result;
    Entity entity_result;
    int spawn_veh_ok;
    int spawn_ped_ok;
    int add_cash_ok;
    int flow_rc;
    int flow_wrote_msg;
    int key_events;
    DWORD last_key;
    BOOL last_was_down;
    BOOL last_is_up;
    BOOL last_with_alt;
    BOOL last_extended;
    int on_load_calls;
    uint64_t on_load_native;
};

int test_vicehook_coexistence()
{
    ScopedTempDir tmp;
    if (!tmp.create("vise-compat-coexistence"))
        return fail("could not create ViceHook coexistence test directory");
    const auto plugins = tmp.path() / "plugins";
    const auto mods = tmp.path() / "mods";
    const auto external = mods / "ViceHook.dll";
    std::filesystem::create_directory(plugins);
    std::filesystem::create_directory(mods);
    std::filesystem::copy_file(vicehook_dll_path, tmp.path() / "ViceHook.dll");
    std::filesystem::copy_file(mock_importer_path, plugins / "first.asi");
    std::filesystem::copy_file(mock_importer_path, plugins / "second.dll");
    std::filesystem::copy_file(mock_importer_path, plugins / "resident.asi");
    std::filesystem::copy_file(mock_importer_path, mods / "resident.asi");
    std::filesystem::copy_file(mock_shvi_fixture_path, plugins / "helper.dll");

    int messages = 0;
    Core core([](void* ctx, vise_log_level_t level, vise_str_view_t text) noexcept {
        if (level == VISE_LOG_INFO && std::string_view(text.data, text.len).find(
                "delegating ViceHook mod imports") != std::string_view::npos)
            ++*static_cast<int*>(ctx);
    }, &messages);
    vise::compat::ViceHookHostAttachment host(core);
    vise::compat::LoadedViceHook loaded;
    const auto prepare = [&] {
        return loaded.prepare(core, [&] { return host.attach_from_path(tmp.path() / "ViceHook.dll"); });
    };

    std::filesystem::copy_file(mock_shvi_fixture_path, external);
    {
        OfflineModule stub(external);
        PluginManager manager(core, {.prepare_vicehook = prepare});
        const auto result = manager.load_plugin(plugins / "first.asi");
        if (!stub.loaded() || result.status != VISE_ERR_UNAVAILABLE ||
            result.message.find("no compatible ViceHook.dll") == std::string::npos ||
            host.attached() || GetModuleHandleW(L"first.asi"))
            return fail("broken ViceHook provider was not rejected before loading the plugin");
    }
    std::filesystem::copy_file(mock_upstream_path, external,
                               std::filesystem::copy_options::overwrite_existing);
    OfflineModule upstream(external);
    const auto version = upstream.symbol<void (*)(uint32_t)>("setVersion");
    const auto registered = upstream.symbol<int (*)()>("registrations");
    const auto notifications = upstream.symbol<int (*)()>("onLoads");
    if (!version || !registered || !notifications)
        return fail("upstream test provider unavailable");
    version(0);
    if (prepare() != PluginManager::ViceHookProvider::unavailable)
        return fail("invalid ViceHook version accepted");
    version(0x001e00u);
    OfflineModule resident(mods / "resident.asi");
    if (!resident.loaded() || registered() != 1)
        return fail("could not stage resident ViceHook importer");

    PluginManager manager(core, {.watch = true, .prepare_vicehook = prepare});
    const auto report = manager.load_directory(plugins);
    if (report.plain.size() != 2 || !report.failures.empty() || report.excluded.size() != 1 ||
        report.excluded.front().filename != "resident.asi" || manager.has_vicehook_plugins() ||
        messages != 1 || host.attached() || GetModuleHandleW(L"helper.dll") ||
        registered() != 3 || notifications() != 2)
        return fail("upstream ViceHook imports, notifications or duplicate exclusion failed");
    const auto incompatible = plugins / "incompatible.asi";
    std::filesystem::copy_file(mock_vicehook_fixture_path, incompatible);
    const auto rejected = manager.load_plugin(incompatible);
    if (rejected.status != VISE_ERR_UNAVAILABLE ||
        (rejected.message.find("ordinal") == std::string::npos &&
         rejected.message.find("lacks required export") == std::string::npos) ||
        GetModuleHandleW(L"incompatible.asi"))
        return fail("unsafe ViceHook imports were not rejected before LoadLibrary");
    manager.reload_vicehook();
    manager.unload_all();
    if (registered() != 1 || notifications() != 2 || !GetModuleHandleW(L"resident.asi"))
        return fail("VISE reload or shutdown interfered with an upstream plugin");
    return 0;
}

int test_vicehook_asi_integration()
{
    ScopedTempDir tmp;
    if (!tmp.create("vise-compat-vh-test"))
        return fail("could not create temp dir for ViceHook integration test");

    const auto root_dir = tmp.path();
    const auto plugins_dir = root_dir / "plugins";
    std::error_code ec;
    if (!std::filesystem::create_directory(plugins_dir, ec) || ec)
        return fail("could not create plugins subdir for ViceHook test");

    // Place ViceHook.dll in VISE root (NOT inside plugins/) to test parent resolution & preload.
    const auto vh_dll_dest = root_dir / "ViceHook.dll";
    const auto vh_asi_dest = plugins_dir / "01-mock-vicehook.asi";
    if (!std::filesystem::copy_file(std::filesystem::path(vicehook_dll_path), vh_dll_dest,
                                    std::filesystem::copy_options::overwrite_existing, ec) ||
        ec) {
        return fail("could not copy ViceHook.dll into test root");
    }
    if (!std::filesystem::copy_file(std::filesystem::path(mock_vicehook_fixture_path), vh_asi_dest,
                                    std::filesystem::copy_options::overwrite_existing, ec) ||
        ec) {
        return fail("could not copy mock ViceHook .asi into plugins dir");
    }

    std::array<uint8_t, 64> fake_image{};
    NativeCounters counters{};
    NativeRegistry registry;
    (void)registry.register_native(0x1122334455667788ull, &mock_add_two, nullptr, "MATH::ADD_TWO");
    (void)registry.register_native(0x2233445566778899ull, &mock_get_entity, nullptr,
                                   "ENTITY::GET_MOCK_ENTITY");
    (void)registry.register_native(vise::core::vehicle_create_native_hash, &mock_create_vehicle,
                                   &counters, vise::core::vehicle_create_native_name);
    (void)registry.register_native(vise::core::ped_spawn_native_hash, &mock_create_ped, &counters,
                                   vise::core::ped_spawn_native_name);
    (void)registry.register_native(vise::core::cash_native_hash, &mock_add_cash, &counters,
                                   vise::core::cash_native_name);

    Core core(nullptr, nullptr, true);
    core.set_native_registry(&registry);
    core.set_target_image(reinterpret_cast<uint64_t>(fake_image.data()), fake_image.size(),
                          1794606036u, "1.0.2.1");

    if (vise::offline::detail::inspect_vicehook_binary(vh_dll_dest) !=
            vise::offline::detail::ViceHookBinary::vise_bridge ||
        !vise::offline::detail::imports_vicehook(vh_asi_dest, vh_asi_dest)) {
        return fail("ViceHook PE detection did not recognize the bundled bridge and importer");
    }

    vise::compat::ViceHookHostAttachment vh_host(core);
    const auto renamed = root_dir / "RenamedHook.dll";
    if (!std::filesystem::copy_file(vh_dll_dest, renamed, ec) || vh_host.attach_from_path(renamed))
        return fail("ViceHook host accepted a renamed bridge");
    const auto mods_dir = root_dir / "mods";
    const auto external_path = mods_dir / "ViceHook.dll";
    if (!std::filesystem::create_directory(mods_dir, ec) ||
        !std::filesystem::copy_file(std::filesystem::path(mock_shvi_fixture_path), external_path, ec)) {
        return fail("could not stage a foreign DLL for the ViceHook basename guard");
    }
    {
        const OfflineModule external(external_path);
        if (!external.loaded() || !vise::compat::is_external_vicehook_loaded_in_process() ||
            vh_host.attach_from_search_dirs({root_dir, plugins_dir})) {
            return fail("ViceHook host did not defer to a foreign module with the same basename");
        }
    }
    vise::compat::LoadedViceHook loaded;
    if (loaded.prepare(core, [&] { return vh_host.attach_from_search_dirs({root_dir, plugins_dir}); })
            != PluginManager::ViceHookProvider::bridge ||
        loaded.probe() != vise::compat::LoadedViceHook::Kind::bridge)
        return fail("ViceHookHostAttachment failed to attach ViceHook.dll");
    {
        const OfflineModule external(external_path);
        if (!external.loaded() || !vise::compat::is_external_vicehook_loaded_in_process())
            return fail("ViceHook basename guard missed a second DLL loaded by full path");
    }

    {
        const auto& control = vh_host.control();
        PluginManager manager(core, {
            .prepare_vicehook = [] { return PluginManager::ViceHookProvider::bridge; },
            .record_load = [&](const auto& result) {
                control.record_plugin({result.plugin_name.data(), result.plugin_name.size()},
                                      static_cast<uint32_t>(result.os_error));
            },
            .vicehook_on_load = control.on_load,
            .vicehook_before_unload = control.before_unload,
        });
        if (manager.has_vicehook_plugins())
            return fail("empty manager reported a ViceHook consumer");
        const auto report = manager.load_directory(plugins_dir);
        if (!manager.has_vicehook_plugins())
            return fail("loaded plain ViceHook .asi was not counted as an overlay consumer");
        if (!report.failures.empty() || report.plain.size() != 1u)
            return fail("expected mock ViceHook .asi to load cleanly without failures");

        HMODULE mod = GetModuleHandleW(L"01-mock-vicehook.asi");
        if (!mod)
            return fail("mock ViceHook .asi handle not found in process");
        using GetStateFn = const MockViceHookStateMirror* (*)();
        const auto get_state =
            reinterpret_cast<GetStateFn>(GetProcAddress(mod, "mock_vh_get_state"));
        if (!get_state)
            return fail("mock_vh_get_state export missing");

        // Tick 1: bridge_tick spawns both fibers; Core runs both in the same tick!
        if (core.dispatch(0.016) != VISE_OK)
            return fail("ViceHook tick 1 failed");
        // Tick 2 (+20ms): aux_main resumes (WAIT(0)), primary_main still waiting (WAIT(40)).
        if (core.dispatch(0.020) != VISE_OK)
            return fail("ViceHook tick 2 failed");
        // Tick 3 (+25ms -> total 45ms >= 40ms): primary_main resumes!
        if (core.dispatch(0.025) != VISE_OK)
            return fail("ViceHook tick 3 failed");

        // Dispatch key down (VK_RIGHT extended + Alt) then key up.
        if (core.dispatch_key(VK_RIGHT, true, VISE_KEY_MOD_ALT) != VISE_OK ||
            core.dispatch_key(VK_RIGHT, false, VISE_KEY_MOD_ALT) != VISE_OK) {
            return fail("Core::dispatch_key failed for ViceHook");
        }

        // Verify HUD draw commands from drawRect / drawText / showNotification.
        MockHudRecorder hud_rec{};
        const auto draw_api = make_mock_draw_api(hud_rec);
        if (core.dispatch_hud(&draw_api) != VISE_OK)
            return fail("Core::dispatch_hud failed for ViceHook");

        const MockViceHookStateMirror* st = get_state();
        if (!st)
            return fail("mock_vh_get_state returned null");
        if (st->attach_called != 1)
            return fail("ViceHook DllMain attach not recorded");
        if (st->on_load_calls != 1 || st->on_load_native != 0)
            return fail("ViceHookOnLoad did not run once with native calls refused");
        if (st->primary_iterations != 2 || st->aux_iterations != 3)
            return fail("ViceHook fiber scheduling counts mismatch");
        if (st->game_version != 1794606036u || st->hook_version != 0x001E00u ||
            st->game_base_nonnull != 1) {
            return fail("ViceHook metadata getters mismatch");
        }
        if (st->native_exists_known != 1 || st->native_exists_unknown != 0)
            return fail("ViceHook nativeExists mismatch");
        if (st->add_result != 334 ||
            st->entity_result.a != 0x1122334455667788ull ||
            st->entity_result.b != 0x99AABBCCDDEEFF00ull) {
            return fail("ViceHook native invocation or 16-byte Entity return mismatch");
        }
        if (st->spawn_veh_ok != 1 || counters.veh_calls != 1 ||
            st->spawn_ped_ok != 1 || counters.ped_calls != 1 ||
            st->add_cash_ok != 1 || counters.cash_calls != 1) {
            return fail("ViceHook spawnVehicle/spawnPed/addStoryCash bridge failed");
        }
        if (st->flow_rc != 0 || st->flow_wrote_msg != 1)
            return fail("ViceHook flowRun unavailable-host diagnostics failed");
        if (st->key_events != 2 || st->last_key != VK_RIGHT || st->last_was_down != TRUE ||
            st->last_is_up != TRUE || st->last_with_alt != TRUE || st->last_extended != TRUE) {
            return fail("ViceHook KeyboardHandler transition fields mismatch");
        }
        if (hud_rec.rect_calls < 1 || hud_rec.text_calls < 1)
            return fail("ViceHook overlay commands did not render via VISE HUD");

        vise_vh_compat_stats_v1 stats{};
        if (!vh_host.query_stats(stats) || stats.host_attached != 1u || stats.active_scripts != 2u ||
            stats.keyboard_handlers != 1u) {
            return fail("ViceHook stats did not reflect 2 active scripts and 1 key handler");
        }

        manager.reload_vicehook();
        mod = GetModuleHandleW(L"01-mock-vicehook.asi");
        const auto reloaded = reinterpret_cast<GetStateFn>(
            mod ? GetProcAddress(mod, "mock_vh_get_state") : nullptr);
        if (!reloaded || reloaded()->on_load_calls != 1 || reloaded()->primary_iterations != 0 ||
            core.dispatch(0.016) != VISE_OK || reloaded()->primary_iterations != 1 ||
            !vh_host.query_stats(stats) || stats.active_scripts != 2u || stats.keyboard_handlers != 1u)
            return fail("ViceHook reload did not replace the script generation");

        // Unload .asi -> before_unload synchronously cancels module fibers before FreeLibrary.
        manager.unload_all();
        if (manager.has_vicehook_plugins())
            return fail("unloaded manager retained a ViceHook overlay consumer");
        if (core.script_count() != 0u)
            return fail("ViceHook before_unload left live fibers registered across FreeLibrary");
        if (!vh_host.query_stats(stats) || stats.active_scripts != 0u ||
            stats.keyboard_handlers != 0u) {
            return fail("ViceHook scripts or keyboard handlers leaked immediately after unload");
        }
        // Next tick stays clean with no stale fibers left to drain.
        if (core.dispatch(0.016) != VISE_OK)
            return fail("post-unload ViceHook dispatch failed");
    }

    vh_host.detach();
    if (core.script_count() != 0u || core.key_count() != 0u || core.hud_count() != 0u)
        return fail("ViceHook detach left Core resources behind");
    return 0;
}
#endif

} // namespace

int main(int argc, char** argv)
{
    const std::string_view scenario = (argc > 1 && argv[1]) ? std::string_view(argv[1]) : "all";

    if (scenario == "all" || scenario == "overlay") {
        if (int rc = test_overlay_unit(); rc != 0)
            return rc;
    }
    if (scenario == "all" || scenario == "joaat_registry") {
        if (int rc = test_joaat_registry(); rc != 0)
            return rc;
    }
    if (scenario == "all" || scenario == "sdk_headers") {
        if (int rc = test_sdk_headers(); rc != 0)
            return rc;
    }
    if (scenario == "all" || scenario == "shvi_asi") {
        if (int rc = test_shvi_asi_integration(); rc != 0)
            return rc;
    }
#if defined(_WIN32)
    if (scenario == "all" || scenario == "vicehook_coexistence") {
        if (int rc = test_vicehook_coexistence(); rc != 0)
            return rc;
    }
    if (scenario == "all" || scenario == "vicehook_asi") {
        if (int rc = test_vicehook_asi_integration(); rc != 0)
            return rc;
    }
#endif
    return 0;
}
