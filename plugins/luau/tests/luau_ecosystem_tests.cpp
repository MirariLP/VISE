#include <vise/anim_pose.hpp>
#include <vise/clothing_inventory.hpp>
#include <vise/game_ui_runtime.hpp>
#include <vise/mod_package.hpp>
#include <vise/subtitle.hpp>
#include <vise/weapon_register.hpp>
#include <vise/game_input_pad.hpp>
#include <vise/offline_core.hpp>
#include <vise/text_labels.hpp>
#include <vise.hpp>
#include <vise_luau.h>
#include <vise_story.hpp>

#include "../src/anim_runtime.hpp"
#include "../src/directory_watch.hpp"
#include "../src/guarded_read.hpp"
#include "../src/input_keys.hpp"
#include "../src/input_pad.hpp"
#include "../src/linux_evdev_input.hpp"
#include "../src/luau_config.hpp"
#include "../src/package_watch.hpp"
#include "../src/opus_audio.hpp"
#include "../src/storage.hpp"
#include "../src/vehicle_addons.hpp"
#include "../src/weapon_catalog_runtime.hpp"
#include <vise/offline_plugin.hpp>
#include "luau_ecosystem_config.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>
#if !defined(_WIN32)
#include <unistd.h>
#endif
#if defined(__linux__)
#include <cerrno>
#include <cstddef>
#include <cstdlib>
#include <fcntl.h>
#include <linux/filter.h>
#include <linux/input.h>
#include <sys/stat.h>
#include <linux/seccomp.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <sys/uio.h>
#include <sys/wait.h>
#endif

namespace {

using vise::offline::Core;

#define CHECK(condition) do { \
    if (!(condition)) { \
        std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __func__, __LINE__, #condition); \
        return false; \
    } \
} while (false)

struct Logs {
    std::vector<std::string> infos;
    std::vector<std::string> warns;
    std::vector<std::string> errors;
    unsigned reload_failures = 0;
    unsigned tick_failures = 0;
    unsigned ui_failures = 0;
    unsigned event_failures = 0;
    unsigned timer_failures = 0;
    unsigned unload_failures = 0;

    std::string_view last_info() const noexcept
    {
        return infos.empty() ? std::string_view{} : std::string_view(infos.back());
    }

    static void write(void* ctx, vise_log_level_t level, vise_str_view_t message) noexcept
    {
        auto& self = *static_cast<Logs*>(ctx);
        const auto text = vise::view(message);
        if (level == VISE_LOG_INFO) {
            self.infos.emplace_back(text);
        } else if (level == VISE_LOG_WARN) {
            self.warns.emplace_back(text);
        } else if (level == VISE_LOG_ERROR) {
            self.errors.emplace_back(text);
            if (text.starts_with("Luau reload rejected"))
                ++self.reload_failures;
            else if (text.starts_with("Luau tick failed"))
                ++self.tick_failures;
            else if (text.starts_with("Luau UI failed"))
                ++self.ui_failures;
            else if (text.starts_with("Luau event handler failed"))
                ++self.event_failures;
            else if (text.starts_with("Luau timer failed"))
                ++self.timer_failures;
            else if (text.starts_with("Luau unload failed"))
                ++self.unload_failures;
        }
        std::fwrite(text.data(), 1, text.size(), stdout);
        std::fputc('\n', stdout);
    }
};

struct Host {
    Logs logs;
    OfflineModule module{luau_plugin_path};
    Core core;

    explicit Host(bool overlay_enabled = true) : core(Logs::write, &logs, overlay_enabled) {}
    Core::Plugin plugin{core};
    vise_plugin_entry_fn init = module.symbol<vise_plugin_entry_fn>("vise_plugin_init");
    vise_plugin_shutdown_fn shutdown =
        module.symbol<vise_plugin_shutdown_fn>("vise_plugin_shutdown");
    vise_luau_queue_source_fn queue_source =
        module.symbol<vise_luau_queue_source_fn>("vise_luau_queue_source");
    vise_luau_watch_directory_fn watch_directory =
        module.symbol<vise_luau_watch_directory_fn>("vise_luau_watch_directory");
    vise_luau_set_ui_bridge_fn set_ui_bridge =
        module.symbol<vise_luau_set_ui_bridge_fn>("vise_luau_set_ui_bridge");
    vise_luau_dispatch_ui_fn dispatch_ui =
        module.symbol<vise_luau_dispatch_ui_fn>("vise_luau_dispatch_ui");
    vise_luau_set_gameui_bridge_fn set_gameui_bridge =
        module.symbol<vise_luau_set_gameui_bridge_fn>("vise_luau_set_gameui_bridge");
    vise_luau_dev_eval_fn dev_eval =
        module.symbol<vise_luau_dev_eval_fn>("vise_luau_dev_eval");
    vise_luau_dev_list_scripts_fn dev_list_scripts =
        module.symbol<vise_luau_dev_list_scripts_fn>("vise_luau_dev_list_scripts");
    vise_luau_dev_reload_fn dev_reload =
        module.symbol<vise_luau_dev_reload_fn>("vise_luau_dev_reload");

    bool start()
    {
        if (!module.loaded() || !init || !shutdown || !queue_source || !watch_directory)
            return false;
        return plugin.start(init, shutdown) == VISE_OK;
    }

    vise_status_t queue(std::string_view source)
    {
        return queue_source(vise::view(source));
    }

    vise_status_t watch(const std::filesystem::path& dir)
    {
        const auto utf8 = dir.u8string();
        const std::string path(utf8.begin(), utf8.end());
        return watch_directory(vise::view(path));
    }
};

class TempDir {
public:
    explicit TempDir(const char* prefix)
    {
        const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
        const auto base = std::filesystem::path(luau_test_temp_base);
        std::error_code ec;
        std::filesystem::create_directories(base, ec);
        const auto candidate = base / (std::string(prefix) + "-" + std::to_string(nonce));
        if (std::filesystem::create_directory(candidate, ec) && !ec)
            path = candidate;
    }

    ~TempDir()
    {
        if (!path.empty()) {
            std::error_code ec;
            std::filesystem::remove_all(path, ec);
        }
    }

    bool write(const char* name, std::string_view content) const
    {
        std::ofstream out(path / name, std::ios::binary | std::ios::trunc);
        out.write(content.data(), static_cast<std::streamsize>(content.size()));
        out.close();
        return !!out;
    }

    std::filesystem::path path;
};

bool read_file_text(const std::filesystem::path& path, std::string& out)
{
    std::ifstream in(path, std::ios::binary);
    if (!in)
        return false;
    out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    return !out.empty();
}

bool unit_storage_and_input()
{
    // 1. Key name resolution tests.
    CHECK(vise::luau::resolve_virtual_key("F7") == 0x76);
    CHECK(vise::luau::resolve_virtual_key("f7") == 0x76);
    CHECK(vise::luau::resolve_virtual_key("F1") == 0x70);
    CHECK(vise::luau::resolve_virtual_key("F24") == 0x87);
    CHECK(vise::luau::resolve_virtual_key("W") == 0x57);
    CHECK(vise::luau::resolve_virtual_key("w") == 0x57);
    CHECK(vise::luau::resolve_virtual_key("0") == 0x30);
    CHECK(vise::luau::resolve_virtual_key("SPACE") == 0x20);
    CHECK(vise::luau::resolve_virtual_key("shift") == 0x10);
    CHECK(vise::luau::resolve_virtual_key("NUMPAD5") == 0x65);
    CHECK(vise::luau::resolve_virtual_key("ctrl") == 0x11);
    CHECK(vise::luau::resolve_virtual_key("ENTER") == 0x0D);
    CHECK(vise::luau::resolve_virtual_key("ESC") == 0x1B);
    CHECK(vise::luau::resolve_virtual_key("") == -1);
    CHECK(vise::luau::resolve_virtual_key("F0") == -1);
    CHECK(vise::luau::resolve_virtual_key("F25") == -1);
    CHECK(vise::luau::resolve_virtual_key("NOT_A_KEY") == -1);
    CHECK(vise::luau::resolve_virtual_key("THIS_NAME_IS_WAY_TOO_LONG") == -1);
    CHECK(!vise::luau::is_virtual_key_down_foreground(-1));
    CHECK(!vise::luau::is_virtual_key_down_foreground(256));

    // 1b. Gamepad button and axis names, and raw report normalization.
    {
        using namespace vise::luau;
        CHECK(resolve_pad_button("A") == pad_a);
        CHECK(resolve_pad_button("a") == pad_a);
        CHECK(resolve_pad_button("CROSS") == pad_a);
        CHECK(resolve_pad_button("B") == pad_b);
        CHECK(resolve_pad_button("Circle") == pad_b);
        CHECK(resolve_pad_button("X") == pad_x);
        CHECK(resolve_pad_button("SQUARE") == pad_x);
        CHECK(resolve_pad_button("Y") == pad_y);
        CHECK(resolve_pad_button("TRIANGLE") == pad_y);
        CHECK(resolve_pad_button("LB") == pad_left_shoulder);
        CHECK(resolve_pad_button("R1") == pad_right_shoulder);
        CHECK(resolve_pad_button("LT") == pad_left_trigger);
        CHECK(resolve_pad_button("r2") == pad_right_trigger);
        CHECK(resolve_pad_button("LS") == pad_left_stick);
        CHECK(resolve_pad_button("R3") == pad_right_stick);
        CHECK(resolve_pad_button("START") == pad_start);
        CHECK(resolve_pad_button("OPTIONS") == pad_start);
        CHECK(resolve_pad_button("MENU") == pad_start);
        CHECK(resolve_pad_button("BACK") == pad_back);
        CHECK(resolve_pad_button("VIEW") == pad_back);
        CHECK(resolve_pad_button("SHARE") == pad_back);
        CHECK(resolve_pad_button("CREATE") == pad_back);
        CHECK(resolve_pad_button("GUIDE") == pad_guide);
        CHECK(resolve_pad_button("PS") == pad_guide);
        CHECK(resolve_pad_button("HOME") == pad_guide);
        CHECK(resolve_pad_button("TOUCHPAD") == pad_touchpad);
        CHECK(resolve_pad_button("touch_pad") == pad_touchpad);
        CHECK(resolve_pad_button("DPAD_UP") == pad_dpad_up);
        CHECK(resolve_pad_button("dpad_down") == pad_dpad_down);
        CHECK(resolve_pad_button("DPAD_LEFT") == pad_dpad_left);
        CHECK(resolve_pad_button("DPAD_RIGHT") == pad_dpad_right);
        CHECK(resolve_pad_button("") == 0u);
        CHECK(resolve_pad_button("NOT_A_BUTTON") == 0u);
        CHECK(resolve_pad_button("F7") == 0u);
        CHECK(resolve_pad_button("THIS_NAME_IS_WAY_TOO_LONG") == 0u);

        CHECK(resolve_pad_axis("LX") == static_cast<int>(pad_axis_lx));
        CHECK(resolve_pad_axis("ly") == static_cast<int>(pad_axis_ly));
        CHECK(resolve_pad_axis("RX") == static_cast<int>(pad_axis_rx));
        CHECK(resolve_pad_axis("RIGHT_Y") == static_cast<int>(pad_axis_ry));
        CHECK(resolve_pad_axis("LT") == static_cast<int>(pad_axis_lt));
        CHECK(resolve_pad_axis("R2") == static_cast<int>(pad_axis_rt));
        CHECK(resolve_pad_axis("") == -1);
        CHECK(resolve_pad_axis("A") == -1);
        CHECK(resolve_pad_axis("THIS_NAME_IS_WAY_TOO_LONG") == -1);

        CHECK(!PadState{}.connected);

        // Inside the dead zones and under the trigger threshold: nothing.
        const PadState idle = make_pad_state(0u, 30u, 0u, 7849, -7849, 8689, -8689);
        CHECK(idle.connected);
        CHECK(idle.buttons == 0u);
        CHECK(idle.axes[pad_axis_lx] == 0.0f && idle.axes[pad_axis_ly] == 0.0f);
        CHECK(idle.axes[pad_axis_rx] == 0.0f && idle.axes[pad_axis_ry] == 0.0f);
        CHECK(idle.axes[pad_axis_rt] == 0.0f);

        // Full deflection reaches exactly 1 / -1, including INT16_MIN.
        const PadState full = make_pad_state(0x1001u, 255u, 31u, 32767, -32768, -32768, 32767);
        CHECK(full.buttons == (pad_a | pad_dpad_up | pad_left_trigger | pad_right_trigger));
        CHECK(full.axes[pad_axis_lx] == 1.0f && full.axes[pad_axis_ly] == -1.0f);
        CHECK(full.axes[pad_axis_rx] == -1.0f && full.axes[pad_axis_ry] == 1.0f);
        CHECK(full.axes[pad_axis_lt] == 1.0f);
        CHECK(full.axes[pad_axis_rt] > 0.12f && full.axes[pad_axis_rt] < 0.13f);

        // Just past the dead zone starts near zero, halfway is about half.
        const PadState soft = make_pad_state(0u, 0u, 0u, 7850, 0, 0, 0);
        CHECK(soft.axes[pad_axis_lx] > 0.0f && soft.axes[pad_axis_lx] < 0.001f);
        const PadState half = make_pad_state(0u, 0u, 0u, 20308, 0, 0, 0);
        CHECK(half.axes[pad_axis_lx] > 0.49f && half.axes[pad_axis_lx] < 0.51f);

        // Nothing polls until a script asks.
        poll_pad_backend();
        CHECK(!current_pad_state().connected);
        CHECK(current_pad_type() == "none");
        CHECK(current_pad_name().empty());
        CHECK(current_pad_backend() == "none");

        // SDL3 controller classification (explicit SDL_GamepadType + Sony VID/PID fallback).
        CHECK(classify_sdl3_pad_type(sdl3::kTypePs5, 0u, 0u) == PadType::DualSense);
        CHECK(classify_sdl3_pad_type(sdl3::kTypePs4, 0u, 0u) == PadType::DualShock);
        CHECK(classify_sdl3_pad_type(sdl3::kTypePs3, 0u, 0u) == PadType::DualShock);
        CHECK(classify_sdl3_pad_type(sdl3::kTypeXboxOne, 0u, 0u) == PadType::Xbox);
        CHECK(classify_sdl3_pad_type(sdl3::kTypeNintendoSwitchPro, 0u, 0u) == PadType::Nintendo);
        CHECK(classify_sdl3_pad_type(sdl3::kTypeStandard, sdl3::kVendorSony,
                                     sdl3::kProductDualSense) == PadType::DualSense);
        CHECK(classify_sdl3_pad_type(sdl3::kTypeUnknown, sdl3::kVendorSony,
                                     sdl3::kProductDualSenseEdge) == PadType::DualSense);
        CHECK(classify_sdl3_pad_type(sdl3::kTypeStandard, sdl3::kVendorSony,
                                     sdl3::kProductDualShock4V1) == PadType::DualShock);
        CHECK(classify_sdl3_pad_type(sdl3::kTypeStandard, sdl3::kVendorSony,
                                     sdl3::kProductDualShock4V2) == PadType::DualShock);
        CHECK(classify_sdl3_pad_type(sdl3::kTypeUnknown, 0u, 0u, "DualSense Wireless Controller") ==
              PadType::DualSense);
        CHECK(classify_sdl3_pad_type(sdl3::kTypeUnknown, 0u, 0u, "Generic USB Pad") ==
              PadType::Generic);

        // SDL3 snapshot normalization: Y axes are negated (SDL3 +down -> VISE +up), triggers
        // scale [0, 32767] -> [0, 1].
        const PadState ds_snap = make_sdl3_pad_state(
            pad_a | pad_left_shoulder | pad_touchpad, 32767, 0, 32767, -32768, 0, 32767,
            PadType::DualSense, "DualSense Wireless Controller");
        CHECK(ds_snap.connected);
        CHECK(ds_snap.type == PadType::DualSense);
        CHECK(ds_snap.backend == PadBackendKind::Sdl3);
        CHECK(ds_snap.name_view() == "DualSense Wireless Controller");
        CHECK(ds_snap.buttons == (pad_a | pad_left_shoulder | pad_touchpad | pad_left_trigger));
        CHECK(ds_snap.axes[pad_axis_lx] == 1.0f);
        CHECK(ds_snap.axes[pad_axis_ly] == 1.0f);
        CHECK(ds_snap.axes[pad_axis_ry] == -1.0f);
        CHECK(ds_snap.axes[pad_axis_lt] == 1.0f);
        CHECK(ds_snap.axes[pad_axis_rt] == 0.0f);

        // GameInput snapshot normalization: GameInputGamepadButtons bits
        // (A=0x4, B=0x8, X=0x10, Y=0x20, DPad=0x40..0x200, shoulders=0x400/0x800,
        // sticks=0x1000/0x2000, Menu=0x1, View=0x2), native up-positive sticks and
        // the same left/right dead zones as XInput and SDL3.
        const PadState gi_all = make_game_input_pad_state(
            0x3FFFu, 0.5f, 0.9f, 1.0f, -1.0f, 0.5f, -0.25f);
        CHECK(gi_all.connected);
        CHECK(gi_all.type == PadType::Generic);
        CHECK(gi_all.backend == PadBackendKind::GameInput);
        CHECK(gi_all.name_view() == "GameInput Controller");
        CHECK(gi_all.buttons ==
              (pad_start | pad_back | pad_a | pad_b | pad_x | pad_y | pad_dpad_up |
               pad_dpad_down | pad_dpad_left | pad_dpad_right | pad_left_shoulder |
               pad_right_shoulder | pad_left_stick | pad_right_stick | pad_left_trigger |
               pad_right_trigger));
        CHECK(gi_all.axes[pad_axis_lx] == 1.0f && gi_all.axes[pad_axis_ly] == -1.0f);
        CHECK(gi_all.axes[pad_axis_rx] > 0.31f && gi_all.axes[pad_axis_rx] < 0.33f);
        CHECK(gi_all.axes[pad_axis_ry] == 0.0f);
        CHECK(gi_all.axes[pad_axis_lt] > 0.49f && gi_all.axes[pad_axis_lt] < 0.51f);
        CHECK(gi_all.axes[pad_axis_rt] > 0.89f && gi_all.axes[pad_axis_rt] < 0.91f);

        // Stick drift inside the left/right dead zones is removed.
        const PadState gi_drift =
            make_game_input_pad_state(0u, 0.0f, 0.0f, 0.1f, -0.2f, 0.2f, -0.25f);
        CHECK(gi_drift.axes[pad_axis_lx] == 0.0f && gi_drift.axes[pad_axis_ly] == 0.0f);
        CHECK(gi_drift.axes[pad_axis_rx] == 0.0f && gi_drift.axes[pad_axis_ry] == 0.0f);

        // Under the trigger threshold, clamped/non-finite axes become 0, unknown bits ignored.
        const PadState gi_rest =
            make_game_input_pad_state(0x0040u | 0x80000000u, 0.05f, -1.0f, 1.5f, std::nanf(""),
                                      std::numeric_limits<float>::infinity(), 0.0f);
        CHECK(gi_rest.buttons == pad_dpad_up);
        CHECK(gi_rest.axes[pad_axis_lx] == 1.0f && gi_rest.axes[pad_axis_ly] == 0.0f);
        CHECK(gi_rest.axes[pad_axis_rx] == 0.0f && gi_rest.axes[pad_axis_ry] == 0.0f);
        CHECK(gi_rest.axes[pad_axis_lt] > 0.04f && gi_rest.axes[pad_axis_lt] < 0.06f);
        CHECK(gi_rest.axes[pad_axis_rt] == 0.0f);

        // game_input_fallback is per module. off never reads or spawns a worker,
        // auto skips a native_input probe without spawning, on attempts the read.
        {
            auto blocks = []() noexcept { return true; };
            vise::core::reset_game_input_state_for_tests();
            vise::core::set_game_input_native_input_probe_for_tests(nullptr);
            vise::core::set_game_input_fallback_mode(vise::core::GameInputFallbackMode::off);
            vise::core::GameInputPadState gated{};
            CHECK(!vise::core::read_game_input_pad(0x1000u, gated));
            CHECK(!vise::core::game_input_worker_running_for_tests());
            vise::core::GameInputFallbackMode unchanged = vise::core::GameInputFallbackMode::on;
            CHECK(!vise::core::game_input_fallback_from_text("sometimes", unchanged));
            CHECK(unchanged == vise::core::GameInputFallbackMode::on);
            CHECK(vise::core::game_input_fallback_from_text("automatic", unchanged));
            CHECK(unchanged == vise::core::GameInputFallbackMode::automatic);
            vise::core::set_game_input_fallback_mode(vise::core::GameInputFallbackMode::automatic);
            vise::core::set_game_input_native_input_probe_for_tests(+blocks);
            CHECK(!vise::core::read_game_input_pad(0x1000u, gated));
            CHECK(!vise::core::game_input_worker_running_for_tests());
            vise::core::set_game_input_fallback_mode(vise::core::GameInputFallbackMode::on);
            CHECK(!vise::core::read_game_input_pad(0x1000u, gated));
            vise::core::set_game_input_fallback_mode(vise::core::GameInputFallbackMode::automatic);
            vise::core::set_game_input_native_input_probe_for_tests(nullptr);
            vise::core::reset_game_input_state_for_tests();
            CHECK(!vise::core::game_input_worker_running_for_tests());
        }

#ifdef _WIN32
        // GameInput async worker + lock-free snapshot + pointer-cache + 500 ms backoff +
        // stall/staleness + idle auto-pause + clean shutdown regression tests.
        {
            struct FakeRawGamepad {
                std::uint32_t buttons;
                float left_trigger;
                float right_trigger;
                float left_x;
                float left_y;
                float right_x;
                float right_y;
            };
            struct FakeComObject {
                void** vtable;
            };
            struct FakeGameInputEnv {
                std::atomic<std::uint64_t> now_ms{1000u};
                std::atomic<bool> connected{false};
                std::atomic<bool> use_alt_vtable{false};
                std::atomic<std::uint32_t> buttons{0x0004u};
                std::atomic<int> create_calls{0};
                std::atomic<int> input_releases{0};
                std::atomic<int> current_reading_calls{0};
                std::atomic<int> connected_reading_calls{0};
                std::atomic<int> reading_releases{0};
                std::atomic<int> device_releases{0};
                std::atomic<DWORD> worker_tid{0u};
                std::atomic<bool> all_same_worker_tid{true};
                std::atomic<bool> stall_armed{false};
                HANDLE stall_entered_event = nullptr;
                HANDLE stall_release_event = nullptr;
                FakeComObject input_obj{};
                FakeComObject device_obj{};
                FakeComObject reading_obj{};
                void* input_vt[8]{};
                void* device_vt[4]{};
                void* reading_vt[24]{};
                void* alt_reading_vt[24]{};

                static FakeGameInputEnv& instance() noexcept
                {
                    static FakeGameInputEnv env{};
                    return env;
                }
                void reset() noexcept
                {
                    now_ms.store(1000u, std::memory_order_release);
                    connected.store(false, std::memory_order_release);
                    use_alt_vtable.store(false, std::memory_order_release);
                    buttons.store(0x0004u, std::memory_order_release);
                    create_calls.store(0, std::memory_order_release);
                    input_releases.store(0, std::memory_order_release);
                    current_reading_calls.store(0, std::memory_order_release);
                    connected_reading_calls.store(0, std::memory_order_release);
                    reading_releases.store(0, std::memory_order_release);
                    device_releases.store(0, std::memory_order_release);
                    worker_tid.store(0u, std::memory_order_release);
                    all_same_worker_tid.store(true, std::memory_order_release);
                    stall_armed.store(false, std::memory_order_release);
                    std::memset(input_vt, 0, sizeof(input_vt));
                    std::memset(device_vt, 0, sizeof(device_vt));
                    std::memset(reading_vt, 0, sizeof(reading_vt));
                    std::memset(alt_reading_vt, 0, sizeof(alt_reading_vt));
                    input_obj = FakeComObject{};
                    device_obj = FakeComObject{};
                    reading_obj = FakeComObject{};
                }
                void record_worker_tid() noexcept
                {
                    const DWORD tid = ::GetCurrentThreadId();
                    DWORD expected = 0u;
                    if (!worker_tid.compare_exchange_strong(expected, tid,
                                                            std::memory_order_acq_rel)) {
                        if (expected != tid)
                            all_same_worker_tid.store(false, std::memory_order_release);
                    }
                }
                static std::uint64_t clock_fn() noexcept
                {
                    return instance().now_ms.load(std::memory_order_acquire);
                }
                static std::uint32_t WINAPI release_input(void*) noexcept
                {
                    auto& env = instance();
                    env.record_worker_tid();
                    env.input_releases.fetch_add(1, std::memory_order_acq_rel);
                    return 0u;
                }
                static std::uint32_t WINAPI release_device(void*) noexcept
                {
                    auto& env = instance();
                    env.record_worker_tid();
                    env.device_releases.fetch_add(1, std::memory_order_acq_rel);
                    return 0u;
                }
                static std::uint32_t WINAPI release_reading(void*) noexcept
                {
                    auto& env = instance();
                    env.record_worker_tid();
                    env.reading_releases.fetch_add(1, std::memory_order_acq_rel);
                    return 0u;
                }
                static void WINAPI get_device(void*, void** out_dev) noexcept
                {
                    auto& env = instance();
                    env.record_worker_tid();
                    if (out_dev)
                        *out_dev = &env.device_obj;
                }
                static bool WINAPI get_gamepad(void*, FakeRawGamepad* out_raw) noexcept
                {
                    auto& env = instance();
                    env.record_worker_tid();
                    if (!out_raw || !env.connected.load(std::memory_order_acquire))
                        return false;
                    *out_raw = FakeRawGamepad{env.buttons.load(std::memory_order_acquire), 0.25f,
                                              0.0f, 0.5f, 0.0f, 0.0f, 0.0f};
                    return true;
                }
                static std::int32_t WINAPI get_current_reading(void*, std::uint32_t, const void*,
                                                               void** out_reading) noexcept
                {
                    auto& env = instance();
                    env.record_worker_tid();
                    if (env.stall_armed.exchange(false, std::memory_order_acq_rel)) {
                        if (env.stall_entered_event != nullptr)
                            ::SetEvent(env.stall_entered_event);
                        if (env.stall_release_event != nullptr)
                            ::WaitForSingleObject(env.stall_release_event, 2000u);
                    }
                    env.current_reading_calls.fetch_add(1, std::memory_order_acq_rel);
                    if (!env.connected.load(std::memory_order_acquire)) {
                        if (out_reading)
                            *out_reading = nullptr;
                        return -1;
                    }
                    env.connected_reading_calls.fetch_add(1, std::memory_order_acq_rel);
                    env.reading_obj.vtable = env.use_alt_vtable.load(std::memory_order_acquire)
                                                 ? env.alt_reading_vt
                                                 : env.reading_vt;
                    if (out_reading)
                        *out_reading = &env.reading_obj;
                    return 0;
                }
                static std::int32_t WINAPI create_fn(void** out_obj) noexcept
                {
                    auto& env = instance();
                    env.record_worker_tid();
                    env.create_calls.fetch_add(1, std::memory_order_acq_rel);
                    if (out_obj)
                        *out_obj = &env.input_obj;
                    return 0;
                }
            };
            const auto wait_until = [](auto&& pred, DWORD timeout_ms = 2000u) noexcept -> bool {
                const ULONGLONG deadline = ::GetTickCount64() + timeout_ms;
                while (!pred()) {
                    if (::GetTickCount64() >= deadline)
                        return false;
                    ::Sleep(1u);
                }
                return true;
            };

            auto& s_gi = FakeGameInputEnv::instance();
            s_gi.reset();
            struct EventCleanup {
                FakeGameInputEnv& env;
                ~EventCleanup() noexcept
                {
                    if (env.stall_release_event != nullptr)
                        ::SetEvent(env.stall_release_event);
                    vise::core::release_game_input_runtime();
                    if (env.stall_entered_event != nullptr) {
                        ::CloseHandle(env.stall_entered_event);
                        env.stall_entered_event = nullptr;
                    }
                    if (env.stall_release_event != nullptr) {
                        ::CloseHandle(env.stall_release_event);
                        env.stall_release_event = nullptr;
                    }
                }
            } event_cleanup{s_gi};
            s_gi.stall_entered_event = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
            s_gi.stall_release_event = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
            CHECK(s_gi.stall_entered_event != nullptr && s_gi.stall_release_event != nullptr);

            s_gi.input_vt[2] = reinterpret_cast<void*>(&FakeGameInputEnv::release_input);
            s_gi.input_vt[4] = reinterpret_cast<void*>(&FakeGameInputEnv::get_current_reading);
            s_gi.device_vt[2] = reinterpret_cast<void*>(&FakeGameInputEnv::release_device);
            s_gi.reading_vt[2] = reinterpret_cast<void*>(&FakeGameInputEnv::release_reading);
            s_gi.reading_vt[6] = reinterpret_cast<void*>(&FakeGameInputEnv::get_device);
            s_gi.reading_vt[22] = reinterpret_cast<void*>(&FakeGameInputEnv::get_gamepad);
            s_gi.alt_reading_vt[2] = reinterpret_cast<void*>(&FakeGameInputEnv::release_reading);
            s_gi.alt_reading_vt[6] = reinterpret_cast<void*>(&FakeGameInputEnv::get_device);
            s_gi.alt_reading_vt[22] = reinterpret_cast<void*>(&FakeGameInputEnv::get_gamepad);
            s_gi.input_obj.vtable = s_gi.input_vt;
            s_gi.device_obj.vtable = s_gi.device_vt;
            s_gi.reading_obj.vtable = s_gi.reading_vt;

            vise::core::set_game_input_clock_for_tests(&FakeGameInputEnv::clock_fn);
            vise::core::set_game_input_create_for_tests(
                reinterpret_cast<void*>(&FakeGameInputEnv::create_fn));
            vise::core::set_game_input_fallback_mode(vise::core::GameInputFallbackMode::on);
            CHECK(!vise::core::game_input_worker_running_for_tests());

            // 1) Lazy worker spawn + disconnected 500 ms backoff: single probe at t=1000,
            //    zero extra probes until t=1500, and all COM work off the caller thread.
            vise::core::GameInputPadState gi_pad{};
            CHECK(!vise::core::read_game_input_pad(0x1000u, gi_pad));
            CHECK(vise::core::game_input_worker_running_for_tests());
            CHECK(wait_until([]() noexcept {
                return vise::core::game_input_poll_count_for_tests() >= 1u;
            }));
            CHECK(s_gi.create_calls.load(std::memory_order_acquire) == 1);
            CHECK(s_gi.current_reading_calls.load(std::memory_order_acquire) == 1);
            CHECK(s_gi.worker_tid.load(std::memory_order_acquire) != 0u);
            CHECK(s_gi.worker_tid.load(std::memory_order_acquire) != ::GetCurrentThreadId());
            CHECK(s_gi.all_same_worker_tid.load(std::memory_order_acquire));

            const std::uint64_t vq_after_miss = vise::core::game_input_virtual_query_count_for_tests();
            for (std::uint64_t dt = 1u; dt < vise::core::kGameInputRetryBackoffMs; dt += 16u) {
                s_gi.now_ms.store(1000u + dt, std::memory_order_release);
                CHECK(!vise::core::read_game_input_pad(0x1000u, gi_pad));
            }
            ::Sleep(12u);
            CHECK(s_gi.current_reading_calls.load(std::memory_order_acquire) == 1);
            CHECK(vise::core::game_input_virtual_query_count_for_tests() == vq_after_miss);

            // At t=1500 (500 ms elapsed), probe fires once again with zero extra VirtualQuery.
            s_gi.now_ms.store(1000u + vise::core::kGameInputRetryBackoffMs,
                              std::memory_order_release);
            CHECK(!vise::core::read_game_input_pad(0x1000u, gi_pad));
            CHECK(wait_until([]() noexcept {
                return vise::core::game_input_poll_count_for_tests() >= 2u;
            }));
            CHECK(s_gi.current_reading_calls.load(std::memory_order_acquire) == 2);
            CHECK(vise::core::game_input_virtual_query_count_for_tests() == vq_after_miss);

            // 2) Connected steady state: validates reading vtable once, then 0 VirtualQuery
            //    per worker poll and wait-free snapshot reads on the script thread.
            s_gi.connected.store(true, std::memory_order_release);
            s_gi.buttons.store(0x0004u, std::memory_order_release);
            const std::uint64_t polls_before_connect = vise::core::game_input_poll_count_for_tests();
            s_gi.now_ms.store(2000u, std::memory_order_release);
            (void)vise::core::read_game_input_pad(0x1000u, gi_pad);
            CHECK(wait_until([polls_before_connect]() noexcept {
                return vise::core::game_input_poll_count_for_tests() > polls_before_connect;
            }));
            CHECK(vise::core::read_game_input_pad(0x1000u, gi_pad));
            CHECK(gi_pad.connected && gi_pad.buttons == 0x0004u);

            const std::uint64_t vq_after_connected =
                vise::core::game_input_virtual_query_count_for_tests();
            s_gi.buttons.store(0x0008u, std::memory_order_release);
            const std::uint64_t polls_before_steady = vise::core::game_input_poll_count_for_tests();
            CHECK(wait_until([polls_before_steady]() noexcept {
                return vise::core::game_input_poll_count_for_tests() >= polls_before_steady + 3u;
            }));
            for (int frame = 0; frame < 50; ++frame) {
                s_gi.now_ms.fetch_add(1u, std::memory_order_acq_rel);
                CHECK(vise::core::read_game_input_pad(0x1000u, gi_pad));
                CHECK(gi_pad.connected && gi_pad.buttons == 0x0008u);
            }
            CHECK(vise::core::game_input_virtual_query_count_for_tests() == vq_after_connected);
            CHECK(s_gi.reading_releases.load(std::memory_order_acquire) >=
                  s_gi.connected_reading_calls.load(std::memory_order_acquire) - 1);

            // 3) Reading vtable pointer change re-validates once, then returns to 0 VirtualQuery.
            const std::uint64_t polls_before_switch = vise::core::game_input_poll_count_for_tests();
            s_gi.use_alt_vtable.store(true, std::memory_order_release);
            CHECK(wait_until([polls_before_switch]() noexcept {
                return vise::core::game_input_poll_count_for_tests() >= polls_before_switch + 2u;
            }));
            const std::uint64_t vq_after_switch =
                vise::core::game_input_virtual_query_count_for_tests();
            CHECK(vq_after_switch > vq_after_connected);
            const std::uint64_t polls_after_switch = vise::core::game_input_poll_count_for_tests();
            CHECK(wait_until([polls_after_switch]() noexcept {
                return vise::core::game_input_poll_count_for_tests() >= polls_after_switch + 3u;
            }));
            CHECK(vise::core::game_input_virtual_query_count_for_tests() == vq_after_switch);

            // 4) Non-blocking script-thread snapshot reads while GetCurrentReading stalls,
            //    plus 250 ms staleness cutoff without blocking.
            ::ResetEvent(s_gi.stall_entered_event);
            ::ResetEvent(s_gi.stall_release_event);
            s_gi.buttons.store(0x0010u, std::memory_order_release);
            const std::uint64_t polls_before_stall = vise::core::game_input_poll_count_for_tests();
            CHECK(wait_until([polls_before_stall]() noexcept {
                return vise::core::game_input_poll_count_for_tests() >= polls_before_stall + 2u;
            }));
            const std::uint64_t snap_base_ms = s_gi.now_ms.load(std::memory_order_acquire);
            s_gi.stall_armed.store(true, std::memory_order_release);
            CHECK(::WaitForSingleObject(s_gi.stall_entered_event, 2000u) == WAIT_OBJECT_0);
            // Worker is now blocked inside GetCurrentReading(). Caller reads must never block.
            const auto t0 = std::chrono::steady_clock::now();
            for (int i = 0; i < 20; ++i) {
                CHECK(vise::core::read_game_input_pad(0x1000u, gi_pad));
                CHECK(gi_pad.connected && gi_pad.buttons == 0x0010u);
            }
            const auto stall_read_us = std::chrono::duration_cast<std::chrono::microseconds>(
                                           std::chrono::steady_clock::now() - t0)
                                           .count();
            CHECK(stall_read_us < 50000);
            // Advance clock past kGameInputSnapshotStaleMs while worker is still stalled -> false.
            s_gi.now_ms.store(snap_base_ms + vise::core::kGameInputSnapshotStaleMs + 1u,
                              std::memory_order_release);
            CHECK(!vise::core::read_game_input_pad(0x1000u, gi_pad));
            // Unblock worker -> fresh snapshot resumes immediately.
            const std::uint64_t polls_while_stalled = vise::core::game_input_poll_count_for_tests();
            ::SetEvent(s_gi.stall_release_event);
            CHECK(wait_until([polls_while_stalled]() noexcept {
                return vise::core::game_input_poll_count_for_tests() > polls_while_stalled;
            }));
            CHECK(vise::core::read_game_input_pad(0x1000u, gi_pad));
            CHECK(gi_pad.connected && gi_pad.buttons == 0x0010u);

            // 5) Disconnect mid-session releases device on worker thread and enters 500 ms backoff.
            s_gi.now_ms.store(5000u, std::memory_order_release);
            (void)vise::core::read_game_input_pad(0x1000u, gi_pad);
            const std::uint64_t polls_before_drop = vise::core::game_input_poll_count_for_tests();
            s_gi.connected.store(false, std::memory_order_release);
            CHECK(wait_until([&s_gi, polls_before_drop]() noexcept {
                return s_gi.device_releases.load(std::memory_order_acquire) >= 1 &&
                       vise::core::game_input_poll_count_for_tests() > polls_before_drop;
            }));
            CHECK(!vise::core::read_game_input_pad(0x1000u, gi_pad));
            const int calls_after_drop = s_gi.current_reading_calls.load(std::memory_order_acquire);
            for (int frame = 0; frame < 20; ++frame) {
                s_gi.now_ms.fetch_add(16u, std::memory_order_acq_rel);
                CHECK(!vise::core::read_game_input_pad(0x1000u, gi_pad));
            }
            ::Sleep(12u);
            CHECK(s_gi.current_reading_calls.load(std::memory_order_acquire) == calls_after_drop);

            // 6) Idle auto-pause after kGameInputIdlePauseMs (2s) and clean resume on next read.
            s_gi.connected.store(true, std::memory_order_release);
            s_gi.buttons.store(0x0040u, std::memory_order_release);
            const std::uint64_t polls_before_reconnect = vise::core::game_input_poll_count_for_tests();
            s_gi.now_ms.store(6000u, std::memory_order_release);
            (void)vise::core::read_game_input_pad(0x1000u, gi_pad);
            CHECK(wait_until([polls_before_reconnect]() noexcept {
                return vise::core::game_input_poll_count_for_tests() > polls_before_reconnect;
            }));
            CHECK(vise::core::read_game_input_pad(0x1000u, gi_pad));
            CHECK(gi_pad.connected && gi_pad.buttons == 0x0040u);
            CHECK(!vise::core::game_input_worker_paused_for_tests());

            const int dev_releases_before_idle = s_gi.device_releases.load(std::memory_order_acquire);
            // Stop calling read_game_input_pad() and advance clock beyond idle cutoff.
            s_gi.now_ms.store(6000u + vise::core::kGameInputIdlePauseMs + 10u,
                              std::memory_order_release);
            CHECK(wait_until([]() noexcept {
                return vise::core::game_input_worker_paused_for_tests();
            }));
            CHECK(s_gi.device_releases.load(std::memory_order_acquire) ==
                  dev_releases_before_idle + 1);
            const std::uint64_t polls_while_paused = vise::core::game_input_poll_count_for_tests();
            ::Sleep(20u);
            CHECK(vise::core::game_input_poll_count_for_tests() == polls_while_paused);

            // Next caller read wakes worker and resumes fresh snapshots.
            s_gi.now_ms.store(10000u, std::memory_order_release);
            CHECK(!vise::core::read_game_input_pad(0x1000u, gi_pad));
            CHECK(wait_until([polls_while_paused]() noexcept {
                return !vise::core::game_input_worker_paused_for_tests() &&
                       vise::core::game_input_poll_count_for_tests() > polls_while_paused;
            }));
            CHECK(vise::core::read_game_input_pad(0x1000u, gi_pad));
            CHECK(gi_pad.connected && gi_pad.buttons == 0x0040u);

            // 7) Clean stop/join lifecycle releases device + IGameInput on worker thread with
            //    zero leaks or deadlocks, and supports clean restart cycles.
            const int dev_releases_before_stop = s_gi.device_releases.load(std::memory_order_acquire);
            const int input_releases_before_stop =
                s_gi.input_releases.load(std::memory_order_acquire);
            vise::core::release_game_input_runtime();
            CHECK(!vise::core::game_input_worker_running_for_tests());
            CHECK(!vise::core::game_input_worker_paused_for_tests());
            CHECK(s_gi.device_releases.load(std::memory_order_acquire) ==
                  dev_releases_before_stop + 1);
            CHECK(s_gi.input_releases.load(std::memory_order_acquire) ==
                  input_releases_before_stop + 1);
            CHECK(s_gi.all_same_worker_tid.load(std::memory_order_acquire));
            CHECK(s_gi.reading_releases.load(std::memory_order_acquire) ==
                  s_gi.connected_reading_calls.load(std::memory_order_acquire));
            // Second release call is an idempotent no-op.
            vise::core::release_game_input_runtime();
            CHECK(!vise::core::game_input_worker_running_for_tests());

            // Restart/stop cycle works cleanly without leaks or deadlocks.
            for (int cycle = 0; cycle < 2; ++cycle) {
                s_gi.worker_tid.store(0u, std::memory_order_release);
                s_gi.all_same_worker_tid.store(true, std::memory_order_release);
                const std::uint64_t before_cycle = vise::core::game_input_poll_count_for_tests();
                s_gi.now_ms.fetch_add(100u, std::memory_order_acq_rel);
                CHECK(!vise::core::read_game_input_pad(0x1000u, gi_pad));
                CHECK(wait_until([before_cycle]() noexcept {
                    return vise::core::game_input_poll_count_for_tests() > before_cycle;
                }));
                CHECK(vise::core::read_game_input_pad(0x1000u, gi_pad));
                CHECK(gi_pad.connected);
                vise::core::release_game_input_runtime();
                CHECK(!vise::core::game_input_worker_running_for_tests());
                CHECK(s_gi.all_same_worker_tid.load(std::memory_order_acquire));
            }

            // 8) Luau poll_pad_backend() respects backoff, picks up connected GameInput pad on
            //    the next frame without 500 ms delay, disarms when idle, and stops worker on shutdown.
            vise::core::reset_game_input_state_for_tests();
            s_gi.connected.store(false, std::memory_order_release);
            s_gi.current_reading_calls.store(0, std::memory_order_release);
            s_gi.now_ms.store(20000u, std::memory_order_release);
            set_pad_game_image_base(0x1000u);
            shutdown_pad_backend();
            CHECK(!pad_polling_requested());
            request_pad_polling();
            CHECK(pad_polling_requested());
            CHECK(!current_pad_state().connected);
            CHECK(wait_until([]() noexcept {
                return vise::core::game_input_poll_count_for_tests() >= 1u;
            }));
            const int probes_after_first = s_gi.current_reading_calls.load(std::memory_order_acquire);
            CHECK(probes_after_first == 1);
            for (int frame = 0; frame < 20; ++frame) {
                request_pad_polling();
                poll_pad_backend();
            }
            CHECK(s_gi.current_reading_calls.load(std::memory_order_acquire) == probes_after_first);
            // Stop requesting pad input while disconnected -> polling disarms automatically.
            poll_pad_backend();
            poll_pad_backend();
            CHECK(!pad_polling_requested());

            // Connected GameInput controller surfaces cleanly through poll_pad_backend().
            s_gi.connected.store(true, std::memory_order_release);
            s_gi.buttons.store(0x0004u, std::memory_order_release);
            const std::uint64_t polls_before_luau_connect =
                vise::core::game_input_poll_count_for_tests();
            s_gi.now_ms.store(20000u + vise::core::kGameInputRetryBackoffMs,
                              std::memory_order_release);
            request_pad_polling();
            CHECK(wait_until([polls_before_luau_connect]() noexcept {
                return vise::core::game_input_poll_count_for_tests() > polls_before_luau_connect;
            }));
            request_pad_polling();
            poll_pad_backend();
            CHECK(current_pad_state().connected);
            CHECK(current_pad_backend() == "gameinput");
            CHECK((current_pad_state().buttons & pad_a) != 0u);

            shutdown_pad_backend();
            CHECK(!vise::core::game_input_worker_running_for_tests());
            set_pad_game_image_base(0u);
            vise::core::set_game_input_create_for_tests(nullptr);
            vise::core::set_game_input_clock_for_tests(nullptr);
            vise::core::set_game_input_fallback_mode(vise::core::GameInputFallbackMode::automatic);
        }
#endif

        // Offline SDL3 mock injection seam (exercises DualSense reading and runner safety
        // cross-platform without physical hardware).
        struct MockSdl3 {
            bool host_init = true;
            std::uint32_t init_flags = sdl3::kInitGamepad;
            int init_calls = 0;
            int quit_calls = 0;
            int update_calls = 0;
            int open_handles = 0;
            bool connected = true;
            std::uint32_t id = 42u;
            int sdl_type = sdl3::kTypePs5;
            std::uint16_t vid = sdl3::kVendorSony;
            std::uint16_t pid = sdl3::kProductDualSense;
            const char* name = "DualSense Wireless Controller";
            std::uint32_t btn_bits = 0u;
            std::array<std::int16_t, 6> axes{};
        };
        static MockSdl3 s_mock{};
        s_mock = MockSdl3{};
        s_mock.btn_bits = (1u << sdl3::kButtonSouth) | (1u << sdl3::kButtonLeftShoulder) |
                          (1u << sdl3::kButtonTouchpad);
        s_mock.axes = {32767, -32768, 0, 32767, 32767, 0};

        Sdl3GamepadApi mock_api{};
        mock_api.was_init = [](std::uint32_t flags) -> std::uint32_t {
            return flags == 0u ? s_mock.init_flags : (s_mock.init_flags & flags);
        };
        mock_api.init_subsystem = [](std::uint32_t flags) -> bool {
            ++s_mock.init_calls;
            s_mock.init_flags |= flags;
            return true;
        };
        mock_api.quit_subsystem = [](std::uint32_t flags) {
            ++s_mock.quit_calls;
            s_mock.init_flags &= ~flags;
        };
        mock_api.update_gamepads = []() { ++s_mock.update_calls; };
        mock_api.get_gamepads = [](int* count) -> std::uint32_t* {
            const int n = s_mock.connected ? 1 : 0;
            if (count)
                *count = n;
            auto* arr = new std::uint32_t[static_cast<std::size_t>(n + 1)]{};
            if (s_mock.connected)
                arr[0] = s_mock.id;
            return arr;
        };
        mock_api.open_gamepad = [](std::uint32_t id) -> void* {
            if (!s_mock.connected || id != s_mock.id)
                return nullptr;
            ++s_mock.open_handles;
            return &s_mock;
        };
        mock_api.close_gamepad = [](void* gp) {
            if (gp == &s_mock && s_mock.open_handles > 0)
                --s_mock.open_handles;
        };
        mock_api.get_gamepad_type = [](void*) -> int { return s_mock.sdl_type; };
        mock_api.get_gamepad_name = [](void*) -> const char* { return s_mock.name; };
        mock_api.get_gamepad_vendor = [](void*) -> std::uint16_t { return s_mock.vid; };
        mock_api.get_gamepad_product = [](void*) -> std::uint16_t { return s_mock.pid; };
        mock_api.get_gamepad_button = [](void*, int btn) -> bool {
            return btn >= 0 && btn < 32 && ((s_mock.btn_bits & (1u << btn)) != 0u);
        };
        mock_api.get_gamepad_axis = [](void*, int axis) -> std::int16_t {
            return (axis >= 0 && axis < 6) ? s_mock.axes[static_cast<std::size_t>(axis)] : 0;
        };
        mock_api.sdl_free = [](void* mem) { delete[] static_cast<std::uint32_t*>(mem); };
        mock_api.gamepad_connected = [](void* gp) -> bool {
            return gp == &s_mock && s_mock.connected;
        };

        // Host-initialized SDL3 (LarpCity / Vodka pattern): never calls Init/Quit/Update.
        set_sdl3_test_api(&mock_api);
        request_pad_polling();
        CHECK(current_pad_state().connected);
        CHECK(current_pad_type() == "dualsense");
        CHECK(current_pad_backend() == "sdl3");
        CHECK(current_pad_name() == "DualSense Wireless Controller");
        CHECK((current_pad_state().buttons & resolve_pad_button("A")) != 0u);
        CHECK((current_pad_state().buttons & resolve_pad_button("CROSS")) != 0u);
        CHECK((current_pad_state().buttons & resolve_pad_button("LB")) != 0u);
        CHECK((current_pad_state().buttons & resolve_pad_button("L1")) != 0u);
        CHECK((current_pad_state().buttons & resolve_pad_button("TOUCHPAD")) != 0u);
        CHECK((current_pad_state().buttons & resolve_pad_button("L2")) != 0u);
        CHECK(current_pad_state().axes[pad_axis_ly] == 1.0f);
        CHECK(current_pad_state().axes[pad_axis_ry] == -1.0f);
        CHECK(s_mock.init_calls == 0);
        CHECK(s_mock.update_calls == 0);

        shutdown_pad_backend();
        CHECK(s_mock.quit_calls == 0);
        CHECK(s_mock.open_handles == 0);

        // Self-initialized SDL3 (standalone): calls InitSubSystem, UpdateGamepads, QuitSubSystem.
        s_mock = MockSdl3{};
        s_mock.host_init = false;
        s_mock.init_flags = 0u;
        set_sdl3_test_api(&mock_api);
        request_pad_polling();
        CHECK(current_pad_state().connected);
        CHECK(s_mock.init_calls == 1);
        CHECK(s_mock.update_calls >= 1);
        shutdown_pad_backend();
        CHECK(s_mock.quit_calls == 1);
        CHECK(s_mock.open_handles == 0);

        // Restore real dynamic probing.
        set_sdl3_test_api(nullptr);
    }

    // 2. Path traversal & reserved device name protection.
    TempDir dir("unit-storage");
    CHECK(!dir.path.empty());

    const auto good = vise::luau::resolve_storage_path(dir.path, "super_powers");
    CHECK(good.has_value());
    CHECK(good->filename() == "super_powers.json");
    CHECK(good->parent_path().filename() == ".data");

    const auto good_dot = vise::luau::resolve_storage_path(dir.path, "mod.v2-beta");
    CHECK(good_dot.has_value());

    CHECK(!vise::luau::resolve_storage_path(dir.path, "").has_value());
    CHECK(!vise::luau::resolve_storage_path(dir.path, ".").has_value());
    CHECK(!vise::luau::resolve_storage_path(dir.path, "..").has_value());
    CHECK(!vise::luau::resolve_storage_path(dir.path, "../escape").has_value());
    CHECK(!vise::luau::resolve_storage_path(dir.path, "..\\escape").has_value());
    CHECK(!vise::luau::resolve_storage_path(dir.path, "sub/file").has_value());
    CHECK(!vise::luau::resolve_storage_path(dir.path, "sub\\file").has_value());
    CHECK(!vise::luau::resolve_storage_path(dir.path, "C:drive").has_value());
    CHECK(!vise::luau::resolve_storage_path(dir.path, ".hidden").has_value());
    CHECK(!vise::luau::resolve_storage_path(dir.path, "trailing.").has_value());
    CHECK(!vise::luau::resolve_storage_path(dir.path, "a..b").has_value());
    CHECK(!vise::luau::resolve_storage_path(dir.path, "CON").has_value());
    CHECK(!vise::luau::resolve_storage_path(dir.path, "nul").has_value());
    CHECK(!vise::luau::resolve_storage_path(dir.path, "COM1").has_value());
    CHECK(!vise::luau::resolve_storage_path(dir.path, "lpt9").has_value());
    CHECK(!vise::luau::resolve_storage_path(dir.path, "con.extra").has_value());
    CHECK(!vise::luau::resolve_storage_path(dir.path, std::string(65, 'a')).has_value());
    CHECK(!vise::luau::resolve_storage_path(std::filesystem::path("relative/dir"), "ok").has_value());

    // 3. JSON roundtrip + edge cases.
    vise::luau::DataObject root;
    root["flag"] = vise::luau::DataValue(true);
    root["count"] = vise::luau::DataValue(42.0);
    root["pi"] = vise::luau::DataValue(3.14159);
    root["text"] = vise::luau::DataValue(std::string("line1\n\"quoted\"\\tab\t"));
    root["list"] = vise::luau::DataValue(vise::luau::DataArray{
        vise::luau::DataValue(1.0),
        vise::luau::DataValue(false),
        vise::luau::DataValue(std::string("three")),
    });
    vise::luau::DataObject nested;
    nested["x"] = vise::luau::DataValue(-12.5);
    root["nested"] = vise::luau::DataValue(std::move(nested));

    std::string serialized;
    CHECK(vise::luau::serialize_json(vise::luau::DataValue(root), serialized));
    vise::luau::DataValue parsed;
    CHECK(vise::luau::parse_json(serialized, parsed));
    CHECK(parsed.is_object());
    CHECK(std::get<vise::luau::DataObject>(parsed.value) == root);

    // Malformed & oversized JSON rejection.
    vise::luau::DataValue bad;
    CHECK(!vise::luau::parse_json("", bad));
    CHECK(!vise::luau::parse_json("{unquoted:1}", bad));
    CHECK(!vise::luau::parse_json("[1,2,]", bad));
    CHECK(!vise::luau::parse_json("{\"a\":1} trailing", bad));

    // UTF-16 surrogate pair unescaping.
    vise::luau::DataValue emoji;
    CHECK(vise::luau::parse_json("\"\\uD83D\\uDE00\"", emoji));
    CHECK(emoji.is_string() && std::get<std::string>(emoji.value) == "\xF0\x9F\x98\x80");

    // UTF-8 BOM handling: single leading BOM accepted; BOM-only and double BOM rejected.
    {
        vise::luau::DataValue bom_parsed;
        CHECK(vise::luau::parse_json("\xEF\xBB\xBF{\"ok\":true}", bom_parsed));
        CHECK(bom_parsed.is_object());
        const auto& bom_obj = std::get<vise::luau::DataObject>(bom_parsed.value);
        CHECK(bom_obj.contains("ok") && bom_obj.at("ok") == vise::luau::DataValue(true));

        CHECK(!vise::luau::parse_json("\xEF\xBB\xBF", bad));
        CHECK(!vise::luau::parse_json("\xEF\xBB\xBF   \r\n", bad));
        CHECK(!vise::luau::parse_json("\xEF\xBB\xBF\xEF\xBB\xBF{}", bad));
    }

    // Embedded NUL via \u0000 rejected in strings, object keys, and menu bridge JSON.
    {
        CHECK(!vise::luau::parse_json("\"a\\u0000b\"", bad));
        CHECK(!vise::luau::parse_json("{\"k\\u0000\":1}", bad));
        CHECK(!vise::luau::parse_json("{\"nested\":{\"msg\":\"hi\\u0000\"}}", bad));
        CHECK(!vise::luau::write_menu_bridge_json("{\"menus\":[\"a\\u0000b\"]}", dir.path));
    }

    // Duplicate object keys rejected at root and nested levels (parse_json and ScriptStorage).
    {
        CHECK(!vise::luau::parse_json("{\"a\":1,\"a\":2}", bad));
        CHECK(!vise::luau::parse_json("{\"outer\":{\"k\":1,\"k\":2}}", bad));
        CHECK(!vise::luau::parse_json("[{\"x\":1,\"x\":2}]", bad));
    }

    // Nesting depth enforcement: empty containers respect max_depth and extreme max_depth is capped.
    {
        vise::luau::DataValue depth_val;
        CHECK(vise::luau::parse_json("42", depth_val, vise::luau::max_storage_bytes, 0u));
        CHECK(!vise::luau::parse_json("[]", depth_val, vise::luau::max_storage_bytes, 0u));
        CHECK(!vise::luau::parse_json("{}", depth_val, vise::luau::max_storage_bytes, 0u));
        CHECK(depth_val == vise::luau::DataValue(42.0));

        CHECK(vise::luau::parse_json("[]", depth_val, vise::luau::max_storage_bytes, 1u));
        CHECK(vise::luau::parse_json("[1,2]", depth_val, vise::luau::max_storage_bytes, 1u));
        CHECK(vise::luau::parse_json("{\"a\":1}", depth_val, vise::luau::max_storage_bytes, 1u));
        CHECK(!vise::luau::parse_json("[[]]", depth_val, vise::luau::max_storage_bytes, 1u));
        CHECK(!vise::luau::parse_json("{\"a\":{}}", depth_val, vise::luau::max_storage_bytes, 1u));

        CHECK(vise::luau::parse_json("[[]]", depth_val, vise::luau::max_storage_bytes, 2u));
        CHECK(vise::luau::parse_json("{\"a\":{\"b\":1}}", depth_val, vise::luau::max_storage_bytes, 2u));
        CHECK(!vise::luau::parse_json("[[[]]]", depth_val, vise::luau::max_storage_bytes, 2u));
        CHECK(!vise::luau::parse_json("{\"a\":{\"b\":{}}}", depth_val, vise::luau::max_storage_bytes, 2u));

        const std::string deep = std::string(70u, '[') + std::string(70u, ']');
        CHECK(!vise::luau::parse_json(deep, depth_val, vise::luau::max_storage_bytes,
                                      std::numeric_limits<std::size_t>::max(), 10000u));
    }

    // 4. ScriptStorage atomic persistence & cap enforcement.
    {
        vise::luau::ScriptStorage store(*good);
        CHECK(store.load());
        CHECK(store.set("greeting", vise::luau::DataValue(std::string("hello"))));
        CHECK(store.set("score", vise::luau::DataValue(99.5)));
        CHECK(store.keys().size() == 2u);

        // Oversized payload rejected without losing existing entries.
        vise::luau::DataObject big_obj;
        for (int i = 0; i < 6; ++i) {
            big_obj["k" + std::to_string(i)] =
                vise::luau::DataValue(std::string(14000, 'x'));
        }
        CHECK(!store.set("too_big", vise::luau::DataValue(std::move(big_obj))));
        CHECK(store.get("greeting").has_value());
    }

    // Three legal values together exceed the generic JSON parser's budget.
    // The store must accept its own output without relaxing other JSON callers.
    {
        const auto path = good->parent_path() / "large.json";
        vise::luau::ScriptStorage store(path);
        const vise::luau::DataArray values(vise::luau::max_data_nodes - 1u, vise::luau::DataValue(1.0));
        for (const char* key : {"first", "second", "third"})
            CHECK(store.set(key, vise::luau::DataValue(values)));
        std::string json;
        CHECK(store.flush());
        CHECK(read_file_text(path, json) && !vise::luau::parse_json(json, parsed));
        vise::luau::ScriptStorage reopened(path);
        CHECK(reopened.load());
        CHECK(reopened.size() == 3u);
        CHECK(reopened.get("third") && *reopened.get("third") == vise::luau::DataValue(values));
        std::ofstream(path, std::ios::trunc) << R"({"key":1,"key":2})";
        CHECK(!reopened.load() && reopened.size() == 0u);
        std::ofstream(path, std::ios::trunc) << R"({"outer":{"dup":1,"dup":2}})";
        CHECK(!reopened.load() && reopened.size() == 0u);
        std::ofstream(path, std::ios::trunc) << R"({"msg":"bad\u0000nul"})";
        CHECK(!reopened.load() && reopened.size() == 0u);
        // The loader refuses a NUL in a string, so the store must never write one.
        {
            vise::luau::ScriptStorage writer(path);
            CHECK(writer.set("ok", vise::luau::DataValue(1.0)));
            CHECK(!writer.set("msg", vise::luau::DataValue(std::string("bad\0nul", 7))));
            vise::luau::DataObject nul_key;
            nul_key[std::string("k\0", 2)] = vise::luau::DataValue(1.0);
            CHECK(!writer.set("nested", vise::luau::DataValue(std::move(nul_key))));
            auto staged = writer.stage();
            CHECK(!staged.set("msg", vise::luau::DataValue(std::string("bad\0nul", 7))));
            CHECK(writer.flush());
            vise::luau::ScriptStorage check(path);
            CHECK(check.load() && check.size() == 1u);
        }
        std::ofstream(path, std::ios::binary | std::ios::trunc) << "\xEF\xBB\xBF" << R"({"bom":7})";
        CHECK(reopened.load() && reopened.size() == 1u);
        CHECK(reopened.get("bom") && *reopened.get("bom") == vise::luau::DataValue(7.0));
    }

#ifdef _WIN32
    // An open MSVC file stream denies delete sharing, including replacement.
    {
        const auto path = good->parent_path() / "busy.json";
        vise::luau::ScriptStorage store(path);
        CHECK(store.set("value", vise::luau::DataValue(1.0)));
        CHECK(store.flush());
        std::ifstream reader(path, std::ios::binary);
        CHECK(reader.is_open());
        CHECK(store.set("value", vise::luau::DataValue(2.0)));
        CHECK(!store.flush());
        CHECK(store.get("value") == vise::luau::DataValue(2.0));
        reader.close();
        vise::luau::ScriptStorage reopened(path);
        CHECK(reopened.load() && reopened.get("value") &&
              *reopened.get("value") == vise::luau::DataValue(1.0));
        for (const auto& entry : std::filesystem::directory_iterator(path.parent_path()))
            CHECK(entry.path().filename().string().find("busy.json.tmp.") != 0u);
        CHECK(store.flush());
        CHECK(reopened.load() && reopened.get("value") &&
              *reopened.get("value") == vise::luau::DataValue(2.0));
    }
    // A reader that lets go after a moment (a virus scan or the search indexer opening the
    // save) must not cost the write: the replace waits a short, bounded while for it.
    {
        const auto path = good->parent_path() / "brief.json";
        vise::luau::ScriptStorage store(path);
        CHECK(store.set("value", vise::luau::DataValue(1.0)));
        CHECK(store.flush());
        auto reader = std::make_unique<std::ifstream>(path, std::ios::binary);
        CHECK(reader->is_open());
        std::thread release([&reader] {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            reader.reset();
        });
        const bool saved = store.set("value", vise::luau::DataValue(2.0));
        release.join();
        CHECK(saved && store.flush());
        vise::luau::ScriptStorage reopened(path);
        CHECK(reopened.load() && reopened.get("value") &&
              *reopened.get("value") == vise::luau::DataValue(2.0));
    }
#endif

    // A failed commit preserves the destination. A failed background save can be retried.
    {
        const auto blocked = good->parent_path() / "blocked.json";
        const auto backup = good->parent_path() / "blocked-backup.json";
        vise::luau::ScriptStorage store(blocked);
        CHECK(store.set("score", vise::luau::DataValue(4.0)));
        auto staged = store.stage();
        CHECK(staged.set("score", vise::luau::DataValue(5.0)));
        CHECK(store.flush());
        std::filesystem::rename(blocked, backup);
        CHECK(std::filesystem::create_directory(blocked));
        CHECK(!store.commit(std::move(staged)));
        CHECK(store.get("score") && std::get<double>(store.get("score")->value) == 4.0);
        CHECK(std::filesystem::is_directory(blocked));
        CHECK(store.set("score", vise::luau::DataValue(6.0)));
        CHECK(!store.flush() && store.get("score") == vise::luau::DataValue(6.0));
        CHECK(std::filesystem::remove(blocked));
        std::filesystem::rename(backup, blocked);
        vise::luau::ScriptStorage reopened(blocked);
        CHECK(reopened.load() && reopened.get("score") == vise::luau::DataValue(4.0));
        CHECK(store.flush());
        CHECK(reopened.load() && reopened.get("score") == vise::luau::DataValue(6.0));
    }

    {
        using namespace vise::luau;
        const auto path = good->parent_path() / "burst.json";
        ScriptStorage store(path);
        store.pause_writer(true);
        bool accepted = true;
        for (int i = 0; i < 10; ++i)
            accepted = store.set("n", DataValue(static_cast<double>(i))) && accepted;
        const auto before = store.get("n");
        const bool absent = !std::filesystem::exists(path);
        store.pause_writer(false);
        CHECK(accepted && absent && before == DataValue(9.0));
        CHECK(store.flush() && store.replacement_count() == 1u);
        ScriptStorage reopened(path);
        CHECK(reopened.load() && reopened.get("n") == before);
        CHECK(store.remove("n") && store.flush());
        CHECK(reopened.load() && reopened.size() == 0u);

        std::atomic<bool> consistent{true};
        auto update = [&](const char* key) {
            for (int i = 0; i < 500; ++i) {
                const DataValue value(static_cast<double>(i));
                if (!store.set(key, value) || store.get(key) != value || store.keys().empty())
                    consistent = false;
            }
        };
        std::thread other(update, "other");
        update("main");
        other.join();
        CHECK(consistent && store.flush());
        CHECK(reopened.load() && reopened.get("main") == DataValue(499.0) &&
              reopened.get("other") == DataValue(499.0));
        CHECK(store.clear() && store.flush());
        CHECK(reopened.load() && reopened.size() == 0u);
    }

    // Lowering a limit applies to future writes. Destruction drains accepted updates.
    {
        using namespace vise::luau;
        const auto path = good->parent_path() / "lower-limit.json";
        const DataValue value(std::string(5000, 'x'));
        {
            ScriptStorage store(path);
            store.pause_writer(true);
            const bool accepted = store.set("value", value);
            store.set_max_bytes(4096u);
            const bool rejected = !store.set("value", value);
            store.pause_writer(false);
            CHECK(accepted && rejected);
        }
        ScriptStorage reopened(path);
        CHECK(reopened.load() && reopened.get("value") == value);
    }

    // Reload from disk in fresh instance.
    {
        vise::luau::ScriptStorage reloaded(*good);
        CHECK(reloaded.load());
        const auto g = reloaded.get("greeting");
        const auto s = reloaded.get("score");
        CHECK(g && g->is_string() && std::get<std::string>(g->value) == "hello");
        CHECK(s && s->is_number() && std::get<double>(s->value) == 99.5);
        CHECK(reloaded.remove("score"));
        CHECK(!reloaded.remove("score"));
        CHECK(reloaded.keys().size() == 1u);
        CHECK(reloaded.clear());
        CHECK(reloaded.keys().empty());
    }

    // Corrupt file recovery on load.
    {
        std::ofstream corrupt(*good, std::ios::binary | std::ios::trunc);
        corrupt << "{corrupt json!!!";
        corrupt.close();
        vise::luau::ScriptStorage store(*good);
        CHECK(!store.load());
        CHECK(store.keys().empty());
    }

    return true;
}

bool events_pubsub_and_hot_reload()
{
    TempDir dir("events-watch");
    CHECK(!dir.path.empty());

    // Script a: subscribes to "ping" and logs payload; also tests off().
    CHECK(dir.write("a.luau", R"(
        local count = 0
        local temp_tok = vise.events.on("temp", function()
            vise.log("temp should not fire")
        end)
        assert(type(temp_tok) == "number" and temp_tok >= 1)
        assert(vise.events.off(temp_tok) == true)
        assert(vise.events.off(temp_tok) == false)

        vise.events.on("ping", function(p)
            count += 1
            vise.log("a_v1:" .. tostring(count) .. ":" .. p.msg .. ":" .. tostring(p.nums[2]))
        end)
    )"));

    // Script b: emits "ping" and "temp" on each tick.
    CHECK(dir.write("b.luau", R"(
        local seq = 0
        vise.on_tick(function()
            seq += 1
            local t = vise.events.emit("temp", "ignored")
            assert(t == 0)
            local n = vise.events.emit("ping", { msg = "hi" .. tostring(seq), nums = { 10, 20, 30 } })
            vise.log("b_emitted:" .. tostring(n))
        end)
    )"));

    Host host;
    CHECK(host.start());
    CHECK(host.watch(dir.path) == VISE_OK);

    // Two polls at 0.25s to confirm initial directory snapshot.
    CHECK(host.core.dispatch(0.0) == VISE_OK);
    CHECK(host.core.dispatch(0.25) == VISE_OK);
    CHECK(host.logs.reload_failures == 0 && host.logs.tick_failures == 0 &&
          host.logs.event_failures == 0);
    CHECK(host.logs.infos.size() == 2u);
    CHECK(host.logs.infos[0] == "a_v1:1:hi1:20");
    CHECK(host.logs.infos[1] == "b_emitted:1");

    // Hot-reload a.luau -> old listener MUST be auto-cleaned, only v2 runs!
    CHECK(dir.write("a.luau", R"(
        vise.events.on("ping", function(p)
            vise.log("a_v2:" .. p.msg)
        end)
    )"));
    CHECK(host.core.dispatch(0.25) == VISE_OK); // Observe change
    CHECK(host.core.dispatch(0.25) == VISE_OK); // Confirm & reload + tick
    CHECK(host.logs.reload_failures == 0 && host.logs.event_failures == 0);
    // Find the last two info lines from the reloaded tick:
    CHECK(host.logs.infos.size() >= 2u);
    CHECK(host.logs.infos[host.logs.infos.size() - 2] == "a_v2:hi3");
    CHECK(host.logs.infos.back() == "b_emitted:1");

    // Rejected reload of a.luau: subscribes & emits before failing -> must NOT leak listener!
    CHECK(dir.write("a.luau", R"(
        vise.events.on("ping", function()
            vise.log("LEAKED_CANDIDATE")
        end)
        vise.events.emit("ping", { msg = "bad", nums = { 1, 2 } })
        local boom
        boom()
    )"));
    CHECK(host.core.dispatch(0.25) == VISE_OK);
    CHECK(host.core.dispatch(0.25) == VISE_OK);
    CHECK(host.logs.reload_failures == 1u);
    for (const auto& line : host.logs.infos) {
        CHECK(line != "LEAKED_CANDIDATE");
    }
    CHECK(host.logs.infos[host.logs.infos.size() - 2] == "a_v2:hi5");
    CHECK(host.logs.infos.back() == "b_emitted:1");

    // Delete a.luau -> subscription MUST be cleaned up automatically on unload!
    CHECK(std::filesystem::remove(dir.path / "a.luau"));
    CHECK(host.core.dispatch(0.25) == VISE_OK);
    CHECK(host.core.dispatch(0.25) == VISE_OK);
    CHECK(host.logs.last_info() == "b_emitted:0");
    host.plugin.stop();

    // Error containment + recursion depth cap (queue-source host).
    Host host2;
    CHECK(host2.start());
    CHECK(host2.queue(R"(
        local ok_ro = pcall(function() vise.events.emit = nil end)
        assert(not ok_ro)

        local peer_ran = false
        vise.events.on("boom", function()
            error("listener failed")
        end)
        vise.events.on("boom", function(v)
            peer_ran = (v == "still_here")
        end)

        local depth_hit = false
        vise.events.on("loop", function(n)
            local ok, err = pcall(vise.events.emit, "loop", n + 1)
            if not ok and string.find(tostring(err), "recursion", 1, true) ~= nil then
                depth_hit = true
            end
        end)

        vise.on_tick(function()
            local delivered = vise.events.emit("boom", "still_here")
            assert(delivered == 2)
            assert(peer_ran == true)
            vise.events.emit("loop", 0)
            assert(depth_hit == true)
            vise.log("events_guard_ok")
        end)
    )") == VISE_OK);
    CHECK(host2.core.dispatch(0.016) == VISE_OK);
    CHECK(host2.logs.reload_failures == 0 && host2.logs.tick_failures == 0);
    CHECK(host2.logs.event_failures == 1u);
    CHECK(host2.logs.last_info() == "events_guard_ok");
    return true;
}

bool native_to_luau_event_channel()
{
    struct ReceivedEvent {
        std::string name;
        std::string payload;
    };
    struct NativeBridgeState {
        const vise_host_api_v1* host = nullptr;
        vise_handle_t sub_ask{};
        vise_handle_t sub_empty{};
        vise_handle_t sub_leaked{};
        std::vector<ReceivedEvent> received;
    };

    static NativeBridgeState* active_bridge = nullptr;

    const auto on_luau_event = [](void* user, vise_str_view_t name,
                                  vise_str_view_t payload) noexcept {
        auto& st = *static_cast<NativeBridgeState*>(user);
        const std::string name_str(vise::view(name));
        const std::string payload_str(vise::view(payload));
        st.received.push_back({name_str, payload_str});
        // Synchronously emit a reply back into Luau while Luau holds runtime_mutex:
        // verifies deadlock-free bidirectional ping-pong on the script tick thread.
        if (name_str == "luau:ask" && st.host) {
            (void)vise::Host(st.host).emit_event("native:reply", "{\"ack\":7}");
        }
    };

    const auto bridge_init = [](const vise_host_api_v1* host,
                                vise_plugin_info_v1* info) noexcept -> vise_status_t {
        const vise::Host api(host);
        if (const auto st = api.check(); st != VISE_OK)
            return st;
        if (!api.has_events())
            return VISE_ERR_NOT_SUPPORTED;
        if (const auto st = vise::fill_info(info, "native-event-bridge", "1.0.0", "test");
            st != VISE_OK) {
            return st;
        }
        active_bridge->host = host;
        return VISE_OK;
    };

    const auto bridge_shutdown = [](const vise_host_api_v1* host) noexcept {
        if (!active_bridge || active_bridge->host != host)
            return;
        const vise::Host api(host);
        if (vise_handle_valid(active_bridge->sub_ask))
            (void)api.unsubscribe_event(active_bridge->sub_ask);
        if (vise_handle_valid(active_bridge->sub_empty))
            (void)api.unsubscribe_event(active_bridge->sub_empty);
        if (vise_handle_valid(active_bridge->sub_leaked))
            (void)api.unsubscribe_event(active_bridge->sub_leaked);
        active_bridge->host = nullptr;
    };

    // Mock native invoked from inside a Luau event handler driven by a native plugin.
    int native_call_count = 0;
    const auto mock_native = [](void* user, vise::core::NativeCallContext& ctx) noexcept {
        ++*static_cast<int*>(user);
        ctx.return_count = 1u;
        ctx.returns[0] = 99u;
        return VISE_OK;
    };

    vise::core::NativeRegistry registry;
    CHECK(registry.register_native(0x1122334455667788ULL, mock_native, &native_call_count,
                                   "TEST::PING_NATIVE") == VISE_OK);

    Host host;
    host.core.set_native_registry(&registry);
    CHECK(host.start());

    NativeBridgeState bridge{};
    active_bridge = &bridge;
    Core::Plugin native_plugin(host.core);
    CHECK(native_plugin.start(bridge_init, bridge_shutdown) == VISE_OK);
    const vise::Host native_api(bridge.host);
    CHECK(native_api.subscribe_event("luau:ask", on_luau_event, &bridge, &bridge.sub_ask) ==
          VISE_OK);
    CHECK(native_api.subscribe_event("luau:empty", on_luau_event, &bridge, &bridge.sub_empty) ==
          VISE_OK);
    CHECK(native_api.subscribe_event("luau:leaked", on_luau_event, &bridge, &bridge.sub_leaked) ==
          VISE_OK);

    CHECK(host.queue(R"(
        local ask_self_hits = 0
        local reply_ack = 0

        vise.events.on("native:spawn", function(p)
            assert(type(p) == "table")
            assert(p.model == "adder")
            assert(p.hp == 250)
            assert(p.flag == true)
            assert(p.tags[1] == "fast" and p.tags[2] == "red")
            local res = vise.native.call("TEST::PING_NATIVE", "->i32")
            assert(res == 99)
            vise.log("luau_got_spawn:" .. p.model .. ":" .. tostring(res))
        end)

        vise.events.on("native:nil", function(p)
            assert(p == nil)
            vise.log("luau_got_nil")
        end)

        vise.events.on("native:bg", function(p)
            assert(type(p) == "table" and p.from == "thread")
            vise.log("luau_got_bg:" .. p.from)
        end)

        vise.events.on("luau:ask", function(_p)
            ask_self_hits += 1
        end)

        vise.events.on("native:reply", function(p)
            assert(type(p) == "table" and p.ack == 7)
            reply_ack = p.ack
        end)

        local ran = false
        vise.on_tick(function()
            if ran then return end
            ran = true
            local n = vise.events.emit("luau:ask", { id = 7, label = "hello" })
            assert(n == 1)
            assert(ask_self_hits == 1) -- Must NOT double-deliver via host echo!
            assert(reply_ack == 7)     -- Synchronous native reply arrived inline!
            local e = vise.events.emit("luau:empty")
            assert(e == 0)
            vise.log("ping_pong_ok")
        end)
    )") == VISE_OK);

    // Tick 1: load script, run on_tick (Luau -> C++ -> Luau ping-pong).
    CHECK(host.core.dispatch(0.016) == VISE_OK);
    CHECK(host.logs.reload_failures == 0u && host.logs.tick_failures == 0u &&
          host.logs.event_failures == 0u);
    CHECK(host.logs.last_info() == "ping_pong_ok");
    CHECK(bridge.received.size() == 2u);
    CHECK(bridge.received[0].name == "luau:ask");
    CHECK(bridge.received[0].payload == "{\"id\":7,\"label\":\"hello\"}");
    CHECK(bridge.received[1].name == "luau:empty");
    CHECK(bridge.received[1].payload.empty());

    // Emit from background thread + empty payload + malformed JSON (must drop safely).
    std::thread bg([&]() {
        (void)native_api.emit_event(
            "native:spawn",
            "{\"model\":\"adder\",\"hp\":250,\"flag\":true,\"tags\":[\"fast\",\"red\"]}");
        (void)native_api.emit_event("native:nil", "");
        (void)native_api.emit_event("native:bg", "{\"from\":\"thread\"}");
        (void)native_api.emit_event("native:spawn", "{broken_json");
    });
    bg.join();

    // Tick 2: drains queued native events into Luau on the script tick thread.
    CHECK(host.core.dispatch(0.016) == VISE_OK);
    CHECK(host.logs.tick_failures == 0u && host.logs.event_failures == 0u);
    CHECK(native_call_count == 1);
    const auto has_info = [&](std::string_view needle) {
        for (const auto& s : host.logs.infos) {
            if (s == needle)
                return true;
        }
        return false;
    };
    CHECK(has_info("luau_got_spawn:adder:99"));
    CHECK(has_info("luau_got_nil"));
    CHECK(has_info("luau_got_bg:thread"));

    // Failed reload that calls vise.events.emit before erroring must NOT leak to native plugin.
    CHECK(host.queue(R"(
        vise.events.emit("luau:leaked", { bad = true })
        error("abort reload")
    )") == VISE_OK);
    CHECK(host.core.dispatch(0.016) == VISE_OK);
    CHECK(host.logs.reload_failures == 1u);
    CHECK(bridge.received.size() == 2u);

    native_plugin.stop();
    host.plugin.stop();
    active_bridge = nullptr;
    return true;
}

bool storage_persistence_and_isolation()
{
    // Rejecting a script must discard its initialization writes. The next
    // replacement must see the old data, even after a clear and a failed edit.
    constexpr auto initial = R"(
        assert(vise.storage.set("score", 10))
        vise.on_tick(function() vise.log("score=" .. tostring(vise.storage.get("score"))) end)
    )";
    constexpr auto broken = R"(
        assert(vise.storage.get("score") == 10)
        assert(vise.storage.remove("score"))
        assert(vise.storage.set("scratch", 11))
        assert(vise.storage.clear())
        assert(vise.storage.set("score", 99))
        assert(vise.storage.get("score") == 99)
        error("abort storage migration")
    )";
    constexpr auto repaired = R"(
        assert(vise.storage.get("score") == 10)
        assert(vise.storage.set("score", 20))
        vise.log("migration committed")
    )";
    for (bool watched : {true, false}) {
        TempDir saves("storage-reload");
        CHECK(!saves.path.empty());
        const auto file = saves.path / ".data/save.json";
        Host host;
        CHECK(host.start());
        if (watched)
            CHECK(host.watch(saves.path) == VISE_OK);
        auto load = [&](const char* source) {
            if (watched) {
                if (!saves.write("save.luau", source) || host.core.dispatch(0.25) != VISE_OK)
                    return false;
            } else if (host.queue(source) != VISE_OK) {
                return false;
            }
            return host.core.dispatch(0.25) == VISE_OK;
        };
        CHECK(load(initial));
        CHECK(host.logs.last_info() == "score=10");
        std::string before, after;
        CHECK(!watched || read_file_text(file, before));
        CHECK(load(broken));
        CHECK(host.logs.reload_failures == 1 && host.logs.last_info() == "score=10");
        CHECK(host.logs.errors.back().find("abort storage migration") != std::string::npos);
        CHECK(!watched || (read_file_text(file, after) && before == after));
        CHECK(load(repaired));
        CHECK(host.logs.reload_failures == 1 && host.logs.last_info() == "migration committed");
        CHECK(!watched || (read_file_text(file, after) && after == R"({"score":20})"));
        host.plugin.stop();
    }

    TempDir dir("storage-watch");
    CHECK(!dir.path.empty());

    CHECK(dir.write("alpha.luau", R"(
        local ok_ro = pcall(function() vise.storage.set = nil end)
        assert(not ok_ro)
        local ok_bad_k = pcall(vise.storage.get, "")
        local ok_bad_v = pcall(vise.storage.set, "fn", function() end)
        local ok_nan = pcall(vise.storage.set, "nan", 0 / 0)
        assert(not ok_bad_k and not ok_bad_v and not ok_nan)
        -- The file could not be read back with a NUL in a string: refuse it with a clear message.
        for _, value in { "a\0b", { note = "x\0" }, { ["k\0"] = 1 } } do
            local ok_nul, err_nul = pcall(vise.storage.set, "nul", value)
            assert(not ok_nul and string.find(tostring(err_nul), "NUL", 1, true), tostring(err_nul))
        end

        assert(vise.storage.set("flag", true) == true)
        assert(vise.storage.set("num", 123.5) == true)
        assert(vise.storage.set("str", "Vice City") == true)
        assert(vise.storage.set("arr", { 1, 2, 3 }) == true)
        assert(vise.storage.set("obj", { name = "Home", x = 10.5, y = -20.25 }) == true)
        assert(vise.storage.set("ephemeral", "bye") == true)
        assert(vise.storage.remove("ephemeral") == true)
        assert(vise.storage.remove("ephemeral") == false)

        -- Storage allows 1024 nodes per value. Events keep their 512-node cap.
        local array = table.create(1023, 0)
        assert(vise.storage.set("large", array))
        assert(not pcall(vise.events.emit, "large", array))
        array[1024] = 0
        assert(not pcall(vise.storage.set, "too_many", array))
        assert(vise.storage.remove("large"))

        -- Cap check: > 64 KiB must fail cleanly without losing saved keys.
        local big = {}
        for i = 1, 6 do
            big["k" .. tostring(i)] = string.rep("z", 14000)
        end
        assert(vise.storage.set("oversized", big) == false)

        local ks = vise.storage.keys()
        assert(#ks == 5)
        vise.on_unload(function(reason)
            assert(reason == "shutdown" and vise.storage.set("closed", true))
        end)
        vise.log("alpha_saved")
    )"));

    CHECK(dir.write("beta.luau", R"(
        -- Must be isolated from alpha.luau!
        assert(vise.storage.get("str") == nil)
        assert(vise.storage.set("str", "Beta Only") == true)
        vise.log("beta_saved")
    )"));

    // Session 1: write to disk.
    {
        Host host;
        CHECK(host.start());
        CHECK(host.watch(dir.path) == VISE_OK);
        CHECK(host.core.dispatch(0.0) == VISE_OK);
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.logs.reload_failures == 0 && host.logs.tick_failures == 0);
        CHECK(host.logs.infos.size() == 2u);
        host.plugin.stop();
    }

    // Verify JSON files exist in <scripts_dir>/.data/ and no stray .tmp files exist.
    const auto data_dir = dir.path / ".data";
    CHECK(std::filesystem::is_regular_file(data_dir / "alpha.json"));
    CHECK(std::filesystem::is_regular_file(data_dir / "beta.json"));
    for (const auto& entry : std::filesystem::directory_iterator(data_dir)) {
        const auto fname = entry.path().filename().string();
        CHECK(fname.find(".tmp.") == std::string::npos);
    }

    // Session 2: brand new plugin instance reads persisted data from disk!
    CHECK(dir.write("alpha.luau", R"(
        assert(vise.storage.get("flag") == true)
        assert(vise.storage.get("num") == 123.5)
        assert(vise.storage.get("str") == "Vice City")
        local arr = vise.storage.get("arr")
        assert(type(arr) == "table" and #arr == 3 and arr[3] == 3)
        local obj = vise.storage.get("obj")
        assert(type(obj) == "table" and obj.name == "Home" and obj.x == 10.5 and obj.y == -20.25)
        assert(vise.storage.get("ephemeral") == nil)
        assert(vise.storage.get("oversized") == nil)
        assert(vise.storage.get("closed") == true)
        assert(vise.storage.clear() == true)
        assert(#vise.storage.keys() == 0)
        vise.log("alpha_reloaded_and_cleared")
    )"));
    CHECK(dir.write("beta.luau", R"(
        assert(vise.storage.get("str") == "Beta Only")
        vise.log("beta_reloaded")
    )"));

    {
        Host host;
        CHECK(host.start());
        CHECK(host.watch(dir.path) == VISE_OK);
        CHECK(host.core.dispatch(0.0) == VISE_OK);
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.logs.reload_failures == 0 && host.logs.tick_failures == 0);
        CHECK(host.logs.infos.size() == 2u);
        CHECK(host.logs.infos[0] == "alpha_reloaded_and_cleared");
        CHECK(host.logs.infos[1] == "beta_reloaded");
        host.plugin.stop();
    }

    // Session 3: a save file that fails to load (corrupt JSON, or over the default 64 KiB
    // max_storage_bytes) must survive writes from the script and from its unload handler.
    const std::string corrupt = R"({"keep": tru)";
    const std::string oversized = "{\"big\":\"" + std::string(70000, 'z') + "\"}";
    CHECK(dir.write(".data/alpha.json", corrupt));
    CHECK(dir.write(".data/beta.json", oversized));
    const char* frozen_script = R"(
        assert(vise.storage.get("keep") == nil and vise.storage.get("big") == nil)
        assert(vise.storage.set("new", 1) == false)
        assert(vise.storage.remove("big") == false)
        assert(vise.storage.clear() == false)
        vise.on_unload(function(reason)
            vise.log("frozen unload:" .. reason .. ":" .. tostring(vise.storage.set("late", 2)))
        end)
        vise.log("frozen_ok")
    )";
    CHECK(dir.write("alpha.luau", frozen_script));
    CHECK(dir.write("beta.luau", frozen_script));
    {
        Host host;
        CHECK(host.start());
        CHECK(host.watch(dir.path) == VISE_OK);
        CHECK(host.core.dispatch(0.0) == VISE_OK);
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.logs.reload_failures == 0 && host.logs.tick_failures == 0);
        CHECK(host.logs.infos.size() == 2u);
        CHECK(host.logs.infos[0] == "frozen_ok" && host.logs.infos[1] == "frozen_ok");
        std::size_t frozen_warnings = 0;
        for (const auto& warn : host.logs.warns)
            frozen_warnings += warn.find("storage is read-only this session") != std::string::npos;
        CHECK(frozen_warnings == 2u);
        host.plugin.stop();
        CHECK(host.logs.unload_failures == 0);
        CHECK(std::count(host.logs.infos.begin(), host.logs.infos.end(),
                         "frozen unload:shutdown:false") == 2);
    }
    std::string alpha_after;
    std::string beta_after;
    CHECK(read_file_text(data_dir / "alpha.json", alpha_after) && alpha_after == corrupt);
    CHECK(read_file_text(data_dir / "beta.json", beta_after) && beta_after == oversized);

    return true;
}

bool input_offline_and_invalid_keys()
{
    Host host;
    CHECK(host.start());
    CHECK(host.queue(R"(
        local ok_ro = pcall(function() vise.input.is_down = nil end)
        assert(not ok_ro)

        -- Friendly names & numeric VKs return boolean (false when offline/not foreground).
        for _, key in ipairs({ "F7", "f7", "W", "w", "SPACE", "SHIFT", "NUMPAD5", "CTRL", "ENTER", 0x76, 0x20 }) do
            assert(type(vise.input.is_down(key)) == "boolean")
            assert(type(vise.input.just_pressed(key)) == "boolean")
        end

        -- Invalid key names & out-of-range numbers safely return false.
        for _, bad in ipairs({ "", "NO_SUCH_KEY", "F0", "F99", -1, 256, 1.5, 0 / 0 }) do
            assert(vise.input.is_down(bad) == false)
            assert(vise.input.just_pressed(bad) == false)
        end

        -- Wrong types raise pcall-catchable errors.
        local ok1 = pcall(vise.input.is_down, nil)
        local ok2 = pcall(vise.input.just_pressed, {})
        assert(not ok1 and not ok2)

        vise.on_tick(function()
            assert(vise.input.is_down("INVALID") == false)
            assert(vise.input.just_pressed("INVALID") == false)
            assert(type(vise.input.just_pressed("F2")) == "boolean")
            assert(type(vise.input.just_pressed("NUMPAD5")) == "boolean")
            vise.log("input_ok")
        end)
    )") == VISE_OK);

    CHECK(host.core.dispatch(0.016) == VISE_OK);
    CHECK(host.core.dispatch(0.016) == VISE_OK);
    CHECK(host.logs.reload_failures == 0 && host.logs.tick_failures == 0);
    CHECK(host.logs.last_info() == "input_ok");
    // An unknown name answers false, and says so once (a typo would otherwise fail silently).
    const auto warned = [](const Logs& logs, std::string_view text) {
        return std::count_if(logs.warns.begin(), logs.warns.end(),
                             [&](const std::string& w) { return w.find(text) != std::string::npos; });
    };
    CHECK(warned(host.logs, "vise.input does not know the key name 'NO_SUCH_KEY'") == 1);
    CHECK(warned(host.logs, "the key name 'INVALID'") == 1);
    CHECK(warned(host.logs, "the key name ''") == 1);
    CHECK(warned(host.logs, "the key name 'F7'") == 0 && warned(host.logs, "the key name 'f7'") == 0);
    host.plugin.stop();

    // Gamepad, no XInput module loaded: everything answers "no pad" without an error.
    {
        Host pad_host;
        CHECK(pad_host.start());
        CHECK(pad_host.queue(R"(
            assert(not pcall(function() vise.input.pad_is_down = nil end))
            assert(vise.input.pad_connected() == false)
            assert(vise.input.pad_type() == "none")
            assert(vise.input.pad_name() == nil)
            assert(vise.input.pad_backend() == "none")
            for _, button in ipairs({ "A", "a", "CROSS", "LB", "L1", "RT", "DPAD_UP", "START", "OPTIONS", "CREATE", "TOUCHPAD", "GUIDE", "LS" }) do
                assert(vise.input.pad_is_down(button) == false)
                assert(vise.input.pad_just_pressed(button) == false)
            end
            for _, axis in ipairs({ "LX", "LY", "RX", "RY", "LT", "RT" }) do
                assert(vise.input.pad_axis(axis) == 0)
            end

            -- Unknown names answer false / 0; wrong types raise pcall-catchable errors.
            for _, bad in ipairs({ "", "NO_SUCH_BUTTON", "F7", "LX" }) do
                assert(vise.input.pad_is_down(bad) == false)
                assert(vise.input.pad_just_pressed(bad) == false)
            end
            assert(vise.input.pad_axis("") == 0)
            assert(vise.input.pad_axis("A") == 0)
            assert(not pcall(vise.input.pad_is_down, nil))
            assert(not pcall(vise.input.pad_just_pressed, 12))
            assert(not pcall(vise.input.pad_axis, {}))

            vise.on_tick(function()
                assert(vise.input.pad_connected() == false)
                assert(vise.input.pad_type() == "none")
                assert(vise.input.pad_name() == nil)
                assert(vise.input.pad_backend() == "none")
                assert(vise.input.pad_is_down("A") == false)
                assert(vise.input.pad_just_pressed("A") == false)
                assert(vise.input.pad_axis("LX") == 0)
                vise.log("pad_offline_ok")
            end)
        )") == VISE_OK);
        CHECK(pad_host.core.dispatch(0.016) == VISE_OK);
        CHECK(pad_host.core.dispatch(0.016) == VISE_OK);
        CHECK(pad_host.logs.reload_failures == 0 && pad_host.logs.tick_failures == 0);
        CHECK(pad_host.logs.last_info() == "pad_offline_ok");
        CHECK(warned(pad_host.logs, "does not know the button name 'NO_SUCH_BUTTON'") == 1);
        CHECK(warned(pad_host.logs, "the button name 'LX'") == 1 && warned(pad_host.logs, "the axis name 'A'") == 1);
        CHECK(warned(pad_host.logs, "the button name 'A'") == 0 && warned(pad_host.logs, "the axis name 'LX'") == 0);
        pad_host.plugin.stop();
    }

#ifdef _WIN32
    // Gamepad through a stand-in xinput1_4.dll: the plugin reads the XInput module the
    // process already has, so loading the fixture first is all it takes.
    {
        using FakeSetFn = void(__cdecl*)(std::uint32_t, int, std::uint16_t, std::uint8_t,
                                         std::uint8_t, std::int16_t, std::int16_t,
                                         std::int16_t, std::int16_t);
        using FakePollsFn = std::uint32_t(__cdecl*)(void);
        OfflineModule fake{luau_fake_xinput_path};
        CHECK(fake.loaded());
        const auto fake_set = fake.symbol<FakeSetFn>("fake_xinput_set");
        const auto fake_polls = fake.symbol<FakePollsFn>("fake_xinput_polls");
        CHECK(fake_set && fake_polls);

        TempDir dir("pad-watch");
        CHECK(!dir.path.empty());
        // Two scripts: each keeps its own pressed edge.
        const char* const reporter = R"(
            local name = "%s"
            vise.on_tick(function()
                local parts = {
                    tostring(vise.input.pad_connected()),
                    tostring(vise.input.pad_is_down("A")),
                    tostring(vise.input.pad_just_pressed("A")),
                    tostring(vise.input.pad_is_down("RT")),
                    tostring(vise.input.pad_just_pressed("dpad_left")),
                    string.format("%%.2f", vise.input.pad_axis("LX")),
                    string.format("%%.2f", vise.input.pad_axis("RY")),
                    string.format("%%.2f", vise.input.pad_axis("LT")),
                }
                vise.log(name .. " " .. table.concat(parts, " "))
            end)
        )";
        char source[2048]{};
        std::snprintf(source, sizeof(source), reporter, "p1");
        CHECK(dir.write("p1.luau", source));
        std::snprintf(source, sizeof(source), reporter, "p2");
        CHECK(dir.write("p2.luau", source));

        Host pad_host;
        CHECK(pad_host.start());
        CHECK(pad_host.watch(dir.path) == VISE_OK);
        const auto tick = [&pad_host] { return pad_host.core.dispatch(0.016) == VISE_OK; };
        const auto last_two = [&pad_host](std::string_view p1, std::string_view p2) {
            const auto& infos = pad_host.logs.infos;
            return infos.size() >= 2u && infos[infos.size() - 2] == p1 && infos.back() == p2;
        };

        // No pad plugged in yet; nothing was polled before a script asked.
        CHECK(fake_polls() == 0u);
        CHECK(pad_host.core.dispatch(0.0) == VISE_OK);
        CHECK(pad_host.core.dispatch(0.25) == VISE_OK);
        CHECK(pad_host.logs.reload_failures == 0 && pad_host.logs.tick_failures == 0);
        CHECK(last_two("p1 false false false false false 0.00 0.00 0.00",
                       "p2 false false false false false 0.00 0.00 0.00"));
        CHECK(fake_polls() == 4u); // one look at each slot, then no rescan for 500 ms
        CHECK(tick());
        CHECK(fake_polls() == 4u);

        // A pad on slot 1 with A held and the left stick pushed right is found on the next
        // rescan. "Just pressed" fires once, in both scripts.
        fake_set(1u, 1, 0x1000u, 0u, 0u, 32767, 0, 0, 0);
        std::this_thread::sleep_for(std::chrono::milliseconds(600));
        CHECK(tick());
        CHECK(last_two("p1 true true true false false 1.00 0.00 0.00",
                       "p2 true true true false false 1.00 0.00 0.00"));
        CHECK(tick());
        CHECK(last_two("p1 true true false false false 1.00 0.00 0.00",
                       "p2 true true false false false 1.00 0.00 0.00"));

        // Release A, pull both triggers, press D-pad left, pull the right stick down.
        fake_set(1u, 1, 0x0004u, 255u, 200u, 0, 0, 0, -32768);
        CHECK(tick());
        CHECK(last_two("p1 true false false true true 0.00 -1.00 1.00",
                       "p2 true false false true true 0.00 -1.00 1.00"));
        CHECK(tick());
        CHECK(last_two("p1 true false false true false 0.00 -1.00 1.00",
                       "p2 true false false true false 0.00 -1.00 1.00"));

        // Press A again: a new edge.
        fake_set(1u, 1, 0x1000u, 0u, 0u, 0, 0, 0, 0);
        CHECK(tick());
        CHECK(last_two("p1 true true true false false 0.00 0.00 0.00",
                       "p2 true true true false false 0.00 0.00 0.00"));

        // Unplugged: everything reads as released at once.
        fake_set(1u, 0, 0u, 0u, 0u, 0, 0, 0, 0);
        CHECK(tick());
        CHECK(last_two("p1 false false false false false 0.00 0.00 0.00",
                       "p2 false false false false false 0.00 0.00 0.00"));
        CHECK(pad_host.logs.reload_failures == 0 && pad_host.logs.tick_failures == 0);
        pad_host.plugin.stop();

        // Native PlayStation DualSense via stand-in SDL3.dll (both fake_xinput and fake_sdl3
        // loaded in process: verifies DualSense priority, PlayStation + Xbox aliases, pad_type /
        // pad_name / pad_backend, runner safety, and clean fallback to XInput on disconnect).
        using FakeSdlResetFn = void(__cdecl*)(int);
        using FakeSdlSetPadFn = void(__cdecl*)(std::uint32_t, int, int, std::uint16_t,
                                               std::uint16_t, const char*, std::uint32_t,
                                               std::int16_t, std::int16_t, std::int16_t,
                                               std::int16_t, std::int16_t, std::int16_t);
        using FakeSdlCountFn = std::uint32_t(__cdecl*)(void);
        using FakeSdlOpenFn = int(__cdecl*)(void);

        OfflineModule fake_sdl{luau_fake_sdl3_path};
        CHECK(fake_sdl.loaded());
        const auto sdl_reset = fake_sdl.symbol<FakeSdlResetFn>("fake_sdl3_reset");
        const auto sdl_host_init = fake_sdl.symbol<FakeSdlResetFn>("fake_sdl3_host_init");
        const auto sdl_open_calls = fake_sdl.symbol<FakeSdlCountFn>("fake_sdl3_open_calls");
        const auto sdl_set = fake_sdl.symbol<FakeSdlSetPadFn>("fake_sdl3_set_pad");
        const auto sdl_inits = fake_sdl.symbol<FakeSdlCountFn>("fake_sdl3_init_calls");
        const auto sdl_quits = fake_sdl.symbol<FakeSdlCountFn>("fake_sdl3_quit_calls");
        const auto sdl_updates = fake_sdl.symbol<FakeSdlCountFn>("fake_sdl3_update_calls");
        const auto sdl_opens = fake_sdl.symbol<FakeSdlOpenFn>("fake_sdl3_open_handles");
        CHECK(sdl_reset && sdl_set && sdl_inits && sdl_quits && sdl_updates && sdl_opens &&
              sdl_host_init && sdl_open_calls);

        // The runner loads SDL3 before it initializes its gamepad subsystem.
        sdl_reset(0);
        const std::uint32_t ds_buttons =
            (1u << vise::luau::sdl3::kButtonSouth) |
            (1u << vise::luau::sdl3::kButtonLeftShoulder) |
            (1u << vise::luau::sdl3::kButtonTouchpad);
        sdl_set(7u, 1, vise::luau::sdl3::kTypePs5, vise::luau::sdl3::kVendorSony,
                vise::luau::sdl3::kProductDualSense, "DualSense Wireless Controller",
                ds_buttons, 0, -32768, 0, 32767, 32767, 0);
        // Also connect XInput slot 0 to verify DualSense SDL3 takes priority over XInput.
        fake_set(0u, 1, 0x2000u, 0u, 0u, 0, 0, 0, 0);

        Host ds_host;
        CHECK(ds_host.start());
        CHECK(ds_host.queue(R"(
            vise.on_tick(function()
                local parts = {
                    tostring(vise.input.pad_connected()),
                    tostring(vise.input.pad_type()),
                    tostring(vise.input.pad_backend()),
                    tostring(vise.input.pad_name()),
                    tostring(vise.input.pad_is_down("A")),
                    tostring(vise.input.pad_is_down("CROSS")),
                    tostring(vise.input.pad_is_down("LB")),
                    tostring(vise.input.pad_is_down("L1")),
                    tostring(vise.input.pad_just_pressed("TOUCHPAD")),
                    tostring(vise.input.pad_is_down("L2")),
                    string.format("%.2f", vise.input.pad_axis("LY")),
                    string.format("%.2f", vise.input.pad_axis("RY")),
                    tostring(vise.input.pad_is_down("B")),
                }
                vise.log(table.concat(parts, "|"))
            end)
        )") == VISE_OK);

        CHECK(ds_host.core.dispatch(0.016) == VISE_OK);
        CHECK(sdl_inits() == 0u && sdl_open_calls() == 0u);
        CHECK(ds_host.logs.last_info() ==
              "true|xbox|xinput|XInput Controller|false|false|false|false|false|false|0.00|0.00|true");
        sdl_host_init(1);

        // DualSense active with Cross/A, L1/LB, Touchpad (just pressed), L2, LY=+1, RY=-1.
        CHECK(ds_host.core.dispatch(0.016) == VISE_OK);
        CHECK(ds_host.logs.reload_failures == 0 && ds_host.logs.tick_failures == 0);
        CHECK(ds_host.logs.last_info() ==
              "true|dualsense|sdl3|DualSense Wireless Controller|true|true|true|true|true|true|1.00|-1.00|false");

        // Tick 2: Touchpad held, so just_pressed becomes false.
        CHECK(ds_host.core.dispatch(0.016) == VISE_OK);
        CHECK(ds_host.logs.last_info() ==
              "true|dualsense|sdl3|DualSense Wireless Controller|true|true|true|true|false|true|1.00|-1.00|false");

        // Disconnect DualSense: clean immediate fallback to XInput slot 0 (which has B=0x2000 held).
        sdl_set(7u, 0, vise::luau::sdl3::kTypePs5, vise::luau::sdl3::kVendorSony,
                vise::luau::sdl3::kProductDualSense, "DualSense Wireless Controller",
                0u, 0, 0, 0, 0, 0, 0);
        CHECK(ds_host.core.dispatch(0.016) == VISE_OK);
        CHECK(ds_host.logs.last_info() ==
              "true|xbox|xinput|XInput Controller|false|false|false|false|false|false|0.00|0.00|true");

        // Disconnect XInput too: cleanly reports disconnected / none / nil.
        fake_set(0u, 0, 0u, 0u, 0u, 0, 0, 0, 0);
        CHECK(ds_host.core.dispatch(0.016) == VISE_OK);
        CHECK(ds_host.logs.last_info() ==
              "false|none|none|nil|false|false|false|false|false|false|0.00|0.00|false");

        ds_host.plugin.stop();
        // The plugin just borrowed the runner's SDL_Gamepad handle.
        CHECK(sdl_inits() == 0u);
        CHECK(sdl_quits() == 0u);
        CHECK(sdl_updates() == 0u);
        CHECK(sdl_opens() == 0 && sdl_open_calls() == 0u);
    }
#endif
    return true;
}

struct MockShowcaseState {
    static constexpr uint64_t ped_lo = 0x1020304050607080ULL;
    static constexpr uint64_t ped_hi = 0x90A0B0C0D0E0F001ULL;
    static constexpr uint64_t veh_lo = 0x2233445566778899ULL;
    static constexpr uint64_t veh_hi = 0xAABBCCDDEEFF0011ULL;
    bool set_vel_called = false;
    bool teleport_called = false;
    bool heading_called = false;
    bool focus_called = false;
    bool clear_focus_called = false;
    bool weather_state_called = false;
    bool beaufort_called = false;
    int32_t last_beaufort = -99;
    bool last_beaufort_enable = false;
    bool gravity_well_called = false;
    bool delete_well_called = false;
    float well_x = 0.0f;
    float well_y = 0.0f;
    float well_z = 0.0f;
    float last_time_scale = 1.0f;
    bool entity_gravity_restored = false;
    bool veh_fixed_called = false;
    int tyre_fixed_count = 0;
    bool siren_called = false;
    bool fullbeam_called = false;
    float vel_x = 0.0f;
    float vel_y = 0.0f;
    float vel_z = 0.0f;
    float tp_x = 0.0f;
    float tp_y = 0.0f;
    float tp_z = 0.0f;
    float tp_heading = 0.0f;
};

vise_status_t mock_ped_id(void*, vise::core::NativeCallContext& ctx) noexcept
{
    ctx.set_return_u64(MockShowcaseState::ped_lo, 0u);
    ctx.set_return_u64(MockShowcaseState::ped_hi, 1u);
    return VISE_OK;
}

vise_status_t mock_veh_handle(void*, vise::core::NativeCallContext& ctx) noexcept
{
    ctx.set_return_u64(MockShowcaseState::veh_lo, 0u);
    ctx.set_return_u64(MockShowcaseState::veh_hi, 1u);
    return VISE_OK;
}

vise_status_t mock_forward_north(void*, vise::core::NativeCallContext& ctx) noexcept
{
    const uint32_t bx = std::bit_cast<uint32_t>(0.0f);
    const uint32_t by = std::bit_cast<uint32_t>(1.0f);
    const uint32_t bz = std::bit_cast<uint32_t>(0.0f);
    ctx.set_return_u64(static_cast<uint64_t>(bx) | (static_cast<uint64_t>(by) << 32u), 0u);
    ctx.set_return_u64(static_cast<uint64_t>(bz), 1u);
    return VISE_OK;
}

vise_status_t mock_zero_vec3(void*, vise::core::NativeCallContext& ctx) noexcept
{
    ctx.set_return_u64(0u, 0u);
    ctx.set_return_u64(0u, 1u);
    return VISE_OK;
}

vise_status_t mock_set_focus(void* user, vise::core::NativeCallContext&) noexcept
{
    static_cast<MockShowcaseState*>(user)->focus_called = true;
    return VISE_OK;
}

vise_status_t mock_clear_focus(void* user, vise::core::NativeCallContext&) noexcept
{
    static_cast<MockShowcaseState*>(user)->clear_focus_called = true;
    return VISE_OK;
}

vise_status_t mock_set_weather_state(void* user, vise::core::NativeCallContext&) noexcept
{
    static_cast<MockShowcaseState*>(user)->weather_state_called = true;
    return VISE_OK;
}

vise_status_t mock_beaufort(void* user, vise::core::NativeCallContext& ctx) noexcept
{
    auto& st = *static_cast<MockShowcaseState*>(user);
    st.beaufort_called = true;
    st.last_beaufort = ctx.arg_i32(0u);
    st.last_beaufort_enable = ctx.arg_u64(1u) != 0u;
    return VISE_OK;
}

vise_status_t mock_create_gravity_well(void* user, vise::core::NativeCallContext& ctx) noexcept
{
    auto& st = *static_cast<MockShowcaseState*>(user);
    // Signature: i32, h (2 slots), f32 x (slot 3), f32 y (slot 4), f32 z (slot 5), ...
    st.well_x = ctx.arg_f32(3u);
    st.well_y = ctx.arg_f32(4u);
    st.well_z = ctx.arg_f32(5u);
    st.gravity_well_called = true;
    ctx.set_return_i32(7, 0u);
    return VISE_OK;
}

vise_status_t mock_delete_gravity_well(void* user, vise::core::NativeCallContext&) noexcept
{
    static_cast<MockShowcaseState*>(user)->delete_well_called = true;
    return VISE_OK;
}

vise_status_t mock_set_time_scale(void* user, vise::core::NativeCallContext& ctx) noexcept
{
    static_cast<MockShowcaseState*>(user)->last_time_scale = ctx.arg_f32(0u);
    return VISE_OK;
}

vise_status_t mock_set_entity_gravity(void* user, vise::core::NativeCallContext& ctx) noexcept
{
    if (ctx.arg_u64(2u) != 0u)
        static_cast<MockShowcaseState*>(user)->entity_gravity_restored = true;
    return VISE_OK;
}

vise_status_t mock_set_vehicle_fixed(void* user, vise::core::NativeCallContext&) noexcept
{
    static_cast<MockShowcaseState*>(user)->veh_fixed_called = true;
    return VISE_OK;
}

vise_status_t mock_set_tyre_fixed(void* user, vise::core::NativeCallContext&) noexcept
{
    ++static_cast<MockShowcaseState*>(user)->tyre_fixed_count;
    return VISE_OK;
}

vise_status_t mock_set_siren(void* user, vise::core::NativeCallContext&) noexcept
{
    static_cast<MockShowcaseState*>(user)->siren_called = true;
    return VISE_OK;
}

vise_status_t mock_set_fullbeam(void* user, vise::core::NativeCallContext&) noexcept
{
    static_cast<MockShowcaseState*>(user)->fullbeam_called = true;
    return VISE_OK;
}

vise_status_t mock_return_true(void*, vise::core::NativeCallContext& ctx) noexcept
{
    ctx.set_return_u64(1u, 0u);
    return VISE_OK;
}

vise_status_t mock_return_false(void*, vise::core::NativeCallContext& ctx) noexcept
{
    ctx.set_return_u64(0u, 0u);
    return VISE_OK;
}

vise_status_t mock_noop(void*, vise::core::NativeCallContext&) noexcept
{
    return VISE_OK;
}

vise_status_t mock_null_handle(void*, vise::core::NativeCallContext& ctx) noexcept
{
    ctx.set_return_u64(0u, 0u);
    ctx.set_return_u64(0u, 1u);
    return VISE_OK;
}

vise_status_t mock_coords(void*, vise::core::NativeCallContext& ctx) noexcept
{
    const uint32_t bx = std::bit_cast<uint32_t>(100.0f);
    const uint32_t by = std::bit_cast<uint32_t>(200.0f);
    const uint32_t bz = std::bit_cast<uint32_t>(25.0f);
    ctx.set_return_u64(static_cast<uint64_t>(bx) | (static_cast<uint64_t>(by) << 32u), 0u);
    ctx.set_return_u64(static_cast<uint64_t>(bz), 1u);
    return VISE_OK;
}

vise_status_t mock_cam_rot_rad(void*, vise::core::NativeCallContext& ctx) noexcept
{
    // 0 pitch, 0 roll, 0 rad yaw (+Y north).
    ctx.set_return_u64(0u, 0u);
    ctx.set_return_u64(0u, 1u);
    return VISE_OK;
}

vise_status_t mock_heading_rad(void*, vise::core::NativeCallContext& ctx) noexcept
{
    ctx.set_return_f32(1.5707963f, 0u); // pi/2 radians = 90 degrees
    return VISE_OK;
}

vise_status_t mock_speed(void*, vise::core::NativeCallContext& ctx) noexcept
{
    ctx.set_return_f32(10.0f, 0u);
    return VISE_OK;
}

vise_status_t mock_clock_hour(void*, vise::core::NativeCallContext& ctx) noexcept
{
    ctx.set_return_i32(18, 0u);
    return VISE_OK;
}

vise_status_t mock_clock_min(void*, vise::core::NativeCallContext& ctx) noexcept
{
    ctx.set_return_i32(45, 0u);
    return VISE_OK;
}

vise_status_t mock_set_velocity(void* user, vise::core::NativeCallContext& ctx) noexcept
{
    auto& st = *static_cast<MockShowcaseState*>(user);
    const uint64_t lo = ctx.arg_u64(2u);
    const uint64_t hi = ctx.arg_u64(3u);
    st.vel_x = std::bit_cast<float>(static_cast<uint32_t>(lo & 0xFFFFFFFFu));
    st.vel_y = std::bit_cast<float>(static_cast<uint32_t>(lo >> 32u));
    st.vel_z = std::bit_cast<float>(static_cast<uint32_t>(hi & 0xFFFFFFFFu));
    st.set_vel_called = true;
    return VISE_OK;
}

vise_status_t mock_set_coords_no_off(void* user, vise::core::NativeCallContext& ctx) noexcept
{
    auto& st = *static_cast<MockShowcaseState*>(user);
    const uint64_t lo = ctx.arg_u64(2u);
    const uint64_t hi = ctx.arg_u64(3u);
    st.tp_x = std::bit_cast<float>(static_cast<uint32_t>(lo & 0xFFFFFFFFu));
    st.tp_y = std::bit_cast<float>(static_cast<uint32_t>(lo >> 32u));
    st.tp_z = std::bit_cast<float>(static_cast<uint32_t>(hi & 0xFFFFFFFFu));
    st.teleport_called = true;
    return VISE_OK;
}

vise_status_t mock_set_heading(void* user, vise::core::NativeCallContext& ctx) noexcept
{
    auto& st = *static_cast<MockShowcaseState*>(user);
    st.tp_heading = ctx.arg_f32(2u);
    st.heading_called = true;
    return VISE_OK;
}

struct SimpleUiBridge {
    std::string click_label;
    std::vector<std::string> texts;
    std::vector<std::string> hud_texts;

    vise_luau_ui_bridge_v1 table() noexcept
    {
        vise_luau_ui_bridge_v1 b{};
        b.size = sizeof(b);
        b.ctx = this;
        b.begin_window = [](void*, const char*, float, float, float, float, uint32_t) -> int {
            return 1;
        };
        b.end_window = [](void*) {};
        b.text = [](void* ctx, const char* s) {
            static_cast<SimpleUiBridge*>(ctx)->texts.emplace_back(s ? s : "");
        };
        b.button = [](void* ctx, const char* label) -> int {
            auto& self = *static_cast<SimpleUiBridge*>(ctx);
            return (!self.click_label.empty() && label && self.click_label == label) ? 1 : 0;
        };
        b.checkbox = [](void*, const char*, int*) -> int { return 0; };
        b.slider_float = [](void*, const char*, float*, float, float) -> int { return 0; };
        b.slider_int = [](void*, const char*, int*, int, int) -> int { return 0; };
        b.separator = [](void*) {};
        b.same_line = [](void*) {};
        b.push_color = [](void*, uint32_t, float, float, float, float) {};
        b.pop_color = [](void*, int) {};
        b.draw_rect = [](void*, float, float, float, float, float, float, float, float, float) {};
        b.draw_text = [](void* ctx, float, float, const char* s, float, float, float, float) {
            static_cast<SimpleUiBridge*>(ctx)->hud_texts.emplace_back(s ? s : "");
        };
        b.draw_line = [](void*, float, float, float, float, float, float, float, float, float) {};
        return b;
    }
};

bool showcases_smoke()
{
    std::string super_src;
    std::string hud_src;
    std::string tour_src;
    std::string stunt_src;
    std::string storm_src;
    std::string grav_src;
    const auto examples_dir = std::filesystem::path(luau_examples_dir);
    CHECK(read_file_text(examples_dir / "super_powers.luau", super_src));
    CHECK(read_file_text(examples_dir / "session_logger_hud.luau", hud_src));
    CHECK(read_file_text(examples_dir / "leonida_tour.luau", tour_src));
    CHECK(read_file_text(examples_dir / "stunt_vehicle_plus.luau", stunt_src));
    CHECK(read_file_text(examples_dir / "storm_director.luau", storm_src));
    CHECK(read_file_text(examples_dir / "gravity_sandbox.luau", grav_src));

    TempDir dir("showcases");
    CHECK(!dir.path.empty());
    CHECK(dir.write("super_powers.luau", super_src));
    CHECK(dir.write("session_logger_hud.luau", hud_src));
    CHECK(dir.write("leonida_tour.luau", tour_src));
    CHECK(dir.write("stunt_vehicle_plus.luau", stunt_src));
    CHECK(dir.write("storm_director.luau", storm_src));
    CHECK(dir.write("gravity_sandbox.luau", grav_src));

    // Part A: offline mode (no natives) — all 6 showcase scripts compile, load, and tick cleanly.
    {
        Host host;
        CHECK(host.start());
        CHECK(host.watch(dir.path) == VISE_OK);
        CHECK(host.core.dispatch(0.0) == VISE_OK);
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(host.logs.reload_failures == 0 && host.logs.tick_failures == 0 &&
              host.logs.event_failures == 0);
        host.plugin.stop();
    }

    // Part B: with mock NativeRegistry + UI bridge + cross-script events + disk persistence.
    {
        MockShowcaseState st{};
        vise::core::NativeRegistry reg;
        CHECK(reg.register_native(0x6471F11FF69D8A77ULL, mock_ped_id, &st, "PLAYER::PLAYER_PED_ID") == VISE_OK);
        CHECK(reg.register_native(0x2DFE46C8D8A0DAA1ULL, mock_ped_id, &st, "PLAYER::GET_PLAYER_PED") == VISE_OK);
        CHECK(reg.register_native(0xE5D157829F6B52FEULL, mock_null_handle, &st, "PED::GET_VEHICLE_PED_IS_USING") == VISE_OK);
        CHECK(reg.register_native(0xD1F0E9882BD42914ULL, mock_return_true, &st, "ENTITY::DOES_ENTITY_EXIST") == VISE_OK);
        CHECK(reg.register_native(0x6C660BB25792A0F9ULL, mock_coords, &st, "ENTITY::GET_ENTITY_COORDS") == VISE_OK);
        CHECK(reg.register_native(0x91D0AAF83DCF226AULL, mock_heading_rad, &st, "ENTITY::GET_ENTITY_HEADING") == VISE_OK);
        CHECK(reg.register_native(0x5ACC207E04945AEFULL, mock_speed, &st, "ENTITY::GET_ENTITY_SPEED") == VISE_OK);
        CHECK(reg.register_native(0x53E25C7ADC65CCAEULL, mock_set_coords_no_off, &st, "ENTITY::SET_ENTITY_COORDS_NO_OFFSET") == VISE_OK);
        CHECK(reg.register_native(0xBA3B9AE430D463F9ULL, mock_set_heading, &st, "ENTITY::SET_ENTITY_HEADING") == VISE_OK);
        CHECK(reg.register_native(0x294E68AB82610485ULL, mock_noop, &st, "ENTITY::FREEZE_ENTITY_POSITION") == VISE_OK);
        CHECK(reg.register_native(0x6188D2D66A786EC4ULL, mock_return_true, &st, "ENTITY::PLACE_ENTITY_ON_GROUND_PROPERLY") == VISE_OK);
        CHECK(reg.register_native(0xEC63BA54940423B9ULL, mock_return_true, &st, "ENTITY::HAS_COLLISION_LOADED_AROUND_POSITION") == VISE_OK);
        CHECK(reg.register_native(0x9D5FCC36F5C8DF0EULL, mock_noop, &st, "STREAMING::REQUEST_COLLISION_AT_COORD") == VISE_OK);
        CHECK(reg.register_native(0xAF2E76B07C5728E9ULL, mock_noop, &st, "STREAMING::REQUEST_ADDITIONAL_COLLISION_AT_COORD") == VISE_OK);
        CHECK(reg.register_native(0x99BABF1DDA091077ULL, mock_set_focus, &st, "STREAMING::SET_FOCUS_POS_AND_VEL") == VISE_OK);
        CHECK(reg.register_native(0x1B6C104179335083ULL, mock_clear_focus, &st, "STREAMING::CLEAR_FOCUS") == VISE_OK);
        CHECK(reg.register_native(0x3D4E6E6637D30DF7ULL, mock_clock_hour, &st, "CLOCK::GET_CLOCK_HOURS") == VISE_OK);
        CHECK(reg.register_native(0x47DC2440B1E9DDCEULL, mock_clock_min, &st, "CLOCK::GET_CLOCK_MINUTES") == VISE_OK);
        CHECK(reg.register_native(0x4C80A64DFE011982ULL, mock_return_true, &st, "PED::IS_PED_ON_FOOT") == VISE_OK);
        CHECK(reg.register_native(0x3BD903475A3C78C9ULL, mock_noop, &st, "ENTITY::SET_ENTITY_INVINCIBLE") == VISE_OK);
        CHECK(reg.register_native(0xA95AB1D54ED7C88FULL, mock_noop, &st, "PED::SET_PED_CAN_RAGDOLL") == VISE_OK);
        CHECK(reg.register_native(0x5AF5C62EF7A407F0ULL, mock_noop, &st, "PED::SET_PED_MOVE_RATE_OVERRIDE") == VISE_OK);
        CHECK(reg.register_native(0xB68DFF497791C813ULL, mock_return_false, &st, "ENTITY::IS_ENTITY_IN_AIR") == VISE_OK);
        CHECK(reg.register_native(0xFF5F4068312543A6ULL, mock_return_false, &st, "PED::IS_PED_JUMPING") == VISE_OK);
        CHECK(reg.register_native(0x0E3B205C046D5EFDULL, mock_return_false, &st, "PED::IS_PED_FALLING") == VISE_OK);
        CHECK(reg.register_native(0x0667F0282335E6E2ULL, mock_return_false, &st, "PED::IS_PED_PERFORMING_MELEE_ACTION") == VISE_OK);
        CHECK(reg.register_native(0xF467A691A6ACDFDFULL, mock_coords, &st, "CAMERA::GET_GAMEPLAY_CAM_COORD") == VISE_OK);
        CHECK(reg.register_native(0xA7D6A859FDAD2D4AULL, mock_cam_rot_rad, &st, "CAMERA::GET_GAMEPLAY_CAM_ROT") == VISE_OK);
        CHECK(reg.register_native(0x91692E90E3664484ULL, mock_set_velocity, &st, "ENTITY::SET_ENTITY_VELOCITY") == VISE_OK);
        CHECK(reg.register_native(0xA44F6468DBED263FULL, mock_forward_north, &st, "ENTITY::GET_ENTITY_FORWARD_VECTOR") == VISE_OK);
        CHECK(reg.register_native(0x95BE623A0D24F67EULL, mock_zero_vec3, &st, "ENTITY::GET_ENTITY_SPEED_VECTOR") == VISE_OK);
        CHECK(reg.register_native(0x5EF7C058F31248D7ULL, mock_set_entity_gravity, &st, "ENTITY::SET_ENTITY_HAS_GRAVITY") == VISE_OK);
        CHECK(reg.register_native(0x588ADBCC60B33179ULL, mock_noop, &st, "VEHICLE::SET_VEHICLE_GRAVITY") == VISE_OK);
        CHECK(reg.register_native(0xCF8DF71A16CBEA4CULL, mock_create_gravity_well, &st, "PED::CREATE_GRAVITY_WELL") == VISE_OK);
        CHECK(reg.register_native(0xB43F5E0F3C2A7E5CULL, mock_delete_gravity_well, &st, "PED::_DELETE_GRAVITY_WELL") == VISE_OK);
        CHECK(reg.register_native(0x3811EA41E678F3BFULL, mock_return_true, &st, "PED::_DOES_GRAVITY_WELL_EXIST") == VISE_OK);
        CHECK(reg.register_native(0xAF7AB7A9697D509FULL, mock_set_time_scale, &st, "MISC::SET_TIME_SCALE") == VISE_OK);
        CHECK(reg.register_native(0x5E2192A205C1C357ULL, mock_set_weather_state, &st, "MISC::SET_CURR_WEATHER_STATE") == VISE_OK);
        CHECK(reg.register_native(0x9001C33C7F5C670EULL, mock_noop, &st, "MISC::CLEAR_OVERRIDE_WEATHER") == VISE_OK);
        CHECK(reg.register_native(0xECE1B51627A201A3ULL, mock_noop, &st, "MISC::CLEAR_WEATHER_TYPE_PERSIST") == VISE_OK);
        CHECK(reg.register_native(0x247EEB5028B53208ULL, mock_noop, &st, "MISC::_SET_WEATHER_TYPE_FROZEN") == VISE_OK);
        CHECK(reg.register_native(0xD97CF029E6C203FAULL, mock_noop, &st, "MISC::SET_RAIN") == VISE_OK);
        CHECK(reg.register_native(0x23FB56602FF3D27DULL, mock_noop, &st, "MISC::SET_WIND_SPEED") == VISE_OK);
        CHECK(reg.register_native(0xAEF05F7FC9624A4DULL, mock_noop, &st, "MISC::FORCE_LIGHTNING_FLASH") == VISE_OK);
        CHECK(reg.register_native(0x077EC09603F21411ULL, mock_beaufort, &st, "WATER::_OVERRIDE_OCEAN_BEAUFORT_SCALE") == VISE_OK);
        CHECK(reg.register_native(0x72311B09CC69CACFULL, mock_noop, &st, "WATER::SET_CALMED_WAVE_HEIGHT_SCALER") == VISE_OK);

        Host host;
        host.core.set_native_registry(&reg);
        CHECK(host.start());
        SimpleUiBridge ui;
        const auto bridge = ui.table();
        CHECK(host.set_ui_bridge(&bridge) == VISE_OK);
        CHECK(host.watch(dir.path) == VISE_OK);

        CHECK(host.core.dispatch(0.0) == VISE_OK);
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.logs.reload_failures == 0 && host.logs.tick_failures == 0);

        // 1. super_powers: Click "Dash Now (NUMPAD5)" -> next tick dashes & emits telemetry!
        ui.click_label = "Dash Now (NUMPAD5)";
        CHECK(host.dispatch_ui(1) == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(st.set_vel_called);
        CHECK(std::fabs(st.vel_y - 36.0f) < 0.01f); // Radians yaw=0 -> +Y north!

        // 2. session_logger_hud: Click "Save Current Spot (NUMPAD0)" -> persists warp spot!
        ui.click_label = "Save Current Spot (NUMPAD0)";
        CHECK(host.dispatch_ui(1) == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK);

        // 3. leonida_tour: Click "Next (]) >" -> streams collision, teleports, settles, persists!
        ui.click_label = "Next (]) >";
        CHECK(host.dispatch_ui(1) == VISE_OK);
        for (int i = 0; i < 6; ++i)
            CHECK(host.core.dispatch(0.10) == VISE_OK);
        CHECK(st.focus_called);
        CHECK(st.teleport_called);
        CHECK(st.clear_focus_called);

        // 4. storm_director: Click "Hurricane" -> sets weather state + Beaufort 12, then clean restore!
        ui.click_label = "Hurricane";
        CHECK(host.dispatch_ui(1) == VISE_OK);
        CHECK(host.core.dispatch(0.05) == VISE_OK);
        CHECK(st.weather_state_called);
        CHECK(st.beaufort_called);
        CHECK(st.last_beaufort == 12 && st.last_beaufort_enable);

        ui.click_label = "Restore Natural (-)";
        CHECK(host.dispatch_ui(1) == VISE_OK);
        CHECK(host.core.dispatch(0.05) == VISE_OK);
        CHECK(st.last_beaufort == -1 && !st.last_beaufort_enable);

        // 5. gravity_sandbox: Spawn Gravity Well ahead of +Y cam aim, toggle Bullet-Time, then Restore All!
        ui.click_label = "Spawn Gravity Well (Y)";
        CHECK(host.dispatch_ui(1) == VISE_OK);
        CHECK(host.core.dispatch(0.05) == VISE_OK);
        CHECK(st.gravity_well_called);
        CHECK(st.well_y > 210.0f); // cam_y=200 + 14m * +Y (radians yaw=0)!

        ui.click_label = "Bullet-Time: OFF (P)";
        CHECK(host.dispatch_ui(1) == VISE_OK);
        CHECK(host.core.dispatch(0.05) == VISE_OK);
        CHECK(std::fabs(st.last_time_scale - 0.35f) < 0.01f);

        ui.click_label = "Restore All (;)";
        CHECK(host.dispatch_ui(1) == VISE_OK);
        CHECK(host.core.dispatch(0.05) == VISE_OK);
        CHECK(st.delete_well_called);
        CHECK(st.entity_gravity_restored);
        CHECK(std::fabs(st.last_time_scale - 1.0f) < 0.01f);

        // Verify session_logger_hud HUD received cross-script telemetry & heading 90 deg!
        ui.click_label.clear();
        ui.hud_texts.clear();
        CHECK(host.dispatch_ui(0) == VISE_OK);
        bool saw_telemetry_event = false;
        bool saw_heading_90 = false;
        for (const auto& line : ui.hud_texts) {
            if (line.find("gravity_sandbox.") != std::string::npos ||
                line.find("storm_director.") != std::string::npos ||
                line.find("leonida_tour.") != std::string::npos)
                saw_telemetry_event = true;
            if (line.find("90") != std::string::npos)
                saw_heading_90 = true;
        }
        CHECK(saw_telemetry_event);
        CHECK(saw_heading_90);
        CHECK(host.logs.reload_failures == 0 && host.logs.tick_failures == 0 &&
              host.logs.ui_failures == 0 && host.logs.event_failures == 0);

        host.plugin.stop();
        for (const char* file : {"super_powers.json", "session_logger_hud.json", "leonida_tour.json",
                                 "storm_director.json", "gravity_sandbox.json"})
            CHECK(std::filesystem::is_regular_file(dir.path / ".data" / file));
        host.core.set_native_registry(nullptr);
    }

    // Part C: stunt_vehicle_plus in-vehicle mock smoke (Rocket Boost, Car Jump, 6-Tyre Repair, Lightshow).
    {
        TempDir veh_dir("showcases-veh");
        CHECK(!veh_dir.path.empty());
        CHECK(veh_dir.write("stunt_vehicle_plus.luau", stunt_src));

        MockShowcaseState st{};
        vise::core::NativeRegistry reg;
        CHECK(reg.register_native(0x2DFE46C8D8A0DAA1ULL, mock_ped_id, &st, "PLAYER::GET_PLAYER_PED") == VISE_OK);
        CHECK(reg.register_native(0xE5D157829F6B52FEULL, mock_veh_handle, &st, "PED::GET_VEHICLE_PED_IS_USING") == VISE_OK);
        CHECK(reg.register_native(0xD1F0E9882BD42914ULL, mock_return_true, &st, "ENTITY::DOES_ENTITY_EXIST") == VISE_OK);
        CHECK(reg.register_native(0x6C660BB25792A0F9ULL, mock_coords, &st, "ENTITY::GET_ENTITY_COORDS") == VISE_OK);
        CHECK(reg.register_native(0x5ACC207E04945AEFULL, mock_speed, &st, "ENTITY::GET_ENTITY_SPEED") == VISE_OK);
        CHECK(reg.register_native(0xA44F6468DBED263FULL, mock_forward_north, &st, "ENTITY::GET_ENTITY_FORWARD_VECTOR") == VISE_OK);
        CHECK(reg.register_native(0x95BE623A0D24F67EULL, mock_zero_vec3, &st, "ENTITY::GET_ENTITY_SPEED_VECTOR") == VISE_OK);
        CHECK(reg.register_native(0x91692E90E3664484ULL, mock_set_velocity, &st, "ENTITY::SET_ENTITY_VELOCITY") == VISE_OK);
        CHECK(reg.register_native(0xF8608BD96BB7A1E7ULL, mock_noop, &st, "VEHICLE::_SET_NITROUS_LEVEL") == VISE_OK);
        CHECK(reg.register_native(0xD69AB11FF2A2EE6AULL, mock_return_true, &st, "VEHICLE::IS_VEHICLE_ON_ALL_WHEELS") == VISE_OK);
        CHECK(reg.register_native(0x562E51A9867EED7DULL, mock_set_vehicle_fixed, &st, "VEHICLE::SET_VEHICLE_FIXED") == VISE_OK);
        CHECK(reg.register_native(0xE96DF8FD94B93678ULL, mock_set_tyre_fixed, &st, "VEHICLE::SET_VEHICLE_TYRE_FIXED") == VISE_OK);
        CHECK(reg.register_native(0xCAEF901A142F5B16ULL, mock_noop, &st, "VEHICLE::SET_VEHICLE_TYRES_CAN_BURST") == VISE_OK);
        CHECK(reg.register_native(0x116EA2F58A73CB9FULL, mock_noop, &st, "VEHICLE::SET_VEHICLE_DIRT_LEVEL") == VISE_OK);
        CHECK(reg.register_native(0x5575CDEB38C8B5A0ULL, mock_noop, &st, "VEHICLE::_SET_INTERIOR_DIRT_LEVEL") == VISE_OK);
        CHECK(reg.register_native(0x64F3F1110638A77EULL, mock_noop, &st, "VEHICLE::_RESET_ALL_VEHICLE_DIRT") == VISE_OK);
        CHECK(reg.register_native(0x74B9AB107423A466ULL, mock_noop, &st, "VEHICLE::SET_VEHICLE_ENGINE_HEALTH") == VISE_OK);
        CHECK(reg.register_native(0x3465D18749B305EBULL, mock_noop, &st, "VEHICLE::SET_VEHICLE_ENGINE_ON") == VISE_OK);
        CHECK(reg.register_native(0xFE1F80AD8D9CCCDAULL, mock_return_true, &st, "VEHICLE::SET_VEHICLE_ON_GROUND_PROPERLY") == VISE_OK);
        CHECK(reg.register_native(0xBF8DB1700AE93DC1ULL, mock_set_siren, &st, "VEHICLE::SET_VEHICLE_SIREN") == VISE_OK);
        CHECK(reg.register_native(0x9408EC238C9C66B2ULL, mock_set_fullbeam, &st, "VEHICLE::SET_VEHICLE_FULLBEAM") == VISE_OK);
        CHECK(reg.register_native(0x330984446DA4D737ULL, mock_noop, &st, "VEHICLE::_SET_VEHICLE_ALL_LIGHTS_ON") == VISE_OK);
        CHECK(reg.register_native(0x1561A233A564614AULL, mock_noop, &st, "VEHICLE::SET_VEHICLE_INDICATOR_LIGHTS") == VISE_OK);

        Host host;
        host.core.set_native_registry(&reg);
        CHECK(host.start());
        SimpleUiBridge ui;
        const auto bridge = ui.table();
        CHECK(host.set_ui_bridge(&bridge) == VISE_OK);
        CHECK(host.watch(veh_dir.path) == VISE_OK);

        CHECK(host.core.dispatch(0.0) == VISE_OK);
        CHECK(host.core.dispatch(0.25) == VISE_OK);

        // Rocket Burst -> forward +Y velocity
        ui.click_label = "Rocket Burst (Hold X)";
        CHECK(host.dispatch_ui(1) == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(st.set_vel_called && st.vel_y > 10.0f);

        // Car Jump -> upward +Z velocity
        ui.click_label = "Car Jump (B)";
        CHECK(host.dispatch_ui(1) == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(st.vel_z >= 11.0f);

        // Flip & 6-Tyre Repair
        ui.click_label = "Flip & 6-Tyre Repair (V)";
        CHECK(host.dispatch_ui(1) == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(st.veh_fixed_called);
        CHECK(st.tyre_fixed_count == 6);

        // Siren & Fullbeam Lightshow
        ui.click_label = "Start Lightshow (H)";
        CHECK(host.dispatch_ui(1) == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(st.siren_called && st.fullbeam_called);

        ui.click_label.clear();
        CHECK(host.dispatch_ui(0) == VISE_OK);
        CHECK(host.logs.reload_failures == 0 && host.logs.tick_failures == 0 &&
              host.logs.ui_failures == 0 && host.logs.event_failures == 0);

        host.plugin.stop();
        CHECK(std::filesystem::is_regular_file(veh_dir.path / ".data" / "stunt_vehicle_plus.json"));
        host.core.set_native_registry(nullptr);
    }

    // Part D: native_inspector.luau + protagonist_switcher.luau offline + mock runtime tests.
    {
        std::string inspector_src;
        std::string switcher_src;
        CHECK(read_file_text(examples_dir / "native_inspector.luau", inspector_src));
        CHECK(read_file_text(examples_dir / "protagonist_switcher.luau", switcher_src));

        TempDir dev_dir("showcases-dev-toolkit");
        CHECK(!dev_dir.path.empty());
        CHECK(dev_dir.write("native_inspector.luau", inspector_src));
        CHECK(dev_dir.write("protagonist_switcher.luau", switcher_src));

        // D.1: Offline mode (no natives) — both scripts load, tick, and render cleanly.
        {
            Host host;
            CHECK(host.start());
            CHECK(host.watch(dev_dir.path) == VISE_OK);
            CHECK(host.core.dispatch(0.0) == VISE_OK);
            CHECK(host.core.dispatch(0.25) == VISE_OK);
            CHECK(host.core.dispatch(0.016) == VISE_OK);
            CHECK(host.logs.reload_failures == 0 && host.logs.tick_failures == 0 &&
                  host.logs.event_failures == 0);
            host.plugin.stop();
        }

        // D.2: Mock 1.0.2.1 native runtime exercising bookmarks, snapshots, streaming warp,
        //      and safe Path A protagonist swapping (both partner ped & PersChar fallback).
        CHECK(dev_dir.write("test_observer.luau", R"(
            local want_dump = false
            local want_swap_jason = false

            vise.events.on("inspector:snapshot", function(p)
                assert(type(p) == "table")
                assert(type(p.heading_rad) == "number" and type(p.heading_deg) == "number")
                vise.log(string.format(
                    "obs_snap:%s:%s:%d:%s:%s:%d",
                    tostring(p.tag),
                    tostring(p.protagonist),
                    math.floor(p.heading_deg + 0.5),
                    tostring(p.ped_model),
                    tostring(p.vehicle_model),
                    math.floor(p.bookmark_count)
                ))
            end)

            vise.events.on("protagonist:swapped", function(p)
                assert(type(p) == "table")
                vise.log(string.format(
                    "obs_swap:%s->%s:%d:%s:%s",
                    tostring(p.from),
                    tostring(p.to),
                    math.floor(p.swap_count),
                    tostring(p.method),
                    tostring(p.resolve_source)
                ))
            end)

            vise.on_tick(function()
                if want_dump then
                    want_dump = false
                    vise.events.emit("inspector:dump", { tag = "remote" })
                end
                if want_swap_jason then
                    want_swap_jason = false
                    vise.events.emit("protagonist:swap", "jason")
                end
            end)

            vise.ui.on_menu(function()
                vise.ui.window("Observer", function()
                    if vise.ui.button("Emit Inspector Dump") then
                        want_dump = true
                    end
                    if vise.ui.button("Emit Protagonist Swap") then
                        want_swap_jason = true
                    end
                end)
            end)
        )"));

        constexpr uint32_t kJasonHash = 0x072B3FF4u;
        constexpr uint32_t kLuciaHash = 0xD058819Fu;
        constexpr uint64_t kJasonPedLo = 0x1111222233334444ULL;
        constexpr uint64_t kJasonPedHi = 0x5555666677778888ULL;
        constexpr uint64_t kLuciaPedLo = 0xAAAABBBBCCCCDDDDULL;
        constexpr uint64_t kLuciaPedHi = 0xEEEEFFFF11112222ULL;
        constexpr uint64_t kPersCharLo = 0x4242424242424242ULL;
        constexpr uint64_t kPersCharHi = 0x2424242424242424ULL;
        constexpr uint64_t kPedModel = 0x6B13B6B43F959856ULL;
        constexpr uint64_t kVehModel = 0x4892BE1F9E76DE37ULL;

        struct MockToolkitState {
            MockShowcaseState base{};
            uint32_t active_char = kJasonHash;
            uint32_t partner_char = kLuciaHash;
            bool partner_direct_available = true;
            bool perschar_ready = false;
            bool switch_ready = false;
            bool query_perschar_called = false;
            bool get_perschar_ped_called = false;
            int swap_calls = 0;
            bool swap_args_valid = true;
        };

        auto mock_active_ped = [](void* u, vise::core::NativeCallContext& ctx) noexcept -> vise_status_t {
            const auto& tk = *static_cast<MockToolkitState*>(u);
            if (tk.active_char == kJasonHash) {
                ctx.set_return_u64(kJasonPedLo, 0u);
                ctx.set_return_u64(kJasonPedHi, 1u);
            } else {
                ctx.set_return_u64(kLuciaPedLo, 0u);
                ctx.set_return_u64(kLuciaPedHi, 1u);
            }
            return VISE_OK;
        };
        auto mock_char_hash = [](void* u, vise::core::NativeCallContext& ctx) noexcept -> vise_status_t {
            ctx.set_return_u64(static_cast<MockToolkitState*>(u)->active_char, 0u);
            return VISE_OK;
        };
        auto mock_partner_hash = [](void* u, vise::core::NativeCallContext& ctx) noexcept -> vise_status_t {
            ctx.set_return_u64(static_cast<MockToolkitState*>(u)->partner_char, 0u);
            return VISE_OK;
        };
        auto mock_partner_ped = [](void* u, vise::core::NativeCallContext& ctx) noexcept -> vise_status_t {
            const auto& tk = *static_cast<MockToolkitState*>(u);
            if (!tk.partner_direct_available) {
                ctx.set_return_u64(0u, 0u);
                ctx.set_return_u64(0u, 1u);
                return VISE_OK;
            }
            if (tk.partner_char == kLuciaHash) {
                ctx.set_return_u64(kLuciaPedLo, 0u);
                ctx.set_return_u64(kLuciaPedHi, 1u);
            } else {
                ctx.set_return_u64(kJasonPedLo, 0u);
                ctx.set_return_u64(kJasonPedHi, 1u);
            }
            return VISE_OK;
        };
        auto mock_perschar_ready = [](void* u, vise::core::NativeCallContext& ctx) noexcept -> vise_status_t {
            ctx.set_return_u64(static_cast<MockToolkitState*>(u)->perschar_ready ? 1u : 0u, 0u);
            return VISE_OK;
        };
        auto mock_query_perschar = [](void* u, vise::core::NativeCallContext& ctx) noexcept -> vise_status_t {
            auto& tk = *static_cast<MockToolkitState*>(u);
            tk.query_perschar_called = true;
            if (tk.perschar_ready) {
                ctx.set_return_u64(kPersCharLo, 0u);
                ctx.set_return_u64(kPersCharHi, 1u);
            } else {
                ctx.set_return_u64(0u, 0u);
                ctx.set_return_u64(0u, 1u);
            }
            return VISE_OK;
        };
        auto mock_perschar_ped = [](void* u, vise::core::NativeCallContext& ctx) noexcept -> vise_status_t {
            auto& tk = *static_cast<MockToolkitState*>(u);
            tk.get_perschar_ped_called = true;
            if (ctx.arg_u64(0u) == kPersCharLo &&
                ctx.arg_u64(1u) == kPersCharHi) {
                if (tk.partner_char == kLuciaHash) {
                    ctx.set_return_u64(kLuciaPedLo, 0u);
                    ctx.set_return_u64(kLuciaPedHi, 1u);
                } else {
                    ctx.set_return_u64(kJasonPedLo, 0u);
                    ctx.set_return_u64(kJasonPedHi, 1u);
                }
            } else {
                ctx.set_return_u64(0u, 0u);
                ctx.set_return_u64(0u, 1u);
            }
            return VISE_OK;
        };
        auto mock_switch_ready = [](void* u, vise::core::NativeCallContext& ctx) noexcept -> vise_status_t {
            ctx.set_return_u64(static_cast<MockToolkitState*>(u)->switch_ready ? 1u : 0u, 0u);
            return VISE_OK;
        };
        auto mock_change_player_to_ped = [](void* u, vise::core::NativeCallContext& ctx) noexcept -> vise_status_t {
            auto& tk = *static_cast<MockToolkitState*>(u);
            // Exact 5-arg ABI: playerIdx=0, targetPed(slots 1..2), bKeepTasks=0, p3=0, p4=0
            const int32_t player_idx = ctx.arg_i32(0u);
            const uint64_t ped_lo = ctx.arg_u64(1u);
            const uint64_t ped_hi = ctx.arg_u64(2u);
            const uint64_t b_keep = ctx.arg_u64(3u);
            const uint64_t p3 = ctx.arg_u64(4u);
            const uint64_t p4 = ctx.arg_u64(5u);
            const bool expected_lucia =
                (tk.partner_char == kLuciaHash &&
                 ped_lo == kLuciaPedLo && ped_hi == kLuciaPedHi);
            const bool expected_jason =
                (tk.partner_char == kJasonHash &&
                 ped_lo == kJasonPedLo && ped_hi == kJasonPedHi);
            if (player_idx != 0 || !(expected_lucia || expected_jason) ||
                b_keep != 0u || p3 != 0u || p4 != 0u) {
                tk.swap_args_valid = false;
            }
            ++tk.swap_calls;
            std::swap(tk.active_char, tk.partner_char);
            ctx.set_return_u64(1u, 0u);
            return VISE_OK;
        };
        auto mock_entity_model = [](void*, vise::core::NativeCallContext& ctx) noexcept -> vise_status_t {
            const uint64_t lo = ctx.arg_u64(0u);
            if (lo == MockShowcaseState::veh_lo)
                ctx.set_return_u64(kVehModel, 0u);
            else
                ctx.set_return_u64(kPedModel, 0u);
            return VISE_OK;
        };

        MockToolkitState tk{};
        vise::core::NativeRegistry reg;
        CHECK(reg.register_native(0x2DFE46C8D8A0DAA1ULL, mock_active_ped, &tk, "PLAYER::GET_PLAYER_PED") == VISE_OK);
        CHECK(reg.register_native(0x6BB683FC651CCE47ULL, mock_char_hash, &tk, "PLAYER::_GET_PLAYER_CHARACTER_HASH") == VISE_OK);
        CHECK(reg.register_native(0xD619914E19AA62DDULL, mock_partner_hash, &tk, "PLAYER::_GET_PARTNER_PLAYER_CHARACTER_HASH") == VISE_OK);
        CHECK(reg.register_native(0xDA47D31E9BE29968ULL, mock_partner_ped, &tk, "PLAYER::_GET_PARTNER_PED") == VISE_OK);
        CHECK(reg.register_native(0xCD0642905E055F22ULL, mock_perschar_ready, &tk, "PERSCHAR::_IS_PERSISTENT_CHARACTER_ENTITY_READY") == VISE_OK);
        CHECK(reg.register_native(0xCFF4391AEED220A9ULL, mock_query_perschar, &tk, "PERSCHAR::_QUERY_PERSCHAR_INDEX_FROM_HASH") == VISE_OK);
        CHECK(reg.register_native(0x9351E011CE38F58EULL, mock_perschar_ped, &tk, "PERSCHAR::_GET_PERSCHAR_PED_INDEX") == VISE_OK);
        CHECK(reg.register_native(0xDDDB538E4C474272ULL, mock_return_false, &tk, "PLAYER::_GET_PLAYER_CHARACTER_SWAP_ACTIVE") == VISE_OK);
        CHECK(reg.register_native(0x317FC19343F91A7BULL, mock_switch_ready, &tk, "PLAYER::_IS_PROTAGONIST_PED_READY_FOR_SWITCH") == VISE_OK);
        CHECK(reg.register_native(0x0AB768C90340657CULL, mock_change_player_to_ped, &tk, "PLAYER::_CHANGE_PLAYER_TO_PED") == VISE_OK);
        CHECK(reg.register_native(0xD1F0E9882BD42914ULL, mock_return_true, &tk.base, "ENTITY::DOES_ENTITY_EXIST") == VISE_OK);
        CHECK(reg.register_native(0x6C660BB25792A0F9ULL, mock_coords, &tk.base, "ENTITY::GET_ENTITY_COORDS") == VISE_OK);
        CHECK(reg.register_native(0x91D0AAF83DCF226AULL, mock_heading_rad, &tk.base, "ENTITY::GET_ENTITY_HEADING") == VISE_OK);
        CHECK(reg.register_native(0x6DEF2C9A2589560CULL, mock_entity_model, &tk, "ENTITY::GET_ENTITY_MODEL") == VISE_OK);
        CHECK(reg.register_native(0x5ACC207E04945AEFULL, mock_speed, &tk.base, "ENTITY::GET_ENTITY_SPEED") == VISE_OK);
        CHECK(reg.register_native(0xE5D157829F6B52FEULL, mock_veh_handle, &tk.base, "PED::GET_VEHICLE_PED_IS_USING") == VISE_OK);
        CHECK(reg.register_native(0x294E68AB82610485ULL, mock_noop, &tk.base, "ENTITY::FREEZE_ENTITY_POSITION") == VISE_OK);
        CHECK(reg.register_native(0x99BABF1DDA091077ULL, mock_set_focus, &tk.base, "STREAMING::SET_FOCUS_POS_AND_VEL") == VISE_OK);
        CHECK(reg.register_native(0xAF2E76B07C5728E9ULL, mock_noop, &tk.base, "STREAMING::REQUEST_ADDITIONAL_COLLISION_AT_COORD") == VISE_OK);
        CHECK(reg.register_native(0x9D5FCC36F5C8DF0EULL, mock_noop, &tk.base, "STREAMING::REQUEST_COLLISION_AT_COORD") == VISE_OK);
        CHECK(reg.register_native(0xEC63BA54940423B9ULL, mock_return_true, &tk.base, "ENTITY::HAS_COLLISION_LOADED_AROUND_POSITION") == VISE_OK);
        CHECK(reg.register_native(0x53E25C7ADC65CCAEULL, mock_set_coords_no_off, &tk.base, "ENTITY::SET_ENTITY_COORDS_NO_OFFSET") == VISE_OK);
        CHECK(reg.register_native(0xBA3B9AE430D463F9ULL, mock_set_heading, &tk.base, "ENTITY::SET_ENTITY_HEADING") == VISE_OK);
        CHECK(reg.register_native(0x6188D2D66A786EC4ULL, mock_return_true, &tk.base, "ENTITY::PLACE_ENTITY_ON_GROUND_PROPERLY") == VISE_OK);
        CHECK(reg.register_native(0xFE1F80AD8D9CCCDAULL, mock_return_true, &tk.base, "VEHICLE::SET_VEHICLE_ON_GROUND_PROPERLY") == VISE_OK);
        CHECK(reg.register_native(0x1B6C104179335083ULL, mock_clear_focus, &tk.base, "STREAMING::CLEAR_FOCUS") == VISE_OK);

        Host host;
        host.core.set_native_registry(&reg);
        CHECK(host.start());
        SimpleUiBridge ui;
        const auto bridge = ui.table();
        CHECK(host.set_ui_bridge(&bridge) == VISE_OK);
        CHECK(host.watch(dev_dir.path) == VISE_OK);

        CHECK(host.core.dispatch(0.0) == VISE_OK);
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.logs.reload_failures == 0 && host.logs.tick_failures == 0);

        auto has_log = [&](std::string_view needle) {
            for (const auto& line : host.logs.infos) {
                if (line.find(needle) != std::string::npos)
                    return true;
            }
            return false;
        };

        // 1. native_inspector: Bookmark current spot -> persists to native_inspector.json
        ui.click_label = "Bookmark Now (F6)";
        CHECK(host.dispatch_ui(1) == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK);

        // 2. native_inspector: Dump Snapshot -> emits "inspector:snapshot" with radians->90deg!
        ui.click_label = "Dump Snapshot (F7)";
        CHECK(host.dispatch_ui(1) == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(has_log("obs_snap:menu:Jason:90:0x6B13B6B43F959856:0x4892BE1F9E76DE37:1"));

        // 3. native_inspector: Programmatic "inspector:dump" event from peer script!
        ui.click_label = "Emit Inspector Dump";
        CHECK(host.dispatch_ui(1) == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(has_log("obs_snap:remote:Jason:90:0x6B13B6B43F959856:0x4892BE1F9E76DE37:1"));

        // 4. native_inspector: Cycle & Warp Bookmark -> collision-streaming teleport with radian heading!
        ui.click_label = "Cycle & Warp Bookmark (F8)";
        CHECK(host.dispatch_ui(1) == VISE_OK);
        for (int i = 0; i < 6; ++i)
            CHECK(host.core.dispatch(0.10) == VISE_OK);
        CHECK(tk.base.focus_called);
        CHECK(tk.base.teleport_called);
        CHECK(tk.base.heading_called);
        CHECK(std::fabs(tk.base.tp_heading - 1.5707963f) < 0.01f);
        CHECK(tk.base.clear_focus_called);

        // 5. protagonist_switcher: Refuses swap cleanly when partner ped is not ready!
        tk.switch_ready = false;
        ui.click_label = "Swap to Partner (F9)";
        CHECK(host.dispatch_ui(1) == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(tk.swap_calls == 0);
        CHECK(has_log("not ready for switch"));

        // 6. protagonist_switcher: Safe Path A swap Jason -> Lucia via _GET_PARTNER_PED!
        tk.switch_ready = true;
        tk.partner_direct_available = true;
        ui.click_label = "Swap to Partner (F9)";
        CHECK(host.dispatch_ui(1) == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(tk.swap_calls == 1);
        CHECK(tk.swap_args_valid);
        CHECK(has_log("obs_swap:Jason->Lucia:1:path_a_sync:partner_ped"));

        // 7. protagonist_switcher: PersChar fallback (_QUERY_PERSCHAR_INDEX_FROM_HASH ->
        //    _GET_PERSCHAR_PED_INDEX) triggered via cross-script "protagonist:swap" event!
        tk.partner_direct_available = false;
        tk.perschar_ready = true;
        ui.click_label = "Emit Protagonist Swap";
        CHECK(host.dispatch_ui(1) == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(tk.query_perschar_called);
        CHECK(tk.get_perschar_ped_called);
        CHECK(tk.swap_calls == 2);
        CHECK(tk.swap_args_valid);
        CHECK(has_log("obs_swap:Lucia->Jason:2:path_a_sync:perschar_lookup"));

        ui.click_label.clear();
        CHECK(host.dispatch_ui(0) == VISE_OK);
        CHECK(host.logs.reload_failures == 0 && host.logs.tick_failures == 0 &&
              host.logs.ui_failures == 0 && host.logs.event_failures == 0);

        host.plugin.stop();
        std::string inspector_json;
        CHECK(read_file_text(dev_dir.path / ".data" / "native_inspector.json", inspector_json));
        CHECK(inspector_json.find("\"bookmarks\"") != std::string::npos);
        CHECK(inspector_json.find("\"Jason\"") != std::string::npos);
        CHECK(inspector_json.find("0x6B13B6B43F959856") != std::string::npos);
        CHECK(inspector_json.find("0x4892BE1F9E76DE37") != std::string::npos);
        std::string switcher_json;
        CHECK(read_file_text(dev_dir.path / ".data" / "protagonist_switcher.json", switcher_json));
        CHECK(switcher_json.find("\"swap_count\"") != std::string::npos);
        host.core.set_native_registry(nullptr);
    }

    // Part E: chaos_sandbox.luau offline + mock 1.0.2.1 runtime tests (Ghost Town 0x,
    //         Leonida Rush Hour 3x cap + density, 4-cell Clear Area, vise.timer.every waves).
    {
        std::string chaos_src;
        CHECK(read_file_text(examples_dir / "chaos_sandbox.luau", chaos_src));

        TempDir chaos_dir("showcases-chaos");
        CHECK(!chaos_dir.path.empty());
        CHECK(chaos_dir.write("chaos_sandbox.luau", chaos_src));

        // E.1: Offline mode (no natives) — loads cleanly and showcases vise.joaat + vise.mm3_64.
        {
            Host host;
            CHECK(host.start());
            CHECK(host.watch(chaos_dir.path) == VISE_OK);
            CHECK(host.core.dispatch(0.0) == VISE_OK);
            CHECK(host.core.dispatch(0.25) == VISE_OK);
            CHECK(host.core.dispatch(0.016) == VISE_OK);
            CHECK(host.logs.reload_failures == 0 && host.logs.tick_failures == 0 &&
                  host.logs.timer_failures == 0 && host.logs.event_failures == 0);
            bool saw_offline = false;
            for (const auto& line : host.logs.infos) {
                if (line.find("chaos_sandbox: offline mode") != std::string::npos &&
                    line.find("0xB677829F") != std::string::npos &&
                    line.find("0x4892BE1F9E76DE37") != std::string::npos) {
                    saw_offline = true;
                }
            }
            CHECK(saw_offline);
            host.plugin.stop();
        }

        // E.2: Mock 1.0.2.1 runtime with observer script for events & fast timer interval.
        CHECK(chaos_dir.write("z_chaos_observer.luau", R"(
            local want_fast_interval = false
            vise.events.on("chaos_sandbox:wave", function(p)
                assert(type(p) == "table")
                vise.log(string.format(
                    "chaos_obs_wave:%d:%s:0x%08X:%d:%s:%s:%s",
                    math.floor(p.wave_count),
                    tostring(p.name),
                    math.floor(p.weather_hash),
                    math.floor(p.beaufort),
                    tostring(p.model_name),
                    tostring(p.model_hash64),
                    tostring(p.model_valid)
                ))
            end)
            vise.events.on("chaos_sandbox:cleared", function(p)
                assert(type(p) == "table")
                vise.log(string.format("chaos_obs_clear:%d:%.0f", math.floor(p.clear_count), p.radius))
            end)
            vise.on_tick(function()
                if want_fast_interval then
                    want_fast_interval = false
                    vise.events.emit("chaos_sandbox:set_interval", 50)
                end
            end)
            vise.ui.on_menu(function()
                vise.ui.window("ChaosObserver", function()
                    if vise.ui.button("Set Fast Wave Interval") then
                        want_fast_interval = true
                    end
                end)
            end)
        )"));

        struct MockChaosState {
            float last_veh_cap = -1.0f;
            float last_veh_mult = -1.0f;
            float last_road_mult = -1.0f;
            float last_ped_mult = -1.0f;
            float last_scen_mult = -1.0f;
            float last_wander_mult = -1.0f;
            bool clear_veh_pop_called = false;
            bool clear_ped_pop_called = false;
            bool fill_veh_pop_called = false;
            bool fill_ped_pop_called = false;
            bool clear_area_called = false;
            uint32_t clear_area_args = 0u;
            float clear_area_radius = 0.0f;
            uint64_t clear_area_mask = 999u;
            uint32_t last_weather_hash = 0u;
            int32_t last_beaufort = -99;
            int lightning_count = 0;
            uint64_t last_model_probe = 0u;
        };

        auto mock_veh_cap = [](void* u, vise::core::NativeCallContext& ctx) noexcept -> vise_status_t {
            static_cast<MockChaosState*>(u)->last_veh_cap = ctx.arg_f32(0u);
            return VISE_OK;
        };
        auto mock_veh_mult = [](void* u, vise::core::NativeCallContext& ctx) noexcept -> vise_status_t {
            static_cast<MockChaosState*>(u)->last_veh_mult = ctx.arg_f32(0u);
            return VISE_OK;
        };
        auto mock_road_mult = [](void* u, vise::core::NativeCallContext& ctx) noexcept -> vise_status_t {
            static_cast<MockChaosState*>(u)->last_road_mult = ctx.arg_f32(0u);
            return VISE_OK;
        };
        auto mock_ped_mult = [](void* u, vise::core::NativeCallContext& ctx) noexcept -> vise_status_t {
            static_cast<MockChaosState*>(u)->last_ped_mult = ctx.arg_f32(0u);
            return VISE_OK;
        };
        auto mock_scen_mult = [](void* u, vise::core::NativeCallContext& ctx) noexcept -> vise_status_t {
            static_cast<MockChaosState*>(u)->last_scen_mult = ctx.arg_f32(0u);
            return VISE_OK;
        };
        auto mock_wander_mult = [](void* u, vise::core::NativeCallContext& ctx) noexcept -> vise_status_t {
            static_cast<MockChaosState*>(u)->last_wander_mult = ctx.arg_f32(0u);
            return VISE_OK;
        };
        auto mock_clear_veh_pop = [](void* u, vise::core::NativeCallContext&) noexcept -> vise_status_t {
            static_cast<MockChaosState*>(u)->clear_veh_pop_called = true;
            return VISE_OK;
        };
        auto mock_clear_ped_pop = [](void* u, vise::core::NativeCallContext&) noexcept -> vise_status_t {
            static_cast<MockChaosState*>(u)->clear_ped_pop_called = true;
            return VISE_OK;
        };
        auto mock_fill_veh_pop = [](void* u, vise::core::NativeCallContext&) noexcept -> vise_status_t {
            static_cast<MockChaosState*>(u)->fill_veh_pop_called = true;
            return VISE_OK;
        };
        auto mock_fill_ped_pop = [](void* u, vise::core::NativeCallContext&) noexcept -> vise_status_t {
            static_cast<MockChaosState*>(u)->fill_ped_pop_called = true;
            return VISE_OK;
        };
        auto mock_clear_area = [](void* u, vise::core::NativeCallContext& ctx) noexcept -> vise_status_t {
            auto& cs = *static_cast<MockChaosState*>(u);
            cs.clear_area_called = true;
            cs.clear_area_args = ctx.arg_count;
            cs.clear_area_radius = ctx.arg_f32(2u);
            cs.clear_area_mask = ctx.arg_u64(3u);
            return VISE_OK;
        };
        auto mock_weather_type = [](void* u, vise::core::NativeCallContext& ctx) noexcept -> vise_status_t {
            static_cast<MockChaosState*>(u)->last_weather_hash = static_cast<uint32_t>(ctx.arg_u64(0u));
            return VISE_OK;
        };
        auto mock_chaos_beaufort = [](void* u, vise::core::NativeCallContext& ctx) noexcept -> vise_status_t {
            static_cast<MockChaosState*>(u)->last_beaufort = ctx.arg_i32(0u);
            return VISE_OK;
        };
        auto mock_lightning = [](void* u, vise::core::NativeCallContext&) noexcept -> vise_status_t {
            ++static_cast<MockChaosState*>(u)->lightning_count;
            return VISE_OK;
        };
        auto mock_is_model_valid = [](void* u, vise::core::NativeCallContext& ctx) noexcept -> vise_status_t {
            static_cast<MockChaosState*>(u)->last_model_probe = ctx.arg_u64(0u);
            ctx.set_return_u64(1u, 0u);
            return VISE_OK;
        };

        MockChaosState cs{};
        vise::core::NativeRegistry reg;
        CHECK(reg.register_native(0x6471F11FF69D8A77ULL, mock_ped_id, &cs, "PLAYER::PLAYER_PED_ID") == VISE_OK);
        CHECK(reg.register_native(0x6C660BB25792A0F9ULL, mock_coords, &cs, "ENTITY::GET_ENTITY_COORDS") == VISE_OK);
        CHECK(reg.register_native(0x5500241FDEFFE663ULL, mock_veh_cap, &cs, "VEHICLE::_SET_VEHICLE_DENSITY_MULTIPLIER_CAP") == VISE_OK);
        CHECK(reg.register_native(0x03D84ECC9F9C8B14ULL, mock_veh_mult, &cs, "VEHICLE::SET_VEHICLE_DENSITY_MULTIPLIER_THIS_FRAME") == VISE_OK);
        CHECK(reg.register_native(0x48E24B3273B0167DULL, mock_road_mult, &cs, "VEHICLE::_SET_VEHICLE_DENSITY_MULTIPLIER_ON_ROADS_THIS_FRAME") == VISE_OK);
        CHECK(reg.register_native(0xDDC1721536129101ULL, mock_clear_veh_pop, &cs, "VEHICLE::_CLEAR_AMBIENT_VEHICLE_POPULATION") == VISE_OK);
        CHECK(reg.register_native(0xCFD94ED0E00FF24BULL, mock_fill_veh_pop, &cs, "VEHICLE::INSTANTLY_FILL_VEHICLE_POPULATION") == VISE_OK);
        CHECK(reg.register_native(0x20E10293D13ADD21ULL, mock_ped_mult, &cs, "PED::SET_PED_DENSITY_MULTIPLIER_THIS_FRAME") == VISE_OK);
        CHECK(reg.register_native(0x5E3FC76785AA9EBCULL, mock_scen_mult, &cs, "PED::SET_SCENARIO_PED_DENSITY_MULTIPLIER_THIS_FRAME") == VISE_OK);
        CHECK(reg.register_native(0x1DF591DA54F2AAC0ULL, mock_wander_mult, &cs, "PED::_SET_WANDERING_PED_DENSITY_MULTIPLIER_THIS_FRAME") == VISE_OK);
        CHECK(reg.register_native(0x61911F28A157AEF7ULL, mock_clear_ped_pop, &cs, "PED::_CLEAR_ALL_PED_POPULATION") == VISE_OK);
        CHECK(reg.register_native(0xF06B837EB8A6338CULL, mock_fill_ped_pop, &cs, "PED::INSTANTLY_FILL_PED_POPULATION") == VISE_OK);
        CHECK(reg.register_native(0x15882A4EC477D569ULL, mock_clear_area, &cs, "MISC::CLEAR_AREA") == VISE_OK);
        CHECK(reg.register_native(0x01F6A4A5A6E8B0E5ULL, mock_weather_type, &cs, "MISC::SET_WEATHER_TYPE") == VISE_OK);
        CHECK(reg.register_native(0x9001C33C7F5C670EULL, mock_noop, &cs, "MISC::CLEAR_OVERRIDE_WEATHER") == VISE_OK);
        CHECK(reg.register_native(0xECE1B51627A201A3ULL, mock_noop, &cs, "MISC::CLEAR_WEATHER_TYPE_PERSIST") == VISE_OK);
        CHECK(reg.register_native(0x247EEB5028B53208ULL, mock_noop, &cs, "MISC::_SET_WEATHER_TYPE_FROZEN") == VISE_OK);
        CHECK(reg.register_native(0x23FB56602FF3D27DULL, mock_noop, &cs, "MISC::SET_WIND_SPEED") == VISE_OK);
        CHECK(reg.register_native(0xAEF05F7FC9624A4DULL, mock_lightning, &cs, "MISC::FORCE_LIGHTNING_FLASH") == VISE_OK);
        CHECK(reg.register_native(0x077EC09603F21411ULL, mock_chaos_beaufort, &cs, "WATER::_OVERRIDE_OCEAN_BEAUFORT_SCALE") == VISE_OK);
        CHECK(reg.register_native(0xF848F103C6D37271ULL, mock_is_model_valid, &cs, "STREAMING::IS_MODEL_VALID") == VISE_OK);

        Host host;
        host.core.set_native_registry(&reg);
        CHECK(host.start());
        SimpleUiBridge ui;
        const auto bridge = ui.table();
        CHECK(host.set_ui_bridge(&bridge) == VISE_OK);
        CHECK(host.watch(chaos_dir.path) == VISE_OK);

        CHECK(host.core.dispatch(0.0) == VISE_OK);
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.logs.reload_failures == 0 && host.logs.tick_failures == 0);

        auto has_chaos_log = [&](std::string_view needle) {
            for (const auto& line : host.logs.infos) {
                if (line.find(needle) != std::string::npos)
                    return true;
            }
            return false;
        };

        // 1. Toggle Ghost Town Mode (0x) -> zeroes cap & all 5 per-frame density setters!
        ui.click_label = "Ghost Town Mode (0x) [NUM4]";
        CHECK(host.dispatch_ui(1) == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(cs.clear_veh_pop_called && cs.clear_ped_pop_called);
        CHECK(std::fabs(cs.last_veh_cap - 0.0f) < 0.001f);
        CHECK(std::fabs(cs.last_veh_mult - 0.0f) < 0.001f);
        CHECK(std::fabs(cs.last_road_mult - 0.0f) < 0.001f);
        CHECK(std::fabs(cs.last_ped_mult - 0.0f) < 0.001f);
        CHECK(std::fabs(cs.last_scen_mult - 0.0f) < 0.001f);
        CHECK(std::fabs(cs.last_wander_mult - 0.0f) < 0.001f);

        // 2. Toggle Leonida Rush Hour (3x Chaos) -> raises persistent cap to 3.0f & sets 3.0f!
        ui.click_label = "Leonida Rush Hour (3x Chaos) [NUM7]";
        CHECK(host.dispatch_ui(1) == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(cs.fill_veh_pop_called && cs.fill_ped_pop_called);
        CHECK(std::fabs(cs.last_veh_cap - 3.0f) < 0.001f);
        CHECK(std::fabs(cs.last_veh_mult - 3.0f) < 0.001f);
        CHECK(std::fabs(cs.last_road_mult - 3.0f) < 0.001f);
        CHECK(std::fabs(cs.last_ped_mult - 3.0f) < 0.001f);

        // 3. Clear Area (100m) -> exact 4-cell MISC::CLEAR_AREA!
        ui.click_label = "Clear Area (100m) [DEL]";
        CHECK(host.dispatch_ui(1) == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(cs.clear_area_called);
        CHECK(cs.clear_area_args == 4u);
        CHECK(std::fabs(cs.clear_area_radius - 100.0f) < 0.01f);
        CHECK(cs.clear_area_mask == 0u);
        CHECK(has_chaos_log("chaos_obs_clear:1:100"));

        // 4. Timed Chaos Events via vise.timer.every -> fires hurricane & rain waves with joaat + mm3_64!
        ui.click_label = "Set Fast Wave Interval";
        CHECK(host.dispatch_ui(1) == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK);

        ui.click_label = "Start Timed Chaos Events [*]";
        CHECK(host.dispatch_ui(1) == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK); // Starts 50ms vise.timer.every
        CHECK(host.core.dispatch(0.060) == VISE_OK); // Wave #1: Hurricane Surge (THUNDER, B12, rhino)
        CHECK(cs.last_weather_hash == 0xB677829Fu);
        CHECK(cs.last_beaufort == 12);
        CHECK(cs.lightning_count == 1);
        CHECK(cs.last_model_probe == 0x833F7939ECB6A4E3ULL);
        CHECK(has_chaos_log("chaos_obs_wave:1:Hurricane Surge:0xB677829F:12:rhino:0x833F7939ECB6A4E3:true"));

        CHECK(host.core.dispatch(0.060) == VISE_OK); // Wave #2: Tropical Downpour (RAIN, B8, alligator)
        CHECK(cs.last_weather_hash == 0x54A69840u);
        CHECK(cs.last_beaufort == 8);
        CHECK(cs.last_model_probe == 0xE16499EB1B7A6734ULL);
        CHECK(has_chaos_log("chaos_obs_wave:2:Tropical Downpour:0x54A69840:8:a_c_alligator_01:0xE16499EB1B7A6734:true"));

        // 5. Restore Normal -> resets cap to 1.0f, Beaufort to -1, cancels timer, persists JSON!
        ui.click_label = "Restore Normal [/]";
        CHECK(host.dispatch_ui(1) == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(std::fabs(cs.last_veh_cap - 1.0f) < 0.001f);
        CHECK(cs.last_beaufort == -1);

        // Verify cancelled timer never fires a 3rd wave.
        CHECK(host.core.dispatch(0.200) == VISE_OK);
        CHECK(!has_chaos_log("chaos_obs_wave:3:"));

        ui.click_label.clear();
        CHECK(host.dispatch_ui(0) == VISE_OK);
        CHECK(host.logs.reload_failures == 0 && host.logs.tick_failures == 0 &&
              host.logs.ui_failures == 0 && host.logs.event_failures == 0 &&
              host.logs.timer_failures == 0);

        host.plugin.stop();
        CHECK(std::filesystem::is_regular_file(chaos_dir.path / ".data" / "chaos_sandbox.json"));
        host.core.set_native_registry(nullptr);
    }

    return true;
}

#if defined(__linux__)
// What a child with process_vm_readv refused reads: memory the parent set up before the fork.
struct RefusedReadInputs {
    const char* text = nullptr;         // "Vice City"
    const char* ends_at_edge = nullptr; // "abc", its terminator on the last readable byte
    const char* runs_out = nullptr;     // three readable bytes, then an unreadable page
    const char* pages = nullptr;        // readable pages of text, terminated at the very end
    std::size_t pages_size = 0;
    char* room = nullptr;               // pages_size bytes to copy into
};

constexpr int refusal_not_set_up = 77;

// Runs in a forked child. Makes the kernel refuse process_vm_readv with `refusal`, the way
// container and Flatpak seccomp profiles do, then expects the guarded reads to behave as
// they do everywhere else. Returns 0, the number of the first check that failed, or
// refusal_not_set_up when this system does not allow the filter.
int guarded_reads_with_vm_read_refused(int refusal, const RefusedReadInputs& in) noexcept
{
    sock_filter filter[] = {
        {static_cast<std::uint16_t>(BPF_LD | BPF_W | BPF_ABS), 0, 0,
         static_cast<std::uint32_t>(offsetof(seccomp_data, nr))},
        {static_cast<std::uint16_t>(BPF_JMP | BPF_JEQ | BPF_K), 0, 1,
         static_cast<std::uint32_t>(__NR_process_vm_readv)},
        {static_cast<std::uint16_t>(BPF_RET | BPF_K), 0, 0,
         static_cast<std::uint32_t>(SECCOMP_RET_ERRNO |
                                    (static_cast<std::uint32_t>(refusal) & SECCOMP_RET_DATA))},
        {static_cast<std::uint16_t>(BPF_RET | BPF_K), 0, 0,
         static_cast<std::uint32_t>(SECCOMP_RET_ALLOW)},
    };
    sock_fprog program{static_cast<unsigned short>(sizeof(filter) / sizeof(filter[0])), filter};
    if (prctl(PR_SET_NO_NEW_PRIVS, 1ul, 0ul, 0ul, 0ul) != 0 ||
        prctl(PR_SET_SECCOMP, static_cast<unsigned long>(SECCOMP_MODE_FILTER), &program) != 0) {
        return refusal_not_set_up;
    }
    char probe = 0;
    const iovec local{&probe, 1u};
    const iovec remote{const_cast<char*>(in.text), 1u};
    errno = 0;
    if (process_vm_readv(getpid(), &local, 1, &remote, 1, 0) != -1 || errno != refusal)
        return refusal_not_set_up;

    using vise::luau::read_bytes;
    using vise::luau::read_c_string;
    const auto addr = [](const void* p) noexcept {
        return static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(p));
    };
    int check = 0;
    const auto failed = [&check](bool held) noexcept {
        ++check;
        return !held;
    };
    char out[64] = {};

    // 1-2: readable memory is read.
    if (failed(read_bytes(addr(in.text), out, 4u) && std::memcmp(out, "Vice", 4u) == 0))
        return check;
    auto got = read_c_string(addr(in.text), out, sizeof(out));
    if (failed(got.ok && got.length == 9u && std::memcmp(out, "Vice City", 9u) == 0))
        return check;
    // 3-4: an unreadable page is reported, not faulted on.
    if (failed(!read_bytes(addr(in.runs_out + 3), out, 1u)))
        return check;
    if (failed(!read_c_string(addr(in.runs_out + 3), out, sizeof(out)).ok))
        return check;
    // 5-9: reads stop exactly at the edge of what is readable.
    if (failed(read_bytes(addr(in.runs_out), out, 3u) && std::memcmp(out, "xxx", 3u) == 0))
        return check;
    if (failed(!read_bytes(addr(in.runs_out), out, 4u)))
        return check;
    got = read_c_string(addr(in.ends_at_edge), out, sizeof(out));
    if (failed(got.ok && got.length == 3u && std::memcmp(out, "abc", 3u) == 0))
        return check;
    if (failed(!read_c_string(addr(in.runs_out), out, sizeof(out)).ok))
        return check;
    got = read_c_string(addr(in.runs_out), out, 3u);
    if (failed(got.ok && got.length == 3u && std::memcmp(out, "xxx", 3u) == 0))
        return check;
    // 10-11: a read spanning several pages.
    if (failed(read_bytes(addr(in.pages), in.room, in.pages_size) &&
               std::memcmp(in.room, in.pages, in.pages_size) == 0)) {
        return check;
    }
    got = read_c_string(addr(in.pages), in.room, in.pages_size);
    if (failed(got.ok && got.length == in.pages_size - 1u))
        return check;
    // 12: an address above where x86-64 user space ends is refused, not faulted on.
    if (failed(!read_bytes(0x0000800000000000ull, out, 1u)))
        return check;
    return 0;
}

// Runs the checks above in a child of their own (a seccomp filter cannot be taken off again)
// and returns what they returned, or -1 when the child could not be run or did not exit
// normally: a read that faulted ends it with a signal.
int run_with_vm_read_refused(int refusal, const RefusedReadInputs& in) noexcept
{
    const pid_t child = fork();
    if (child < 0)
        return -1;
    if (child == 0)
        _exit(guarded_reads_with_vm_read_refused(refusal, in));
    int status = 0;
    pid_t waited = 0;
    do {
        waited = waitpid(child, &status, 0);
    } while (waited < 0 && errno == EINTR);
    if (waited != child || !WIFEXITED(status))
        return -1;
    return WEXITSTATUS(status);
}
#endif

bool runtime_diagnostics_and_telemetry()
{
#if defined(_WIN32)
    constexpr std::string_view expected_platform = "windows";
#elif defined(__linux__)
    constexpr std::string_view expected_platform = "linux";
#else
    constexpr std::string_view expected_platform = "unknown";
#endif

    // Part 1: Queue-source mode verifying version(), platform(), stats() tick progression,
    // active_listeners matching events.on/off, storage_keys matching storage.set/remove/clear,
    // and finite non-negative uptime_ms / last_tick_us / max_tick_us.
    {
        Host host;
        CHECK(host.start());

        std::string script = R"(
            local function is_finite_nonneg(v)
                return type(v) == "number" and v == v and v >= 0 and v < math.huge
            end

            -- Read-only protection on global vise table fields.
            local ok_v = pcall(function() vise.version = nil end)
            local ok_p = pcall(function() vise.platform = nil end)
            local ok_s = pcall(function() vise.stats = nil end)
            assert(not ok_v and not ok_p and not ok_s)

            -- vise.version()
            local ver = vise.version()
            assert(type(ver) == "table")
            assert(ver.version == "0.2.0")
            assert(ver.abi_major == 1)
            assert(ver.abi_minor == 10)
            assert(ver.engine == "luau")

            -- vise.platform()
            local plat = vise.platform()
            assert(plat == ")";
        script += expected_platform;
        script += R"(")

            local init_tok = vise.events.on("diag:init", function() end)
            assert(type(init_tok) == "number" and init_tok >= 1)

            local step = 0
            local prev_ticks = 0
            local prev_uptime = -1
            local prev_max_us = -1
            local tok_b = 0

            vise.on_tick(function()
                step += 1
                local s = vise.stats()
                assert(type(s) == "table")
                assert(is_finite_nonneg(s.uptime_ms))
                assert(is_finite_nonneg(s.last_tick_us))
                assert(is_finite_nonneg(s.max_tick_us))
                assert(s.max_tick_us >= s.last_tick_us)
                assert(s.uptime_ms >= prev_uptime)
                assert(s.max_tick_us >= prev_max_us)
                assert(s.ticks > prev_ticks)
                assert(s.scripts_loaded == 1)

                prev_ticks = s.ticks
                prev_uptime = s.uptime_ms
                prev_max_us = s.max_tick_us

                if step == 1 then
                    assert(s.ticks == 1)
                    assert(s.active_listeners == 1)
                    assert(s.storage_keys == 0)

                    -- Verify active_listeners tracks events.on / events.off live.
                    local tok_a = vise.events.on("diag:a", function() end)
                    tok_b = vise.events.on("diag:b", function() end)
                    assert(vise.stats().active_listeners == 3)
                    assert(vise.events.off(tok_a) == true)
                    assert(vise.stats().active_listeners == 2)
                    assert(vise.events.off(tok_a) == false)
                    assert(vise.stats().active_listeners == 2)

                    -- Verify storage_keys tracks set / overwrite / remove / nil-delete.
                    assert(vise.storage.set("alpha", 42) == true)
                    assert(vise.stats().storage_keys == 1)
                    assert(vise.storage.set("beta", "hello") == true)
                    assert(vise.stats().storage_keys == 2)
                    assert(vise.storage.set("alpha", 99) == true)
                    assert(vise.stats().storage_keys == 2)
                    assert(vise.storage.remove("alpha") == true)
                    assert(vise.stats().storage_keys == 1)
                    assert(vise.storage.set("beta", nil) == true)
                    assert(vise.stats().storage_keys == 0)

                    assert(vise.storage.set("gamma", true) == true)
                    assert(vise.storage.set("delta", { 1, 2, 3 }) == true)
                    assert(vise.stats().storage_keys == 2)
                    vise.log("diag_step_1_ok")
                elseif step == 2 then
                    assert(s.ticks == 2)
                    assert(s.active_listeners == 2)
                    assert(s.storage_keys == 2)
                    assert(vise.events.off(tok_b) == true)
                    assert(vise.events.off(init_tok) == true)
                    assert(vise.stats().active_listeners == 0)
                    assert(vise.storage.clear() == true)
                    assert(vise.stats().storage_keys == 0)
                    vise.log("diag_step_2_ok")
                elseif step == 3 then
                    assert(s.ticks == 3)
                    assert(s.active_listeners == 0)
                    assert(s.storage_keys == 0)
                    vise.log("diag_step_3_ok")
                end
            end)
        )";

        CHECK(host.queue(script) == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(host.logs.reload_failures == 0 && host.logs.tick_failures == 0 &&
              host.logs.event_failures == 0);
        CHECK(host.logs.infos.size() == 3u);
        CHECK(host.logs.infos[0] == "diag_step_1_ok");
        CHECK(host.logs.infos[1] == "diag_step_2_ok");
        CHECK(host.logs.infos[2] == "diag_step_3_ok");
        host.plugin.stop();
    }

    // Part 2: Watch-directory multi-script + HUD callback + script unload tracking.
    {
        TempDir dir("diag-watch");
        CHECK(!dir.path.empty());

        CHECK(dir.write("a.luau", R"(
            assert(vise.storage.set("a1", 1) == true)
            assert(vise.storage.set("a2", 2) == true)
            vise.events.on("diag:multi", function() end)

            vise.on_tick(function()
                local s = vise.stats()
                assert(s.uptime_ms >= 0 and s.uptime_ms == s.uptime_ms and s.uptime_ms < math.huge)
                assert(s.last_tick_us >= 0 and s.last_tick_us == s.last_tick_us and s.last_tick_us < math.huge)
                assert(s.max_tick_us >= s.last_tick_us and s.max_tick_us < math.huge)
                vise.log(string.format(
                    "multi:%d:%d:%d:%d",
                    math.floor(s.ticks),
                    math.floor(s.scripts_loaded),
                    math.floor(s.active_listeners),
                    math.floor(s.storage_keys)
                ))
            end)

            vise.ui.on_hud(function()
                local s = vise.stats()
                vise.ui.draw_text(
                    0, 0,
                    string.format("hud:%d:%d:%d",
                        math.floor(s.scripts_loaded),
                        math.floor(s.active_listeners),
                        math.floor(s.storage_keys)),
                    1, 1, 1, 1
                )
            end)
        )"));

        CHECK(dir.write("b.luau", R"(
            assert(vise.storage.set("b1", "only") == true)
            vise.events.on("diag:multi", function() end)
            vise.events.on("diag:other", function() end)
        )"));

        Host host;
        CHECK(host.start());
        SimpleUiBridge ui;
        const auto bridge = ui.table();
        CHECK(host.set_ui_bridge(&bridge) == VISE_OK);
        CHECK(host.watch(dir.path) == VISE_OK);

        // Two polls at 0.25s load both scripts (ticks 1 and 2).
        CHECK(host.core.dispatch(0.0) == VISE_OK);
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.logs.reload_failures == 0 && host.logs.tick_failures == 0);
        CHECK(host.logs.last_info() == "multi:2:2:3:3");

        // HUD callback also observes accurate stats without errors.
        CHECK(host.dispatch_ui(0) == VISE_OK);
        CHECK(host.logs.ui_failures == 0);
        CHECK(ui.hud_texts.size() == 1u && ui.hud_texts[0] == "hud:2:3:3");

        // Remove b.luau and poll twice -> scripts_loaded=1, active_listeners=1, storage_keys=2.
        CHECK(std::filesystem::remove(dir.path / "b.luau"));
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.logs.reload_failures == 0 && host.logs.tick_failures == 0);
        CHECK(host.logs.last_info() == "multi:4:1:1:2");

        host.plugin.stop();
    }

    // Part 3: Native pack_native_args() rejects NaN/Inf on f32 and all 3 vec3 components.
    {
        unsigned f32_calls = 0;
        unsigned vec3_calls = 0;
        auto mock_f32 = [](void* u, vise::core::NativeCallContext&) noexcept -> vise_status_t {
            ++(*static_cast<unsigned*>(u));
            return VISE_OK;
        };
        auto mock_vec3 = [](void* u, vise::core::NativeCallContext&) noexcept -> vise_status_t {
            ++(*static_cast<unsigned*>(u));
            return VISE_OK;
        };

        vise::core::NativeRegistry reg;
        CHECK(reg.register_native(0x1111111111111111ULL, mock_f32, &f32_calls, "TEST::SET_F32") ==
              VISE_OK);
        CHECK(reg.register_native(0x2222222222222222ULL, mock_vec3, &vec3_calls,
                                  "TEST::SET_VEC3") == VISE_OK);

        Host host;
        host.core.set_native_registry(&reg);
        CHECK(host.start());
        CHECK(host.queue(R"(
            vise.on_tick(function()
                local nan = 0 / 0
                local inf = math.huge
                local ninf = -math.huge
                local ovf = 1e300

                assert(not pcall(vise.native.call, "TEST::SET_F32", "f32->", nan))
                assert(not pcall(vise.native.call, "TEST::SET_F32", "f32->", inf))
                assert(not pcall(vise.native.call, "TEST::SET_F32", "f32->", ninf))
                assert(not pcall(vise.native.call, "TEST::SET_F32", "f32->", ovf))
                vise.native.call("TEST::SET_F32", "f32->", 1.5)

                assert(not pcall(vise.native.call, "TEST::SET_VEC3", "vec3->", nan, 0, 0))
                assert(not pcall(vise.native.call, "TEST::SET_VEC3", "vec3->", 0, inf, 0))
                assert(not pcall(vise.native.call, "TEST::SET_VEC3", "vec3->", 0, 0, ninf))
                assert(not pcall(vise.native.call, "TEST::SET_VEC3", "vec3->", 0, 0, ovf))
                vise.native.call("TEST::SET_VEC3", "vec3->", 1.0, -2.5, 3.25)

                vise.log("native_finite_ok")
            end)
        )") == VISE_OK);

        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(host.logs.reload_failures == 0 && host.logs.tick_failures == 0);
        CHECK(host.logs.last_info() == "native_finite_ok");
        CHECK(f32_calls == 1u && vec3_calls == 1u);
        host.plugin.stop();
    }

    // Part 3b: buf arguments pass the address of a Luau buffer's bytes; buf returns, empty
    // buffers and non-buffer values are rejected before the native runs.
    {
        struct BufSeen {
            unsigned calls = 0;
            std::string text;
            uint64_t second = 0;
        } seen;
        auto mock_buf = [](void* u, vise::core::NativeCallContext& ctx) noexcept -> vise_status_t {
            auto& s = *static_cast<BufSeen*>(u);
            ++s.calls;
            const auto* bytes =
                reinterpret_cast<const char*>(static_cast<std::uintptr_t>(ctx.arg_u64(0)));
            s.text = bytes ? std::string(bytes + 0x28) : std::string();
            s.second = ctx.arg_u64(1);
            return VISE_OK;
        };

        vise::core::NativeRegistry reg;
        CHECK(reg.register_native(0x3333333333333333ULL, mock_buf, &seen, "TEST::TAKE_BUF") ==
              VISE_OK);

        Host host;
        host.core.set_native_registry(&reg);
        CHECK(host.start());
        CHECK(host.queue(R"(
            vise.on_tick(function()
                local text = "Hello"
                local b = buffer.create(0x28 + #text + 1)
                buffer.writestring(b, 0x28, text)
                assert(not pcall(vise.native.call, "TEST::TAKE_BUF", "->buf"))
                assert(not pcall(vise.native.call, "TEST::TAKE_BUF", "buf,u32->", buffer.create(0), 7))
                assert(not pcall(vise.native.call, "TEST::TAKE_BUF", "buf,u32->", "Hello", 7))
                vise.native.call("TEST::TAKE_BUF", "buf,u32->", b, 7)
                vise.log("native_buf_ok")
            end)
        )") == VISE_OK);

        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(host.logs.reload_failures == 0 && host.logs.tick_failures == 0);
        CHECK(host.logs.last_info() == "native_buf_ok");
        CHECK(seen.calls == 1u && seen.text == "Hello" && seen.second == 7u);
        host.plugin.stop();
    }

    // Part 3b2: game code reads and writes vector out-params with aligned 16-byte moves
    // (movaps), so every buf argument reaches the native 16-byte aligned, whatever the size of
    // the Luau buffer, and what the native wrote there is in the Luau buffer afterwards. One
    // buffer passed twice is one address, as it always was.
    {
        struct AlignSeen {
            unsigned calls = 0;
            unsigned misaligned = 0;
            unsigned twice_calls = 0;
            unsigned twice_apart = 0;
        } aligned_seen;
        auto mock_aligned = [](void* u, vise::core::NativeCallContext& ctx) noexcept -> vise_status_t {
            auto& s = *static_cast<AlignSeen*>(u);
            ++s.calls;
            const auto vec_addr = static_cast<std::uintptr_t>(ctx.arg_u64(0));
            const auto word_addr = static_cast<std::uintptr_t>(ctx.arg_u64(1));
            if ((vec_addr & 15u) != 0u || (word_addr & 15u) != 0u) {
                ++s.misaligned;
                return VISE_OK;
            }
            auto* vec = reinterpret_cast<float*>(vec_addr);
            const float in = vec[0];
            vec[0] = in + 1.0f;
            vec[1] = 2.0f;
            vec[2] = 3.0f;
            vec[3] = 0.0f;
            *reinterpret_cast<uint32_t*>(word_addr) = 0xABCD1234u;
            return VISE_OK;
        };
        // Writes through its first argument only.
        auto mock_twice = [](void* u, vise::core::NativeCallContext& ctx) noexcept -> vise_status_t {
            auto& s = *static_cast<AlignSeen*>(u);
            ++s.twice_calls;
            const auto first = static_cast<std::uintptr_t>(ctx.arg_u64(0));
            if (first != static_cast<std::uintptr_t>(ctx.arg_u64(1)))
                ++s.twice_apart;
            *reinterpret_cast<float*>(first) = 7.0f;
            return VISE_OK;
        };

        vise::core::NativeRegistry reg;
        CHECK(reg.register_native(0x3434343434343434ULL, mock_aligned, &aligned_seen,
                                  "TEST::ALIGNED_OUT") == VISE_OK);
        CHECK(reg.register_native(0x3535353535353535ULL, mock_twice, &aligned_seen,
                                  "TEST::SAME_TWICE") == VISE_OK);

        Host host;
        host.core.set_native_registry(&reg);
        CHECK(host.start());
        CHECK(host.queue(R"(
            vise.on_tick(function()
                for _, size in { 16, 20, 24, 28, 32, 40, 1500 } do
                    local v = buffer.create(size)
                    local w = buffer.create(4)
                    buffer.writef32(v, 0, 41)
                    if size > 16 then
                        buffer.writeu8(v, 16, 0x5A)
                    end
                    vise.native.call("TEST::ALIGNED_OUT", "buf,buf->", v, w)
                    assert(buffer.readf32(v, 0) == 42 and buffer.readf32(v, 4) == 2 and buffer.readf32(v, 8) == 3)
                    assert(buffer.readu32(w, 0) == 0xABCD1234)
                    if size > 16 then
                        assert(buffer.readu8(v, 16) == 0x5A)
                    end
                end
                for _, size in { 16, 20, 24 } do
                    local v = buffer.create(size)
                    vise.native.call("TEST::SAME_TWICE", "buf,buf->", v, v)
                    assert(buffer.readf32(v, 0) == 7)
                end
                vise.log("native_buf_aligned_ok")
            end)
        )") == VISE_OK);

        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(host.logs.reload_failures == 0 && host.logs.tick_failures == 0);
        CHECK(host.logs.last_info() == "native_buf_aligned_ok");
        CHECK(aligned_seen.calls == 7u && aligned_seen.misaligned == 0u);
        CHECK(aligned_seen.twice_calls == 3u && aligned_seen.twice_apart == 0u);
        host.plugin.stop();
    }

    // Part 3b3: sbuf arguments are script structs: an 8-byte header, then fields 16-byte
    // aligned after it, so the address the native gets is 8 past a 16-byte boundary. The fields
    // the native writes are in the Luau buffer afterwards. A buffer passed as buf and as sbuf in
    // one call cannot sit at both alignments and is refused before the native runs.
    {
        struct StructSeen {
            unsigned calls = 0;
            unsigned misplaced = 0;
        } struct_seen;
        auto mock_struct = [](void* u, vise::core::NativeCallContext& ctx) noexcept -> vise_status_t {
            auto& s = *static_cast<StructSeen*>(u);
            ++s.calls;
            const auto addr = static_cast<std::uintptr_t>(ctx.arg_u64(0));
            if ((addr & 15u) != 8u) {
                ++s.misplaced;
                return VISE_OK;
            }
            auto* field = reinterpret_cast<float*>(addr + 8u);
            field[0] = field[0] + 1.0f;
            field[1] = 5.0f;
            return VISE_OK;
        };

        vise::core::NativeRegistry reg;
        CHECK(reg.register_native(0x3636363636363636ULL, mock_struct, &struct_seen,
                                  "TEST::SCRIPT_STRUCT") == VISE_OK);

        Host host;
        host.core.set_native_registry(&reg);
        CHECK(host.start());
        CHECK(host.queue(R"(
            vise.on_tick(function()
                for _, size in { 24, 32, 40, 72 } do
                    local s = buffer.create(size)
                    buffer.writef32(s, 8, 41)
                    vise.native.call("TEST::SCRIPT_STRUCT", "sbuf->", s)
                    assert(buffer.readf32(s, 8) == 42 and buffer.readf32(s, 12) == 5)
                end
                assert(not pcall(vise.native.call, "TEST::SCRIPT_STRUCT", "->sbuf"))
                assert(not pcall(vise.native.call, "TEST::SCRIPT_STRUCT", "sbuf->", buffer.create(0)))
                local both = buffer.create(32)
                assert(not pcall(vise.native.call, "TEST::SCRIPT_STRUCT", "sbuf,buf->", both, both))
                vise.log("native_sbuf_ok")
            end)
        )") == VISE_OK);

        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(host.logs.reload_failures == 0 && host.logs.tick_failures == 0);
        CHECK(host.logs.last_info() == "native_sbuf_ok");
        CHECK(struct_seen.calls == 4u && struct_seen.misplaced == 0u);
        host.plugin.stop();
    }

    // The text label getter only receives a real buffer and an in-bounds size.
    {
        unsigned calls = 0u;
        auto mock_get = [](void* user, vise::core::NativeCallContext& ctx) noexcept -> vise_status_t {
            ++*static_cast<unsigned*>(user);
            constexpr char words[] = "Label";
            if (ctx.arg_i32(2) == static_cast<int32_t>(sizeof(words))) {
                std::memcpy(ctx.arg_ptr(1), words, sizeof(words));
                ctx.set_return_i32(static_cast<int32_t>(sizeof(words) - 1u));
            }
            return VISE_OK;
        };
        vise::core::NativeRegistry reg;
        CHECK(reg.register_native(vise::core::text_label_get_native_hash, mock_get, &calls,
                                  vise::core::text_label_get_native_name) == VISE_OK);

        Host host;
        host.core.set_native_registry(&reg);
        CHECK(host.start());
        CHECK(host.queue(R"(
            vise.on_tick(function()
                local name = "VISE::_GET_TEXT_LABEL"
                local hash = "0x5649534554584C47"
                local sig = "u32,buf,i32->i32"
                local out = buffer.create(6)
                assert(not pcall(vise.native.call, name, sig, 1, out, 7))
                assert(not pcall(vise.native.call, hash, sig, 1, out, 7))
                assert(not pcall(vise.native.call, name, sig, 1, out, 0))
                assert(not pcall(vise.native.call, name, sig, 1, out, -1))
                assert(not pcall(vise.native.call, hash, "u32,str,i32->i32", 1, "", 1))
                for _, target in { name, hash } do
                    assert(vise.native.call(target, sig, 1, out, buffer.len(out)) == 5)
                    assert(buffer.readstring(out, 0, 5) == "Label")
                    assert(buffer.readu8(out, 5) == 0)
                end
                vise.log("text_label_buffer_ok")
            end)
        )") == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(host.logs.reload_failures == 0 && host.logs.tick_failures == 0);
        CHECK(host.logs.last_info() == "text_label_buffer_ok");
        CHECK(calls == 2u);
        host.plugin.stop();
    }

#if defined(_WIN32) || defined(__linux__)
    // Part 3c: str arguments pass a private NUL-terminated copy of a Luau string; str returns
    // read the C string a native points at, and answer nil when there is none to read.
    // (Reading memory that may not be there is implemented for Windows and Linux.)
    {
        // Two pages, the second one unreadable, to put a string right at the edge.
        struct EdgePages {
            enum : std::size_t { page = 0x1000u };
            char* first = nullptr;
            EdgePages() noexcept
            {
#if defined(_WIN32)
                void* mem =
                    VirtualAlloc(nullptr, 2u * page, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
                DWORD old = 0;
                if (mem &&
                    VirtualProtect(static_cast<char*>(mem) + page, page, PAGE_NOACCESS, &old)) {
                    first = static_cast<char*>(mem);
                }
#else
                void* mem = mmap(nullptr, 2u * page, PROT_READ | PROT_WRITE,
                                 MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
                if (mem != MAP_FAILED &&
                    mprotect(static_cast<char*>(mem) + page, page, PROT_NONE) == 0) {
                    first = static_cast<char*>(mem);
                }
#endif
                if (first)
                    std::memset(first, 'x', page);
            }
            ~EdgePages()
            {
                if (!first)
                    return;
#if defined(_WIN32)
                VirtualFree(first, 0, MEM_RELEASE);
#else
                munmap(first, 2u * page);
#endif
            }
            EdgePages(const EdgePages&) = delete;
            EdgePages& operator=(const EdgePages&) = delete;
        };
        const auto addr = [](const void* p) noexcept {
            return static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(p));
        };
        using vise::luau::read_c_string;

        static const char city[] = "Vice City";
        std::array<char, 64> out{};
        auto got = read_c_string(addr(city), out.data(), out.size());
        CHECK(got.ok && got.length == 9u && std::string_view(out.data(), got.length) == city);
        // More text than room: cut at the room given, still a string.
        got = read_c_string(addr(city), out.data(), 4u);
        CHECK(got.ok && got.length == 4u && std::string_view(out.data(), 4u) == "Vice");
        // No address, addresses nothing is mapped at, no room.
        CHECK(!read_c_string(0u, out.data(), out.size()).ok);
        CHECK(!read_c_string(0x1000u, out.data(), out.size()).ok);
        CHECK(!read_c_string(0xFFFF800000000000ull, out.data(), out.size()).ok);
        CHECK(!read_c_string(0x0000800000000000ull, out.data(), out.size()).ok);
        CHECK(!read_c_string(addr(city), out.data(), 0u).ok);
        CHECK(!read_c_string(addr(city), nullptr, 8u).ok);

        // A string ending on the last readable byte is read whole. Text that runs into the
        // unreadable page is not a string, unless the room given ends before the page does.
        EdgePages ends_ok;
        EdgePages runs_out;
        CHECK(ends_ok.first != nullptr && runs_out.first != nullptr);
        char* tail_ok = ends_ok.first + EdgePages::page - 4u;
        std::memcpy(tail_ok, "abc", 4u);
        char* tail_bad = runs_out.first + EdgePages::page - 3u;
        got = read_c_string(addr(tail_ok), out.data(), out.size());
        CHECK(got.ok && got.length == 3u && std::string_view(out.data(), 3u) == "abc");
        CHECK(!read_c_string(addr(tail_ok + 4), out.data(), out.size()).ok);
        CHECK(!read_c_string(addr(tail_bad), out.data(), out.size()).ok);
        got = read_c_string(addr(tail_bad), out.data(), 3u);
        CHECK(got.ok && got.length == 3u && std::string_view(out.data(), 3u) == "xxx");

        // Text spanning several readable pages.
        std::vector<char> pages(3u * EdgePages::page, 'y');
        pages.back() = '\0';
        std::vector<char> room(pages.size());
        got = read_c_string(addr(pages.data()), room.data(), room.size());
        CHECK(got.ok && got.length == pages.size() - 1u);
        CHECK(std::equal(room.begin(), room.begin() + static_cast<std::ptrdiff_t>(got.length),
                         pages.begin()));

        // read_bytes copies the whole block or reports nothing readable.
        using vise::luau::read_bytes;
        std::array<char, 8> block{};
        CHECK(read_bytes(addr(city), block.data(), 4u) &&
              std::string_view(block.data(), 4u) == "Vice");
        CHECK(!read_bytes(0u, block.data(), 4u));
        CHECK(!read_bytes(0x1000u, block.data(), 4u));
        CHECK(!read_bytes(0xFFFF800000000000ull, block.data(), 4u));
        CHECK(!read_bytes(0x0000800000000000ull, block.data(), 4u));
        CHECK(!read_bytes(addr(city), nullptr, 4u));
        CHECK(!read_bytes(addr(city), block.data(), 0u));
        CHECK(read_bytes(addr(tail_bad), block.data(), 3u) &&
              std::string_view(block.data(), 3u) == "xxx");
        CHECK(!read_bytes(addr(tail_bad), block.data(), 4u));
        std::vector<char> copy(pages.size());
        CHECK(read_bytes(addr(pages.data()), copy.data(), copy.size()) && copy == pages);

#if defined(__linux__)
        {
            bool linux_reads_ok = true;
#if defined(MAP_FIXED_NOREPLACE)
            // Linux user space reaches above the highest Windows user address. A page up
            // there, when this kernel and memory layout give one, reads like any other.
            void* const want =
                reinterpret_cast<void*>(static_cast<std::uintptr_t>(0x7FFFFFFF0000ull));
            void* const high = mmap(want, EdgePages::page, PROT_READ | PROT_WRITE,
                                    MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
            if (high == want) {
                std::memcpy(high, "top", 4u);
                const bool bytes_ok = read_bytes(addr(high), block.data(), 4u) &&
                                      std::string_view(block.data(), 3u) == "top";
                const auto text = read_c_string(addr(high), out.data(), out.size());
                munmap(high, EdgePages::page);
                if (!bytes_ok || !text.ok || text.length != 3u) {
                    std::fprintf(stderr, "a readable page at 0x7fffffff0000 was not read\n");
                    linux_reads_ok = false;
                }
            } else {
                if (high != MAP_FAILED)
                    munmap(high, EdgePages::page);
                std::fprintf(stderr,
                             "note: no page to be had at 0x7fffffff0000, read not checked\n");
            }
#endif
            // Container and Flatpak seccomp profiles refuse process_vm_readv with EPERM or
            // ENOSYS. The reads must work there too, and still report unreadable memory
            // instead of faulting on it.
            const RefusedReadInputs inputs{city,         tail_ok,      tail_bad,
                                           pages.data(), pages.size(), copy.data()};
            for (const int refusal : {EPERM, ENOSYS}) {
                const int result = run_with_vm_read_refused(refusal, inputs);
                if (result == refusal_not_set_up) {
                    std::fprintf(stderr,
                                 "note: no seccomp filter to be had, reads with "
                                 "process_vm_readv refused (errno %d) not checked\n",
                                 refusal);
                } else if (result != 0) {
                    std::fprintf(stderr,
                                 "reads with process_vm_readv refused (errno %d): "
                                 "check %d failed\n",
                                 refusal, result);
                    linux_reads_ok = false;
                }
            }
            CHECK(linux_reads_ok);
        }
#endif

#if defined(_WIN32)
        // A guard page is left alone: reading it would take the guard away from its owner.
        {
            void* guard = VirtualAlloc(nullptr, EdgePages::page, MEM_RESERVE | MEM_COMMIT,
                                       PAGE_READWRITE | PAGE_GUARD);
            CHECK(guard != nullptr);
            CHECK(!read_c_string(addr(guard), out.data(), out.size()).ok);
            CHECK(!read_bytes(addr(guard), out.data(), 4u));
            MEMORY_BASIC_INFORMATION mbi{};
            CHECK(VirtualQuery(guard, &mbi, sizeof(mbi)) != 0 && (mbi.Protect & PAGE_GUARD) != 0u);
            VirtualFree(guard, 0, MEM_RELEASE);
        }

        // Reserved pages are not mapped. A read that starts in the hole, or that
        // runs off a committed page into it, fails and does not fault the test.
        {
            constexpr std::size_t page = EdgePages::page;
            void* hole = VirtualAlloc(nullptr, 2u * page, MEM_RESERVE, PAGE_NOACCESS);
            CHECK(hole != nullptr);
            CHECK(VirtualAlloc(hole, page, MEM_COMMIT, PAGE_READWRITE) == hole);
            auto* base = static_cast<char*>(hole);
            std::memcpy(base + page - 4u, "abcd", 4u);
            CHECK(read_bytes(addr(base + page - 4u), block.data(), 4u) &&
                  std::string_view(block.data(), 4u) == "abcd");
            CHECK(!read_bytes(addr(base + page - 4u), block.data(), 5u));
            got = read_c_string(addr(base + page - 4u), out.data(), out.size());
            CHECK(!got.ok && got.length == 0u);
            CHECK(!read_bytes(addr(base + page), block.data(), 1u));
            got = read_c_string(addr(base + page), out.data(), out.size());
            CHECK(!got.ok && got.length == 0u);
            VirtualFree(hole, 0, MEM_RELEASE);
        }
        // A committed page with no access is the same answer.
        {
            void* denied =
                VirtualAlloc(nullptr, EdgePages::page, MEM_RESERVE | MEM_COMMIT, PAGE_NOACCESS);
            CHECK(denied != nullptr);
            CHECK(!read_bytes(addr(denied), block.data(), 1u));
            got = read_c_string(addr(denied), out.data(), out.size());
            CHECK(!got.ok && got.length == 0u);
            VirtualFree(denied, 0, MEM_RELEASE);
        }

        // PE hygiene regression check for vise-luau.asi (#426): valid non-zero
        // /RELEASE CheckSum, ASLR+DEP DllCharacteristics, VS_VERSION_INFO resource,
        // no RWX sections, KERNEL32.dll-only static imports, no ReadProcessMemory,
        // no LoadLibraryA/LoadLibraryW (uses LoadLibraryExW with System32 search).
        {
            const std::filesystem::path pe_path = std::filesystem::path(luau_plugin_path);
            std::ifstream pe_in(pe_path, std::ios::binary | std::ios::ate);
            CHECK(pe_in.is_open());
            const auto pe_sz = pe_in.tellg();
            CHECK(pe_sz >= static_cast<std::streamoff>(sizeof(IMAGE_DOS_HEADER)));
            std::vector<unsigned char> pe(static_cast<std::size_t>(pe_sz));
            pe_in.seekg(0);
            CHECK(static_cast<bool>(pe_in.read(reinterpret_cast<char*>(pe.data()), pe_sz)));

            IMAGE_DOS_HEADER dos{};
            std::memcpy(&dos, pe.data(), sizeof(dos));
            CHECK(dos.e_magic == IMAGE_DOS_SIGNATURE && dos.e_lfanew > 0);
            CHECK(static_cast<std::size_t>(dos.e_lfanew) + sizeof(IMAGE_NT_HEADERS64) <= pe.size());
            IMAGE_NT_HEADERS64 nt{};
            std::memcpy(&nt, pe.data() + dos.e_lfanew, sizeof(nt));
            CHECK(nt.Signature == IMAGE_NT_SIGNATURE &&
                  nt.OptionalHeader.Magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC);
            CHECK(nt.OptionalHeader.CheckSum != 0u);
            constexpr WORD kExpectedDllChars = IMAGE_DLLCHARACTERISTICS_DYNAMIC_BASE |
                                               IMAGE_DLLCHARACTERISTICS_HIGH_ENTROPY_VA |
                                               IMAGE_DLLCHARACTERISTICS_NX_COMPAT;
            CHECK((nt.OptionalHeader.DllCharacteristics & kExpectedDllChars) == kExpectedDllChars);
            CHECK(nt.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_RESOURCE].Size > 0u);

            const std::size_t sec_off =
                static_cast<std::size_t>(dos.e_lfanew) +
                offsetof(IMAGE_NT_HEADERS64, OptionalHeader) +
                nt.FileHeader.SizeOfOptionalHeader;
            const std::size_t sec_count = nt.FileHeader.NumberOfSections;
            CHECK(sec_off + sec_count * sizeof(IMAGE_SECTION_HEADER) <= pe.size());
            std::vector<IMAGE_SECTION_HEADER> secs(sec_count);
            std::memcpy(secs.data(), pe.data() + sec_off, sec_count * sizeof(IMAGE_SECTION_HEADER));
            for (const auto& sec : secs) {
                constexpr DWORD kRwx = IMAGE_SCN_MEM_WRITE | IMAGE_SCN_MEM_EXECUTE;
                CHECK((sec.Characteristics & kRwx) != kRwx);
            }
            auto rva_to_off = [&](DWORD rva, std::size_t& out_off) -> bool {
                for (const auto& sec : secs) {
                    const DWORD span = sec.Misc.VirtualSize > sec.SizeOfRawData ? sec.Misc.VirtualSize
                                                                                 : sec.SizeOfRawData;
                    if (rva >= sec.VirtualAddress && rva < sec.VirtualAddress + span) {
                        const std::size_t off =
                            static_cast<std::size_t>(sec.PointerToRawData) + (rva - sec.VirtualAddress);
                        if (off < pe.size()) {
                            out_off = off;
                            return true;
                        }
                    }
                }
                return false;
            };

            const auto& imp = nt.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
            std::size_t imp_off = 0u;
            CHECK(imp.VirtualAddress != 0u && rva_to_off(imp.VirtualAddress, imp_off));
            for (; imp_off + sizeof(IMAGE_IMPORT_DESCRIPTOR) <= pe.size();
                 imp_off += sizeof(IMAGE_IMPORT_DESCRIPTOR)) {
                IMAGE_IMPORT_DESCRIPTOR desc{};
                std::memcpy(&desc, pe.data() + imp_off, sizeof(desc));
                if (desc.Name == 0u && desc.OriginalFirstThunk == 0u && desc.FirstThunk == 0u)
                    break;
                std::size_t dll_off = 0u;
                CHECK(rva_to_off(desc.Name, dll_off));
                const char* dll = reinterpret_cast<const char*>(pe.data() + dll_off);
                CHECK(_stricmp(dll, "KERNEL32.dll") == 0);
                std::size_t thunk_off = 0u;
                const DWORD thunk_rva = desc.OriginalFirstThunk ? desc.OriginalFirstThunk : desc.FirstThunk;
                CHECK(rva_to_off(thunk_rva, thunk_off));
                for (; thunk_off + sizeof(std::uint64_t) <= pe.size(); thunk_off += sizeof(std::uint64_t)) {
                    std::uint64_t ent = 0u;
                    std::memcpy(&ent, pe.data() + thunk_off, sizeof(ent));
                    if (ent == 0u)
                        break;
                    if ((ent & IMAGE_ORDINAL_FLAG64) != 0u)
                        continue;
                    std::size_t fn_off = 0u;
                    if (rva_to_off(static_cast<DWORD>(ent & 0x7FFFFFFFull), fn_off) &&
                        fn_off + 2u < pe.size()) {
                        const std::string_view fn(reinterpret_cast<const char*>(pe.data() + fn_off + 2u));
                        CHECK(fn != "ReadProcessMemory");
                        CHECK(fn != "LoadLibraryA");
                        CHECK(fn != "LoadLibraryW");
                    }
                }
            }
        }
#endif

        struct StrNatives {
            std::vector<std::string> texts;
            uint64_t second = 0;
            std::array<uint64_t, 7> give{};
        } natives;
        const std::string long_text(5000u, 'x');
        natives.give = {addr(city),    0u,             0x1000u, addr(long_text.c_str()),
                        addr(tail_ok), addr(tail_bad), addr("")};
        auto mock_take = [](void* u, vise::core::NativeCallContext& ctx) noexcept -> vise_status_t {
            auto& s = *static_cast<StrNatives*>(u);
            auto* text = reinterpret_cast<char*>(static_cast<std::uintptr_t>(ctx.arg_u64(0)));
            s.texts.emplace_back(text ? text : "<null>");
            s.second = ctx.arg_u64(1);
            // The native owns these bytes for the call: writing to them must not reach Luau.
            if (text && text[0] != '\0')
                text[0] = '#';
            return VISE_OK;
        };
        auto mock_give = [](void* u, vise::core::NativeCallContext& ctx) noexcept -> vise_status_t {
            const auto& s = *static_cast<const StrNatives*>(u);
            const auto index = static_cast<std::size_t>(ctx.arg_u64(0));
            const uint64_t address = index < s.give.size() ? s.give[index] : 0u;
            return ctx.set_return_u64(address, 0) && ctx.set_return_u64(address, 1)
                       ? VISE_OK
                       : VISE_ERR_INVALID_ARG;
        };

        vise::core::NativeRegistry reg;
        CHECK(reg.register_native(0x4444444444444444ULL, mock_take, &natives, "TEST::TAKE_STR") ==
              VISE_OK);
        CHECK(reg.register_native(0x5555555555555555ULL, mock_give, &natives, "TEST::GIVE_STR") ==
              VISE_OK);

        Host host;
        host.core.set_native_registry(&reg);
        CHECK(host.start());
        CHECK(host.queue(R"(
            vise.on_tick(function()
                local text = "Hello"
                assert(not pcall(vise.native.call, "TEST::TAKE_STR", "str,u32->", 5, 7))
                assert(not pcall(vise.native.call, "TEST::TAKE_STR", "str,u32->", buffer.create(4), 7))
                assert(not pcall(vise.native.call, "TEST::TAKE_STR", "str,u32->", nil, 7))
                assert(not pcall(vise.native.call, "TEST::TAKE_STR", "str,u32->", "a\0b", 7))
                assert(not pcall(vise.native.call, "TEST::TAKE_STR", "str,u32->", text))
                vise.native.call("TEST::TAKE_STR", "string,u32->", "", 9)
                vise.native.call("TEST::TAKE_STR", "str,u32->", text, 7)
                assert(text == "Hello" and string.byte(text, 1) == 72)

                assert(vise.native.call("TEST::GIVE_STR", "i32->str", 0) == "Vice City")
                assert(vise.native.call("TEST::GIVE_STR", "i32->string", 0) == "Vice City")
                assert(select("#", vise.native.call("TEST::GIVE_STR", "i32->str", 1)) == 1)
                assert(vise.native.call("TEST::GIVE_STR", "i32->str", 1) == nil)
                assert(vise.native.call("TEST::GIVE_STR", "i32->str", 2) == nil)
                assert(vise.native.call("TEST::GIVE_STR", "i32->str", 3) == string.rep("x", 4096))
                assert(vise.native.call("TEST::GIVE_STR", "i32->str", 4) == "abc")
                assert(vise.native.call("TEST::GIVE_STR", "i32->str", 5) == nil)
                assert(vise.native.call("TEST::GIVE_STR", "i32->str", 6) == "")
                local a, b = vise.native.call("TEST::GIVE_STR", "i32->str,str", 0)
                assert(a == "Vice City" and b == "Vice City")
                local n, s = vise.native.call("TEST::GIVE_STR", "i32->u64,str", 1)
                assert(n == "0x0000000000000000" and s == nil)

                -- vise.memory reads what an address from a native points at, or gives nil.
                local at = vise.native.call("TEST::GIVE_STR", "i32->u64", 0)
                local bytes = vise.memory.read(at, 4)
                assert(buffer.len(bytes) == 4 and buffer.readstring(bytes, 0, 4) == "Vice")
                assert(buffer.readstring(vise.memory.read(tonumber(at), 9), 0, 9) == "Vice City")
                assert(vise.memory.read_string(at) == "Vice City")
                assert(vise.memory.read_string(tonumber(at)) == "Vice City")
                assert(select("#", vise.memory.read(n, 4)) == 1 and vise.memory.read(n, 4) == nil)
                assert(vise.memory.read("0x1000", 4) == nil and vise.memory.read(4096, 4) == nil)
                assert(select("#", vise.memory.read_string(n)) == 1)
                assert(vise.memory.read_string(n) == nil and vise.memory.read_string("0x1000") == nil)
                local edge = vise.native.call("TEST::GIVE_STR", "i32->u64", 5)
                assert(buffer.readstring(vise.memory.read(edge, 3), 0, 3) == "xxx")
                assert(vise.memory.read(edge, 4) == nil and vise.memory.read_string(edge) == nil)
                assert(buffer.len(vise.memory.read(vise.native.call("TEST::GIVE_STR", "i32->u64", 3), 4096)) == 4096)
                -- Text with no terminator in its first 4096 bytes is cut there, like a str return.
                local long = vise.native.call("TEST::GIVE_STR", "i32->u64", 3)
                assert(vise.memory.read_string(long) == string.rep("x", 4096))
                assert(not pcall(vise.memory.read, at, 0))
                assert(not pcall(vise.memory.read, at, 4097))
                assert(not pcall(vise.memory.read, at, 1.5))
                assert(not pcall(vise.memory.read, at, "four"))
                assert(not pcall(vise.memory.read, at, "4"))
                assert(not pcall(vise.memory.read, at))
                assert(not pcall(vise.memory.read, {}, 4))
                assert(not pcall(vise.memory.read, "nonsense", 4))
                assert(not pcall(vise.memory.read, -1, 4))
                assert(not pcall(vise.memory.read_string, {}))
                assert(not pcall(vise.memory.read_string))
                assert(not pcall(function() vise.memory.read = nil end))
                vise.log("native_str_ok")
            end)
        )") == VISE_OK);

        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(host.logs.reload_failures == 0 && host.logs.tick_failures == 0);
        CHECK(host.logs.last_info() == "native_str_ok");
        CHECK(natives.texts.size() == 2u && natives.texts[0].empty() &&
              natives.texts[1] == "Hello" && natives.second == 7u);
        host.plugin.stop();
    }
#endif

    // Part 4: UI window color-stack floor isolates window bg and outer style pushes from pop_color.
    {
        struct ColorTraceBridge {
            std::vector<std::string> events;
            int depth = 0;
            int min_depth_seen = 0;

            vise_luau_ui_bridge_v1 table() noexcept
            {
                vise_luau_ui_bridge_v1 b{};
                b.size = sizeof(b);
                b.ctx = this;
                b.begin_window = [](void* ctx, const char* title, float, float, float, float,
                                    uint32_t) -> int {
                    static_cast<ColorTraceBridge*>(ctx)->events.emplace_back(
                        std::string("begin:") + (title ? title : ""));
                    return 1;
                };
                b.end_window = [](void* ctx) {
                    static_cast<ColorTraceBridge*>(ctx)->events.emplace_back("end");
                };
                b.push_color = [](void* ctx, uint32_t target, float, float, float, float) {
                    auto& self = *static_cast<ColorTraceBridge*>(ctx);
                    ++self.depth;
                    self.events.emplace_back("push:" + std::to_string(target));
                };
                b.pop_color = [](void* ctx, int count) {
                    auto& self = *static_cast<ColorTraceBridge*>(ctx);
                    self.depth -= count;
                    self.min_depth_seen = std::min(self.min_depth_seen, self.depth);
                    self.events.emplace_back("pop:" + std::to_string(count));
                };
                return b;
            }
        };

        Host host;
        CHECK(host.start());
        ColorTraceBridge ui;
        const auto bridge = ui.table();
        CHECK(host.set_ui_bridge(&bridge) == VISE_OK);
        CHECK(host.queue(R"(
            vise.ui.on_menu(function()
                vise.ui.push_color("text", 1, 0, 0, 1)
                vise.ui.window("Outer", function()
                    vise.ui.push_color("button", 0, 1, 0, 1)
                    vise.ui.window("Inner", function()
                        vise.ui.pop_color(10)
                    end, { bg = { 0.1, 0.1, 0.1, 0.9 } })
                    vise.ui.pop_color(10)
                end, { bg = { 0.2, 0.2, 0.2, 0.9 } })
                vise.ui.pop_color(1)
            end)
        )") == VISE_OK);

        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(host.dispatch_ui(1) == VISE_OK);
        CHECK(host.logs.reload_failures == 0 && host.logs.ui_failures == 0);
        CHECK(ui.depth == 0 && ui.min_depth_seen == 0);
        const std::vector<std::string> expected{
            "push:1",      // outer text
            "push:0",      // Outer bg
            "begin:Outer",
            "push:2",      // Outer button
            "push:0",      // Inner bg
            "begin:Inner",
            "end",         // Inner pop_color(10) clamped to 0
            "pop:1",       // Inner bg popped after end_window
            "pop:1",       // Outer pop_color(10) clamped to 1 (button only)
            "end",
            "pop:1",       // Outer bg popped after end_window
            "pop:1",       // outer text
        };
        CHECK(ui.events == expected);
        host.plugin.stop();
    }

    // Part 5: DirectoryWatch isolates oversized .luau files without halting valid sibling scripts.
    {
        TempDir dir("watch-fault-isolation");
        CHECK(!dir.path.empty());
        CHECK(dir.write("good.luau", R"(
            vise.on_tick(function()
                vise.log("good_v1")
            end)
        )"));
        CHECK(dir.write("huge.luau", std::string(VISE_LUAU_MAX_SOURCE_BYTES + 1, 'x')));

        Host host;
        CHECK(host.start());
        CHECK(host.watch(dir.path) == VISE_OK);

        CHECK(host.core.dispatch(0.0) == VISE_OK);
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.logs.reload_failures == 0 && host.logs.tick_failures == 0);
        CHECK(host.logs.last_info() == "good_v1");

        // The skipped file is named once, with the limit and what to do about it.
        CHECK(host.logs.warns.size() == 1u);
        CHECK(host.logs.warns[0] ==
              "Luau script not loaded: huge.luau is over the 262144-byte source limit "
              "(raise max_source_bytes in vise.ini or move code into require() modules)");

        // Hot-reloading good.luau still works while huge.luau remains oversized.
        CHECK(dir.write("good.luau", R"(
            vise.on_tick(function()
                vise.log("good_v2")
            end)
        )"));
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.logs.reload_failures == 0 && host.logs.tick_failures == 0);
        CHECK(host.logs.last_info() == "good_v2");
        CHECK(host.logs.warns.size() == 1u); // still oversized: not reported again

        // Fixing huge.luau to a valid size loads it alongside good.luau.
        CHECK(dir.write("huge.luau", R"(
            vise.on_tick(function()
                vise.log("huge_fixed")
            end)
        )"));
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.logs.reload_failures == 0 && host.logs.tick_failures == 0);
        CHECK(host.logs.last_info() == "huge_fixed");
        CHECK(host.logs.warns.size() == 1u);

        // A running script that grows past the limit keeps its last working version, like a
        // script with a syntax error does, and the warning says so.
        CHECK(dir.write("huge.luau", std::string(VISE_LUAU_MAX_SOURCE_BYTES + 1, 'x')));
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.logs.reload_failures == 0 && host.logs.tick_failures == 0);
        CHECK(host.logs.last_info() == "huge_fixed");
        CHECK(host.logs.warns.size() == 2u);
        CHECK(host.logs.warns[1] ==
              "Luau script not reloaded: huge.luau is over the 262144-byte source limit; "
              "its last working version keeps running "
              "(raise max_source_bytes in vise.ini or move code into require() modules)");
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.logs.last_info() == "huge_fixed");
        CHECK(host.logs.warns.size() == 2u);

        // Back under the limit with new code: it reloads as usual.
        CHECK(dir.write("huge.luau", R"(
            vise.on_tick(function()
                vise.log("huge_v3")
            end)
        )"));
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.logs.reload_failures == 0 && host.logs.tick_failures == 0);
        CHECK(host.logs.last_info() == "huge_v3");

        // Deleting an oversized file retires the version that was kept for it.
        CHECK(dir.write("huge.luau", std::string(VISE_LUAU_MAX_SOURCE_BYTES + 1, 'x')));
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.logs.last_info() == "huge_v3");
        CHECK(host.logs.warns.size() == 3u);
        CHECK(std::filesystem::remove(dir.path / "huge.luau"));
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.logs.last_info() == "good_v2");
        CHECK(host.logs.warns.size() == 3u);
        host.plugin.stop();
    }

    // Part 6: a kept oversized script never pushes the folder past max_scripts. When a new
    // script needs its slot, the kept version is retired, and the warning says that instead.
    {
        TempDir dir("watch-oversized-cap");
        CHECK(!dir.path.empty());
        CHECK(dir.write("vise.ini", "[vise]\nmax_scripts = 2\nmax_source_bytes = 4096\n"));
        CHECK(dir.write("a.luau", R"(
            vise.on_tick(function()
                vise.log("a")
            end)
        )"));
        CHECK(dir.write("b.luau", R"(
            vise.on_tick(function()
                vise.log("b")
            end)
        )"));

        Host host;
        CHECK(host.start());
        CHECK(host.watch(dir.path) == VISE_OK);
        CHECK(host.core.dispatch(0.0) == VISE_OK);
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.logs.last_info() == "b");
        CHECK(host.logs.warns.empty());

        CHECK(dir.write("b.luau", std::string(4097u, 'x')));
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.logs.last_info() == "b");
        CHECK(host.logs.warns.size() == 1u);
        CHECK(host.logs.warns[0].starts_with("Luau script not reloaded: b.luau is over the 4096-byte"));

        CHECK(dir.write("c.luau", R"(
            vise.on_tick(function()
                vise.log("c")
            end)
        )"));
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.logs.reload_failures == 0 && host.logs.tick_failures == 0);
        CHECK(host.logs.last_info() == "c");
        CHECK(host.logs.infos[host.logs.infos.size() - 2] == "a");
        CHECK(host.logs.warns.size() == 2u);
        CHECK(host.logs.warns[1] ==
              "Luau script unloaded: b.luau is over the 4096-byte source limit and the folder "
              "is at its max_scripts limit "
              "(raise max_source_bytes in vise.ini or move code into require() modules)");
        host.plugin.stop();
    }

    // Part 7: the default limit has room for a script and a require() module well over
    // 64 KiB. The limit counts bytes on disk, and a module a little under 64 KiB with LF
    // line ends is over 64 KiB once a checkout writes CR LF ones.
    {
        TempDir dir("watch-default-limit");
        CHECK(!dir.path.empty());
        std::error_code ec;
        CHECK(std::filesystem::create_directories(dir.path / "lib", ec) && !ec);
        const std::string padding = "--" + std::string(100000u, 'x') + "\n";
        CHECK(dir.write("lib/big_module.luau", padding + "return { words = 'module' }\n"));
        CHECK(dir.write("big.luau", padding + R"(
            local module = require("big_module")
            vise.on_tick(function()
                vise.log("big " .. module.words)
            end)
        )"));

        Host host;
        CHECK(host.start());
        CHECK(host.watch(dir.path) == VISE_OK);
        CHECK(host.core.dispatch(0.0) == VISE_OK);
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.logs.reload_failures == 0 && host.logs.tick_failures == 0);
        CHECK(host.logs.warns.empty());
        CHECK(host.logs.last_info() == "big module");
        host.plugin.stop();
    }

    // A script with ~3.8 MB alive that makes ~200 KB of garbage a tick: Luau's
    // own GC goal (200 %) lets its heap pass the 8 MiB budget before it
    // collects; the host's lower goal and full collection near the budget keep
    // every allocation within it.
    {
        Host host;
        CHECK(host.start());
        CHECK(host.queue(R"(
            local base = string.rep("x", 1000)
            local keep = table.create(3800)
            for i = 1, 3800 do
                keep[i] = base .. i
            end
            local n, most = 0, 0
            vise.on_tick(function()
                n += 1
                local junk
                for j = 1, 200 do
                    junk = base .. n .. ":" .. j
                end
                most = math.max(most, gcinfo())
                if n == 600 then
                    assert(#keep == 3800 and #junk > 1000)
                    vise.log("heap_room_ok")
                end
            end)
        )") == VISE_OK);
        for (int i = 0; i < 600; ++i)
            CHECK(host.core.dispatch(1.0 / 60.0) == VISE_OK);
        CHECK(host.logs.reload_failures == 0u && host.logs.tick_failures == 0u);
        CHECK(host.logs.last_info() == "heap_room_ok");
        host.plugin.stop();
    }

    return true;
}

bool timers_and_hashes()
{
    // Part 1: Built-in GTA VI 1.0.2.1 hashers (joaat, joaat_lit, mm3_64) + lossless u64 native pass-through.
    {
        uint64_t received_model_hash = 0;
        auto mock_request_model = [](void* u, vise::core::NativeCallContext& ctx) noexcept -> vise_status_t {
            *static_cast<uint64_t*>(u) = ctx.arg_u64(0u);
            return VISE_OK;
        };

        vise::core::NativeRegistry reg;
        CHECK(reg.register_native(0x963D27A58DF860ACULL, mock_request_model,
                                  &received_model_hash, "STREAMING::REQUEST_MODEL") == VISE_OK);

        Host host;
        host.core.set_native_registry(&reg);
        CHECK(host.start());
        CHECK(host.queue(R"(
            -- Read-only protection on hashers and timer table.
            assert(not pcall(function() vise.joaat = nil end))
            assert(not pcall(function() vise.joaat_lit = nil end))
            assert(not pcall(function() vise.mm3_64 = nil end))
            assert(not pcall(function() vise.timer = nil end))
            assert(not pcall(function() vise.timer.after = nil end))
            assert(not pcall(function() vise.timer.every = nil end))
            assert(not pcall(function() vise.timer.cancel = nil end))
            assert(not pcall(function() vise.timer.clear = nil end))

            -- Exact GTA VI 1.0.2.1 JOAAT32 vectors (case-insensitive).
            assert(vise.joaat("player_jason") == 0x072B3FF4)
            assert(vise.joaat("PLAYER_JASON") == 0x072B3FF4)
            assert(vise.joaat("player_lucia") == 0xD058819F)
            assert(vise.joaat("OFF") == 0x077E9145)
            assert(vise.joaat("off") == 0x077E9145)
            assert(vise.joaat("Prop_Am_CS_Construction_Lift_01a_Anim") == 0x72976AD4)

            -- Case-sensitive literal JOAAT32 vectors (parEnumData keys).
            assert(vise.joaat_lit("OFF") == 0x7578647F)
            assert(vise.joaat_lit("off") == 0x077E9145)
            assert(vise.joaat_lit("OFF") ~= vise.joaat("OFF"))
            assert(vise.joaat_lit("Prop_Am_CS_Construction_Lift_01a_Anim") == 0x2DBB7F79)

            -- Exact GTA VI 1.0.2.1 MurmurHash3-x64-128 low 64-bit vectors (seed = 0).
            assert(vise.mm3_64("adder") == "0xB2106F480E0DA5D6")
            assert(vise.mm3_64("ADDER") == "0xB2106F480E0DA5D6")
            assert(vise.mm3_64("bati") == "0x8508310C28DED61C")
            assert(vise.mm3_64("Prop_Am_CS_Construction_Lift_01a_Anim") == "0x2C99CD370F6D3C78")
            assert(vise.mm3_64("prop_am_cs_construction_lift_01a_anim") == "0x2C99CD370F6D3C78")
            assert(vise.mm3_64("a\\b") == vise.mm3_64("a/b"))
            assert(vise.mm3_64("") == "0x0000000000000000")

            -- Argument type validation.
            assert(not pcall(vise.joaat, nil))
            assert(not pcall(vise.joaat_lit, {}))
            assert(not pcall(vise.mm3_64, true))

            -- Verify timer callbacks can invoke natives with exact 64-bit mm3_64 hex string!
            vise.timer.after(10, function()
                local h = vise.mm3_64("Prop_Am_CS_Construction_Lift_01a_Anim")
                vise.native.call("STREAMING::REQUEST_MODEL", "u64->", h)
                vise.log("hash_native_ok:" .. h)
            end)
        )") == VISE_OK);

        CHECK(host.core.dispatch(0.015) == VISE_OK);
        CHECK(host.logs.reload_failures == 0 && host.logs.tick_failures == 0 &&
              host.logs.timer_failures == 0);
        CHECK(received_model_hash == 0x2C99CD370F6D3C78ULL);
        CHECK(host.logs.last_info() == "hash_native_ok:0x2C99CD370F6D3C78");
        host.plugin.stop();
        host.core.set_native_registry(nullptr);
    }

    // Part 2: Timer semantics: after (one-shot), every (recurring + min 1ms clamp), cancel, clear,
    //         invalid args, and error containment without breaking sibling timers.
    {
        Host host;
        CHECK(host.start());
        CHECK(host.queue(R"(
            -- Argument validation.
            assert(not pcall(vise.timer.after, -1, function() end))
            assert(not pcall(vise.timer.after, 0 / 0, function() end))
            assert(not pcall(vise.timer.after, 10, "not_fn"))
            assert(not pcall(vise.timer.every, -5, function() end))
            assert(not pcall(vise.timer.every, math.huge, function() end))
            assert(not pcall(vise.timer.every, 10, nil))
            assert(vise.timer.cancel(0) == false)
            assert(vise.timer.cancel(-1) == false)
            assert(vise.timer.cancel(99999) == false)
            assert(vise.timer.cancel(1.5) == false)

            local once_hits = 0
            local once_id = vise.timer.after(50, function()
                once_hits += 1
                vise.log("once:" .. tostring(once_hits))
            end)
            assert(type(once_id) == "number" and once_id >= 1 and math.floor(once_id) == once_id)

            local every_hits = 0
            local every_id = 0
            every_id = vise.timer.every(30, function()
                every_hits += 1
                vise.log("every:" .. tostring(every_hits))
                if every_hits == 3 then
                    assert(vise.timer.cancel(every_id) == true)
                    assert(vise.timer.cancel(every_id) == false)
                end
            end)
            assert(every_id > once_id)

            -- Min 1ms clamp check: every(0, ...) must clamp to 1ms.
            local clamped_hits = 0
            local clamped_id = 0
            clamped_id = vise.timer.every(0, function()
                clamped_hits += 1
                if clamped_hits == 2 then
                    assert(vise.timer.cancel(clamped_id) == true)
                end
            end)

            -- Faulting timer callback must NOT break sibling timers!
            local sibling_ran = false
            vise.timer.after(20, function()
                error("intentional timer boom")
            end)
            vise.timer.after(20, function()
                sibling_ran = true
                vise.log("sibling_survived")
            end)

            -- Faulting recurring timer is auto-cleaned after faulting once.
            vise.timer.every(20, function()
                error("recurring boom")
            end)

            local tick_n = 0
            vise.on_tick(function()
                tick_n += 1
                if tick_n == 1 then
                    -- dt=0.0005s (0.5ms): clamped 1ms timer must NOT have fired yet!
                    assert(clamped_hits == 0)
                    assert(once_hits == 0)
                    assert(every_hits == 0)
                    assert(vise.stats().active_timers == 6)
                elseif tick_n == 2 then
                    -- total 1.0ms: clamped 1ms timer fired once!
                    assert(clamped_hits == 1)
                elseif tick_n == 3 then
                    -- total 21ms: faulting timers ran & errored, sibling survived, clamped hit 2 & cancelled.
                    assert(sibling_ran == true)
                    assert(clamped_hits == 2)
                    assert(once_hits == 0)
                    assert(every_hits == 0)
                    assert(vise.stats().active_timers == 2) -- only once_id & every_id remain
                elseif tick_n == 7 then
                    -- After total >= 120ms: once fired once, every fired 3 times and self-cancelled.
                    assert(once_hits == 1)
                    assert(every_hits == 3)
                    assert(vise.stats().active_timers == 0)

                    -- Verify clear() cancels all remaining script-owned timers and returns exact count.
                    local c1 = vise.timer.after(1000, function() vise.log("NEVER_C1") end)
                    local c2 = vise.timer.every(500, function() vise.log("NEVER_C2") end)
                    assert(c1 > 0 and c2 > c1)
                    assert(vise.stats().active_timers == 2)
                    assert(vise.timer.clear() == 2)
                    assert(vise.timer.clear() == 0)
                    assert(vise.stats().active_timers == 0)
                    vise.log("timers_core_ok")
                end
            end)
        )") == VISE_OK);

        CHECK(host.core.dispatch(0.0005) == VISE_OK); // tick 1: 0.5ms
        CHECK(host.core.dispatch(0.0005) == VISE_OK); // tick 2: 1.0ms
        CHECK(host.core.dispatch(0.020) == VISE_OK);  // tick 3: 21ms (20ms timers fire)
        CHECK(host.core.dispatch(0.030) == VISE_OK);  // tick 4: 51ms (once@50 + every#1@30)
        CHECK(host.core.dispatch(0.030) == VISE_OK);  // tick 5: 81ms (every#2@60)
        CHECK(host.core.dispatch(0.030) == VISE_OK);  // tick 6: 111ms (every#3@90 -> self-cancel)
        CHECK(host.core.dispatch(0.050) == VISE_OK);  // tick 7: verify counts & clear()
        CHECK(host.core.dispatch(1.500) == VISE_OK);  // tick 8: cleared timers never fire

        CHECK(host.logs.reload_failures == 0 && host.logs.tick_failures == 0);
        CHECK(host.logs.timer_failures == 2u); // one-shot boom + recurring boom (auto-cleaned!)
        CHECK(host.logs.last_info() == "timers_core_ok");
        for (const auto& line : host.logs.infos) {
            CHECK(line != "NEVER_C1" && line != "NEVER_C2");
        }
        host.plugin.stop();
    }

    // Part 3: Multi-script isolation + reload / rejected-reload / unload auto-cleanup (`active_timers == 0`).
    {
        TempDir dir("timers-watch");
        CHECK(!dir.path.empty());

        CHECK(dir.write("worker.luau", R"(
            vise.timer.every(100, function()
                vise.log("worker_v1")
            end)
            vise.timer.after(5000, function()
                vise.log("worker_v1_late")
            end)
        )"));

        CHECK(dir.write("peer.luau", R"(
            vise.timer.every(100, function()
                vise.log("peer_alive")
            end)
        )"));

        CHECK(dir.write("z_observer.luau", R"(
            vise.on_tick(function()
                vise.log("active_timers:" .. tostring(math.floor(vise.stats().active_timers)))
            end)
        )"));

        Host host;
        CHECK(host.start());
        CHECK(host.watch(dir.path) == VISE_OK);

        // Two polls at 0.25s load all 3 scripts (worker has 2 timers, peer has 1 => 3 total).
        CHECK(host.core.dispatch(0.0) == VISE_OK);
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.logs.reload_failures == 0 && host.logs.tick_failures == 0 &&
              host.logs.timer_failures == 0);
        CHECK(host.logs.last_info() == "active_timers:3");

        // Hot-reload worker.luau with only 1 timer -> old 2 timers MUST be cleaned up, total = 2!
        CHECK(dir.write("worker.luau", R"(
            -- Clear inside worker must only clear worker's own timers, never peer's!
            local tmp = vise.timer.after(1000, function() end)
            assert(tmp >= 1)
            assert(vise.timer.clear() == 1)

            vise.timer.every(100, function()
                vise.log("worker_v2")
            end)
        )"));
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.logs.reload_failures == 0 && host.logs.timer_failures == 0);
        CHECK(host.logs.last_info() == "active_timers:2");

        // Next tick: worker_v2 and peer_alive fire; worker_v1 MUST NOT fire again!
        const std::size_t before_v2_tick = host.logs.infos.size();
        CHECK(host.core.dispatch(0.15) == VISE_OK);
        bool saw_v2 = false;
        bool saw_peer = false;
        for (std::size_t i = before_v2_tick; i < host.logs.infos.size(); ++i) {
            CHECK(host.logs.infos[i] != "worker_v1");
            if (host.logs.infos[i] == "worker_v2")
                saw_v2 = true;
            if (host.logs.infos[i] == "peer_alive")
                saw_peer = true;
        }
        CHECK(saw_v2 && saw_peer);

        // Rejected reload of worker.luau: schedules a timer then faults -> MUST NOT leak timer!
        CHECK(dir.write("worker.luau", R"(
            vise.timer.every(10, function()
                vise.log("LEAKED_TIMER")
            end)
            error("broken candidate reload")
        )"));
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.logs.reload_failures == 1u);
        CHECK(host.logs.last_info() == "active_timers:2");
        for (const auto& line : host.logs.infos) {
            CHECK(line != "LEAKED_TIMER");
        }

        // Delete both worker.luau and peer.luau -> all timers auto-cleaned (`active_timers == 0`)!
        CHECK(std::filesystem::remove(dir.path / "worker.luau"));
        CHECK(std::filesystem::remove(dir.path / "peer.luau"));
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.logs.last_info() == "active_timers:0");

        const std::size_t after_unload = host.logs.infos.size();
        CHECK(host.core.dispatch(0.50) == VISE_OK);
        CHECK(host.logs.infos.size() == after_unload + 1u);
        CHECK(host.logs.last_info() == "active_timers:0");
        host.plugin.stop();
    }

    return true;
}

bool gameui_choices()
{
    const auto lib = std::filesystem::path(luau_examples_dir).parent_path() / "lib";
    TempDir dir("gameui-choices");
    CHECK(!dir.path.empty());
    CHECK(std::filesystem::create_directories(dir.path / "lib"));
    for (const char* name : {"game_ui", "game_ui_native", "prompt_helpers", "list_menu_helpers"}) {
        const auto path = std::string(name) + ".luau";
        CHECK(std::filesystem::copy_file(lib / path, dir.path / "lib" / path));
    }
    struct State {
        uint32_t posted = 0;
        unsigned polls = 0;
        std::vector<uint32_t> cancelled;
    } state;
    vise_gameui_api_v1 bridge{};
    bridge.size = sizeof(bridge);
    bridge.version = VISE_GAMEUI_API_VERSION;
    bridge.available = 1u;
    bridge.ctx = &state;
    bridge.notice_show = [](void* ctx, int32_t kind, const char*, const char*, uint64_t, float,
                            const char* const* answers, uint32_t count, uint32_t* id) -> vise_status_t {
        if ((kind != VISE_GAMEUI_NOTICE_CHOICE && kind != 7) || count != 4u ||
            std::string_view(answers[3]) != "Last")
            return VISE_ERR_INVALID_ARG;
        *id = ++static_cast<State*>(ctx)->posted;
        return VISE_OK;
    };
    bridge.hud_show = bridge.notice_show;
    bridge.hud_poll = [](void* ctx, uint32_t id, int32_t* answer) -> vise_status_t {
        auto& calls = static_cast<State*>(ctx)->polls;
        ++calls;
        if (id == 1u && calls == 1u)
            return VISE_ERR_UNAVAILABLE;
        *answer = id <= 2u ? 4 : 0;
        return VISE_OK;
    };
    bridge.notice_cancel = [](void* ctx, uint32_t id) -> vise_status_t {
        auto& calls = static_cast<State*>(ctx)->cancelled;
        calls.push_back(id);
        return calls.size() == 1u ? VISE_ERR_UNAVAILABLE : VISE_OK;
    };
    CHECK(dir.write("choices.luau", R"(
        local UI = require("game_ui")
        local rows = {"First", "Second", "Third", {text = "Last"}}
        local delivered, step = 0, 0
        local function answer(index, id)
            delivered += 1
            assert(index == 4 and id == delivered)
            vise.log("answer " .. id)
        end
        vise.on_tick(function()
            step += 1
            if step == 1 then
                assert(not UI.notice("choice", "Invalid", "", {answers = rows, on_answer = 42}))
                assert(not UI.hud.show("choice", "Invalid", "", {on_answer = answer}))
                assert(UI.notice("choice", "Pick", "", {answers = rows, on_answer = answer}) == 1)
            elseif step == 4 then
                assert(delivered == 1)
                assert(UI.hud.show("choice", "HUD", "", {answers = rows, on_answer = answer}) == 2)
            elseif step == 5 then
                assert(delivered == 2)
                assert(UI.notice("choice", "Timeout", "", {
                    answers = rows, seconds = 0.1, on_answer = answer,
                }) == 3)
            elseif step == 7 then
                assert(UI.notice("choice", "Manual", "", {answers = rows}) == 4)
                assert(UI.hud.clear(4))
                assert(UI.notice("choice", "Unload", "", {answers = rows, on_answer = answer}) == 5)
            end
            UI.update()
        end)
    )"));
    Host host;
    CHECK(host.start() && host.set_gameui_bridge);
    CHECK(host.set_gameui_bridge(&bridge) == VISE_OK);
    CHECK(host.watch(dir.path) == VISE_OK);
    for (int tick = 0; tick < 8; ++tick)
        CHECK(host.core.dispatch(0.25) == VISE_OK);
    CHECK(host.logs.tick_failures == 0 && host.logs.reload_failures == 0);
    CHECK(host.logs.last_info() == "answer 2");
    CHECK(state.cancelled == std::vector<uint32_t>({1u, 1u, 2u, 3u, 4u}));
    CHECK(state.polls == 5u);
    CHECK(std::filesystem::remove(dir.path / "choices.luau"));
    CHECK(host.core.dispatch(0.25) == VISE_OK && host.core.dispatch(0.25) == VISE_OK);
    CHECK(state.cancelled == std::vector<uint32_t>({1u, 1u, 2u, 3u, 4u, 5u}));
    CHECK(host.logs.unload_failures == 0);
    host.plugin.stop();
    return true;
}

bool has_info(const Logs& logs, std::string_view line)
{
    return std::find(logs.infos.begin(), logs.infos.end(), line) != logs.infos.end();
}

bool gameui_demo()
{
    const auto examples = std::filesystem::path(luau_examples_dir);
    TempDir dir("gameui-demo");
    CHECK(!dir.path.empty());
    CHECK(std::filesystem::create_directories(dir.path / "lib"));
    for (const char* name : {"game_ui", "game_ui_native", "game_ui_sprites", "prompt_helpers",
                             "list_menu_helpers"}) {
        const auto path = std::string(name) + ".luau";
        CHECK(std::filesystem::copy_file(examples.parent_path() / "lib" / path, dir.path / "lib" / path));
    }
    CHECK(std::filesystem::copy_file(examples / "game_ui_demo.luau", dir.path / "demo.luau"));
    // Drive the real demo's menu callbacks without a live overlay or mailbox.
    CHECK(dir.write("lib/menu_bridge.luau", R"(
        local actions = {}
        local menu = {}
        function menu:add_menu() return self end
        function menu:add_action(id, _, _, fn) actions[id] = fn end
        function menu:sync() end
        local tick = 0
        function menu:poll()
            tick += 1
            if tick == 3 then actions.group() end
            if tick == 5 then actions.radio_add() end
        end
        return {new = function() return menu end}
    )"));
    struct State {
        unsigned radio = 0;
        unsigned pause = 0;
        unsigned apps = 0;
        unsigned groups = 0;
        unsigned polls = 0;
    } state;
    vise_gameui_api_v1 bridge{};
    bridge.size = sizeof(bridge);
    bridge.version = VISE_GAMEUI_API_VERSION;
    bridge.available = 1u;
    bridge.ctx = &state;
    bridge.radio_station_add = [](void* ctx, const char*, uint64_t, uint32_t*) -> vise_status_t {
        ++static_cast<State*>(ctx)->radio;
        return VISE_ERR_UNAVAILABLE;
    };
    bridge.pause_row_add = [](void* ctx, const char*, uint32_t*) -> vise_status_t {
        ++static_cast<State*>(ctx)->pause;
        return VISE_ERR_UNAVAILABLE;
    };
    bridge.phone_app_add = [](void* ctx, const char*, const char*, uint64_t, uint32_t*) -> vise_status_t {
        ++static_cast<State*>(ctx)->apps;
        return VISE_ERR_UNAVAILABLE;
    };
    bridge.group_show = [](void* ctx, const char*, const char* const* labels, uint32_t count,
                           uint32_t* id) -> vise_status_t {
        if (count != 2u || std::string_view(labels[1]) != "Leave")
            return VISE_ERR_INVALID_ARG;
        *id = ++static_cast<State*>(ctx)->groups;
        return VISE_OK;
    };
    bridge.group_poll = [](void* ctx, uint32_t, int32_t* slot) -> vise_status_t {
        ++static_cast<State*>(ctx)->polls;
        *slot = 2;
        return VISE_OK;
    };
    Host host;
    CHECK(host.start() && host.set_gameui_bridge);
    CHECK(host.set_gameui_bridge(&bridge) == VISE_OK);
    CHECK(host.watch(dir.path) == VISE_OK);
    for (int tick = 0; tick < 3; ++tick)
        CHECK(host.core.dispatch(0.25) == VISE_OK);
    CHECK(host.logs.reload_failures == 0 && host.logs.tick_failures == 0);
    CHECK(state.radio == 0u && state.pause == 0u && state.apps == 0u);
    for (int tick = 0; tick < 5; ++tick)
        CHECK(host.core.dispatch(0.25) == VISE_OK);
    CHECK(host.logs.tick_failures == 0 && state.groups == 1u && state.polls == 1u);
    CHECK(has_info(host.logs, "game_ui_demo: group leave        PASS"));
    CHECK(state.radio == 1u);
    host.plugin.stop();
    return true;
}

bool gameui_ownership()
{
    TempDir dir("gameui-ownership");
    CHECK(!dir.path.empty());
    struct State {
        uint32_t groups = 0;
        uint64_t pages = 0;
        unsigned polls = 0;
        uint32_t prompts = 0;
        std::vector<uint32_t> hidden;
        std::vector<uint32_t> closed_groups;
        std::vector<uint64_t> closed_pages;
    } state;
    vise_gameui_api_v1 bridge{};
    bridge.size = sizeof(bridge);
    bridge.version = VISE_GAMEUI_API_VERSION;
    bridge.available = 1u;
    bridge.ctx = &state;
    bridge.prompt_show = [](void* ctx, const char*, uint32_t* id) -> vise_status_t {
        *id = ++static_cast<State*>(ctx)->prompts;
        return VISE_OK;
    };
    bridge.pause_row_add = bridge.prompt_show;
    bridge.prompt_pressed = [](void*, uint32_t, int32_t* pressed) -> vise_status_t {
        *pressed = 1;
        return VISE_OK;
    };
    bridge.prompt_hide = [](void* ctx, uint32_t id) -> vise_status_t {
        static_cast<State*>(ctx)->hidden.push_back(id);
        return VISE_OK;
    };
    bridge.pause_row_remove = bridge.prompt_hide;
    bridge.group_show = [](void* ctx, const char*, const char* const*, uint32_t,
                           uint32_t* id) -> vise_status_t {
        *id = ++static_cast<State*>(ctx)->groups;
        return VISE_OK;
    };
    bridge.group_poll = [](void* ctx, uint32_t, int32_t* slot) -> vise_status_t {
        *slot = ++static_cast<State*>(ctx)->polls == 1u ? 0 : 1;
        return VISE_OK;
    };
    bridge.group_close = [](void* ctx, uint32_t id) -> vise_status_t {
        static_cast<State*>(ctx)->closed_groups.push_back(id);
        return VISE_OK;
    };
    bridge.page_show = [](void* ctx, const char*, const char*, const char* const*, uint32_t,
                          uint32_t, uint32_t, uint64_t* handle) -> vise_status_t {
        *handle = ++static_cast<State*>(ctx)->pages;
        return VISE_OK;
    };
    bridge.page_close = [](void* ctx, uint64_t handle) -> vise_status_t {
        static_cast<State*>(ctx)->closed_pages.push_back(handle);
        return VISE_OK;
    };
    bridge.page_poll = [](void*, uint64_t, int32_t* slot) -> vise_status_t {
        *slot = 1;
        return VISE_OK;
    };
    bridge.page_update = [](void*, uint64_t, const char*, const char*) -> vise_status_t {
        return VISE_OK;
    };
    bridge.page_update_buttons = [](void*, uint64_t, const char*, const char*, const char* const* labels,
                                    uint32_t count) -> vise_status_t {
        return count == 2u && std::string_view(labels[1]) == "Cancel" ? VISE_OK : VISE_ERR_INVALID_ARG;
    };
    CHECK(dir.write("owner.luau", R"(
        local g = vise.gameui
        local prompt = assert(g.prompt("Owner"))
        assert(g.prompt_pressed(prompt))
        assert(g.pause.row_add("Owner") == 2)
        local first = assert(g.group("First", {"OK"}))
        assert(g.group_poll(first) == 0 and g.group_poll(first) == 1)
        assert(not g.group_close(first))
        local second = assert(g.group("Second", {"OK"}))
        assert(not g.group_close(second + 0.5))
        local page = assert(g.page("Owner", "", {"OK"}))
        assert(g.page_poll(page) == 1 and g.page_update(page, "", "New"))
        assert(g.page_update(page, nil, "Again", {"Next", "Cancel"}))
        assert(not g.page_update(page, nil, "Again", {}))
        vise.log("owner ready")
    )"));
    Host host;
    CHECK(host.start() && host.set_gameui_bridge);
    CHECK(host.set_gameui_bridge(&bridge) == VISE_OK);
    CHECK(host.watch(dir.path) == VISE_OK);
    const auto refresh = [&] {
        return host.core.dispatch(0.25) == VISE_OK && host.core.dispatch(0.25) == VISE_OK;
    };
    CHECK(refresh() && has_info(host.logs, "owner ready"));
    CHECK(dir.write("other.luau", R"(
        local g = vise.gameui
        assert(not g.prompt_pressed(1) and not g.prompt_hide(1))
        assert(not g.pause.row_remove(2))
        assert(g.prompt("Other") == 3 and g.pause.row_add("Other") == 4)
        assert(not g.group_poll(2) and not g.group_close(2))
        assert(not g.page_poll("0x1") and not g.page_update("0x1", "", "Wrong"))
        assert(not g.page_close("0x1"))
        assert(g.group("Other", {"OK"}))
        assert(g.page("Other", "", {"OK"}))
        error("abort after opening both")
    )"));
    CHECK(refresh() && host.logs.reload_failures == 1 && state.polls == 2u);
    CHECK((state.hidden == std::vector<uint32_t>{3u, 4u}));
    CHECK(state.closed_groups == std::vector<uint32_t>{3u});
    CHECK(state.closed_pages == std::vector<uint64_t>{2u});
    CHECK(host.set_gameui_bridge(nullptr) == VISE_OK);
    CHECK((state.hidden == std::vector<uint32_t>{3u, 4u, 1u, 2u}));
    CHECK((state.closed_groups == std::vector<uint32_t>{3u, 2u}));
    CHECK((state.closed_pages == std::vector<uint64_t>{2u, 1u}));
    CHECK(host.set_gameui_bridge(&bridge) == VISE_OK);
    CHECK(dir.write("owner.luau", R"(
        local g = vise.gameui
        local id = assert(g.prompt("New"))
        assert(not g.prompt_hide(id + 0.5))
        assert(g.prompt_hide(id) and not g.prompt_hide(id))
        assert(g.group("Replacement", {"OK"}))
        assert(g.page("Replacement", "", {"OK"}))
    )"));
    CHECK(refresh() && host.logs.reload_failures == 1);
    CHECK(dir.write("owner.luau", "vise.log('done')"));
    CHECK(refresh() && has_info(host.logs, "done"));
    host.plugin.stop();
    CHECK((state.hidden == std::vector<uint32_t>{3u, 4u, 1u, 2u, 5u}));
    CHECK((state.closed_groups == std::vector<uint32_t>{3u, 2u, 4u}));
    CHECK((state.closed_pages == std::vector<uint64_t>{2u, 1u, 3u}));
    return true;
}

bool gameui_pages()
{
    const auto lib = std::filesystem::path(luau_examples_dir).parent_path() / "lib";
    TempDir dir("gameui-pages");
    CHECK(!dir.path.empty());
    CHECK(std::filesystem::create_directories(dir.path / "lib"));
    for (const char* name : {"game_ui", "game_ui_native", "prompt_helpers", "list_menu_helpers"}) {
        const auto path = std::string(name) + ".luau";
        CHECK(std::filesystem::copy_file(lib / path, dir.path / "lib" / path));
    }
    struct State {
        unsigned shown = 0;
        unsigned closed = 0;
    } state;
    constexpr uint64_t page = 0xFEED000000000001ULL;
    vise_gameui_api_v1 bridge{};
    bridge.size = sizeof(bridge);
    bridge.version = VISE_GAMEUI_API_VERSION;
    bridge.available = 1u;
    bridge.ctx = &state;
    bridge.page_show = [](void* ctx, const char*, const char*, const char* const* labels,
                          uint32_t count, uint32_t priority, uint32_t background,
                          uint64_t* handle) -> vise_status_t {
        ++static_cast<State*>(ctx)->shown;
        if (count != 5u || std::string_view(labels[4]) != "Fifth" || priority != 255u ||
            background != 6u)
            return VISE_ERR_INVALID_ARG;
        *handle = page;
        return VISE_OK;
    };
    bridge.page_poll = [](void*, uint64_t handle, int32_t* slot) -> vise_status_t {
        if (handle != page)
            return VISE_ERR_NOT_FOUND;
        *slot = 5;
        return VISE_OK;
    };
    bridge.page_close = [](void* ctx, uint64_t handle) -> vise_status_t {
        if (handle != page)
            return VISE_ERR_NOT_FOUND;
        ++static_cast<State*>(ctx)->closed;
        return VISE_OK;
    };
    CHECK(dir.write("pages.luau", R"(
        local UI = require("game_ui")
        local buttons = {"A", "B", "X", "Y", "Fifth"}
        local presses = 0
        local first = true
        vise.on_tick(function()
            if first then
                first = false
                local id, reason = UI.page({
                    title = "Choose", body = "One", buttons = buttons, priority = 255,
                    background = 6, on_button = function(slot) presses += slot end,
                })
                assert(id, tostring(reason))
                assert(not vise.gameui.page("Bad", "", {"a","b","c","d","e","f"}))
                assert(not vise.gameui.page("Bad", "", buttons, -1, 6))
                assert(not vise.gameui.page("Bad", "", buttons, 255, 7))
                assert(not vise.gameui.page("Bad", "", buttons, 1.5, 6))
            end
            UI.update()
            assert(presses == 5)
            vise.log("fifth button ok")
        end)
    )"));
    Host host;
    CHECK(host.start() && host.set_gameui_bridge);
    CHECK(host.set_gameui_bridge(&bridge) == VISE_OK);
    CHECK(host.watch(dir.path) == VISE_OK);
    for (int tick = 0; tick < 4; ++tick)
        CHECK(host.core.dispatch(0.25) == VISE_OK);
    CHECK(host.logs.tick_failures == 0 && host.logs.reload_failures == 0);
    CHECK(host.logs.last_info() == "fifth button ok");
    CHECK(state.shown == 1u && state.closed == 1u);
    CHECK(dir.write("pages.luau", R"(
        local g = table.clone(vise.gameui)
        local pages, groups, polls, clicks = 0, 0, 0, 0
        g.page = function() return "123" end
        g.page_poll = function() polls += 1 return 1 end
        g.page_close = function()
            pages += 1
            if pages % 2 == 1 then return false, "unavailable" end
            return true
        end
        g.group = function() return 7 end
        g.group_poll = function() error("closing group polled") end
        g.group_close = function()
            groups += 1
            if groups % 2 == 1 then return false, "unavailable" end
            return true
        end
        local p = assert(require("game_ui_native").provider_from(g))
        local opts = {on_button = function() clicks += 1 end}
        local id = assert(p.page_show(opts))
        local group = assert(p.group({options = {"OK"}}))
        assert(not p.page_close(id))
        assert(not group:remove())
        assert(p.page_close(id))
        assert(group:remove())
        assert(not group:exists())
        p.update()
        assert(polls == 0 and clicks == 0)

        assert(p.page_show(opts))
        p.update()
        assert(polls == 1 and clicks == 1 and pages == 3)
        p.update()
        assert(polls == 1 and clicks == 1 and pages == 4)

        assert(p.page_show(opts))
        assert(p.group({options = {"OK"}}))
        p.close_all()
        p.close_all()
        p.close_all()
        assert(groups == 4 and pages == 6 and clicks == 1)

        -- A selection callback can register its successor. Poll it next tick.
        local picks = 0
        local function open()
            assert(p.group({options = {{text = "Next", on_select = function()
                picks += 1
                if picks == 1 then open() end
            end}}}))
        end
        g.group_poll = function() return 1 end
        open()
        p.update()
        assert(picks == 1)
        p.update()
        assert(picks == 2)
        vise.log("retry cleanup ok")
    )"));
    CHECK(host.core.dispatch(0.25) == VISE_OK && host.core.dispatch(0.25) == VISE_OK);
    CHECK(host.logs.reload_failures == 0 && host.logs.last_info() == "retry cleanup ok");
    CHECK(dir.write("pages.luau", R"(
        local adapter = require("game_ui_native")
        local g = table.clone(vise.gameui)
        local touched = 0
        local function stale() touched += 1 end
        g.group = function() return 7 end
        g.group_poll, g.group_close = stale, stale
        g.page = function() return "123" end
        g.page_poll, g.page_close = stale, stale
        local p = assert(adapter.provider_from(g))
        local handle = assert(p.group({options = {"OK"}}))
        local id = assert(p.page_show({}))
        local before = g.generation()
        vise.on_tick(function()
            if before == g.generation() then
                assert(handle:exists())
                return
            end
            assert(not handle:exists() and not handle:remove())
            local next_provider = assert(adapter.provider_from(g))
            next_provider.update()
            next_provider.close_all()
            assert(touched == 0)
            assert(next_provider.page_show({}) ~= id)
            vise.log("fresh bridge")
        end)
    )"));
    CHECK(host.core.dispatch(0.25) == VISE_OK && host.core.dispatch(0.25) == VISE_OK);
    CHECK(host.logs.reload_failures == 0);
    CHECK(host.set_gameui_bridge(nullptr) == VISE_OK);
    CHECK(host.set_gameui_bridge(&bridge) == VISE_OK);
    CHECK(host.core.dispatch(0.25) == VISE_OK);
    CHECK(host.logs.tick_failures == 0 && host.logs.last_info() == "fresh bridge");
    host.plugin.stop();
    return true;
}

bool gameui_partial_bridge()
{
    vise_gameui_api_v1 bridge{};
    bridge.size = sizeof(bridge);
    bridge.version = VISE_GAMEUI_API_VERSION;
    bridge.available = 1u;
    bridge.ctx = &bridge;
    bridge.status = [](void*, const char** text) -> vise_status_t {
        *text = "active";
        return VISE_OK;
    };
    Host host;
    CHECK(host.start() && host.set_gameui_bridge);
    CHECK(host.set_gameui_bridge(&bridge) == VISE_OK);
    CHECK(host.queue(R"(
        local g = vise.gameui
        assert(g.available() and g.status() == "active")
        local missing = {
            g.notice,
            g.hud,
            g.hud_poll,
            g.cancel,
            g.prompt,
            g.prompt_pressed,
            g.prompt_hide,
            g.group,
            g.group_poll,
            g.group_close,
            g.page,
            g.page_close,
            g.page_update,
            g.page_poll,
            g.phone.reminder_add,
            g.phone.message_send,
            g.phone.feed_post,
            g.phone.wallpaper_set,
            g.phone.picture_set,
            g.pause.row_add,
            g.pause.row_remove,
            g.settings.section_add,
            g.settings.section_remove,
            g.settings.row_remove,
            g.radio.station_add,
            g.radio.station_remove,
            g.radio.tile_set,
            g.picture_load,
            g.picture_release,
            g.picture_bind,
        }
        assert(#missing == 30)
        for index, fn in ipairs(missing) do
            local ok, why = fn()
            assert(ok == false and why == "not_supported", tostring(index))
        end
        vise.log("partial bridge ok")
    )") == VISE_OK);
    CHECK(host.core.dispatch(0.25) == VISE_OK);
    CHECK(host.logs.reload_failures == 0 && host.logs.last_info() == "partial bridge ok");
    host.plugin.stop();
    return true;
}

bool gameui_radio_owners()
{
    struct State {
        unsigned removes = 0;
        unsigned tiles = 0;
    } state;
    vise_gameui_api_v1 bridge{};
    bridge.size = sizeof(bridge);
    bridge.version = VISE_GAMEUI_API_VERSION;
    bridge.available = 1u;
    bridge.ctx = &state;
    bridge.radio_station_add = [](void*, const char*, uint64_t, uint32_t* id) -> vise_status_t {
        *id = 42u; // The core reuses IDs for matching display names.
        return VISE_OK;
    };
    bridge.radio_tile_set = [](void* ctx, uint32_t, uint64_t) -> vise_status_t {
        ++static_cast<State*>(ctx)->tiles;
        return VISE_OK;
    };
    bridge.radio_station_remove = [](void* ctx, uint32_t) -> vise_status_t {
        return ++static_cast<State*>(ctx)->removes == 1u ? VISE_ERR_UNAVAILABLE : VISE_OK;
    };
    Host host;
    CHECK(host.start() && host.set_gameui_bridge);
    CHECK(host.set_gameui_bridge(&bridge) == VISE_OK);
    CHECK(host.queue(R"(
        local r = vise.gameui.radio
        assert(r.station_add("Radio") == 42 and r.station_add("Radio") == 42)
        vise.on_unload(function() assert(r.station_remove(42)) end)
    )") == VISE_OK);
    CHECK(host.core.dispatch(0.25) == VISE_OK && host.logs.reload_failures == 0);
    CHECK(host.queue(R"(
        assert(vise.gameui.radio.station_add("Radio") == 42)
        error("abort candidate")
    )") == VISE_OK);
    CHECK(host.core.dispatch(0.25) == VISE_OK && host.logs.reload_failures == 1);
    CHECK(state.removes == 0u);
    CHECK(host.queue(R"(
        local r = vise.gameui.radio
        assert(not r.station_remove(42) and not r.tile_set(42, 7))
        assert(r.station_add("Radio") == 42)
        vise.on_tick(function()
            assert(r.tile_set(42, 7))
            assert(not r.station_remove(42))
            assert(r.station_remove(42))
            assert(not r.tile_set(42, 7))
            assert(r.station_add("Radio") == 42)
            vise.log("radio replaced")
        end)
    )") == VISE_OK);
    CHECK(host.core.dispatch(0.25) == VISE_OK && has_info(host.logs, "radio replaced"));
    CHECK(host.logs.tick_failures == 0 && host.logs.unload_failures == 0);
    CHECK(state.removes == 2u && state.tiles == 1u);
    CHECK(host.set_gameui_bridge(nullptr) == VISE_OK && state.removes == 3u);
    CHECK(host.set_gameui_bridge(&bridge) == VISE_OK);
    host.plugin.stop();
    CHECK(state.removes == 3u);
    return true;
}

bool gameui_cleanup()
{
    const auto lib = std::filesystem::path(luau_examples_dir).parent_path() / "lib";
    TempDir dir("gameui-cleanup");
    CHECK(!dir.path.empty());
    CHECK(std::filesystem::create_directories(dir.path / "lib"));
    for (const char* name : {"game_ui", "game_ui_native", "prompt_helpers", "list_menu_helpers"}) {
        const auto path = std::string(name) + ".luau";
        CHECK(std::filesystem::copy_file(lib / path, dir.path / "lib" / path));
    }
    struct State {
        uint32_t next = 0;
        std::vector<uint32_t> attempts;
    } state;
    vise_gameui_api_v1 bridge{};
    bridge.size = sizeof(bridge);
    bridge.version = VISE_GAMEUI_API_VERSION;
    bridge.available = 1u;
    bridge.ctx = &state;
    bridge.pause_row_add = [](void* ctx, const char*, uint32_t* id) -> vise_status_t {
        *id = ++static_cast<State*>(ctx)->next;
        return VISE_OK;
    };
    bridge.radio_station_add = [](void* ctx, const char*, uint64_t, uint32_t* id) -> vise_status_t {
        *id = ++static_cast<State*>(ctx)->next;
        return VISE_OK;
    };
    bridge.pause_row_remove = [](void* ctx, uint32_t id) -> vise_status_t {
        auto& calls = static_cast<State*>(ctx)->attempts;
        calls.push_back(id);
        if (id == 2u || id == 4u)
            return VISE_ERR_INVALID_ARG;
        return id == 3u && std::count(calls.begin(), calls.end(), 3u) == 1
                   ? VISE_ERR_UNAVAILABLE : VISE_OK;
    };
    bridge.radio_station_remove = [](void* ctx, uint32_t id) -> vise_status_t {
        static_cast<State*>(ctx)->attempts.push_back(id);
        return id == 2u || id == 4u ? VISE_OK : VISE_ERR_INVALID_ARG;
    };
    bridge.settings_section_add = bridge.pause_row_add;
    bridge.settings_row_add_ex = [](void* ctx, uint32_t, const char*, int32_t, int32_t,
                                    uint32_t* id) -> vise_status_t {
        *id = ++static_cast<State*>(ctx)->next;
        return VISE_OK;
    };
    bridge.settings_row_remove = [](void* ctx, uint32_t id) -> vise_status_t {
        static_cast<State*>(ctx)->attempts.push_back(id);
        return VISE_ERR_UNAVAILABLE;
    };
    bridge.settings_section_remove = bridge.pause_row_remove;
    CHECK(dir.write("owner.luau", R"(
        local adapter = require("game_ui_native")
        local resolve = adapter.provider_from
        local probes, online = 0, true
        adapter.provider_from = function(g)
            probes += 1
            if online then return resolve(g) end
            return nil
        end
        local UI = require("game_ui")
        local done = false
        vise.on_tick(function()
            probes = 0
            UI.update()
            assert(probes == 1, "provider probes per update: " .. tostring(probes))
            assert(UI.capabilities.pause_rows == (if online then "native" else false))
            if done then
                online = true
                return
            end
            done = true
            assert(UI.pause.remove(assert(UI.pause.row({text = "first"}))))
            assert(UI.radio.remove_station(assert(UI.radio.add_station({name = "first"}))))
            assert(UI.pause.row({text = "second"}) == 3)
            assert(UI.radio.add_station({name = "second"}) == 4)
            assert(UI.settings.section({title = "Display"}) == 5)
            assert(UI.settings.row({section = 5, label = "Timer"}) == 6)
            UI.close_all()
            online = false
        end)
    )"));
    Host host;
    CHECK(host.start() && host.set_gameui_bridge);
    CHECK(host.set_gameui_bridge(&bridge) == VISE_OK);
    CHECK(host.watch(dir.path) == VISE_OK);
    auto settle = [&] {
        return host.core.dispatch(0.25) == VISE_OK && host.core.dispatch(0.25) == VISE_OK;
    };
    CHECK(settle());
    CHECK(host.logs.tick_failures == 0 && host.logs.reload_failures == 0);
    // Section removal retires its failed row. Only the pause row needs retry.
    CHECK(state.attempts == std::vector<uint32_t>({1u, 2u, 3u, 4u, 6u, 5u}));
    CHECK(dir.write("owner.luau", "vise.log('replacement')"));
    CHECK(settle());
    CHECK(host.logs.tick_failures == 0 && host.logs.unload_failures == 0);
    CHECK(host.logs.last_info() == "replacement");
    CHECK(state.attempts == std::vector<uint32_t>({1u, 2u, 3u, 4u, 6u, 5u, 3u}));
    host.plugin.stop();
    return true;
}

bool settings_callbacks()
{
    struct Settings {
        uint32_t next = 0;
        std::vector<uint32_t> polls;
    } settings;
    vise_gameui_api_v1 bridge{};
    bridge.size = sizeof(bridge);
    bridge.version = VISE_GAMEUI_API_VERSION;
    bridge.available = 1u;
    bridge.ctx = &settings;
    bridge.settings_row_add_ex = [](void* ctx, uint32_t, const char*, int32_t, int32_t,
                                    uint32_t* out) -> vise_status_t {
        *out = ++static_cast<Settings*>(ctx)->next;
        return VISE_OK;
    };
    bridge.settings_row_remove = [](void*, uint32_t) -> vise_status_t { return VISE_OK; };
    bridge.settings_section_remove = bridge.settings_row_remove;
    bridge.settings_row_poll = [](void* ctx, uint32_t id, int32_t* value,
                                  int32_t* changed) -> vise_status_t {
        static_cast<Settings*>(ctx)->polls.push_back(id);
        *value = id == 1u ? 0 : 1;
        *changed = 1;
        return VISE_OK;
    };
    Host host;
    CHECK(host.start() && host.set_gameui_bridge);
    CHECK(host.set_gameui_bridge(&bridge) == VISE_OK);
    CHECK(host.queue(R"(
        local s = vise.gameui.settings
        assert(not s.row_add(10, "bad", 0.5, 0))
        assert(not s.row_add(10, "bad", 0, 0.5))
        assert(not s.row_add(10, "bad", 0, {}))
        local first, second
        first = assert(s.row_add(10, "first", "bool", false, function(value)
            assert(value == false)
            assert(s.row_remove(first))
            assert(s.row_remove(second))
            assert(s.row_add(10, "replacement", 0, 1, function(on)
                assert(on == true)
                vise.log("replacement")
                assert(s.section_remove(10))
            end))
            error("removed callback")
        end))
        second = assert(s.row_add(10, "second", 0, 1, function() error("stale") end))
        assert(s.row_add(10, "third", 0, 0, function(value)
            assert(value == true)
            vise.log("third")
        end))
    )") == VISE_OK);
    CHECK(host.core.dispatch(0.25) == VISE_OK);
    CHECK(settings.polls == std::vector<uint32_t>({1u, 3u}));
    CHECK(host.logs.last_info() == "third");
    CHECK(host.logs.errors.size() == 2u && host.logs.errors[1].find("removed callback") != std::string::npos);
    settings.polls.clear();
    CHECK(host.core.dispatch(0.25) == VISE_OK);
    CHECK(settings.polls == std::vector<uint32_t>({3u, 4u}));
    CHECK(host.logs.last_info() == "replacement");
    settings.polls.clear();
    CHECK(host.core.dispatch(0.25) == VISE_OK);
    CHECK(settings.polls.empty() && host.logs.errors.size() == 2u);

    // Rebinding the same table preserves callbacks. A new host may reuse
    // every numeric ID, so none of the old rows may be polled there.
    CHECK(host.queue(R"(
        assert(vise.gameui.settings.row_add(11, "old host", 0, true, function()
            vise.log("old row")
        end))
    )") == VISE_OK);
    CHECK(host.core.dispatch(0.25) == VISE_OK);
    CHECK(host.set_gameui_bridge(&bridge) == VISE_OK);
    CHECK(host.core.dispatch(0.25) == VISE_OK);
    CHECK(settings.polls == std::vector<uint32_t>({5u, 5u}));
    Settings other;
    auto replacement = bridge;
    replacement.ctx = &other;
    CHECK(host.set_gameui_bridge(&replacement) == VISE_OK);
    CHECK(host.core.dispatch(0.25) == VISE_OK);
    CHECK(other.polls.empty());
    host.plugin.stop();
    return true;
}

bool module_reload()
{
    TempDir dir("module-reload");
    CHECK(!dir.path.empty());
    CHECK(std::filesystem::create_directories(dir.path / "lib/sub"));
    CHECK(dir.write("independent.luau", "vise.log('independent init')"));
    CHECK(dir.write("consumer.luau", R"(
        local value = require("wrapper")
        vise.log("consumer init")
        vise.on_tick(function() vise.log(value) end)
    )"));
    CHECK(dir.write("lib/wrapper.luau", "return require('sub/value')"));
    Host host;
    CHECK(host.start());
    CHECK(host.watch(dir.path) == VISE_OK);
    auto poll = [&] { return host.core.dispatch(0.25) == VISE_OK; };
    CHECK(poll() && poll());
    CHECK(host.logs.reload_failures == 1);

    // Repair a missing transitive dependency without touching the root.
    CHECK(dir.write("lib/sub/value.luau", "return 'one'"));
    CHECK(poll() && poll());
    CHECK(host.logs.last_info() == "one");
    CHECK(dir.write("lib/sub/value.luau", "return 'two'"));
    CHECK(poll() && host.logs.last_info() == "one");
    CHECK(poll() && host.logs.last_info() == "two");

    // A broken edit is logged once. Reverting preserves the running VM.
    CHECK(dir.write("lib/sub/value.luau", "return ("));
    CHECK(poll() && poll() && poll() && poll());
    CHECK(host.logs.reload_failures == 2 && host.logs.last_info() == "two");
    CHECK(dir.write("lib/sub/value.luau", "return 'two'"));
    CHECK(poll() && poll());
    CHECK(std::filesystem::remove(dir.path / "lib/sub/value.luau"));
    CHECK(poll() && poll());
    CHECK(host.logs.reload_failures == 3 && host.logs.last_info() == "two");
    CHECK(dir.write("lib/wrapper.luau", "return 'new'"));
    CHECK(poll() && poll());
    CHECK(host.logs.last_info() == "new");
    CHECK(dir.write("lib/sub/value.luau", "return 'unused'"));
    CHECK(poll() && poll());
    const auto& logs = host.logs.infos;
    CHECK(std::count(logs.begin(), logs.end(), "consumer init") == 3);
    CHECK(std::count(logs.begin(), logs.end(), "independent init") == 1);
    CHECK(host.logs.tick_failures == 0);
    host.plugin.stop();
    return true;
}

// A script that keeps `mib` MiB in one buffer runs only when its memory budget
// (vise.ini max_memory_bytes: 16 MiB unless set, clamped to 8..32 MiB) has room.
bool memory_budget_case(const char* ini, unsigned mib, bool fits)
{
    TempDir root("memory-budget");
    CHECK(!root.path.empty());
    std::error_code ec;
    const auto scripts = root.path / "scripts";
    CHECK(std::filesystem::create_directories(scripts, ec) && !ec);
    if (ini != nullptr)
        CHECK(root.write("vise.ini", ini));
    {
        std::ofstream out(scripts / "big.luau", std::ios::binary | std::ios::trunc);
        out << "local keep = buffer.create(" << mib << " * 1024 * 1024)\n"
            << "vise.on_tick(function() vise.log('kept ' .. buffer.len(keep)) end)\n";
        out.close();
        CHECK(!!out);
    }

    Host host;
    CHECK(host.start());
    CHECK(host.watch(scripts) == VISE_OK);
    CHECK(host.core.dispatch(0.0) == VISE_OK);
    CHECK(host.core.dispatch(0.25) == VISE_OK);
    bool refused = false;
    for (const auto& line : host.logs.errors)
        refused = refused || line.find("Luau VM memory budget exceeded") != std::string::npos;
    if (fits) {
        CHECK(!refused);
        CHECK(host.logs.last_info() == "kept " + std::to_string(mib * 1024u * 1024u));
    } else {
        CHECK(refused);
        CHECK(host.logs.last_info().find("kept") == std::string_view::npos);
    }
    host.plugin.stop();
    return true;
}

bool require_and_config_limits()
{
    // 0. The memory budget: the default, a lower and a higher one, and values clamped.
    CHECK(memory_budget_case(nullptr, 12u, true));
    CHECK(memory_budget_case("[luau]\nmax_memory_bytes = 8388608\n", 12u, false));
    CHECK(memory_budget_case("[vise]\nmax_memory_bytes = 33554432\n", 24u, true));
    CHECK(memory_budget_case("[luau]\nmax_memory_bytes = 1073741824\n", 40u, false));
    CHECK(memory_budget_case("[luau]\nmax_memory_bytes = 1\n", 6u, true));

    // 1. Unit tests: vise.ini limit parsing and safe clamping.
    {
        const auto defaults = vise::luau::parse_luau_limits_from_ini("");
        CHECK(defaults.max_scripts == 64u);
        CHECK(defaults.max_source_bytes == vise::luau::default_max_source_bytes);
        CHECK(defaults.max_storage_bytes == vise::luau::default_max_storage_bytes);
        CHECK(defaults.max_memory_bytes == 16u * 1024u * 1024u);

        const auto valid = vise::luau::parse_luau_limits_from_ini(
            "[vise]\n"
            "tick_hz = 60\n"
            "max_scripts = 24\n"
            "max_source_bytes = 131072\n"
            "max_storage_bytes = 262144\n"
            "max_memory_bytes = 25165824\n");
        CHECK(valid.max_scripts == 24u);
        CHECK(valid.max_memory_bytes == 25165824u);
        CHECK(valid.max_source_bytes == 131072u);
        CHECK(valid.max_storage_bytes == 262144u);

        // Below minimum -> clamped up to safe floor.
        const auto too_small = vise::luau::parse_luau_limits_from_ini(
            "[luau]\n"
            "max_scripts = 0\n"
            "max_source_bytes = 12\n"
            "max_storage_bytes = 0\n"
            "max_memory_bytes = 1024\n");
        CHECK(too_small.max_memory_bytes == 8u * 1024u * 1024u);
        CHECK(too_small.max_scripts == vise::luau::min_max_scripts);
        CHECK(too_small.max_source_bytes == vise::luau::min_max_source_bytes);
        CHECK(too_small.max_storage_bytes == vise::luau::min_max_storage_bytes);

        // Above maximum / integer overflow -> clamped to safe upper bound (cannot OOM).
        const auto too_large = vise::luau::parse_luau_limits_from_ini(
            "[vise]\n"
            "max_scripts = 999999\n"
            "max_source_bytes = 999999999999999999999999999\n"
            "max_storage_bytes = 500000000\n"
            "max_memory_bytes = 1073741824\n");
        CHECK(too_large.max_memory_bytes == 32u * 1024u * 1024u);
        CHECK(too_large.max_scripts == vise::luau::upper_max_scripts);
        CHECK(too_large.max_source_bytes == vise::luau::upper_max_source_bytes);
        CHECK(too_large.max_storage_bytes == vise::luau::upper_max_storage_bytes);

        // Malformed / negative values ignored safely (retain defaults).
        const auto garbage = vise::luau::parse_luau_limits_from_ini(
            "[vise]\n"
            "max_scripts = -5\n"
            "max_source_bytes = abc\n"
            "max_storage_bytes = 12.5\n"
            "max_memory_bytes = 16MiB\n");
        CHECK(garbage == defaults);
    }

    // 2. Unit tests: resolve_module_path strict sandboxing.
    {
        TempDir dir("unit-mod-resolve");
        CHECK(!dir.path.empty());
        std::error_code ec;
        CHECK(std::filesystem::create_directories(dir.path / "lib" / "sub", ec) && !ec);
        CHECK(dir.write("lib/math_helpers.luau", "return { pi = 3 }\n"));
        CHECK(dir.write("lib/sub/util.luau", "return { ok = true }\n"));
        CHECK(dir.write("outside.luau", "return {}\n"));

        const auto ok_flat = vise::luau::resolve_module_path(dir.path, "math_helpers");
        CHECK(ok_flat.has_value());
        CHECK(ok_flat->filename() == "math_helpers.luau");

        const auto ok_nested = vise::luau::resolve_module_path(dir.path, "sub/util");
        CHECK(ok_nested.has_value());
        CHECK(ok_nested->filename() == "util.luau");

        CHECK(!vise::luau::resolve_module_path(dir.path, "").has_value());
        CHECK(!vise::luau::resolve_module_path(dir.path, "missing").has_value());
        CHECK(!vise::luau::resolve_module_path(dir.path, "..").has_value());
        CHECK(!vise::luau::resolve_module_path(dir.path, "../outside").has_value());
        CHECK(!vise::luau::resolve_module_path(dir.path, "sub/../../outside").has_value());
        CHECK(!vise::luau::resolve_module_path(dir.path, "/etc/passwd").has_value());
        CHECK(!vise::luau::resolve_module_path(dir.path, "sub/").has_value());
        CHECK(!vise::luau::resolve_module_path(dir.path, "sub//util").has_value());
        CHECK(!vise::luau::resolve_module_path(dir.path, "sub\\util").has_value());
        CHECK(!vise::luau::resolve_module_path(dir.path, "C:math_helpers").has_value());
        CHECK(!vise::luau::resolve_module_path(dir.path, ".hidden").has_value());
        CHECK(!vise::luau::resolve_module_path(dir.path, "sub/.hidden").has_value());
        CHECK(!vise::luau::resolve_module_path(dir.path, "trailing.").has_value());
        CHECK(!vise::luau::resolve_module_path(dir.path, "CON").has_value());
        CHECK(!vise::luau::resolve_module_path(dir.path, "nul").has_value());
        CHECK(!vise::luau::resolve_module_path(dir.path, "COM1").has_value());
        const std::string with_nul("math\0helpers", 12);
        CHECK(!vise::luau::resolve_module_path(dir.path, with_nul).has_value());

        // Trailing-slash & dot-segment scripts_dir must still resolve parent vise.ini.
        TempDir cfg_root("unit-cfg-trailing-slash");
        CHECK(!cfg_root.path.empty());
        const auto cfg_scripts = cfg_root.path / "scripts";
        CHECK(std::filesystem::create_directories(cfg_scripts, ec) && !ec);
        CHECK(cfg_root.write("vise.ini",
                             "[vise]\n"
                             "max_scripts = 17\n"
                             "max_source_bytes = 8192\n"
                             "max_storage_bytes = 12288\n"));
        const auto from_trailing = vise::luau::load_luau_limits_for_scripts_dir(cfg_scripts / "");
        CHECK(from_trailing.max_scripts == 17u);
        CHECK(from_trailing.max_source_bytes == 8192u);
        CHECK(from_trailing.max_storage_bytes == 12288u);

        const auto from_dot = vise::luau::load_luau_limits_for_scripts_dir(cfg_scripts / ".");
        CHECK(from_dot.max_scripts == 17u);
        CHECK(from_dot.max_source_bytes == 8192u);
        CHECK(from_dot.max_storage_bytes == 12288u);

        // Symlinked scripts_dir must be rejected even with a trailing separator.
        const auto sym_scripts = dir.path.parent_path() / (dir.path.filename().string() + "-sym");
        std::filesystem::create_directory_symlink(dir.path, sym_scripts, ec);
        if (!ec) {
            CHECK(!vise::luau::resolve_module_path(sym_scripts, "math_helpers").has_value());
            CHECK(!vise::luau::resolve_module_path(sym_scripts / "", "math_helpers").has_value());
            std::error_code rm_ec;
            std::filesystem::remove(sym_scripts, rm_ec);
        }
    }

    // 3. Integration tests: require() loading, caching, traversal rejection, circular guard, size cap.
    {
        TempDir root("require-integration");
        CHECK(!root.path.empty());
        const auto scripts_dir = root.path / "scripts";
        std::error_code ec;
        CHECK(std::filesystem::create_directories(scripts_dir / "lib" / "nested", ec) && !ec);

        // Configure small 4 KiB source and storage limits via parent vise.ini.
        CHECK(root.write("vise.ini",
                         "[vise]\n"
                         "max_scripts = 10\n"
                         "max_source_bytes = 4096\n"
                         "max_storage_bytes = 4096\n"));

        // Counter module to verify per-VM caching (init runs once).
        {
            std::ofstream out(scripts_dir / "lib" / "counter.luau", std::ios::binary | std::ios::trunc);
            out << "local M = { loads = 1, value = 41 }\n"
                   "function M.bump() M.value += 1 return M.value end\n"
                   "return M\n";
            CHECK(!!out);
        }
        // Nested module.
        {
            std::ofstream out(scripts_dir / "lib" / "nested" / "calc.luau",
                              std::ios::binary | std::ios::trunc);
            out << "local c = require(\"counter\")\n"
                   "return { doubled = function(x: number): number return x * 2 + c.loads end }\n";
            CHECK(!!out);
        }
        // Circular modules a -> b -> a.
        {
            std::ofstream out(scripts_dir / "lib" / "cyc_a.luau", std::ios::binary | std::ios::trunc);
            out << "local b = require(\"cyc_b\")\nreturn { b = b }\n";
            CHECK(!!out);
        }
        {
            std::ofstream out(scripts_dir / "lib" / "cyc_b.luau", std::ios::binary | std::ios::trunc);
            out << "local a = require(\"cyc_a\")\nreturn { a = a }\n";
            CHECK(!!out);
        }
        // Oversized module (> 4096 bytes configured in vise.ini).
        {
            std::ofstream out(scripts_dir / "lib" / "huge.luau", std::ios::binary | std::ios::trunc);
            out << "-- " << std::string(5000, 'x') << "\nreturn {}\n";
            CHECK(!!out);
        }
        // Outside file that path traversal must never reach.
        CHECK(root.write("secret.luau", "return { leaked = true }\n"));

        // Main script exercising require(), caching, traversal, circular, oversized, and storage cap.
        {
            std::ofstream out(scripts_dir / "main.luau", std::ios::binary | std::ios::trunc);
            out << R"(
                local c1 = require("counter")
                local c2 = require("counter")
                assert(c1 == c2, "cache identity failed")
                assert(c1.bump() == 42, "first bump failed")
                assert(c2.value == 42, "shared cached state failed")
                -- Windows finds lib/counter.luau for "Counter" too: it must be the same module, not a second copy.
                if vise.platform() == "windows" then
                    assert(require("Counter") == c1 and require("COUNTER").value == 42, "a differently cased name loaded a second copy")
                end

                local calc = require("nested/calc")
                assert(calc.doubled(10) == 21, "nested require failed")

                local bad_names = {
                    "../secret",
                    "../../secret",
                    "/etc/passwd",
                    "nested\\calc",
                    "C:counter",
                    ".hidden",
                    "nested/.hidden",
                    "CON",
                    "counter\0extra",
                }
                for _, bad in ipairs(bad_names) do
                    local ok = pcall(require, bad)
                    assert(not ok, "expected traversal rejection for " .. bad)
                end

                local cyc_ok, cyc_err = pcall(require, "cyc_a")
                assert(not cyc_ok, "expected circular require error")
                assert(string.find(tostring(cyc_err), "circular require", 1, true) ~= nil,
                    "unexpected circular error: " .. tostring(cyc_err))

                local huge_ok, huge_err = pcall(require, "huge")
                assert(not huge_ok, "expected oversized module rejection")
                assert(string.find(tostring(huge_err), "size limit", 1, true) ~= nil,
                    "unexpected size error: " .. tostring(huge_err))

                -- Verify configured max_storage_bytes = 4096 is enforced.
                assert(vise.storage.set("small", "ok") == true, "small write failed")
                assert(vise.storage.set("too_big", string.rep("A", 5000)) == false,
                    "expected 4096-byte storage cap rejection")

                vise.log("REQUIRE_AND_LIMITS_OK")
            )";
            CHECK(!!out);
        }

        // Add 9 more trivial scripts so total = 10 scripts (allowed by max_scripts = 10).
        for (int i = 1; i <= 9; ++i) {
            std::ofstream out(scripts_dir / ("extra_" + std::to_string(i) + ".luau"),
                              std::ios::binary | std::ios::trunc);
            out << "local _ = " << i << "\n";
            CHECK(!!out);
        }

        Host host;
        CHECK(host.start());
        CHECK(host.watch(scripts_dir) == VISE_OK);
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.logs.reload_failures == 0u);
        CHECK(std::find(host.logs.infos.begin(), host.logs.infos.end(), "REQUIRE_AND_LIMITS_OK") !=
              host.logs.infos.end());
        host.plugin.stop();
    }

    return true;
}

bool linux_evdev_input_tests()
{
    // 1. Exhaustive VISE key -> Linux evdev mapping and round-trip parity across
    //    all 89 named keys, 11 single-char symbols, A-Z, 0-9, and F1-F24.
    constexpr std::array<std::string_view, 89> kAllNamedKeys{{
        "LMB", "MOUSE1", "RMB", "MOUSE2", "MMB", "MOUSE3", "XBUTTON1", "MOUSE4", "XBUTTON2", "MOUSE5",
        "BACKSPACE", "BACK", "TAB", "ENTER", "RETURN", "SHIFT", "CTRL", "CONTROL", "ALT", "MENU",
        "PAUSE", "CAPSLOCK", "CAPS", "ESC", "ESCAPE", "SPACE", "SPACEBAR", "PAGEUP", "PGUP",
        "PAGEDOWN", "PGDN", "END", "HOME", "LEFT", "UP", "RIGHT", "DOWN", "INSERT", "INS",
        "DELETE", "DEL",
        "NUMPAD0", "NUMPAD1", "NUMPAD2", "NUMPAD3", "NUMPAD4",
        "NUMPAD5", "NUMPAD6", "NUMPAD7", "NUMPAD8", "NUMPAD9",
        "NUM0", "NUM1", "NUM2", "NUM3", "NUM4", "NUM5", "NUM6", "NUM7", "NUM8", "NUM9",
        "MULTIPLY", "ADD", "SUBTRACT", "DECIMAL", "DIVIDE",
        "LSHIFT", "RSHIFT", "LCTRL", "LCONTROL", "RCTRL", "RCONTROL", "LALT", "LMENU", "RALT", "RMENU",
        "SEMICOLON", "EQUALS", "PLUS", "COMMA", "MINUS", "PERIOD",
        "SLASH", "GRAVE", "TILDE", "LBRACKET", "BACKSLASH", "RBRACKET", "APOSTROPHE",
    }};
    constexpr std::array<std::string_view, 11> kAllSingleCharSymbols{{
        "-", "=", "[", "]", ";", "'", ",", ".", "/", "\\", "`",
    }};

    auto verify_key_mapping = [](std::string_view key_name) -> bool {
        const int vk = vise::luau::resolve_virtual_key(key_name);
        CHECK(vk >= 0 && vk <= 255);
        const int ev = vise::luau::vk_to_evdev_code(vk);
        CHECK(ev > 0 && ev <= static_cast<int>(vise::luau::evdev::kKeyMax));
        const int rt = vise::luau::evdev_code_to_vk(ev);
        if (vk == 0x10) {
            CHECK(rt == 0xA0);
            CHECK(vise::luau::vk_to_evdev_secondary_code(vk) == static_cast<int>(vise::luau::evdev::kKeyRightShift));
        } else if (vk == 0x11) {
            CHECK(rt == 0xA2);
            CHECK(vise::luau::vk_to_evdev_secondary_code(vk) == static_cast<int>(vise::luau::evdev::kKeyRightCtrl));
        } else if (vk == 0x12) {
            CHECK(rt == 0xA4);
            CHECK(vise::luau::vk_to_evdev_secondary_code(vk) == static_cast<int>(vise::luau::evdev::kKeyRightAlt));
        } else {
            CHECK(rt == vk);
        }
        return true;
    };

    for (std::string_view name : kAllNamedKeys)
        CHECK(verify_key_mapping(name));
    for (std::string_view sym : kAllSingleCharSymbols)
        CHECK(verify_key_mapping(sym));
    for (char ch = 'A'; ch <= 'Z'; ++ch) {
        const std::string s(1u, ch);
        CHECK(verify_key_mapping(s));
    }
    for (char ch = '0'; ch <= '9'; ++ch) {
        const std::string s(1u, ch);
        CHECK(verify_key_mapping(s));
    }
    for (int f = 1; f <= 24; ++f) {
        const std::string s = "F" + std::to_string(f);
        CHECK(verify_key_mapping(s));
    }

    // Secondary Enter (numpad Enter) round-trips back to VK_RETURN.
    CHECK(vise::luau::vk_to_evdev_secondary_code(0x0D) == static_cast<int>(vise::luau::evdev::kKeyKpEnter));
    CHECK(vise::luau::evdev_code_to_vk(vise::luau::evdev::kKeyKpEnter) == 0x0D);

    // Out-of-range and unmapped codes safely return -1.
    CHECK(vise::luau::vk_to_evdev_code(-1) == -1);
    CHECK(vise::luau::vk_to_evdev_code(0) == -1);
    CHECK(vise::luau::vk_to_evdev_code(256) == -1);
    CHECK(vise::luau::evdev_code_to_vk(-1) == -1);
    CHECK(vise::luau::evdev_code_to_vk(0) == -1);
    CHECK(vise::luau::evdev_code_to_vk(static_cast<int>(vise::luau::evdev::kKeyMax) + 1) == -1);

    // 2. Simulated evdev key-down / repeat / key-up / reset state transitions.
    vise::luau::EvdevKeyState state;
    const int vk_f7 = vise::luau::resolve_virtual_key("F7");
    const int vk_w = vise::luau::resolve_virtual_key("W");
    const int vk_lmb = vise::luau::resolve_virtual_key("LMB");
    CHECK(!state.is_vk_down(vk_f7));
    CHECK(!state.is_vk_down(vk_w));
    CHECK(!state.is_vk_down(vk_lmb));

    // Press, repeat, release on F7.
    state.apply_event(vise::luau::evdev::kEvKey, vise::luau::evdev::kKeyF7, vise::luau::evdev::kKeyPress);
    CHECK(state.is_evdev_key_down(vise::luau::evdev::kKeyF7));
    CHECK(state.is_vk_down(vk_f7));
    CHECK(!state.is_vk_down(vk_w));

    state.apply_event(vise::luau::evdev::kEvKey, vise::luau::evdev::kKeyF7, vise::luau::evdev::kKeyRepeat);
    CHECK(state.is_vk_down(vk_f7));

    state.apply_event(vise::luau::evdev::kEvKey, vise::luau::evdev::kKeyF7, vise::luau::evdev::kKeyRelease);
    CHECK(!state.is_evdev_key_down(vise::luau::evdev::kKeyF7));
    CHECK(!state.is_vk_down(vk_f7));

    // Non-EV_KEY events and out-of-range keycodes are safely ignored.
    state.apply_event(vise::luau::evdev::kEvSyn, vise::luau::evdev::kKeyW, vise::luau::evdev::kKeyPress);
    state.apply_event(0x02u, vise::luau::evdev::kKeyW, vise::luau::evdev::kKeyPress);
    state.apply_event(vise::luau::evdev::kEvKey, static_cast<std::uint16_t>(vise::luau::evdev::kKeyMax + 1u), vise::luau::evdev::kKeyPress);
    CHECK(!state.is_vk_down(vk_w));
    CHECK(!state.is_evdev_key_down(static_cast<std::uint16_t>(vise::luau::evdev::kKeyMax + 1u)));

    // Generic modifiers respond to either physical side; mouse buttons work.
    state.apply_event(vise::luau::evdev::kEvKey, vise::luau::evdev::kKeyRightShift, vise::luau::evdev::kKeyPress);
    CHECK(state.is_vk_down(vise::luau::resolve_virtual_key("RSHIFT")));
    CHECK(state.is_vk_down(vise::luau::resolve_virtual_key("SHIFT")));
    CHECK(!state.is_vk_down(vise::luau::resolve_virtual_key("LSHIFT")));

    state.apply_event(vise::luau::evdev::kEvKey, vise::luau::evdev::kKeyKpEnter, vise::luau::evdev::kKeyPress);
    CHECK(state.is_vk_down(vise::luau::resolve_virtual_key("ENTER")));

    state.apply_event(vise::luau::evdev::kEvKey, vise::luau::evdev::kBtnLeft, vise::luau::evdev::kKeyPress);
    CHECK(state.is_vk_down(vk_lmb));

    // Reset releases all pressed keys cleanly.
    state.reset();
    CHECK(!state.is_vk_down(vise::luau::resolve_virtual_key("RSHIFT")));
    CHECK(!state.is_vk_down(vise::luau::resolve_virtual_key("SHIFT")));
    CHECK(!state.is_vk_down(vise::luau::resolve_virtual_key("ENTER")));
    CHECK(!state.is_vk_down(vk_lmb));

    // Bitmap sync (EVIOCGKEY-compatible) merges and replaces cleanly.
    std::array<std::uint8_t, vise::luau::evdev::kKeyBitmapBytes> bits_a{};
    bits_a[vise::luau::evdev::kKeyW / 8u] |= static_cast<std::uint8_t>(1u << (vise::luau::evdev::kKeyW % 8u));
    state.set_key_bitmap(bits_a.data(), bits_a.size());
    CHECK(state.is_vk_down(vk_w));
    CHECK(!state.is_vk_down(vk_f7));

    std::array<std::uint8_t, vise::luau::evdev::kKeyBitmapBytes> bits_b{};
    bits_b[vise::luau::evdev::kKeyF7 / 8u] |= static_cast<std::uint8_t>(1u << (vise::luau::evdev::kKeyF7 % 8u));
    state.apply_key_bitmap(bits_b.data(), bits_b.size());
    CHECK(state.is_vk_down(vk_w));
    CHECK(state.is_vk_down(vk_f7));

    state.reset();
    CHECK(!state.is_vk_down(vk_w));
    CHECK(!state.is_vk_down(vk_f7));

    // 3. Safe no-op behavior when no device is open.
    vise::luau::LinuxEvdevBackend backend;
    CHECK(backend.open_device_count() == 0u);
    backend.poll();
    CHECK(!backend.is_vk_down(vk_f7));
    CHECK(!backend.is_vk_down(-1));
    CHECK(!backend.is_vk_down(256));
    backend.shutdown();
    backend.shutdown();
    CHECK(backend.open_device_count() == 0u);

#if defined(__linux__)
    // 4. Multi-device key isolation, disconnect preservation, partial input_event
    //    reassembly, and duplicate/directory filtering via VISE_LINUX_INPUT_DEV.
    {
        struct EnvGuard {
            std::string key;
            bool had_value = false;
            std::string prev_value;
            explicit EnvGuard(const char* name) : key(name)
            {
                if (const char* cur = std::getenv(name)) {
                    had_value = true;
                    prev_value = cur;
                }
            }
            ~EnvGuard()
            {
                if (had_value)
                    ::setenv(key.c_str(), prev_value.c_str(), 1);
                else
                    ::unsetenv(key.c_str());
            }
        };

        TempDir ev_dir("linux-evdev-fifo");
        CHECK(!ev_dir.path.empty());
        const auto fifo1_path = ev_dir.path / "event_a";
        const auto fifo2_path = ev_dir.path / "event_b";
        const auto fifo1_sym = ev_dir.path / "event_a_sym";
        CHECK(::mkfifo(fifo1_path.c_str(), 0600) == 0);
        CHECK(::mkfifo(fifo2_path.c_str(), 0600) == 0);
        std::error_code sym_ec;
        std::filesystem::create_symlink(fifo1_path, fifo1_sym, sym_ec);
        CHECK(!sym_ec);

        // Open both ends read-write non-blocking so the reader gets EAGAIN when
        // idle and EOF only once we explicitly close the peer fd.
        int wfd1 = ::open(fifo1_path.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC);
        int wfd2 = ::open(fifo2_path.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC);
        CHECK(wfd1 >= 0 && wfd2 >= 0);

        struct FdCloser {
            int& fd;
            ~FdCloser()
            {
                if (fd >= 0) {
                    ::close(fd);
                    fd = -1;
                }
            }
        } close_w1{wfd1}, close_w2{wfd2};

        EnvGuard guard_opt("VISE_LINUX_INPUT");
        EnvGuard guard_dev("VISE_LINUX_INPUT_DEV");
        ::unsetenv("VISE_LINUX_INPUT");

        // Include a directory, a duplicate path, and a symlink to fifo1 alongside fifo2.
        const std::string dev_list = ev_dir.path.string() + ":" + fifo1_path.string() + ":" +
                                     fifo1_path.string() + ":" + fifo1_sym.string() + "," +
                                     fifo2_path.string();
        CHECK(::setenv("VISE_LINUX_INPUT_DEV", dev_list.c_str(), 1) == 0);

        auto write_ev = [](int fd, std::uint16_t type, std::uint16_t code,
                           std::int32_t value) -> bool {
            struct input_event ev{};
            ev.type = type;
            ev.code = code;
            ev.value = value;
            return ::write(fd, &ev, sizeof(ev)) == static_cast<ssize_t>(sizeof(ev));
        };

        vise::luau::LinuxEvdevBackend live_backend;
        live_backend.poll();
        // Directory rejected; duplicate path & symlink deduplicated -> exactly 2 devices.
        CHECK(live_backend.open_device_count() == 2u);

        // Both devices press W. Releasing W on device 2 must keep W pressed via device 1.
        CHECK(write_ev(wfd1, vise::luau::evdev::kEvKey, vise::luau::evdev::kKeyW,
                       vise::luau::evdev::kKeyPress));
        CHECK(write_ev(wfd2, vise::luau::evdev::kEvKey, vise::luau::evdev::kKeyW,
                       vise::luau::evdev::kKeyPress));
        CHECK(live_backend.is_vk_down(vk_w));

        CHECK(write_ev(wfd2, vise::luau::evdev::kEvKey, vise::luau::evdev::kKeyW,
                       vise::luau::evdev::kKeyRelease));
        CHECK(live_backend.is_vk_down(vk_w));

        // Press F7 on device 1 and disconnect device 2: device 1's keys must stay down.
        CHECK(write_ev(wfd1, vise::luau::evdev::kEvKey, vise::luau::evdev::kKeyF7,
                       vise::luau::evdev::kKeyPress));
        CHECK(live_backend.is_vk_down(vk_f7));

        ::close(wfd2);
        wfd2 = -1;
        live_backend.poll();
        CHECK(live_backend.open_device_count() == 1u);
        CHECK(live_backend.is_vk_down(vk_w));
        CHECK(live_backend.is_vk_down(vk_f7));

        // Partial input_event split across two reads must reassemble cleanly.
        const int vk_space = vise::luau::resolve_virtual_key("SPACE");
        struct input_event split_ev{};
        split_ev.type = vise::luau::evdev::kEvKey;
        split_ev.code = vise::luau::evdev::kKeySpace;
        split_ev.value = vise::luau::evdev::kKeyPress;
        const auto* raw = reinterpret_cast<const std::uint8_t*>(&split_ev);
        const std::size_t half = sizeof(split_ev) / 2u;
        CHECK(::write(wfd1, raw, half) == static_cast<ssize_t>(half));
        live_backend.poll();
        CHECK(!live_backend.is_vk_down(vk_space));
        CHECK(::write(wfd1, raw + half, sizeof(split_ev) - half) ==
              static_cast<ssize_t>(sizeof(split_ev) - half));
        CHECK(live_backend.is_vk_down(vk_space));

        live_backend.shutdown();
        CHECK(live_backend.open_device_count() == 0u);
    }
#endif

    return true;
}

bool menu_owner_tests()
{
    // This scenario runs in its own process. Redirect the mailbox before loading the DLL.
    TempDir dir("menu-owners");
    CHECK(dir.path.is_absolute());
#ifdef _WIN32
    CHECK(_wputenv_s(L"LOCALAPPDATA", dir.path.c_str()) == 0);
#else
    CHECK(::setenv("TMPDIR", dir.path.c_str(), 1) == 0);
#endif
    const auto mailbox = dir.path / "VISE";
    CHECK(vise::luau::resolve_menu_bridge_dir() == mailbox);
    const auto file = mailbox / "custom_menu.json";
    CHECK(dir.write("a.luau", R"(
        assert(vise.menu.sync('{"menus":[{"id":"a","title":"Alpha"}]}'))
    )"));
    CHECK(dir.write("b.luau", R"(
        assert(vise.menu.sync('{"menus":[{"id":"b","title":"Bravo"}]}'))
    )"));
    Host host;
    CHECK(host.start());
    CHECK(host.watch(dir.path) == VISE_OK);
    std::string json;
    auto settle = [&] {
        return host.core.dispatch(0.25) == VISE_OK && host.core.dispatch(0.25) == VISE_OK &&
               read_file_text(file, json);
    };
    CHECK(settle());
    CHECK(host.logs.reload_failures == 0);
    CHECK(json.find("Alpha") != std::string::npos && json.find("Bravo") != std::string::npos);
    const auto both = json;
    CHECK(dir.write("a.luau", R"(
        assert(vise.menu.sync('{"menus":[{"id":"c","title":"Charlie"}]}'))
        error("abort replacement")
    )"));
    CHECK(settle() && json == both && host.logs.reload_failures == 1);
    CHECK(dir.write("a.luau", R"(
        assert(vise.menu.sync('{"menus":[{"id":"b","title":"Collision"}]}'))
    )"));
    CHECK(settle() && json == both && host.logs.reload_failures == 2);
    CHECK(dir.write("a.luau", R"(
        vise.on_tick(function()
            assert(vise.menu.sync('{"menus":[{"id":"c","title":"Charlie"}]}'))
            if vise.menu.poll_cmd() then vise.log("owner received click") end
        end)
    )"));
    CHECK(settle());
    CHECK(json.find("Alpha") == std::string::npos && json.find("Charlie") != std::string::npos &&
          json.find("Bravo") != std::string::npos);
    CHECK(dir.write("listener.luau", R"(
        assert(not vise.menu.sync('{"menus":[{"id":"c!","title":"Collision"}]}'))
        vise.on_tick(function() assert(vise.menu.poll_cmd() == nil) end)
    )"));
    CHECK(dir.write("VISE/custom_menu_cmd.json",
                    R"({"seq":1,"menu_id":"c","item_id":"run","type":"action"})"));
    CHECK(settle() && host.logs.tick_failures == 0);
    CHECK(std::count(host.logs.infos.begin(), host.logs.infos.end(), "owner received click") > 0);
    CHECK(std::filesystem::remove(dir.path / "b.luau"));
    CHECK(settle());
    CHECK(json.find("Charlie") != std::string::npos && json.find("Bravo") == std::string::npos);
    CHECK(dir.write("a.luau", "return true"));
    CHECK(settle() && json == R"({"menus":[]})");
    CHECK(host.logs.tick_failures == 0 && host.logs.reload_failures == 2);
    host.plugin.stop();
    return true;
}

bool menu_bridge_and_libs_tests()
{
    // 1. Unit tests for sandboxed C++ menu bridge helpers (in isolated TempDir).
    {
        TempDir bridge_dir("menu-bridge-io");
        CHECK(!bridge_dir.path.empty());

        CHECK(!vise::luau::write_menu_bridge_json("", bridge_dir.path));
        CHECK(!vise::luau::write_menu_bridge_json("{bad json", bridge_dir.path));
        CHECK(!vise::luau::write_menu_bridge_json("[1,2,3]", bridge_dir.path));
        const std::string with_nul("{\"menus\":[]}\0", 13);
        CHECK(!vise::luau::write_menu_bridge_json(with_nul, bridge_dir.path));
        const std::string oversized =
            "{\"pad\":\"" + std::string(vise::luau::max_menu_bridge_bytes + 64u, 'x') + "\"}";
        CHECK(!vise::luau::write_menu_bridge_json(oversized, bridge_dir.path));

        const std::string valid_menu =
            R"({"menus":[{"id":"cruise","title":"Cruise","description":"Test","items":[{"id":"en","label":"Engage","description":"On","type":"toggle","value":false}]}]})";
        CHECK(vise::luau::write_menu_bridge_json(valid_menu, bridge_dir.path));

        std::string written;
        CHECK(read_file_text(bridge_dir.path / "custom_menu.json", written));
        CHECK(written == valid_menu);

        // Absent command file returns nullopt.
        CHECK(!vise::luau::read_menu_bridge_cmd_json(bridge_dir.path).has_value());

        // Valid command file reads cleanly.
        const std::string cmd_json =
            R"({"seq":4,"menu_id":"cruise","item_id":"en","type":"toggle","value":true})";
        CHECK(bridge_dir.write("custom_menu_cmd.json", cmd_json));
        const auto polled = vise::luau::read_menu_bridge_cmd_json(bridge_dir.path);
        CHECK(polled.has_value());
        CHECK(*polled == cmd_json);

        // Oversized command file (> 32 KiB) is rejected.
        CHECK(bridge_dir.write("custom_menu_cmd.json",
                               std::string(vise::luau::max_menu_bridge_bytes + 16u, ' ')));
        CHECK(!vise::luau::read_menu_bridge_cmd_json(bridge_dir.path).has_value());
    }

    // 2. Real vise-luau VM test: require("math_helpers") & require("menu_bridge") from scripts/lib/.
    {
        const auto lib_src_dir = std::filesystem::path(luau_examples_dir).parent_path() / "lib";
        std::string math_src;
        std::string bridge_src;
        std::string vehicle_src;
        CHECK(read_file_text(lib_src_dir / "math_helpers.luau", math_src));
        CHECK(read_file_text(lib_src_dir / "vehicle_helpers.luau", vehicle_src));
        CHECK(read_file_text(lib_src_dir / "menu_bridge.luau", bridge_src));

        // npc_director: a cleanup() called from a spawn's on_ready (a mission giving up when a
        // spawn times out) cancels every other pending spawn for good, and each model is
        // released once. Spawns queued from on_ready are kept.
        {
            std::string director_src;
            std::string nav_src;
            CHECK(read_file_text(lib_src_dir / "npc_director.luau", director_src));
            CHECK(read_file_text(lib_src_dir / "world_nav.luau", nav_src));
            TempDir npc("npc-director");
            CHECK(!npc.path.empty());
            CHECK(std::filesystem::create_directories(npc.path / "lib"));
            CHECK(npc.write("lib/npc_director.luau", director_src));
            CHECK(npc.write("lib/world_nav.luau", nav_src));
            CHECK(npc.write("npc.luau", R"(
                local NpcDirector = require("npc_director")
                local loaded, releases, created = false, 0, 0
                local h = NpcDirector.hooks
                h.resolve_model = function(m) return "0x0000000000000001" end
                h.request_model = function() return true end
                h.has_model_loaded = function() return loaded end
                h.release_model = function() releases += 1; return true end
                h.create_ped = function() created += 1; return true end
                h.find_spawned_ped = function() return if created > 0 then string.format("%016X", 0xA0 + created) else nil end
                h.entity_exists = function() return true end
                h.entity_dead = function() return false end
                h.delete_ped = function() return true end
                h.release_ped = function() return true end

                local dir = NpcDirector.Director.new({ auto_cleanup_on_unload = false })
                local fast = { model = "m", x = 1, y = 2, z = 3, snap_ground = false, timeout_ms = 50 }
                local slow = { model = "m", x = 1, y = 2, z = 3, snap_ground = false, timeout_ms = 100000 }
                local slow_ready = false
                dir:spawn_async(fast, function() dir:cleanup("release") end)
                dir:spawn_async(slow, function() slow_ready = true end)
                for _ = 1, 3 do dir:tick(0.03) end
                assert(dir:pending_count() == 0, "pending after cleanup: " .. dir:pending_count())
                loaded = true
                for _ = 1, 5 do dir:tick(0.03) end
                assert(not slow_ready and created == 0 and dir:count() == 0, "a cancelled spawn came back")
                assert(releases == 2, "models released " .. releases .. " times, not 2")

                -- A spawn queued from on_ready is kept and finishes.
                local chained = false
                dir:spawn_async(fast, function()
                    dir:spawn_async(fast, function(ped) chained = ped ~= nil end)
                end)
                for _ = 1, 5 do dir:tick(0.03) end
                assert(chained and dir:count() == 2, "the chained spawn was lost")
                vise.log("npc director ok")
            )"));
            Host host;
            CHECK(host.start() && host.watch(npc.path) == VISE_OK);
            CHECK(host.core.dispatch(0.25) == VISE_OK && host.core.dispatch(0.25) == VISE_OK);
            CHECK(host.logs.reload_failures == 0u && host.logs.last_info() == "npc director ok");
            host.plugin.stop();
        }

        // ViseHelpers.model_hash64 (pure Luau) must match vise.mm3_64 and the game's
        // model-name table: A-Z fold to a-z and a backslash folds to a slash.
        {
            std::string helpers_src;
            CHECK(read_file_text(lib_src_dir / "vise_helpers.luau", helpers_src));
            TempDir helpers("helpers-hash");
            CHECK(!helpers.path.empty());
            CHECK(std::filesystem::create_directories(helpers.path / "lib"));
            CHECK(helpers.write("lib/vise_helpers.luau", helpers_src));
            CHECK(helpers.write("hash.luau", R"(
                local H = require("vise_helpers")
                local bs = string.char(92)
                assert(H.model_hash64("banshee") == "0x4892BE1F9E76DE37")
                for _, name in { "adder", "BANSHEE", "a_name_longer_than_16_bytes", "a" .. bs .. "b",
                                 "props" .. bs .. "Crate", "folder" .. bs .. "a_name_past_sixteen" } do
                    assert(H.model_hash64(name) == vise.mm3_64(name), name)
                end
                vise.log("helpers hash ok")
            )"));
            Host host;
            CHECK(host.start() && host.watch(helpers.path) == VISE_OK);
            CHECK(host.core.dispatch(0.25) == VISE_OK && host.core.dispatch(0.25) == VISE_OK);
            CHECK(host.logs.reload_failures == 0u && host.logs.last_info() == "helpers hash ok");
            host.plugin.stop();
        }

        // A newly loaded bridge must ignore the last command left on disk.
        // Simulate the mailbox without touching the user's menu files.
        {
            TempDir mailbox("menu-mailbox");
            CHECK(!mailbox.path.empty());
            CHECK(std::filesystem::create_directories(mailbox.path / "lib"));
            CHECK(mailbox.write("lib/menu_bridge.luau", std::string(R"(
                local reads = 0
                local vise = { menu = { poll_cmd = function()
                    reads += 1
                    local seq = if reads <= 2 then 12 else 13
                    return '{"seq":' .. seq .. ',"menu_id":"tools","item_id":"run","type":"action"}'
                end } }
            )") + bridge_src));
            CHECK(mailbox.write("menu.luau", R"(
                local bridge = require("menu_bridge").new()
                local hits = 0
                bridge:add_menu("tools", "Tools"):add_action("run", "Run", "", function()
                    hits += 1
                end)
                assert(bridge:poll() == nil and hits == 0)
                assert(bridge:poll().seq == 13 and hits == 1)
                assert(bridge:poll() == nil and hits == 1)
                local reset = '{"session":"next","seq":1,"menu_id":"tools","item_id":"run","type":"action"}'
                assert(bridge:dispatch_command_json(reset) and hits == 2)
                assert(bridge:dispatch_command_json(reset) == nil and hits == 2)
                assert(bridge:dispatch_command_json('{"seq":2,"menu_id":"tools","item_id":"run","type":"toggle"}') == nil)
                vise.log("mailbox ok")
            )"));
            Host host;
            CHECK(host.start() && host.watch(mailbox.path) == VISE_OK);
            CHECK(host.core.dispatch(0.25) == VISE_OK && host.core.dispatch(0.25) == VISE_OK);
            CHECK(host.logs.reload_failures == 0u && host.logs.last_info() == "mailbox ok");
            host.plugin.stop();
        }

        TempDir root("lib-modules-vm");
        CHECK(!root.path.empty());
        const auto scripts_dir = root.path / "scripts";
        std::error_code ec;
        CHECK(std::filesystem::create_directories(scripts_dir / "lib", ec) && !ec);

        {
            std::ofstream out(scripts_dir / "lib" / "math_helpers.luau",
                              std::ios::binary | std::ios::trunc);
            out.write(math_src.data(), static_cast<std::streamsize>(math_src.size()));
            CHECK(!!out);
        }
        {
            std::ofstream out(scripts_dir / "lib" / "vehicle_helpers.luau",
                              std::ios::binary | std::ios::trunc);
            out.write(vehicle_src.data(), static_cast<std::streamsize>(vehicle_src.size()));
            CHECK(!!out);
        }
        {
            std::ofstream out(scripts_dir / "lib" / "menu_bridge.luau",
                              std::ios::binary | std::ios::trunc);
            out.write(bridge_src.data(), static_cast<std::streamsize>(bridge_src.size()));
            CHECK(!!out);
        }

        {
            std::ofstream out(scripts_dir / "verify_libs.luau",
                              std::ios::binary | std::ios::trunc);
            out << R"(
                local Math = require("math_helpers")
                local MenuBridge = require("menu_bridge")

                -- Verify math_helpers functions
                assert(Math.clamp(150, 0, 100) == 100)
                assert(Math.clamp(-5, 0, 100) == 0)
                assert(Math.lerp(10, 20, 0.5) == 15)
                assert(Math.inv_lerp(10, 20, 15) == 0.5)
                assert(Math.remap(50, 0, 100, 0, 200, true) == 100)
                assert(Math.round(2.6) == 3 and Math.round(-2.6) == -3)
                local Vehicle = require("vehicle_helpers")
                assert(Vehicle.format_heading(0) == "000 deg N")
                -- A heading that is not a number printed as -9223372036854775808; NaN decimals raised an error
                assert(Vehicle.format_heading(0 / 0) == "--- deg" and Vehicle.format_heading(math.huge) == "--- deg")
                assert(Vehicle.format_telemetry(10, 0 / 0) == "36.0 KM/H | --- deg")
                assert(Vehicle.format_speed(10, false, 0 / 0) == "36 KM/H")
                assert(Math.round(2.5) == 3 and Math.round(-2.5) == -3)
                -- v + 0.5 rounds up to 1.0 here, and past 2^52 it moves odd integers to the next even one
                assert(Math.round(0.49999999999999994) == 0 and Math.round(-0.49999999999999994) == 0)
                assert(Math.round(4503599627370497) == 4503599627370497)
                assert(Math.round(-4503599627370497) == -4503599627370497)
                assert(math.abs(Math.vec3_dist(0, 0, 0, 3, 4, 0) - 5.0) < 1e-6)
                local nx, ny, nz = Math.vec3_normalize(0, 5, 0)
                assert(math.abs(nx) < 1e-6 and math.abs(ny - 1.0) < 1e-6 and math.abs(nz) < 1e-6)

                -- Verify vise.menu surface is read-only and enforces validation/size cap
                assert(type(vise.menu) == "table")
                assert(type(vise.menu.sync) == "function")
                assert(type(vise.menu.poll_cmd) == "function")
                local ok_ro = pcall(function() vise.menu.sync = nil end)
                assert(not ok_ro, "vise.menu must be read-only")
                assert(vise.menu.sync("") == false)
                assert(vise.menu.sync("not-json") == false)
                assert(vise.menu.sync("[1,2,3]") == false)
                assert(vise.menu.sync(string.rep("A", 33000)) == false)

                -- Verify menu_bridge sanitization, JSON encoding, builder & command dispatch
                assert(MenuBridge.sanitize_id("cruise control!@#_1.0") == "cruisecontrol_1.0")
                assert(MenuBridge.escape_json('a"b\\c\nd') == 'a\\"b\\\\c\\nd')
                local encoded = MenuBridge.encode_json({ b = 2, a = { 1, true, "ok" } })
                assert(encoded == '{"a":[1,true,"ok"],"b":2}', "unexpected encode_json: " .. encoded)

                local bridge = MenuBridge.new()
                local page = bridge:add_menu("cruise_control", "Cruise Control", "Speed lock")
                local toggle_hits = 0
                local last_toggle = false
                local action_hits = 0

                page:add_toggle("cruise_engaged", "Engage Cruise", "Lock speed", false, function(on)
                    toggle_hits += 1
                    last_toggle = on
                end)
                page:add_action("speed_up", "+10 KM/H", "Increase speed", function()
                    action_hits += 1
                end)

                local json_out = bridge:to_json()
                assert(not pcall(function() page:add_action("cruise_engaged!", "Duplicate") end))
                assert(not pcall(function() page:add_toggle("speed_up?", "Duplicate") end))
                assert(not pcall(function() MenuBridge.new():add_menu("cruise_control!", "Duplicate") end))
                assert(bridge:to_json() == json_out)
                local euro = string.char(226, 130, 172)
                assert(MenuBridge.sanitize_text("ab" .. euro, 4) == "ab")
                assert(MenuBridge.sanitize_text("ab" .. euro, 5) == "ab" .. euro)
                assert(MenuBridge.sanitize_text("abc", 0) == "")
                assert(string.find(json_out, '"menus":[{', 1, true) ~= nil)
                assert(string.find(json_out, '"id":"cruise_control"', 1, true) ~= nil)
                assert(string.find(json_out, '"type":"toggle","value":false', 1, true) ~= nil)
                assert(string.find(json_out, '"type":"action"', 1, true) ~= nil)

                local cmd1 = bridge:dispatch_command_json(
                    '{"seq":1,"menu_id":"cruise_control","item_id":"cruise_engaged","type":"toggle","value":true}'
                )
                assert(cmd1 ~= nil and cmd1.seq == 1 and toggle_hits == 1 and last_toggle == true)
                assert(page:get_toggle("cruise_engaged") == true)

                -- Duplicate seq must be ignored
                local dup = bridge:dispatch_command_json(
                    '{"seq":1,"menu_id":"cruise_control","item_id":"cruise_engaged","type":"toggle","value":false}'
                )
                assert(dup == nil and toggle_hits == 1)

                local cmd2 = bridge:dispatch_command_json(
                    '{"seq":2,"menu_id":"cruise_control","item_id":"speed_up","type":"action","value":false}'
                )
                assert(cmd2 ~= nil and cmd2.seq == 2 and action_hits == 1)

                local key_fn = MenuBridge.bind_key("BACKSLASH", { shift = true })
                assert(type(key_fn) == "function" and key_fn() == false)

                vise.log("MENU_BRIDGE_AND_LIBS_OK")
            )";
            CHECK(!!out);
        }

        Host host;
        CHECK(host.start());
        CHECK(host.watch(scripts_dir) == VISE_OK);
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.logs.reload_failures == 0u);
        CHECK(host.logs.tick_failures == 0u);
        CHECK(std::find(host.logs.infos.begin(), host.logs.infos.end(),
                        "MENU_BRIDGE_AND_LIBS_OK") != host.logs.infos.end());
        host.plugin.stop();
    }

    return true;
}

// scripts/lib/list_menu_helpers.luau against a fake game list menu: the natives
// it calls are mocks that log what the game would be asked to do.
struct MockListMenu {
    std::map<uint32_t, std::string> names;   // label hash -> name, for the call log
    std::vector<uint32_t> game_labels;       // labels the fake game has
    std::map<uint32_t, std::string> words;   // words set with VISE::_SET_TEXT_LABEL
    std::map<uint64_t, uint32_t> texts;      // localized text -> its label
    uint64_t next_text = 0x1000u;
    std::vector<std::string> calls;          // list and label calls, in order
    uint32_t pressed = 0;                    // the input action held down this tick
    bool down_frame_seen = true;             // false: it went down on a frame between script
                                             // ticks, so IS_CONTROL_JUST_PRESSED misses it
    int32_t command = 0;                     // what the driver script does this tick
    bool labels_offered = true;              // false: the text label natives raise

    std::string name_of(uint32_t label) const
    {
        const auto it = names.find(label);
        if (it != names.end())
            return it->second;
        char hex[16];
        std::snprintf(hex, sizeof(hex), "0x%08X", static_cast<unsigned>(label));
        return hex;
    }

    bool has(uint32_t label) const
    {
        return std::find(game_labels.begin(), game_labels.end(), label) != game_labels.end();
    }
};

MockListMenu& list_mock(void* user) noexcept
{
    return *static_cast<MockListMenu*>(user);
}

vise_status_t mock_list_set_label(void* user, vise::core::NativeCallContext& ctx) noexcept
{
    auto& st = list_mock(user);
    if (!st.labels_offered)
        return VISE_ERR_NOT_SUPPORTED;
    const auto label = static_cast<uint32_t>(ctx.arg_u64(0u));
    const auto* text = static_cast<const char*>(ctx.arg_ptr(1u));
    if (text == nullptr)
        return VISE_ERR_INVALID_ARG;
    if (!st.has(label)) {
        st.calls.push_back("set " + st.name_of(label) + " missing");
        ctx.set_return_u64(0u);
        return VISE_OK;
    }
    st.words[label] = text;
    st.calls.push_back("set " + st.name_of(label) + " = " + text);
    ctx.set_return_u64(1u);
    return VISE_OK;
}

vise_status_t mock_list_clear_label(void* user, vise::core::NativeCallContext& ctx) noexcept
{
    auto& st = list_mock(user);
    if (!st.labels_offered)
        return VISE_ERR_NOT_SUPPORTED;
    const auto label = static_cast<uint32_t>(ctx.arg_u64(0u));
    const bool had = st.words.erase(label) != 0u;
    st.calls.push_back("clear " + st.name_of(label));
    ctx.set_return_u64(had ? 1u : 0u);
    return VISE_OK;
}

vise_status_t mock_list_clear_items(void* user, vise::core::NativeCallContext&) noexcept
{
    list_mock(user).calls.push_back("items cleared");
    return VISE_OK;
}

vise_status_t mock_list_create_text(void* user, vise::core::NativeCallContext& ctx) noexcept
{
    auto& st = list_mock(user);
    if (ctx.arg_i32(0u) != 0 || ctx.arg_u64(2u) != 0u)
        st.calls.push_back("create text with unexpected arguments");
    const uint64_t text = st.next_text++;
    st.texts[text] = static_cast<uint32_t>(ctx.arg_u64(1u));
    ctx.set_return_u64(text);
    return VISE_OK;
}

vise_status_t mock_list_insert(void* user, vise::core::NativeCallContext& ctx) noexcept
{
    auto& st = list_mock(user);
    const auto text = st.texts.find(ctx.arg_u64(0u));
    if (text == st.texts.end()) {
        st.calls.push_back("row from an unknown text");
        return VISE_OK;
    }
    const uint64_t enabled = ctx.arg_u64(2u);
    if (ctx.arg_u64(1u) != 1u || enabled > 1u || ctx.arg_u64(3u) != 1u || ctx.arg_i32(4u) != -1)
        st.calls.push_back("row with unexpected arguments");
    // The row shows the label's words as they are now; "(grey)" when inserted
    // greyed (the third argument false).
    const auto words = st.words.find(text->second);
    st.calls.push_back("row " + (words != st.words.end() ? words->second : st.name_of(text->second)) +
                       (enabled == 0u ? " (grey)" : ""));
    return VISE_OK;
}

vise_status_t mock_list_item_state(void* user, vise::core::NativeCallContext& ctx) noexcept
{
    auto& st = list_mock(user);
    const uint64_t enabled = ctx.arg_u64(0u);
    if (enabled > 1u)
        st.calls.push_back("state with unexpected arguments");
    st.calls.push_back("state " + std::to_string(ctx.arg_i32(1u)) + (enabled != 0u ? " on" : " off"));
    return VISE_OK;
}

vise_status_t mock_list_highlight(void* user, vise::core::NativeCallContext& ctx) noexcept
{
    list_mock(user).calls.push_back("highlight " + std::to_string(ctx.arg_i32(0u)));
    return VISE_OK;
}

vise_status_t mock_list_open(void* user, vise::core::NativeCallContext& ctx) noexcept
{
    auto& st = list_mock(user);
    const uint64_t xy = ctx.arg_u64(0u);
    const float x = std::bit_cast<float>(static_cast<uint32_t>(xy & 0xFFFFFFFFu));
    const float y = std::bit_cast<float>(static_cast<uint32_t>(xy >> 32u));
    const float z = std::bit_cast<float>(static_cast<uint32_t>(ctx.arg_u64(1u) & 0xFFFFFFFFu));
    if (ctx.arg_f32(2u) != 0.0f || ctx.arg_i32(3u) != 0)
        st.calls.push_back("open with unexpected arguments");
    char line[96];
    std::snprintf(line, sizeof(line), "open %g %g %g", static_cast<double>(x), static_cast<double>(y),
                  static_cast<double>(z));
    st.calls.emplace_back(line);
    return VISE_OK;
}

vise_status_t mock_list_close(void* user, vise::core::NativeCallContext&) noexcept
{
    list_mock(user).calls.push_back("close");
    return VISE_OK;
}

vise_status_t mock_list_pressed(void* user, vise::core::NativeCallContext& ctx) noexcept
{
    const auto& st = list_mock(user);
    const bool down = ctx.arg_i32(0u) == 0 && st.pressed != 0u &&
                      static_cast<uint32_t>(ctx.arg_u64(1u)) == st.pressed;
    ctx.set_return_u64(down ? 1u : 0u);
    return VISE_OK;
}

vise_status_t mock_list_just_pressed(void* user, vise::core::NativeCallContext& ctx) noexcept
{
    const auto& st = list_mock(user);
    const bool pressed = ctx.arg_i32(0u) == 0 && st.pressed != 0u && st.down_frame_seen &&
                         static_cast<uint32_t>(ctx.arg_u64(1u)) == st.pressed;
    ctx.set_return_u64(pressed ? 1u : 0u);
    return VISE_OK;
}

vise_status_t mock_list_command(void* user, vise::core::NativeCallContext& ctx) noexcept
{
    auto& st = list_mock(user);
    ctx.set_return_i32(st.command);
    st.command = 0;
    return VISE_OK;
}

// Each tick: run the command the test gave (TEST::_LIST_COMMAND), then
// ListMenu.update(), logging what both report.
constexpr std::string_view list_driver_src = R"luau(
local ListMenu = require("list_menu_helpers")
local OPEN_LABEL = vise.joaat("INTERACT_OPEN")
local ROWS = { "Alpha", "Beta", OPEN_LABEL }

local function try(rows, options)
    local ok, why = ListMenu.open(rows, options)
    if ok then
        vise.log("OPEN ok")
    else
        vise.log("OPEN fail: " .. tostring(why))
    end
end

local function set(row, on)
    local ok, why = ListMenu.set_enabled(row, on)
    if ok then
        vise.log("SET ok")
    else
        vise.log("SET fail: " .. tostring(why))
    end
end

local commands = {
    [1] = function() try(ROWS) end,
    [2] = function() try(ROWS, { highlight = ListMenu.highlighted(), stay_open = true }) end,
    [3] = function() try({ OPEN_LABEL }, { x = 1, y = 2, z = 3 }) end,
    [4] = function()
        local rows = {}
        for i = 1, 13 do
            rows[i] = OPEN_LABEL
        end
        try(rows)
    end,
    [5] = function() try({ "" }) end,
    [6] = function() try({ "two\nlines" }) end,
    [7] = function() try({ "Alpha" }, { highlight = 2 }) end,
    [8] = function()
        local pool = ListMenu.LABEL_POOL
        ListMenu.LABEL_POOL = { "INTERACT_DEFUSE" }
        try({ "Alpha", "Beta" })
        ListMenu.LABEL_POOL = pool
    end,
    [9] = function()
        ListMenu.close()
        vise.log("CLOSED")
    end,
    [10] = function() try({ vise.joaat("INTERACT_DEFUSE"), "Alpha" }) end,
    [11] = function()
        try({ "Alpha", { text = "Beta", enabled = false }, { text = OPEN_LABEL, enabled = false } })
    end,
    [12] = function() set(2, true) end,
    [13] = function() set(1, false) end,
    [14] = function() set(4, true) end,
    [15] = function()
        vise.log(string.format("ENABLED %s %s %s %s", tostring(ListMenu.is_enabled(1)),
            tostring(ListMenu.is_enabled(2)), tostring(ListMenu.is_enabled(3)), tostring(ListMenu.is_enabled(4))))
    end,
    [16] = function() try({ { text = "Alpha", enabled = "no" } }) end,
    [17] = function() try({ { enabled = false } }) end,
    [18] = function()
        try({ "~g~Cash~s~", "~p~BuckMe~s~", { text = "~c~Unavailable~s~", enabled = false },
            "<font color='#00FF00' size='18'>Cash</font>" })
    end,
}

vise.on_tick(function()
    local run = commands[vise.native.call("TEST::_LIST_COMMAND", "->i32")]
    if run then
        run()
    end
    local event, row = ListMenu.update()
    if event then
        vise.log("EVENT " .. event .. " " .. tostring(row))
    end
end)
vise.log("DRIVER loaded")
)luau";

// One tick with `pressed` held down (0: nothing). `down_frame_seen` false: the
// button went down on a frame between script ticks, or was already down.
bool list_tick(Host& host, MockListMenu& st, uint32_t pressed = 0u, int32_t command = 0,
               bool down_frame_seen = true)
{
    st.pressed = pressed;
    st.command = command;
    st.down_frame_seen = down_frame_seen;
    const bool ok = host.core.dispatch(1.0 / 60.0) == VISE_OK;
    st.pressed = 0u;
    st.down_frame_seen = true;
    return ok && host.logs.tick_failures == 0u && host.logs.reload_failures == 0u;
}

// True when the calls since the last check are exactly `want`; clears them.
bool list_calls_are(MockListMenu& st, const char* step, std::initializer_list<std::string_view> want)
{
    const bool same = std::equal(st.calls.begin(), st.calls.end(), want.begin(), want.end());
    if (!same) {
        std::fprintf(stderr, "%s: list menu calls differ\n  got:\n", step);
        for (const auto& call : st.calls)
            std::fprintf(stderr, "    %s\n", call.c_str());
        std::fprintf(stderr, "  want:\n");
        for (const auto& call : want)
            std::fprintf(stderr, "    %.*s\n", static_cast<int>(call.size()), call.data());
    }
    st.calls.clear();
    return same;
}

// True when `ticks` ticks pass with no list or label calls.
bool list_quiet_ticks(Host& host, MockListMenu& st, int ticks)
{
    for (int i = 0; i < ticks; ++i) {
        if (!list_tick(host, st) || !st.calls.empty()) {
            std::fprintf(stderr, "quiet tick %d of %d: %zu call(s)\n", i + 1, ticks, st.calls.size());
            return false;
        }
    }
    return true;
}

bool list_logged(const Host& host, std::string_view line)
{
    return std::find(host.logs.infos.begin(), host.logs.infos.end(), line) != host.logs.infos.end();
}

bool list_menu_helpers_tests()
{
    const auto examples_dir = std::filesystem::path(luau_examples_dir);
    std::string module_src;
    std::string example_src;
    CHECK(read_file_text(examples_dir.parent_path() / "lib" / "list_menu_helpers.luau", module_src));
    CHECK(read_file_text(examples_dir / "list_menu.luau", example_src));

    // ListMenu.LABEL_POOL, in order. The fake game lacks INTERACT_THREATEN, so
    // the module must skip it.
    constexpr std::array<std::string_view, 12> pool{
        "INTERACT_DEFUSE", "INTERACT_THREATEN", "INTERACT_INTIMIDATE", "INTERACT_LOOT",
        "INTERACT_ROB", "INTERACT_INSPECT", "INTERACT_SEARCH", "INTERACT_SELL",
        "INTERACT_GIVE", "INTERACT_HELP", "INTERACT_BUY", "INTERACT_DRINK",
    };
    MockListMenu st;
    for (const auto name : pool) {
        const uint32_t label = vise::core::joaat(name);
        st.names[label] = std::string(name);
        if (name != "INTERACT_THREATEN")
            st.game_labels.push_back(label);
    }
    const uint32_t open_label = vise::core::joaat("INTERACT_OPEN");
    st.names[open_label] = "INTERACT_OPEN";
    st.game_labels.push_back(open_label);
    const uint32_t up = vise::core::joaat("INPUT_GAME_MENU_UP");
    const uint32_t down = vise::core::joaat("INPUT_GAME_MENU_DOWN");
    const uint32_t accept = vise::core::joaat("INPUT_GAME_MENU_ACCEPT");
    const uint32_t cancel = vise::core::joaat("INPUT_GAME_MENU_CANCEL");

    vise::core::NativeRegistry reg;
    // VISE::_SET_TEXT_LABEL / _CLEAR_TEXT_LABEL ("VISETXL1" / "VISETXL0").
    CHECK(reg.register_native(0x5649534554584C31ULL, mock_list_set_label, &st, "VISE::_SET_TEXT_LABEL") == VISE_OK);
    CHECK(reg.register_native(0x5649534554584C30ULL, mock_list_clear_label, &st, "VISE::_CLEAR_TEXT_LABEL") == VISE_OK);
    CHECK(reg.register_native(0x868B9264EC2C9BAAULL, mock_list_clear_items, &st, "TASK::_TASK_CLEAR_LIST_MENU_ITEMS") == VISE_OK);
    CHECK(reg.register_native(0x2383CE86E9D52467ULL, mock_list_create_text, &st, "HUD::_CREATE_LOCALIZED_TEXT") == VISE_OK);
    CHECK(reg.register_native(0x3D12B03B73A11760ULL, mock_list_insert, &st, "HUD::_INSERT_LIST_MENU_ITEM") == VISE_OK);
    CHECK(reg.register_native(0x2C6E0E183E98C78FULL, mock_list_highlight, &st, "HUD::_SET_ENTITY_LIST_MENU_HIGHLIGHT") == VISE_OK);
    CHECK(reg.register_native(0x99E3B31A96BBCDB7ULL, mock_list_open, &st, "HUD::_OPEN_LIST_MENU_AT_COORDS") == VISE_OK);
    CHECK(reg.register_native(0x147BAA06E0592E15ULL, mock_list_close, &st, "HUD::_CLOSE_LIST_MENU") == VISE_OK);
    CHECK(reg.register_native(0x9D63480FCE794239ULL, mock_list_item_state, &st, "HUD::_UPDATE_LIST_MENU_ITEM_STATE") == VISE_OK);
    CHECK(reg.register_native(0xE224B6D0A7FBE8EFULL, mock_list_just_pressed, &st, "PAD::IS_CONTROL_JUST_PRESSED") == VISE_OK);
    CHECK(reg.register_native(0x6A8DA5B50C5DE432ULL, mock_list_pressed, &st, "PAD::IS_CONTROL_PRESSED") == VISE_OK);
    CHECK(reg.register_native(0x5445535400000001ULL, mock_list_command, &st, "TEST::_LIST_COMMAND") == VISE_OK);

    TempDir dir("list-menu");
    CHECK(!dir.path.empty());
    std::error_code ec;
    CHECK(std::filesystem::create_directories(dir.path / "lib", ec) && !ec);
    CHECK(dir.write("lib/list_menu_helpers.luau", module_src));
    CHECK(dir.write("list_driver.luau", list_driver_src));

    {
        Host host;
        host.core.set_native_registry(&reg);
        CHECK(host.start());
        CHECK(host.watch(dir.path) == VISE_OK);

        // Words a reload left on a pool label go back on the first update. (The
        // watcher loads a script after two scans 0.25 s apart that agree.)
        st.words[vise::core::joaat("INTERACT_DEFUSE")] = "left over";
        for (int i = 0; i < 4 && st.calls.empty(); ++i)
            CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(list_logged(host, "DRIVER loaded"));
        CHECK(st.words.empty());
        CHECK(st.calls.size() == pool.size());
        for (std::size_t i = 0; i < pool.size(); ++i)
            CHECK(st.calls[i] == "clear " + std::string(pool[i]));
        st.calls.clear();
        CHECK(list_quiet_ticks(host, st, 2));

        // Open: one lent label per row of words (INTERACT_THREATEN is missing,
        // so Beta gets the next one), the game label row as it is, the
        // highlight, then the plain list at 0, 0, 0.
        CHECK(list_tick(host, st, 0u, 1));
        CHECK(list_logged(host, "OPEN ok"));
        CHECK(list_calls_are(st, "open", {
            "set INTERACT_DEFUSE = Alpha", "set INTERACT_THREATEN missing", "set INTERACT_INTIMIDATE = Beta",
            "items cleared", "row Alpha", "row Beta", "row INTERACT_OPEN", "highlight 0", "open 0 0 0"}));
        // The highlight is set again 5 ticks in (counting the open's tick).
        CHECK(list_quiet_ticks(host, st, 3));
        CHECK(list_tick(host, st));
        CHECK(list_calls_are(st, "after open", {"highlight 0"}));

        // Presses are followed, wrapping at both ends, and never answered with
        // a highlight on the same tick: down, down, down (wraps to row 1), up
        // (wraps to row 3), letting go between two presses of one button. The
        // highlight is set 15 ticks after the last press.
        CHECK(list_tick(host, st, down));
        CHECK(list_tick(host, st));
        CHECK(list_tick(host, st, down));
        CHECK(list_tick(host, st));
        CHECK(list_tick(host, st, down));
        CHECK(list_tick(host, st, up));
        CHECK(st.calls.empty());
        CHECK(list_quiet_ticks(host, st, 13));
        CHECK(list_tick(host, st));
        CHECK(list_calls_are(st, "after presses", {"highlight 2"}));

        // A picks row 3 and closes the list; the lent labels go back.
        CHECK(list_tick(host, st, accept));
        CHECK(list_logged(host, "EVENT picked 3"));
        CHECK(list_calls_are(st, "pick", {"close", "clear INTERACT_DEFUSE", "clear INTERACT_INTIMIDATE"}));
        CHECK(st.words.empty());
        CHECK(list_quiet_ticks(host, st, 2));
        host.logs.infos.clear();

        // stay_open, opened on the row picked last: A reports the pick and
        // keeps the list, the highlight is set 10 ticks later, B closes it.
        CHECK(list_tick(host, st, 0u, 2));
        CHECK(list_calls_are(st, "open stay_open", {
            "set INTERACT_DEFUSE = Alpha", "set INTERACT_THREATEN missing", "set INTERACT_INTIMIDATE = Beta",
            "items cleared", "row Alpha", "row Beta", "row INTERACT_OPEN", "highlight 2", "open 0 0 0"}));
        CHECK(list_tick(host, st, accept));
        CHECK(list_logged(host, "EVENT picked 3"));
        CHECK(list_quiet_ticks(host, st, 8));
        CHECK(list_tick(host, st));
        CHECK(list_calls_are(st, "after a pick that stays open", {"highlight 2"}));
        CHECK(list_tick(host, st, cancel));
        CHECK(list_logged(host, "EVENT back 3"));
        CHECK(list_calls_are(st, "back", {"close", "clear INTERACT_DEFUSE", "clear INTERACT_INTIMIDATE"}));

        // Game labels need no lent label; x, y, z pin the list.
        CHECK(list_tick(host, st, 0u, 3));
        CHECK(list_calls_are(st, "pinned", {"items cleared", "row INTERACT_OPEN", "highlight 0", "open 1 2 3"}));
        // Opening again closes the open list first.
        CHECK(list_tick(host, st, 0u, 1));
        CHECK(list_calls_are(st, "open again", {
            "close", "set INTERACT_DEFUSE = Alpha", "set INTERACT_THREATEN missing",
            "set INTERACT_INTIMIDATE = Beta", "items cleared", "row Alpha", "row Beta", "row INTERACT_OPEN",
            "highlight 0", "open 0 0 0"}));
        CHECK(list_tick(host, st, 0u, 9));
        CHECK(list_logged(host, "CLOSED"));
        CHECK(list_calls_are(st, "close", {"close", "clear INTERACT_DEFUSE", "clear INTERACT_INTIMIDATE"}));
        // A pool label shown as a game label row is not lent to another row.
        CHECK(list_tick(host, st, 0u, 10));
        CHECK(list_calls_are(st, "pool label as a row", {
            "set INTERACT_THREATEN missing", "set INTERACT_INTIMIDATE = Alpha", "items cleared",
            "row INTERACT_DEFUSE", "row Alpha", "highlight 0", "open 0 0 0"}));
        CHECK(list_tick(host, st, 0u, 9));
        CHECK(list_calls_are(st, "close 2", {"close", "clear INTERACT_INTIMIDATE"}));
        CHECK(list_quiet_ticks(host, st, 2));

        // Greyed rows go in greyed. The highlight still stops on one, and A on
        // it is "blocked": no pick, no close, the highlight set 10 ticks later.
        host.logs.infos.clear();
        CHECK(list_tick(host, st, 0u, 11));
        CHECK(list_logged(host, "OPEN ok"));
        CHECK(list_calls_are(st, "open with greyed rows", {
            "set INTERACT_DEFUSE = Alpha", "set INTERACT_THREATEN missing", "set INTERACT_INTIMIDATE = Beta",
            "items cleared", "row Alpha", "row Beta (grey)", "row INTERACT_OPEN (grey)", "highlight 0",
            "open 0 0 0"}));
        CHECK(list_quiet_ticks(host, st, 3));
        CHECK(list_tick(host, st));
        CHECK(list_calls_are(st, "after open with greyed rows", {"highlight 0"}));
        CHECK(list_tick(host, st, 0u, 15));
        CHECK(list_logged(host, "ENABLED true false false false"));
        CHECK(list_tick(host, st, down));
        CHECK(list_tick(host, st, accept));
        CHECK(list_logged(host, "EVENT blocked 2"));
        CHECK(!list_logged(host, "EVENT picked 2"));
        CHECK(st.calls.empty());
        CHECK(list_quiet_ticks(host, st, 8));
        CHECK(list_tick(host, st));
        CHECK(list_calls_are(st, "after a blocked A", {"highlight 1"}));
        // set_enabled un-greys row 2 of the open list; A on it is a pick then.
        CHECK(list_tick(host, st, 0u, 12));
        CHECK(list_logged(host, "SET ok"));
        CHECK(list_calls_are(st, "un-grey row 2", {"state 1 on"}));
        CHECK(list_tick(host, st, accept));
        CHECK(list_logged(host, "EVENT picked 2"));
        CHECK(list_calls_are(st, "pick after un-grey", {"close", "clear INTERACT_DEFUSE", "clear INTERACT_INTIMIDATE"}));
        // Closed: set_enabled is refused; is_enabled keeps the last list's.
        host.logs.infos.clear();
        CHECK(list_tick(host, st, 0u, 12));
        CHECK(list_logged(host, "SET fail: the list is not open"));
        CHECK(list_tick(host, st, 0u, 15));
        CHECK(list_logged(host, "ENABLED true true false false"));
        CHECK(st.calls.empty());
        // Opening again starts from the rows given; set_enabled greys row 1
        // and refuses a row the list does not have.
        CHECK(list_tick(host, st, 0u, 11));
        CHECK(list_calls_are(st, "open with greyed rows again", {
            "set INTERACT_DEFUSE = Alpha", "set INTERACT_THREATEN missing", "set INTERACT_INTIMIDATE = Beta",
            "items cleared", "row Alpha", "row Beta (grey)", "row INTERACT_OPEN (grey)", "highlight 0",
            "open 0 0 0"}));
        host.logs.infos.clear();
        CHECK(list_tick(host, st, 0u, 13));
        CHECK(list_logged(host, "SET ok"));
        CHECK(list_calls_are(st, "grey row 1", {"state 0 off"}));
        CHECK(list_tick(host, st, 0u, 14));
        CHECK(list_logged(host, "SET fail: row 4 is not one of the rows"));
        CHECK(st.calls.empty());
        CHECK(list_tick(host, st, 0u, 15));
        CHECK(list_logged(host, "ENABLED false false false false"));
        CHECK(list_tick(host, st, accept));
        CHECK(list_logged(host, "EVENT blocked 1"));
        CHECK(st.calls.empty());
        CHECK(list_tick(host, st, cancel));
        CHECK(list_logged(host, "EVENT back 1"));
        CHECK(list_calls_are(st, "back from greyed rows", {"close", "clear INTERACT_DEFUSE", "clear INTERACT_INTIMIDATE"}));
        CHECK(list_quiet_ticks(host, st, 2));

        // Text markup reaches the native label verbatim, with regular row
        // arguments. This mock cannot determine how the game renders it.
        host.logs.infos.clear();
        CHECK(list_tick(host, st, 0u, 18));
        CHECK(list_logged(host, "OPEN ok"));
        CHECK(list_calls_are(st, "markup in label words", {
            "set INTERACT_DEFUSE = ~g~Cash~s~", "set INTERACT_THREATEN missing",
            "set INTERACT_INTIMIDATE = ~p~BuckMe~s~", "set INTERACT_LOOT = ~c~Unavailable~s~",
            "set INTERACT_ROB = <font color='#00FF00' size='18'>Cash</font>",
            "items cleared", "row ~g~Cash~s~", "row ~p~BuckMe~s~", "row ~c~Unavailable~s~ (grey)",
            "row <font color='#00FF00' size='18'>Cash</font>", "highlight 0", "open 0 0 0"}));
        CHECK(list_tick(host, st, 0u, 9));
        CHECK(list_calls_are(st, "close markup labels", {"close", "clear INTERACT_DEFUSE",
            "clear INTERACT_INTIMIDATE", "clear INTERACT_LOOT", "clear INTERACT_ROB"}));
        CHECK(st.words.empty());
        CHECK(list_quiet_ticks(host, st, 2));

        // Refused before any call: too many rows, empty words, a control
        // character, a highlight that is not a row, an enabled that is not a
        // boolean, a row table without text.
        host.logs.infos.clear();
        CHECK(list_tick(host, st, 0u, 4));
        CHECK(list_tick(host, st, 0u, 5));
        CHECK(list_tick(host, st, 0u, 6));
        CHECK(list_tick(host, st, 0u, 7));
        CHECK(list_tick(host, st, 0u, 16));
        CHECK(list_tick(host, st, 0u, 17));
        CHECK(st.calls.empty());
        CHECK(list_logged(host, "OPEN fail: 13 rows; at most 12"));
        CHECK(list_logged(host, "OPEN fail: row 1: words are empty"));
        CHECK(list_logged(host, "OPEN fail: row 1: words have a control character"));
        CHECK(list_logged(host, "OPEN fail: highlight is not one of the rows"));
        CHECK(list_logged(host, "OPEN fail: row 1: enabled is not true or false"));
        CHECK(list_logged(host, "OPEN fail: row 1 is neither words nor a label"));
        // Out of labels: nothing is left lent and the list is emptied.
        CHECK(list_tick(host, st, 0u, 8));
        CHECK(list_logged(host, "OPEN fail: no label left in ListMenu.LABEL_POOL for row 2"));
        CHECK(list_calls_are(st, "out of labels", {
            "set INTERACT_DEFUSE = Alpha", "items cleared", "clear INTERACT_DEFUSE"}));
        CHECK(st.words.empty());

        // Without text labels: words can't be shown, game labels still can.
        st.labels_offered = false;
        host.logs.infos.clear();
        CHECK(list_tick(host, st, 0u, 1));
        CHECK(list_calls_are(st, "no text labels", {"items cleared"}));
        CHECK(host.logs.infos.size() == 1u);
        CHECK(host.logs.infos[0].starts_with("OPEN fail: this VISE can't set text labels: "));
        CHECK(list_tick(host, st, 0u, 3));
        CHECK(list_logged(host, "OPEN ok"));
        CHECK(list_calls_are(st, "game labels only", {"items cleared", "row INTERACT_OPEN", "highlight 0", "open 1 2 3"}));
        CHECK(list_tick(host, st, cancel));
        CHECK(list_logged(host, "EVENT back 1"));
        CHECK(list_calls_are(st, "back without labels", {"close"}));

        // A press is a button down on this tick and up on the last. A tap whose
        // down frame fell between two script ticks is one, though
        // IS_CONTROL_JUST_PRESSED never reports it.
        CHECK(list_tick(host, st, 0u, 3));
        CHECK(list_calls_are(st, "open for a late tap", {"items cleared", "row INTERACT_OPEN", "highlight 0", "open 1 2 3"}));
        host.logs.infos.clear();
        CHECK(list_tick(host, st, accept, 0, false));
        CHECK(list_logged(host, "EVENT picked 1"));
        CHECK(list_calls_are(st, "late tap", {"close"}));

        // The A that opened the list is still down when it opens: no pick on
        // that tick or while it stays held. A new press after letting go is one.
        host.logs.infos.clear();
        CHECK(list_tick(host, st, accept, 3));
        CHECK(list_logged(host, "OPEN ok"));
        CHECK(list_calls_are(st, "open with A down", {"items cleared", "row INTERACT_OPEN", "highlight 0", "open 1 2 3"}));
        CHECK(list_tick(host, st, accept, 0, false));
        CHECK(list_tick(host, st, accept, 0, false));
        CHECK(host.logs.infos.size() == 1u);
        CHECK(list_tick(host, st));
        CHECK(list_tick(host, st, accept));
        CHECK(list_logged(host, "EVENT picked 1"));
        CHECK(list_calls_are(st, "A after letting go", {"close"}));

        // A button held down over several ticks is one press.
        st.labels_offered = true;
        host.logs.infos.clear();
        CHECK(list_tick(host, st, 0u, 1));
        CHECK(list_logged(host, "OPEN ok"));
        st.calls.clear();
        CHECK(list_tick(host, st, down));
        CHECK(list_tick(host, st, down, 0, false));
        CHECK(list_tick(host, st, down, 0, false));
        CHECK(list_tick(host, st));
        CHECK(list_tick(host, st, accept));
        CHECK(list_logged(host, "EVENT picked 2"));
        st.calls.clear();
        CHECK(host.logs.tick_failures == 0u && host.logs.reload_failures == 0u);
        // Reload with an open menu. The replacement does not import the helper
        // and cannot clean up the old VM's labels or release gameplay input.
        CHECK(list_tick(host, st, 0u, 1));
        CHECK(st.words.size() == 2u);
        st.calls.clear();
        CHECK(dir.write("list_driver.luau", "vise.log('replaced')"));
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(st.words.size() == 2u);
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(list_logged(host, "replaced"));
        CHECK(list_calls_are(st, "reload", {"close", "clear INTERACT_DEFUSE", "clear INTERACT_INTIMIDATE"}));
        CHECK(st.words.empty() && host.logs.unload_failures == 0u);
        host.plugin.stop();
    }

    // The example loads and ticks, with natives and without.
    TempDir example_dir("list-menu-example");
    CHECK(!example_dir.path.empty());
    CHECK(std::filesystem::create_directories(example_dir.path / "lib", ec) && !ec);
    CHECK(example_dir.write("lib/list_menu_helpers.luau", module_src));
    CHECK(example_dir.write("list_menu.luau", example_src));
    {
        st.labels_offered = true;
        Host host;
        host.core.set_native_registry(&reg);
        CHECK(host.start());
        CHECK(host.watch(example_dir.path) == VISE_OK);
        for (int i = 0; i < 4; ++i)
            CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(list_logged(host, "list_menu: loaded; Numpad+ = a list that closes on a pick, Numpad- = one that stays open, "
                                "Numpad* = grey a row"));
        CHECK(host.logs.tick_failures == 0u && host.logs.reload_failures == 0u);
        host.plugin.stop();
    }
    {
        Host host;
        CHECK(host.start());
        CHECK(host.watch(example_dir.path) == VISE_OK);
        for (int i = 0; i < 3; ++i)
            CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(list_logged(host, "list_menu: natives are not available here (offline host); nothing to do"));
        CHECK(host.logs.tick_failures == 0u && host.logs.reload_failures == 0u);
        host.plugin.stop();
    }

    return true;
}

bool age_file(const std::filesystem::path& file, std::chrono::seconds age)
{
    std::error_code ec;
    using clock = std::filesystem::file_time_type::clock;
    const auto back = std::chrono::duration_cast<clock::duration>(age);
    const auto now = clock::now();
    if (now < std::filesystem::file_time_type::min() + back)
        return false;
    std::filesystem::last_write_time(file, now - back, ec);
    return !ec;
}

// Holds a file so a content read fails while size and mtime still answer.
struct ContentLock {
#if defined(_WIN32)
    HANDLE handle = INVALID_HANDLE_VALUE;
    explicit ContentLock(const std::filesystem::path& file)
    {
        handle = ::CreateFileW(file.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING,
                               FILE_ATTRIBUTE_NORMAL, nullptr);
    }
    ~ContentLock()
    {
        if (handle != INVALID_HANDLE_VALUE)
            ::CloseHandle(handle);
    }
    bool ok() const noexcept { return handle != INVALID_HANDLE_VALUE; }
#else
    std::filesystem::path file;
    bool held = false;
    explicit ContentLock(const std::filesystem::path& path) : file(path)
    {
        if (::geteuid() == 0)
            return;
        std::error_code ec;
        std::filesystem::permissions(file, std::filesystem::perms::owner_read,
                                     std::filesystem::perm_options::remove, ec);
        held = !ec;
    }
    ~ContentLock()
    {
        if (!held)
            return;
        std::error_code ec;
        std::filesystem::permissions(
            file, std::filesystem::perms::owner_read | std::filesystem::perms::owner_write,
            std::filesystem::perm_options::add, ec);
    }
    bool ok() const noexcept { return held; }
#endif
    ContentLock(const ContentLock&) = delete;
    ContentLock& operator=(const ContentLock&) = delete;
};

bool directory_watch_fast_poll_tests()
{
    const std::string body_a = "return 1\n";
    const std::string body_b = "return 2\n";
    const std::string body_c = "return 3\n";
    CHECK(body_a.size() == body_b.size() && body_b.size() == body_c.size());

    // Settled files are not opened. A same-size edit that still shares a recent
    // timestamp is. Deleted, oversized, and new files keep the old results.
    {
        TempDir dir("unit-dw-fast");
        CHECK(!dir.path.empty());
        CHECK(dir.write("settled.luau", body_a));
        CHECK(dir.write("recent.luau", body_a));
        CHECK(dir.write("big.luau", std::string(vise::luau::min_max_source_bytes + 32u, 'x')));
        CHECK(age_file(dir.path / "settled.luau", std::chrono::seconds(30)));
        CHECK(age_file(dir.path / "big.luau", std::chrono::seconds(30)));
        std::error_code ec;
        CHECK(std::filesystem::create_directory(dir.path / "not_a_file.luau", ec) && !ec);
        std::filesystem::create_symlink(dir.path / "settled.luau", dir.path / "link.luau", ec);
        const bool linked = !ec;

        vise::luau::DirectoryWatch watch(dir.path, 8u, vise::luau::min_max_source_bytes);
        CHECK(watch.poll(0.25) == nullptr);
        CHECK(!watch.unavailable());
        CHECK(watch.last_content_reads() == 3u);
        const auto* snapshot = watch.poll(0.25);
        CHECK(snapshot != nullptr);
        CHECK(snapshot->size() == 2u);
        CHECK(snapshot->at(u8"settled.luau") == body_a);
        CHECK(snapshot->at(u8"recent.luau") == body_a);
        CHECK(!snapshot->contains(u8"not_a_file.luau"));
        CHECK(!snapshot->contains(u8"big.luau"));
        CHECK(watch.oversized().size() == 1u && watch.oversized().contains(u8"big.luau"));
        if (linked)
            CHECK(!snapshot->contains(u8"link.luau"));
        // settled and big are outside the grace window. recent still is.
        CHECK(watch.last_content_reads() == 1u);

        CHECK(age_file(dir.path / "recent.luau", std::chrono::seconds(30)));
        CHECK(watch.poll(0.25, true) == snapshot);
        CHECK(watch.last_content_reads() == 1u);
        CHECK(watch.poll(0.25, true) == snapshot);
        CHECK(watch.last_content_reads() == 0u);
        CHECK(snapshot->at(u8"settled.luau") == body_a);

        // Same size, same old mtime: the cached bytes stay, and nothing is opened.
        const auto settled_mtime = std::filesystem::last_write_time(dir.path / "settled.luau", ec);
        CHECK(!ec);
        CHECK(dir.write("settled.luau", body_b));
        std::filesystem::last_write_time(dir.path / "settled.luau", settled_mtime, ec);
        CHECK(!ec);
        CHECK(watch.poll(0.25, true) == snapshot);
        CHECK(watch.last_content_reads() == 0u);
        CHECK(snapshot->at(u8"settled.luau") == body_a);
        {
#if !defined(_WIN32)
            if (::geteuid() != 0)
#endif
            {
                ContentLock lock(dir.path / "settled.luau");
                CHECK(lock.ok());
                CHECK(watch.poll(0.25, true) == snapshot);
                CHECK(!watch.unavailable());
                CHECK(watch.last_content_reads() == 0u);
                CHECK(snapshot->at(u8"settled.luau") == body_a);
            }
        }

        // A recent same-size, same-mtime overwrite is still read.
        CHECK(dir.write("rapid.luau", body_a));
        CHECK(watch.poll(0.25) == nullptr);
        snapshot = watch.poll(0.25);
        CHECK(snapshot && snapshot->at(u8"rapid.luau") == body_a);
        const auto rapid_mtime = std::filesystem::last_write_time(dir.path / "rapid.luau", ec);
        CHECK(!ec);
        CHECK(dir.write("rapid.luau", body_b));
        std::filesystem::last_write_time(dir.path / "rapid.luau", rapid_mtime, ec);
        CHECK(!ec);
        CHECK(watch.poll(0.25, true) == nullptr);
        snapshot = watch.poll(0.25, true);
        CHECK(snapshot && snapshot->at(u8"rapid.luau") == body_b);

        // force_reload reads through an old matching timestamp.
        CHECK(age_file(dir.path / "rapid.luau", std::chrono::seconds(30)));
        CHECK(watch.poll(0.25, true) != nullptr);
        CHECK(watch.poll(0.25, true) != nullptr);
        CHECK(watch.last_content_reads() == 0u);
        const auto aged_rapid = std::filesystem::last_write_time(dir.path / "rapid.luau", ec);
        CHECK(!ec);
        CHECK(dir.write("rapid.luau", body_c));
        std::filesystem::last_write_time(dir.path / "rapid.luau", aged_rapid, ec);
        CHECK(!ec);
        CHECK(watch.poll(0.25, true) != nullptr);
        CHECK(watch.last_content_reads() == 0u);
        CHECK(watch.poll(0.25, true, true) == nullptr);
        CHECK(watch.last_content_reads() >= 1u);
        snapshot = watch.poll(0.25, true, true);
        CHECK(snapshot && snapshot->at(u8"rapid.luau") == body_c);
        CHECK(watch.last_content_reads() >= 1u);
        CHECK(watch.poll(0.25, true) == snapshot);
        CHECK(watch.last_content_reads() == 0u);

        // Deleting evicts the cache: the same size and old mtime must not revive stale bytes.
        const auto rapid_old = std::filesystem::last_write_time(dir.path / "rapid.luau", ec);
        CHECK(!ec);
        CHECK(std::filesystem::remove(dir.path / "rapid.luau", ec) && !ec);
        CHECK(watch.poll(0.25) == nullptr);
        snapshot = watch.poll(0.25);
        CHECK(snapshot && !snapshot->contains(u8"rapid.luau"));
        CHECK(dir.write("rapid.luau", body_a));
        std::filesystem::last_write_time(dir.path / "rapid.luau", rapid_old, ec);
        CHECK(!ec);
        CHECK(watch.poll(0.25) == nullptr);
        snapshot = watch.poll(0.25);
        CHECK(snapshot && snapshot->at(u8"rapid.luau") == body_a);

        // A new file is the only one opened. An unchanged oversized file is not.
        CHECK(age_file(dir.path / "rapid.luau", std::chrono::seconds(30)));
        CHECK(watch.poll(0.25, true) != nullptr);
        CHECK(watch.poll(0.25, true) != nullptr);
        CHECK(watch.last_content_reads() == 0u);
        CHECK(watch.oversized().contains(u8"big.luau"));
        CHECK(dir.write("added.luau", body_a));
        CHECK(watch.poll(0.25) == nullptr);
        CHECK(watch.last_content_reads() == 1u);
        snapshot = watch.poll(0.25);
        CHECK(snapshot && snapshot->contains(u8"added.luau"));
        CHECK(snapshot->at(u8"added.luau") == body_a);

        // Shrinking an oversized file puts it back with the scripts.
        CHECK(dir.write("big.luau", body_a));
        CHECK(watch.poll(0.25) == nullptr);
        snapshot = watch.poll(0.25);
        CHECK(snapshot && snapshot->contains(u8"big.luau"));
        CHECK(snapshot->at(u8"big.luau") == body_a);
        CHECK(watch.oversized().empty());

        // Growing a settled file removes it again.
        CHECK(dir.write("settled.luau", std::string(vise::luau::min_max_source_bytes + 8u, 'z')));
        CHECK(watch.poll(0.25) == nullptr);
        snapshot = watch.poll(0.25);
        CHECK(snapshot && !snapshot->contains(u8"settled.luau"));
        CHECK(watch.oversized().contains(u8"settled.luau"));
        CHECK(!watch.unavailable());
    }

    // The game tick must hot-reload a same-second edit, and must not open a settled module.
    {
        TempDir dir("unit-dw-hot");
        CHECK(!dir.path.empty());
        std::error_code ec;
        CHECK(std::filesystem::create_directories(dir.path / "lib", ec) && !ec);
        const std::string mod_v1 = "return \"v1\"\n";
        const std::string mod_v2 = "return \"v2\"\n";
        const std::string mod_v3 = "return \"v3\"\n";
        const std::string mod_v4 = "return \"v4\"\n";
        CHECK(mod_v1.size() == mod_v2.size() && mod_v2.size() == mod_v3.size() &&
              mod_v3.size() == mod_v4.size());
        auto script_of = [](char version) {
            std::string source = "local value = require(\"mod\")\nlocal script_version = \"s0\"\n";
            source[source.size() - 3u] = version;
            source += "vise.on_tick(function()\n"
                      "    vise.log(\"mod:\" .. value .. \" script:\" .. script_version)\n"
                      "end)\n";
            return source;
        };
        const std::string script_s1 = script_of('1');
        const std::string script_s2 = script_of('2');
        const std::string script_s3 = script_of('3');
        CHECK(script_s1.size() == script_s2.size() && script_s2.size() == script_s3.size());
        CHECK(script_s1 != script_s2 && script_s2 != script_s3);

        CHECK(dir.write("main.luau", script_s1));
        CHECK(dir.write("lib/mod.luau", mod_v1));
        const auto script_path = dir.path / "main.luau";
        const auto mod_path = dir.path / "lib" / "mod.luau";

        Host host;
        CHECK(host.start());
        CHECK(host.watch(dir.path) == VISE_OK);
        auto poll = [&] { return host.core.dispatch(0.25) == VISE_OK; };
        CHECK(poll() && poll());
        CHECK(host.logs.last_info() == "mod:v1 script:s1");
        CHECK(host.logs.reload_failures == 0u);

        const auto mod_mtime = std::filesystem::last_write_time(mod_path, ec);
        CHECK(!ec);
        CHECK(dir.write("lib/mod.luau", mod_v2));
        std::filesystem::last_write_time(mod_path, mod_mtime, ec);
        CHECK(!ec);
        CHECK(poll());
        CHECK(host.logs.last_info() == "mod:v1 script:s1");
        CHECK(poll());
        CHECK(host.logs.last_info() == "mod:v2 script:s1");

        const auto script_mtime = std::filesystem::last_write_time(script_path, ec);
        CHECK(!ec);
        CHECK(dir.write("main.luau", script_s2));
        std::filesystem::last_write_time(script_path, script_mtime, ec);
        CHECK(!ec);
        CHECK(poll());
        CHECK(host.logs.last_info() == "mod:v2 script:s1");
        CHECK(poll());
        CHECK(host.logs.last_info() == "mod:v2 script:s2");
        CHECK(host.logs.reload_failures == 0u);

        CHECK(age_file(mod_path, std::chrono::seconds(30)));
        CHECK(age_file(script_path, std::chrono::seconds(30)));
        CHECK(poll() && poll());
        CHECK(host.logs.last_info() == "mod:v2 script:s2");
        CHECK(host.logs.reload_failures == 0u);

        const auto aged_mod = std::filesystem::last_write_time(mod_path, ec);
        CHECK(!ec);
        const auto aged_script = std::filesystem::last_write_time(script_path, ec);
        CHECK(!ec);
        CHECK(dir.write("lib/mod.luau", mod_v3));
        std::filesystem::last_write_time(mod_path, aged_mod, ec);
        CHECK(!ec);
        CHECK(dir.write("main.luau", script_s3));
        std::filesystem::last_write_time(script_path, aged_script, ec);
        CHECK(!ec);
        for (int i = 0; i < 4; ++i)
            CHECK(poll());
        CHECK(host.logs.last_info() == "mod:v2 script:s2");
        CHECK(host.logs.reload_failures == 0u);

#if !defined(_WIN32)
        if (::geteuid() != 0)
#endif
        {
            ContentLock lock(mod_path);
            CHECK(lock.ok());
            CHECK(poll() && poll() && poll());
            CHECK(host.logs.reload_failures == 0u);
            CHECK(host.logs.last_info() == "mod:v2 script:s2");
        }

        using clock = std::filesystem::file_time_type::clock;
        std::filesystem::last_write_time(mod_path, clock::now() + std::chrono::seconds(5), ec);
        CHECK(!ec);
        CHECK(poll());
        CHECK(host.logs.last_info() == "mod:v2 script:s2");
        CHECK(poll());
        CHECK(host.logs.last_info() == "mod:v3 script:s2");

        std::filesystem::last_write_time(script_path, clock::now() + std::chrono::seconds(8), ec);
        CHECK(!ec);
        CHECK(poll());
        CHECK(host.logs.last_info() == "mod:v3 script:s2");
        CHECK(poll());
        CHECK(host.logs.last_info() == "mod:v3 script:s3");
        CHECK(host.logs.reload_failures == 0u);

        CHECK(std::filesystem::remove(mod_path, ec) && !ec);
        CHECK(poll() && poll());
        CHECK(host.logs.reload_failures == 1u);
        CHECK(host.logs.last_info() == "mod:v3 script:s3");

        CHECK(dir.write("lib/mod.luau", mod_v4));
        std::filesystem::last_write_time(mod_path, clock::now() + std::chrono::seconds(12), ec);
        CHECK(!ec);
        CHECK(poll());
        CHECK(host.logs.last_info() == "mod:v3 script:s3");
        CHECK(poll());
        CHECK(host.logs.last_info() == "mod:v4 script:s3");

        CHECK(dir.write("extra.luau", "vise.log(\"added-script\")\n"));
        CHECK(poll() && poll());
        CHECK(std::count(host.logs.infos.begin(), host.logs.infos.end(), "added-script") == 1);
        CHECK(std::filesystem::remove(dir.path / "extra.luau", ec) && !ec);
        CHECK(poll() && poll());
        CHECK(std::count(host.logs.infos.begin(), host.logs.infos.end(), "added-script") == 1);
        CHECK(host.logs.last_info() == "mod:v4 script:s3");
        CHECK(host.logs.tick_failures == 0u);
        host.plugin.stop();
    }
    return true;
}

// Writes UTF-8 text, creating parent directories. Returns false on any I/O error.
bool write_text_file(const std::filesystem::path& file, std::string_view text)
{
    std::error_code ec;
    const auto parent = file.parent_path();
    if (!parent.empty())
        std::filesystem::create_directories(parent, ec);
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    if (!out)
        return false;
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
    out.close();
    return !!out;
}

bool package_watch_fast_poll_tests()
{
    const std::string body_a = "return 1\n";
    const std::string body_b = "return 2\n";
    CHECK(body_a.size() == body_b.size());

    // A missing packages directory is one existence check, never a tree walk.
    {
        TempDir root("package-watch-missing");
        CHECK(!root.path.empty());
        vise::luau::PackageWatch watch(root.path / "packages", vise::luau::default_max_source_bytes);
        for (int i = 0; i < 6; ++i) {
            CHECK(watch.poll(0.25, true) == nullptr);
            CHECK(watch.last_content_reads() == 0u);
            CHECK(watch.last_tree_scans() == 0u);
        }
    }

    // Settled packages are not opened or walked. A same-size edit that puts the
    // old timestamp back is not opened either. A new file still trips the cap.
    {
        TempDir root("package-watch-fast");
        CHECK(!root.path.empty());
        const auto packages = root.path / "packages";
        const auto pkg = packages / "fast_pkg";
        CHECK(write_text_file(pkg / "vise.mod.json",
                              "{\"schema\":\"vise.mod.v1\",\"id\":\"fast_pkg\","
                              "\"entry\":\"scripts/main.luau\"}"));
        CHECK(write_text_file(pkg / "scripts/main.luau", body_a));
        CHECK(write_text_file(pkg / "scripts/lib/mod.luau", "return {}\n"));
        CHECK(write_text_file(pkg / "assets/icon.png", "png"));
        CHECK(age_file(pkg / "scripts/main.luau", std::chrono::seconds(30)));
        CHECK(age_file(pkg / "scripts/lib/mod.luau", std::chrono::seconds(30)));
        CHECK(age_file(pkg / "assets/icon.png", std::chrono::seconds(30)));

        vise::luau::PackageWatch watch(packages, vise::luau::default_max_source_bytes);
        CHECK(watch.poll(0.25, true) != nullptr);
        CHECK(watch.last_content_reads() == 2u);
        CHECK(watch.last_tree_scans() >= 1u);
        const auto* snapshot = watch.poll(0.25, true);
        CHECK(snapshot != nullptr && snapshot->scripts.size() == 1u);
        CHECK(snapshot->scripts[0].source == body_a);
        CHECK(watch.last_content_reads() == 0u);
        CHECK(watch.last_tree_scans() == 0u);
        CHECK(watch.poll(0.25, true) == snapshot);
        CHECK(watch.last_content_reads() == 0u);
        CHECK(watch.last_tree_scans() == 0u);

        std::error_code ec;
        const auto settled_mtime = std::filesystem::last_write_time(pkg / "scripts/main.luau", ec);
        CHECK(!ec);
        CHECK(write_text_file(pkg / "scripts/main.luau", body_b));
        std::filesystem::last_write_time(pkg / "scripts/main.luau", settled_mtime, ec);
        CHECK(!ec);
        const auto* held = watch.poll(0.25, true);
        CHECK(held != nullptr && held->scripts.size() == 1u);
        CHECK(held->scripts[0].source == body_a);
        CHECK(watch.last_content_reads() == 0u);
        {
#if !defined(_WIN32)
            if (::geteuid() != 0)
#endif
            {
                ContentLock lock(pkg / "scripts/main.luau");
                CHECK(lock.ok());
                const auto* locked = watch.poll(0.25, true);
                CHECK(locked != nullptr && locked->scripts[0].source == body_a);
                CHECK(watch.last_content_reads() == 0u);
                CHECK(watch.last_tree_scans() == 0u);
            }
        }

        CHECK(write_text_file(pkg / "scripts/main.luau", body_b));
        CHECK(watch.poll(0.25, true) != nullptr);
        CHECK(watch.last_content_reads() >= 1u);
        snapshot = watch.poll(0.25, true);
        CHECK(snapshot != nullptr && snapshot->scripts[0].source == body_b);

        const auto bulk = pkg / "bulk";
        for (int i = 0; i < 260; ++i)
            CHECK(write_text_file(bulk / ("f" + std::to_string(i) + ".bin"), "x"));
        const auto* capped = watch.poll(0.25, true);
        CHECK(capped != nullptr);
        const std::u8string key = u8"fast_pkg/scripts/main.luau";
        if (capped) {
            CHECK(capped->cap_rejected.contains(key));
            CHECK(capped->scripts.size() == 1u);
            CHECK(capped->scripts[0].source == body_b);
        }
        CHECK(watch.last_tree_scans() >= 1u);

        std::error_code rm_ec;
        std::filesystem::remove_all(bulk, rm_ec);
        CHECK(!rm_ec);
        const auto* pending = watch.poll(0.25, true);
        CHECK(pending != nullptr && pending->scripts[0].source == body_b);
        CHECK(write_text_file(pkg / "scripts/main.luau", body_a));
        const auto* first = watch.poll(0.25, true);
        CHECK(first != nullptr && first->scripts[0].source == body_b);
        const auto* published = watch.poll(0.25, true);
        CHECK(published != nullptr && published->scripts[0].source == body_a);
        CHECK(published && !published->cap_rejected.contains(key));
    }
    return true;
}

bool package_watch_asset_subsystem_unit_tests()
{
    TempDir root("package-watch-asset-unit");
    CHECK(!root.path.empty());
    const auto packages = root.path / "packages";

    // Asset-only package (omitted entry): valid in core, rejected by load_package_manifest,
    // silently skipped by discover_packages with zero warnings.
    const auto asset_pkg = packages / "car_pack";
    CHECK(write_text_file(asset_pkg / "vise.mod.json", R"({
        "schema": "vise.mod.v1",
        "id": "car_pack",
        "name": "Car Pack"
    })"));
    CHECK(write_text_file(asset_pkg / "stream/addon/car.zft", "zft"));
    CHECK(write_text_file(asset_pkg / "textures/car.dgtex", "dgtex"));

    std::string err;
    CHECK(!vise::luau::load_package_manifest(asset_pkg, err).has_value());
    CHECK(err.find("entry") != std::string::npos);

    // Plugin-only package (omitted entry): silently skipped by discover_packages.
    const auto plugin_pkg = packages / "native_only";
    CHECK(write_text_file(plugin_pkg / "vise.mod.json", R"({
        "schema": "vise.mod.v1",
        "id": "native_only",
        "plugins": ["plugins/helper.asi"]
    })"));
    CHECK(write_text_file(plugin_pkg / "plugins/helper.asi", "native"));

    // Hybrid package with Luau entry + all four game-asset subsystem dirs.
    const auto hybrid_pkg = packages / "hybrid_pkg";
    CHECK(write_text_file(hybrid_pkg / "vise.mod.json", R"({
        "schema": "vise.mod.v1",
        "id": "hybrid_pkg",
        "entry": "scripts/main.luau"
    })"));
    CHECK(write_text_file(hybrid_pkg / "scripts/main.luau", "return 1\n"));
    CHECK(write_text_file(hybrid_pkg / "stream/addon/a.zdr", "v1"));
    CHECK(write_text_file(hybrid_pkg / "textures/a.dgtex", "v1"));
    CHECK(write_text_file(hybrid_pkg / "patches/a.vpatch.json", "{}"));
    CHECK(write_text_file(hybrid_pkg / "overrides/common/data/a.meta", "<A/>"));
    CHECK(age_file(hybrid_pkg / "scripts/main.luau", std::chrono::seconds(30)));

    std::vector<std::string> disc_logs;
    const auto found = vise::luau::discover_packages(
        packages, [&disc_logs](std::string_view line) { disc_logs.emplace_back(line); });
    CHECK(found.size() == 1u);
    CHECK(found[0].id == "hybrid_pkg");
    CHECK(disc_logs.empty());

    // PackageWatch ignores edits/additions under stream/, textures/, patches/, overrides/.
    vise::luau::PackageWatch watch(packages, vise::luau::default_max_source_bytes);
    CHECK(watch.poll(0.25, true) != nullptr);
    const auto* settled = watch.poll(0.25, true);
    CHECK(settled != nullptr && settled->scripts.size() == 1u);
    CHECK(settled->scripts[0].source == "return 1\n");
    CHECK(watch.poll(0.25, true) == settled);
    CHECK(watch.last_content_reads() == 0u);
    CHECK(watch.last_tree_scans() == 0u);

    CHECK(write_text_file(hybrid_pkg / "stream/addon/a.zdr", "v2-modified"));
    CHECK(write_text_file(hybrid_pkg / "stream/addon/b.zdr", "added"));
    CHECK(write_text_file(hybrid_pkg / "textures/a.dgtex", "v2-modified"));
    CHECK(write_text_file(hybrid_pkg / "patches/a.vpatch.json", "{\"changed\":true}"));
    CHECK(write_text_file(hybrid_pkg / "overrides/common/data/a.meta", "<B/>"));
    for (int i = 0; i < 3; ++i) {
        CHECK(watch.poll(0.25) == nullptr);
        CHECK(watch.last_content_reads() == 0u);
        CHECK(watch.last_tree_scans() == 0u);
    }

    // Over-256 files in stream/ still stay within asset-tier cap and allow normal script reload.
    for (int i = 0; i < 270; ++i) {
        CHECK(write_text_file(hybrid_pkg / "stream/addon" / ("part_" + std::to_string(i) + ".zdr"), "z"));
    }
    CHECK(write_text_file(hybrid_pkg / "scripts/main.luau", "return 2\n"));
    CHECK(watch.poll(0.25, true) != nullptr);
    const auto* updated = watch.poll(0.25, true);
    CHECK(updated != nullptr && updated->scripts.size() == 1u);
    CHECK(updated->scripts[0].source == "return 2\n");
    CHECK(updated->cap_rejected.empty());
    return true;
}

bool packages_tests()
{
    CHECK(package_watch_fast_poll_tests());
    CHECK(package_watch_asset_subsystem_unit_tests());
    // 1. Manifest validation, id rules, entry containment and discovery.
    {
        TempDir dir("packages-manifest");
        CHECK(!dir.path.empty());
        const auto packages = dir.path / "packages";
        const auto good = packages / "good_pkg";
        CHECK(write_text_file(good / "vise.mod.json", R"({
            "schema": "vise.mod.v1",
            "id": "good_pkg",
            "name": "Good Package",
            "version": "1.2.3",
            "entry": "scripts/main.luau",
            "load_order": 3
        })"));
        CHECK(write_text_file(good / "scripts/main.luau", "return 1\n"));
        CHECK(write_text_file(good / "scripts/lib/core.luau", "return {}\n"));
        CHECK(write_text_file(good / "assets/icon.png", "png"));

        std::string error;
        auto info = vise::luau::load_package_manifest(good, error);
        CHECK(info.has_value());
        CHECK(info->id == "good_pkg" && info->name == "Good Package");
        CHECK(info->version == "1.2.3" && info->entry == "scripts/main.luau");
        CHECK(info->load_order == 3);
        CHECK(vise::luau::resolve_package_module_path(info->root, "core").has_value());
        CHECK(vise::luau::resolve_package_asset(*info, "assets/icon.png").has_value());
        CHECK(!vise::luau::resolve_package_asset(*info, "../outside.png").has_value());
        CHECK(!vise::luau::resolve_package_asset(*info, "/etc/passwd").has_value());
        CHECK(!vise::luau::resolve_package_asset(*info, "assets/missing.png").has_value());
        CHECK(!vise::luau::resolve_package_asset(*info, "").has_value());
        // Only `assets/` inside the package is an asset root.
        CHECK(!vise::luau::resolve_package_asset(*info, "scripts/main.luau").has_value());
        CHECK(!vise::luau::resolve_package_asset(*info, "icon.png").has_value());
        CHECK(!vise::luau::resolve_package_module_path(info->root, "../core").has_value());
        CHECK(!vise::luau::resolve_package_module_path(info->root, "missing").has_value());
        CHECK(vise::mod_package::valid_package_id("A_1.2-3"));
        CHECK(!vise::mod_package::valid_package_id(""));
        CHECK(!vise::mod_package::valid_package_id("a b"));
        CHECK(!vise::mod_package::valid_package_id("lib"));
        CHECK(!vise::mod_package::valid_package_id(".data"));
        CHECK(!vise::mod_package::valid_package_id(".disabled"));
        CHECK(!vise::mod_package::valid_package_id("CON"));
        // The manifest contract rejects these; a package folder must too.
        CHECK(!vise::mod_package::valid_package_id("a..b"));
        CHECK(!vise::mod_package::valid_package_id("a."));

        // The shared contract requires an explicit entry.
        const auto no_entry_field = packages / "no_entry_field";
        CHECK(write_text_file(no_entry_field / "vise.mod.json", R"({
            "schema": "vise.mod.v1", "id": "no_entry_field"
        })"));
        CHECK(write_text_file(no_entry_field / "scripts/main.luau", "return 1\n"));
        CHECK(!vise::luau::load_package_manifest(no_entry_field, error).has_value());
        CHECK(error.find("entry") != std::string::npos);

        const auto mismatch = packages / "mismatch";
        CHECK(write_text_file(mismatch / "vise.mod.json", R"({
            "schema": "vise.mod.v1", "id": "other_id", "entry": "scripts/main.luau"
        })"));
        CHECK(write_text_file(mismatch / "scripts/main.luau", "return 1\n"));
        CHECK(!vise::luau::load_package_manifest(mismatch, error).has_value());
        CHECK(error.find("package folder") != std::string::npos);

        const auto bad_schema = packages / "bad_schema";
        CHECK(write_text_file(bad_schema / "vise.mod.json", R"({
            "schema": "vise.mod.v2", "id": "bad_schema", "entry": "scripts/main.luau"
        })"));
        CHECK(write_text_file(bad_schema / "scripts/main.luau", "return 1\n"));
        CHECK(!vise::luau::load_package_manifest(bad_schema, error).has_value());
        CHECK(error.find("schema") != std::string::npos);

        const auto escape = packages / "escape";
        CHECK(write_text_file(escape / "vise.mod.json", R"({
            "schema": "vise.mod.v1", "id": "escape", "entry": "../outside.luau"
        })"));
        CHECK(write_text_file(packages / "outside.luau", "return 1\n"));
        CHECK(!vise::luau::load_package_manifest(escape, error).has_value());
        CHECK(error.find("entry") != std::string::npos);

        const auto missing = packages / "missing_entry";
        CHECK(write_text_file(missing / "vise.mod.json", R"({
            "schema": "vise.mod.v1", "id": "missing_entry", "entry": "scripts/nope.luau"
        })"));
        CHECK(!vise::luau::load_package_manifest(missing, error).has_value());
        CHECK(error.find("entry") != std::string::npos);

        const auto not_luau = packages / "not_luau";
        CHECK(write_text_file(not_luau / "vise.mod.json", R"({
            "schema": "vise.mod.v1", "id": "not_luau", "entry": "scripts/main.txt"
        })"));
        CHECK(write_text_file(not_luau / "scripts/main.txt", "return 1\n"));
        CHECK(!vise::luau::load_package_manifest(not_luau, error).has_value());
        CHECK(vise::luau::load_package_manifest(not_luau, error) == std::nullopt);

        const auto bad_order = packages / "bad_order";
        CHECK(write_text_file(bad_order / "vise.mod.json", R"({
            "schema": "vise.mod.v1", "id": "bad_order", "entry": "scripts/main.luau",
            "load_order": 1.5
        })"));
        CHECK(write_text_file(bad_order / "scripts/main.luau", "return 1\n"));
        CHECK(!vise::luau::load_package_manifest(bad_order, error).has_value());

        // .disabled and folders without a manifest are not packages.
        const auto disabled = packages / ".disabled" / "disabled_pkg";
        CHECK(write_text_file(disabled / "vise.mod.json", R"({
            "schema": "vise.mod.v1", "id": "disabled_pkg", "entry": "scripts/main.luau"
        })"));
        CHECK(write_text_file(disabled / "scripts/main.luau", "return 1\n"));
        std::filesystem::create_directories(packages / "no_manifest");

        std::vector<std::string> lines;
        const auto found = vise::luau::discover_packages(
            packages, [&lines](std::string_view line) { lines.emplace_back(line); });
        CHECK(found.size() == 1u);
        CHECK(found[0].id == "good_pkg");
        CHECK(std::none_of(found.begin(), found.end(), [](const auto& package) {
            return package.id == "disabled_pkg" || package.id == "no_manifest";
        }));
        CHECK(!lines.empty());
        CHECK(std::any_of(lines.begin(), lines.end(), [](const std::string& line) {
            return line.find("'mismatch' skipped: id 'other_id' does not match package folder "
                             "'mismatch'") != std::string::npos;
        }));
    }

    // 2. Entry/module/require, vise.mod, storage id, assets, duplicate flat
    //    precedence, flat coexistence and hot reload.
    struct AssetCalls {
        std::string drawn;
        std::string font;
    } calls;
    struct PictureCalls {
        std::string path;
        std::string name;
        std::vector<std::string> names;
        std::vector<std::string> paths;
        std::map<std::string, std::string> by_path;
    } picture;
    {
        TempDir root("packages-integration");
        CHECK(!root.path.empty());
        const auto scripts = root.path / "scripts";
        CHECK(write_text_file(scripts / "lib/shared.luau",
                              "return { name = 'v1', n = 1 }\n"));
        CHECK(write_text_file(scripts / "flat.luau", R"(
            assert(vise.mod == nil, "flat scripts have no package manifest")
            local shared = require("shared")
            assert(type(shared.name) == "string")
            vise.log("flat shared " .. shared.name)
            vise.log("flat loaded")
        )"));
        CHECK(write_text_file(scripts / "dup.luau", "vise.log('flat dup loaded')\n"));

        const auto packages = root.path / "packages";
        std::error_code copy_ec;
        std::filesystem::create_directories(packages, copy_ec);
        CHECK(!copy_ec);
        std::filesystem::copy(std::filesystem::path(luau_fixtures_dir) / "packages" / "vise_fixture",
                              packages / "vise_fixture",
                              std::filesystem::copy_options::recursive |
                                  std::filesystem::copy_options::overwrite_existing,
                              copy_ec);
        CHECK(!copy_ec);

        CHECK(write_text_file(packages / "dup" / "vise.mod.json", R"({
            "schema": "vise.mod.v1", "id": "dup", "name": "Dup", "entry": "scripts/main.luau"
        })"));
        CHECK(write_text_file(packages / "dup" / "scripts/main.luau", R"(
            local shared = require("shared")
            assert(type(shared.name) == "string")
            vise.log("package dup shared " .. shared.name)
            vise.log("package dup loaded")
        )"));

        CHECK(write_text_file(packages / "asset_pkg" / "vise.mod.json", R"({
            "schema": "vise.mod.v1", "id": "asset_pkg", "name": "Assets", "entry": "scripts/main.luau"
        })"));
        CHECK(write_text_file(packages / "asset_pkg" / "scripts/main.luau", R"(
            local key = vise.gameui.picture_load("@/assets/icon.png")
            assert(type(key) == "string", tostring(key))
            assert(type(vise.gameui.picture_load("@/assets/other.png", "my_icon")) == "string")
            -- A subdirectory below assets/ is part of the default name.
            assert(type(vise.gameui.picture_load("@/assets/sub/icon.png")) == "string")
            assert(vise.audio.play("@/assets/missing.wav") == false)
            assert(vise.audio.play_at("@/assets/missing.wav", 0, 0, 0) == nil)
            vise.ui.on_hud(function()
                vise.ui.draw_image("@/assets/icon.png", 0, 0, 10, 10, 1, 1, 1, 1)
                assert(vise.ui.draw_image("@/assets/missing.png", 0, 0, 1, 1, 1, 1, 1, 1) == false,
                       "a missing package image reports false")
            end)
            local font = vise.ui.load_font("@/assets/font.ttf", 12)
            assert(font == 7, tostring(font))
            assert(vise.storage.set("asset", true))
            vise.log("asset loaded")
        )"));
        CHECK(write_text_file(packages / "asset_pkg" / "assets/icon.png",
                              "\x89PNG\r\n\x1a\n"));
        CHECK(write_text_file(packages / "asset_pkg" / "assets/other.png",
                              "\x89PNG\r\n\x1a\nother"));
        CHECK(write_text_file(packages / "asset_pkg" / "assets/sub/icon.png",
                              "\x89PNG\r\n\x1a\nsub"));
        CHECK(write_text_file(packages / "asset_pkg" / "assets/font.ttf", "fixture-font"));

        // A disabled copy is invisible.
        CHECK(write_text_file(packages / ".disabled" / "disabled_pkg" / "vise.mod.json", R"({
            "schema": "vise.mod.v1", "id": "disabled_pkg", "entry": "scripts/main.luau"
        })"));
        CHECK(write_text_file(packages / ".disabled" / "disabled_pkg" / "scripts/main.luau",
                              "vise.log('disabled loaded')\n"));

        vise_gameui_api_v1 gameui{};
        gameui.size = sizeof(gameui);
        gameui.version = VISE_GAMEUI_API_VERSION;
        gameui.available = 1u;
        gameui.ctx = &picture;
        gameui.picture_load = [](void* ctx, const char* path, const char* name,
                                 uint64_t* out_key) -> vise_status_t {
            auto& state = *static_cast<PictureCalls*>(ctx);
            const std::string canonical = path ? path : "";
            const std::string picture_name = name ? name : "";
            // Match the bridge: one canonical file owns exactly one name.
            for (const auto& [existing_path, existing_name] : state.by_path) {
                if (existing_path == canonical && existing_name != picture_name)
                    return VISE_ERR_INVALID_ARG;
                if (existing_path != canonical && existing_name == picture_name)
                    return VISE_ERR_INVALID_ARG;
            }
            state.by_path.emplace(canonical, picture_name);
            state.path = canonical;
            state.name = picture_name;
            state.names.emplace_back(picture_name);
            state.paths.push_back(canonical);
            *out_key = 0x1234567890ABCDEFull;
            return VISE_OK;
        };

        vise_luau_ui_bridge_v1 ui{};
        ui.size = sizeof(ui);
        ui.ctx = &calls;
        ui.draw_image = [](void* ctx, const char* path, float, float, float, float, float, float,
                           float, float) -> int {
            static_cast<AssetCalls*>(ctx)->drawn = path ? path : "";
            return 1;
        };
        ui.load_font = [](void* ctx, const char* path, float) -> uint32_t {
            static_cast<AssetCalls*>(ctx)->font = path ? path : "";
            return 7u;
        };

        Host host;
        CHECK(host.start());
        CHECK(host.set_ui_bridge && host.set_ui_bridge(&ui) == VISE_OK);
        CHECK(host.set_gameui_bridge && host.set_gameui_bridge(&gameui) == VISE_OK);
        CHECK(host.watch(scripts) == VISE_OK);
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.dispatch_ui(0) == VISE_OK);
        // A failed Lua assertion inside the HUD is recorded here; dispatch_ui
        // still returns VISE_OK, so the test must check the counter itself.
        CHECK(host.logs.ui_failures == 0u);

        const auto count_info = [&host](std::string_view needle) {
            return std::count_if(host.logs.infos.begin(), host.logs.infos.end(),
                                 [needle](const std::string& line) {
                                     return line.find(needle) != std::string::npos;
                                 });
        };
        const auto has_info = [&host](std::string_view needle) {
            return std::any_of(host.logs.infos.begin(), host.logs.infos.end(),
                               [needle](const std::string& line) {
                                   return line.find(needle) != std::string::npos;
                               });
        };
        const auto has_warn = [&host](std::string_view needle) {
            return std::any_of(host.logs.warns.begin(), host.logs.warns.end(),
                               [needle](const std::string& line) {
                                   return line.find(needle) != std::string::npos;
                               });
        };

        CHECK(host.logs.reload_failures == 0u && host.logs.tick_failures == 0u);
        CHECK(count_info("fixture loaded ") == 1u);
        CHECK(has_info("flat loaded"));
        CHECK(has_info("package dup loaded"));
        CHECK(!has_info("flat dup loaded"));
        CHECK(!has_info("disabled loaded"));
        CHECK(has_warn("Luau package 'dup' wins over flat script 'dup.luau'"));
        CHECK(has_info("asset loaded"));
        CHECK(has_info("flat shared v1"));
        CHECK(has_info("package dup shared v1"));
        CHECK(count_info("fixture tick") >= 1u);

        // Package storage is keyed by the package id, never by the entry stem.
        std::string storage_text;
        CHECK(read_file_text(scripts / ".data" / "vise_fixture.json", storage_text));
        CHECK(storage_text.find("\"runs\"") != std::string::npos);
        CHECK(!std::filesystem::exists(scripts / ".data" / "main.json"));
        CHECK(read_file_text(scripts / ".data" / "asset_pkg.json", storage_text));

        const auto expected_icon =
            std::filesystem::weakly_canonical(packages / "asset_pkg" / "assets" / "icon.png");
        const auto expected_font =
            std::filesystem::weakly_canonical(packages / "asset_pkg" / "assets" / "font.ttf");
        const auto expected_other =
            std::filesystem::weakly_canonical(packages / "asset_pkg" / "assets" / "other.png");
        const auto expected_sub =
            std::filesystem::weakly_canonical(packages / "asset_pkg" / "assets" / "sub" / "icon.png");
        CHECK(picture.names.size() == 3u);
        // A default name is package-prefixed and keeps the assets/ subdirectory;
        // an explicit name is the caller's key.
        CHECK(picture.names[0] == "asset_pkg/icon");
        CHECK(picture.names[1] == "my_icon");
        CHECK(picture.names[2] == "asset_pkg/sub/icon");
        CHECK(std::filesystem::path(picture.paths[0]) == expected_icon);
        CHECK(std::filesystem::path(picture.paths[1]) == expected_other);
        CHECK(std::filesystem::path(picture.paths[2]) == expected_sub);
        CHECK(std::filesystem::path(picture.path) == expected_sub);
        CHECK(std::filesystem::path(calls.drawn) == expected_icon);
        CHECK(std::filesystem::path(calls.font) == expected_font);

        // Same stem, different supported formats: default names stay distinct.
        {
            const std::size_t before = picture.names.size();
            CHECK(write_text_file(packages / "asset_pkg" / "assets" / "shape.png", "png"));
            CHECK(write_text_file(packages / "asset_pkg" / "assets" / "shape.jpg", "jpg"));
            CHECK(write_text_file(packages / "asset_pkg" / "scripts/main.luau", R"(
                assert(type(vise.gameui.picture_load("@/assets/shape.png")) == "string")
                assert(type(vise.gameui.picture_load("@/assets/shape.jpg")) == "string")
                vise.log("shape formats loaded")
            )"));
            CHECK(host.core.dispatch(0.25) == VISE_OK &&
                  host.core.dispatch(0.25) == VISE_OK);
            CHECK(count_info("shape formats loaded") == 1u);
            CHECK(picture.names.size() == before + 2u);
            if (picture.names.size() == before + 2u) {
                CHECK(picture.names[before] == "asset_pkg/shape");
                CHECK(picture.names[before + 1] == "asset_pkg/shape.jpg");
            }
        }

#ifndef _WIN32
        // A generated default name stays inside the bridge's 255-byte limit.
        // (Skipped on Windows: the deep fixture path may exceed MAX_PATH.)
        {
            const std::size_t before = picture.names.size();
            // 12 x 80 bytes: the generated name is far past 255 bytes and the
            // resolved absolute path can pass 1024 bytes while the @/ input stays
            // within its 1024-byte relative limit.
            const std::string deep_segment(80, 'd');
            std::filesystem::path deep_asset = packages / "asset_pkg" / "assets";
            std::string deep_alias = "@/assets";
            for (int i = 0; i < 12; ++i) {
                deep_asset /= deep_segment;
                deep_alias += "/" + deep_segment;
            }
            deep_asset /= "icon.png";
            deep_alias += "/icon.png";
            CHECK(deep_alias.size() <= 1024u);
            CHECK(write_text_file(deep_asset, "png"));
            CHECK(write_text_file(packages / "asset_pkg" / "scripts/main.luau",
                                  "assert(type(vise.gameui.picture_load(\"" + deep_alias +
                                      "\")) == \"string\")\n"
                                      "vise.log(\"deep asset loaded\")\n"));
            CHECK(host.core.dispatch(0.25) == VISE_OK &&
                  host.core.dispatch(0.25) == VISE_OK);
            CHECK(count_info("deep asset loaded") == 1u);
            CHECK(picture.names.size() == before + 1u);
            if (picture.names.size() == before + 1u) {
                CHECK(picture.names.back().size() <= 255u);
                CHECK(picture.names.back().starts_with("asset_pkg/"));
            }
        }
#endif

        // Asset edits do not reload: the poll reads only .luau files.
        CHECK(write_text_file(packages / "vise_fixture" / "assets" / "icon.png", "changed"));
        CHECK(host.core.dispatch(0.25) == VISE_OK && host.core.dispatch(0.25) == VISE_OK);
        CHECK(count_info("fixture loaded ") == 1u);

        // Shared scripts/lib edits still reload both flat consumers and packages,
        // and the new module contents are what the fresh VMs see.
        CHECK(write_text_file(scripts / "lib/shared.luau",
                              "return { name = 'v2', n = 2 }\n"));
        CHECK(host.core.dispatch(0.25) == VISE_OK && host.core.dispatch(0.25) == VISE_OK);
        CHECK(count_info("flat loaded") == 2u);
        CHECK(count_info("package dup loaded") == 2u);
        CHECK(has_info("flat shared v2"));
        CHECK(has_info("package dup shared v2"));

        // Hot reload waits for two matching snapshots (250 ms each).
        const auto fixture_entry = packages / "vise_fixture" / "scripts" / "main.luau";
        std::string entry_text;
        CHECK(read_file_text(fixture_entry, entry_text));
        CHECK(write_text_file(fixture_entry, entry_text + "\nvise.log(\"fixture reloaded\")\n"));
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(count_info("fixture loaded ") == 1u);
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(count_info("fixture loaded ") == 2u);
        CHECK(has_info("fixture reloaded"));

        // Any scripts/lib file change reloads the entry, even an unused module.
        CHECK(write_text_file(packages / "vise_fixture" / "scripts/lib/extra.luau",
                              "return {}\n"));
        CHECK(host.core.dispatch(0.25) == VISE_OK && host.core.dispatch(0.25) == VISE_OK);
        CHECK(count_info("fixture loaded ") == 3u);

        // A broken required module keeps the last good VM running and ticking.
        const auto core_module = packages / "vise_fixture" / "scripts/lib/core.luau";
        std::string core_source;
        CHECK(read_file_text(core_module, core_source));
        const auto fixture_ticks_before_broken = count_info("fixture tick");
        CHECK(write_text_file(core_module, "return (\n"));
        CHECK(host.core.dispatch(0.25) == VISE_OK && host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.logs.reload_failures == 1u);
        CHECK(count_info("fixture loaded ") == 3u);
        CHECK(count_info("fixture tick") > fixture_ticks_before_broken);
        CHECK(write_text_file(core_module, core_source + "\n-- recovered\n"));
        CHECK(host.core.dispatch(0.25) == VISE_OK && host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.logs.reload_failures == 1u);
        CHECK(count_info("fixture loaded ") == 4u);

        // A hot edit that grows the package past the shared caps is rejected:
        // the last good version keeps running and one warning explains why.
        const auto bulk = packages / "vise_fixture" / "bulk";
        for (int i = 0; i < 300; ++i) {
            CHECK(write_text_file(bulk / ("f" + std::to_string(i) + ".bin"), "x"));
        }
        const auto fixture_ticks_before_cap = count_info("fixture tick");
        CHECK(write_text_file(fixture_entry, entry_text + "\nvise.log(\"over cap\")\n"));
        CHECK(host.core.dispatch(0.25) == VISE_OK && host.core.dispatch(0.25) == VISE_OK);
        CHECK(count_info("fixture loaded ") == 4u);
        CHECK(count_info("fixture tick") > fixture_ticks_before_cap);
        CHECK(!has_info("over cap"));
        CHECK(has_warn("more than 256 files"));
        CHECK(has_warn("last working version keeps running"));

        // Back within the limits, the pending edit loads on the next snapshot.
        std::error_code bulk_ec;
        std::filesystem::remove_all(bulk, bulk_ec);
        CHECK(!bulk_ec);
        // The retry is throttled, so give the watcher a few polls to notice the
        // package is back within the caps, then the usual two-snapshot reload.
        for (int i = 0; i < 12; ++i)
            CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(count_info("fixture loaded ") == 5u);
        CHECK(has_info("over cap"));
        CHECK(host.logs.tick_failures == 0u);
        host.plugin.stop();
    }

    // 3. max_scripts counts one slot per package.
    {
        TempDir root("packages-slots");
        CHECK(!root.path.empty());
        CHECK(write_text_file(root.path / "vise.ini", "[vise]\nmax_scripts = 1\n"));
        const auto scripts = root.path / "scripts";
        std::filesystem::create_directories(scripts);
        for (const char* id : {"a_pkg", "b_pkg"}) {
            const auto package = root.path / "packages" / id;
            const std::string manifest = std::string("{\"schema\":\"vise.mod.v1\",\"id\":\"") + id +
                "\",\"entry\":\"scripts/main.luau\"}";
            CHECK(write_text_file(package / "vise.mod.json", manifest));
            CHECK(write_text_file(package / "scripts/main.luau",
                                  std::string("vise.log('") + id + " loaded')\n"));
        }
        Host host;
        CHECK(host.start());
        CHECK(host.watch(scripts) == VISE_OK);
        CHECK(host.core.dispatch(0.25) == VISE_OK && host.core.dispatch(0.25) == VISE_OK);
        const auto info_count = [&host](std::string_view needle) {
            return std::count_if(host.logs.infos.begin(), host.logs.infos.end(),
                                 [needle](const std::string& line) {
                                     return line.find(needle) != std::string::npos;
                                 });
        };
        CHECK(info_count("a_pkg loaded") == 1u);
        CHECK(info_count("b_pkg loaded") == 0u);
        const auto warn_count = [&host](std::string_view needle) {
            return std::count_if(host.logs.warns.begin(), host.logs.warns.end(),
                                 [needle](const std::string& line) {
                                     return line.find(needle) != std::string::npos;
                                 });
        };
        CHECK(warn_count("'b_pkg' not loaded") == 1u);

        // A refused candidate that disappears clears its warning state; if it
        // returns while still blocked, the refusal is reported again.
        const auto b_entry = root.path / "packages" / "b_pkg" / "scripts/main.luau";
        CHECK(std::filesystem::remove(b_entry));
        for (int i = 0; i < 2; ++i)
            CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(write_text_file(b_entry, "vise.log('b_pkg loaded')\n"));
        for (int i = 0; i < 3; ++i)
            CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(info_count("b_pkg loaded") == 0u);
        CHECK(warn_count("'b_pkg' not loaded") == 2u);
        host.plugin.stop();
    }

    // 4. Flat scripts and packages draw from the same max_scripts slots, and an
    //    oversized flat script does not keep a slot past that shared total.
    {
        TempDir root("packages-flat-slots");
        CHECK(!root.path.empty());
        CHECK(write_text_file(root.path / "vise.ini",
                              "[vise]\nmax_scripts = 2\nmax_source_bytes = 4096\n"));
        const auto scripts = root.path / "scripts";
        std::filesystem::create_directories(scripts);
        const std::string manifest =
            "{\"schema\":\"vise.mod.v1\",\"id\":\"slot_pkg\",\"entry\":\"scripts/main.luau\"}";
        CHECK(write_text_file(root.path / "packages" / "slot_pkg" / "vise.mod.json", manifest));
        CHECK(write_text_file(root.path / "packages" / "slot_pkg" / "scripts/main.luau",
                              "vise.log('slot_pkg loaded')\n"
                              "vise.on_tick(function() vise.log('slot_pkg tick') end)\n"));

        Host host;
        CHECK(host.start());
        CHECK(host.watch(scripts) == VISE_OK);
        CHECK(host.core.dispatch(0.25) == VISE_OK && host.core.dispatch(0.25) == VISE_OK);
        const auto info_count = [&host](std::string_view needle) {
            return std::count_if(host.logs.infos.begin(), host.logs.infos.end(),
                                 [needle](const std::string& line) {
                                     return line.find(needle) != std::string::npos;
                                 });
        };
        CHECK(info_count("slot_pkg loaded") == 1u);

        const auto warn_count = [&host](std::string_view needle) {
            return std::count_if(host.logs.warns.begin(), host.logs.warns.end(),
                                 [needle](const std::string& line) {
                                     return line.find(needle) != std::string::npos;
                                 });
        };
        // One slot is left for flat scripts.
        CHECK(write_text_file(scripts / "first.luau",
                              "vise.log('first flat loaded')\n"
                              "vise.on_tick(function() vise.log('first flat tick') end)\n"));
        CHECK(write_text_file(scripts / "second.luau", "vise.log('second flat loaded')\n"));
        for (int i = 0; i < 3; ++i)
            CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(info_count("first flat loaded") == 1u);
        CHECK(info_count("second flat loaded") == 0u);
        CHECK(warn_count("'second.luau' not loaded: max_scripts") == 1u);

        // first.luau grows over the source limit. A failed candidate must not
        // evict it: it keeps running and ticking until a loadable script takes the slot.
        CHECK(std::filesystem::remove(scripts / "second.luau"));
        const auto first_ticks_before_bad = info_count("first flat tick");
        CHECK(write_text_file(scripts / "first.luau",
                              "vise.log('first flat loaded')\n" + std::string(5000u, 'x')));
        CHECK(write_text_file(scripts / "bad.luau", "error('bad flat boom')\n"));
        for (int i = 0; i < 3; ++i)
            CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.logs.reload_failures == 1u);
        CHECK(info_count("first flat tick") > first_ticks_before_bad);
        CHECK(warn_count("keeps running") == 1u);
        CHECK(warn_count("unloaded: first.luau") == 0u);

        // third.luau initializes and takes first's slot; slot_pkg stays active.
        CHECK(std::filesystem::remove(scripts / "bad.luau"));
        CHECK(write_text_file(scripts / "third.luau",
                              "vise.log('third flat loaded')\n"
                              "vise.on_tick(function() vise.log('third flat tick') end)\n"));
        for (int i = 0; i < 3; ++i)
            CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(info_count("slot_pkg loaded") == 1u);
        CHECK(info_count("third flat loaded") == 1u);
        CHECK(info_count("first flat loaded") == 1u);
        CHECK(warn_count("unloaded: first.luau") == 1u);
        const auto first_ticks_stopped = info_count("first flat tick");
        const auto slot_ticks_before = info_count("slot_pkg tick");
        const auto third_ticks_before = info_count("third flat tick");
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(info_count("slot_pkg tick") > slot_ticks_before);
        CHECK(info_count("third flat tick") > third_ticks_before);
        CHECK(info_count("first flat tick") == first_ticks_stopped);

        // A blocked flat name that was removed warns again when it comes back.
        CHECK(write_text_file(scripts / "second.luau", "vise.log('second flat loaded')\n"));
        for (int i = 0; i < 3; ++i)
            CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(info_count("second flat loaded") == 0u);
        CHECK(warn_count("'second.luau' not loaded: max_scripts") == 2u);

        host.plugin.stop();
    }

    // 5. A shared module first required from on_tick is still watched: its edit
    //    reloads the package even though load-time dependencies knew nothing of it.
    {
        TempDir root("packages-late-shared");
        CHECK(!root.path.empty());
        CHECK(write_text_file(root.path / "vise.ini", "[vise]\nmax_scripts = 4\n"));
        const auto scripts = root.path / "scripts";
        std::filesystem::create_directories(scripts);
        CHECK(write_text_file(scripts / "lib/shared.luau", "return { n = 1 }\n"));
        const auto package = root.path / "packages" / "late_pkg";
        CHECK(write_text_file(package / "vise.mod.json",
                              "{\"schema\":\"vise.mod.v1\",\"id\":\"late_pkg\","
                              "\"entry\":\"scripts/main.luau\"}"));
        CHECK(write_text_file(package / "scripts/main.luau", R"(
            local known = false
            vise.on_tick(function()
                if not known then
                    known = true
                    local shared = require("shared")
                    assert(type(shared.n) == "number")
                    vise.log("late shared " .. tostring(shared.n))
                end
            end)
            vise.log("late loaded")
        )"));
        Host host;
        CHECK(host.start());
        CHECK(host.watch(scripts) == VISE_OK);
        CHECK(host.core.dispatch(0.25) == VISE_OK && host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.core.dispatch(0.25) == VISE_OK); // the first tick performs the require
        const auto info_count = [&host](std::string_view needle) {
            return std::count_if(host.logs.infos.begin(), host.logs.infos.end(),
                                 [needle](const std::string& line) {
                                     return line.find(needle) != std::string::npos;
                                 });
        };
        CHECK(info_count("late loaded") == 1u);
        CHECK(info_count("late shared 1") == 1u);
        CHECK(write_text_file(scripts / "lib/shared.luau", "return { n = 2 }\n"));
        CHECK(host.core.dispatch(0.25) == VISE_OK && host.core.dispatch(0.25) == VISE_OK);
        CHECK(info_count("late loaded") == 2u);
        CHECK(info_count("late shared 2") == 1u);
        host.plugin.stop();
    }

    // 6. A rejected candidate does not occupy a slot, so an oversized last-good
    //    package keeps running while the rejected entry cannot start.
    {
        TempDir root("packages-rejected-slots");
        CHECK(!root.path.empty());
        CHECK(write_text_file(root.path / "vise.ini",
                              "[vise]\nmax_scripts = 2\nmax_source_bytes = 4096\n"));
        const auto scripts = root.path / "scripts";
        std::filesystem::create_directories(scripts);
        const auto make = [&root](const char* id, const std::string& body) {
            const auto package = root.path / "packages" / id;
            const std::string manifest = std::string("{\"schema\":\"vise.mod.v1\",\"id\":\"") +
                id + "\",\"entry\":\"scripts/main.luau\"}";
            return write_text_file(package / "vise.mod.json", manifest) &&
                   write_text_file(package / "scripts/main.luau", body);
        };
        CHECK(make("a_pkg", "vise.log('a loaded')\n"
                            "vise.on_tick(function() vise.log('a tick') end)\n"));
        CHECK(make("c_bad", "error('c boom')\n"));
        CHECK(make("z_pkg", "vise.log('z loaded')\n"));

        Host host;
        CHECK(host.start());
        CHECK(host.watch(scripts) == VISE_OK);
        CHECK(host.core.dispatch(0.25) == VISE_OK && host.core.dispatch(0.25) == VISE_OK);
        const auto has_warn = [&host](std::string_view needle) {
            return std::any_of(host.logs.warns.begin(), host.logs.warns.end(),
                               [needle](const std::string& line) {
                                   return line.find(needle) != std::string::npos;
                               });
        };
        const auto info_count = [&host](std::string_view needle) {
            return std::count_if(host.logs.infos.begin(), host.logs.infos.end(),
                                 [needle](const std::string& line) {
                                     return line.find(needle) != std::string::npos;
                                 });
        };
        // z_pkg takes the slot that inactive c_bad never occupied.
        CHECK(info_count("a loaded") == 1u);
        CHECK(info_count("z loaded") == 1u);
        CHECK(host.logs.reload_failures == 1u);

        // Grow only a_pkg past the entry limit: c_bad still cannot start, so the
        // last good a_pkg must keep its slot and keep ticking.
        const auto a_ticks_before = info_count("a tick");
        CHECK(write_text_file(root.path / "packages" / "a_pkg" / "scripts/main.luau",
                              "vise.log('a loaded')\n" + std::string(5000u, 'x')));
        CHECK(host.core.dispatch(0.25) == VISE_OK && host.core.dispatch(0.25) == VISE_OK);
        CHECK(info_count("a tick") > a_ticks_before);
        CHECK(has_warn("keeps running"));
        CHECK(!has_warn("unloaded: a_pkg"));
        host.plugin.stop();
    }

    // 7. A package-only install with a custom scripts_dir works when the flat
    //    scripts folder is absent, while an existing non-directory scripts path
    //    is still rejected.
    {
        TempDir root("packages-only-custom-root");
        CHECK(!root.path.empty());
        const auto scripts = root.path / "custom" / "scripts";
        const auto package = root.path / "custom" / "packages" / "only_pkg";
        CHECK(write_text_file(package / "vise.mod.json",
                              "{\"schema\":\"vise.mod.v1\",\"id\":\"only_pkg\","
                              "\"entry\":\"scripts/main.luau\"}"));
        CHECK(write_text_file(package / "scripts/main.luau",
                              "vise.log('only pkg loaded')\n"));
        CHECK(!std::filesystem::exists(scripts));

        Host host;
        CHECK(host.start());
        CHECK(host.watch(scripts) == VISE_OK);
        CHECK(host.core.dispatch(0.25) == VISE_OK && host.core.dispatch(0.25) == VISE_OK);
        CHECK(std::any_of(host.logs.infos.begin(), host.logs.infos.end(),
                          [](const std::string& line) {
                              return line.find("only pkg loaded") != std::string::npos;
                          }));
        host.plugin.stop();

        // An existing flat path that is not a directory still fails registration.
        TempDir bad("packages-only-bad-flat-root");
        CHECK(!bad.path.empty());
        const auto bad_scripts = bad.path / "scripts";
        CHECK(write_text_file(bad_scripts, "not a directory\n"));
        const auto bad_package = bad.path / "packages" / "only_pkg";
        CHECK(write_text_file(bad_package / "vise.mod.json",
                              "{\"schema\":\"vise.mod.v1\",\"id\":\"only_pkg\","
                              "\"entry\":\"scripts/main.luau\"}"));
        CHECK(write_text_file(bad_package / "scripts/main.luau", "vise.log('never')\n"));
        Host bad_host;
        CHECK(bad_host.start());
        CHECK(bad_host.watch(bad_scripts) != VISE_OK);
        bad_host.plugin.stop();
    }

    // 8. Package-local module fingerprints have their own budget: 64 local
    //    requires cannot stop a shared module from being tracked for reload.
    {
        TempDir root("packages-local-budget");
        CHECK(!root.path.empty());
        const auto scripts = root.path / "scripts";
        std::filesystem::create_directories(scripts);
        CHECK(write_text_file(scripts / "lib/shared.luau", "return { n = 1 }\n"));
        const auto package = root.path / "packages" / "budget_pkg";
        CHECK(write_text_file(package / "vise.mod.json",
                              "{\"schema\":\"vise.mod.v1\",\"id\":\"budget_pkg\","
                              "\"entry\":\"scripts/main.luau\"}"));
        for (int i = 1; i <= 64; ++i) {
            CHECK(write_text_file(package / "scripts" / "lib" / ("m" + std::to_string(i) + ".luau"),
                                  "return {}\n"));
        }
        CHECK(write_text_file(package / "scripts/main.luau", R"(
            for i = 1, 64 do
                assert(type(require("@/m" .. tostring(i))) == "table")
            end
            local shared = require("shared")
            assert(type(shared.n) == "number")
            vise.log("budget shared " .. tostring(shared.n))
        )"));
        Host host;
        CHECK(host.start());
        CHECK(host.watch(scripts) == VISE_OK);
        CHECK(host.core.dispatch(0.25) == VISE_OK && host.core.dispatch(0.25) == VISE_OK);
        const auto info_count = [&host](std::string_view needle) {
            return std::count_if(host.logs.infos.begin(), host.logs.infos.end(),
                                 [needle](const std::string& line) {
                                     return line.find(needle) != std::string::npos;
                                 });
        };
        CHECK(info_count("budget shared 1") == 1u);
        CHECK(write_text_file(scripts / "lib/shared.luau", "return { n = 2 }\n"));
        CHECK(host.core.dispatch(0.25) == VISE_OK && host.core.dispatch(0.25) == VISE_OK);
        CHECK(info_count("budget shared 2") == 1u);
        host.plugin.stop();
    }

    // 9. PackageWatch unit behavior: per-package incomplete scans, cap rechecks,
    //    last-published rollback, and debounce restart after incomplete reads.
    {
        const auto source_for = [](const vise::luau::PackageSnapshot* snap,
                                   const std::u8string& key) {
            if (!snap)
                return std::string{};
            for (const auto& item : snap->scripts) {
                if (vise::luau::PackageWatch::identity(item.package) == key)
                    return item.source;
            }
            return std::string{};
        };
#ifndef _WIN32
        {
            TempDir root("package-watch-incomplete");
            CHECK(!root.path.empty());
            const auto packages = root.path / "packages";
            for (const char* id : {"pkg_a", "pkg_b"}) {
                const auto pkg = packages / id;
                CHECK(write_text_file(pkg / "vise.mod.json",
                                      std::string("{\"schema\":\"vise.mod.v1\",\"id\":\"") +
                                          id + "\",\"entry\":\"scripts/main.luau\"}"));
                CHECK(write_text_file(pkg / "scripts/main.luau", "return 1\n"));
                CHECK(write_text_file(pkg / "scripts/lib/mod.luau", "return 1\n"));
            }
            vise::luau::PackageWatch watch(packages, vise::luau::default_max_source_bytes);
            CHECK(watch.poll(0.25, true) != nullptr);
            const auto* initial = watch.poll(0.25, true);
            CHECK(initial != nullptr && initial->scripts.size() == 2u);
            const std::u8string key_a = u8"pkg_a/scripts/main.luau";
            const std::u8string key_b = u8"pkg_b/scripts/main.luau";
            CHECK(source_for(initial, key_a) == "return 1\n");

            // A has a pending edit, then its module walk becomes incomplete.
            CHECK(write_text_file(packages / "pkg_a" / "scripts" / "main.luau", "return 2\n"));
            CHECK(watch.poll(0.25, true) != nullptr);
            const auto extras = packages / "pkg_a" / "scripts" / "lib" / "extras";
            for (int i = 0; i < 1024; ++i) {
                CHECK(write_text_file(extras / ("f" + std::to_string(i) + ".luau"), "return {}\n"));
            }
            CHECK(watch.poll(0.25, true) != nullptr);
            // B's edit still confirms while A is incomplete; A keeps its old state.
            CHECK(write_text_file(packages / "pkg_b" / "scripts" / "main.luau", "return 22\n"));
            CHECK(watch.poll(0.25, true) != nullptr);
            const auto* snap = watch.poll(0.25, true);
            CHECK(snap != nullptr);
            if (snap) {
                CHECK(source_for(snap, key_a) == "return 1\n");
                CHECK(source_for(snap, key_b) == "return 22\n");
                CHECK(snap->cap_rejected.contains(key_a));
                CHECK(!snap->cap_rejected.contains(key_b));
            }
            // Recovery: the pre-incomplete pending edit must not publish on the
            // first complete read; two matching reads are required again.
            std::error_code rm_ec;
            std::filesystem::remove_all(extras, rm_ec);
            CHECK(!rm_ec);
            const auto* first_complete = watch.poll(0.25, true);
            CHECK(first_complete != nullptr);
            if (first_complete)
                CHECK(source_for(first_complete, key_a) == "return 1\n");
            const auto* second_complete = watch.poll(0.25, true);
            CHECK(second_complete != nullptr);
            if (second_complete) {
                CHECK(source_for(second_complete, key_a) == "return 2\n");
                CHECK(!second_complete->cap_rejected.contains(key_a));
            }
        }
#endif
        {
            TempDir root("package-watch-caps");
            CHECK(!root.path.empty());
            const auto packages = root.path / "packages";
            const auto pkg = packages / "pkg_c";
            CHECK(write_text_file(pkg / "vise.mod.json",
                                  "{\"schema\":\"vise.mod.v1\",\"id\":\"pkg_c\","
                                  "\"entry\":\"scripts/main.luau\"}"));
            CHECK(write_text_file(pkg / "scripts/main.luau", "return 1\n"));
            vise::luau::PackageWatch watch(packages, vise::luau::default_max_source_bytes);
            CHECK(watch.poll(0.25, true) != nullptr);
            const auto* first = watch.poll(0.25, true);
            CHECK(first != nullptr);
            const std::u8string key = u8"pkg_c/scripts/main.luau";
            CHECK(source_for(first, key) == "return 1\n");

            // B is observed once, then unrelated files push the package past the cap.
            CHECK(write_text_file(pkg / "scripts/main.luau", "return 2\n"));
            CHECK(watch.poll(0.25, true) != nullptr);
            const auto bulk = pkg / "bulk";
            for (int i = 0; i < 260; ++i) {
                CHECK(write_text_file(bulk / ("f" + std::to_string(i) + ".bin"), "x"));
            }
            const auto* capped = watch.poll(0.25, true);
            CHECK(capped != nullptr);
            if (capped) {
                CHECK(capped->cap_rejected.contains(key));
                CHECK(source_for(capped, key) == "return 1\n");
            }
            // A different over-cap edit must not roll back to unconfirmed B.
            CHECK(write_text_file(pkg / "scripts/main.luau", "return 3\n"));
            const auto* capped2 = watch.poll(0.25, true);
            CHECK(capped2 != nullptr);
            if (capped2) {
                CHECK(capped2->cap_rejected.contains(key));
                CHECK(source_for(capped2, key) == "return 1\n");
            }
            // Back within caps: two matching complete reads publish the edit.
            std::error_code rm_ec;
            std::filesystem::remove_all(bulk, rm_ec);
            CHECK(!rm_ec);
            const auto* pending_done = watch.poll(0.25, true);
            CHECK(pending_done != nullptr);
            if (pending_done)
                CHECK(source_for(pending_done, key) == "return 1\n");
            const auto* published = watch.poll(0.25, true);
            CHECK(published != nullptr);
            if (published) {
                CHECK(source_for(published, key) == "return 3\n");
                CHECK(!published->cap_rejected.contains(key));
            }
        }
    }

    // 10. A package over the shared caps keeps its last working VM even when a
    //     shared-module edit would otherwise reload it with rejected local code.
    {
        TempDir root("packages-cap-block");
        CHECK(!root.path.empty());
        const auto scripts = root.path / "scripts";
        std::filesystem::create_directories(scripts);
        CHECK(write_text_file(scripts / "lib/shared.luau", "return { v = 1 }\n"));
        const auto package = root.path / "packages" / "cap_pkg";
        CHECK(write_text_file(package / "vise.mod.json",
                              "{\"schema\":\"vise.mod.v1\",\"id\":\"cap_pkg\","
                              "\"entry\":\"scripts/main.luau\"}"));
        CHECK(write_text_file(package / "scripts/lib/core.luau", "return { v = 1 }\n"));
        CHECK(write_text_file(package / "scripts/main.luau", R"(
            local core = require("@/core")
            local shared = require("shared")
            vise.log("cap loaded " .. tostring(core.v) .. " " .. tostring(shared.v))
            vise.on_tick(function() vise.log("cap tick") end)
        )"));
        Host host;
        CHECK(host.start());
        CHECK(host.watch(scripts) == VISE_OK);
        CHECK(host.core.dispatch(0.25) == VISE_OK && host.core.dispatch(0.25) == VISE_OK);
        const auto has_info = [&host](std::string_view needle) {
            return std::any_of(host.logs.infos.begin(), host.logs.infos.end(),
                               [needle](const std::string& line) {
                                   return line.find(needle) != std::string::npos;
                               });
        };
        const auto count_info = [&host](std::string_view needle) {
            return std::count_if(host.logs.infos.begin(), host.logs.infos.end(),
                                 [needle](const std::string& line) {
                                     return line.find(needle) != std::string::npos;
                                 });
        };
        CHECK(count_info("cap loaded 1 1") == 1u);
        const auto ticks_before = count_info("cap tick");

        // Local module, shared module and over-cap growth together: the shared
        // edit must not install the rejected local module.
        CHECK(write_text_file(package / "scripts/lib/core.luau", "return { v = 2 }\n"));
        CHECK(write_text_file(scripts / "lib/shared.luau", "return { v = 2 }\n"));
        const auto bulk = package / "bulk";
        for (int i = 0; i < 300; ++i) {
            CHECK(write_text_file(bulk / ("f" + std::to_string(i) + ".bin"), "x"));
        }
        for (int i = 0; i < 4; ++i)
            CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(count_info("cap loaded ") == 1u);
        CHECK(!has_info("cap loaded 2 2"));
        CHECK(count_info("cap tick") > ticks_before);

        std::error_code rm_ec;
        std::filesystem::remove_all(bulk, rm_ec);
        CHECK(!rm_ec);
        for (int i = 0; i < 8; ++i)
            CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(has_info("cap loaded 2 2"));
        host.plugin.stop();
    }

    // 11. A rejected candidate whose shared import is being repaired is debounced:
    //     a transient helper write must not replace the running version, while a
    //     stable repair retries on the second matching read.
    {
        TempDir root("packages-rejected-shared-repair");
        CHECK(!root.path.empty());
        const auto scripts = root.path / "scripts";
        std::filesystem::create_directories(scripts);
        CHECK(write_text_file(scripts / "lib/shared.luau", "return { n = 1 }\n"));
        const auto package = root.path / "packages" / "rej_pkg";
        CHECK(write_text_file(package / "vise.mod.json",
                              "{\"schema\":\"vise.mod.v1\",\"id\":\"rej_pkg\","
                              "\"entry\":\"scripts/main.luau\"}"));
        CHECK(write_text_file(package / "scripts/main.luau", R"(
            local shared = require("shared")
            vise.log("rej loaded 1" .. tostring(shared.n))
        )"));
        Host host;
        CHECK(host.start());
        CHECK(host.watch(scripts) == VISE_OK);
        CHECK(host.core.dispatch(0.25) == VISE_OK && host.core.dispatch(0.25) == VISE_OK);
        const auto has_info = [&host](std::string_view needle) {
            return std::any_of(host.logs.infos.begin(), host.logs.infos.end(),
                               [needle](const std::string& line) {
                                   return line.find(needle) != std::string::npos;
                               });
        };
        CHECK(has_info("rej loaded 11"));

        CHECK(write_text_file(package / "scripts/main.luau", R"(
            local helper = require("helper")
            local shared = require("shared")
            vise.log("rej loaded 2 " .. helper.v .. tostring(shared.n))
        )"));
        CHECK(host.core.dispatch(0.25) == VISE_OK && host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.logs.reload_failures == 1u);
        CHECK(!has_info("rej loaded 2"));

        // First helper write observed once, then replaced by a different transient write.
        CHECK(write_text_file(scripts / "lib/helper.luau", "return { v = 'a' }\n"));
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(!has_info("rej loaded 2"));
        CHECK(write_text_file(scripts / "lib/helper.luau", "return { v = 'b' }\n"));
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(!has_info("rej loaded 2"));
        // Stable 'b' on the next read retries the rejected candidate.
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(has_info("rej loaded 2 b1"));
        host.plugin.stop();
    }

    // 12. Asset-only and plugin-only packages (omitted entry) are skipped cleanly
    //     by Luau discovery (0 warnings, 0 script slots, never shadow flat scripts),
    //     and PackageWatch ignores edits under stream/, textures/, patches/, overrides/.
    {
        TempDir root("packages-asset-only-and-watch-ignore");
        CHECK(!root.path.empty());
        const auto scripts = root.path / "scripts";
        const auto packages = root.path / "packages";

        // Flat script shares its stem with an asset-only package: must NOT be shadowed.
        CHECK(write_text_file(scripts / "car_pack.luau", "vise.log('flat car_pack ok')\n"));

        const auto asset_pkg = packages / "car_pack";
        CHECK(write_text_file(asset_pkg / "vise.mod.json", R"({
            "schema": "vise.mod.v1",
            "id": "car_pack",
            "name": "Car Pack"
        })"));
        CHECK(write_text_file(asset_pkg / "stream/addon/car.zft", "zft"));
        CHECK(write_text_file(asset_pkg / "textures/car.dgtex", "dgtex"));

        const auto plugin_pkg = packages / "native_only";
        CHECK(write_text_file(plugin_pkg / "vise.mod.json", R"({
            "schema": "vise.mod.v1",
            "id": "native_only",
            "plugins": ["plugins/helper.asi"]
        })"));
        CHECK(write_text_file(plugin_pkg / "plugins/helper.asi", "native"));

        const auto hybrid_pkg = packages / "hybrid_pkg";
        CHECK(write_text_file(hybrid_pkg / "vise.mod.json", R"({
            "schema": "vise.mod.v1",
            "id": "hybrid_pkg",
            "entry": "scripts/main.luau"
        })"));
        CHECK(write_text_file(hybrid_pkg / "scripts/main.luau", "return 1\n"));
        CHECK(write_text_file(hybrid_pkg / "stream/addon/a.zdr", "v1"));
        CHECK(write_text_file(hybrid_pkg / "textures/a.dgtex", "v1"));
        CHECK(write_text_file(hybrid_pkg / "patches/a.vpatch.json", "{}"));
        CHECK(write_text_file(hybrid_pkg / "overrides/common/data/a.meta", "<A/>"));
        CHECK(age_file(hybrid_pkg / "scripts/main.luau", std::chrono::seconds(30)));

        // discover_packages returns ONLY hybrid_pkg and emits zero warnings for asset/plugin-only packages.
        std::vector<std::string> disc_logs;
        const auto found = vise::luau::discover_packages(
            packages, [&disc_logs](std::string_view line) { disc_logs.emplace_back(line); });
        CHECK(found.size() == 1u);
        CHECK(found[0].id == "hybrid_pkg");
        CHECK(disc_logs.empty());

        // Host loads flat car_pack.luau cleanly without shadowing or warnings.
        Host host;
        CHECK(host.start());
        CHECK(host.watch(scripts) == VISE_OK);
        CHECK(host.core.dispatch(0.25) == VISE_OK && host.core.dispatch(0.25) == VISE_OK);
        const auto has_info = [&host](std::string_view needle) {
            return std::any_of(host.logs.infos.begin(), host.logs.infos.end(),
                               [needle](const std::string& line) {
                                   return line.find(needle) != std::string::npos;
                               });
        };
        CHECK(has_info("flat car_pack ok"));
        CHECK(std::none_of(host.logs.warns.begin(), host.logs.warns.end(), [](const std::string& w) {
            return w.find("car_pack") != std::string::npos || w.find("native_only") != std::string::npos;
        }));
        host.plugin.stop();

        // PackageWatch ignores edits/additions under stream/, textures/, patches/, overrides/.
        vise::luau::PackageWatch watch(packages, vise::luau::default_max_source_bytes);
        CHECK(watch.poll(0.25, true) != nullptr);
        const auto* settled = watch.poll(0.25, true);
        CHECK(settled != nullptr && settled->scripts.size() == 1u);
        CHECK(settled->scripts[0].source == "return 1\n");
        CHECK(watch.poll(0.25, true) == settled);
        CHECK(watch.last_content_reads() == 0u);
        CHECK(watch.last_tree_scans() == 0u);

        CHECK(write_text_file(hybrid_pkg / "stream/addon/a.zdr", "v2-modified"));
        CHECK(write_text_file(hybrid_pkg / "stream/addon/b.zdr", "added"));
        CHECK(write_text_file(hybrid_pkg / "textures/a.dgtex", "v2-modified"));
        CHECK(write_text_file(hybrid_pkg / "patches/a.vpatch.json", "{\"changed\":true}"));
        CHECK(write_text_file(hybrid_pkg / "overrides/common/data/a.meta", "<B/>"));
        for (int i = 0; i < 3; ++i) {
            CHECK(watch.poll(0.25) == nullptr);
            CHECK(watch.last_content_reads() == 0u);
            CHECK(watch.last_tree_scans() == 0u);
        }

        // Over-256 files in stream/ still stay within asset-tier cap and allow normal script reload.
        for (int i = 0; i < 270; ++i) {
            CHECK(write_text_file(hybrid_pkg / "stream/addon" / ("part_" + std::to_string(i) + ".zdr"), "z"));
        }
        CHECK(write_text_file(hybrid_pkg / "scripts/main.luau", "return 2\n"));
        CHECK(watch.poll(0.25, true) != nullptr);
        const auto* updated = watch.poll(0.25, true);
        CHECK(updated != nullptr && updated->scripts.size() == 1u);
        CHECK(updated->scripts[0].source == "return 2\n");
        CHECK(updated->cap_rejected.empty());
    }

    return true;
}

bool directory_watch_unit_tests()
{
    // 1. Clamping of max_scripts and max_source_bytes.
    {
        TempDir dir("unit-dw-clamp");
        CHECK(!dir.path.empty());
        vise::luau::DirectoryWatch low(dir.path, 0u, 1u);
        CHECK(low.max_scripts() == vise::luau::min_max_scripts);
        CHECK(low.max_source_bytes() == vise::luau::min_max_source_bytes);

        vise::luau::DirectoryWatch high(dir.path, 9999u, 999999999u);
        CHECK(high.max_scripts() == vise::luau::upper_max_scripts);
        CHECK(high.max_source_bytes() == vise::luau::upper_max_source_bytes);
    }

    // 2. Two-poll debounce, oversized script skipping, and trailing-slash directory handling.
    {
        TempDir dir("unit-dw-poll");
        CHECK(!dir.path.empty());
        CHECK(dir.write("ok.luau", "return 1\n"));
        CHECK(dir.write("ignored.txt", "not luau\n"));
        CHECK(dir.write("too_big.luau", std::string(vise::luau::min_max_source_bytes + 16u, 'x')));

        vise::luau::DirectoryWatch watch(dir.path / "", 4u, vise::luau::min_max_source_bytes);
        CHECK(watch.poll(0.25) == nullptr);
        CHECK(!watch.unavailable());
        const auto* snapshot = watch.poll(0.25);
        CHECK(snapshot != nullptr);
        CHECK(snapshot->size() == 1u);
        CHECK(snapshot->contains(u8"ok.luau"));
        CHECK(watch.oversized().size() == 1u);
        CHECK(watch.oversized().contains(u8"too_big.luau"));
        CHECK(watch.poll(0.25) == nullptr);

        // Content changes must be detected even when metadata is identical.
        const auto modified = std::filesystem::last_write_time(dir.path / "ok.luau");
        CHECK(dir.write("ok.luau", "return 2\n"));
        std::filesystem::last_write_time(dir.path / "ok.luau", modified);
        CHECK(watch.poll(0.25, true) == nullptr);
        snapshot = watch.poll(0.25, true);
        CHECK(snapshot && snapshot->at(u8"ok.luau") == "return 2\n");
        CHECK(watch.poll(0.25, true) == snapshot);
        CHECK(watch.poll(0.25) == nullptr);

        // Still oversized at another size: the same snapshot, nothing new to report.
        CHECK(dir.write("too_big.luau", std::string(vise::luau::min_max_source_bytes + 64u, 'y')));
        CHECK(watch.poll(0.25) == nullptr);
        CHECK(watch.poll(0.25) == nullptr);

        // Back under the limit: a new snapshot with the file as a source and nothing oversized.
        CHECK(dir.write("too_big.luau", "return 2\n"));
        CHECK(watch.poll(0.25) == nullptr);
        snapshot = watch.poll(0.25);
        CHECK(snapshot != nullptr);
        CHECK(snapshot->size() == 2u);
        CHECK(watch.oversized().empty());
    }

    // 3. Symlinked watch directory must be rejected even with a trailing separator.
    {
        TempDir dir("unit-dw-symlink");
        CHECK(!dir.path.empty());
        CHECK(dir.write("hello.luau", "return true\n"));

        const auto sym_dir = dir.path.parent_path() / (dir.path.filename().string() + "-sym");
        std::error_code ec;
        std::filesystem::create_directory_symlink(dir.path, sym_dir, ec);
        if (!ec) {
            vise::luau::DirectoryWatch watch(sym_dir / "");
            CHECK(watch.poll(0.25) == nullptr);
            CHECK(watch.unavailable());
            std::error_code rm_ec;
            std::filesystem::remove(sym_dir, rm_ec);
        }
    }

    // 3b. Package-shadowed flat names are neither read nor counted, so they do
    //     not fill a max_scripts slot.
    {
        TempDir dir("unit-dw-shadowed");
        CHECK(!dir.path.empty());
        CHECK(dir.write("dup.luau", "return 'flat dup'\n"));
        CHECK(dir.write("solo.luau", "return 'solo'\n"));
        vise::luau::DirectoryWatch watch(dir.path, 1u);
        watch.set_shadowed_names({u8"dup.luau"});
        CHECK(watch.poll(0.25) == nullptr);
        const auto* snapshot = watch.poll(0.25);
        CHECK(snapshot != nullptr);
        if (snapshot) {
            CHECK(snapshot->size() == 1u);
            CHECK(snapshot->contains(u8"solo.luau"));
            CHECK(!snapshot->contains(u8"dup.luau"));
        }
        CHECK(!watch.unavailable());
    }

    // 4. Storage trailing-slash bridge_dir_override, symlink rejection, and load() error handling.
    {
        TempDir dir("unit-storage-hardening");
        CHECK(!dir.path.empty());

        const auto bridge_dir = dir.path / "bridge";
        const auto bridge_with_slash = bridge_dir / "";
        CHECK(vise::luau::write_menu_bridge_json("{\"ok\":true}", bridge_with_slash));

        {
            std::ofstream cmd(bridge_dir / "custom_menu_cmd.json", std::ios::binary | std::ios::trunc);
            cmd << "{\"action\":\"ping\"}";
        }
        const auto cmd_text = vise::luau::read_menu_bridge_cmd_json(bridge_with_slash);
        CHECK(cmd_text.has_value());
        CHECK(*cmd_text == "{\"action\":\"ping\"}");

        // Symlinked directories with trailing slashes must be rejected by storage & menu bridge.
        const auto sym_dir = dir.path.parent_path() / (dir.path.filename().string() + "-sym");
        std::error_code ec;
        std::filesystem::create_directory_symlink(dir.path, sym_dir, ec);
        if (!ec) {
            CHECK(!vise::luau::resolve_storage_path(sym_dir, "demo").has_value());
            CHECK(!vise::luau::resolve_storage_path(sym_dir / "", "demo").has_value());
            CHECK(!vise::luau::write_menu_bridge_json("{\"x\":1}", sym_dir / ""));
            CHECK(!vise::luau::read_menu_bridge_cmd_json(sym_dir / "").has_value());
            std::error_code rm_ec;
            std::filesystem::remove(sym_dir, rm_ec);
        }

#if !defined(_WIN32)
        // Non-ENOENT stat failure (EACCES) must fail load() instead of succeeding as empty.
        if (::geteuid() != 0) {
            const auto locked_dir = dir.path / "locked";
            CHECK(std::filesystem::create_directory(locked_dir, ec) && !ec);
            const auto locked_file = locked_dir / "state.json";
            {
                std::ofstream out(locked_file, std::ios::binary | std::ios::trunc);
                out << "{\"k\":1}";
            }
            std::filesystem::permissions(locked_dir, std::filesystem::perms::none,
                                         std::filesystem::perm_options::replace, ec);
            if (!ec) {
                vise::luau::ScriptStorage locked_store(locked_file);
                const bool loaded = locked_store.load();
                std::error_code restore_ec;
                std::filesystem::permissions(locked_dir, std::filesystem::perms::owner_all,
                                             std::filesystem::perm_options::replace, restore_ec);
                CHECK(!loaded);
            }
        }

        // A queued clear must fail to persist over a dangling symlink.
        {
            const auto dangling = dir.path / "dangling_state.json";
            std::error_code sym_ec;
            std::filesystem::create_symlink(dir.path / "does_not_exist.json", dangling, sym_ec);
            if (!sym_ec) {
                vise::luau::ScriptStorage dangling_store(dangling);
                CHECK(dangling_store.clear());
                CHECK(!dangling_store.flush() && std::filesystem::is_symlink(dangling));
            }
        }

        // Pre-planted symlinks at temp paths must never be followed or overwrite their targets.
        {
            const auto victim = dir.path / "victim.txt";
            {
                std::ofstream out(victim, std::ios::binary | std::ios::trunc);
                out << "KEEP_INTACT";
            }
            const auto planted_tmp = bridge_dir / "custom_menu.json.tmp.0";
            std::error_code sym_ec;
            std::filesystem::create_symlink(victim, planted_tmp, sym_ec);
            if (!sym_ec) {
                CHECK(vise::luau::write_menu_bridge_json("{\"menus\":[]}", bridge_dir));
                std::string victim_after;
                CHECK(read_file_text(victim, victim_after));
                CHECK(victim_after == "KEEP_INTACT");
                std::filesystem::remove(planted_tmp, sym_ec);
            }
        }

        // Unreadable .data directory must cause resolve_storage_path() to fail (not ignore EACCES).
        if (::geteuid() != 0) {
            const auto locked_root = dir.path / "locked_scripts";
            const auto locked_data = locked_root / ".data";
            CHECK(std::filesystem::create_directories(locked_data, ec) && !ec);
            std::filesystem::permissions(locked_data, std::filesystem::perms::none,
                                         std::filesystem::perm_options::replace, ec);
            if (!ec) {
                const auto resolved = vise::luau::resolve_storage_path(locked_root, "demo");
                std::error_code restore_ec;
                std::filesystem::permissions(locked_data, std::filesystem::perms::owner_all,
                                             std::filesystem::perm_options::replace, restore_ec);
                CHECK(!resolved.has_value());
            }
        }
#endif

        // serialize_json() must clear `out` on failure instead of leaving truncated invalid JSON.
        {
            std::string out = "preexisting";
            vise::luau::DataObject obj;
            obj.emplace("key", vise::luau::DataValue(std::string("value_too_long")));
            CHECK(!vise::luau::serialize_json(vise::luau::DataValue(obj), out, 6u));
            CHECK(out.empty());
        }

        // load_luau_limits_for_scripts_dir() must reject symlinked and oversized vise.ini files.
        {
            const auto cfg_root = dir.path / "cfg_hardening";
            const auto cfg_scripts = cfg_root / "scripts";
            CHECK(std::filesystem::create_directories(cfg_scripts, ec) && !ec);

            const auto real_ini = dir.path / "real_vise.ini";
            {
                std::ofstream out(real_ini, std::ios::binary | std::ios::trunc);
                out << "[luau]\nmax_scripts = 32\n";
            }
            const auto sym_ini = cfg_root / "vise.ini";
            std::error_code sym_ec;
            std::filesystem::create_symlink(real_ini, sym_ini, sym_ec);
            if (!sym_ec) {
                const auto limits = vise::luau::load_luau_limits_for_scripts_dir(cfg_scripts);
                CHECK(limits == vise::luau::LuauLimits{});
                std::filesystem::remove(sym_ini, sym_ec);
            }

            // Oversized vise.ini (> 256 KiB) must be ignored safely.
            {
                std::ofstream out(sym_ini, std::ios::binary | std::ios::trunc);
                out << "[luau]\nmax_scripts = 32\n# " << std::string(260u * 1024u, 'a') << "\n";
            }
            const auto oversized_limits =
                vise::luau::load_luau_limits_for_scripts_dir(cfg_scripts);
            CHECK(oversized_limits == vise::luau::LuauLimits{});
        }
    }

    CHECK(directory_watch_fast_poll_tests());
    return true;
}

// vise.on_unload: cleanup handlers that run when a script is replaced by a reload, removed from
// the watched folder, or released at plugin shutdown.
bool prompt_unload_test()
{
    TempDir dir("prompt-unload");
    CHECK(!dir.path.empty());
    CHECK(std::filesystem::create_directories(dir.path / "lib"));
    const auto lib = std::filesystem::path(luau_examples_dir).parent_path() / "lib";
    std::string source;
    CHECK(read_file_text(lib / "prompt_helpers.luau", source));
    CHECK(dir.write("lib/prompt_helpers.luau", source));
    CHECK(dir.write("prompt.luau", R"(
        local Prompt = require("prompt_helpers")
        local created = false
        vise.on_tick(function()
            if created then return end
            created = true
            assert(Prompt.at(1, 2, 3) == 41)
            assert(Prompt.at(1, 2, 3) == 42)
            assert(Prompt.remove(41))
        end)
    )"));

    vise::core::NativeRegistry reg;
    uint64_t next_id = 41u;
    std::vector<uint64_t> removed;
    auto create = [](void* user, vise::core::NativeCallContext& ctx) noexcept -> vise_status_t {
        ctx.set_return_u64((*static_cast<uint64_t*>(user))++);
        return VISE_OK;
    };
    auto ok = [](void*, vise::core::NativeCallContext& ctx) noexcept -> vise_status_t {
        ctx.set_return_u64(1u);
        return VISE_OK;
    };
    auto remove = [](void* user, vise::core::NativeCallContext& ctx) noexcept -> vise_status_t {
        static_cast<std::vector<uint64_t>*>(user)->push_back(ctx.arg_u64(0u));
        return VISE_OK;
    };
    CHECK(reg.register_native(1u, create, &next_id, "PLAYER::_REGISTER_STANDALONE_INTERACTION") == VISE_OK);
    CHECK(reg.register_native(2u, ok, nullptr, "VISE::_SET_INTERACTION_PROMPT_TEXT") == VISE_OK);
    CHECK(reg.register_native(3u, ok, nullptr, "PLAYER::_GRANT_INTERACTION") == VISE_OK);
    CHECK(reg.register_native(4u, ok, nullptr, "PLAYER::IS_PLAYER_CONTROL_ON") == VISE_OK);
    CHECK(reg.register_native(5u, remove, &removed, "PLAYER::_UNREGISTER_STANDALONE_INTERACTION") == VISE_OK);
    Host host;
    host.core.set_native_registry(&reg);
    CHECK(host.start());
    CHECK(host.watch(dir.path) == VISE_OK);
    auto settle = [&] {
        return host.core.dispatch(0.25) == VISE_OK && host.core.dispatch(0.25) == VISE_OK;
    };
    CHECK(settle());
    CHECK(host.logs.tick_failures == 0 && removed.size() == 1u && removed.front() == 41u);
    CHECK(dir.write("prompt.luau", "error('bad edit')"));
    CHECK(settle());
    CHECK(host.logs.reload_failures == 1 && removed.size() == 1u);
    CHECK(std::filesystem::remove(dir.path / "prompt.luau"));
    CHECK(settle());
    CHECK(host.logs.unload_failures == 0 && removed.size() == 2u && removed.back() == 42u);
    host.plugin.stop();
    return true;
}

bool unload_handlers_tests()
{
    CHECK(prompt_unload_test());
    // Part 1: watched folder. Reload, rejected reload, removal and shutdown.
    {
        unsigned cleanup_calls = 0;
        auto mock_cleanup = [](void* u, vise::core::NativeCallContext&) noexcept -> vise_status_t {
            ++(*static_cast<unsigned*>(u));
            return VISE_OK;
        };
        vise::core::NativeRegistry reg;
        CHECK(reg.register_native(0x3333333333333333ULL, mock_cleanup, &cleanup_calls,
                                  "TEST::CLEANUP") == VISE_OK);

        TempDir dir("unload-watch");
        CHECK(!dir.path.empty());
        CHECK(dir.write("a.luau", R"(
            assert(not pcall(function() vise.on_unload = nil end))
            assert(not pcall(vise.on_unload))
            assert(not pcall(vise.on_unload, "not a function"))

            vise.on_unload(function(reason)
                vise.log("a_v1 first:" .. reason)
            end)
            vise.on_unload(function(reason)
                vise.native.call("TEST::CLEANUP", "->")
                local heard = vise.events.emit("bye", "a_v1")
                vise.log("a_v1 second:" .. reason .. ":" .. tostring(heard))
            end)
        )"));
        CHECK(dir.write("b.luau", R"(
            vise.events.on("bye", function(who)
                vise.log("b heard bye from " .. who)
            end)
            vise.on_unload(function(reason)
                local ok, err = pcall(vise.native.call, "TEST::CLEANUP", "->")
                local unavailable = string.find(tostring(err), "unavailable", 1, true) ~= nil
                vise.log("b unload:" .. reason .. ":" .. tostring(ok) .. ":" .. tostring(unavailable))
            end)
        )"));

        Host host;
        host.core.set_native_registry(&reg);
        CHECK(host.start());
        CHECK(host.watch(dir.path) == VISE_OK);
        CHECK(host.core.dispatch(0.0) == VISE_OK);
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.logs.reload_failures == 0 && host.logs.tick_failures == 0);
        CHECK(host.logs.infos.empty());
        CHECK(cleanup_calls == 0u);

        // A good reload runs the old version's handlers, newest first, on the script tick (so
        // natives work), after the new version initialized and before its init logs appear.
        CHECK(dir.write("a.luau", R"(
            vise.log("a_v2 init")
            vise.on_unload(function(reason)
                vise.log("a_v2 unload:" .. reason)
            end)
        )"));
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.logs.reload_failures == 0 && host.logs.unload_failures == 0 &&
              host.logs.event_failures == 0);
        CHECK(cleanup_calls == 1u);
        CHECK(host.logs.infos.size() == 4u);
        CHECK(host.logs.infos[0] == "b heard bye from a_v1");
        CHECK(host.logs.infos[1] == "a_v1 second:reload:1");
        CHECK(host.logs.infos[2] == "a_v1 first:reload");
        CHECK(host.logs.infos[3] == "a_v2 init");

        // A rejected reload runs nobody's handlers: not the candidate's, not the running version's.
        CHECK(dir.write("a.luau", R"(
            vise.on_unload(function()
                vise.log("LEAKED_CANDIDATE_UNLOAD")
            end)
            local boom
            boom()
        )"));
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.logs.reload_failures == 1u);
        CHECK(host.logs.infos.size() == 4u);

        // Deleting the file unloads the running version with "removed".
        CHECK(std::filesystem::remove(dir.path / "a.luau"));
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.logs.infos.size() == 5u);
        CHECK(host.logs.last_info() == "a_v2 unload:removed");
        CHECK(!has_info(host.logs, "LEAKED_CANDIDATE_UNLOAD"));

        // Shutdown is not a script tick: the handler still runs, natives report unavailable.
        host.plugin.stop();
        CHECK(host.logs.infos.size() == 6u);
        CHECK(host.logs.last_info() == "b unload:shutdown:false:true");
        CHECK(cleanup_calls == 1u);
        CHECK(host.logs.unload_failures == 0);
        host.core.set_native_registry(nullptr);
    }

    // Part 2: queued source. Late registration, the cap of eight, and failing handlers.
    {
        Host host;
        CHECK(host.start());
        CHECK(host.queue(R"(
            vise.on_unload(function(reason)
                vise.log("q1 oldest:" .. reason)
            end)
            vise.on_unload(function()
                error("cleanup failed")
            end)
            vise.on_unload(function()
                vise.wait(10)
            end)
            local registered_late = false
            vise.on_tick(function()
                if registered_late then
                    return
                end
                registered_late = true
                vise.on_unload(function(reason)
                    vise.log("q1 from tick:" .. reason)
                end)
                for _ = 1, 4 do
                    vise.on_unload(function() end)
                end
                assert(not pcall(vise.on_unload, function() end))
                vise.log("q1 tick ok")
            end)
        )") == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(host.logs.reload_failures == 0 && host.logs.tick_failures == 0);
        CHECK(host.logs.last_info() == "q1 tick ok");

        // A failing handler (an error, or a wait) is reported and the remaining ones still run.
        CHECK(host.queue(R"(
            vise.log("q2 init")
            vise.on_unload(function(reason)
                local more = pcall(vise.on_unload, function() end)
                vise.log("q2 unload:" .. reason .. ":" .. tostring(more))
            end)
        )") == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(host.logs.reload_failures == 0);
        CHECK(host.logs.unload_failures == 2u);
        CHECK(host.logs.infos.size() == 4u);
        CHECK(host.logs.infos[1] == "q1 from tick:reload");
        CHECK(host.logs.infos[2] == "q1 oldest:reload");
        CHECK(host.logs.infos[3] == "q2 init");

        // Handlers run once: a later tick or a second stop does not run them again.
        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(host.logs.infos.size() == 4u);
        host.plugin.stop();
        CHECK(host.logs.infos.size() == 5u);
        CHECK(host.logs.last_info() == "q2 unload:shutdown:false");
        CHECK(host.logs.unload_failures == 2u);
    }

    // Part 3: storage in a watched folder. During a reload the new version already owns the
    // file, so the old version's handler cannot write; on removal it can.
    {
        TempDir dir("unload-storage");
        CHECK(!dir.path.empty());
        CHECK(dir.write("c.luau", R"(
            assert(vise.storage.set("score", 1) == true)
            vise.on_tick(function() assert(vise.storage.set("score", 4)) end)
            vise.on_unload(function(reason)
                local set = vise.storage.set("score", 99)
                local removed = vise.storage.remove("score")
                local cleared = vise.storage.clear()
                vise.log("c_v1 unload:" .. reason .. ":" .. tostring(set) .. tostring(removed)
                    .. tostring(cleared) .. ":" .. tostring(vise.storage.get("score")))
            end)
        )"));

        Host host;
        CHECK(host.start());
        CHECK(host.watch(dir.path) == VISE_OK);
        CHECK(host.core.dispatch(0.0) == VISE_OK);
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.logs.reload_failures == 0);

        CHECK(dir.write("c.luau", R"(
            assert(vise.storage.get("score") == 4)
            assert(vise.storage.set("score", 2) == true)
            vise.on_unload(function(reason)
                vise.log("c_v2 unload:" .. reason .. ":" .. tostring(vise.storage.set("score", 3)))
            end)
            vise.on_tick(function()
                vise.log("c_v2 score:" .. tostring(vise.storage.get("score")))
            end)
        )"));
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.logs.reload_failures == 0 && host.logs.unload_failures == 0);
        CHECK(has_info(host.logs, "c_v1 unload:reload:falsefalsefalse:4"));
        CHECK(host.logs.last_info() == "c_v2 score:2");

        CHECK(std::filesystem::remove(dir.path / "c.luau"));
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.logs.last_info() == "c_v2 unload:removed:true");
        std::string stored;
        CHECK(read_file_text(dir.path / ".data" / "c.json", stored));
        CHECK(stored.find("\"score\":3") != std::string::npos);
        host.plugin.stop();
        CHECK(host.logs.unload_failures == 0);
    }

    // Part 4: a script whose handlers have run hears nothing more. Two scripts leave in the
    // same poll (and later at shutdown); the second one's handler emits an event the first
    // listens to. During its own cleanup a script still hears events.
    {
        const char* listener = R"(
            vise.events.on("late", function(who)
                vise.log("LATE_LISTENER:" .. who)
            end)
            vise.events.on("own", function()
                vise.log("a heard own")
            end)
            vise.on_unload(function(reason)
                vise.log("a unload:" .. reason .. ":" .. tostring(vise.events.emit("own")))
            end)
        )";
        const char* emitter = R"(
            vise.on_unload(function(reason)
                vise.log("z unload:" .. reason .. ":" .. tostring(vise.events.emit("late", "z")))
            end)
        )";
        TempDir dir("unload-peers");
        CHECK(!dir.path.empty());
        CHECK(dir.write("a.luau", listener));
        CHECK(dir.write("z.luau", emitter));

        Host host;
        CHECK(host.start());
        CHECK(host.watch(dir.path) == VISE_OK);
        CHECK(host.core.dispatch(0.0) == VISE_OK);
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.logs.reload_failures == 0 && host.logs.infos.empty());

        CHECK(std::filesystem::remove(dir.path / "a.luau"));
        CHECK(std::filesystem::remove(dir.path / "z.luau"));
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(!has_info(host.logs, "LATE_LISTENER:z"));
        CHECK(host.logs.infos.size() == 3u);
        CHECK(host.logs.infos[0] == "a heard own");
        CHECK(host.logs.infos[1] == "a unload:removed:1");
        CHECK(host.logs.infos[2] == "z unload:removed:0");

        CHECK(dir.write("a.luau", listener));
        CHECK(dir.write("z.luau", emitter));
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.logs.reload_failures == 0 && host.logs.infos.size() == 3u);
        host.plugin.stop();
        CHECK(!has_info(host.logs, "LATE_LISTENER:z"));
        CHECK(host.logs.infos.size() == 6u);
        CHECK(host.logs.infos[4] == "a unload:shutdown:1");
        CHECK(host.logs.infos[5] == "z unload:shutdown:0");
        CHECK(host.logs.unload_failures == 0 && host.logs.event_failures == 0);
    }

    return true;
}

// vise.audio.play with Ogg Opus (.opus): the container reader on every system, the decoder where
// Windows has one.

// A quarter second of a 440 Hz tone at 0.4 of full scale: mono, 20 ms packets, made with libopus.
constexpr std::uint8_t opus_tone_fixture[] = {
    0x4F, 0x67, 0x67, 0x53, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xAC, 0x5B,
    0x1A, 0x5E, 0x00, 0x00, 0x00, 0x00, 0x3E, 0x2D, 0x0F, 0x7D, 0x01, 0x13, 0x4F, 0x70, 0x75, 0x73,
    0x48, 0x65, 0x61, 0x64, 0x01, 0x01, 0x38, 0x01, 0x40, 0x1F, 0x00, 0x00, 0x00, 0x00, 0x00, 0x4F,
    0x67, 0x67, 0x53, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xAC, 0x5B, 0x1A,
    0x5E, 0x01, 0x00, 0x00, 0x00, 0xA7, 0x85, 0x4C, 0x44, 0x04, 0xFF, 0xFF, 0xFF, 0x1C, 0x4F, 0x70,
    0x75, 0x73, 0x54, 0x61, 0x67, 0x73, 0x0D, 0x00, 0x00, 0x00, 0x6C, 0x69, 0x62, 0x6F, 0x70, 0x75,
    0x73, 0x20, 0x31, 0x2E, 0x35, 0x2E, 0x32, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x4F, 0x67, 0x67, 0x53, 0x00, 0x04, 0x18, 0x30, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0xAC, 0x5B, 0x1A, 0x5E, 0x02, 0x00, 0x00, 0x00, 0x37, 0xB4, 0x51,
    0x93, 0x0D, 0x19, 0x16, 0x12, 0x12, 0x13, 0x10, 0x13, 0x18, 0x16, 0x13, 0x15, 0x11, 0x14, 0x08,
    0x84, 0x7A, 0x6E, 0x60, 0x1C, 0x63, 0x4B, 0x56, 0x4A, 0xAD, 0xD3, 0xF4, 0x53, 0x1B, 0x82, 0x6C,
    0x95, 0x18, 0xF4, 0xF5, 0x59, 0x52, 0x72, 0x50, 0x08, 0xAC, 0x35, 0x71, 0xC9, 0x96, 0x7F, 0x90,
    0x24, 0xC0, 0x82, 0x1A, 0x8F, 0x0B, 0x4A, 0x30, 0x15, 0xB1, 0x8C, 0xF6, 0x9E, 0x52, 0x08, 0xA5,
    0xFD, 0x37, 0x06, 0xD9, 0xDB, 0xD4, 0xDD, 0xAD, 0xF1, 0xFC, 0x90, 0x9C, 0x1A, 0x8D, 0x48, 0x10,
    0x08, 0xA5, 0x11, 0xF0, 0x77, 0x32, 0xAA, 0x5C, 0x4B, 0x6D, 0xC5, 0x15, 0x73, 0xAC, 0x38, 0x4C,
    0x7C, 0x57, 0x08, 0xA5, 0x11, 0xF0, 0x77, 0x32, 0xAA, 0x5E, 0xA9, 0xB8, 0xB5, 0x18, 0xC8, 0xE8,
    0x72, 0x31, 0xFC, 0x45, 0x85, 0x08, 0xA5, 0x11, 0xF0, 0x77, 0x2F, 0x47, 0x88, 0x18, 0x92, 0x75,
    0x47, 0x19, 0x88, 0xA4, 0xD4, 0x08, 0xA5, 0x11, 0xF0, 0x77, 0x32, 0xAA, 0x56, 0x9B, 0xAA, 0x28,
    0xE9, 0xFE, 0x07, 0x1C, 0xE4, 0x49, 0xE6, 0x1A, 0x08, 0xA5, 0x11, 0xEE, 0xFC, 0x01, 0x27, 0x8A,
    0xAE, 0xD1, 0x83, 0x3D, 0xAB, 0x04, 0xFF, 0x68, 0xA4, 0x7E, 0x6B, 0xD5, 0xA4, 0xD7, 0x6E, 0xA0,
    0x08, 0xA5, 0x11, 0xF0, 0x77, 0x32, 0xAA, 0x5C, 0x33, 0x87, 0xA2, 0x92, 0x92, 0x57, 0x91, 0xFA,
    0x32, 0xE4, 0xAF, 0xCE, 0x76, 0xC4, 0x08, 0xA5, 0x11, 0xF0, 0x77, 0x32, 0xAA, 0x5E, 0x58, 0x22,
    0x07, 0xE7, 0x70, 0xDC, 0xED, 0x79, 0x1E, 0xEB, 0x78, 0x08, 0xA5, 0x25, 0xE0, 0x3D, 0xEA, 0xE6,
    0x99, 0x56, 0x25, 0xAC, 0x0E, 0x3D, 0x7D, 0xB6, 0x4A, 0xB9, 0x6A, 0xAC, 0x32, 0x3F, 0x08, 0xA5,
    0x11, 0xF0, 0x77, 0x32, 0xAA, 0x5C, 0x4F, 0xC0, 0x5D, 0x71, 0xB5, 0x03, 0xFA, 0x19, 0x80, 0x08,
    0xA6, 0xAB, 0x52, 0x02, 0x3C, 0x0F, 0x10, 0xC8, 0xC9, 0xD6, 0xEB, 0x89, 0x57, 0x4B, 0x0F, 0x27,
    0xE9, 0x4F, 0x60,
};

std::vector<std::uint8_t> ogg_page(std::uint8_t flags, std::uint64_t granule, std::uint32_t serial,
                                   std::uint32_t sequence, const std::vector<std::uint8_t>& lacing,
                                   const std::vector<std::uint8_t>& body)
{
    std::vector<std::uint8_t> page = {0x4F, 0x67, 0x67, 0x53, 0x00, flags}; // "OggS", version 0
    for (unsigned i = 0; i < 8u; ++i)
        page.push_back(static_cast<std::uint8_t>(granule >> (8u * i)));
    for (unsigned i = 0; i < 4u; ++i)
        page.push_back(static_cast<std::uint8_t>(serial >> (8u * i)));
    for (unsigned i = 0; i < 4u; ++i)
        page.push_back(static_cast<std::uint8_t>(sequence >> (8u * i)));
    page.insert(page.end(), 4u, std::uint8_t{0}); // the checksum, filled in below
    page.push_back(static_cast<std::uint8_t>(lacing.size()));
    page.insert(page.end(), lacing.begin(), lacing.end());
    page.insert(page.end(), body.begin(), body.end());
    const std::uint32_t crc = vise::luau::ogg_page_crc(page);
    for (std::size_t i = 0; i < 4u; ++i)
        page[22u + i] = static_cast<std::uint8_t>(crc >> (8u * i));
    return page;
}

std::vector<std::uint8_t> opus_head(std::uint8_t channels, std::uint16_t pre_skip, std::int16_t gain_q8 = 0,
                                    std::uint8_t family = 0, std::uint8_t version = 1)
{
    const auto gain = static_cast<std::uint16_t>(gain_q8);
    return {0x4F, 0x70, 0x75, 0x73, 0x48, 0x65, 0x61, 0x64, // "OpusHead"
            version, channels, static_cast<std::uint8_t>(pre_skip & 0xFFu), static_cast<std::uint8_t>(pre_skip >> 8),
            0x40, 0x1F, 0x00, 0x00, // made from 8000 Hz sound
            static_cast<std::uint8_t>(gain & 0xFFu), static_cast<std::uint8_t>(gain >> 8), family};
}

constexpr std::uint32_t test_opus_serial = 0x1234ABCDu;

// A whole stream: the head page, an empty tags page, then the sound packets, at most 255 a page.
// final_granule 0 means "where the packets end".
std::vector<std::uint8_t> ogg_opus_file(const std::vector<std::uint8_t>& head,
                                        const std::vector<std::vector<std::uint8_t>>& packets,
                                        std::uint64_t final_granule = 0)
{
    const std::vector<std::uint8_t> tags = {0x4F, 0x70, 0x75, 0x73, 0x54, 0x61, 0x67, 0x73, // "OpusTags"
                                            0, 0, 0, 0, 0, 0, 0, 0};
    std::vector<std::uint8_t> file;
    std::uint32_t sequence = 0;
    const auto add = [&](std::uint8_t flags, std::uint64_t granule, const std::vector<std::uint8_t>& lacing,
                         const std::vector<std::uint8_t>& body) {
        const auto page = ogg_page(flags, granule, test_opus_serial, sequence++, lacing, body);
        file.insert(file.end(), page.begin(), page.end());
    };
    add(0x02, 0, {static_cast<std::uint8_t>(head.size())}, head);
    add(0x00, 0, {static_cast<std::uint8_t>(tags.size())}, tags);
    std::uint64_t granule = 0;
    for (std::size_t at = 0; at < packets.size(); at += 255u) {
        const std::size_t end = std::min(packets.size(), at + 255u);
        std::vector<std::uint8_t> lacing;
        std::vector<std::uint8_t> body;
        for (std::size_t i = at; i < end; ++i) {
            lacing.push_back(static_cast<std::uint8_t>(packets[i].size())); // every test packet is under 255 bytes
            body.insert(body.end(), packets[i].begin(), packets[i].end());
            granule += vise::luau::opus_packet_samples(packets[i]);
        }
        const bool last = end == packets.size();
        add(last ? 0x04 : 0x00, last && final_granule != 0u ? final_granule : granule, lacing, body);
    }
    return file;
}

std::vector<std::int16_t> wav_samples(const std::vector<std::uint8_t>& wav)
{
    std::vector<std::int16_t> samples(wav.size() > 44u ? (wav.size() - 44u) / 2u : 0u);
    if (!samples.empty())
        std::memcpy(samples.data(), wav.data() + 44u, samples.size() * 2u);
    return samples;
}

double rms_of(const std::vector<std::int16_t>& samples)
{
    double sum = 0.0;
    for (const std::int16_t s : samples)
        sum += static_cast<double>(s) * static_cast<double>(s);
    return samples.empty() ? 0.0 : std::sqrt(sum / static_cast<double>(samples.size()));
}

bool audio_opus_tests()
{
    using vise::luau::decode_ogg_opus_to_wav;
    using vise::luau::parse_ogg_opus;

    // Part 1: how much sound a packet holds, from its first bytes.
    {
        const auto samples = [](std::initializer_list<std::uint8_t> bytes) {
            return vise::luau::opus_packet_samples(std::span<const std::uint8_t>(bytes.begin(), bytes.size()));
        };
        CHECK(samples({0x00}) == 480u);        // SILK narrowband, 10 ms
        CHECK(samples({0x08}) == 960u);        // 20 ms
        CHECK(samples({0x18}) == 2880u);       // 60 ms
        CHECK(samples({0x60}) == 480u);        // hybrid, 10 ms
        CHECK(samples({0x68}) == 960u);        // hybrid, 20 ms
        CHECK(samples({0x80}) == 120u);        // CELT, 2.5 ms
        CHECK(samples({0xF8}) == 960u);        // CELT fullband, 20 ms
        CHECK(samples({0x09}) == 1920u);       // two frames
        CHECK(samples({0x0B, 0x03}) == 2880u); // a counted three frames
        CHECK(samples({0x0B}) == 0u);          // the count is missing
        CHECK(samples({0x0B, 0x00}) == 0u);    // no frames
        CHECK(samples({0x1B, 0x03}) == 0u);    // 180 ms: more than a packet may hold
        CHECK(samples({}) == 0u);

        // The frames a packet says it holds must fit in it (RFC 6716, section 3.2).
        CHECK(samples({0x09, 0xAA}) == 0u);             // two equal frames cannot share one byte
        CHECK(samples({0x09, 0xAA, 0xBB}) == 1920u);
        CHECK(samples({0x0A}) == 0u);                   // two frames: the first one's length is missing
        CHECK(samples({0x0A, 0x00}) == 1920u);          // two empty frames
        CHECK(samples({0x0A, 0x01, 0xAA}) == 1920u);
        CHECK(samples({0x0A, 0x02, 0xAA}) == 0u);       // the first frame runs past the end
        CHECK(samples({0x0A, 0xFC}) == 0u);             // a two-byte length cut short
        CHECK(samples({0x0B, 0x03, 0xAA}) == 0u);       // one byte is not three equal frames
        CHECK(samples({0x0B, 0x03, 0xAA, 0xBB, 0xCC}) == 2880u);
        CHECK(samples({0x0B, 0x43}) == 0u);             // padding flagged, its length missing
        CHECK(samples({0x0B, 0x43, 0x02, 0x00, 0x00}) == 2880u);
        CHECK(samples({0x0B, 0x43, 0x03, 0x00, 0x00}) == 0u); // more padding than packet
        CHECK(samples({0x0B, 0x82}) == 0u);             // written lengths: the first is missing
        CHECK(samples({0x0B, 0x82, 0x01, 0xAA}) == 1920u);
        CHECK(samples({0x0B, 0x82, 0x02, 0xAA}) == 0u); // the first frame runs past the end
        std::vector<std::uint8_t> one_frame(1276u, std::uint8_t{0x08});
        CHECK(vise::luau::opus_packet_samples(one_frame) == 960u); // 1275 bytes: the largest frame
        one_frame.push_back(0x08);
        CHECK(vise::luau::opus_packet_samples(one_frame) == 0u);
    }

    // A packet of one empty 20 ms frame: valid, and decodes to silence.
    const std::vector<std::uint8_t> silent_packet = {0x08};
    const std::vector<std::vector<std::uint8_t>> ten(10u, silent_packet);
    const std::vector<std::uint8_t> head = opus_head(1u, 312u);
    const std::vector<std::uint8_t> good = ogg_opus_file(head, ten, 9500u);
    // A stream put together page by page: the head page, the tags page, then the pages given.
    const std::uint64_t no_granule = ~std::uint64_t{0};
    const auto stream_of = [&](const std::vector<std::vector<std::uint8_t>>& sound_pages) {
        const std::vector<std::uint8_t> tags = {0x4F, 0x70, 0x75, 0x73, 0x54, 0x61, 0x67, 0x73, 0, 0, 0, 0, 0, 0, 0, 0};
        std::vector<std::uint8_t> file = ogg_page(0x02, 0, test_opus_serial, 0, {19u}, head);
        const std::vector<std::uint8_t> tags_page = ogg_page(0x00, 0, test_opus_serial, 1, {16u}, tags);
        file.insert(file.end(), tags_page.begin(), tags_page.end());
        for (const auto& page : sound_pages)
            file.insert(file.end(), page.begin(), page.end());
        return file;
    };
    const std::vector<std::uint8_t> sound_one = ogg_page(0x00, 960u, test_opus_serial, 2, {1u}, silent_packet);
    const std::vector<std::uint8_t> sound_two = ogg_page(0x00, 1920u, test_opus_serial, 3, {1u}, silent_packet);
    const std::vector<std::uint8_t> sound_three = ogg_page(0x04, 2880u, test_opus_serial, 4, {1u}, silent_packet);
    // One packet over three pages; a page no packet ends on stands nowhere (-1).
    std::vector<std::uint8_t> bigger = {0x08};
    for (unsigned i = 0; i < 554u; ++i)
        bigger.push_back(static_cast<std::uint8_t>(i));
    const std::vector<std::uint8_t> part_one = ogg_page(
        0x00, no_granule, test_opus_serial, 2, {255u}, std::vector<std::uint8_t>(bigger.begin(), bigger.begin() + 255));
    const std::vector<std::uint8_t> part_two = ogg_page(
        0x01, no_granule, test_opus_serial, 3, {255u},
        std::vector<std::uint8_t>(bigger.begin() + 255, bigger.begin() + 510));
    const std::vector<std::uint8_t> part_three = ogg_page(
        0x05, 960u, test_opus_serial, 4, {45u}, std::vector<std::uint8_t>(bigger.begin() + 510, bigger.end()));

    // Part 2: reading the container.
    {
        const auto stream = parse_ogg_opus(good);
        CHECK(stream.has_value());
        CHECK(stream->channels == 1 && stream->pre_skip == 312 && stream->output_gain_q8 == 0);
        CHECK(stream->head == head);
        CHECK(stream->sizes == std::vector<std::uint32_t>(10u, 1u));
        CHECK(stream->bytes == std::vector<std::uint8_t>(10u, std::uint8_t{0x08}));
        // The last page says where the sound ends, never more than the packets hold.
        CHECK(stream->samples == 9500u - 312u);
        const auto all = parse_ogg_opus(ogg_opus_file(head, ten));
        CHECK(all && all->samples == 9600u - 312u);
        const auto beyond = parse_ogg_opus(ogg_opus_file(head, ten, 99999u));
        CHECK(beyond && beyond->samples == 9600u - 312u);

        const auto stereo = parse_ogg_opus(ogg_opus_file(opus_head(2u, 0u, -1536), ten));
        CHECK(stereo && stereo->channels == 2 && stereo->output_gain_q8 == -1536 && stereo->samples == 9600u);

        const auto tone = parse_ogg_opus(opus_tone_fixture);
        CHECK(tone && tone->channels == 1 && tone->pre_skip == 312 && tone->sizes.size() == 13u);
        CHECK(tone->samples == 12000u);

        // A stream cut out of a longer one starts above zero: its first sound page says by how
        // much, and the last page's position counts from there (RFC 7845, section 4.5).
        {
            const std::vector<std::uint8_t> tags = {0x4F, 0x70, 0x75, 0x73, 0x54, 0x61, 0x67, 0x73, 0, 0, 0, 0, 0, 0, 0, 0};
            std::vector<std::uint8_t> file;
            for (const auto& page : {ogg_page(0x02, 0, test_opus_serial, 0, {19u}, head),
                                     ogg_page(0x00, 0, test_opus_serial, 1, {16u}, tags),
                                     ogg_page(0x00, 1960u, test_opus_serial, 2, {1u}, silent_packet),
                                     ogg_page(0x04, 2800u, test_opus_serial, 3, {1u}, silent_packet)})
                file.insert(file.end(), page.begin(), page.end());
            const auto cut_out = parse_ogg_opus(file);
            CHECK(cut_out && cut_out->samples == 2800u - 1000u - 312u);
        }

        // A packet that runs over two pages comes back in one piece.
        std::vector<std::uint8_t> big = {0x08};
        for (unsigned i = 0; i < 299u; ++i)
            big.push_back(static_cast<std::uint8_t>(i));
        const auto two_pages = [&](std::uint8_t second_flags) {
            std::vector<std::uint8_t> file;
            const std::vector<std::uint8_t> tags = {0x4F, 0x70, 0x75, 0x73, 0x54, 0x61, 0x67, 0x73, 0, 0, 0, 0, 0, 0, 0, 0};
            const std::vector<std::vector<std::uint8_t>> pages = {
                ogg_page(0x02, 0, test_opus_serial, 0, {19u}, head),
                ogg_page(0x00, 0, test_opus_serial, 1, {16u}, tags),
                ogg_page(0x00, ~std::uint64_t{0}, test_opus_serial, 2, {255u},
                         std::vector<std::uint8_t>(big.begin(), big.begin() + 255)),
                ogg_page(second_flags, 960u, test_opus_serial, 3, {45u},
                         std::vector<std::uint8_t>(big.begin() + 255, big.end())),
            };
            for (const auto& page : pages)
                file.insert(file.end(), page.begin(), page.end());
            return file;
        };
        const auto joined = parse_ogg_opus(two_pages(0x05));
        CHECK(joined && joined->sizes == std::vector<std::uint32_t>{300u} && joined->bytes == big);
        CHECK(joined->samples == 960u - 312u);
        CHECK(!parse_ogg_opus(two_pages(0x04))); // the second page does not say it goes on
        const auto three_parts = parse_ogg_opus(stream_of({part_one, part_two, part_three}));
        CHECK(three_parts && three_parts->sizes == std::vector<std::uint32_t>{555u} && three_parts->bytes == bigger);
        CHECK(three_parts->samples == 960u - 312u);

        const auto three_pages = parse_ogg_opus(stream_of({sound_one, sound_two, sound_three}));
        CHECK(three_pages && three_pages->samples == 2880u - 312u);
        // A first sound page that is also the last says where a short sound ends.
        const auto short_sound =
            parse_ogg_opus(stream_of({ogg_page(0x04, 480u, test_opus_serial, 2, {1u}, silent_packet)}));
        CHECK(short_sound && short_sound->samples == 480u - 312u);
        // An empty last page only ends the stream.
        const auto closed = parse_ogg_opus(stream_of({sound_one, ogg_page(0x04, 960u, test_opus_serial, 3, {}, {})}));
        CHECK(closed && closed->samples == 960u - 312u);
    }

    // Part 3: what the reader refuses.
    {
        // A cut-off file, at every length, without reading past its end.
        for (std::size_t length = 0; length < good.size(); ++length) {
            const std::vector<std::uint8_t> cut(good.begin(), good.begin() + static_cast<std::ptrdiff_t>(length));
            CHECK(!parse_ogg_opus(cut));
        }
        // A file that lost its last page whole: every page left is sound, but the stream never ends.
        {
            const std::vector<std::uint8_t> long_file =
                ogg_opus_file(head, std::vector<std::vector<std::uint8_t>>(300u, silent_packet));
            CHECK(parse_ogg_opus(long_file).has_value());
            const char magic[] = {0x4F, 0x67, 0x67, 0x53};
            const auto last_page = std::find_end(long_file.begin(), long_file.end(), std::begin(magic), std::end(magic));
            CHECK(last_page != long_file.end() && last_page != long_file.begin());
            CHECK(!parse_ogg_opus(std::vector<std::uint8_t>(long_file.begin(), last_page)));
        }
        // Pages are numbered one after another. A page lost from the middle leaves a gap: the sound
        // it held is gone, and the two ends of a packet around it are not one packet.
        CHECK(!parse_ogg_opus(stream_of({sound_one, sound_three})));
        CHECK(!parse_ogg_opus(stream_of({part_one, part_three})));
        // A page a sound packet ends on says where the sound stands after it.
        CHECK(!parse_ogg_opus(stream_of({sound_one, ogg_page(0x04, no_granule, test_opus_serial, 3, {1u}, silent_packet)})));
        CHECK(!parse_ogg_opus(stream_of({ogg_page(0x00, no_granule, test_opus_serial, 2, {1u}, silent_packet),
                                         ogg_page(0x04, 1920u, test_opus_serial, 3, {1u}, silent_packet)})));
        // The first sound page stands at no less than its packets hold, unless it is also the
        // last page (RFC 7845, section 4.5); a last page inside the pre-skip leaves no sound.
        CHECK(!parse_ogg_opus(stream_of({ogg_page(0x00, 480u, test_opus_serial, 2, {1u}, silent_packet),
                                         ogg_page(0x04, 1920u, test_opus_serial, 3, {1u}, silent_packet)})));
        CHECK(!parse_ogg_opus(stream_of({ogg_page(0x04, 300u, test_opus_serial, 2, {1u}, silent_packet)})));
        // The file is one stream and nothing else: no bytes after it, no second stream.
        std::vector<std::uint8_t> longer = good;
        longer.insert(longer.end(), {1u, 2u, 3u});
        CHECK(!parse_ogg_opus(longer));
        longer = good;
        longer.insert(longer.end(), good.begin(), good.end());
        CHECK(!parse_ogg_opus(longer));

        std::vector<std::uint8_t> damaged = good;
        damaged.back() ^= 0x01u; // the page checksum no longer fits
        CHECK(!parse_ogg_opus(damaged));
        damaged = good;
        damaged[0] = 0x58u; // not "OggS"
        CHECK(!parse_ogg_opus(damaged));

        CHECK(!parse_ogg_opus(ogg_opus_file(opus_head(3u, 312u), ten)));         // more than stereo
        CHECK(!parse_ogg_opus(ogg_opus_file(opus_head(1u, 312u, 0, 1u), ten)));  // a channel mapping table
        CHECK(!parse_ogg_opus(ogg_opus_file(opus_head(1u, 312u, 0, 0u, 16u), ten))); // a newer major version
        CHECK(!parse_ogg_opus(ogg_opus_file(head, {})));                         // no sound
        CHECK(!parse_ogg_opus(ogg_opus_file(head, {{0x0B}})));                   // a packet that is not valid
        CHECK(!parse_ogg_opus(ogg_opus_file(opus_head(1u, 9600u), ten)));        // nothing left after the pre-skip

        // A second stream's page, a first page that does not open a stream, and no tags packet.
        const std::vector<std::uint8_t> first = ogg_page(0x02, 0, test_opus_serial, 0, {19u}, head);
        const std::vector<std::uint8_t> sound = ogg_page(0x04, 960u, test_opus_serial, 1, {1u}, silent_packet);
        std::vector<std::uint8_t> file = first;
        const std::vector<std::uint8_t> other = ogg_page(0x00, 0, test_opus_serial + 1u, 1, {1u}, silent_packet);
        file.insert(file.end(), other.begin(), other.end());
        CHECK(!parse_ogg_opus(file));
        file = ogg_page(0x00, 0, test_opus_serial, 0, {19u}, head);
        file.insert(file.end(), sound.begin(), sound.end());
        CHECK(!parse_ogg_opus(file));
        file = first;
        file.insert(file.end(), sound.begin(), sound.end());
        CHECK(!parse_ogg_opus(file));

        // Three minutes is the longest sound, and max_opus_file_bytes the largest file.
        const std::vector<std::uint8_t> sixty_ms = {0x18};
        std::vector<std::vector<std::uint8_t>> minutes(3000u, sixty_ms);
        const auto longest = parse_ogg_opus(ogg_opus_file(opus_head(1u, 0u), minutes));
        CHECK(longest && longest->samples == vise::luau::max_opus_samples);
        minutes.push_back(sixty_ms);
        CHECK(!parse_ogg_opus(ogg_opus_file(opus_head(1u, 0u), minutes)));
        // The length is what is played: three minutes behind a pre-skip take one packet more
        // than three minutes of packets, and the last page trims what is over.
        const std::vector<std::vector<std::uint8_t>> trimmed(9001u, silent_packet);
        const std::uint64_t three_minutes = vise::luau::max_opus_samples + 312u;
        const auto exact = parse_ogg_opus(ogg_opus_file(head, trimmed, three_minutes));
        CHECK(exact && exact->samples == vise::luau::max_opus_samples);
        CHECK(!parse_ogg_opus(ogg_opus_file(head, trimmed, three_minutes + 1u)));
        CHECK(!parse_ogg_opus(ogg_opus_file(head, trimmed))); // not trimmed: 648 samples over
        CHECK(!parse_ogg_opus(std::vector<std::uint8_t>(vise::luau::max_opus_file_bytes + 1u)));
    }

    // Part 4: decoding, where the system has an Opus decoder (Windows 10 and 11).
    if (!vise::luau::opus_decoder_available()) {
        std::puts("no system Opus decoder here: the decode checks are skipped");
        CHECK(!decode_ogg_opus_to_wav(opus_tone_fixture));
    } else {
        const auto wav = decode_ogg_opus_to_wav(opus_tone_fixture);
        CHECK(wav.has_value());
        // A plain WAV image: PCM, mono, 48 kHz, 16 bit, exactly as long as the stream says.
        CHECK(wav->size() == 44u + 12000u * 2u);
        CHECK(std::memcmp(wav->data(), "RIFF", 4u) == 0 && std::memcmp(wav->data() + 8u, "WAVEfmt ", 8u) == 0);
        CHECK((*wav)[20] == 1 && (*wav)[21] == 0 && (*wav)[22] == 1 && (*wav)[23] == 0);
        CHECK((*wav)[24] == 0x80 && (*wav)[25] == 0xBB && (*wav)[26] == 0 && (*wav)[27] == 0);
        CHECK((*wav)[34] == 16 && (*wav)[35] == 0);
        CHECK(std::memcmp(wav->data() + 36u, "data", 4u) == 0);

        // The tone that went in: about 0.4 of full scale (0.283 RMS) at 440 Hz.
        const std::vector<std::int16_t> tone = wav_samples(*wav);
        const double level = rms_of(tone) / 32767.0;
        CHECK(level > 0.24 && level < 0.32);
        unsigned crossings = 0;
        for (std::size_t i = 2400u; i < 9600u; ++i)
            crossings += (tone[i - 1u] < 0 && tone[i] >= 0) ? 1u : 0u;
        CHECK(crossings >= 63u && crossings <= 69u); // 0.15 s of 440 Hz is 66 cycles

        // The header's output gain is applied, once: -6.02 dB halves the level.
        std::vector<std::uint8_t> quieter(std::begin(opus_tone_fixture), std::end(opus_tone_fixture));
        quieter[44] = 0xFBu; // -1541 in Q7.8, at bytes 16..17 of the OpusHead packet
        quieter[45] = 0xF9u;
        const std::uint32_t crc = vise::luau::ogg_page_crc(std::span<const std::uint8_t>(quieter.data(), 47u));
        for (std::size_t i = 0; i < 4u; ++i)
            quieter[22u + i] = static_cast<std::uint8_t>(crc >> (8u * i));
        const auto quiet_wav = decode_ogg_opus_to_wav(quieter);
        CHECK(quiet_wav.has_value());
        const double quiet_level = rms_of(wav_samples(*quiet_wav)) / 32767.0;
        CHECK(quiet_level > level * 0.45 && quiet_level < level * 0.55);

        // Empty frames decode to silence of the stated length.
        const auto silence = decode_ogg_opus_to_wav(good);
        CHECK(silence.has_value());
        const std::vector<std::int16_t> silent = wav_samples(*silence);
        CHECK(silent.size() == 9500u - 312u);
        CHECK(std::all_of(silent.begin(), silent.end(), [](std::int16_t s) { return s >= -1 && s <= 1; }));

        // A file the reader refuses gives no sound.
        std::vector<std::uint8_t> damaged = good;
        damaged.back() ^= 0x01u;
        CHECK(!decode_ogg_opus_to_wav(damaged));
    }

    // Part 5: from a script. A sound that cannot be read is false, never an error; a good one is
    // false only where there is no decoder or no sound device (the log line says which it was).
    {
        TempDir dir("audio-opus");
        CHECK(!dir.path.empty());
        CHECK(dir.write("bad.opus", "not an Ogg Opus file"));
        CHECK(dir.write("quiet.opus",
                        std::string_view(reinterpret_cast<const char*>(good.data()), good.size())));
        CHECK(dir.write("a.luau", R"(
            assert(vise.audio.play("missing.opus") == false)
            assert(vise.audio.play("bad.opus") == false)
            assert(vise.audio.play("a.luau") == false)
            local played = vise.audio.play("quiet.opus")
            assert(type(played) == "boolean")
            vise.log("quiet.opus played: " .. tostring(played))
        )"));

        Host host;
        CHECK(host.start());
        CHECK(host.watch(dir.path) == VISE_OK);
        CHECK(host.core.dispatch(0.0) == VISE_OK);
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.logs.reload_failures == 0 && host.logs.tick_failures == 0);
        CHECK(host.logs.infos.size() == 1u);
        if (!vise::luau::opus_decoder_available())
            CHECK(has_info(host.logs, "quiet.opus played: false"));
    }

    return true;
}

// vise.audio.play_at and its friends from a script: bad arguments are errors,
// a sound that cannot be read is nil, ids nobody was given are false, and a
// good sound, where there is a sound device, plays, moves and stops.
bool audio_spatial_tests()
{
    TempDir dir("audio-spatial");
    CHECK(!dir.path.empty());
    // One second of 48 kHz 16-bit mono silence.
    std::string wav = "RIFF";
    const auto put32 = [&wav](std::uint32_t v) {
        for (int i = 0; i < 4; ++i)
            wav.push_back(static_cast<char>((v >> (8 * i)) & 0xFFu));
    };
    const auto put16 = [&wav](std::uint16_t v) {
        wav.push_back(static_cast<char>(v & 0xFFu));
        wav.push_back(static_cast<char>(v >> 8));
    };
    put32(36u + 96000u);
    wav += "WAVEfmt ";
    put32(16u);
    put16(1u);
    put16(1u);
    put32(48000u);
    put32(96000u);
    put16(2u);
    put16(16u);
    wav += "data";
    put32(96000u);
    wav.append(96000u, '\0');
    CHECK(dir.write("quiet.wav", wav));
    CHECK(dir.write("bad.wav", "RIFF but not a wave"));
    CHECK(dir.write("bad.opus", "not an Ogg Opus file"));
    CHECK(dir.write("a.luau", R"(
        local function fails(f, ...)
            local ok = pcall(f, ...)
            return not ok
        end
        assert(fails(vise.audio.play_at, "quiet.wav", 0 / 0, 0, 0))
        assert(fails(vise.audio.play_at, "quiet.wav", 1, 2))
        assert(fails(vise.audio.play_at, "", 1, 2, 3))
        assert(fails(vise.audio.play_at, "quiet.wav", 1, 2, 3, { near = 0 }))
        assert(fails(vise.audio.play_at, "quiet.wav", 1, 2, 3, { near = 5, far = 5 }))
        assert(fails(vise.audio.play_at, "quiet.wav", 1, 2, 3, { volume = -1 }))
        assert(fails(vise.audio.play_at, "quiet.wav", 1, 2, 3, { volume = 5 }))
        assert(fails(vise.audio.play_at, "quiet.wav", 1, 2, 3, { volume = "loud" }))
        assert(fails(vise.audio.play_at, "quiet.wav", 1, 2, 3, 7))
        assert(fails(vise.audio.listener, 1, 2, 3))
        assert(fails(vise.audio.listener, 1, 2, 3, math.huge))
        assert(fails(vise.audio.move, "a", 1, 2, 3))
        assert(fails(vise.audio.move, 1, 1, 2, math.huge))
        assert(fails(vise.audio.stop))

        assert(vise.audio.play_at("missing.wav", 1, 2, 3) == nil)
        assert(vise.audio.play_at("bad.wav", 1, 2, 3) == nil)
        assert(vise.audio.play_at("bad.opus", 1, 2, 3) == nil)
        assert(vise.audio.play_at("a.luau", 1, 2, 3) == nil)
        assert(vise.audio.play_at("../quiet.wav", 1, 2, 3) == nil)
        assert(vise.audio.move(12345, 1, 2, 3) == false)
        assert(vise.audio.stop(0) == false)
        assert(vise.audio.playing(1.5) == false)
        vise.audio.listener(0, 0, 0, math.pi / 2)

        local id = vise.audio.play_at("quiet.wav", 3, 4, 0, { near = 1, far = 30, volume = 0.5 })
        vise.log("quiet.wav id: " .. (if id == nil then "none" else "a number"))
        if id ~= nil then
            assert(type(id) == "number" and id >= 1 and id % 1 == 0)
            assert(vise.audio.playing(id))
            assert(vise.audio.move(id, 5, 5, 0))
            vise.audio.listener(1, 1, 0, 0)
            assert(vise.audio.stop(id))
            assert(not vise.audio.playing(id))
            assert(vise.audio.stop(id) == false)
            assert(vise.audio.move(id, 1, 1, 1) == false)
            local other = vise.audio.play_at("quiet.wav", 0, 0, 0)
            assert(other ~= nil and other ~= id)
        end
    )"));

    Host host;
    CHECK(host.start());
    CHECK(host.watch(dir.path) == VISE_OK);
    CHECK(host.core.dispatch(0.0) == VISE_OK);
    CHECK(host.core.dispatch(0.25) == VISE_OK);
    CHECK(host.logs.reload_failures == 0 && host.logs.tick_failures == 0);
    CHECK(host.logs.infos.size() == 1u);
#if !defined(_WIN32)
    CHECK(has_info(host.logs, "quiet.wav id: none"));
#endif
    return true;
}

struct EngineAudioTitle {
    std::map<uint32_t, bool> loaded_banks;
    std::vector<uint32_t> register_calls;
    std::vector<uint32_t> unregister_calls;
    float rpm = 3500.0f;
    float throttle = 0.8f;
    float x = 12.0f;
    float y = 34.0f;
    float z = 5.0f;
    int rpm_calls = 0;
    int throttle_calls = 0;
    int coord_calls = 0;
};

vise_status_t mock_audio_bank_register(void* ud, vise::core::NativeCallContext& ctx) noexcept
{
    auto& title = *static_cast<EngineAudioTitle*>(ud);
    const uint32_t hash = static_cast<uint32_t>(ctx.arg_u64(0));
    title.register_calls.push_back(hash);
    title.loaded_banks[hash] = true;
    ctx.set_return_u64(1u, 0u);
    return VISE_OK;
}

vise_status_t mock_audio_bank_loaded(void* ud, vise::core::NativeCallContext& ctx) noexcept
{
    auto& title = *static_cast<EngineAudioTitle*>(ud);
    const uint32_t hash = static_cast<uint32_t>(ctx.arg_u64(0));
    const auto it = title.loaded_banks.find(hash);
    ctx.set_return_u64((it != title.loaded_banks.end() && it->second) ? 1u : 0u, 0u);
    return VISE_OK;
}

vise_status_t mock_audio_bank_unregister(void* ud, vise::core::NativeCallContext& ctx) noexcept
{
    auto& title = *static_cast<EngineAudioTitle*>(ud);
    const uint32_t hash = static_cast<uint32_t>(ctx.arg_u64(0));
    title.unregister_calls.push_back(hash);
    title.loaded_banks.erase(hash);
    return VISE_OK;
}

vise_status_t mock_engine_rpm(void* ud, vise::core::NativeCallContext& ctx) noexcept
{
    auto& title = *static_cast<EngineAudioTitle*>(ud);
    ++title.rpm_calls;
    ctx.set_return_f32(title.rpm, 0u);
    return VISE_OK;
}

vise_status_t mock_engine_throttle(void* ud, vise::core::NativeCallContext& ctx) noexcept
{
    auto& title = *static_cast<EngineAudioTitle*>(ud);
    ++title.throttle_calls;
    ctx.set_return_f32(title.throttle, 0u);
    return VISE_OK;
}

vise_status_t mock_engine_coords(void* ud, vise::core::NativeCallContext& ctx) noexcept
{
    auto& title = *static_cast<EngineAudioTitle*>(ud);
    ++title.coord_calls;
    const uint32_t bx = std::bit_cast<uint32_t>(title.x);
    const uint32_t by = std::bit_cast<uint32_t>(title.y);
    const uint32_t bz = std::bit_cast<uint32_t>(title.z);
    ctx.set_return_u64(static_cast<uint64_t>(bx) | (static_cast<uint64_t>(by) << 32u), 0u);
    ctx.set_return_u64(static_cast<uint64_t>(bz), 1u);
    return VISE_OK;
}

bool audio_engine_tests()
{
    TempDir dir("audio-engine");
    CHECK(!dir.path.empty());

    // Copy real scripts/lib/audio.luau and scripts/lib/vise_helpers.luau into temp scripts/lib/.
    const std::filesystem::path repo_lib =
        std::filesystem::path(luau_examples_dir).parent_path() / "lib";
    {
        std::error_code ec;
        std::filesystem::create_directories(dir.path / "lib", ec);
        CHECK(!ec);
        std::filesystem::copy_file(repo_lib / "audio.luau", dir.path / "lib" / "audio.luau",
                                   std::filesystem::copy_options::overwrite_existing, ec);
        CHECK(!ec);
        std::filesystem::copy_file(repo_lib / "vise_helpers.luau", dir.path / "lib" / "vise_helpers.luau",
                                   std::filesystem::copy_options::overwrite_existing, ec);
        CHECK(!ec);
    }

    // Minimal valid 48 kHz 16-bit mono WAV loops.
    std::string wav = "RIFF";
    const auto put32 = [&wav](std::uint32_t v) {
        for (int i = 0; i < 4; ++i)
            wav.push_back(static_cast<char>((v >> (8 * i)) & 0xFFu));
    };
    const auto put16 = [&wav](std::uint16_t v) {
        wav.push_back(static_cast<char>(v & 0xFFu));
        wav.push_back(static_cast<char>(v >> 8));
    };
    put32(36u + 9600u);
    wav += "WAVEfmt ";
    put32(16u);
    put16(1u);
    put16(1u);
    put32(48000u);
    put32(96000u);
    put16(2u);
    put16(16u);
    wav += "data";
    put32(9600u);
    wav.append(9600u, '\0');
    CHECK(dir.write("idle.wav", wav));
    CHECK(dir.write("mid.wav", wav));
    CHECK(dir.write("high.wav", wav));

    CHECK(dir.write("engine_test.luau", R"(
        local Audio = require("audio")
        local function fails(f, ...)
            local ok = pcall(f, ...)
            return not ok
        end
        local function make_handle(lo_byte)
            return string.char(lo_byte, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0)
        end

        -- Bank API validation and off-tick guard.
        assert(fails(vise.audio.bank_register, ""))
        assert(fails(vise.audio.bank_register, 0))
        assert(fails(vise.audio.bank_loaded, true))
        assert(vise.audio.bank_register("off_tick_bank") == false)
        assert(vise.audio.bank_loaded("off_tick_bank") == false)

        -- engine_bind validation.
        assert(fails(vise.audio.engine_bind, 0, { loops = { { path = "idle.wav", rpm = 800 } } }))
        assert(fails(vise.audio.engine_bind, "short", { loops = { { path = "idle.wav", rpm = 800 } } }))
        assert(fails(vise.audio.engine_bind, 1, {}))
        assert(fails(vise.audio.engine_bind, 1, { loops = {} }))
        assert(fails(vise.audio.engine_bind, 1, {
            loops = {
                { path = "idle.wav", rpm = 3000 },
                { path = "mid.wav", rpm = 1000 },
            },
        }))
        assert(fails(vise.audio.engine_bind, 1, {
            loops = { { path = "idle.wav", rpm = 800 } },
            volume = 5,
        }))
        assert(fails(vise.audio.engine_bind, 1, {
            loops = { { path = "idle.wav", rpm = 800 } },
            ref_rpm = -10,
        }))
        assert(vise.audio.engine_bind(1, { loops = { { path = "missing.wav", rpm = 800 } } }) == nil)
        assert(vise.audio.engine_unbind(9999) == false)

        -- Offline test for scripts/lib/audio.luau model auto-watcher using Audio.hooks.
        local fake_binds = {}
        local next_fake_id = 10
        local fake_veh = make_handle(77)
        local fake_model = "0x4892BE1F9E76DE37" -- banshee
        Audio.hooks.audio = {
            engine_bind = function(veh, opts)
                next_fake_id += 1
                fake_binds[next_fake_id] = { veh = veh, opts = opts }
                return next_fake_id
            end,
            engine_unbind = function(id)
                local had = fake_binds[id] ~= nil
                fake_binds[id] = nil
                return had
            end,
            listener = function() end,
        }
        Audio.hooks.native = {
            available = function() return true end,
            handle_valid = function(h) return type(h) == "string" and #h == 16 end,
            call = function(name)
                if name == "PLAYER::PLAYER_PED_ID" then return make_handle(1) end
                if name == "PED::GET_VEHICLE_PED_IS_USING" then return fake_veh end
                if name == "ENTITY::DOES_ENTITY_EXIST" then return fake_veh ~= nil end
                if name == "ENTITY::GET_ENTITY_MODEL" then return fake_model end
                if name == "ENTITY::GET_ENTITY_COORDS" then return 1, 2, 3 end
                if name == "ENTITY::GET_ENTITY_HEADING" then return 0 end
                return nil
            end,
        }
        assert(Audio.register_model_engine("banshee", {
            loops = {
                { path = "idle.wav", rpm = 800 },
                { path = "mid.wav", rpm = 3500 },
            },
        }))
        assert(Audio.tick_player_engine() == true)
        local active_id = Audio.active_player_bind()
        assert(active_id ~= nil and fake_binds[active_id] ~= nil)
        -- Exiting vehicle unbinds automatically.
        fake_veh = nil
        assert(Audio.tick_player_engine() == false)
        assert(Audio.active_player_bind() == nil)
        assert(fake_binds[active_id] == nil)
        Audio.hooks.audio = nil
        Audio.hooks.native = nil

        local tick_count = 0
        local live_bind_id = nil
        vise.on_tick(function()
            tick_count += 1
            if tick_count == 1 then
                assert(Audio.bank_wait("adder_engine", 500) == true)
                assert(vise.audio.bank_loaded("adder_engine") == true)
                -- Leave bank registered via raw vise.audio to verify C++ auto-unregister on unload.
                assert(vise.audio.bank_register("unload_cleanup_bank") == true)
                assert(Audio.bank_unregister("adder_engine") == true)
                assert(vise.audio.bank_loaded("adder_engine") == false)

                local veh_handle = make_handle(99)
                live_bind_id = Audio.engine_bind(veh_handle, {
                    loops = {
                        { path = "idle.wav", rpm = 800 },
                        { path = "mid.wav", rpm = 3500 },
                        { path = "high.wav", rpm = 7000 },
                    },
                    throttle_control = "INPUT_VEH_ACCELERATE",
                    volume = 0.0,
                })
                vise.log("engine_bind_tick1:" .. (if live_bind_id ~= nil then "bound" else "no_device"))
            elseif tick_count == 3 and live_bind_id ~= nil then
                assert(Audio.engine_unbind(live_bind_id) == true)
                assert(Audio.engine_unbind(live_bind_id) == false)
                live_bind_id = nil
            end
        end)
    )"));

    EngineAudioTitle title{};
    vise::core::NativeRegistry reg;
    CHECK(reg.register_native(0x214EBCB20C3E758FULL, mock_audio_bank_register, &title,
                              "AUDIO::_REGISTER_SCRIPT_AUDIO_BANK") == VISE_OK);
    CHECK(reg.register_native(0x49243ABE3D72C715ULL, mock_audio_bank_loaded, &title,
                              "AUDIO::_IS_SCRIPT_AUDIO_BANK_LOADED") == VISE_OK);
    CHECK(reg.register_native(0xFE4F0E7CBEA7E1B1ULL, mock_audio_bank_unregister, &title,
                              "AUDIO::_UNREGISTER_SCRIPT_AUDIO_BANK") == VISE_OK);
    CHECK(reg.register_native(0xC69FD0AC27EBDCDCULL, mock_engine_rpm, &title,
                              "VEHICLE::GET_VEHICLE_ENVEFF_SCALE") == VISE_OK);
    CHECK(reg.register_native(0xACD84A9C13C36472ULL, mock_engine_throttle, &title,
                              "PAD::GET_CONTROL_NORMAL") == VISE_OK);
    CHECK(reg.register_native(0x6C660BB25792A0F9ULL, mock_engine_coords, &title,
                              "ENTITY::GET_ENTITY_COORDS") == VISE_OK);

    Host host;
    host.core.set_native_registry(&reg);
    CHECK(host.start());
    CHECK(host.watch(dir.path) == VISE_OK);
    CHECK(host.core.dispatch(0.0) == VISE_OK);
    CHECK(host.core.dispatch(0.25) == VISE_OK);
    CHECK(host.core.dispatch(0.016) == VISE_OK);
    CHECK(host.core.dispatch(0.016) == VISE_OK);
    CHECK(host.logs.reload_failures == 0 && host.logs.tick_failures == 0);
    CHECK(title.register_calls.size() == 2u);
    CHECK(title.unregister_calls.size() == 1u);

    // If a sound device was present and the engine bound, tick 1 and tick 2 queried RPM/throttle/coords.
    if (has_info(host.logs, "engine_bind_tick1:bound")) {
        CHECK(title.rpm_calls >= 2);
        CHECK(title.throttle_calls >= 2);
        CHECK(title.coord_calls >= 2);
    }

    // Removing the script triggers unload cleanup after two watcher polls and auto-unregisters unload_cleanup_bank.
    std::error_code rm_ec;
    std::filesystem::remove(dir.path / "engine_test.luau", rm_ec);
    CHECK(!rm_ec);
    CHECK(host.core.dispatch(0.25) == VISE_OK);
    CHECK(host.core.dispatch(0.25) == VISE_OK);
    CHECK(title.unregister_calls.size() == 2u);
    CHECK(title.loaded_banks.empty());
    host.plugin.stop();
    host.core.set_native_registry(nullptr);
    return true;
}

// scripts/lib/game_ui.luau's map points against fake blip natives that, as
// the title does, answer MAP::DOES_BLIP_EXIST and MAP::REMOVE_BLIP only for
// blips the calling script made, while MAP::GET_BLIP_COORDS answers for any
// script: a point's blip made under one script stays the only one while ticks
// run under another, a blip the title removed comes back, and a point removed
// under another script loses its blip on a tick of the script that made it.
struct MapPointsTitle {
    int32_t next_blip = 100;
    uint32_t script = 1u;
    std::map<int32_t, uint32_t> live;
    int adds = 0;
    bool waypoint_active = false;
    float wx = 0.0f;
    float wy = 0.0f;
    float wz = 0.0f;
    std::vector<int32_t> waypoint_arg_counts;
    std::vector<int32_t> waypoint_flags_seen;
    std::vector<int32_t> route_arg_counts;
    std::vector<int32_t> route_kinds;
    int32_t route_blip = 0;
    std::vector<int32_t> route_blips;
    int waypoint_clears = 0;
};

vise_status_t map_points_add(void* ud, vise::core::NativeCallContext& ctx) noexcept
{
    auto& title = *static_cast<MapPointsTitle*>(ud);
    ++title.adds;
    const int32_t id = ++title.next_blip;
    title.live[id] = title.script;
    ctx.set_return_i32(id, 0u);
    return VISE_OK;
}

vise_status_t map_points_remove(void* ud, vise::core::NativeCallContext& ctx) noexcept
{
    auto& title = *static_cast<MapPointsTitle*>(ud);
    auto* const id = reinterpret_cast<int32_t*>(static_cast<std::uintptr_t>(ctx.arg_u64(0)));
    const auto it = title.live.find(*id);
    if (it != title.live.end() && it->second == title.script) {
        title.live.erase(it);
        *id = 0;
    }
    return VISE_OK;
}

vise_status_t map_points_exists(void* ud, vise::core::NativeCallContext& ctx) noexcept
{
    const auto& title = *static_cast<MapPointsTitle*>(ud);
    const auto it = title.live.find(ctx.arg_i32(0));
    ctx.set_return_u64(it != title.live.end() && it->second == title.script ? 1u : 0u, 0u);
    return VISE_OK;
}

vise_status_t map_points_coords(void* ud, vise::core::NativeCallContext& ctx) noexcept
{
    const auto& title = *static_cast<MapPointsTitle*>(ud);
    const bool live = title.live.count(ctx.arg_i32(0)) != 0u;
    const auto bits = [](float value) {
        return static_cast<uint64_t>(std::bit_cast<uint32_t>(value));
    };
    ctx.set_return_u64(live ? bits(7.0f) | (bits(8.0f) << 32u) : 0u, 0u);
    ctx.set_return_u64(live ? bits(9.0f) : 0u, 1u);
    return VISE_OK;
}

vise_status_t map_points_true(void*, vise::core::NativeCallContext& ctx) noexcept
{
    ctx.set_return_u64(1u, 0u);
    return VISE_OK;
}

vise_status_t map_points_waypoint_active(void* ud, vise::core::NativeCallContext& ctx) noexcept
{
    const auto& title = *static_cast<MapPointsTitle*>(ud);
    ctx.set_return_u64(title.waypoint_active ? 1u : 0u, 0u);
    return VISE_OK;
}

vise_status_t map_points_waypoint_coords(void* ud, vise::core::NativeCallContext& ctx) noexcept
{
    const auto& title = *static_cast<MapPointsTitle*>(ud);
    const auto bits = [](float value) {
        return static_cast<uint64_t>(std::bit_cast<uint32_t>(value));
    };
    if (!title.waypoint_active) {
        ctx.set_return_u64(0u, 0u);
        ctx.set_return_u64(0u, 1u);
        return VISE_OK;
    }
    ctx.set_return_u64(bits(title.wx) | (bits(title.wy) << 32u), 0u);
    ctx.set_return_u64(bits(title.wz), 1u);
    return VISE_OK;
}

vise_status_t map_points_set_waypoint(void* ud, vise::core::NativeCallContext& ctx) noexcept
{
    auto& title = *static_cast<MapPointsTitle*>(ud);
    title.waypoint_arg_counts.push_back(static_cast<int32_t>(ctx.arg_count));
    title.waypoint_flags_seen.push_back(ctx.arg_i32(3));
    title.waypoint_active = true;
    title.wx = ctx.arg_f32(0);
    title.wy = ctx.arg_f32(1);
    title.wz = ctx.arg_f32(2);
    title.route_blip = 0;
    return VISE_OK;
}

vise_status_t map_points_route_to_blip(void* ud, vise::core::NativeCallContext& ctx) noexcept
{
    auto& title = *static_cast<MapPointsTitle*>(ud);
    title.route_arg_counts.push_back(static_cast<int32_t>(ctx.arg_count));
    title.route_kinds.push_back(ctx.arg_i32(0));
    title.route_blip = ctx.arg_i32(1);
    title.route_blips.push_back(title.route_blip);
    title.waypoint_active = true;
    title.wx = 7.0f;
    title.wy = 8.0f;
    title.wz = 9.0f;
    return VISE_OK;
}

vise_status_t map_points_waypoint_off(void* ud, vise::core::NativeCallContext&) noexcept
{
    auto& title = *static_cast<MapPointsTitle*>(ud);
    title.waypoint_active = false;
    title.wx = 0.0f;
    title.wy = 0.0f;
    title.wz = 0.0f;
    title.route_blip = 0;
    ++title.waypoint_clears;
    return VISE_OK;
}

bool game_ui_map_points_tests()
{
    const auto lib = std::filesystem::path(luau_examples_dir).parent_path() / "lib";
    TempDir dir("game-ui-map-points");
    CHECK(!dir.path.empty());
    std::error_code ec;
    CHECK(std::filesystem::create_directories(dir.path / "lib", ec) && !ec);
    for (const char* name : {"game_ui", "game_ui_native", "prompt_helpers", "list_menu_helpers"}) {
        std::string source;
        CHECK(read_file_text(lib / (std::string(name) + ".luau"), source));
        CHECK(dir.write(("lib/" + std::string(name) + ".luau").c_str(), source));
    }

    MapPointsTitle title{};
    vise::core::NativeRegistry registry;
    CHECK(registry.register_native(0x09692FFDAAB262ACULL, map_points_add, &title,
                                   "MAP::BLIP_ADD_FOR_COORDS") == VISE_OK);
    CHECK(registry.register_native(0xB8555AB50D3C3625ULL, map_points_remove, &title,
                                   "MAP::REMOVE_BLIP") == VISE_OK);
    CHECK(registry.register_native(0xBF7F4C4E327D05E8ULL, map_points_exists, &title,
                                   "MAP::DOES_BLIP_EXIST") == VISE_OK);
    CHECK(registry.register_native(0x684259FCDFE3CE68ULL, map_points_coords, &title,
                                   "MAP::GET_BLIP_COORDS") == VISE_OK);
    CHECK(registry.register_native(0xB8122E322D15FD34ULL, map_points_true, &title,
                                   "MAP::_BLIP_OVERRIDE_COLOUR") == VISE_OK);
    CHECK(registry.register_native(0x3954A11BDFD4E440ULL, map_points_waypoint_active, &title,
                                   "MAP::IS_WAYPOINT_ACTIVE") == VISE_OK);
    CHECK(registry.register_native(0x3C0878C4D64CF2F8ULL, map_points_waypoint_coords, &title,
                                   "MAP::_GET_WAYPOINT_COORDS") == VISE_OK);
    CHECK(registry.register_native(0x43D5F41AED047FF0ULL, map_points_set_waypoint, &title,
                                   "HUD::_SET_NEW_WAYPOINT_AT_COORD") == VISE_OK);
    CHECK(registry.register_native(0x0CC0B6F6B3F609C7ULL, map_points_route_to_blip, &title,
                                   "MAP::_PLAYER_ADD_ROUTE_TO_BLIP") == VISE_OK);
    CHECK(registry.register_native(0xFDF2CBC60573BE17ULL, map_points_waypoint_off, &title,
                                   "MAP::SET_WAYPOINT_OFF") == VISE_OK);

    CHECK(dir.write("points.luau", R"(
        local GameUI = require("game_ui")
        local point: number? = nil
        local ticks = 0
        vise.on_tick(function()
            GameUI.update()
            ticks += 1
            if point == nil then
                point = GameUI.map.poi("Lookout", { 7, 8, 9 }, "custom", { persist = false })
                vise.log("POINT " .. tostring(point))
            elseif ticks == 120 then
                vise.log("REMOVED " .. tostring(GameUI.map.remove_poi(point)))
            end
        end)
    )"));

    Host host;
    host.core.set_native_registry(&registry);
    CHECK(host.start());
    CHECK(host.watch(dir.path) == VISE_OK);
    const auto ticks = [&host](int count) {
        for (int i = 0; i < count; ++i) {
            if (host.core.dispatch(0.25) != VISE_OK)
                return false;
        }
        return true;
    };
    CHECK(ticks(4));
    CHECK(has_info(host.logs, "POINT 1"));
    CHECK(title.adds == 1 && title.live.size() == 1u);

    // Ticks under another script: the blip is still there, so no other is made.
    title.script = 2u;
    CHECK(ticks(70));
    CHECK(host.logs.reload_failures == 0 && host.logs.tick_failures == 0);
    CHECK(title.adds == 1);
    CHECK(title.live.size() == 1u);

    // The title removed it: the point gets a blip again.
    title.live.clear();
    CHECK(ticks(40));
    CHECK(title.adds == 2 && title.live.size() == 1u);

    // The point is removed on a tick under the script that did not make its
    // blip: the blip goes on the next tick under the one that did.
    title.script = 1u;
    CHECK(ticks(40));
    CHECK(has_info(host.logs, "REMOVED true"));
    CHECK(title.live.size() == 1u);
    title.script = 2u;
    CHECK(ticks(1));
    CHECK(title.live.empty());
    CHECK(ticks(40));
    CHECK(title.adds == 2 && title.live.empty());
    CHECK(host.logs.reload_failures == 0 && host.logs.tick_failures == 0);

    // Closing a map must survive the periodic blip repair pass. New points
    // are still live, and saving one keeps previously closed persistent rows.
    CHECK(dir.write("points.luau", R"(
        local UI = require("game_ui")
        local first = true
        vise.on_tick(function()
            if first then
                first = false
                assert(UI.map.poi("Saved", {7, 8, 9}, "custom"))
                assert(UI.map.poi("Temp", {7, 8, 9}, "custom", {persist = false}))
                UI.close_all()
                assert(UI.map.poi("New", {7, 8, 9}, "custom"))
                local rows = vise.storage.get("gameui_map_pois")
                assert(#rows == 2 and rows[1].name == "Saved" and rows[2].name == "New")
            end
            UI.update()
        end)
    )"));
    CHECK(ticks(65));
    CHECK(host.logs.tick_failures == 0 && host.logs.reload_failures == 0);
    CHECK(title.adds == 5 && title.live.size() == 1u);
    CHECK(dir.write("points.luau", R"(
        local UI = require("game_ui")
        vise.on_tick(function()
            UI.update()
            if #UI.map.list_pois() == 2 then
                assert(UI.map.clear())
                vise.log("cleared restored points")
            end
        end)
    )"));
    CHECK(ticks(4));
    CHECK(has_info(host.logs, "cleared restored points"));
    CHECK(title.adds == 7 && title.live.empty());
    CHECK(host.logs.tick_failures == 0 && host.logs.reload_failures == 0);

    // Every labelled point costs seven JSON nodes. A full list must survive
    // both the per-value storage limit and a fresh VM reading the file.
    CHECK(dir.write("points.luau", R"(
        local UI = require("game_ui")
        local count = 0
        vise.on_tick(function()
            if count == 128 then return end
            count += 1
            local id, err = UI.map.poi("Point " .. count, {7, 8, 9}, "custom", {label = 123})
            assert(id == count and err == nil, tostring(err))
            if count == 128 then
                local rows = vise.storage.get("gameui_map_pois")
                assert(#rows == 128 and rows[128].label == 123)
                vise.log("full map saved")
            end
        end)
    )"));
    CHECK(ticks(130));
    CHECK(host.logs.tick_failures == 0 && has_info(host.logs, "full map saved"));
    CHECK(dir.write("points.luau", R"(
        local rows = require("game_ui").map.list_pois()
        assert(#rows == 128 and rows[128].name == "Point 128")
        vise.log("full map loaded")
    )"));
    CHECK(ticks(2));
    CHECK(host.logs.reload_failures == 0 && has_info(host.logs, "full map loaded"));
    CHECK(title.live.empty());

    // GameUI.map.destination: inactive get() returns nil, set_coords passes 4 cells
    // (unpacked f32 + flags 0, including {0, 0, 0}), set_blip forwards handles without
    // DOES_BLIP_EXIST, set_poi rejects a dropped blip until sync_pois repairs it and then
    // routes to the replacement handle, close_all does not clear an independent destination
    // while hiding saved POIs, and clear() turns the destination off.
    CHECK(dir.write("points.luau", R"(
        local UI = require("game_ui")
        local dest = UI.map.destination
        local stage = 0
        local poi_id: number? = nil
        local repaired = false
        vise.on_tick(function()
            stage += 1
            if stage == 1 then
                assert(UI.map.clear())
                assert(dest.is_active() == false and dest.get() == nil)

                local ok, err = dest.set_coords({ x = 0/0, y = 1, z = 2 })
                assert(not ok and err)
                ok, err = dest.set_blip(0)
                assert(not ok and err)
                ok, err = dest.set_blip(-5)
                assert(not ok and err)
                ok, err = dest.set_poi(999)
                assert(not ok and err)

                assert(dest.set_coords({ x = 12.5, y = -34.25, z = 5.5 }))
                assert(dest.is_active() == true)
                local got = dest.get()
                assert(got ~= nil and got.x == 12.5 and got.y == -34.25 and got.z == 5.5)

                -- Origin {0, 0, 0} while active must not collapse to nil.
                assert(dest.set_coords({ 0, 0, 0 }))
                got = dest.get()
                assert(got ~= nil and got.x == 0 and got.y == 0 and got.z == 0)

                -- Forward an unowned handle without calling owner-scoped DOES_BLIP_EXIST.
                assert(dest.set_blip(0x00000C01))

                poi_id = assert(UI.map.poi("RouteTarget", { 7, 8, 9 }, "custom", { persist = false }))
                assert(dest.set_poi(poi_id :: number))
                got = dest.get()
                assert(got ~= nil and got.x == 7 and got.y == 8 and got.z == 9)
                vise.log("dest stage 1")
                return
            end
            if stage == 2 then
                -- Blip was dropped by the title before sync_pois ran: reject stale handle.
                local ok, err = dest.set_poi(poi_id :: number)
                assert(not ok and err == "POI has no active blip", tostring(err))
                vise.log("dest stale rejected")
                return
            end
            UI.update()
            if not repaired then
                local ok = dest.set_poi(poi_id :: number)
                if ok then
                    repaired = true
                    local saved_id, warn = UI.map.poi("SavedTarget", { 7, 8, 9 }, "custom")
                    assert(saved_id ~= nil and warn == nil, tostring(warn))
                    -- Independent coordinate destination is left alone by close_all.
                    assert(dest.set_coords({ x = 50, y = 60, z = 70 }))
                    UI.close_all()
                    assert(dest.is_active() == true)
                    local ok2, err2 = dest.set_poi(saved_id :: number)
                    assert(not ok2 and err2 == "POI has no active blip")
                    assert(dest.clear())
                    assert(dest.is_active() == false and dest.get() == nil)
                    vise.log("destination ok")
                end
            end
        end)
    )"));
    CHECK(ticks(2));
    CHECK(host.logs.tick_failures == 0 && host.logs.reload_failures == 0);
    CHECK(has_info(host.logs, "dest stage 1"));
    const int32_t first_poi_blip = title.next_blip;
    title.live.clear();
    CHECK(ticks(1));
    CHECK(host.logs.tick_failures == 0 && has_info(host.logs, "dest stale rejected"));
    CHECK(ticks(35));
    CHECK(host.logs.tick_failures == 0 && host.logs.reload_failures == 0);
    CHECK(has_info(host.logs, "destination ok"));
    const int32_t repaired_poi_blip = title.next_blip - 1;
    CHECK(repaired_poi_blip != first_poi_blip);
    CHECK(title.waypoint_arg_counts == std::vector<int32_t>({4, 4, 4}));
    CHECK(title.waypoint_flags_seen == std::vector<int32_t>({0, 0, 0}));
    CHECK(title.route_arg_counts == std::vector<int32_t>({2, 2, 2}));
    CHECK(title.route_kinds == std::vector<int32_t>({0, 0, 0}));
    CHECK(title.route_blips ==
          std::vector<int32_t>({0x00000C01, first_poi_blip, repaired_poi_blip}));
    CHECK(title.waypoint_clears == 1 && !title.waypoint_active && title.route_blip == 0);

    // A read-only store returns false without throwing. A point can still be
    // displayed, but the caller must know it was not saved.
    CHECK(std::filesystem::remove(dir.path / "points.luau"));
    CHECK(ticks(2));
    CHECK(dir.write(".data/points.json", "{broken"));
    CHECK(dir.write("points.luau", R"(
        local UI = require("game_ui")
        vise.on_tick(function()
            local id, warning = UI.map.poi("Unsaved", {7, 8, 9}, "custom")
            assert(id and string.find(warning, "could not be saved", 1, true))
            local removed, err = UI.map.remove_poi(id)
            assert(not removed and err)
            local temp = assert(UI.map.poi("Temporary", {7, 8, 9}, "custom", {persist = false}))
            assert(UI.map.remove_poi(temp))
            vise.log("write failure reported")
        end)
    )"));
    CHECK(ticks(2));
    CHECK(host.logs.tick_failures == 0 && has_info(host.logs, "write failure reported"));
    CHECK(title.live.empty());
    std::string original;
    CHECK(read_file_text(dir.path / ".data/points.json", original) && original == "{broken");

    // Offline (no native registry): destination queries return false/nil and setters fail cleanly.
    host.plugin.stop();
    host.core.set_native_registry(nullptr);
    CHECK(dir.write("points.luau", R"(
        local UI = require("game_ui")
        local dest = UI.map.destination
        local ran = false
        vise.on_tick(function()
            if ran then return end
            ran = true
            assert(dest.is_active() == false and dest.get() == nil)
            local ok, err = dest.set_coords({ x = 1, y = 2, z = 3 })
            assert(not ok and err == "natives are not available here")
            ok, err = dest.set_blip(123)
            assert(not ok and err == "natives are not available here")
            ok, err = dest.clear()
            assert(not ok and err == "natives are not available here")
            vise.log("destination offline ok")
        end)
    )"));
    CHECK(host.start());
    CHECK(host.watch(dir.path) == VISE_OK);
    CHECK(ticks(2));
    CHECK(host.logs.tick_failures == 0 && host.logs.reload_failures == 0);
    CHECK(has_info(host.logs, "destination offline ok"));
    host.plugin.stop();
    return true;
}

// scripts/lib/ui_kit*.luau (the game-drawn UI kit) with its record backend:
// menus, rows, saving, submenus, dialogs, notices, styles and the sprite budget,
// driven by scripted input. The ui_kit examples must load and tick cleanly too.
bool ui_kit_tests()
{
    const auto examples_dir = std::filesystem::path(luau_examples_dir);
    const auto lib_src_dir = examples_dir.parent_path() / "lib";

    TempDir dir("ui-kit");
    CHECK(!dir.path.empty());
    std::error_code ec;
    CHECK(std::filesystem::create_directories(dir.path / "lib", ec) && !ec);

    std::size_t libs = 0;
    for (const auto& entry : std::filesystem::directory_iterator(lib_src_dir, ec)) {
        const auto name = entry.path().filename().string();
        if (name.rfind("ui_kit", 0) != 0 || entry.path().extension() != ".luau")
            continue;
        std::string src;
        CHECK(read_file_text(entry.path(), src));
        std::ofstream out(dir.path / "lib" / name, std::ios::binary | std::ios::trunc);
        out.write(src.data(), static_cast<std::streamsize>(src.size()));
        CHECK(!!out);
        ++libs;
    }
    CHECK(libs >= 8u);

    std::size_t examples = 0;
    for (const auto& entry : std::filesystem::directory_iterator(examples_dir, ec)) {
        const auto name = entry.path().filename().string();
        if (name.rfind("ui_kit_", 0) != 0 || entry.path().extension() != ".luau")
            continue;
        std::string src;
        CHECK(read_file_text(entry.path(), src));
        CHECK(src.size() < 64u * 1024u);
        CHECK(dir.write(name.c_str(), src));
        ++examples;
    }
    CHECK(examples >= 7u);
    // Load the examples and check script together under the default folder limit.

    // One step a tick: a tick has an execution budget, and drawing a menu is
    // most of one.
    // A named constant: CHECK prints its argument, which would make the whole
    // script one string literal, past MSVC's limit of 16,380 bytes a literal. The script
    // itself is two adjacent literals for the same reason.
    static const char* const ui_kit_script = R"(
        local UI = require("ui_kit")
        local Draw, Input = UI.draw, UI.input
        Draw.use("record")
        Draw.set_screen(1920, 1080)

        local plan = {}
        local function run(fn) table.insert(plan, { run = fn }) end
        local function idle() table.insert(plan, { held = {} }) end
        local function press(action)
            table.insert(plan, { held = { [action] = true } })
            idle()
        end

        local picked, toggled, level, mode = 0, nil, nil, nil
        local m, sub, again = nil, nil, nil
        local answer, index, name = nil, nil, nil
        local heard = {}

        run(function()
            -- Text measures grow with the text.
            local short, long = Draw.measure("Hello", 24), Draw.measure("Hello Hello", 24)
            assert(short > 0 and long > short)
            -- The game's faces: plain rows, condensed titles, heavy hints.
            local plain = Draw.measure("SETTINGS", 24, "plain")
            local cond = Draw.measure("SETTINGS", 24, "condensed")
            local heavy = Draw.measure("SETTINGS", 24, "heavy")
            assert(cond < plain * 0.95, "condensed " .. cond .. " vs plain " .. plain)
            assert(heavy < plain * 0.95, "heavy " .. heavy .. " vs plain " .. plain)
            assert(Draw.measure("SETTINGS", 24, true) == Draw.measure("SETTINGS", 24, "bold"))
            assert(Draw.measure("SETTINGS", 24) == plain)
            Draw.begin_frame()
            local before = #Draw.state.record
            Draw.text("AB", 0, 0, { size = 24, face = "condensed" })
            local a = Draw.state.record[before + 1]
            Draw.text("AB", 0, 0, { size = 24 })
            local b = Draw.state.record[before + 3]
            assert(a and b and (a[12] ~= b[12] or a[13] ~= b[13]), "condensed glyphs come from their own atlas rects")
            Draw.end_frame()
            -- Named images: atlas icons (stand-ins in the kit's own atlas), drawn buttons.
            local KitFont = require("ui_kit_font")
            assert(Draw.has_icon("lock") and Draw.has_icon("arrow_right") and Draw.has_icon("btn_a"))
            assert(not Draw.has_icon("no_such_icon"))
            Draw.begin_frame()
            before = #Draw.state.record
            assert(Draw.icon("lock", 10, 20, 32, 32))
            local p = Draw.state.record[before + 1]
            local r = KitFont.icons.lock
            assert(p and p[1] == "icon" and math.abs(p[12] - r[1] / KitFont.width) < 1e-6
                and math.abs(p[13] - r[2] / KitFont.height) < 1e-6, "lock comes from its atlas rect")
            before = #Draw.state.record
            assert(Draw.icon("btn_a", 0, 0, 26, 26))
            assert(#Draw.state.record - before >= 2, "a button is a disc and its letter")
            assert(not Draw.icon("no_such_icon", 0, 0, 10, 10))
            -- The game's button names (d-pad and stick directions) all draw; LB keeps
            -- its own shape: as wide as A, 0.6 as tall.
            assert(Draw.has_icon("btn_dpad_down") and Draw.has_icon("btn_rs_up") and Draw.has_icon("btn_l3"))
            assert(Draw.icon("btn_dpad_down", 0, 0, 30, 30), "a d-pad direction draws")
            local bw, bh = Draw.button_size("btn_lb", 30)
            assert(bw == 30 and bh > 17 and bh < 19.5, "LB is as wide as A and about 0.6 as tall")
            bw, bh = Draw.button_size("btn_a", 30)
            assert(bw == 30 and bh == 30, "A is round")
            Draw.end_frame()
        end)
        run(function()
            sub = UI.menu("Sub", { { "Inner", function() picked += 10 end } })
            m = UI.menu("Test", {
                { "Pick", function() picked += 1 end },
                UI.toggle("Flag", false, function(on) toggled = on end, { id = "flag" }),
                UI.slider("Level", { min = 0, max = 10, step = 2, value = 4, id = "level" }, function(v) level = v end),
                UI.choice("Mode", { "A", "B", "C" }, 1, function(text) mode = text end, { id = "mode" }),
                UI.submenu("More", sub),
                { "Off", function() picked += 100 end, disabled = true },
            }, { save = "kit_test" })
            assert(not UI.busy())
            m:open()
        end)
        idle()
        run(function()
            assert(UI.is_open(m) and UI.busy())
            local drawn = Draw.count()
            assert(drawn > 20 and drawn < 360, "menu pieces: " .. drawn)
        end)
        press("accept")
        run(function() assert(picked == 1) end)
        press("down")
        press("accept")
        run(function()
            assert(toggled == true and m:value("flag") == true)
            assert(vise.storage.get("ui_kit:kit_test:flag") == true)
        end)
        press("down")
        press("right")
        run(function() assert(level == 6 and m:value("level") == 6) end)
        press("down")
        press("left")
        run(function() assert(mode == "C", "choices wrap") end)
        press("down")
        press("accept")
        run(function() assert(UI.is_open(sub) and UI.is_open(m), "a menu counts as open while its submenu is") end)
        press("accept")
        run(function() assert(picked == 11) end)
        press("back")
        run(function() assert(UI.is_open(m) and not UI.is_open(sub)) end)
        press("down")
        press("accept")
        run(function() assert(picked == 11, "a disabled row does nothing") end)
        press("back")
        run(function()
            assert(not UI.is_open(m) and not UI.busy())
            -- Saved values come back in a new menu with the same save name.
            again = UI.menu("Again", {
                UI.toggle("Flag", false, nil, { id = "flag" }),
                UI.slider("Level", { min = 0, max = 10, step = 2, value = 0, id = "level" }),
                UI.choice("Mode", { "A", "B", "C" }, 1, nil, { id = "mode" }),
            }, { save = "kit_test" })
            assert(again:value("flag") == true and again:value("level") == 6 and again:value("mode") == "C")
        end)
        -- A choice index that is not a whole number is put right (rounded down, NaN counts as the
        -- first option), so the row always shows one of its options and presses stay whole.
        run(function()
            local odd = UI.menu("Odd", {
                UI.choice("Nan", { "A", "B", "C" }, 0 / 0, nil, { id = "nan" }),
                UI.choice("Half", { "A", "B", "C" }, 2.5, nil, { id = "half" }),
            })
            local text, index = odd:value("nan")
            assert(text == "A" and index == 1, "NaN index: " .. tostring(text) .. " " .. tostring(index))
            text, index = odd:value("half")
            assert(text == "B" and index == 2, "2.5 index: " .. tostring(text) .. " " .. tostring(index))
            odd:set_value("half", 2.75)
            text, index = odd:value("half")
            assert(text == "B" and index == 2, "set 2.75: " .. tostring(text) .. " " .. tostring(index))
            odd:set_value("half", 0 / 0)
            text, index = odd:value("half")
            assert(text == "A" and index == 1, "set NaN: " .. tostring(text) .. " " .. tostring(index))
        end)
        -- A row on_open hides gives up the highlight, and A does not run it.
        local hid, ran_hidden, ran_shown = nil, false, false
        run(function()
            hid = UI.menu("Hide", {
                UI.action("Gone", function() ran_hidden = true end, { id = "gone" }),
                UI.action("Here", function() ran_shown = true end),
            }, { on_open = function(menu) menu:get("gone").hidden = true end })
            hid:open()
        end)
        idle()
        press("accept")
        run(function()
            assert(not ran_hidden and ran_shown, "A runs the first row that is shown")
            UI.close_all()
        end)
        -- The game's full-screen alert, confirm and choose as alerts, and the
        -- in-world pieces, which are the game's own (the kit draws none).
        local alert, closed_with = nil, nil
        run(function()
            UI.close_all()
            alert = UI.alert({ title = "No network connection", body = "We couldn't connect.",
                on_close = function(a) closed_with = a end })
        end)
        idle()
        run(function()
            assert(UI.busy() and UI.is_open(alert), "an alert takes the controls")
            assert(alert.drawn.title == "NO NETWORK CONNECTION" and alert.drawn.lines == 1,
                tostring(alert.drawn.title) .. " " .. tostring(alert.drawn.lines))
)"
R"(            assert(alert.drawn.hints == 1, "one hint: GOT IT")
        end)
        press("back")
        run(function() assert(UI.is_open(alert) and closed_with == nil, "B does nothing without a B hint") end)
        press("accept")
        run(function()
            assert(not UI.busy() and closed_with == "accept", "A closes it: " .. tostring(closed_with))
            UI.confirm("Sell?", "The car goes for good.", function(yes) answer = yes end)
        end)
        idle()
        press("accept")
        run(function()
            assert(answer == true and not UI.busy(), "A says yes")
            UI.confirm("Sell?", "The car goes for good.", function(yes) answer = yes end)
        end)
        idle()
        press("back")
        run(function()
            assert(answer == false and not UI.busy(), "B says no")
            UI.choose("Where?", "Pick one.", { "X", "Y", "Z" }, function(i, n) index, name = i, n end)
        end)
        idle()
        press("alt")
        run(function()
            assert(index == 2 and name == "Y", "X picks the second: " .. tostring(index))
            assert(not pcall(UI.choose, "Where?", "Pick one.", { "1", "2", "3", "4" }, function() end),
                "four options are more than the game's buttons")
            UI.choose("Where?", "Pick one.", { "X", "Y" }, function(i, n) index, name = i, n end)
        end)
        idle()
        press("back")
        run(function()
            assert(index == nil and name == nil and not UI.busy(), "B picks nothing")
            local asked = {}
            UI.hooks.notice = function(kind, title, body, picture, seconds, answers)
                table.insert(asked, { kind, title, body, seconds })
                return 7
            end
            Draw.begin_frame()
            local before = Draw.count()
            local id = UI.notify("Saved.", { seconds = 3 })
            assert(id == 7 and Draw.count() == before, "a notice is the game's: nothing drawn")
            assert(#asked == 1 and asked[1][1] == "tip" and asked[1][3] == "Saved." and asked[1][4] == 3)
            UI.notify("Body", { title = "Title" })
            assert(asked[2][1] == "card" and asked[2][2] == "Title" and asked[2][3] == "Body")
            UI.band({ title = "Warning", body = "Leaving the area." })
            assert(asked[3][1] == "choice" and asked[3][2] == "Warning" and asked[3][3] == "Leaving the area.")
            assert(Draw.count() == before)
            Draw.end_frame()
            UI.hooks.notice = function() return false, "game ui bridge unavailable" end
            local ok, why = UI.notify("No bridge")
            assert(ok == false and why == "game ui bridge unavailable")
            UI.hooks.notice = nil
            -- The game's list menu needs the game: without its natives it says so.
            local l, why2 = UI.list({ rows = { "A", "B" }, on_select = function() end })
            assert(l == false and type(why2) == "string", tostring(why2))
        end)
        idle()
        -- The game's pause look: a pause screen asks for the world's blur while
        -- it is open; moves, picks and going back ask for the menu sounds.
        local blurs, sounds, bp = {}, {}, nil
        run(function()
            UI.close_all()
            UI.hooks.blur = function(on)
                table.insert(blurs, on)
                return true
            end
            UI.hooks.sound = function(name) table.insert(sounds, name) end
            bp = UI.menu("Blur", { UI.action("One"), UI.action("Two") })
            bp:open()
        end)
        idle()
        run(function()
            assert(#blurs == 1 and blurs[1] == true, "a pause screen asks for the blur: " .. #blurs)
        end)
        press("down")
        run(function() assert(sounds[#sounds] == "nav", "a move plays nav: " .. tostring(sounds[#sounds])) end)
        press("back")
        run(function()
            assert(not UI.is_open(bp), "B closes it")
            assert(#blurs == 2 and blurs[2] == false, "closing lets the blur go: " .. #blurs)
            assert(sounds[#sounds] == "back", "going back plays back: " .. tostring(sounds[#sounds]))
            -- an alert covers the world: no blur asked for
            UI.alert({ title = "T", body = "B" })
        end)
        idle()
        run(function()
            assert(blurs[#blurs] == false and #blurs <= 3, "an alert keeps the blur off")
            UI.close_all()
            UI.hooks.blur, UI.hooks.sound = nil, nil
        end)
        idle()
        -- A key can run a function too (the game's own list has no screen to open)
        local fired = 0
        run(function()
            UI.close_all()
            UI.open_with(function() fired += 1 end, { key = "F1" })
        end)
        press("combo:bind1")
        run(function()
            assert(fired == 1, "the bound function ran: " .. fired)
            assert(not UI.busy(), "a bound function takes no controls")
        end)
        idle()
        -- The game's pause screens.
        local Look = require("ui_kit_look")
        local home, game_page = nil, nil
        run(function()
            -- Text is placed by its cap height, as measured on the game's screens.
            local s = Draw.cap_size(17.6, "plain")
            assert(math.abs(Draw.cap_height(s, "plain") - 17.6) < 0.5, "cap size")
            local rows = {}
            for i = 1, 6 do
                table.insert(rows, UI.action("Row " .. i, nil, { icon = "menu_map" }))
            end
            home = UI.pause({ rows = rows })
            UI.close_all()
            home:open()
        end)
        idle()
        run(function()
            assert(home.drawn.logo and not home.drawn.title, "the home shows the logo, no title")
            assert(math.abs(home.drawn.bar_y - Look.pause.bar_y(1, true)) < 0.01, "highlight on row 1")
        end)
        press("down")
        run(function()
            assert(home.selected == 2 and math.abs(home.drawn.bar_y - Look.pause.bar_y(2, true)) < 0.01)
        end)
        for _ = 1, 5 do
            press("down")
        end
        run(function() assert(home.selected == 1, "the game's pause list wraps") end)
        press("back")
        run(function()
            assert(not UI.is_open(home), "B closes the home")
            game_page = UI.menu("Game", { UI.action("Save Game", function() error("boom") end), UI.action("Load Game") })
            game_page:open()
        end)
        idle()
        run(function() assert(game_page.drawn.title and not game_page.drawn.logo, "a sub-page has its title, no logo") end)
        press("accept")
        run(function()
            assert(UI.is_open(game_page), "a row that errors leaves the screen open")
            -- Two scripts open in one tick: the other one's announcement, then ours.
            UI.close_all()
            vise.events.emit("vise.ui_kit.focus", { owner = "a script that ticked first" })
            home:open()
        end)
        idle()
        run(function()
            assert(UI.is_open(home), "the newest of two opened in one tick stays")
            UI.close_all()
        end)
        local announced = 0
        run(function()
            vise.events.on("vise.ui_kit.focus", function(p)
                if p.owner ~= "the other mod" then announced += 1 end
            end)
            UI.confirm("Sure?", "", function() home:open() end) -- "no" goes back to the menu
        end)
        idle()
        run(function()
            announced = 0
            vise.events.emit("vise.ui_kit.focus", { owner = "the other mod" })
        end)
        idle()
        run(function()
            assert(not UI.busy(), "the other mod has the controls")
            assert(announced == 0, "a menu opened while giving up focus took it back")
        end)
        run(function()
            -- Measure each candidate before drawing the visible rows in one tick.
            Draw.begin_frame()
            for row = 1, 24 do
                local width = Draw.measure(string.rep("Settings ", 32), 20)
                Draw.text("Settings " .. row, width / 100, row * 24, { size = 20 })
            end
            local drawn = Draw.count()
            Draw.text("DONE", 0, 620, { size = 20 })
            assert(drawn >= 230 and Draw.count() == drawn + 4, "dense draw stopped early")
            Draw.end_frame()
        end)
    )"
    R"(
        local wordy = nil
        run(function()
            -- A description far longer than the screen can show.
            wordy = UI.page({ title = "Settings", tabs = { { name = "One", rows = {
                UI.action("Long", nil, { desc = string.rep("words and more words ", 100) }),
            } } } })
            wordy:open()
        end)
        idle()
        idle()
        run(function()
            assert(UI.is_open(wordy), "a long description must not stop the page")
            UI.close_all()
        end)
        local page, thumb = nil, 0
        run(function()
            -- The purple page: tabs (LB/RB), headings, value rows, a 40-row tab.
            local long = {}
            for i = 1, 40 do
                table.insert(long, UI.action("Item " .. i))
            end
            page = UI.page({
                title = "Settings",
                tabs = {
                    { name = "Gameplay", rows = {
                        UI.header("Combat"),
)" R"(                        UI.choice("A row label far too long to fit beside its value in the list at all",
                            { "Camera & Movement", "Camera" }),
                        UI.slider("Aim Assist Strength", { min = 0, max = 4, step = 1, value = 2, key = "ui_kit_test:aim" }),
                        UI.toggle("Shooting Assist", true),
                    } },
                    { name = "Long", rows = long },
                    { name = "Audio", rows = { UI.header("Setup"), UI.toggle("Mono Audio", false) } },
                },
            })
            UI.close_all()
            page:open()
        end)
        idle()
        run(function()
            assert(UI.is_open(page) and page.tab == 1 and page.drawn.tab == 1, "the page opens on its first tab")
            assert(page:list().selected == 2, "the highlight starts on the first row, under the heading")
            local d = page.drawn
            assert(d.label_end ~= nil and d.value_left ~= nil, "the long row was drawn")
            assert(d.label_end <= d.value_left, "a long label is cut before its value: " .. d.label_end .. " > " .. d.value_left)
        end)
        press("down")
        press("right")
        run(function()
            local r = page:list():current()
            assert(r.kind == "slider" and r.value == 3, "Right moves a slider")
            assert(vise.storage.get("ui_kit_test:aim") == 3, "a slider saves under its key")
        end)
        press("left")
        run(function()
            assert(page:list():current().value == 2 and vise.storage.get("ui_kit_test:aim") == 2, "Left moves it back")
        end)
        press("tab_right")
        run(function()
            assert(page.tab == 2 and page:list().selected == 1, "RB: the next tab, highlight on its first row")
            assert(page.drawn.counter == "1 / 40", tostring(page.drawn.counter))
            thumb = page.drawn.thumb_y
            assert(thumb ~= nil, "a 40-row tab has a scroll bar")
        end)
        for _ = 1, 20 do
            press("down")
        end
        run(function()
            assert(page.drawn.counter == "21 / 40", tostring(page.drawn.counter))
            assert(page.drawn.thumb_y > thumb, "the scroll bar's thumb moves down")
        end)
        press("tab_left")
        press("tab_left")
        run(function()
            assert(page.tab == 3 and page:list().selected == 2, "LB wraps to the last tab, highlight on its first row")
        end)
        press("back")
        run(function()
            assert(not UI.is_open(page), "B closes the page")
            page:open()
        end)
        idle()
        run(function()
            assert(page.drawn.tab == 3, "it opens again where it was")
            UI.close_all()
        end)
        local map, picked = nil, nil
        run(function()
            -- The map-section look: tab names in a top bar; a tab of picture
            -- cards, a sheet of stats and a filtered log.
            local cards = {}
            for i = 1, 12 do
                table.insert(cards, { label = "Card " .. i, image = "lock",
                    on_select = function(c) picked = c.label end })
            end
            local stats = {}
            for i = 1, 16 do
                table.insert(stats, { label = "Stat " .. i, value = tostring(i) })
            end
            map = UI.page({
                bar = "top",
                tabs = {
                    { name = "Jason", sheet = { title = "Jason Duval", rows = stats } },
                    { name = "Brief", filters = { "All", "Dialogue", "Help Text" }, rows = {
                        { text = "One", filter = "Dialogue" },
                        { text = "Two", filter = "Help Text" },
                        { text = "Three", filter = "Dialogue" },
                    } },
                    { name = "Progress", cards = cards },
                },
            })
            UI.close_all()
            map:open()
            map:set_tab(3)
        end)
        idle()
        run(function()
            assert(map.drawn.tab == 3 and map.drawn.counter == "1 / 12", tostring(map.drawn.counter))
        end)
        press("right")
        run(function()
            assert(map.drawn.counter == "2 / 12", "Right picks the next card: " .. tostring(map.drawn.counter))
        end)
        press("left")
        run(function()
            assert(map.drawn.counter == "1 / 12", "Left goes back: " .. tostring(map.drawn.counter))
        end)
        for _ = 1, 6 do
            press("right")
        end
        run(function()
            local d = map.drawn
            assert(d.counter == "7 / 12", tostring(d.counter))
            assert(d.card_x >= 0 and d.card_x + d.card_w <= Draw.width(), "the picked card scrolls into view: " .. d.card_x)
        end)
        press("accept")
        run(function()
            assert(picked == "Card 7", "A calls the card's on_select: " .. tostring(picked))
        end)
        press("tab_right")
        run(function()
            assert(map.tab == 1 and map.drawn.sheet_first == 1, "RB wraps to the sheet, at its top")
        end)
        press("down")
        run(function()
            assert(map.drawn.sheet_first == 2, "Down scrolls the sheet: " .. tostring(map.drawn.sheet_first))
        end)
        press("tab_right")
        run(function()
            assert(map.tab == 2 and map.drawn.entries == 3, "the log shows every entry under All: " .. tostring(map.drawn.entries))
        end)
        press("down")
        run(function()
            assert(map.drawn.entries == 2, "Dialogue shows its own two: " .. tostring(map.drawn.entries))
        end)
        press("back")
        run(function()
            assert(not UI.is_open(map), "B closes the page")
            map:open()
        end)
        idle()
        run(function()
            UI.close_all()
        end)
        run(function()
            assert(not UI.busy() and Draw.count() > 0)
            -- Opening a menu tells the kit in every other script...
            vise.events.on("vise.ui_kit.focus", function(p) table.insert(heard, p) end)
            again:open()
            assert(#heard == 1 and type(heard[1]) == "table" and type(heard[1].owner) == "string")
            -- ...and another script's menu opening closes ours on our next tick.
            vise.events.emit("vise.ui_kit.focus", { owner = "another script" })
            assert(UI.busy(), "closes on the next tick, not inside the event")
        end)
        idle()
        run(function()
            assert(not UI.busy() and not UI.is_open(again), "another script's menu took over")
            -- Our own announcement never closes our own menu.
            again:open()
            vise.events.emit("vise.ui_kit.focus", heard[1])
        end)
        idle()
        -- A HUD that removes itself while it draws (a timed message) does not
        -- hide the next HUD that frame.
        local hud_seen, hud_first, hud_second = {}, nil, nil
        run(function()
            hud_first = UI.hud(function()
                table.insert(hud_seen, "first")
                hud_first:remove()
            end)
            hud_second = UI.hud(function() table.insert(hud_seen, "second") end)
        end)
        idle()
        run(function()
            assert(table.concat(hud_seen, ",") == "first,second", table.concat(hud_seen, ","))
            hud_second:remove()
        end)
        run(function()
            assert(UI.is_open(again), "our own menu stays")
            UI.close_all()
            vise.log("UI_KIT_OK")
        end)
        -- Ready-made HUD pieces in the game's look: drawn every tick without
        -- taking the controls, hidden under a screen (a hold prompt reads its button).
        run(function()
            UI.close_all()
            Input.set_test({})
            local function rect_w(w)
                for _, p in ipairs(Draw.state.record) do
                    if p[1] == "rect" and math.abs(p[4] - w) < 0.01 then
                        return true
                    end
                end
                return false
            end
            -- a bar: the fill is that part of the track, never more than all of it
            Draw.begin_frame()
            local bh = UI.bar(100, 100, 300, 0.5, { label = "Fuel", value = "50%" })
            assert(bh > 0 and rect_w(150), "half a bar")
            UI.bar(100, 200, 300, 1.7)
            assert(rect_w(300) and not rect_w(510), "a bar stops at full")
            Draw.end_frame()
            -- a panel: drawn every tick, as tall as its lines, hidden on request
            local p = UI.panel({ title = "Delivery", value = "2 / 5", lines = { "Pick up at the docks", "Cash on drop" } })
            UI.tick(1 / 60)
            assert(#Draw.state.record > 0, "the panel draws")
            local below_cash = false
            for _, r in ipairs(Draw.state.record) do
                below_cash = below_cash or (r[1] == "rect" and r[3] == 56 + 64 and r[4] == 520)
            end
            assert(below_cash, "top right: under the game's money")
            local _, h2 = p:size()
            p:set({ lines = { "Pick up at the docks" } })
            local _, h1 = p:size()
            assert(h1 < h2, "fewer lines, a shorter panel")
            p:set({ meter = { 0.5, "Cargo", "50%" } })
            local _, hm = p:size()
            UI.tick(1 / 60)
            assert(hm > h1 and rect_w(230), "a meter under the lines: half of the inner width")
            p:hide()
            UI.tick(1 / 60)
            assert(#Draw.state.record == 0, "a hidden panel draws nothing")
            p:remove()
            -- a checklist's items can start failed
            local failed = UI.checklist({ items = { { "Gone", false }, { "Done", true }, "To do" } })
            assert(failed.items[1].state == false and failed.items[2].state == true and failed.items[3].state == nil,
                "false in the list is failed: " .. tostring(failed.items[1].state))
            failed:remove()
            -- a page with one tab shows no LB / RB: they have nothing to switch to
            local function bumpers(tabs)
                local G = UI.look.page
                local one = UI.page({ title = "One", tabs = tabs })
                one:open()
                Draw.begin_frame()
                one:draw(true)
                local n = 0
                for _, q in ipairs(Draw.state.record) do
                    if math.abs(q[2] - G.lb_x) < 0.5 and math.abs(q[3] - G.pill_y) < 0.5 then
                        n += 1
                    end
                end
                UI.close_all()
                return n
            end
            assert(bumpers({ { name = "Only", rows = { UI.action("Row") } } }) == 0, "one tab: no LB")
            assert(bumpers({ { name = "A", rows = { UI.action("Row") } }, { name = "B", rows = {} } }) > 0, "two tabs: LB")
            -- a meter with its fields named works too
            local named = UI.panel({ title = "Named", meter = { fraction = 0.25, label = "Cargo" } })
            UI.tick(1 / 60)
            assert(rect_w(115), "named: a quarter of the inner width")
            named:remove()
            -- a timer counts down, says once that it ran out, and pauses
            local done = 0
            local t = UI.timer(1, { label = "Time Left", on_done = function() done += 1 end })
            for _ = 1, 3 do UI.tick(0.25) end
            assert(t:text() == "0:01", "a part second left shows as one: " .. t:text())
            for _ = 1, 3 do UI.tick(0.25) end
            assert(t.left == 0 and done == 1 and t:text() == "0:00", "ran out once")
            t:set(75)
            assert(t:text() == "1:15", t:text())
            t:pause()
            UI.tick(0.25)
            assert(t.left == 75, "a paused timer keeps its time")
            t:remove()
            -- an objective shows for its time, then fades out
            local o = UI.objective("Take the car to the **garage**.", { time = 1 })
            UI.tick(0.25)
            assert(#Draw.state.record > 0 and o:showing(), "the objective shows")
            for _ = 1, 6 do UI.tick(0.25) end
            assert(not o:showing() and #Draw.state.record == 0, "and goes after its time")
            o:remove()
        end)
        run(function()
            -- a hold prompt fires once its button is held long enough, once a hold
            local fired = 0
            local hp = UI.hold("extra", "Hold to Sell", { time = 0.5, on_done = function() fired += 1 end })
            Input.set_test({ extra = true })
            UI.tick(0.25)
            assert(fired == 0 and hp.progress > 0 and hp.progress < 1, "filling")
            UI.tick(0.25)
            UI.tick(0.25)
            assert(fired == 1, "fired once while held: " .. fired)
            Input.set_test({})
            UI.tick(0.25)
            assert(hp.progress == 0, "let go: empty again")
            -- a screen on top has the controls: the prompt waits
            local mm = UI.menu("Hold Test", { UI.action("Row") })
            mm:open()
            Input.set_test({ extra = true })
            UI.tick(0.25)
            UI.tick(0.25)
            UI.tick(0.25)
            assert(fired == 1 and hp.progress == 0, "no progress under a screen")
            UI.close_all()
            hp:remove()
            Input.set_test({})
            vise.log("UI_KIT_PIECES_OK")
        end)
        run(function()
            -- a label over a person or a place, with its distance; nothing off screen or too far
            UI.hooks.world_to_screen = function(x, _y, _z)
                if x > 100 then
                    return nil, nil
                end
                return 0.5, 0.25
            end
            UI.hooks.entity_pos = function(_h) return 1, 2, 3 end
            UI.hooks.player_pos = function() return 1, 2, -7 end
            local lb = UI.label(7, "Target", { distance = true })
            UI.tick(1 / 60)
            local mid = false
            for _, r in ipairs(Draw.state.record) do
                mid = mid or (r[1] == "rect" and math.abs(r[2] + r[4] / 2 - Draw.width() / 2) < 0.01 and r[3] < 270)
            end
            assert(mid and lb.detail == "10 m", "centred over the point, its distance under it: " .. tostring(lb.detail))
            lb:set({ max_distance = 5 })
            UI.tick(1 / 60)
            assert(#Draw.state.record == 0, "too far: not drawn")
            lb:remove()
            local off = UI.label({ 200, 0, 0 }, "Behind You")
            UI.tick(1 / 60)
            assert(#Draw.state.record == 0, "off screen: not drawn")
            off:remove()
            UI.hooks.world_to_screen, UI.hooks.entity_pos, UI.hooks.player_pos = nil, nil, nil
            -- a busy spinner with its words
            local sp = UI.spinner("Saving")
            UI.tick(0.25)
            assert(#Draw.state.record >= 9, "dots and words")
            sp:set("Loading")
            sp:hide()
            UI.tick(0.25)
            assert(#Draw.state.record == 0, "hidden")
            sp:remove()
            -- a checklist: ticked, failed, added
            local cl = UI.checklist({ title = "Jobs", items = { "Find the van", "Drive to the docks", "Drop the cargo" } })
            UI.tick(1 / 60)
            assert(#Draw.state.record > 0, "the checklist draws")
            local _, h3 = cl:size()
            cl:check(1)
            cl:check(3, false)
            assert(cl.items[1].state == true and cl.items[2].state == nil and cl.items[3].state == false)
            cl:add("Get paid")
            local _, h4 = cl:size()
            assert(h4 > h3, "one more row")
)" R"(            UI.tick(1 / 60)
            cl:remove()
            -- subtitles: in turn, each for its time; long words wrap
            local sub = UI.subtitles()
            sub:say("Lucia", "Get in the car.", 1)
            sub:say(nil, "Second line.", 1)
            UI.tick(0.25)
            assert(sub:current() == "Get in the car." and #Draw.state.record > 0, "the first line")
            for _ = 1, 4 do UI.tick(0.25) end
            assert(sub:current() == "Second line.", "then the next: " .. tostring(sub:current()))
            for _ = 1, 4 do UI.tick(0.25) end
            assert(sub:current() == nil and #Draw.state.record == 0, "then nothing")
            sub:say("A", string.rep("words ", 60), 1)
            UI.tick(1 / 60)
            assert(sub:lines() >= 2, "a long line wraps")
            sub:remove()
            vise.log("UI_KIT_PIECES2_OK")
        end)
        -- One Mods menu for every script that uses the kit: each registers its
        -- screens, one script hosts the list, and picking another script's row
        -- asks that script to open it.
        local mine, hub, asked, listed = nil, nil, nil, 0
        run(function()
            vise.events.on("vise.ui_kit.mods", function(p)
                if type(p) == "table" and p.kind == "open" then
                    asked = p
                end
            end)
            mine = UI.menu("Mine", { UI.action("Row") })
            -- "!" sorts first: the example scripts beside this one list theirs too
            UI.register("!Test Mod", mine, { desc = "A test mod." })
            vise.events.emit("vise.ui_kit.mods", { kind = "add", owner = "~another script", name = "!Other Mod", desc = "Someone else's." })
        end)
        idle()
        run(function()
            local names = UI.mods()
            listed = #names
            assert(names[1] == "!Other Mod" and names[2] == "!Test Mod", "both listed, by name")
            hub = UI.open_mods()
            assert(hub ~= nil and UI.is_open(hub), "this script hosts the list")
        end)
        press("accept")
        idle()
        run(function()
            assert(asked ~= nil and asked.owner == "~another script" and asked.name == "!Other Mod", "the other script is asked")
        end)
        press("down")
        press("accept")
        run(function()
            assert(UI.is_open(mine), "our own opens over the list")
        end)
        press("back")
        run(function()
            assert(UI.is_open(hub) and not UI.is_open(mine), "back: the list again")
            UI.close_all()
            vise.events.emit("vise.ui_kit.mods", { kind = "bye", owner = "~another script" })
        end)
        idle()
        run(function()
            assert(#UI.mods() == listed - 1, "a script that unloads leaves the list")
        end)
        -- a quick-pick wheel: the D-pad or stick points, A picks, B closes
        local wheel, wheel_pick = nil, nil
        run(function()
            wheel = UI.wheel({ "Map", "Phone", "Camera", "Radio", "Car", "Wave", "Whistle", "Call" },
                function(i) wheel_pick = i end)
            UI.focus(wheel)
        end)
        table.insert(plan, { held = { up = true, right = true } })
        run(function()
            assert(wheel.selected == 2, "up and right: the second, at 45 degrees: " .. tostring(wheel.selected))
        end)
        table.insert(plan, { held = { left = true } })
        run(function()
            assert(wheel.selected == 7, "left: the seventh")
        end)
        table.insert(plan, { held = { left = true, accept = true } })
        idle()
        run(function()
            assert(wheel_pick == 7 and not UI.is_open(wheel), "A picks it and closes")
        end)
        -- an on-screen keyboard: D-pad and A type, X deletes, Y is done
        local kb, typed = nil, nil
        run(function()
            kb = UI.keyboard({ title = "Name Your Car", on_done = function(t) typed = t end })
            UI.focus(kb)
        end)
        press("accept")
        press("right")
        press("accept")
        run(function()
            assert(kb.value == "Qw", "the first letter a capital: " .. kb.value)
        end)
        press("alt")
        run(function()
            assert(kb.value == "Q")
            kb:type("uick")
        end)
        press("extra")
        run(function()
            assert(typed == "Quick" and not UI.is_open(kb), "done: " .. tostring(typed))
            local n = UI.keyboard({ numeric = true, max = 3 })
            n:type("12a345")
            assert(n.value == "123", "numbers only, three at most: " .. n.value)
            assert(UI.keyboard({ value = "Coupe" }).value == "Coupe", "a starting value")
        end)
        -- a direction still held from the screen before (the stick pointing at
        -- the wheel's choice) must not repeat into the screen that opens
        -- (opened over another screen, as from the wheel over the Mods page)
        local kb2 = nil
        run(function()
            UI.focus(UI.menu("Under", { UI.action("Row") }))
            kb2 = UI.keyboard({})
        end)
        table.insert(plan, { held = { right = true } })
        run(function()
            UI.focus(kb2)
        end)
        for _ = 1, 50 do
            table.insert(plan, { held = { right = true } })
        end
        run(function()
            assert(kb2.col == 1, "a held key did not move it: " .. tostring(kb2.col))
        end)
        idle()
        press("right")
        run(function()
            assert(kb2.col == 2, "let go and pressed again, it moves")
            UI.close_all()
            vise.log("UI_KIT_MODS_OK")
        end)
        -- The game's look comes from the game while it runs: text and buttons
        -- from the atlas VISE builds from the game's files, pictures from the
        -- game's own texture sets, given back when the kit stops drawing them.
        run(function()
            UI.close_all()
            local GAME = "0x00000000000000AB"
            local TABS, CONTROLS = "0xF12C8D5E71C5119B", "0x75C5206AEF67001B"
            local atlas_asks, set_asks, released = 0, {}, {}
            Draw.hooks.game_atlas = function()
                atlas_asks += 1
                if atlas_asks == 1 then
                    return nil, "building"
                end
                return { key = GAME, name = "vise_ui_kit_game_atlas", hash = 4321, width = 2048, height = 256,
                    fonts = { { face = "plain", size = 30, line = 40, ascent = 31, descent = 9, pad = 2,
                        cap_top = 12, cap = 21, glyphs = { 65, 100, 0, 20, 44, -1, 20, 63, 130, 0, 18, 44, -1, 16 } } },
                    shapes = {}, icons = { btn_a = { 554, 1, 13, 13 }, lock = { 504, 0, 32, 32 } } }
            end
            Draw.hooks.texture_set = function(set)
                set_asks[set] = (set_asks[set] or 0) + 1
                return set_asks[set] >= 2
            end
            Draw.hooks.texture_set_release = function(set)
                released[set] = (released[set] or 0) + 1
                return true
            end

            -- While VISE builds the atlas: the kit's own glyphs; a picture whose
            -- set is loading: its stand-in, or false when the kit has none.
            Draw.begin_frame(1)
            assert(atlas_asks == 1 and Draw.font_source() == "kit", "asked once: " .. atlas_asks)
            Draw.text("A", 0, 0, { size = 30 })
            assert(Draw.state.record[1][10] ~= GAME, "kit glyphs while building")
            assert(Draw.icon("lock", 0, 0, 32, 32))
            assert(Draw.state.record[2][10] ~= CONTROLS, "the lock's stand-in first")
            assert(not Draw.icon("menu_map", 0, 0, 64, 64), "no stand-in for a tab picture")
            assert(#Draw.state.record == 2)
            Draw.begin_frame(0.5)
            assert(atlas_asks == 1, "at most once a second")
            Draw.begin_frame(0.5)
            assert(atlas_asks == 2 and Draw.font_source() == "game", "ready: " .. atlas_asks)
            Draw.text("A", 0, 0, { size = 30 })
            local g = Draw.state.record[1]
            assert(g[10] == GAME and g[11] == 4321 and math.abs(g[12] - 100 / 2048) < 1e-6, "the game's glyph")
            assert(Draw.icon("btn_a", 0, 0, 26, 26) and #Draw.state.record == 2 and Draw.state.record[2][10] == GAME,
                "a button is the game's own icon")
            assert(Draw.icon("menu_map", 0, 0, 64, 64))
            local p = Draw.state.record[3]
            assert(p[10] == TABS and p[11] == vise.joaat("index_map") and p[12] == 0 and p[15] == 1,
                "the tab picture from its set")
            assert(Draw.icon("lock", 0, 0, 32, 32) and Draw.state.record[4][10] == CONTROLS)
            assert(set_asks[TABS] == 2 and set_asks[CONTROLS] == 2)
            assert(Draw.icon_size("vi_logo") == 260, "a game picture's own size")

            -- A set not drawn for 10 s is given back, once; one still drawn is kept.
            Draw.begin_frame(5.5)
            Draw.icon("lock", 0, 0, 32, 32)
            Draw.begin_frame(5.5)
            Draw.icon("lock", 0, 0, 32, 32)
            assert(released[TABS] == 1 and released[CONTROLS] == nil, "tabs given back after 11 s unused")
            Draw.begin_frame(5.5)
            assert(released[TABS] == 1, "given back once")
            -- A temporary refusal must not lose the last hold or spin every frame.
            local attempts = 0
            Draw.hooks.texture_set_release = function(set)
                attempts += 1
                if attempts == 1 then return false, "unavailable" end
                return true
            end
            Draw.begin_frame(5.5)
            assert(attempts == 1)
            Draw.begin_frame(0.5)
            assert(attempts == 1)
            Draw.begin_frame(0.5)
            assert(attempts == 2, "retry the failed release")
            Draw.icon("lock", 0, 0, 32, 32)

            -- Supplemental Unicode / CJK / Korean glyph atlas (#439)
            local EXTRA = "0x000000000000C1C2"
            local need_batches, extra_polls = {}, 0
            Draw.hooks.need_text = function(text)
                table.insert(need_batches, text)
                return true
            end
            Draw.hooks.glyph_atlas = function()
                extra_polls += 1
                if extra_polls == 1 then
                    return nil, "building"
                end
                return { key = EXTRA, name = "vise_ui_kit_glyph_atlas", hash = 7777, width = 2048, height = 128,
                    fonts = { { face = "plain", size = 36, line = 44, ascent = 35, descent = 9, pad = 2,
                        cap_top = 8, cap = 26, glyphs = {
                            0x4F60, 0, 0, 40, 48, 0, 36,
                            0x597D, 41, 0, 40, 48, 0, 36,
                            0xC548, 82, 0, 40, 48, 0, 36,
                        } } },
                    shapes = {}, icons = {} }
            end
            assert(UI.text_ready("A") and not UI.text_ready("你好안"))
            UI.need_text("你好안")
            assert(#need_batches == 1)
            Draw.begin_frame(0.1)
            assert(extra_polls == 1 and not UI.text_ready("你好안"))
            Draw.begin_frame(0.1)
            assert(extra_polls == 2 and UI.text_ready("你好안") and UI.text_ready())
            Draw.text("A你好안", 0, 0, { size = 36 })
            assert(#Draw.state.record == 4)
            assert(Draw.state.record[1][10] == GAME, "Latin still uses game atlas")
            assert(Draw.state.record[2][10] == EXTRA and Draw.state.record[2][11] == 7777, "Chinese uses extra atlas")
            assert(Draw.state.record[4][10] == EXTRA and Draw.state.record[4][11] == 7777, "Korean uses extra atlas")
            local _, wrap_h = Draw.text("你好你好你好", 0, 0, { size = 36, wrap = 80, measure = true })
            assert(wrap_h > Draw.line_height(36) * 2, "CJK wraps without spaces")
            -- Non-BMP codepoints (emoji) do not stall text_ready() or send extra requests.
            local batches_before_emoji = #need_batches
            local emoji = "\240\159\154\151"
            assert(UI.text_ready("你好" .. emoji) and UI.need_text("你好" .. emoji), "non-BMP does not stall readiness")
            assert(#need_batches == batches_before_emoji, "non-BMP does not queue C++ need_text")
            -- Another script rebuilding the shared atlas notifies peers to adopt the new key.
            local EXTRA2 = "0x000000000000C1C3"
            Draw.hooks.glyph_atlas = function()
                extra_polls += 1
                return { key = EXTRA2, name = "vise_ui_kit_glyph_atlas", hash = 7778, width = 2048, height = 128,
                    fonts = { { face = "plain", size = 36, line = 44, ascent = 35, descent = 9, pad = 2,
                        cap_top = 8, cap = 26, glyphs = {
                            0x4F60, 0, 0, 40, 48, 0, 36,
                            0x597D, 41, 0, 40, 48, 0, 36,
                            0xC548, 82, 0, 40, 48, 0, 36,
                        } } },
                    shapes = {}, icons = {} }
            end
            vise.events.emit("vise.ui_kit.glyph_atlas", { key = EXTRA2 })
            Draw.begin_frame(0.016)
            assert(extra_polls == 3, "peer atlas revision notification triggers refresh")
            Draw.text("你好", 0, 0, { size = 36 })
            assert(Draw.state.record[1][10] == EXTRA2 and Draw.state.record[1][11] == 7778, "uses refreshed atlas key")
            Draw.hooks.need_text, Draw.hooks.glyph_atlas = nil, nil

            -- No keys or delayed releases from the old host survive a rebind.
            Draw.hooks.generation = function() return 100 end
            Draw.hooks.game_atlas = function() return nil, "building" end
            Draw.state.atlas_key = "stale"
            Draw.begin_frame(11)
            assert(Draw.state.atlas_key == nil and Draw.font_source() == "kit")
            assert(attempts == 2, "old holds belong to the old host")
            Draw.text("A", 0, 0, {size = 30})
            assert(Draw.state.record[1][10] ~= GAME)
            Draw.hooks.generation = nil
            Draw.hooks.game_atlas, Draw.hooks.texture_set, Draw.hooks.texture_set_release = nil, nil, nil
            vise.log("UI_KIT_LOOK_OK")
        end)

        vise.on_tick(function()
            local item = table.remove(plan, 1)
            if item == nil then
                return
            end
            if item.run ~= nil then
                item.run()
            else
                Input.set_test(item.held)
                UI.tick(1 / 60)
            end
        end)
    )";
    CHECK(dir.write("check_ui_kit.luau", ui_kit_script));

    Host host;
    CHECK(host.start());
    CHECK(host.watch(dir.path) == VISE_OK);
    CHECK(host.core.dispatch(0.0) == VISE_OK);
    CHECK(host.core.dispatch(0.25) == VISE_OK);
    for (int i = 0; i < 640; ++i)
        CHECK(host.core.dispatch(0.016) == VISE_OK);
    CHECK(host.logs.reload_failures == 0u);
    CHECK(host.logs.tick_failures == 0u);
    CHECK(has_info(host.logs, "UI_KIT_OK"));
    CHECK(has_info(host.logs, "UI_KIT_LOOK_OK"));
    CHECK(has_info(host.logs, "UI_KIT_PIECES_OK"));
    CHECK(has_info(host.logs, "UI_KIT_PIECES2_OK"));
    CHECK(has_info(host.logs, "UI_KIT_MODS_OK"));
    // Without the game the kit still draws in its own look, and each script
    // drawing with it says why once (the examples run beside the check).
    const auto told = std::count(host.logs.infos.begin(), host.logs.infos.end(),
                                 std::string("ui_kit: the game's look is not ready (game ui bridge "
                                             "unavailable): the kit's own font and buttons for now"));
    CHECK(told >= 1 && told <= 16);
    host.plugin.stop();

    // On the overlay backend a piece with a number the overlay refuses (NaN, or too big for a
    // float) must be left out: the overlay raises, and VISE then stops calling the kit's HUD
    // function for good, so nothing the kit draws would show again.
    {
        TempDir odir("ui-kit-overlay");
        CHECK(!odir.path.empty());
        CHECK(std::filesystem::create_directories(odir.path / "lib", ec) && !ec);
        for (const char* name : {"ui_kit_draw.luau", "ui_kit_font.luau"})
            CHECK(std::filesystem::copy_file(lib_src_dir / name, odir.path / "lib" / name, ec) && !ec);
        CHECK(odir.write("overlay_probe.luau", R"(
            local Draw = require("ui_kit_draw")
            Draw.use("overlay")
            vise.on_tick(function()
                Draw.begin_frame(1 / 60)
                Draw.rect(0 / 0, 10, 50, 50)
                Draw.rect(10, 10, 50, 50, { 0 / 0, 255, 255, 1 })
                Draw.rect(10, 10, 50, 50, { 1e39, 255, 255, 1 })
                Draw.text("after the bad pieces", 0 / 0, 40, { size = 20 })
                Draw.rect(10, 10, 50, 50, { 255, 0, 0, 1 })
                Draw.text("still drawn", 20, 40, { size = 20 })
                Draw.end_frame()
            end)
        )"));
        Host ohost;
        CHECK(ohost.start());
        SimpleUiBridge ui;
        const auto bridge = ui.table();
        CHECK(ohost.set_ui_bridge(&bridge) == VISE_OK);
        CHECK(ohost.watch(odir.path) == VISE_OK);
        CHECK(ohost.core.dispatch(0.0) == VISE_OK);
        CHECK(ohost.core.dispatch(0.25) == VISE_OK);
        CHECK(ohost.core.dispatch(0.016) == VISE_OK);
        CHECK(ohost.dispatch_ui(1) == VISE_OK);
        CHECK(ohost.core.dispatch(0.016) == VISE_OK);
        CHECK(ohost.dispatch_ui(1) == VISE_OK);
        CHECK(ohost.logs.reload_failures == 0u && ohost.logs.tick_failures == 0u);
        CHECK(ohost.logs.ui_failures == 0u);
        CHECK(std::count(ui.hud_texts.begin(), ui.hud_texts.end(), std::string("still drawn")) == 2);
        CHECK(std::count(ui.hud_texts.begin(), ui.hud_texts.end(), std::string("after the bad pieces")) == 0);
        ohost.plugin.stop();
    }
    return true;
}

// A game UI table with only the kit atlas in it: the first call is still
// building, the second hands out a two-glyph atlas, later ones fail.
struct FakeAtlasBridge {
    vise_gameui_api_v1 api{};
    vise_gameui_glyph glyphs[2] = {{72u, 1u, 2u, 3u, 4u, -1, 5}, {73u, 6u, 7u, 8u, 9u, 0, 10}};
    vise_gameui_glyph extra_glyphs[2] = {{0x4F60u, 0u, 0u, 40u, 48u, 0, 36},
                                         {0xC548u, 41u, 0u, 40u, 48u, 0, 36}};
    vise_gameui_atlas_font font{};
    vise_gameui_atlas_font extra_font{};
    vise_gameui_atlas_rect shape{"white", 0u, 0u, 8u, 8u};
    vise_gameui_atlas_rect icon{"btn_a", 10u, 11u, 12u, 13u};
    vise_gameui_atlas atlas{};
    vise_gameui_atlas extra_atlas{};
    int calls = 0;
    int need_calls = 0;
    int extra_calls = 0;
    std::string needed;
};

vise_status_t VISE_CALL fake_need_text(void* ctx, const char* utf8, size_t len)
{
    auto& fake = *static_cast<FakeAtlasBridge*>(ctx);
    if (!utf8 && len != 0u)
        return VISE_ERR_INVALID_ARG;
    ++fake.need_calls;
    if (utf8 && len != 0u)
        fake.needed.append(utf8, len);
    return VISE_OK;
}

vise_status_t VISE_CALL fake_glyph_atlas(void* ctx, const vise_gameui_atlas** out, const char** reason)
{
    auto& fake = *static_cast<FakeAtlasBridge*>(ctx);
    ++fake.extra_calls;
    *out = nullptr;
    *reason = nullptr;
    if (fake.needed.empty()) {
        *reason = "empty";
        return VISE_OK;
    }
    if (fake.extra_calls == 1) {
        *reason = "building";
        return VISE_OK;
    }
    *out = &fake.extra_atlas;
    return VISE_OK;
}

vise_status_t VISE_CALL fake_game_atlas(void* ctx, const vise_gameui_atlas** out, const char** reason)
{
    auto& fake = *static_cast<FakeAtlasBridge*>(ctx);
    ++fake.calls;
    *out = nullptr;
    *reason = nullptr;
    if (fake.calls == 1) {
        *reason = "building";
        return VISE_OK;
    }
    if (fake.calls == 2) {
        *out = &fake.atlas;
        return VISE_OK;
    }
    *reason = "the game has no archive scaleform_fontlib.rpf open (looked at 12)";
    return VISE_ERR_NOT_FOUND;
}

// Texture sets: 0x1111 loads on the second ask, 0x2222 is unknown, 0x3333
// finds every hold taken; 0x1111 can be given back once. 0x4444 is shared by
// two scripts and loaded at once.
struct FakeSetBridge {
    int asks = 0;
    int releases = 0;
    int shared_asks = 0;
    int shared_releases = 0;
    bool refuse_release = false;
};
FakeSetBridge g_fake_sets;

vise_status_t VISE_CALL fake_texture_set_request(void*, uint64_t key, int32_t* out_loaded)
{
    *out_loaded = 0;
    if (key == 0x4444u) {
        ++g_fake_sets.shared_asks;
        *out_loaded = 1;
        return VISE_OK;
    }
    if (key == 0x1111u) {
        *out_loaded = ++g_fake_sets.asks >= 2 ? 1 : 0;
        return VISE_OK;
    }
    return key == 0x3333u ? VISE_ERR_OUT_OF_MEMORY : VISE_ERR_NOT_FOUND;
}

vise_status_t VISE_CALL fake_texture_set_release(void*, uint64_t key)
{
    if (key == 0x4444u) {
        if (g_fake_sets.refuse_release) {
            g_fake_sets.refuse_release = false;
            return VISE_ERR_UNAVAILABLE;
        }
        ++g_fake_sets.shared_releases;
        return VISE_OK;
    }
    if (key != 0x1111u || g_fake_sets.releases > 0)
        return VISE_ERR_NOT_FOUND;
    ++g_fake_sets.releases;
    return VISE_OK;
}

bool gameui_atlas_tests()
{
    FakeAtlasBridge fake;
    fake.font.face = "plain";
    fake.font.size = 30u;
    fake.font.line = 40;
    fake.font.ascent = 31;
    fake.font.descent = 9;
    fake.font.pad = 2;
    fake.font.cap_top = 12;
    fake.font.cap = 21;
    fake.font.glyph_count = 2u;
    fake.font.glyphs = fake.glyphs;
    fake.atlas.key = 0xDEADBEEFull;
    fake.atlas.texture_hash = 0x1234ABCDu;
    fake.atlas.width = 2048u;
    fake.atlas.height = 256u;
    fake.atlas.font_count = 1u;
    fake.atlas.fonts = &fake.font;
    fake.atlas.shape_count = 1u;
    fake.atlas.shapes = &fake.shape;
    fake.atlas.icon_count = 1u;
    fake.atlas.icons = &fake.icon;
    fake.extra_font.face = "plain";
    fake.extra_font.size = 36u;
    fake.extra_font.line = 44;
    fake.extra_font.ascent = 35;
    fake.extra_font.descent = 9;
    fake.extra_font.pad = 2;
    fake.extra_font.cap_top = 8;
    fake.extra_font.cap = 26;
    fake.extra_font.glyph_count = 2u;
    fake.extra_font.glyphs = fake.extra_glyphs;
    fake.extra_atlas.key = 0xCAFEBABE0001ull;
    fake.extra_atlas.texture_hash = 0x778899AAu;
    fake.extra_atlas.width = 2048u;
    fake.extra_atlas.height = 128u;
    fake.extra_atlas.font_count = 1u;
    fake.extra_atlas.fonts = &fake.extra_font;
    fake.api.size = sizeof(vise_gameui_api_v1);
    fake.api.version = VISE_GAMEUI_API_VERSION;
    fake.api.ctx = &fake;
    fake.api.game_atlas = &fake_game_atlas;
    fake.api.need_text = &fake_need_text;
    fake.api.glyph_atlas = &fake_glyph_atlas;
    fake.api.texture_set_request = &fake_texture_set_request;
    fake.api.texture_set_release = &fake_texture_set_release;
    g_fake_sets = {};

    TempDir dir("gameui-atlas");
    CHECK(!dir.path.empty());
    CHECK(dir.write("check_atlas.luau", R"(
        local step = 0
        vise.on_tick(function()
            step += 1
            local a, why = vise.gameui.game_atlas()
            if step == 1 then
                assert(a == nil and why == "building", "first call: " .. tostring(why))
            elseif step == 2 then
                assert(a ~= nil and why == nil, tostring(why))
                assert(a.key == "0x00000000DEADBEEF", a.key)
                assert(a.name == "vise_ui_kit_game_atlas")
                assert(a.hash == 0x1234ABCD and a.width == 2048 and a.height == 256)
                local f = a.fonts[1]
                assert(#a.fonts == 1 and f.face == "plain" and f.size == 30 and f.line == 40)
                assert(f.ascent == 31 and f.descent == 9 and f.pad == 2 and f.cap_top == 12 and f.cap == 21)
                assert(#f.glyphs == 14, "glyphs are flat, 7 numbers each")
                assert(f.glyphs[1] == 72 and f.glyphs[6] == -1 and f.glyphs[7] == 5)
                assert(f.glyphs[8] == 73 and f.glyphs[14] == 10)
                local b = a.icons.btn_a
                assert(#b == 4 and b[1] == 10 and b[2] == 11 and b[3] == 12 and b[4] == 13)
                assert(a.shapes.white[3] == 8 and a.shapes.white[4] == 8)
                vise.log("ATLAS_OK")
            elseif step == 3 then
                assert(a == nil and why ~= nil and string.find(why, "scaleform_fontlib.rpf", 1, true), tostring(why))
                vise.log("ATLAS_FAILURE_OK")
            end
        end)
    )"));

    CHECK(dir.write("check_glyph_atlas.luau", R"(
        local step = 0
        vise.on_tick(function()
            step += 1
            if step == 1 then
                local ok, why = vise.gameui.need_text("你好안")
                assert(ok == true and why == nil, tostring(why))
                local a, reason = vise.gameui.glyph_atlas()
                assert(a == nil and reason == "building", tostring(reason))
            elseif step == 2 then
                local a, reason = vise.gameui.glyph_atlas()
                assert(a ~= nil and reason == nil, tostring(reason))
                assert(a.key == "0x0000CAFEBABE0001", tostring(a.key))
                assert(a.name == "vise_ui_kit_glyph_atlas", tostring(a.name))
                assert(a.hash == 0x778899AA and a.width == 2048 and a.height == 128)
                assert(#a.fonts == 1 and #a.fonts[1].glyphs == 14)
                assert(a.fonts[1].glyphs[1] == 0x4F60 and a.fonts[1].glyphs[8] == 0xC548)
                vise.log("GLYPH_ATLAS_OK")
            end
        end)
    )"));

    CHECK(dir.write("check_sets.luau", R"(
        local done = false
        vise.on_tick(function()
            if done then return end
            done = true
            local a, why = vise.gameui.texture_set("0x1111")
            assert(a == false and why == nil, "loading: " .. tostring(a) .. " " .. tostring(why))
            a, why = vise.gameui.texture_set(0x1111)
            assert(a == true and why == nil, "loaded: " .. tostring(a))
            a, why = vise.gameui.texture_set("0x2222")
            assert(a == nil and why == "not_found", tostring(why))
            a, why = vise.gameui.texture_set("0x3333")
            assert(a == nil and why == "out_of_memory", tostring(why))
            a, why = vise.gameui.texture_set("nope")
            assert(a == nil and why ~= nil, "a bad key is refused")
            -- the whole string is the key: no NUL and trailing text, no sign, no overflow
            for _, bad in { "5\0tail", "-1", "18446744073709551616", " 0x10" } do
                a, why = vise.gameui.texture_set(bad)
                assert(a == nil and why ~= "not_found", "refused: " .. bad)
            end
            a, why = vise.gameui.texture_set("8738")
            assert(a == nil and why == "not_found", "decimal keys still reach the game: " .. tostring(why))
            assert(vise.gameui.texture_set_release("0x1111") == true)
            local ok, err = vise.gameui.texture_set_release("0x1111")
            assert(ok == false and err == "not_found", tostring(err))
            vise.log("SETS_OK")
        end)
    )"));

    // Two scripts hold 0x4444: the first to let go keeps the hold for the other.
    CHECK(dir.write("check_share_a.luau", R"(
        local step = 0
        vise.on_tick(function()
            step += 1
            if step == 1 then
                assert(vise.gameui.texture_set("0x4444") == true)
                assert(vise.gameui.texture_set("0x4444") == true) -- asked again: still one user
            elseif step == 3 then
                assert(vise.gameui.texture_set_release("0x4444") == true)
                vise.log("SHARE_A_RELEASED")
            end
        end)
    )"));
    CHECK(dir.write("check_share_b.luau", R"(
        local step = 0
        vise.on_tick(function()
            step += 1
            if step == 1 then
                assert(vise.gameui.texture_set("0x4444") == true)
            elseif step == 5 then
                assert(vise.gameui.texture_set_release("0x4444") == true)
                vise.log("SHARE_B_RELEASED")
            end
        end)
    )"));

    Host host;
    CHECK(host.start());
    CHECK(host.set_gameui_bridge != nullptr);
    CHECK(host.set_gameui_bridge(&fake.api) == VISE_OK);
    CHECK(host.watch(dir.path) == VISE_OK);
    CHECK(host.core.dispatch(0.0) == VISE_OK);
    CHECK(host.core.dispatch(0.25) == VISE_OK);
    for (int i = 0; i < 8; ++i)
        CHECK(host.core.dispatch(0.016) == VISE_OK);
    CHECK(host.logs.reload_failures == 0u);
    CHECK(host.logs.tick_failures == 0u);
    CHECK(has_info(host.logs, "ATLAS_OK"));
    CHECK(has_info(host.logs, "ATLAS_FAILURE_OK"));
    CHECK(has_info(host.logs, "GLYPH_ATLAS_OK"));
    CHECK(fake.need_calls == 1 && !fake.needed.empty());
    CHECK(has_info(host.logs, "SETS_OK"));
    CHECK(g_fake_sets.asks == 2 && g_fake_sets.releases == 1);
    CHECK(has_info(host.logs, "SHARE_A_RELEASED") && has_info(host.logs, "SHARE_B_RELEASED"));
    CHECK(g_fake_sets.shared_asks == 3 && g_fake_sets.shared_releases == 1);

    const auto settle = [&] {
        return host.core.dispatch(0.25) == VISE_OK && host.core.dispatch(0.25) == VISE_OK;
    };
    CHECK(dir.write("owner.luau", R"(
        local ok, err = vise.gameui.texture_set_release("0x4444")
        assert(not ok and err == "not_found")
        assert(vise.gameui.texture_set("0x4444"))
    )"));
    CHECK(settle());
    CHECK(host.logs.reload_failures == 0 && g_fake_sets.shared_releases == 1);
    CHECK(dir.write("owner.luau", R"(
        assert(vise.gameui.texture_set("0x4444"))
        error("abort replacement")
    )"));
    CHECK(settle());
    CHECK(host.logs.reload_failures == 1 && g_fake_sets.shared_releases == 1);
    CHECK(std::filesystem::remove(dir.path / "owner.luau"));
    CHECK(settle());
    CHECK(g_fake_sets.shared_releases == 2);

    // Rebinding the same host keeps its hold. A different host must never
    // receive a release for a key acquired through the original table.
    CHECK(dir.write("owner.luau", "assert(vise.gameui.texture_set('0x4444'))"));
    CHECK(settle());
    CHECK(host.set_gameui_bridge(&fake.api) == VISE_OK && g_fake_sets.shared_releases == 2);
    auto replacement = fake.api;
    CHECK(host.set_gameui_bridge(&replacement) == VISE_OK && g_fake_sets.shared_releases == 3);
    CHECK(std::filesystem::remove(dir.path / "owner.luau"));
    CHECK(settle() && g_fake_sets.shared_releases == 3);
    CHECK(dir.write("owner.luau", "assert(vise.gameui.texture_set('0x4444'))"));
    CHECK(settle());
    CHECK(host.set_gameui_bridge(nullptr) == VISE_OK);
    CHECK(g_fake_sets.shared_releases == 4);
    CHECK(host.set_gameui_bridge(&fake.api) == VISE_OK);
    g_fake_sets.refuse_release = true;
    CHECK(dir.write("owner.luau", R"(
        assert(vise.gameui.texture_set("0x4444"))
        local ok, err = vise.gameui.texture_set_release("0x4444")
        assert(not ok and err == "unavailable")
        assert(vise.gameui.texture_set_release("0x4444"))
        assert(vise.gameui.texture_set("0x4444"))
    )"));
    CHECK(settle() && host.logs.reload_failures == 1 && g_fake_sets.shared_releases == 5);
    host.plugin.stop();
    CHECK(g_fake_sets.shared_releases == 6);
    return true;
}

// scripts/lib/game_ui.luau's free-text labels through the plugin and the
// core's text keys, against fake blip natives: keys held while a blip may
// still name them, a key released only by the script that holds it, and a core
// whose table ends at phone_app_poll.
struct MapLabelsTitle {
    int32_t next_blip = 100;
    std::vector<int32_t> live;
    std::vector<int32_t> recycled;
    std::map<int32_t, uint32_t> labels;
    std::map<std::string, uint32_t> named;
    int32_t refused_id = 0;
    uint32_t refused_hash = 0u;
    bool allow_later = false;
    bool exists_ok = false;
};

std::string map_label_words(uint32_t hash)
{
    void* const entry = vise::core::game_ui_text_lookup_entry(hash);
    if (!entry)
        return {};
    auto* const* const vtable = *static_cast<void* const* const*>(entry);
    char record[0x30]{};
    const auto get_text = reinterpret_cast<bool (*)(void*, int, void*)>(vtable[1]);
    if (!get_text(entry, 0, record))
        return {};
    const char* text = *reinterpret_cast<const char**>(record + 0x18u);
    return text ? std::string(text) : std::string{};
}

vise_status_t map_labels_add(void* ud, vise::core::NativeCallContext& ctx) noexcept
{
    auto& title = *static_cast<MapLabelsTitle*>(ud);
    int32_t id = ++title.next_blip;
    if (!title.recycled.empty()) {
        id = title.recycled.back();
        title.recycled.pop_back();
    }
    title.live.push_back(id);
    title.labels.erase(id);
    ctx.set_return_i32(id, 0u);
    return VISE_OK;
}

// The title refuses to remove a blip named "Stuck" or "Fleeting", and "Later"
// until allow_later. It drops "Dropped" on its own and hands its id out again,
// and "Vanished" without handing it out.
vise_status_t map_labels_remove(void* ud, vise::core::NativeCallContext& ctx) noexcept
{
    auto& title = *static_cast<MapLabelsTitle*>(ud);
    auto* const id = reinterpret_cast<int32_t*>(static_cast<std::uintptr_t>(ctx.arg_u64(0)));
    const auto it = std::find(title.live.begin(), title.live.end(), *id);
    if (it == title.live.end())
        return VISE_OK;
    const auto label = title.labels.find(*id);
    const std::string words = label == title.labels.end() ? "" : map_label_words(label->second);
    if (words == "Stuck" || words == "Fleeting" || (words == "Later" && !title.allow_later))
        return VISE_OK;
    title.live.erase(it);
    if (words == "Dropped") {
        title.recycled.push_back(*id);
        return VISE_OK;
    }
    if (words == "Vanished")
        return VISE_OK;
    *id = 0;
    return VISE_OK;
}

// The title cannot say whether a blip named "Unknown" exists until exists_ok.
// A blip named "Fleeting" is there when asked and gone right after, its id free.
vise_status_t map_labels_exists(void* ud, vise::core::NativeCallContext& ctx) noexcept
{
    auto& title = *static_cast<MapLabelsTitle*>(ud);
    const int32_t blip = ctx.arg_i32(0);
    const auto label = title.labels.find(blip);
    const std::string words = label == title.labels.end() ? "" : map_label_words(label->second);
    if (words == "Unknown" && !title.exists_ok)
        return VISE_ERR_INTERNAL;
    const auto it = std::find(title.live.begin(), title.live.end(), blip);
    const bool alive = it != title.live.end();
    ctx.set_return_u64(alive ? 1u : 0u, 0u);
    if (alive && words == "Fleeting") {
        title.live.erase(it);
        title.recycled.push_back(blip);
    }
    return VISE_OK;
}

// The text setter fails for a blip whose words are "Unset".
vise_status_t map_labels_set_text(void* ud, vise::core::NativeCallContext& ctx) noexcept
{
    auto& title = *static_cast<MapLabelsTitle*>(ud);
    const auto hash = static_cast<uint32_t>(ctx.arg_u64(1));
    if (map_label_words(hash) == "Unset") {
        title.refused_id = ctx.arg_i32(0);
        title.refused_hash = hash;
        return VISE_ERR_INTERNAL;
    }
    title.labels[ctx.arg_i32(0)] = hash;
    title.named[map_label_words(hash)] = hash;
    return VISE_OK;
}

vise_status_t map_labels_true(void*, vise::core::NativeCallContext& ctx) noexcept
{
    ctx.set_return_u64(1u, 0u);
    return VISE_OK;
}

vise_status_t map_labels_none(void*, vise::core::NativeCallContext&) noexcept
{
    return VISE_OK;
}

bool map_labels_thread() noexcept
{
    return true;
}

bool map_labels_title_has(uint32_t)
{
    return false;
}

uint32_t map_labels_hash_of(const MapLabelsTitle& title, const std::string& words)
{
    const auto it = title.named.find(words);
    return it == title.named.end() ? 0u : it->second;
}

bool game_ui_labels_tests()
{
    const auto lib = std::filesystem::path(luau_examples_dir).parent_path() / "lib";
    TempDir dir("game-ui-labels");
    CHECK(!dir.path.empty());
    std::error_code ec;
    CHECK(std::filesystem::create_directories(dir.path / "lib", ec) && !ec);
    for (const char* name : {"game_ui", "game_ui_native", "prompt_helpers", "list_menu_helpers"}) {
        std::string source;
        CHECK(read_file_text(lib / (std::string(name) + ".luau"), source));
        CHECK(dir.write(("lib/" + std::string(name) + ".luau").c_str(), source));
    }

    MapLabelsTitle title{};
    vise::core::NativeRegistry registry;
    CHECK(registry.register_native(0x09692FFDAAB262ACULL, map_labels_add, &title,
                                   "MAP::BLIP_ADD_FOR_COORDS") == VISE_OK);
    CHECK(registry.register_native(0x2591839EDC08B3D0ULL, map_labels_add, &title,
                                   "MAP::BLIP_ADD_FOR_ENTITY") == VISE_OK);
    CHECK(registry.register_native(0xB8555AB50D3C3625ULL, map_labels_remove, &title,
                                   "MAP::REMOVE_BLIP") == VISE_OK);
    CHECK(registry.register_native(0xBF7F4C4E327D05E8ULL, map_labels_exists, &title,
                                   "MAP::DOES_BLIP_EXIST") == VISE_OK);
    CHECK(registry.register_native(0xDDBB343E2839E45EULL, map_labels_set_text, &title,
                                   "MAP::_BLIP_SET_TEXT_BY_HASH") == VISE_OK);
    CHECK(registry.register_native(0xB8122E322D15FD34ULL, map_labels_true, &title,
                                   "MAP::_BLIP_OVERRIDE_COLOUR") == VISE_OK);
    CHECK(registry.register_native(0xF812ADA38B08B2CDULL, map_labels_none, &title,
                                   "MAP::SET_BLIP_SPRITE") == VISE_OK);

    vise::core::game_ui_text_reset();
    vise::core::GameUiRuntime runtime{};
    runtime.thread_ready = &map_labels_thread;
    runtime.game.text_exists = &map_labels_title_has;
    vise::core::game_ui_set_text_ready(runtime, true);
    const vise_gameui_api_v1* api = vise::core::make_game_ui_api(runtime);
    CHECK(api && api->available == 1u);

    CHECK(dir.write("labels.luau", R"(
        local GameUI = require("game_ui")
        local step = 0
        vise.on_tick(function()
            step += 1
            GameUI.update()
            if step == 1 then
                vise.log("CAP " .. tostring(GameUI.capabilities.text_keys))
                local named = GameUI.map.poi("Stock Named", { 1, 2, 3 }, "custom",
                    { label = "BLIP_SAFEHOUSE", persist = false })
                local plain = GameUI.map.poi("Plain", { 2, 3, 4 }, "custom", { persist = false })
                vise.log("POI " .. tostring(named) .. " " .. tostring(plain))
                local _, both = GameUI.blip({ coords = { 1, 2, 3 }, label = 0x12345678, text = "Both" })
                vise.log("BOTH " .. tostring(both))
                local stock = GameUI.blip({ coords = { 1, 2, 3 }, label = 0x12345678 })
                local poi = GameUI.map.poi("PengVIn", { 7, 8, 9 }, "custom",
                    { text = "PengVIn Point", persist = false })
                vise.log("LABELS " .. type(stock) .. " " .. type(poi))
                local unset, why = GameUI.blip({ coords = { 0, 0, 2 }, text = "Unset" })
                vise.log("UNSET " .. tostring(unset) .. " " .. tostring(why ~= nil))
                local nul, nul_why = vise.gameui.text_key("Hi\0there")
                vise.log("NUL " .. tostring(nul) .. " " .. tostring(nul_why))
            elseif step == 2 then
                local dropped = GameUI.blip({ coords = { 0, 0, 3 }, text = "Dropped" })
                vise.log("DROPPED " .. tostring(GameUI.remove_blip(dropped :: number)))
                local again = GameUI.blip({ coords = { 0, 0, 4 }, text = "Beta" })
                vise.log("RECYCLED " .. tostring(again == dropped))
                local vanished = GameUI.blip({ coords = { 0, 0, 9 }, text = "Vanished" })
                vise.log("VANISHED " .. tostring(GameUI.remove_blip(vanished :: number)))
                local fleeting = GameUI.blip({ coords = { 0, 0, 10 }, text = "Fleeting" })
                vise.log("FLEETING " .. tostring(GameUI.remove_blip(fleeting :: number)))
                local reborn = GameUI.blip({ coords = { 0, 0, 11 }, text = "Reborn" })
                vise.log("REBORN " .. tostring(reborn == fleeting))
                local unknown = GameUI.map.poi("Unknown", { 0, 0, 8 }, "custom",
                    { text = "Unknown", persist = false })
                vise.log("UNKNOWN " .. tostring(GameUI.map.remove_poi(unknown :: number)))
                local later = GameUI.blip({ coords = { 0, 0, 12 }, text = "Later" })
                vise.log("LATER " .. tostring(GameUI.remove_blip(later :: number)))
            elseif step == 5 then
                GameUI.blip({ coords = { 0, 0, 5 }, text = "Gone" })
                GameUI.blip({ coords = { 0, 0, 6 }, text = "Stuck" })
                GameUI.close_all()
                vise.log("CLOSED")
            elseif step == 6 then
                GameUI.blip({ coords = { 0, 0, 7 }, text = "Kept" })
                vise.log("KEPT")
            end
        end)
    )"));
    CHECK(dir.write("other.luau", R"(
        local step = 0
        vise.on_tick(function()
            step += 1
            if step ~= 6 then
                return
            end
            local released = 0
            for hash = 0x4C41424D, 0x4C41464C do
                if vise.gameui.text_key_release(hash) == true then
                    released += 1
                end
            end
            vise.log("OTHER released " .. tostring(released))
        end)
    )"));

    {
        Host host;
        host.core.set_native_registry(&registry);
        const auto bind = host.module.symbol<vise_luau_set_gameui_bridge_fn>(
            "vise_luau_set_gameui_bridge");
        CHECK(bind != nullptr);
        CHECK(host.start());
        CHECK(bind(api) == VISE_OK);
        CHECK(host.watch(dir.path) == VISE_OK);
        const auto ticks = [&](int count) {
            for (int i = 0; i < count; ++i)
                CHECK(host.core.dispatch(0.25) == VISE_OK);
            return host.logs.reload_failures == 0 && host.logs.tick_failures == 0;
        };
        const auto key_of = [&](const char* words) { return map_labels_hash_of(title, words); };
        const auto is_live = [&](int32_t id) {
            return std::find(title.live.begin(), title.live.end(), id) != title.live.end();
        };

        for (int i = 0; i < 4 && !has_info(host.logs, "CAP native"); ++i)
            CHECK(ticks(1));
        CHECK(has_info(host.logs, "CAP native"));
        CHECK(has_info(host.logs, "POI 1 2"));
        CHECK(has_info(host.logs, "BOTH give label (stock game text hash or name) or text (free text), not both"));
        CHECK(has_info(host.logs, "LABELS number number"));
        CHECK(title.live.size() == 4u && title.labels.size() == 3u);
        bool stock_named = false;
        bool stock_hash = false;
        for (const auto& [id, hash] : title.labels) {
            stock_named = stock_named || hash == vise::core::joaat("BLIP_SAFEHOUSE");
            stock_hash = stock_hash || hash == 0x12345678u;
        }
        CHECK(stock_named && stock_hash);
        CHECK(key_of("PengVIn Point") != 0u);

        // A text the title would not set makes no blip and holds no key.
        CHECK(has_info(host.logs, "UNSET nil true"));
        CHECK(title.refused_id != 0 && title.refused_hash != 0u);
        CHECK(!is_live(title.refused_id));
        CHECK(!vise::core::game_ui_text_is_ours(title.refused_hash));
        CHECK(has_info(host.logs, "NUL false invalid_arg"));

        CHECK(ticks(1));
        // The handle the title dropped and handed out again gave its key back.
        CHECK(has_info(host.logs, "DROPPED false"));
        CHECK(has_info(host.logs, "RECYCLED true"));
        CHECK(key_of("Dropped") != 0u && !vise::core::game_ui_text_is_ours(key_of("Dropped")));
        // A blip the title dropped without handing its id out gave its key back.
        CHECK(has_info(host.logs, "VANISHED false"));
        CHECK(key_of("Vanished") != 0u && !vise::core::game_ui_text_is_ours(key_of("Vanished")));
        // A removal still queued when the id is handed out again does not
        // reach the new blip.
        CHECK(has_info(host.logs, "FLEETING true"));
        CHECK(has_info(host.logs, "REBORN true"));
        CHECK(key_of("Fleeting") != 0u && !vise::core::game_ui_text_is_ours(key_of("Fleeting")));
        CHECK(has_info(host.logs, "LATER true"));
        // A removed point whose blip the title could not be asked about kept its key.
        CHECK(has_info(host.logs, "UNKNOWN true"));
        CHECK(vise::core::game_ui_text_is_ours(key_of("Unknown")));
        CHECK(vise::core::game_ui_text_is_ours(key_of("Later")));

        CHECK(ticks(1));
        const uint32_t reborn = key_of("Reborn");
        CHECK(reborn != 0u && vise::core::game_ui_text_is_ours(reborn));
        CHECK(std::any_of(title.labels.begin(), title.labels.end(), [&](const auto& label) {
            return label.second == reborn && is_live(label.first);
        }));

        // Once the title can remove "Later" and answer about "Unknown", the
        // next update gives both keys back.
        title.allow_later = true;
        title.exists_ok = true;
        for (const auto& [id, hash] : title.labels) {
            if (hash == key_of("Unknown"))
                title.live.erase(std::remove(title.live.begin(), title.live.end(), id),
                                 title.live.end());
        }
        CHECK(ticks(1));
        CHECK(!vise::core::game_ui_text_is_ours(key_of("Later")));
        CHECK(!vise::core::game_ui_text_is_ours(key_of("Unknown")));
        CHECK(!std::any_of(title.labels.begin(), title.labels.end(), [&](const auto& label) {
            return label.second == key_of("Later") && is_live(label.first);
        }));

        // close_all gave back the key of the blip it removed and kept the one
        // the title would not remove.
        CHECK(ticks(1));
        CHECK(has_info(host.logs, "CLOSED"));
        const uint32_t gone = key_of("Gone");
        const uint32_t stuck = key_of("Stuck");
        CHECK(gone != 0u && !vise::core::game_ui_text_is_ours(gone));
        CHECK(stuck != 0u && vise::core::game_ui_text_is_ours(stuck));

        // Another script cannot release keys it does not hold.
        CHECK(ticks(1));
        CHECK(has_info(host.logs, "OTHER released 0"));
        CHECK(has_info(host.logs, "KEPT"));
        const uint32_t kept = key_of("Kept");
        CHECK(kept != 0u && vise::core::game_ui_text_is_ours(kept));

        // Reload releases every text key this script still holds. The library
        // gives back the blip it removes and used to leave the refused key;
        // unload now drops that hold too.
        CHECK(dir.write("labels.luau", "vise.log('RELOADED')\n"));
        std::filesystem::last_write_time(dir.path / "labels.luau",
            std::filesystem::file_time_type::clock::now() + std::chrono::seconds(2), ec);
        for (int i = 0; i < 8 && !has_info(host.logs, "RELOADED"); ++i)
            CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(has_info(host.logs, "RELOADED"));
        CHECK(!vise::core::game_ui_text_is_ours(kept));
        CHECK(!vise::core::game_ui_text_is_ours(stuck));

        CHECK(dir.write("labels.luau", R"(
            local UI = require("game_ui")
            local words = string.rep("a", 255)
            local count = 0
            vise.on_tick(function()
                if count == 128 then return end
                count += 1
                local id, warning = UI.map.poi("Point " .. count, {7, 8, 9}, "custom", {text = words})
                assert(id == count and warning == nil, tostring(warning))
                if count == 128 then vise.log("full text map saved") end
            end)
        )"));
        CHECK(std::filesystem::remove(dir.path / "other.luau"));
        std::filesystem::last_write_time(dir.path / "labels.luau",
            std::filesystem::file_time_type::clock::now() + std::chrono::seconds(4), ec);
        for (int i = 0; i < 136 && !has_info(host.logs, "full text map saved"); ++i)
            CHECK(ticks(1));
        CHECK(has_info(host.logs, "full text map saved"));
        CHECK(dir.write("labels.luau", R"(
            local UI = require("game_ui")
            local rows = vise.storage.get("gameui_map_pois")
            assert(#UI.map.list_pois() == 128 and rows[128].text == string.rep("a", 255))
            vise.on_tick(UI.update)
            vise.log("full text map loaded")
        )"));
        std::filesystem::last_write_time(dir.path / "labels.luau",
            std::filesystem::file_time_type::clock::now() + std::chrono::seconds(6), ec);
        for (int i = 0; i < 8 && !has_info(host.logs, "full text map loaded"); ++i)
            CHECK(ticks(1));
        CHECK(has_info(host.logs, "full text map loaded"));
        CHECK(ticks(1));
        const auto full_map_key = map_labels_hash_of(title, std::string(255u, 'a'));
        CHECK(full_map_key != 0u);
        CHECK(std::count_if(title.live.begin(), title.live.end(), [&](int32_t id) {
            return title.labels.at(id) == full_map_key;
        }) == 128);
        CHECK(bind(nullptr) == VISE_OK);
    }

    // A core table ending at phone_app_poll answers not_supported to
    // text keys, and so does a table that leaves them out.
    CHECK(dir.write("labels.luau", R"(
        local GameUI = require("game_ui")
        local _, why = vise.gameui.text_key("Words")
        local _, release_why = vise.gameui.text_key_release(1)
        assert(release_why == why)
        local _, refused = GameUI.blip({ coords = { 1, 2, 3 }, text = "Words" })
        vise.log("OLD " .. string.sub(vise.gameui.status(), 1, 4) .. " " .. tostring(why) .. " "
            .. tostring(GameUI.capabilities.text_keys) .. " " .. tostring(refused ~= nil))
    )"));
    runtime.hud_ready = true;
    vise::core::game_ui_set_text_ready(runtime, false);
    api = vise::core::make_game_ui_api(runtime);
    {
        const std::size_t old_size = offsetof(vise_gameui_api_v1, text_key);
        std::vector<std::byte> old_table(old_size);
        std::memcpy(old_table.data(), api, old_size);
        const auto old_size32 = static_cast<uint32_t>(old_size);
        std::memcpy(old_table.data() + offsetof(vise_gameui_api_v1, size), &old_size32,
                    sizeof(old_size32));
        Host host;
        host.core.set_native_registry(&registry);
        const auto bind = host.module.symbol<vise_luau_set_gameui_bridge_fn>(
            "vise_luau_set_gameui_bridge");
        CHECK(host.start());
        CHECK(bind(reinterpret_cast<const vise_gameui_api_v1*>(old_table.data())) == VISE_OK);
        CHECK(host.watch(dir.path) == VISE_OK);
        for (int i = 0; i < 4 && host.logs.infos.empty(); ++i)
            CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.logs.reload_failures == 0);
        CHECK(has_info(host.logs, "OLD hud= not_supported false true"));
        CHECK(bind(nullptr) == VISE_OK);
    }
    {
        vise_gameui_api_v1 absent = *api;
        absent.text_key = nullptr;
        absent.text_key_release = nullptr;
        Host host;
        host.core.set_native_registry(&registry);
        const auto bind = host.module.symbol<vise_luau_set_gameui_bridge_fn>(
            "vise_luau_set_gameui_bridge");
        CHECK(host.start());
        CHECK(bind(&absent) == VISE_OK);
        CHECK(host.watch(dir.path) == VISE_OK);
        for (int i = 0; i < 4 && host.logs.infos.empty(); ++i)
            CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(has_info(host.logs, "OLD hud= not_supported false true"));
        CHECK(bind(nullptr) == VISE_OK);
    }

    // Without the bridge, text is refused, never hashed as a stock label.
    {
        Host host;
        host.core.set_native_registry(&registry);
        CHECK(host.start());
        CHECK(host.watch(dir.path) == VISE_OK);
        for (int i = 0; i < 4 && host.logs.infos.empty(); ++i)
            CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(has_info(host.logs, "OLD game game ui bridge unavailable false true"));
    }

    vise::core::game_ui_text_reset();
    return true;
}

// scripts/lib/game_ui.luau's map styles through the plugin and the core's own
// table, against a fake title style table: the fields a style is made from,
// the refusals, and a hot reload whose new version adds its style before the
// old version's close_all removes it.
uint8_t map_test_set_lookup(const void*, uint32_t)
{
    return 0u;
}

bool map_test_thread() noexcept
{
    return true;
}

const vise::core::GameUiMapStyle::Record* map_test_style(const uint8_t* table, uint32_t hash)
{
    return static_cast<const vise::core::GameUiMapStyle::Record*>(
        vise::core::game_ui_map_style_search(table, 1u, hash));
}

bool game_ui_map_tests()
{
    const auto lib = std::filesystem::path(luau_examples_dir).parent_path() / "lib";
    TempDir dir("game-ui-map");
    CHECK(!dir.path.empty());
    std::error_code ec;
    CHECK(std::filesystem::create_directories(dir.path / "lib", ec) && !ec);
    for (const char* name : {"game_ui", "game_ui_native", "prompt_helpers", "list_menu_helpers"}) {
        std::string source;
        CHECK(read_file_text(lib / (std::string(name) + ".luau"), source));
        CHECK(dir.write(("lib/" + std::string(name) + ".luau").c_str(), source));
    }

    constexpr uint32_t safehouse = 0xFA79D23Fu;
    alignas(8) std::array<uint8_t, 0x28> table{};
    std::memcpy(table.data(), &safehouse, sizeof(safehouse));
    alignas(8) std::array<uint8_t, 0x10> globals{};
    const uint8_t* const address = table.data();
    const uint16_t count = 1u;
    std::memcpy(globals.data(), &address, sizeof(address));
    std::memcpy(globals.data() + 8u, &count, sizeof(count));
    uint8_t sprite_vtable = 0u;
    uint8_t colour_vtable = 0u;

    auto runtime_box = std::make_unique<vise::core::GameUiRuntime>();
    auto& runtime = *runtime_box;
    runtime.thread_ready = &map_test_thread;
    runtime.game.map_style_table = reinterpret_cast<const uint8_t* const*>(globals.data());
    runtime.game.map_sprite_vtable = &sprite_vtable;
    runtime.game.map_colour_vtable = &colour_vtable;
    runtime.map_symbols_ok = true;
    vise::core::game_ui_map_style_test_original().store(
        reinterpret_cast<void*>(&map_test_set_lookup));
    vise::core::game_ui_set_map_ready(runtime, true);
    const vise_gameui_api_v1* api = vise::core::make_game_ui_api(runtime);

    CHECK(dir.write("map.luau", R"(
        local GameUI = require("game_ui")
        local made = false
        vise.on_tick(function()
            if made then
                return
            end
            made = true
            GameUI.update()
            vise.log("CAP " .. tostring(GameUI.capabilities.map_styles))
            local style, why = GameUI.map.style("vise_test", {
                sprite = 0xD6D67A87, sprite_color = 0xFF8000, frame_color = 0x203040,
            })
            vise.log("STYLE " .. tostring(style) .. " " .. tostring(why))
            local again = GameUI.map.style("vise_test", { sprite = 0xD6D67A87 })
            vise.log("AGAIN " .. tostring(again))
        end)
        vise.on_unload(function()
            GameUI.close_all()
        end)
    )"));

    {
        Host host;
        const auto bind = host.module.symbol<vise_luau_set_gameui_bridge_fn>(
            "vise_luau_set_gameui_bridge");
        CHECK(bind != nullptr);
        CHECK(host.start());
        CHECK(bind(api) == VISE_OK);
        CHECK(host.watch(dir.path) == VISE_OK);
        for (int i = 0; i < 4 && !has_info(host.logs, "AGAIN 1297306700"); ++i)
            CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.logs.reload_failures == 0 && host.logs.tick_failures == 0);
        CHECK(has_info(host.logs, "CAP native"));
        CHECK(has_info(host.logs, "STYLE 1297306700 nil"));
        CHECK(has_info(host.logs, "AGAIN 1297306700"));

        // The second call changed the style to the sprite alone, and the
        // script holds it once.
        const auto* record = map_test_style(table.data(), 0x4D53544Cu);
        CHECK(record && record->parent == safehouse && record->count == 1u);
        const auto* const sprite =
            static_cast<const vise::core::GameUiMapStyle::Component*>(record->components[0]);
        CHECK(sprite->vtable == &sprite_vtable && sprite->key == 0xD6D67A87u);
        CHECK(runtime.map_styles[0].holds == 1u);

        // Another script's style of the same name is its own; it can release
        // only its own holds, takes a name whole, and its holds go when the
        // script is removed without close_all.
        CHECK(dir.write("other.luau", R"(
            local GameUI = require("game_ui")
            local done = false
            vise.on_tick(function()
                if done then
                    return
                end
                done = true
                GameUI.update()
                local released = 0
                for hash = 0x4D53544C, 0x4D53548B do
                    if vise.gameui.map.style_remove(hash) == true then
                        released += 1
                    end
                end
                local mine = GameUI.map.style("vise_test", { sprite = 0x9386A142 })
                local _, nul = vise.gameui.map.style_add("vise\0test", {})
                vise.log("OTHER " .. tostring(mine) .. " " .. tostring(released) .. " "
                    .. tostring(nul))
                local empty, why = vise.gameui.map.style_add("", {})
                vise.log("EMPTY " .. tostring(empty) .. " " .. tostring(why))
            end)
        )"));
        for (int i = 0; i < 4; ++i)
            CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(has_info(host.logs, "OTHER 1297306701 0 invalid_arg"));
        CHECK(has_info(host.logs, "EMPTY false invalid_arg"));
        CHECK(map_test_style(table.data(), 0x4D53544Cu) == record);
        CHECK(runtime.map_styles[0].holds == 1u && runtime.map_styles[1].holds == 1u);
        CHECK(std::filesystem::remove(dir.path / "other.luau"));
        for (int i = 0; i < 4 && runtime.map_styles[1].holds != 0u; ++i)
            CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(runtime.map_styles[1].holds == 0u);
        CHECK(map_test_style(table.data(), 0x4D53544Du) == nullptr);
        CHECK(runtime.map_styles[0].holds == 1u);

        // The new version adds the style while it initializes, before the
        // old version's close_all; the style survives with the same hash.
        CHECK(dir.write("map.luau", R"(
            local GameUI = require("game_ui")
            local style = GameUI.map.style("vise_test", {
                sprite = 0xD6D67A87, sprite_color = 0xFF8000, frame_color = 0x203040,
            })
            vise.log("RELOADED " .. tostring(style))
            vise.on_unload(function()
                GameUI.close_all()
            end)
        )"));
        for (int i = 0; i < 4 && !has_info(host.logs, "RELOADED 1297306700"); ++i)
            CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(has_info(host.logs, "RELOADED 1297306700"));
        CHECK(host.logs.reload_failures == 0 && host.logs.unload_failures == 0);
        record = map_test_style(table.data(), 0x4D53544Cu);
        CHECK(record && record->count == 3u);
        const auto* const glyph = static_cast<const uint8_t*>(record->components[1]);
        uint32_t colour = 0u;
        std::memcpy(&colour, glyph + 0x10u, sizeof(colour));
        CHECK(glyph[8] == 0x08u && colour == 0x0080FFu);
        CHECK(runtime.map_styles[0].holds == 1u);

        // A version that changes the style and then fails to start leaves no
        // trace: the running version's look and holds as they were.
        const auto* const running = map_test_style(table.data(), 0x4D53544Cu);
        CHECK(dir.write("map.luau", R"(
            local GameUI = require("game_ui")
            assert(GameUI.map.style("vise_test", { sprite = 0x9386A142, sprite_color = 0x00FF00 }))
            assert(GameUI.map.style("candidate_only", {}))
            error("this version does not start")
        )"));
        std::filesystem::last_write_time(dir.path / "map.luau",
            std::filesystem::file_time_type::clock::now() + std::chrono::seconds(2), ec);
        for (int i = 0; i < 4 && host.logs.reload_failures == 0; ++i)
            CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.logs.reload_failures == 1);
        CHECK(host.logs.errors.back().find("this version does not start") != std::string::npos);
        CHECK(map_test_style(table.data(), 0x4D53544Cu) == running);
        CHECK(runtime.map_styles[0].holds == 1u);
        for (std::size_t i = 1; i < runtime.map_styles.size(); ++i)
            CHECK(runtime.map_styles[i].holds == 0u);

        CHECK(dir.write("map.luau", R"(
            local GameUI = require("game_ui")
            local style = assert(GameUI.map.style("vise_test", { sprite = 0x9386A142 }))
            assert(GameUI.map.remove_style("vise_test"))
            local removed, why = vise.gameui.map.style_remove(style)
            assert(removed == false and why == "not_found")
            error("reload rejected after removing style")
        )"));
        std::filesystem::last_write_time(dir.path / "map.luau",
            std::filesystem::file_time_type::clock::now() + std::chrono::seconds(4), ec);
        for (int i = 0; i < 4 && host.logs.reload_failures == 1; ++i)
            CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.logs.reload_failures == 2);
        CHECK(host.logs.errors.back().find("reload rejected after removing style") !=
              std::string::npos);
        CHECK(map_test_style(table.data(), 0x4D53544Cu) == running);
        CHECK(runtime.map_styles[0].holds == 1u);

        // Clearing the bridge releases map-style holds, and a stale facade entry
        // cannot remove a style acquired through a replacement bridge.
        CHECK(bind(nullptr) == VISE_OK);
        CHECK(runtime.map_styles[0].holds == 0u);
        CHECK(bind(api) == VISE_OK);
        CHECK(dir.write("map.luau", R"(
            local GameUI = require("game_ui")
            local style_a = assert(GameUI.map.style("vise_test", { sprite = 0x9386A142 }))
            local stage = 0
            vise.on_tick(function()
                stage += 1
                if stage == 2 then
                    local style_b = assert(vise.gameui.map.style_add("fresh_b", { sprite = 0x9386A142 }))
                    assert(style_b == style_a)
                    local ok, why = GameUI.map.remove_style("vise_test")
                    assert(ok == false and why == "game ui bridge changed")
                    vise.log("REBIND_OK")
                end
            end)
        )"));
        std::filesystem::last_write_time(dir.path / "map.luau",
            std::filesystem::file_time_type::clock::now() + std::chrono::seconds(6), ec);
        for (int i = 0; i < 4 && runtime.map_styles[0].holds == 0u; ++i)
            CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(bind(nullptr) == VISE_OK);
        auto runtime2_box = std::make_unique<vise::core::GameUiRuntime>();
        auto& runtime2 = *runtime2_box;
        runtime2.thread_ready = &map_test_thread;
        runtime2.game.map_style_table = reinterpret_cast<const uint8_t* const*>(globals.data());
        runtime2.game.map_sprite_vtable = &sprite_vtable;
        runtime2.game.map_colour_vtable = &colour_vtable;
        runtime2.map_symbols_ok = true;
        vise::core::game_ui_set_map_ready(runtime2, true);
        const auto* const api2 = vise::core::make_game_ui_api(runtime2);
        CHECK(bind(api2) == VISE_OK);
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(has_info(host.logs, "REBIND_OK"));
        CHECK(runtime2.map_styles[0].holds == 1u);

        // Removing the script gives the style back.
        CHECK(std::filesystem::remove(dir.path / "map.luau"));
        for (int i = 0; i < 4 && runtime2.map_styles[0].holds != 0u; ++i)
            CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(runtime2.map_styles[0].holds == 0u);
        CHECK(map_test_style(table.data(), 0x4D53544Cu) == nullptr);
        CHECK(bind(nullptr) == VISE_OK);
        CHECK(vise::core::game_ui_map_stop());
        vise::core::game_ui_set_map_ready(runtime, true);
    }

    // A full bridge without map support and older bridges without style/sprite
    // callbacks report map_styles/map_sprites as false and not_supported.
    CHECK(dir.write("map.luau", R"lua(
        local GameUI = require("game_ui")
        GameUI.update()
        local _, why = vise.gameui.map.style_add("old", {})
        local _, removed = vise.gameui.map.style_remove(0x4D53544C)
        local px = string.rep("\255\40\20\255", 4)
        local _, swhy = vise.gameui.map.sprite_add("old_spr", { rgba = px, width = 2, height = 2 })
        local _, srem = vise.gameui.map.sprite_remove(0x4D535052)
        local map_status = string.match(vise.gameui.status(), "map=(%a+)")
        vise.log("OLD " .. tostring(map_status) .. " " .. tostring(why) .. " "
            .. tostring(removed) .. " " .. tostring(GameUI.capabilities.map_styles) .. " "
            .. tostring(swhy) .. " " .. tostring(srem) .. " "
            .. tostring(GameUI.capabilities.map_sprites))
    )lua"));
    runtime.map_symbols_ok = false;
    vise::core::game_ui_set_map_ready(runtime, false);
    struct OldBridgeCase {
        std::size_t size;
        bool clear_styles;
        bool clear_sprite_remove;
        const char* expected;
    };
    for (const auto& tc : {
             OldBridgeCase{sizeof(vise_gameui_api_v1), false, false,
                           "OLD unavailable not_supported not_found false not_supported not_found false"},
             OldBridgeCase{offsetof(vise_gameui_api_v1, text_key), false, false,
                           "OLD unavailable not_supported not_supported false not_supported not_supported false"},
             OldBridgeCase{offsetof(vise_gameui_api_v1, map_style_add), false, false,
                           "OLD unavailable not_supported not_supported false not_supported not_supported false"},
             OldBridgeCase{sizeof(vise_gameui_api_v1), true, false,
                           "OLD unavailable not_supported not_supported false not_supported not_found false"},
             OldBridgeCase{offsetof(vise_gameui_api_v1, map_sprite_add), false, false,
                           "OLD unavailable not_supported not_found false not_supported not_supported false"},
             OldBridgeCase{sizeof(vise_gameui_api_v1), false, true,
                           "OLD unavailable not_supported not_found false not_supported not_supported false"},
         }) {
        std::vector<std::byte> old_table(tc.size);
        std::memcpy(old_table.data(), api, tc.size);
        const auto size32 = static_cast<uint32_t>(tc.size);
        std::memcpy(old_table.data() + offsetof(vise_gameui_api_v1, size), &size32,
                    sizeof(size32));
        if (tc.size == sizeof(vise_gameui_api_v1)) {
            auto* const tbl = reinterpret_cast<vise_gameui_api_v1*>(old_table.data());
            if (tc.clear_styles) {
                tbl->map_style_add = nullptr;
                tbl->map_style_remove = nullptr;
            }
            if (tc.clear_sprite_remove)
                tbl->map_sprite_remove = nullptr;
        }
        Host host;
        const auto bind = host.module.symbol<vise_luau_set_gameui_bridge_fn>(
            "vise_luau_set_gameui_bridge");
        CHECK(host.start());
        CHECK(bind(reinterpret_cast<const vise_gameui_api_v1*>(old_table.data())) == VISE_OK);
        CHECK(host.watch(dir.path) == VISE_OK);
        for (int i = 0; i < 4 && host.logs.infos.empty(); ++i)
            CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.logs.reload_failures == 0);
        CHECK(has_info(host.logs, tc.expected));
        CHECK(bind(nullptr) == VISE_OK);
    }

    // Custom blip sprites, shapes, size, reload rollback, and older bridge gating.
    {
        struct FakeTxd {
            alignas(8) std::array<uint8_t, 64> store{};
            alignas(8) std::array<uint8_t, 64> tex_slot{};
            alignas(8) std::array<uint8_t, 64> dict_pool[16]{};
            std::size_t dict_index = 0u;
        };
        static FakeTxd g_txd{};
        g_txd = {};
        vise::core::GameUiMapSpriteRecord model_primary{};
        vise::core::GameUiMapSpriteRecord model_second{};
        const uint32_t model_key = 0x9386A142u;
        const uint32_t model_second_key = 0x9386A143u;
        std::memcpy(model_primary.bytes.data() + 0x5Cu, &model_second_key, sizeof(model_second_key));
        alignas(16) std::array<uint8_t, 32> sprite_entries{};
        const void* const p0 = &model_primary;
        const void* const p1 = &model_second;
        std::memcpy(sprite_entries.data(), &model_key, sizeof(model_key));
        std::memcpy(sprite_entries.data() + 8u, &p0, sizeof(p0));
        std::memcpy(sprite_entries.data() + 16u, &model_second_key, sizeof(model_second_key));
        std::memcpy(sprite_entries.data() + 24u, &p1, sizeof(p1));
        alignas(8) std::array<uint8_t, 16> sprite_globals{};
        const uint8_t* const stable = sprite_entries.data();
        const uint16_t scount = 2u;
        std::memcpy(sprite_globals.data(), &stable, sizeof(stable));
        std::memcpy(sprite_globals.data() + 8u, &scount, sizeof(scount));

        auto sruntime_box = std::make_unique<vise::core::GameUiRuntime>();
        auto& sruntime = *sruntime_box;
        sruntime.thread_ready = &map_test_thread;
        sruntime.image_base = 0x140000000ull;
        const uint64_t store_vtable = sruntime.image_base + 0x61CF7C0ull;
        std::memcpy(g_txd.store.data(), &store_vtable, sizeof(store_vtable));
        sruntime.game.native_lock = g_txd.store.data();
        sruntime.game.lock = [](void*) {};
        sruntime.game.unlock = [](void*) {};
        sruntime.game.picture_store = g_txd.store.data();
        sruntime.game.key_exists = [](void*, uint64_t) { return false; };
        sruntime.game.create_texture = [](uint64_t, const void*, uint32_t, uint32_t, const void*,
                                          uint32_t, uint8_t, void*, uint64_t, void*) -> void* {
            return g_txd.tex_slot.data();
        };
        sruntime.game.allocate = [](uint64_t) -> void* {
            return g_txd.dict_pool[(g_txd.dict_index++) % 16].data();
        };
        sruntime.game.make_dictionary = [](void* d) -> void* { return d; };
        sruntime.game.add_texture = [](void*, uint32_t, void*) { return true; };
        sruntime.game.register_dictionary = [](void*, uint32_t* out_slot, uint64_t, void*) {
            *out_slot = 1u;
        };
        sruntime.game.release_texture = [](void*) {};
        sruntime.game.map_style_table = reinterpret_cast<const uint8_t* const*>(globals.data());
        sruntime.game.map_sprite_vtable = &sprite_vtable;
        sruntime.game.map_colour_vtable = &colour_vtable;
        sruntime.game.map_sprite_table =
            reinterpret_cast<const uint8_t* const*>(sprite_globals.data());
        sruntime.picture_ready.store(true, std::memory_order_release);
        sruntime.map_symbols_ok = true;
        sruntime.map_sprites_symbols_ok = true;
        sruntime.map_list_sprites_symbols_ok = true;
        sruntime.map_sizing_symbols_ok = true;
        vise::core::game_ui_set_map_ready(sruntime, true);
        vise::core::game_ui_set_map_sprites_ready(sruntime, true, true, true);
        sruntime.phone_ready = true;
        sruntime.phone_item_source_symbols_ok = true;
        sruntime.text_ready = true;
        sruntime.game.text_exists = &map_labels_title_has;
        sruntime.map_rows_symbols_ok = true;
        vise::core::game_ui_set_map_rows_ready(sruntime, true, false);
        const vise_gameui_api_v1* const sapi = vise::core::make_game_ui_api(sruntime);

        auto sruntime2_box = std::make_unique<vise::core::GameUiRuntime>();
        auto& sruntime2 = *sruntime2_box;
        sruntime2.thread_ready = &map_test_thread;
        sruntime2.image_base = 0x140000000ull;
        sruntime2.game = sruntime.game;
        sruntime2.picture_ready.store(true, std::memory_order_release);
        sruntime2.map_symbols_ok = true;
        sruntime2.map_sprites_symbols_ok = true;
        sruntime2.map_list_sprites_symbols_ok = true;
        sruntime2.map_sizing_symbols_ok = true;

        CHECK(dir.write("map.luau", R"lua(
            local GameUI = require("game_ui")
            GameUI.update()
            local px = string.rep("\255\40\20\255", 16)
            local spr, serr = GameUI.map.sprite("badge", {
                rgba = px, width = 4, height = 4,
                shape = "pin", fit = "inside", rim = 6, rim_color = 0xFFFFFF,
            })
            local row = assert(GameUI.map.row("pins", { label = "Pins" }))
            local st, sterr = GameUI.map.style("shaped", { sprite = spr, scale = 1.5, category = row })
            local _, why = vise.gameui.map.style_add("rounded", { size = 2.00000001 })
            vise.log("SIZE " .. tostring(why))
            local bad_both, berr = GameUI.map.sprite("bad", {
                rgba = px, width = 4, height = 4, shape = "circle", frame = "bank",
            })
            local bad_mask, merr = GameUI.map.sprite("bad_mask", {
                rgba = px, width = 4, height = 4, shape = "circle",
                mask_rgba = "junk", mask_width = 1, mask_height = 1,
            })
            local bad_frame_mask, fmerr = GameUI.map.sprite("bad_fmask", {
                rgba = px, width = 4, height = 4, frame = "safehouse", mask_rgba = "x",
            })
            vise.log("SPR " .. tostring(GameUI.capabilities.map_sprites) .. " " .. tostring(spr)
                .. " " .. tostring(serr) .. " " .. tostring(st) .. " " .. tostring(sterr)
                .. " " .. tostring(bad_both) .. " " .. tostring(berr ~= nil)
                .. " " .. tostring(bad_mask) .. " " .. tostring(merr ~= nil)
                .. " " .. tostring(bad_frame_mask) .. " " .. tostring(fmerr ~= nil))
            vise.on_unload(function() GameUI.close_all() end)
        )lua"));

        {
            Host host;
            const auto bind = host.module.symbol<vise_luau_set_gameui_bridge_fn>(
                "vise_luau_set_gameui_bridge");
            CHECK(host.start());
            CHECK(bind(sapi) == VISE_OK);
            CHECK(host.watch(dir.path) == VISE_OK);
            for (int i = 0; i < 4 && !has_info(host.logs, "SPR native 1297305682 nil 1297306700 nil nil true nil true nil true"); ++i)
                CHECK(host.core.dispatch(0.25) == VISE_OK);
            CHECK(has_info(host.logs, "SPR native 1297305682 nil 1297306700 nil nil true nil true nil true"));
            CHECK(has_info(host.logs, "SIZE invalid_arg"));
            CHECK(sruntime.map_sprites[0].holds == 1u);
            const auto* const pin_active = sruntime.map_sprite_active[0].load();
            CHECK(pin_active != nullptr && pin_active->has_list);
            const auto pin = pin_active->primary.bytes;
            const auto list = pin_active->list_primary.bytes;
            const auto* const style = sruntime.map_records[0].load();
            CHECK(style && style->scale == 1.5f && style->category_key == 0x4D524F57u &&
                  style->sprite_key == 0x4D535052u);

            // Candidate mutating sprite to circle, releasing it to 0 holds, then failing reload
            // restores the previous immutable pin revision with zero extra textures.
            CHECK(dir.write("map.luau", R"lua(
                local GameUI = require("game_ui")
                local px = string.rep("\20\200\40\255", 16)
                local h = assert(vise.gameui.map.sprite_add("badge", {
                    rgba = px, width = 4, height = 4, shape = "circle",
                }))
                assert(vise.gameui.map.sprite_remove(h))
                error("sprite candidate rejected")
            )lua"));
            std::filesystem::last_write_time(dir.path / "map.luau",
                std::filesystem::file_time_type::clock::now() + std::chrono::seconds(8), ec);
            const std::size_t dicts_before_fail = g_txd.dict_index;
            for (int i = 0; i < 4 && host.logs.reload_failures == 0; ++i)
                CHECK(host.core.dispatch(0.25) == VISE_OK);
            CHECK(host.logs.reload_failures == 1);
            CHECK(host.logs.errors.back().find("sprite candidate rejected") != std::string::npos);
            CHECK(sruntime.map_sprites[0].holds == 1u);
            const auto* const restored = sruntime.map_sprite_active[0].load();
            CHECK(restored == pin_active);
            CHECK(restored->primary.bytes == pin && restored->list_primary.bytes == list);
            // Only the candidate's circle baked a new texture; rollback created none.
            CHECK(g_txd.dict_index == dicts_before_fail + 1u);

            // Rebind with a live sprite and reuse its hash: the stale facade entry
            // must reject removal and leave the replacement bridge's hold intact.
            CHECK(dir.write("map.luau", R"lua(
                local GameUI = require("game_ui")
                local px = string.rep("\255\40\20\255", 16)
                local sprite_a = assert(GameUI.map.sprite("badge", {
                    rgba = px, width = 4, height = 4, shape = "circle",
                }))
                local stage = 0
                vise.on_tick(function()
                    stage += 1
                    if stage == 1 then
                        vise.log("SPR_STAGE1 " .. tostring(sprite_a))
                    elseif stage == 2 then
                        local sprite_b = assert(vise.gameui.map.sprite_add("fresh_b", {
                            rgba = px, width = 4, height = 4, shape = "circle",
                        }))
                        assert(sprite_b == sprite_a)
                        local ok, why = GameUI.map.remove_sprite("badge")
                        assert(ok == false and why == "game ui bridge changed")
                        vise.log("SPR_REBIND_OK")
                    elseif stage == 3 then
                        GameUI.update()
                        vise.log("SPR_CAP " .. tostring(GameUI.capabilities.map_styles) .. " "
                            .. tostring(GameUI.capabilities.map_sprites))
                    end
                end)
            )lua"));
            std::filesystem::last_write_time(dir.path / "map.luau",
                std::filesystem::file_time_type::clock::now() + std::chrono::seconds(16), ec);
            for (int i = 0; i < 6 && !has_info(host.logs, "SPR_STAGE1 1297305682"); ++i)
                CHECK(host.core.dispatch(0.25) == VISE_OK);
            CHECK(has_info(host.logs, "SPR_STAGE1 1297305682"));

            CHECK(bind(nullptr) == VISE_OK);
            CHECK(vise::core::game_ui_map_rows_stop());
            CHECK(vise::core::game_ui_map_sprites_stop());
            CHECK(vise::core::game_ui_map_stop());
            vise::core::game_ui_set_map_ready(sruntime2, true);
            vise::core::game_ui_set_map_sprites_ready(sruntime2, true, true, true);
            const vise_gameui_api_v1* const sapi2 = vise::core::make_game_ui_api(sruntime2);
            CHECK(bind(sapi2) == VISE_OK);
            CHECK(host.core.dispatch(0.25) == VISE_OK);
            CHECK(has_info(host.logs, "SPR_REBIND_OK"));
            CHECK(sruntime2.map_sprites[0].holds == 1u);

            // Picture store fault flips GameUI.capabilities.map_sprites to false on next update
            // while GameUI.capabilities.map_styles stays "native".
            sruntime2.picture_ready.store(false, std::memory_order_release);
            sruntime2.picture_disabled.store(true, std::memory_order_release);
            CHECK(host.core.dispatch(0.25) == VISE_OK);
            CHECK(has_info(host.logs, "SPR_CAP native false"));

            // Removing script releases remaining holds cleanly.
            CHECK(std::filesystem::remove(dir.path / "map.luau"));
            for (int i = 0; i < 4 && sruntime2.map_sprites[0].holds != 0u; ++i)
                CHECK(host.core.dispatch(0.25) == VISE_OK);
            CHECK(sruntime2.map_styles[0].holds == 0u);
            CHECK(sruntime2.map_sprites[0].holds == 0u);

            // sprite_swap: a script swaps title sprites for its own; a failed reload puts the
            // running version's swaps back; a reload keeps only the swaps the new version
            // made; unloading puts the title's sprites back.
            sruntime2.picture_disabled.store(false, std::memory_order_release);
            sruntime2.picture_ready.store(true, std::memory_order_release);
            constexpr uint32_t emoji_01 = 0x21E7915Eu; // joaat("BLIP_EMOJI_TEMPERAMENT_01")
            constexpr uint32_t emoji_02 = 0x579CFCC8u;
            constexpr uint32_t emoji_04 = 0x772E3BDEu;
            const auto swapped_to = [&](uint32_t stock) -> uint32_t {
                for (const auto& entry : sruntime2.map_sprite_swaps) {
                    const uint64_t value = entry.load();
                    if (value != 0u && static_cast<uint32_t>(value >> 32) == stock)
                        return static_cast<uint32_t>(value);
                }
                return 0u;
            };
            CHECK(dir.write("swap.luau", R"lua(
                local GameUI = require("game_ui")
                GameUI.update()
                local px = string.rep("\255\40\20\255", 16)
                local face = assert(GameUI.map.sprite("face", {
                    rgba = px, width = 4, height = 4, frame = "none",
                }))
                local _, e1 = vise.gameui.map.sprite_swap("BLIP_EMOJI_TEMPERAMENT_01", face + 1)
                local _, e2 = vise.gameui.map.sprite_swap(0, face)
                local _, e3 = vise.gameui.map.sprite_swap("BLIP_EMOJI_TEMPERAMENT_02")
                local _, e4 = GameUI.map.swap_sprite("BLIP_EMOJI_TEMPERAMENT_01", "nope")
                assert(GameUI.map.swap_sprite("BLIP_EMOJI_TEMPERAMENT_01", "face"))
                assert(vise.gameui.map.sprite_swap(0x579CFCC8, face))
                vise.log("SWAP " .. tostring(GameUI.capabilities.map_sprite_swaps) .. " "
                    .. tostring(e1) .. " " .. tostring(e2) .. " " .. tostring(e3) .. " "
                    .. tostring(e4 ~= nil))
            )lua"));
            const char* const swap_line = "SWAP native not_found invalid_arg not_found true";
            for (int i = 0; i < 6 && !has_info(host.logs, swap_line); ++i)
                CHECK(host.core.dispatch(0.25) == VISE_OK);
            CHECK(has_info(host.logs, swap_line));
            const uint32_t face_key = swapped_to(emoji_01);
            CHECK(face_key - 0x4D535052u < 64u && swapped_to(emoji_02) == face_key);
            const auto* const face_active = sruntime2.map_sprite_active[face_key - 0x4D535052u].load();
            CHECK(face_active != nullptr &&
                  vise::core::game_ui_map_sprite_lookup_from(emoji_01, 0u) == &face_active->primary);

            CHECK(dir.write("swap.luau", R"lua(
                local px = string.rep("\20\200\40\255", 16)
                local f2 = assert(vise.gameui.map.sprite_add("face2", {
                    rgba = px, width = 4, height = 4, frame = "none",
                }))
                assert(vise.gameui.map.sprite_swap("BLIP_EMOJI_TEMPERAMENT_01", f2))
                assert(vise.gameui.map.sprite_swap(0x772E3BDE, f2))
                error("swap candidate rejected")
            )lua"));
            std::filesystem::last_write_time(dir.path / "swap.luau",
                std::filesystem::file_time_type::clock::now() + std::chrono::seconds(24), ec);
            const unsigned failures_before_swap = host.logs.reload_failures;
            for (int i = 0; i < 4 && host.logs.reload_failures == failures_before_swap; ++i)
                CHECK(host.core.dispatch(0.25) == VISE_OK);
            CHECK(host.logs.reload_failures == failures_before_swap + 1u);
            CHECK(swapped_to(emoji_01) == face_key && swapped_to(emoji_02) == face_key);
            CHECK(swapped_to(emoji_04) == 0u);

            CHECK(dir.write("swap.luau", R"lua(
                local GameUI = require("game_ui")
                GameUI.update()
                local px = string.rep("\255\40\20\255", 16)
                assert(GameUI.map.sprite("face", { rgba = px, width = 4, height = 4, frame = "none" }))
                assert(GameUI.map.swap_sprite("BLIP_EMOJI_TEMPERAMENT_02", "face"))
                vise.on_unload(function() GameUI.close_all() end)
                vise.log("SWAP_V3")
            )lua"));
            std::filesystem::last_write_time(dir.path / "swap.luau",
                std::filesystem::file_time_type::clock::now() + std::chrono::seconds(32), ec);
            for (int i = 0; i < 6 && !has_info(host.logs, "SWAP_V3"); ++i)
                CHECK(host.core.dispatch(0.25) == VISE_OK);
            CHECK(has_info(host.logs, "SWAP_V3"));
            CHECK(swapped_to(emoji_01) == 0u);
            CHECK(swapped_to(emoji_02) == face_key);

            CHECK(dir.write("swap_other.luau", R"lua(
                local px = string.rep("\20\200\40\255", 16)
                local other = assert(vise.gameui.map.sprite_add("face-other", {
                    rgba = px, width = 4, height = 4, frame = "none",
                }))
                assert(vise.gameui.map.sprite_swap(0x579CFCC8, other))
            )lua"));
            for (int i = 0; i < 6 && swapped_to(emoji_02) == face_key; ++i)
                CHECK(host.core.dispatch(0.25) == VISE_OK);
            const uint32_t other_key = swapped_to(emoji_02);
            CHECK(other_key != face_key && other_key - 0x4D535052u < 64u);

            CHECK(std::filesystem::remove(dir.path / "swap.luau"));
            for (int i = 0; i < 4 && sruntime2.map_sprites[face_key - 0x4D535052u].holds != 0u; ++i)
                CHECK(host.core.dispatch(0.25) == VISE_OK);
            CHECK(sruntime2.map_sprites[face_key - 0x4D535052u].holds == 0u);
            CHECK(swapped_to(emoji_02) == other_key);

            CHECK(std::filesystem::remove(dir.path / "swap_other.luau"));
            for (int i = 0; i < 4 && swapped_to(emoji_02) != 0u; ++i)
                CHECK(host.core.dispatch(0.25) == VISE_OK);
            CHECK(swapped_to(emoji_02) == 0u);
            CHECK(bind(nullptr) == VISE_OK);
        }

        // Even when the core reports map=ready and map_sprites=ready, a bridge missing
        // map_sprite_remove or truncated before map_sprite_add must report map_sprites=false.
        sruntime2.picture_ready.store(true, std::memory_order_release);
        sruntime2.picture_disabled.store(false, std::memory_order_release);
        vise::core::game_ui_set_map_sprites_ready(sruntime2, true, true, true);
        const vise_gameui_api_v1* const ready_api = vise::core::make_game_ui_api(sruntime2);
        CHECK(dir.write("map.luau", R"lua(
            local GameUI = require("game_ui")
            GameUI.update()
            local px = string.rep("\255\40\20\255", 4)
            local _, swhy = vise.gameui.map.sprite_add("nope", { rgba = px, width = 2, height = 2 })
            local _, srem = vise.gameui.map.sprite_remove(0x4D535052)
            vise.log("PARTIAL " .. tostring(GameUI.capabilities.map_styles) .. " "
                .. tostring(GameUI.capabilities.map_sprites) .. " " .. tostring(swhy) .. " "
                .. tostring(srem))
        )lua"));
        for (const bool truncate : {true, false}) {
            const std::size_t sz =
                truncate ? offsetof(vise_gameui_api_v1, map_sprite_add) : sizeof(vise_gameui_api_v1);
            std::vector<std::byte> partial(sz);
            std::memcpy(partial.data(), ready_api, sz);
            const auto sz32 = static_cast<uint32_t>(sz);
            std::memcpy(partial.data() + offsetof(vise_gameui_api_v1, size), &sz32, sizeof(sz32));
            if (!truncate)
                reinterpret_cast<vise_gameui_api_v1*>(partial.data())->map_sprite_remove = nullptr;
            Host phost;
            const auto pbind = phost.module.symbol<vise_luau_set_gameui_bridge_fn>(
                "vise_luau_set_gameui_bridge");
            CHECK(phost.start());
            CHECK(pbind(reinterpret_cast<const vise_gameui_api_v1*>(partial.data())) == VISE_OK);
            CHECK(phost.watch(dir.path) == VISE_OK);
            for (int i = 0; i < 4 && phost.logs.infos.empty(); ++i)
                CHECK(phost.core.dispatch(0.25) == VISE_OK);
            CHECK(has_info(phost.logs, "PARTIAL native false not_supported not_supported"));
            CHECK(pbind(nullptr) == VISE_OK);
        }

        // #7: Failed release of the previous hold on sprite replacement stays tracked and is
        // retried on remove_sprite / close_all instead of leaking a hold.
        {
            static vise_status_t (VISE_CALL* g_real_sprite_remove)(void*, uint32_t) = nullptr;
            static int g_fail_remove_once = 0;
            g_real_sprite_remove = ready_api->map_sprite_remove;
            g_fail_remove_once = 1;
            vise_gameui_api_v1 flaky_api = *ready_api;
            flaky_api.map_sprite_remove = [](void* ctx, uint32_t sprite) -> vise_status_t {
                if (g_fail_remove_once > 0) {
                    --g_fail_remove_once;
                    return VISE_ERR_UNAVAILABLE;
                }
                return g_real_sprite_remove(ctx, sprite);
            };
            CHECK(dir.write("map.luau", R"lua(
                local GameUI = require("game_ui")
                local px = string.rep("\255\40\20\255", 16)
                local ran = false
                vise.on_tick(function()
                    if ran then return end
                    ran = true
                    assert(GameUI.map.sprite("flaky", {
                        rgba = px, width = 4, height = 4, shape = "circle",
                    }))
                    -- Replacement triggers one failed release of the previous hold.
                    assert(GameUI.map.sprite("flaky", {
                        rgba = px, width = 4, height = 4, shape = "pin",
                    }))
                    -- remove_sprite must retire both the current hold and the failed old hold.
                    local ok, err = GameUI.map.remove_sprite("flaky")
                    assert(ok == true and err == nil, tostring(err))
                    vise.log("FLAKY_OK")
                end)
            )lua"));
            Host fhost;
            const auto fbind = fhost.module.symbol<vise_luau_set_gameui_bridge_fn>(
                "vise_luau_set_gameui_bridge");
            CHECK(fhost.start());
            CHECK(fbind(&flaky_api) == VISE_OK);
            CHECK(fhost.watch(dir.path) == VISE_OK);
            for (int i = 0; i < 4 && !has_info(fhost.logs, "FLAKY_OK"); ++i)
                CHECK(fhost.core.dispatch(0.25) == VISE_OK);
            CHECK(has_info(fhost.logs, "FLAKY_OK"));
            CHECK(g_fail_remove_once == 0);
            for (const auto& entry : sruntime2.map_sprites)
                CHECK(entry.holds == 0u);
            CHECK(fbind(nullptr) == VISE_OK);
        }

        // #8: close_all defers releasing a custom sprite hold while a blip using it (directly or
        // via a style) is queued in `leaving`, releases that captured hold once the queued blip
        // disappears, and does not remove a later replacement registered under the same name.
        {
            MapPointsTitle blip_title{};
            vise::core::NativeRegistry blip_reg;
            CHECK(blip_reg.register_native(0x09692FFDAAB262ACULL, map_points_add, &blip_title,
                                           "MAP::BLIP_ADD_FOR_COORDS") == VISE_OK);
            CHECK(blip_reg.register_native(0xB8555AB50D3C3625ULL, map_points_remove, &blip_title,
                                           "MAP::REMOVE_BLIP") == VISE_OK);
            CHECK(blip_reg.register_native(0xBF7F4C4E327D05E8ULL, map_points_exists, &blip_title,
                                           "MAP::DOES_BLIP_EXIST") == VISE_OK);
            CHECK(blip_reg.register_native(0x684259FCDFE3CE68ULL, map_points_coords, &blip_title,
                                           "MAP::GET_BLIP_COORDS") == VISE_OK);
            CHECK(blip_reg.register_native(0xF812ADA38B08B2CDULL, map_points_true, &blip_title,
                                           "MAP::SET_BLIP_SPRITE") == VISE_OK);
            CHECK(dir.write("map.luau", R"lua(
                local GameUI = require("game_ui")
                local px = string.rep("\255\40\20\255", 16)
                local stage = 0
                vise.on_tick(function()
                    stage += 1
                    if stage == 1 then
                        local spr = assert(GameUI.map.sprite("queued_spr", {
                            rgba = px, width = 4, height = 4, shape = "circle",
                        }))
                        local st = assert(GameUI.map.style("queued_st", { sprite = spr }))
                        assert(GameUI.blip({ coords = { 7, 8, 9 }, style = st }))
                        vise.log("Q_STAGE1")
                    elseif stage == 2 then
                        -- Different game script owns the tick: blip stays queued in `leaving`.
                        GameUI.close_all()
                        vise.log("Q_STAGE2")
                    elseif stage == 3 then
                        -- Register a fresh replacement under the same name while old blip is queued.
                        assert(GameUI.map.sprite("queued_spr", {
                            rgba = px, width = 4, height = 4, shape = "pin",
                        }))
                        vise.log("Q_STAGE3")
                    elseif stage == 4 then
                        -- Original game script owns the tick: retry_removals drops the blip and
                        -- releases only the deferred old hold, keeping the replacement intact.
                        GameUI.update()
                        vise.log("Q_STAGE4")
                    elseif stage == 5 then
                        assert(GameUI.map.remove_sprite("queued_spr"))
                        vise.log("Q_STAGE5")
                    end
                end)
            )lua"));
            Host qhost;
            qhost.core.set_native_registry(&blip_reg);
            const auto qbind = qhost.module.symbol<vise_luau_set_gameui_bridge_fn>(
                "vise_luau_set_gameui_bridge");
            CHECK(qhost.start());
            CHECK(qbind(ready_api) == VISE_OK);
            CHECK(qhost.watch(dir.path) == VISE_OK);

            auto queued_holds = [&sruntime2]() -> uint32_t {
                for (const auto& entry : sruntime2.map_sprites) {
                    if (entry.name.find("queued_spr") != std::string::npos)
                        return entry.holds;
                }
                return 0u;
            };
            for (int i = 0; i < 4 && !has_info(qhost.logs, "Q_STAGE1"); ++i)
                CHECK(qhost.core.dispatch(0.25) == VISE_OK);
            CHECK(has_info(qhost.logs, "Q_STAGE1"));
            CHECK(blip_title.live.size() == 1u && queued_holds() == 1u);

            // Stage 2 under script 2: blip remains alive and sprite hold stays deferred at 1.
            blip_title.script = 2u;
            CHECK(qhost.core.dispatch(0.25) == VISE_OK);
            CHECK(has_info(qhost.logs, "Q_STAGE2"));
            CHECK(blip_title.live.size() == 1u && queued_holds() == 1u);

            // Stage 3: new hold under same name raises holds to 2.
            CHECK(qhost.core.dispatch(0.25) == VISE_OK);
            CHECK(has_info(qhost.logs, "Q_STAGE3"));
            CHECK(queued_holds() == 2u);

            // Stage 4 back under script 1: queued blip removed, deferred old hold released (2 -> 1).
            blip_title.script = 1u;
            CHECK(qhost.core.dispatch(0.25) == VISE_OK);
            CHECK(has_info(qhost.logs, "Q_STAGE4"));
            CHECK(blip_title.live.empty() && queued_holds() == 1u);

            // Stage 5: removing the replacement drops holds to 0.
            CHECK(qhost.core.dispatch(0.25) == VISE_OK);
            CHECK(has_info(qhost.logs, "Q_STAGE5"));
            CHECK(queued_holds() == 0u);
            CHECK(qbind(nullptr) == VISE_OK);
        }
        CHECK(vise::core::game_ui_map_sprites_stop());
        CHECK(vise::core::game_ui_map_stop());
    }

    // A bridge ending right after map_sprite_remove keeps styles and sprites and reports map_rows not_supported.
    {
        runtime.map_symbols_ok = true;
        runtime.map_sprites_symbols_ok = true;
        runtime.picture_ready = true;
        runtime.map_rows_symbols_ok = true;
        runtime.phone_ready = true;
        runtime.phone_item_source_symbols_ok = true;
        runtime.text_ready = true;
        vise::core::game_ui_set_map_ready(runtime, true);
        vise::core::game_ui_set_map_sprites_ready(runtime, true, true, true);
        vise::core::game_ui_set_map_rows_ready(runtime, true, false);
        const std::size_t pre_row_size =
            offsetof(vise_gameui_api_v1, map_sprite_remove) + sizeof(api->map_sprite_remove);
        std::vector<std::byte> pre_row_table(pre_row_size);
        std::memcpy(pre_row_table.data(), api, pre_row_size);
        const auto size32 = static_cast<uint32_t>(pre_row_size);
        std::memcpy(pre_row_table.data() + offsetof(vise_gameui_api_v1, size), &size32,
                    sizeof(size32));
        CHECK(dir.write("map.luau", R"lua(
            local GameUI = require("game_ui")
            GameUI.update()
            local sid, serr = vise.gameui.map.style_add("pre_row_style", { sprite = 0x9386A142 })
            local _, rerr = vise.gameui.map.row_add("pre_row", { label = "No" })
            local _, rmerr = vise.gameui.map.row_remove(0x4D524F57)
            assert(GameUI.capabilities.map_sprites == "native")
            assert(type(sid) == "number" and serr == nil)
            assert(vise.gameui.map.style_remove(sid))
            vise.log("PREROW " .. tostring(rerr) .. " " .. tostring(rmerr) .. " "
                .. tostring(GameUI.capabilities.map_styles) .. " " .. tostring(GameUI.capabilities.map_rows))
        )lua"));
        Host host;
        const auto bind = host.module.symbol<vise_luau_set_gameui_bridge_fn>(
            "vise_luau_set_gameui_bridge");
        CHECK(host.start());
        CHECK(bind(reinterpret_cast<const vise_gameui_api_v1*>(pre_row_table.data())) == VISE_OK);
        CHECK(host.watch(dir.path) == VISE_OK);
        for (int i = 0; i < 4 && host.logs.infos.empty(); ++i)
            CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.logs.reload_failures == 0);
        CHECK(has_info(host.logs, "PREROW not_supported not_supported native false"));
        CHECK(bind(nullptr) == VISE_OK);
        CHECK(vise::core::game_ui_map_rows_stop());
        CHECK(vise::core::game_ui_map_sprites_stop());
        CHECK(vise::core::game_ui_map_stop());
    }

    // Pause-map filter rows, nested groups, category-bound styles, and failed reload rollback.
    {
        auto row_rt_box = std::make_unique<vise::core::GameUiRuntime>();
        auto& row_rt = *row_rt_box;
        row_rt.thread_ready = &map_test_thread;
        int cat_vtable = 0;
        row_rt.game.map_style_table = reinterpret_cast<const uint8_t* const*>(globals.data());
        row_rt.game.map_sprite_vtable = &sprite_vtable;
        row_rt.game.map_category_vtable = &cat_vtable;
        row_rt.game.map_colour_vtable = &colour_vtable;
        row_rt.game.text_exists = &map_labels_title_has;
        row_rt.map_symbols_ok = true;
        row_rt.phone_symbols_ok = true;
        row_rt.phone_item_source_symbols_ok = true;
        row_rt.phone_ready.store(true, std::memory_order_release);
        row_rt.text_ready.store(true, std::memory_order_release);
        row_rt.map_rows_symbols_ok = true;
        vise::core::game_ui_set_map_ready(row_rt, true);
        vise::core::game_ui_set_map_rows_ready(row_rt, true, false);
        const auto* const row_api = vise::core::make_game_ui_api(row_rt);

        CHECK(dir.write("map.luau", R"(
            local GameUI = require("game_ui")
            GameUI.update()
            assert(GameUI.capabilities.map_rows == "native")
            local parent_id, perr = GameUI.map.row("spots", { label = "Spots" })
            assert(parent_id ~= nil and perr == nil)
            local child_id, cerr = vise.gameui.map.row_add("shapes", { label = "Shapes", parent = parent_id })
            assert(child_id ~= nil and cerr == nil)
            assert(GameUI.map.row("shared", { label = "Shared", parent = parent_id }))
            for i = 1, 6 do
                assert(vise.gameui.map.row_add("top" .. i, { label = "Top" }))
            end
            local bad_child, berr = GameUI.map.row("bad_img", { label = "Bad", parent = parent_id, image = "a.png" })
            assert(bad_child == nil and berr ~= nil)
            local bad_glyph, gerr = GameUI.map.row("bad_glyph", { label = "Bad", glyph = true })
            assert(bad_glyph == nil and gerr ~= nil)
            local style_id, serr = GameUI.map.style("shape_pin", { sprite = 0x9386A142, category = child_id })
            assert(style_id ~= nil and serr == nil)
            vise.on_unload(function(reason)
                if reason == "reload" then
                    vise.gameui.map.row_add("spots", { label = "Retired" })
                end
            end)
            vise.log("ROW_OK " .. tostring(parent_id) .. " " .. tostring(child_id) .. " " .. tostring(style_id))
        )"));

        Host host;
        const auto bind = host.module.symbol<vise_luau_set_gameui_bridge_fn>(
            "vise_luau_set_gameui_bridge");
        CHECK(host.start());
        CHECK(bind(row_api) == VISE_OK);
        CHECK(host.watch(dir.path) == VISE_OK);
        for (int i = 0; i < 4 && !has_info(host.logs, "ROW_OK 1297239895 1297239896 1297306700"); ++i)
            CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(has_info(host.logs, "ROW_OK 1297239895 1297239896 1297306700"));
        CHECK(row_rt.map_rows[0].holds == 1u && row_rt.map_rows[0].label == "Spots");
        CHECK(row_rt.map_rows[1].holds == 1u && row_rt.map_rows[1].label == "Shapes" &&
              row_rt.map_rows[1].parent == 0x4D524F57u);
        CHECK(row_rt.map_styles[0].holds == 1u);

        // Failed reload that promotes the child row, attaches a candidate-only grandchild,
        // mutates the style, and errors must release the grandchild first and restore the running state.
        CHECK(dir.write("map.luau", R"(
            local GameUI = require("game_ui")
            local spots = assert(GameUI.map.row("spots", { label = "Spots" }))
            assert(GameUI.map.row("top1", { label = "Moved", parent = spots }))
            assert(GameUI.map.row("top2", { label = "Moved", parent = spots }))
            local temporary = assert(GameUI.map.row("temporary", { label = "Temporary" }))
            assert(GameUI.map.row("shared", { label = "Moved", parent = temporary }))
            local promoted = assert(GameUI.map.row("shapes", { label = "Promoted Shapes" }))
            assert(GameUI.map.row("top1", { label = "Moved", parent = promoted }))
            assert(GameUI.map.row("top2", { label = "Moved", parent = promoted }))
            assert(GameUI.map.row("spots", { label = "Moved", parent = promoted }))
            assert(GameUI.map.row("top1", { label = "Top" }))
            local grandchild = assert(GameUI.map.row("grandchild", { label = "Grandchild", parent = promoted }))
            assert(GameUI.map.style("shape_pin", { sprite = 0x8A7166BC, category = grandchild }))
            error("reject promoted map row reload")
        )"));
        std::filesystem::last_write_time(dir.path / "map.luau",
            std::filesystem::file_time_type::clock::now() + std::chrono::seconds(8), ec);
        for (int i = 0; i < 4 && host.logs.reload_failures == 0; ++i)
            CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.logs.reload_failures == 1);
        CHECK(host.logs.errors.back().find("reject promoted map row reload") != std::string::npos);
        CHECK(row_rt.map_rows[0].holds == 1u && row_rt.map_rows[0].label == "Spots");
        CHECK(row_rt.map_rows[1].holds == 1u && row_rt.map_rows[1].label == "Shapes" &&
              row_rt.map_rows[1].parent == 0x4D524F57u);
        CHECK(row_rt.map_rows[2].parent == 0x4D524F57u);
        CHECK(row_rt.map_rows[3].parent == 0u && row_rt.map_rows[4].parent == 0u);
        CHECK(row_rt.map_rows[9].holds == 0u && row_rt.map_rows[10].holds == 0u);
        CHECK(row_rt.map_styles[0].holds == 1u);
        const auto* restored_record = row_rt.map_records[0].load(std::memory_order_acquire);
        CHECK(restored_record != nullptr && restored_record->sprite_key == 0x9386A142u &&
              restored_record->category_key == 0x4D524F58u);

        CHECK(dir.write("map.luau", R"(
            local map = require("game_ui").map
            local spots = assert(map.row("spots", { label = "Spots" }))
            local parent
            for i = 1, 6 do
                assert(map.row("top" .. i, { label = "Moved", parent = spots }))
                parent = assert(map.row("new" .. i, { label = "New" }))
                assert(map.row("top" .. i, { label = "Moved", parent = parent }))
            end
            assert(map.row("shapes", { label = "Moved", parent = parent }))
            assert(map.row("shared", { label = "Moved", parent = parent }))
            assert(map.row("spots", { label = "Moved", parent = parent }))
            parent = assert(map.row("new7", { label = "New" }))
            assert(map.row("spots", { label = "Moved", parent = parent }))
            error("reject all new parents")
        )"));
        std::filesystem::last_write_time(dir.path / "map.luau",
            std::filesystem::file_time_type::clock::now() + std::chrono::seconds(12), ec);
        for (int i = 0; i < 4 && host.logs.reload_failures == 1; ++i)
            CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.logs.errors.back().find("reject all new parents") != std::string::npos);
        CHECK(row_rt.map_rows[0].parent == 0u);

        CHECK(dir.write("map.luau", R"(
            local map = require("game_ui").map
            local spots = assert(map.row("spots", { label = "Spots" }))
            assert(map.row("top1", { label = "Moved", parent = spots }))
            local shapes = assert(map.row("shapes", { label = "Promoted" }))
            assert(map.row("top1", { label = "Moved", parent = shapes }))
            assert(map.remove_row("top1"))
            assert(map.remove_row("shapes"))
            vise.log("ROWS_REPLACED")
        )"));
        std::filesystem::last_write_time(dir.path / "map.luau",
            std::filesystem::file_time_type::clock::now() + std::chrono::seconds(16), ec);
        for (int i = 0; i < 4 && !has_info(host.logs, "ROWS_REPLACED"); ++i)
            CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(has_info(host.logs, "ROWS_REPLACED"));
        CHECK(row_rt.map_rows[0].label == "Spots");
        CHECK(row_rt.map_rows[1].holds == 0u);

        CHECK(std::filesystem::remove(dir.path / "map.luau"));
        for (int i = 0; i < 4 && (row_rt.map_rows[0].holds != 0u || row_rt.map_styles[0].holds != 0u); ++i)
            CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(row_rt.map_styles[0].holds == 0u);
        CHECK(row_rt.map_rows[0].holds == 0u && row_rt.map_rows[1].holds == 0u);
        CHECK(bind(nullptr) == VISE_OK);
        CHECK(vise::core::game_ui_map_rows_stop());
        CHECK(vise::core::game_ui_map_stop());
    }

    std::string facade;
    CHECK(read_file_text(lib / "game_ui.luau", facade));
    CHECK(dir.write("lib/plain.luau", R"(
        local provider = { holds = 0, busy = true }
        function provider.map_row_add()
            provider.holds += 1
            return 1
        end
        function provider.map_row_remove()
            if provider.busy then
                provider.busy = false
                return false, "busy"
            end
            provider.holds -= 1
            return true
        end
        return provider
    )"));
    const std::string shim = "local vise = setmetatable({ gameui = require(\"plain\") }, { __index = vise })\n";
    CHECK(dir.write("lib/game_ui.luau", shim + facade));
    CHECK(dir.write("map.luau", R"(
        local map = require("game_ui").map
        assert(map.row("spots", { label = "Spots" }))
        assert(map.row("spots", { label = "Updated" }))
        assert(map.remove_row("spots"))
        vise.log("remaining holds " .. require("plain").holds)
    )"));
    Host host;
    CHECK(host.start());
    CHECK(host.watch(dir.path) == VISE_OK);
    for (int i = 0; i < 4 && host.logs.infos.empty(); ++i)
        CHECK(host.core.dispatch(0.25) == VISE_OK);
    CHECK(has_info(host.logs, "remaining holds 0"));
    return true;
}

} // namespace

bool contains_line(const std::vector<std::string>& lines, std::string_view text)
{
    return std::any_of(lines.begin(), lines.end(), [text](const std::string& line) {
        return line.find(text) != std::string::npos;
    });
}

// Runtime errors say what failed, where, and how to recover.
bool error_messages_tests()
{
    // Part 1: DirectoryWatch counts every loadable script past max_scripts, and stops at the
    // entry limit, so the plugin can say which limit was hit.
    {
        TempDir dir("unit-dw-limits");
        CHECK(!dir.path.empty());
        CHECK(dir.write("a.luau", "return 1\n"));
        CHECK(dir.write("b.luau", "return 2\n"));
        CHECK(dir.write("c.luau", "return 3\n"));

        vise::luau::DirectoryWatch watch(dir.path, 2u);
        CHECK(watch.poll(0.25) == nullptr);
        CHECK(watch.unavailable_reason() == vise::luau::DirectoryWatch::Unavailable::too_many_scripts);
        CHECK(watch.scripts_found() == 3u);

        std::filesystem::remove(dir.path / "c.luau");
        CHECK(watch.poll(0.25) == nullptr);
        CHECK(!watch.unavailable());
        CHECK(watch.poll(0.25) != nullptr);

        vise::luau::DirectoryWatch one(dir.path, 1u);
        CHECK(one.entry_limit() == 64u);
        for (int i = 0; i < 64; ++i)
            CHECK(dir.write(("note" + std::to_string(i) + ".txt").c_str(), "x"));
        CHECK(one.poll(0.25) == nullptr);
        CHECK(one.unavailable_reason() == vise::luau::DirectoryWatch::Unavailable::too_many_entries);

        vise::luau::DirectoryWatch missing(dir.path / "missing");
        CHECK(missing.poll(0.25) == nullptr);
        CHECK(missing.unavailable_reason() == vise::luau::DirectoryWatch::Unavailable::unreadable);
    }

    // Part 2: a folder over max_scripts names the count, the limit and both ways out.
    {
        TempDir dir("watch-over-max-scripts");
        CHECK(!dir.path.empty());
        CHECK(dir.write("vise.ini", "[luau]\nmax_scripts = 2\n"));
        CHECK(dir.write("a.luau", "vise.log(\"a\")\n"));
        CHECK(dir.write("b.luau", "vise.log(\"b\")\n"));
        CHECK(dir.write("c.luau", "vise.log(\"c\")\n"));

        Host host;
        CHECK(host.start());
        CHECK(host.watch(dir.path) == VISE_OK);
        CHECK(host.core.dispatch(0.0) == VISE_OK);
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.logs.infos.empty());
        CHECK(host.logs.warns.size() == 1u);
        CHECK(host.logs.warns[0] ==
              "Luau scripts folder has 3 .luau scripts, over max_scripts = 2, so new scripts and "
              "edits are not loaded; raise max_scripts under [luau] in vise.ini (up to 256) or run "
              "'vise-manage scripts disable <name> --target <game folder>'");

        // Logged once, not on every poll.
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.logs.warns.size() == 1u);
        host.plugin.stop();
    }

    // Part 3: a failing on_tick handler logs its stack trace and how to get it running again.
    {
        TempDir dir("watch-tick-trace");
        CHECK(!dir.path.empty());
        CHECK(dir.write("boom.luau",
                        "local function explode()\n"
                        "    error(\"kaboom\")\n"
                        "end\n"
                        "vise.on_tick(function()\n"
                        "    explode()\n"
                        "end)\n"));

        Host host;
        CHECK(host.start());
        CHECK(host.watch(dir.path) == VISE_OK);
        CHECK(host.core.dispatch(0.0) == VISE_OK);
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.logs.tick_failures == 1u);
        CHECK(contains_line(host.logs.errors, "boom.luau:2: kaboom"));
        CHECK(contains_line(host.logs.errors, "  at boom.luau:2 function explode"));
        CHECK(contains_line(host.logs.errors, "  at boom.luau:5"));
        CHECK(host.logs.errors.back() == "on_tick handler stopped; edit and save boom.luau to reload it");

        // The handler stays stopped: no second failure.
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.logs.tick_failures == 1u);
        host.plugin.stop();
    }
    {
        Host host;
        CHECK(host.start());
        CHECK(host.queue("vise.on_tick(function() error(\"queued\") end)\n") == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(host.logs.tick_failures == 1u);
        CHECK(host.logs.errors.back() == "on_tick handler stopped until the script is reloaded");
        host.plugin.stop();
    }

    // Part 4: print names its replacement, and the libraries the VS Code settings hide are absent.
    {
        Host host;
        CHECK(host.start());
        CHECK(host.queue(R"lua(
            assert(os == nil and coroutine == nil and utf8 == nil and debug == nil)
            local ok, err = pcall(function() print("hello") end)
            assert(not ok)
            assert(string.find(err, "print is not available in VISE Luau; use vise.log(message)", 1, true))
            assert(string.find(err, "offline Luau:3:", 1, true))
            vise.log("print_ok")
        )lua") == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(host.logs.reload_failures == 0);
        CHECK(host.logs.last_info() == "print_ok");
        host.plugin.stop();
    }

    // Part 5: a native name that does not resolve is named in the error, capped at 128 bytes.
    {
        vise::core::NativeRegistry reg;
        unsigned calls = 0;
        auto mock = [](void* u, vise::core::NativeCallContext&) noexcept -> vise_status_t {
            ++(*static_cast<unsigned*>(u));
            return VISE_OK;
        };
        CHECK(reg.register_native(0x3333333333333333ULL, mock, &calls, "PLAYER::PLAYER_PED_ID") ==
              VISE_OK);

        Host host;
        host.core.set_native_registry(&reg);
        CHECK(host.start());
        CHECK(host.queue(R"(
            vise.on_tick(function()
                local ok, err = pcall(vise.native.call, "PLAYER::PLAYER_PED_IDD", "->")
                assert(not ok)
                assert(string.find(err, "vise.native.call resolve failed for 'PLAYER::PLAYER_PED_IDD': not_found", 1, true))

                local long = string.rep("N", 300)
                ok, err = pcall(vise.native.call, long, "->")
                assert(not ok)
                assert(string.find(err, "for '" .. string.rep("N", 128) .. "': not_found", 1, true))

                vise.native.call("PLAYER::PLAYER_PED_ID", "->")
                vise.log("native_name_ok")
            end)
        )") == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(host.logs.reload_failures == 0 && host.logs.tick_failures == 0);
        CHECK(host.logs.last_info() == "native_name_ok");
        CHECK(calls == 1u);
        host.plugin.stop();
    }

    // Part 6: lines past the vise.log budget are not dropped silently: the next tick says how many.
    {
        Host host;
        CHECK(host.start());
        CHECK(host.queue(R"(
            for i = 1, 18 do vise.log("init " .. i) end
            local first = true
            vise.on_tick(function()
                if first then
                    first = false
                    for i = 1, 20 do vise.log("tick " .. i) end
                end
            end)
        )") == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(host.logs.reload_failures == 0 && host.logs.tick_failures == 0);
        const auto count_infos = [&](std::string_view prefix) {
            return std::count_if(host.logs.infos.begin(), host.logs.infos.end(),
                                 [&](const std::string& line) { return line.starts_with(prefix); });
        };
        CHECK(count_infos("init ") == 16);
        CHECK(count_infos("tick ") == 16);
        const auto warned = [&](std::string_view text) {
            return std::count_if(host.logs.warns.begin(), host.logs.warns.end(), [&](const std::string& line) {
                return line.find(text) != std::string::npos;
            });
        };
        CHECK(warned("vise.log dropped 2 lines") == 1);
        CHECK(warned("vise.log dropped 4 lines") == 1);
        CHECK(warned("may log 16 lines per tick") == 2);
        CHECK(warned("vise.log dropped") == 2); // nothing more once the script logs within budget
        host.plugin.stop();
    }
    return true;
}

bool phone_home_apps_tests()
{
    struct PhoneHome {
        uint32_t launches = 0u;
        bool present = false;
        bool supported = false;
        unsigned pictures = 0u;
    } phone;
    constexpr uint64_t icon_key = 0xF123456789ABCDEFull;
    vise_gameui_api_v1 bridge{};
    bridge.size = sizeof(bridge);
    bridge.version = VISE_GAMEUI_API_VERSION;
    bridge.available = 1u;
    bridge.ctx = &phone;
    bridge.status = [](void* ctx, const char** out) -> vise_status_t {
        *out = static_cast<PhoneHome*>(ctx)->supported ? "phone_app_events=ready"
                                                     : "phone_app_events=not_supported";
        return VISE_OK;
    };
    bridge.picture_load = [](void* ctx, const char* path, const char*, uint64_t* out) -> vise_status_t {
        ++static_cast<PhoneHome*>(ctx)->pictures;
        if (std::strcmp(path, "icons/eats.png") != 0)
            return VISE_ERR_NOT_FOUND;
        *out = icon_key;
        return VISE_OK;
    };
    bridge.phone_app_add = [](void* ctx, const char* name, const char* label, uint64_t key,
                              uint32_t* out) -> vise_status_t {
        auto& state = *static_cast<PhoneHome*>(ctx);
        if (std::strcmp(name, "eats") != 0 || !label || std::strcmp(label, "ViceEats") != 0 ||
            key != icon_key)
            return VISE_ERR_INVALID_ARG;
        state.present = true;
        *out = 19u;
        return VISE_ERR_UNAVAILABLE; // id assigned while the phone is closed
    };
    bridge.phone_app_remove = [](void* ctx, uint32_t id) -> vise_status_t {
        auto& state = *static_cast<PhoneHome*>(ctx);
        if (id != 19u || !state.present)
            return VISE_ERR_NOT_FOUND;
        state.present = false;
        state.launches = 0u;
        return VISE_OK;
    };
    bridge.phone_app_poll = [](void* ctx, uint32_t id, uint32_t* out) -> vise_status_t {
        auto& state = *static_cast<PhoneHome*>(ctx);
        if (id != 19u || !state.present)
            return VISE_ERR_NOT_FOUND;
        *out = state.launches != 0u ? id : 0u;
        if (*out != 0u)
            --state.launches;
        return VISE_OK;
    };

    const auto lib = std::filesystem::path(luau_examples_dir).parent_path() / "lib";
    bridge.phone_messages = [](void*, vise_gameui_phone_message_v1* rows, uint32_t capacity,
                               uint32_t* count) -> vise_status_t {
        if (!rows || capacity == 0u)
            return VISE_ERR_INVALID_ARG;
        *count = 1u;
        rows[0] = {23u, 0xFFEEDDCCu, 0xACEDu, 0x00102010u};
        return VISE_OK;
    };
    TempDir dir("phone-home-apps");
    CHECK(!dir.path.empty());
    std::error_code ec;
    CHECK(std::filesystem::create_directories(dir.path / "lib", ec) && !ec);
    for (const char* name : {"game_ui", "game_ui_native", "phone_app", "prompt_helpers",
                             "list_menu_helpers"}) {
        std::string source;
        const auto path = std::string(name) + ".luau";
        CHECK(read_file_text(lib / path, source));
        CHECK(dir.write(("lib/" + path).c_str(), source));
    }
    CHECK(dir.write("phone-home.luau", R"lua(
        local GameUI = require("game_ui")
        local PhoneApp = require("phone_app")
        local phase = 0
        local launches = 0
        vise.on_tick(function()
            phase += 1
            GameUI.update()
            if phase == 1 then
                assert(GameUI.capabilities.phone_app_events == false)
                local unavailable, why = GameUI.phone.app({
                    id = "eats", icon_path = "icons/eats.png", on_open = function() end,
                })
                assert(unavailable == nil and why == "not_supported")
                local stored = vise.gameui.phone.messages()
                assert(#stored == 1 and stored[1].slot == 23 and stored[1].message_hash == 0xFFEEDDCC)
                assert(stored[1].thread_hash == 0xACED and stored[1].state == 0x00102010)
                vise.log("PHONE_APP_UNSUPPORTED")
            elseif phase == 2 then
                assert(GameUI.capabilities.phone_app_events == "native")
                assert(GameUI.phone.app({ id = "eats" }) == nil)
                assert(GameUI.phone.app({ id = "eats", icon_path = "icons/missing.png" }) == nil)
                assert(PhoneApp.register_home({
                    id = "eats", label = "ViceEats", icon_path = "icons/eats.png",
                    on_open = function(id)
                        launches += 1
                        assert(id == 19)
                        assert(GameUI.phone.remove("app", id))
                    end,
                }) == 19)
                assert(vise.gameui.phone.app_poll(19) == 0)
                vise.log("PHONE_APP_QUEUED")
            elseif phase == 3 then
                assert(launches == 1)
                assert(vise.gameui.phone.app_poll(19) == false)
                assert(GameUI.phone.app({
                    id = "eats", label = "ViceEats", icon_key = "0xF123456789ABCDEF",
                    on_open = function()
                        launches += 1
                    end,
                }) == 19)
                vise.log("PHONE_APP_REPLACED")
            elseif phase == 4 then
                assert(launches == 1)
                GameUI.close_all()
                assert(vise.gameui.phone.app_poll(19) == false)
                vise.log("PHONE_APP_CLOSED")
            end
        end)
    )lua"));

    {
        Host legacy_host(false);
        CHECK(legacy_host.start() && legacy_host.set_gameui_bridge != nullptr);
        auto legacy = bridge;
        legacy.size = static_cast<uint32_t>(offsetof(vise_gameui_api_v1, phone_app_poll));
        CHECK(legacy_host.set_gameui_bridge(&legacy) == VISE_OK);
        CHECK(legacy_host.queue(R"lua(
            local opened, why = vise.gameui.phone.app_poll(19)
            assert(opened == false and why == "not_supported")
            local phone = vise.gameui.phone
            for _, read in { phone.selected_app, phone.home_apps, phone.home_status,
                            phone.unlocked_apps, phone.messages, phone.reminders } do
                local value, reason = read()
                assert(value == false and reason == "not_supported")
            end
            local ok, reason = phone.open_app("missing")
            assert(ok == false and reason == "not_supported")
            ok, reason = phone.app_dot(19, true)
            assert(ok == false and reason == "not_supported")
            vise.log("PHONE_APP_LEGACY")
        )lua") == VISE_OK);
        CHECK(legacy_host.core.dispatch(0.016) == VISE_OK);
        CHECK(has_info(legacy_host.logs, "PHONE_APP_LEGACY"));
        legacy_host.plugin.stop();
    }
    Host host(false);
    CHECK(host.start() && host.set_gameui_bridge != nullptr);
    CHECK(host.set_gameui_bridge(&bridge) == VISE_OK);
    CHECK(host.watch(dir.path) == VISE_OK);
    for (int i = 0; i < 4 && !has_info(host.logs, "PHONE_APP_UNSUPPORTED"); ++i)
        CHECK(host.core.dispatch(0.25) == VISE_OK);
    CHECK(has_info(host.logs, "PHONE_APP_UNSUPPORTED") && phone.pictures == 0u);
    phone.supported = true;
    CHECK(host.core.dispatch(0.016) == VISE_OK);
    CHECK(has_info(host.logs, "PHONE_APP_QUEUED") && phone.present && phone.pictures == 2u);
    phone.launches = 1u;
    CHECK(host.core.dispatch(0.016) == VISE_OK);
    CHECK(has_info(host.logs, "PHONE_APP_REPLACED") && phone.present && phone.launches == 0u);
    CHECK(host.core.dispatch(0.016) == VISE_OK);
    CHECK(has_info(host.logs, "PHONE_APP_CLOSED") && !phone.present);
    host.plugin.stop();
    CHECK(host.logs.reload_failures == 0u && host.logs.tick_failures == 0u);

    // End-to-end multipage phone home apps wired to the real GameUiRuntime.
    {
        struct FakePhoneGrid {
            uint64_t lock_obj = 0u;
            std::array<uint8_t, 64u * 0x40u> pool{};
            uint32_t pool_used = 0u;
        };
        static FakePhoneGrid s_grid;
        s_grid = {};

        vise::core::game_ui_text_reset();
        vise::core::GameUiRuntime runtime{};
        runtime.thread_ready = +[]() noexcept -> bool { return true; };
        runtime.game.phone_lock_object = &s_grid.lock_obj;
        runtime.game.phone_lock = +[](void*) {};
        runtime.game.phone_unlock = +[](void*) {};
        runtime.game.phone_notify_field = +[](void*) {};
        runtime.game.phone_notify_appended = +[](void*) {};
        runtime.game.phone_notify_cleared = +[](void*) {};
        runtime.game.phone_notify_removed = +[](void*, uint32_t) {};
        runtime.game.phone_new = +[](void** out, void* klass) {
            if (!out || s_grid.pool_used >= 64u) {
                if (out)
                    *out = nullptr;
                return;
            }
            uint8_t* const slot = s_grid.pool.data() + s_grid.pool_used * 0x40u;
            ++s_grid.pool_used;
            std::memset(slot, 0, 0x40u);
            *reinterpret_cast<void**>(slot) = klass;
            *out = slot;
        };
        runtime.game.phone_array_store = +[](void* arr, uint32_t index, void* value) {
            if (!arr || index >= 64u)
                return;
            *reinterpret_cast<void**>(static_cast<uint8_t*>(arr) + 0x28u + index * 8u) = value;
        };
        runtime.phone_symbols_ok = true;
        runtime.phone_event_symbols_ok = true;
        const auto noop_orig = +[](void*) {};
        vise::core::game_ui_phone_hook_install(
            reinterpret_cast<void*>(noop_orig),
            reinterpret_cast<void*>(noop_orig),
            reinterpret_cast<void*>(noop_orig),
            reinterpret_cast<void*>(noop_orig),
            reinterpret_cast<void*>(noop_orig));
        vise::core::game_ui_set_phone_ready(runtime, true);
        vise::core::game_ui_set_phone_events_ready(runtime, true);
        const auto peek_orig = +[](uint32_t, void*) -> uint8_t { return 1u; };
        vise::core::game_ui_phone_event_original().store(reinterpret_cast<void*>(peek_orig));
        const auto* api = vise::core::make_game_ui_api(runtime);
        CHECK(api && api->available == 1u);

        constexpr uint32_t channel = 0xC44A10D7u;
        uint32_t stock_count = 12u;
        constexpr uint32_t grid_room = 16u;
        alignas(8) uint8_t home[0x100]{};
        alignas(8) uint8_t home_class[0x80]{};
        alignas(8) uint8_t list[0x20]{};
        alignas(8) uint8_t array[0x200]{};
        alignas(8) uint8_t wrappers[16][0x20]{};
        alignas(8) uint8_t items[16][0x30]{};
        alignas(8) uint8_t wrapper_class[0x80]{};
        alignas(8) uint8_t item_class[0x80]{};
        *reinterpret_cast<void**>(home) = home_class;
        *reinterpret_cast<uint32_t*>(home_class + 0x18u) = 0x910D6A0Fu;
        *reinterpret_cast<void**>(home + 8u + 0x28u) = list;
        *reinterpret_cast<void**>(list + 8u) = array;
        *reinterpret_cast<void**>(array + 0x20u) = wrapper_class;
        *reinterpret_cast<uint32_t*>(wrapper_class + 0x18u) = 0x3300F2B0u;
        *reinterpret_cast<uint32_t*>(item_class + 0x18u) = 0x5E564F80u;
        uint8_t* fields = home + 8u;
        fields[0x40u] = 1u;
        *reinterpret_cast<uint32_t*>(fields + 0x44u) = 111u;
        *reinterpret_cast<uint32_t*>(fields + 0x48u) = 222u;
        fields[0x98u] = 1u;

        auto reset_grid = [&]() {
            s_grid.pool_used = 0u;
            std::memset(array + 0x28u, 0, grid_room * 8u);
            *reinterpret_cast<uint32_t*>(list + 0x10u) = stock_count;
            *reinterpret_cast<uint32_t*>(list + 0x14u) = 1u;
            *reinterpret_cast<uint32_t*>(array + 0x8u) = stock_count;
            *reinterpret_cast<uint32_t*>(array + 0xCu) = grid_room;
            *reinterpret_cast<uint32_t*>(array + 0x10u) = 8u;
            *reinterpret_cast<uint32_t*>(array + 0x14u) = 1u;
            for (uint32_t i = 0u; i < stock_count; ++i) {
                *reinterpret_cast<void**>(wrappers[i]) = wrapper_class;
                *reinterpret_cast<void**>(wrappers[i] + 8u) = items[i];
                *reinterpret_cast<void**>(items[i]) = item_class;
                *reinterpret_cast<uint32_t*>(items[i] + 8u) = 0x1000u + i;
                *reinterpret_cast<uint32_t*>(items[i] + 0xCu) = 0x2000u + i;
                *reinterpret_cast<uint64_t*>(items[i] + 0x10u) = 0x3000u + i;
                *reinterpret_cast<void**>(array + 0x28u + i * 8u) = wrappers[i];
            }
        };
        auto fill_grid = [&]() {
            uint64_t clear_args[1] = {reinterpret_cast<uint64_t>(home) + 8u + 0x28u};
            void* clear_cell[1] = {clear_args};
            vise::core::game_ui_phone_array_cleared(clear_cell, nullptr);
            uint64_t text_args[3] = {0u, 0xA7853678ull, 0u};
            void* text_cell[1] = {text_args};
            vise::core::game_ui_phone_text_created(text_cell, nullptr);
        };
        auto tile_id = [&](uint32_t idx) -> uint32_t {
            auto* const w = *reinterpret_cast<uint8_t**>(array + 0x28u + idx * 8u);
            auto* const it = w ? *reinterpret_cast<uint8_t**>(w + 8u) : nullptr;
            return it ? *reinterpret_cast<uint32_t*>(it + 8u) : 0u;
        };
        auto focus_and_click = [&](uint32_t idx, uint32_t id) -> bool {
            uint32_t f[6] = {0x984750E7u, idx, id};
            uint32_t a[6] = {0xB841988Cu, 0u, 0xE15DE0A1u};
            return vise::core::game_ui_phone_event_peek(channel, f) == 1u && f[0] == 0u &&
                   vise::core::game_ui_phone_event_peek(channel, a) == 1u && a[0] == 0u;
        };

        reset_grid();
        uint64_t reg_args[2] = {0x5AF9E133ull, reinterpret_cast<uint64_t>(home)};
        void* reg_cell[1] = {reg_args};
        vise::core::game_ui_phone_register_object(reg_cell, nullptr);

        TempDir mp_dir("phone-home-multipage");
        CHECK(!mp_dir.path.empty());
        std::error_code mp_ec;
        CHECK(std::filesystem::create_directories(mp_dir.path / "lib", mp_ec) && !mp_ec);
        for (const char* name : {"game_ui", "game_ui_native", "phone_app", "prompt_helpers",
                                 "list_menu_helpers"}) {
            std::string source;
            const auto path = std::string(name) + ".luau";
            CHECK(read_file_text(lib / path, source));
            CHECK(mp_dir.write(("lib/" + path).c_str(), source));
        }
        CHECK(mp_dir.write("phone-multipage.luau", R"lua(
            local GameUI = require("game_ui")
            local tick = 0
            local ids = {}
            local opened = {}
            local counts = { 1, 2, 3, 10 }
            local stage, slot = 1, 0
            local function register_app(n: number)
                local id, err = GameUI.phone.app({
                    id = string.format("mp_%d", n),
                    label = string.format("MP %d", n),
                    icon_key = string.format("0x%X", 0x5000 + n),
                    on_open = function(app_id)
                        opened[n] = (opened[n] or 0) + 1
                        assert(app_id == ids[n])
                    end,
                })
                assert(type(id) == "number", tostring(err))
                ids[n] = id
            end
            vise.on_tick(function()
                tick += 1
                GameUI.update()
                if tick == 1 then
                    for i = 1, 4 do register_app(i) end
                    local dot = vise.gameui.phone.app_dot
                    local ok, why = dot(999, true)
                    assert(ok == false and why == "not_found")
                    ok, why = dot(ids[3], 1)
                    assert(ok == false and why == "invalid_arg")
                    ok, why = dot("3", true)
                    assert(ok == false and why == "invalid_arg")
                    assert(dot(ids[3], true))
                    vise.log("MP_SINGLE_READY")
                elseif tick == 2 then
                    assert(opened[3] == 1)
                    assert(vise.gameui.phone.app_dot(ids[3], false))
                    for i = 5, 10 do register_app(i) end
                    vise.log("MP_TEN_READY")
                elseif tick == 3 then
                    assert(opened[5] == 1 and opened[10] == 1 and opened[1] == nil)
                    -- Remove 6 apps (down to 4: #1, #2, #3, #4): one page again
                    for i = 5, 10 do
                        assert(GameUI.phone.remove("app", ids[i]))
                    end
                    local ok, why = vise.gameui.phone.app_dot(ids[5], true)
                    assert(ok == false and why == "not_found")
                    vise.log("MP_COLLAPSED")
                elseif tick == 4 then
                    -- Register up to 32 apps total and confirm 33rd is bounded
                    for i = 5, 32 do register_app(i) end
                    local extra, why = GameUI.phone.app({
                        id = "mp_overflow", label = "Overflow", icon_key = "0x9999",
                    })
                    assert(extra == nil or extra == false)
                    assert(why == "out_of_memory")
                    GameUI.close_all()
                    vise.log("MP_CAP_AND_CLOSE_OK")
                else
                    local phone = vise.gameui.phone
                    local count = counts[stage]
                    if slot == 0 then
                        opened = {}
                        for i = 1, count do register_app(i) end
                        slot = 1
                        return
                    end
                    -- One free slot and every stock app unavailable: page 1 holds
                    -- app #1 on slot 15, and each later page one app on slot 0.
                    local home = phone.home_status()
                    assert(home.free_slots == 1 and home.page_count == count)
                    assert(home.overflow_mode == (count == 1 and "none" or "pager"))
                    local rows = phone.home_apps()
                    local at = home.page_index == 0 and 15 or 0
                    if at == 15 then
                        assert(#rows == 16 and rows[1].id == 0x1000 and not rows[1].custom)
                        assert(rows[1].locked and rows[1].label_hash == 0x2000)
                    else
                        assert(#rows == 1 and rows[1].custom)
                    end
                    assert(#phone.unlocked_apps() == 1 and phone.unlocked_apps()[1].slot == at)
                    if slot <= count then
                        local app = phone.selected_app()
                        assert(app.id == ids[slot] and app.id == rows[at + 1].id)
                        assert(app.slot == at and app.tile_id == app.id and app.custom)
                        assert(app.display_name == "MP " .. slot and not app.locked)
                        assert(home.page_index == slot - 1 and opened[slot] == 1)
                        if slot == count then
                            -- A stock app opens only from its own tile, and only
                            -- while it is on screen.
                            local ok, why = phone.open_app(0x1000)
                            assert(ok == false and why == (at == 15 and "not_supported" or "not_found"))
                            assert(phone.open_app(ids[1]))
                            assert(phone.open_app("mp_" .. count))
                            assert(phone.open_app("") == false)
                            assert(phone.messages() == false and phone.reminders() == false)
                        end
                        slot += 1
                    else
                        -- The provider consumes one event per app on each update.
                        if count == 1 then GameUI.update() end
                        assert(phone.selected_app() == false and home.page_index == 0)
                        for i = 1, count do
                            assert(opened[i] == 1 + (i == 1 and 1 or 0) + (i == count and 1 or 0))
                        end
                        GameUI.close_all()
                        vise.log("ONE_SLOT_" .. count .. "_OK")
                        stage += 1
                        slot = 0
                    end
                end
            end)
        )lua"));

        Host mp_host(false);
        CHECK(mp_host.start() && mp_host.set_gameui_bridge != nullptr);
        CHECK(mp_host.set_gameui_bridge(api) == VISE_OK);
        CHECK(mp_host.watch(mp_dir.path) == VISE_OK);

        // Tick 1: 4 apps -> single-page mode, no pager tile.
        for (int i = 0; i < 4 && !has_info(mp_host.logs, "MP_SINGLE_READY"); ++i)
            CHECK(mp_host.core.dispatch(0.25) == VISE_OK);
        CHECK(has_info(mp_host.logs, "MP_SINGLE_READY"));
        fill_grid();
        CHECK(*reinterpret_cast<uint32_t*>(list + 0x10u) == 16u);
        CHECK(tile_id(12u) != vise::core::phone_pager_app_id);
        auto* const third_wrapper = *reinterpret_cast<uint8_t**>(array + 0x28u + 14u * 8u);
        auto* const third_item = *reinterpret_cast<uint8_t**>(third_wrapper + 8u);
        CHECK(third_item[0x18u] == 1u);
        // A duplicate focus before the queue drains must not deliver app #3
        // twice. The following script tick checks its callback count.
        uint32_t repeated_focus[6] = {0x984750E7u, 14u, tile_id(14u)};
        uint32_t repeated_accept[6] = {0xB841988Cu, 0u, 0xE15DE0A1u};
        CHECK(vise::core::game_ui_phone_event_peek(channel, repeated_focus) == 1u && repeated_focus[0] == 0u);
        CHECK(vise::core::game_ui_phone_event_peek(channel, repeated_accept) == 1u && repeated_accept[0] == 0u);
        repeated_focus[0] = 0x984750E7u;
        CHECK(vise::core::game_ui_phone_event_peek(channel, repeated_focus) == 1u && repeated_focus[0] == 0u);
        repeated_accept[0] = 0xB841988Cu;
        CHECK(vise::core::game_ui_phone_event_peek(channel, repeated_accept) == 1u && repeated_accept[0] == 0u);

        // Down on a page's bottom row and Up on its top row turn the page: the
        // keys come from a test source, and the game thread's tick turns.
        static bool keys[256] = {};
        vise::core::game_ui_set_phone_key_source(
            +[](int vk) noexcept { return vk >= 0 && vk < 256 && keys[vk]; });
        constexpr int key_down = 0x28;
        constexpr int key_up = 0x26;
        auto press = [&](int vk) {
            vise::core::game_ui_game_thread_tick(runtime);
            keys[vk] = true;
            vise::core::game_ui_game_thread_tick(runtime);
            keys[vk] = false;
            for (int i = 0; i < 5; ++i) // the turn comes on the 5th tick after the key up
                vise::core::game_ui_game_thread_tick(runtime);
        };
        auto focus = [&](uint32_t idx) -> bool {
            uint32_t f[6] = {0x984750E7u, idx, tile_id(idx)};
            return vise::core::game_ui_phone_event_peek(channel, f) == 1u && f[0] == 0u;
        };

        // Tick 2: app #3 callback fired; Luau registers apps #5..#10. The fake's
        // stock items are zeroed, so every stock app shows as unavailable, and a
        // later page parks all 12 faded wrappers: pages of 4, 4 and 2.
        CHECK(mp_host.core.dispatch(0.016) == VISE_OK);
        CHECK(has_info(mp_host.logs, "MP_TEN_READY"));
        CHECK(third_item[0x18u] == 0u);
        reset_grid();
        fill_grid();
        CHECK(*reinterpret_cast<uint32_t*>(list + 0x10u) == 16u);
        const uint32_t first_app = tile_id(12u);
        CHECK(first_app != 0u && first_app != vise::core::phone_pager_app_id);
        const uint32_t pool_fixed = s_grid.pool_used;
        vise::core::game_ui_game_thread_tick(runtime); // the first tick only meets the home
        // Page 1 -> Page 2 (Down from app #2), launch app #5 (slot 0)
        CHECK(focus(13u));
        press(key_down);
        CHECK(*reinterpret_cast<uint32_t*>(list + 0x10u) == 4u);
        CHECK(s_grid.pool_used == pool_fixed);
        CHECK(focus_and_click(0u, tile_id(0u)));
        // Page 2 -> Page 3 (2 tiles), launch app #10 (slot 1). A launch holds the
        // pages until the next focus.
        CHECK(focus(3u));
        press(key_down);
        CHECK(*reinterpret_cast<uint32_t*>(list + 0x10u) == 2u);
        CHECK(s_grid.pool_used == pool_fixed);
        CHECK(focus_and_click(1u, tile_id(1u)));

        // Tick 3: app #5 & #10 callbacks fired; Luau removes #5..#10 while page 3 is
        // up: one page again, with the stock tiles back.
        CHECK(mp_host.core.dispatch(0.016) == VISE_OK);
        CHECK(has_info(mp_host.logs, "MP_COLLAPSED"));
        CHECK(*reinterpret_cast<uint32_t*>(list + 0x10u) == 16u);
        CHECK(tile_id(0u) == 0x1000u && tile_id(12u) == first_app);

        // Tick 4: 32 apps cap + 33rd rejected + GameUI.close_all() cleans everything up.
        CHECK(mp_host.core.dispatch(0.016) == VISE_OK);
        CHECK(has_info(mp_host.logs, "MP_CAP_AND_CLOSE_OK"));
        CHECK(*reinterpret_cast<uint32_t*>(list + 0x10u) == stock_count);

        // One free slot, every stock app unavailable: app #1 on page 1's slot 15
        // and one app on each later page's slot 0. Down turns from each app in
        // turn, and Up comes back.
        stock_count = 15u;
        for (const uint32_t total : {1u, 2u, 3u, 10u}) {
            CHECK(mp_host.core.dispatch(0.016) == VISE_OK);
            reset_grid();
            fill_grid();
            const uint32_t first = tile_id(15u);
            const uint32_t fixed = s_grid.pool_used;
            for (uint32_t i = 0u; i < total; ++i) {
                const uint32_t slot = i == 0u ? 15u : 0u;
                const uint32_t id = tile_id(slot);
                CHECK(id && id != vise::core::phone_pager_app_id);
                CHECK(focus_and_click(slot, id));
                CHECK(mp_host.core.dispatch(0.016) == VISE_OK);
                if (i + 1u < total) {
                    CHECK(focus(slot));
                    press(key_down);
                    CHECK(*reinterpret_cast<uint32_t*>(list + 0x10u) == 1u);
                }
                CHECK(s_grid.pool_used == fixed);
            }
            for (uint32_t page = total; page > 1u; --page) {
                CHECK(focus(0u));
                press(key_up);
            }
            CHECK(tile_id(15u) == first);
            uint32_t lost[6] = {0xDA4D50F6u, 15u, first}; // the focus leaves app #1
            CHECK(vise::core::game_ui_phone_event_peek(channel, lost) == 1u);
            CHECK(mp_host.core.dispatch(0.016) == VISE_OK);
            CHECK(has_info(mp_host.logs, "ONE_SLOT_" + std::to_string(total) + "_OK"));
            CHECK(*reinterpret_cast<uint32_t*>(list + 0x10u) == stock_count);
        }

        mp_host.plugin.stop();
        CHECK(mp_host.logs.reload_failures == 0u && mp_host.logs.tick_failures == 0u);
        vise::core::game_ui_set_phone_key_source(nullptr);
        vise::core::game_ui_phone_event_original().store(nullptr);
        vise::core::game_ui_set_phone_ready(runtime, false);
    }

    return true;
}

bool phone_lifecycle_and_overlay_tests()
{
    struct LifecycleState {
        bool home_active = true;
        bool fill_active = false;
        bool overlay_busy = false;
        uint32_t focused_app_id = 0x1002u;
        uint32_t focused_app_kind = VISE_GAMEUI_PHONE_FOCUS_STOCK_APP;
        uint32_t focused_tile_id = 0x1002u;
        int32_t focused_slot = 1;
        uint64_t fill_gen = 3u;
        uint64_t clear_gen = 2u;
        uint64_t change_gen = 9u;
        uint32_t overlay_token = 0u;
        std::string overlay_label;
        uint32_t release_calls = 0u;
    } lc;

    vise_gameui_api_v1 bridge{};
    bridge.size = sizeof(bridge);
    bridge.version = VISE_GAMEUI_API_VERSION;
    bridge.available = 1u;
    bridge.ctx = &lc;
    bridge.phone_screen_state = [](void* ctx, vise_gameui_phone_state_v1* out) -> vise_status_t {
        if (!ctx || !out || out->size < sizeof(*out))
            return VISE_ERR_INVALID_ARG;
        const auto& s = *static_cast<const LifecycleState*>(ctx);
        *out = {};
        out->size = sizeof(*out);
        out->home_active = s.home_active ? 1u : 0u;
        out->home_fill_active = s.fill_active ? 1u : 0u;
        out->native_overlay_busy = s.overlay_busy ? 1u : 0u;
        out->focused_app_id = s.overlay_busy ? s.overlay_token : s.focused_app_id;
        out->focused_app_kind = s.overlay_busy
            ? static_cast<uint32_t>(VISE_GAMEUI_PHONE_FOCUS_NATIVE_OVERLAY)
            : s.focused_app_kind;
        out->focused_tile_id = s.focused_tile_id;
        out->focused_slot = s.focused_slot;
        out->home_fill_generation = s.fill_gen;
        out->home_clear_generation = s.clear_gen;
        out->home_change_generation = s.change_gen;
        out->overlay_token = s.overlay_busy ? s.overlay_token : 0u;
        if (s.overlay_busy && !s.overlay_label.empty()) {
            const std::size_t n = std::min(s.overlay_label.size(), sizeof(out->overlay_label) - 1u);
            std::memcpy(out->overlay_label, s.overlay_label.data(), n);
        }
        return VISE_OK;
    };
    bridge.phone_overlay_set = [](void* ctx, uint32_t token, int32_t active,
                                  const char* label) -> vise_status_t {
        auto& s = *static_cast<LifecycleState*>(ctx);
        if (active != 0) {
            if (token == 0u)
                return VISE_ERR_INVALID_ARG;
            if (!s.home_active)
                return VISE_ERR_UNAVAILABLE;
            s.overlay_busy = true;
            s.overlay_token = token;
            s.overlay_label = label ? label : "";
            ++s.change_gen;
            return VISE_OK;
        }
        ++s.release_calls;
        if (!s.overlay_busy)
            return VISE_OK;
        if (token != 0u && s.overlay_token != token)
            return VISE_ERR_NOT_FOUND;
        s.overlay_busy = false;
        s.overlay_token = 0u;
        s.overlay_label.clear();
        ++s.change_gen;
        return VISE_OK;
    };

    // 1) Older bridge table without phone_screen_state / phone_overlay_set returns not_supported.
    {
        auto legacy = bridge;
        legacy.size = static_cast<uint32_t>(offsetof(vise_gameui_api_v1, phone_screen_state));
        Host host;
        CHECK(host.start() && host.set_gameui_bridge != nullptr);
        CHECK(host.set_gameui_bridge(&legacy) == VISE_OK);
        CHECK(host.queue(R"lua(
            local s, err = vise.gameui.phone.screen_state()
            assert(s == false and err == "not_supported")
            local ok, why = vise.gameui.phone.overlay_set(1, true, "Test")
            assert(ok == false and why == "not_supported")
            vise.log("LEGACY_PHONE_LIFECYCLE_OK")
        )lua") == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(has_info(host.logs, "LEGACY_PHONE_LIFECYCLE_OK"));
        host.plugin.stop();
    }

    // 2) Live snapshot, claim/release, validation, and automatic release on script unload.
    {
        Host host;
        CHECK(host.start() && host.set_gameui_bridge != nullptr);
        CHECK(host.set_gameui_bridge(&bridge) == VISE_OK);
        CHECK(host.queue(R"lua(
            local phone = vise.gameui.phone
            local st = phone.screen_state()
            assert(type(st) == "table")
            assert(st.home_active == true and st.home_fill_active == false)
            assert(st.native_overlay_busy == false and st.overlay_token == 0 and st.overlay_label == nil)
            assert(st.focused_app_kind == "stock_app" and st.focused_app_id == 0x1002)
            assert(st.focused_tile_id == 0x1002 and st.focused_slot == 1)
            assert(st.home_fill_generation == 3 and st.home_clear_generation == 2 and st.home_change_generation == 9)

            local bad1, e1 = phone.overlay_set(0, true, "Bad")
            assert(bad1 == false and e1 == "invalid_arg")
            local bad2, e2 = phone.overlay_set(1, "yes" :: any, "Bad")
            assert(bad2 == false and e2 == "invalid_arg")

            assert(phone.overlay_set(0x7001, true, "FolderUI") == true)
            local busy = phone.screen_state()
            assert(type(busy) == "table")
            assert(busy.native_overlay_busy == true)
            assert(busy.focused_app_kind == "native_overlay" and busy.focused_app_id == 0x7001)
            assert(busy.overlay_token == 0x7001 and busy.overlay_label == "FolderUI")
            assert(busy.home_change_generation == 10)

            -- Release owned overlay via nil token.
            assert(phone.overlay_set(nil, false) == true)
            local released = phone.screen_state()
            assert(type(released) == "table")
            assert(released.native_overlay_busy == false and released.overlay_label == nil)
            assert(released.focused_app_kind == "stock_app")

            -- Claim again and leave active to verify auto-release on script unload.
            assert(phone.overlay_set(0x7002, true, "AutoCleanup") == true)
            vise.log("PHONE_LIFECYCLE_LUAU_OK")
        )lua") == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(has_info(host.logs, "PHONE_LIFECYCLE_LUAU_OK"));
        CHECK(lc.overlay_busy && lc.overlay_token == 0x7002u && lc.overlay_label == "AutoCleanup");
        host.plugin.stop();
        CHECK(!lc.overlay_busy && lc.overlay_token == 0u && lc.release_calls >= 2u);
    }
    return true;
}

bool phone_contacts_tests()
{
    struct Contacts {
        std::array<bool, 2> live{};
        std::array<uint32_t, 2> polls{};
        uint32_t called = 0u;
        bool supported = false;
    } contacts;
    vise_gameui_api_v1 bridge{};
    bridge.size = sizeof(bridge);
    bridge.version = VISE_GAMEUI_API_VERSION;
    bridge.available = 1u;
    bridge.ctx = &contacts;
    bridge.status = [](void* ctx, const char** out) -> vise_status_t {
        *out = static_cast<Contacts*>(ctx)->supported
            ? "phone_contacts=ready"
            : "phone_contacts=not_supported";
        return VISE_OK;
    };
    bridge.phone_contact_add = [](void* ctx, uint32_t id, const char* name, const char* subtitle,
                                  uint64_t picture, uint32_t* out) -> vise_status_t {
        auto& state = *static_cast<Contacts*>(ctx);
        if (!state.supported)
            return VISE_ERR_NOT_SUPPORTED;
        if (std::strcmp(name, "Handler") == 0 &&
            (std::strcmp(subtitle, "Contracts") != 0 || picture != 0x1234u))
            return VISE_ERR_INVALID_ARG;
        if (id != 0u) {
            if (id > state.live.size() || !state.live[id - 1u])
                return VISE_ERR_NOT_FOUND;
            *out = id;
            return VISE_OK;
        }
        for (std::size_t i = 0u; i < state.live.size(); ++i) {
            if (state.live[i])
                continue;
            state.live[i] = true;
            *out = static_cast<uint32_t>(i + 1u);
            return VISE_OK;
        }
        return VISE_ERR_OUT_OF_MEMORY;
    };
    bridge.phone_contact_remove = [](void* ctx, uint32_t id) -> vise_status_t {
        auto& state = *static_cast<Contacts*>(ctx);
        if (id == 0u || id > state.live.size() || !state.live[id - 1u])
            return VISE_ERR_NOT_FOUND;
        state.live[id - 1u] = false;
        if (state.called == id)
            state.called = 0u;
        return VISE_OK;
    };
    bridge.phone_contact_poll = [](void* ctx, uint32_t id, uint32_t* out) -> vise_status_t {
        auto& state = *static_cast<Contacts*>(ctx);
        if (id == 0u || id > state.live.size() || !state.live[id - 1u])
            return VISE_ERR_NOT_FOUND;
        ++state.polls[id - 1u];
        *out = state.called == id ? id : 0u;
        if (*out != 0u)
            state.called = 0u;
        return VISE_OK;
    };

    {
        auto legacy = bridge;
        legacy.size = static_cast<uint32_t>(offsetof(vise_gameui_api_v1, phone_contact_add));
        Host host;
        CHECK(host.start() && host.set_gameui_bridge != nullptr);
        CHECK(host.set_gameui_bridge(&legacy) == VISE_OK);
        CHECK(host.queue(R"lua(
            local id, err = vise.gameui.phone_contact_add("Handler")
            assert(id == false and err == "not_supported")
            local called, why = vise.gameui.phone_contact_poll(1)
            assert(called == false and why == "not_supported")
            vise.log("LEGACY_CONTACTS_OK")
        )lua") == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(has_info(host.logs, "LEGACY_CONTACTS_OK"));
        host.plugin.stop();
    }

    const auto lib = std::filesystem::path(luau_examples_dir).parent_path() / "lib";
    TempDir dir("phone-contacts");
    CHECK(!dir.path.empty());
    std::error_code ec;
    CHECK(std::filesystem::create_directories(dir.path / "lib", ec) && !ec);
    for (const char* name : {"game_ui", "game_ui_native", "prompt_helpers", "list_menu_helpers"}) {
        std::string source;
        const auto path = std::string(name) + ".luau";
        CHECK(read_file_text(lib / path, source));
        CHECK(dir.write(("lib/" + path).c_str(), source));
    }
    CHECK(dir.write("contacts.luau", R"lua(
        local GameUI = require("game_ui")
        local registered: number? = nil
        local phase = 0
        local called = 0
        vise.on_tick(function()
            phase += 1
            GameUI.update()
            if phase == 1 then
                assert(GameUI.capabilities.phone_contacts == false)
                assert(GameUI.capabilities.phone_dial == false)
                assert(GameUI.capabilities.phone_call == false)
                local id, err = GameUI.phone.contact({ name = "Handler" })
                assert(id == nil and err == "not_supported")
                vise.log("CONTACTS_UNSUPPORTED")
            elseif phase == 2 then
                assert(GameUI.capabilities.phone_contacts == "native")
                local id = assert(GameUI.phone.contact({
                    name = "Handler", subtitle = "Contracts", picture = "0x1234",
                    on_call = function()
                        called = -1
                    end,
                }))
                registered = id
                assert(GameUI.phone.contact({
                    id = id, name = "Updated", on_call = function(value)
                        called = value
                    end,
                }) == id)
                local other = assert(GameUI.phone.contact({ name = "Dispatcher" }))
                local extra, why = GameUI.phone.contact({ name = "Capacity" })
                assert(extra == nil and why == "out_of_memory")
                GameUI.update()
                assert(GameUI.phone.remove("contact", other))
                local bad, err = vise.gameui.phone_contact_add("bad\0name")
                assert(bad == false and err == "invalid_arg")
                vise.log("CONTACTS_REGISTERED")
            elseif phase == 3 then
                assert(called == registered)
                assert(vise.gameui.phone_contact_poll(registered) == 0)
                GameUI.close_all()
                assert(vise.gameui.phone_contact_poll(registered) == false)
                vise.log("CONTACTS_CLOSED")
            elseif phase == 4 then
                assert(type(vise.gameui.phone_contact_add("Unload")) == "number")
                vise.log("CONTACTS_UNLOAD_READY")
            end
        end)
    )lua"));

    Host host;
    CHECK(host.start() && host.set_gameui_bridge != nullptr);
    CHECK(host.set_gameui_bridge(&bridge) == VISE_OK);
    CHECK(host.watch(dir.path) == VISE_OK);
    for (int i = 0; i < 4 && !has_info(host.logs, "CONTACTS_UNSUPPORTED"); ++i)
        CHECK(host.core.dispatch(0.25) == VISE_OK);
    CHECK(has_info(host.logs, "CONTACTS_UNSUPPORTED"));
    contacts.supported = true;
    CHECK(host.core.dispatch(0.016) == VISE_OK);
    CHECK(has_info(host.logs, "CONTACTS_REGISTERED"));
    CHECK(contacts.live[0] && !contacts.live[1]);
    CHECK(contacts.polls[1] == 1u);
    contacts.called = 1u;
    CHECK(host.core.dispatch(0.016) == VISE_OK);
    CHECK(has_info(host.logs, "CONTACTS_CLOSED"));
    CHECK(!contacts.live[0] && !contacts.live[1]);
    CHECK(host.core.dispatch(0.016) == VISE_OK);
    CHECK(has_info(host.logs, "CONTACTS_UNLOAD_READY"));
    CHECK(contacts.live[0]);
    host.plugin.stop();
    CHECK(!contacts.live[0] && !contacts.live[1]);
    CHECK(host.logs.reload_failures == 0u && host.logs.tick_failures == 0u);
    return true;
}

bool phone_canvas_tests()
{
    struct MockUi {
        uint32_t next_id = 1u;
        std::map<uint32_t, std::pair<uint32_t, uint32_t>> canvases;
        unsigned update_calls = 0u;
        std::size_t last_update_bytes = 0u;
        uint32_t last_update_stride = 0u;
        uint8_t last_first_byte = 0u;
        unsigned draw_canvas_calls = 0u;
        unsigned destroy_calls = 0u;
        int clip_depth = 0;
        int max_clip_depth = 0;
        unsigned rect_outline_calls = 0u;
        unsigned atlas_calls = 0u;
        float atlas_u0 = -1.0f;
        unsigned draw_rect_calls = 0u;
        unsigned draw_text_calls = 0u;
        float viewport_w = 1920.0f;
        float viewport_h = 1080.0f;
    };

    struct MockGameUi {
        int phone_open = 0;
        float x = 0.775f;
        float y = 0.445f;
        float w = 0.175f;
        float h = 0.485f;
    };

    MockUi ui{};
    vise_luau_ui_bridge_v1 ui_bridge{};
    ui_bridge.size = sizeof(vise_luau_ui_bridge_v1);
    ui_bridge.ctx = &ui;
    ui_bridge.draw_rect = [](void* ctx, float, float, float, float, float, float, float, float, float) noexcept {
        ++static_cast<MockUi*>(ctx)->draw_rect_calls;
    };
    ui_bridge.draw_text = [](void* ctx, float, float, const char*, float, float, float, float) noexcept {
        ++static_cast<MockUi*>(ctx)->draw_text_calls;
    };
    ui_bridge.measure_text = [](void*, const char* text, uint32_t, float* out_w, float* out_h) noexcept {
        const std::size_t len = text ? std::strlen(text) : 0u;
        if (out_w)
            *out_w = static_cast<float>(len) * 8.0f;
        if (out_h)
            *out_h = 16.0f;
    };
    ui_bridge.create_canvas = [](void* ctx, uint32_t w, uint32_t h) noexcept -> uint32_t {
        auto& m = *static_cast<MockUi*>(ctx);
        if (w == 0u || h == 0u || w > 1024u || h > 1024u || m.canvases.size() >= 16u)
            return 0u;
        const uint32_t id = m.next_id++;
        m.canvases.emplace(id, std::make_pair(w, h));
        return id;
    };
    ui_bridge.update_canvas = [](void* ctx, uint32_t id, const uint8_t* rgba, std::size_t bytes, uint32_t stride) noexcept -> int {
        auto& m = *static_cast<MockUi*>(ctx);
        const auto it = m.canvases.find(id);
        if (it == m.canvases.end() || rgba == nullptr)
            return 0;
        const uint32_t row_bytes = it->second.first * 4u;
        const uint32_t eff_stride = stride == 0u ? row_bytes : stride;
        if (eff_stride < row_bytes || bytes < static_cast<std::size_t>(eff_stride) * it->second.second)
            return 0;
        ++m.update_calls;
        m.last_update_bytes = bytes;
        m.last_update_stride = eff_stride;
        m.last_first_byte = static_cast<const uint8_t*>(rgba)[0];
        return 1;
    };
    ui_bridge.draw_canvas = [](void* ctx, uint32_t id, float, float, float, float, float, float, float, float) noexcept -> int {
        auto& m = *static_cast<MockUi*>(ctx);
        if (!m.canvases.contains(id))
            return 0;
        ++m.draw_canvas_calls;
        return 1;
    };
    ui_bridge.destroy_canvas = [](void* ctx, uint32_t id) noexcept {
        auto& m = *static_cast<MockUi*>(ctx);
        const std::size_t erased = m.canvases.erase(id);
        if (erased > 0u)
            ++m.destroy_calls;
    };
    ui_bridge.get_viewport_size = [](void* ctx, float* out_w, float* out_h) noexcept {
        const auto& m = *static_cast<MockUi*>(ctx);
        if (out_w)
            *out_w = m.viewport_w;
        if (out_h)
            *out_h = m.viewport_h;
    };
    ui_bridge.push_clip_rect = [](void* ctx, float, float, float, float) noexcept {
        auto& m = *static_cast<MockUi*>(ctx);
        ++m.clip_depth;
        if (m.clip_depth > m.max_clip_depth)
            m.max_clip_depth = m.clip_depth;
    };
    ui_bridge.pop_clip_rect = [](void* ctx) noexcept {
        auto& m = *static_cast<MockUi*>(ctx);
        if (m.clip_depth > 0)
            --m.clip_depth;
    };
    ui_bridge.draw_rect_outline = [](void* ctx, float, float, float, float, float, float, float, float, float, float) noexcept {
        ++static_cast<MockUi*>(ctx)->rect_outline_calls;
    };
    ui_bridge.draw_game_atlas = [](void* ctx, float, float, float w, float h, float u0, float, float, float,
                                   float, float, float, float) noexcept -> int {
        auto& m = *static_cast<MockUi*>(ctx);
        if (w <= 0.0f || h <= 0.0f)
            return 0;
        ++m.atlas_calls;
        m.atlas_u0 = u0;
        return 1;
    };

    MockGameUi gameui{};
    vise_gameui_api_v1 gameui_api{};
    gameui_api.size = sizeof(vise_gameui_api_v1);
    gameui_api.version = VISE_GAMEUI_API_VERSION;
    gameui_api.available = 1u;
    gameui_api.ctx = &gameui;
    gameui_api.phone_is_open = [](void* ctx, int32_t* out_open) noexcept -> vise_status_t {
        if (!ctx || !out_open)
            return VISE_ERR_INVALID_ARG;
        *out_open = static_cast<const MockGameUi*>(ctx)->phone_open;
        return VISE_OK;
    };
    gameui_api.phone_screen_rect = [](void* ctx, float* x, float* y, float* w, float* h) noexcept -> vise_status_t {
        const auto& g = *static_cast<const MockGameUi*>(ctx);
        if (!x || !y || !w || !h)
            return VISE_ERR_INVALID_ARG;
        *x = g.x;
        *y = g.y;
        *w = g.w;
        *h = g.h;
        return VISE_OK;
    };
    gameui_api.phone_set_screen_rect = [](void* ctx, float x, float y, float w, float h) noexcept -> vise_status_t {
        auto& g = *static_cast<MockGameUi*>(ctx);
        if (x < 0.0f || y < 0.0f || w <= 0.0f || h <= 0.0f || x + w > 1.0f || y + h > 1.0f)
            return VISE_ERR_INVALID_ARG;
        g.x = x;
        g.y = y;
        g.w = w;
        g.h = h;
        return VISE_OK;
    };

    // Part 1: Direct Luau canvas + clip leak recovery + phone rect + auto-destroy on reload.
    {
        Host host;
        CHECK(host.start());
        CHECK(host.set_ui_bridge != nullptr && host.set_gameui_bridge != nullptr &&
              host.dispatch_ui != nullptr);
        CHECK(host.set_ui_bridge(&ui_bridge) == VISE_OK);
        CHECK(host.set_gameui_bridge(&gameui_api) == VISE_OK);

        CHECK(host.queue(R"lua(
            local vw, vh = vise.ui.viewport_size()
            assert(vw == 1920 and vh == 1080)
            assert(vise.gameui.phone.is_open() == false)
            local px, py, pw, ph = vise.gameui.phone.screen_rect()
            assert(math.abs(px - 0.775) < 0.001 and math.abs(ph - 0.485) < 0.001)
            local ok, err = vise.gameui.phone.set_screen_rect(0.8, 0.4, 0.15, 0.5)
            assert(ok == true and err == nil)
            local bad_ok = vise.gameui.phone.set_screen_rect(0.95, 0.4, 0.2, 0.5)
            assert(bad_ok == false)

            local cid = vise.ui.canvas_create(16, 16)
            assert(type(cid) == "number" and cid >= 1)
            local buf = buffer.create(16 * 16 * 4)
            buffer.writeu8(buf, 0, 0xAB)
            assert(vise.ui.canvas_update(cid, buf) == true)
            assert(vise.ui.canvas_update(cid, buf, 16 * 4) == true)
            -- Canvas owned by someone else (unknown id) must fail.
            assert(vise.ui.canvas_update(cid + 99, buf) == false)

            vise.ui.on_hud(function()
                vise.ui.push_clip_rect(10, 20, 200, 300)
                vise.ui.draw_rect_outline(10, 20, 200, 300, 1, 0.5, 0.2, 1, 8, 2)
                assert(vise.ui.canvas_draw(cid, 12, 22, 196, 296) == true)
                assert(vise.ui.draw_game_atlas(4, 8, 0, 16, 0, 0, 1, 1) == false)
                assert(vise.ui.draw_game_atlas(4, 8, 32, 16, 0.25, 0, 0.5, 1) == true)
                -- Intentionally leak one clip rect to verify auto-balancing!
            end)
            vise.log("canvas_part1_init")
        )lua") == VISE_OK);

        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(host.logs.reload_failures == 0u && host.logs.tick_failures == 0u);
        CHECK(host.logs.last_info() == "canvas_part1_init");
        CHECK(ui.canvases.size() == 1u);
        CHECK(ui.update_calls == 2u);
        CHECK(ui.last_first_byte == 0xABu);

        CHECK(host.dispatch_ui(0) == VISE_OK);
        CHECK(host.logs.ui_failures == 0u);
        CHECK(ui.draw_canvas_calls == 1u);
        CHECK(ui.rect_outline_calls == 1u);
        CHECK(ui.atlas_calls == 1u && ui.atlas_u0 == 0.25f);
        CHECK(ui.max_clip_depth == 1);
        CHECK(ui.clip_depth == 0); // Leaked clip rect auto-popped!

        // Replacing the script must auto-destroy the old script's canvas.
        CHECK(host.queue(R"lua(
            vise.log("canvas_part1_replaced")
        )lua") == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(ui.canvases.empty());
        CHECK(ui.destroy_calls == 1u);

        CHECK(host.set_gameui_bridge(nullptr) == VISE_OK);
        CHECK(host.set_ui_bridge(nullptr) == VISE_OK);
        host.plugin.stop();
    }

    // Part 2: End-to-end `require("phone_app")` smoke test (launcher + live canvas + uninstall).
    {
        TempDir dir("phone-app-lib");
        CHECK(!dir.path.empty());
        std::error_code ec;
        std::filesystem::create_directories(dir.path / "lib", ec);
        CHECK(!ec);
        std::string phone_app_src;
        CHECK(read_file_text(std::filesystem::path(luau_examples_dir).parent_path() / "lib" / "phone_app.luau",
                             phone_app_src));
        CHECK(dir.write("lib/phone_app.luau", phone_app_src));
        CHECK(dir.write("demo.luau", R"lua(
            local PhoneApp = require("phone_app")
            local rect = PhoneApp.screen_pixels()
            assert(rect.w >= 64 and rect.h >= 96 and rect.is_open == true)

            local canvas = PhoneApp.create_canvas(32, 32)
            assert(canvas ~= nil and canvas:is_valid())
            canvas:clear(10, 20, 30, 255)
            canvas:fill_rect(4, 4, 8, 8, 255, 80, 120, 255)
            assert(canvas:present() == true)

            local uninstalled_called = false
            local app = PhoneApp.create_app({
                id = "smoke",
                title = "Smoke App",
                subtitle = "Phone Toolkit",
                uninstallable = true,
                on_uninstall = function()
                    uninstalled_called = true
                end,
                rows = {
                    { kind = "header", label = "Main" },
                    { kind = "toggle", label = "Flag", value = false },
                },
            })
            app.visible = true

            vise.ui.on_hud(function()
                app:draw()
                assert(canvas:draw_in_phone(4) == true)
            end)

            local tick_n = 0
            vise.on_tick(function()
                tick_n += 1
                if tick_n == 1 then
                    return
                end
                app:activate_selected() -- toggles Flag
                assert(app.rows[2].value == true)
                app:move_selection(1)   -- selects Uninstall App
                app:activate_selected() -- triggers uninstall
                assert(uninstalled_called == true and app.installed == false and app.visible == false)
                assert(canvas:destroy() == true)
                vise.log("phone_app_ok")
            end)
        )lua"));

        gameui.phone_open = 1;
        ui.draw_rect_calls = 0u;
        ui.draw_text_calls = 0u;
        ui.draw_canvas_calls = 0u;

        Host host;
        CHECK(host.start());
        CHECK(host.set_ui_bridge(&ui_bridge) == VISE_OK);
        CHECK(host.set_gameui_bridge(&gameui_api) == VISE_OK);
        CHECK(host.watch(dir.path) == VISE_OK);

        // Poll directory (0.25s interval) so demo.luau loads and runs tick #1.
        CHECK(host.core.dispatch(0.0) == VISE_OK);
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.logs.reload_failures == 0u && host.logs.tick_failures == 0u);

        // Render one HUD frame while visible to exercise app:draw() + canvas:draw_in_phone().
        CHECK(host.dispatch_ui(0) == VISE_OK);
        CHECK(host.logs.ui_failures == 0u);
        CHECK(ui.draw_rect_calls > 0u);
        CHECK(ui.draw_text_calls > 0u);
        CHECK(ui.draw_canvas_calls == 1u);
        CHECK(ui.clip_depth == 0);

        // Tick #2 exercises input/toggle/uninstall/canvas destroy.
        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(host.logs.tick_failures == 0u);
        CHECK(host.logs.last_info() == "phone_app_ok");
        CHECK(ui.canvases.empty());

        CHECK(host.set_gameui_bridge(nullptr) == VISE_OK);
        CHECK(host.set_ui_bridge(nullptr) == VISE_OK);
        host.plugin.stop();
    }

    // Part 3: Shutdown/detach canvas cleanup, legacy GameUI ABI compatibility,
    // clip-rect & draw bounds validation, and phone_app.luau NaN/non-selectable hardening.
    {
        ui.canvases.clear();
        ui.destroy_calls = 0u;
        ui.draw_canvas_calls = 0u;
        ui.rect_outline_calls = 0u;
        ui.clip_depth = 0;

        // 3a: Canvas auto-destroy on plugin shutdown (without prior set_ui_bridge(nullptr)).
        {
            Host host;
            CHECK(host.start());
            CHECK(host.set_ui_bridge(&ui_bridge) == VISE_OK);
            CHECK(host.queue(R"lua(
                local cid = vise.ui.canvas_create(8, 8)
                assert(cid ~= nil)
                vise.ui.on_hud(function()
                    -- Non-positive canvas_draw dimensions must return false without calling bridge.
                    assert(vise.ui.canvas_draw(cid, 0, 0, 0, 10) == false)
                    assert(vise.ui.canvas_draw(cid, 0, 0, 10, -4) == false)
                    -- Non-positive draw_rect_outline dimensions must no-op without calling bridge.
                    vise.ui.draw_rect_outline(0, 0, -5, 10, 1, 1, 1, 1)
                    vise.ui.draw_rect_outline(0, 0, 10, 0, 1, 1, 1, 1)
                    -- Negative clip_rect dimensions must error without pushing onto the clip stack.
                    local ok_w = pcall(vise.ui.push_clip_rect, 0, 0, -1, 10)
                    local ok_h = pcall(vise.ui.push_clip_rect, 0, 0, 10, -1)
                    assert(ok_w == false and ok_h == false)
                end)
                vise.log("canvas_part3a_ok")
            )lua") == VISE_OK);
            CHECK(host.core.dispatch(0.016) == VISE_OK);
            CHECK(host.logs.last_info() == "canvas_part3a_ok");
            CHECK(ui.canvases.size() == 1u);

            CHECK(host.dispatch_ui(0) == VISE_OK);
            CHECK(host.logs.ui_failures == 0u);
            CHECK(ui.draw_canvas_calls == 0u);
            CHECK(ui.rect_outline_calls == 0u);
            CHECK(ui.clip_depth == 0);

            // Stopping the plugin directly while ui_bridge is still bound must destroy owned canvases.
            host.plugin.stop();
            CHECK(ui.canvases.empty());
            CHECK(ui.destroy_calls == 1u);
        }

        // 3b: Canvas auto-destroy on set_ui_bridge(nullptr) + legacy vise_gameui_api_v1 ABI size.
        {
            ui.canvases.clear();
            ui.destroy_calls = 0u;

            vise_gameui_api_v1 legacy_gameui = gameui_api;
            legacy_gameui.size = static_cast<uint32_t>(offsetof(vise_gameui_api_v1, phone_is_open));

            Host host;
            CHECK(host.start());
            CHECK(host.set_ui_bridge(&ui_bridge) == VISE_OK);
            CHECK(host.set_gameui_bridge(&legacy_gameui) == VISE_OK);
            CHECK(host.queue(R"lua(
                assert(vise.gameui.phone.is_open() == false)
                local rx = vise.gameui.phone.screen_rect()
                assert(rx == nil)
                local ok_set = vise.gameui.phone.set_screen_rect(0.7, 0.4, 0.2, 0.5)
                assert(ok_set == false)
                local cid = vise.ui.canvas_create(8, 8)
                assert(cid ~= nil)
                vise.log("canvas_part3b_ok")
            )lua") == VISE_OK);
            CHECK(host.core.dispatch(0.016) == VISE_OK);
            CHECK(host.logs.last_info() == "canvas_part3b_ok");
            CHECK(ui.canvases.size() == 1u);

            // Detaching the UI bridge must destroy owned canvases before clearing the bridge.
            CHECK(host.set_ui_bridge(nullptr) == VISE_OK);
            CHECK(ui.canvases.empty());
            CHECK(ui.destroy_calls == 1u);

            CHECK(host.set_gameui_bridge(nullptr) == VISE_OK);
            host.plugin.stop();
        }

        // 3c: phone_app.luau NaN canvas/drawing guards and non-selectable row activation safety.
        {
            TempDir dir("phone-app-hardening");
            CHECK(!dir.path.empty());
            std::error_code ec;
            std::filesystem::create_directories(dir.path / "lib", ec);
            CHECK(!ec);
            std::string phone_app_src;
            CHECK(read_file_text(
                std::filesystem::path(luau_examples_dir).parent_path() / "lib" / "phone_app.luau",
                phone_app_src));
            CHECK(dir.write("lib/phone_app.luau", phone_app_src));
            CHECK(dir.write("hardening.luau", R"lua(
                local PhoneApp = require("phone_app")
                local nan = 0 / 0

                -- NaN dimensions return nil instead of throwing a Luau arg error.
                assert(PhoneApp.create_canvas(nan, 16) == nil)
                assert(PhoneApp.create_canvas(16, nan) == nil)

                local c = PhoneApp.create_canvas(8, 8)
                assert(c ~= nil and c:is_valid())
                -- NaN coordinates/sizes safely no-op without buffer out-of-bounds errors.
                c:set_pixel(nan, 0, 255, 0, 0, 255)
                c:set_pixel(0, nan, 255, 0, 0, 255)
                c:fill_rect(nan, 0, 4, 4, 255, 0, 0, 255)
                c:fill_rect(0, 0, nan, 4, 255, 0, 0, 255)
                assert(c:present() == true)

                -- Header-only app must not activate a non-selectable row.
                local header_called = false
                local readonly_app = PhoneApp.create_app({
                    id = "readonly",
                    title = "Info Only",
                    rows = {
                        {
                            kind = "header",
                            label = "Status",
                            on_select = function()
                                header_called = true
                            end,
                        },
                        { kind = "info", label = "Offline" },
                    },
                })
                readonly_app:move_selection(1)
                readonly_app:move_selection(nan)
                readonly_app:activate_selected()
                assert(header_called == false)

                -- NaN / fractional delta must not corrupt choice index.
                local choice_app = PhoneApp.create_app({
                    id = "choice",
                    title = "Choices",
                    rows = {
                        { kind = "choice", label = "Mode", choices = { "A", "B", "C" }, value = 1 },
                    },
                })
                choice_app:adjust_selected(nan)
                assert(choice_app.rows[1].value == 1)
                choice_app:adjust_selected(0.5)
                assert(choice_app.rows[1].value == 1)
                choice_app:adjust_selected(1)
                assert(choice_app.rows[1].value == 2)

                -- A choice value that is NaN or infinite counts as the first choice: it draws
                -- as that choice, and pressing it moves on from there instead of storing NaN.
                local odd_app = PhoneApp.create_app({
                    id = "odd",
                    title = "Odd values",
                    rows = {
                        { kind = "choice", label = "Nan", choices = { "A", "B" }, value = nan },
                        { kind = "choice", label = "Huge", choices = { "A", "B" }, value = math.huge },
                    },
                })
                odd_app.visible = true
                odd_app:move_selection(1)
                odd_app:adjust_selected(1)
                assert(odd_app.rows[2].value == 2, "pressed huge value: " .. tostring(odd_app.rows[2].value))
                odd_app.rows[2].value = -math.huge
                vise.ui.on_hud(function()
                    odd_app:draw()
                    vise.log("odd_app_drawn")
                end)

                assert(c:destroy() == true)
                vise.log("phone_app_hardening_ok")
            )lua"));

            Host host;
            CHECK(host.start());
            CHECK(host.set_ui_bridge(&ui_bridge) == VISE_OK);
            CHECK(host.watch(dir.path) == VISE_OK);
            CHECK(host.core.dispatch(0.0) == VISE_OK);
            CHECK(host.core.dispatch(0.25) == VISE_OK);
            CHECK(host.logs.reload_failures == 0u && host.logs.tick_failures == 0u);
            CHECK(host.logs.last_info() == "phone_app_hardening_ok");
            CHECK(ui.canvases.empty());
            // Drawing the rows with odd values neither raises nor leaves a clip rect pushed.
            ui.clip_depth = 0;
            CHECK(host.dispatch_ui(0) == VISE_OK);
            CHECK(host.logs.ui_failures == 0u);
            CHECK(host.logs.last_info() == "odd_app_drawn");
            CHECK(ui.clip_depth == 0);
            host.plugin.stop();
        }
    }

    // Part 4: the shipped arcade example (open, launch the canvas, Back twice),
    // large canvas fills, and the overlay-off hint.
    {
        const auto scripts_dir = std::filesystem::path(luau_examples_dir).parent_path();
        std::string phone_app_src;
        std::string arcade_src;
        CHECK(read_file_text(scripts_dir / "lib" / "phone_app.luau", phone_app_src));
        CHECK(read_file_text(std::filesystem::path(luau_examples_dir) / "phone_app_arcade.luau", arcade_src));

        {
            TempDir dir("phone-arcade");
            CHECK(!dir.path.empty());
            std::error_code ec;
            std::filesystem::create_directories(dir.path / "lib", ec);
            CHECK(!ec);
            // Keyboard input is scripted: the example and the library both read it from
            // this stand-in, and the example's tick handler is driven one key per tick.
            CHECK(dir.write("lib/fake_vise.luau", R"lua(
                local fake = {}
                fake.vise = setmetatable({
                    input = {
                        just_pressed = function(k) return k == fake.key end,
                        pad_just_pressed = function() return false end,
                    },
                    on_tick = function(fn) fake.tick = fn end,
                }, { __index = vise })
                return fake
            )lua"));
            const std::string shim = "local vise = require(\"fake_vise\").vise\n";
            CHECK(dir.write("lib/phone_app.luau", shim + phone_app_src));
            const std::string source = "local real = vise\n" + shim + arcade_src + R"lua(
                local fake = require("fake_vise")
                local steps = { "F9", "ENTER", "", "BACKSPACE", "BACKSPACE" }
                local n = 0
                real.on_tick(function(dt)
                    n += 1
                    if n <= #steps then
                        fake.key = steps[n]
                        fake.tick(dt)
                    end
                end)
            )lua";
            CHECK(dir.write("demo.luau", source));

            Host host;
            CHECK(host.start());
            CHECK(host.set_ui_bridge(&ui_bridge) == VISE_OK);
            CHECK(host.watch(dir.path) == VISE_OK);
            CHECK(host.core.dispatch(0.0) == VISE_OK);
            CHECK(host.core.dispatch(0.25) == VISE_OK); // F9 opens the app
            CHECK(host.core.dispatch(0.016) == VISE_OK); // ENTER launches the canvas
            const unsigned updates_before = ui.update_calls;
            CHECK(host.core.dispatch(0.016) == VISE_OK); // renders one frame
            CHECK(host.logs.reload_failures == 0u && host.logs.tick_failures == 0u);
            CHECK(ui.update_calls == updates_before + 1u);
            ui.draw_canvas_calls = 0u;
            CHECK(host.dispatch_ui(0) == VISE_OK);
            CHECK(ui.draw_canvas_calls == 1u);

            CHECK(host.core.dispatch(0.016) == VISE_OK); // Back: canvas -> launcher
            ui.draw_canvas_calls = 0u;
            ui.draw_rect_calls = 0u;
            CHECK(host.dispatch_ui(0) == VISE_OK);
            CHECK(ui.draw_canvas_calls == 0u && ui.draw_rect_calls > 0u);

            CHECK(host.core.dispatch(0.016) == VISE_OK); // Back: closes the app
            CHECK(host.logs.tick_failures == 0u);
            ui.draw_rect_calls = 0u;
            CHECK(host.dispatch_ui(0) == VISE_OK);
            CHECK(ui.draw_rect_calls == 0u && host.logs.ui_failures == 0u);

            CHECK(host.set_ui_bridge(nullptr) == VISE_OK);
            host.plugin.stop();
        }

        {
            TempDir dir("phone-big-canvas");
            CHECK(!dir.path.empty());
            std::error_code ec;
            std::filesystem::create_directories(dir.path / "lib", ec);
            CHECK(!ec);
            CHECK(dir.write("lib/phone_app.luau", phone_app_src));
            CHECK(dir.write("demo.luau", R"lua(
                local PhoneApp = require("phone_app")
                local canvas = PhoneApp.create_canvas(256, 256)
                local function at(x, y)
                    return buffer.readu32(canvas.pixels, (y * 256 + x) * 4)
                end
                vise.on_tick(function()
                    canvas:clear(1, 2, 3, 4)
                    assert(at(0, 0) == 0x04030201 and at(255, 0) == 0x04030201 and at(255, 255) == 0x04030201)
                    canvas:fill_rect(1, 1, 254, 254, 5, 6, 7, 8)
                    assert(at(1, 1) == 0x08070605 and at(254, 1) == 0x08070605 and at(254, 254) == 0x08070605)
                    assert(at(0, 1) == 0x04030201 and at(255, 254) == 0x04030201)
                    assert(at(1, 0) == 0x04030201 and at(254, 255) == 0x04030201)
                    assert(canvas:present() == true)
                    vise.log("big_canvas_ok")
                end)
            )lua"));

            Host host;
            CHECK(host.start());
            CHECK(host.set_ui_bridge(&ui_bridge) == VISE_OK);
            CHECK(host.watch(dir.path) == VISE_OK);
            CHECK(host.core.dispatch(0.0) == VISE_OK);
            CHECK(host.core.dispatch(0.25) == VISE_OK);
            CHECK(host.logs.reload_failures == 0u && host.logs.tick_failures == 0u);
            CHECK(host.logs.last_info() == "big_canvas_ok");

            CHECK(host.set_ui_bridge(nullptr) == VISE_OK);
            host.plugin.stop();
        }

        {
            // Without the overlay bridge (enable_overlay = false) the example says why nothing shows.
            TempDir dir("phone-no-overlay");
            CHECK(!dir.path.empty());
            std::error_code ec;
            std::filesystem::create_directories(dir.path / "lib", ec);
            CHECK(!ec);
            CHECK(dir.write("lib/phone_app.luau", phone_app_src));
            CHECK(dir.write("demo.luau", arcade_src));

            Host host;
            CHECK(host.start());
            CHECK(host.watch(dir.path) == VISE_OK);
            CHECK(host.core.dispatch(0.0) == VISE_OK);
            CHECK(host.core.dispatch(0.25) == VISE_OK);
            CHECK(host.logs.reload_failures == 0u && host.logs.tick_failures == 0u);
            bool hinted = false;
            for (const auto& line : host.logs.infos)
                hinted = hinted || line.find("enable_overlay = true") != std::string::npos;
            CHECK(hinted);
            host.plugin.stop();
        }
    }

    return true;
}

bool modder_dx_tests()
{
    const auto examples_dir = std::filesystem::path(luau_examples_dir);
    const auto lib_src_dir = examples_dir.parent_path() / "lib";

    auto copy_libs = [&](const TempDir& dir) -> bool {
        std::error_code ec;
        if (!std::filesystem::create_directories(dir.path / "lib", ec) && ec)
            return false;
        for (const auto& entry : std::filesystem::directory_iterator(lib_src_dir, ec)) {
            if (entry.path().extension() != ".luau")
                continue;
            std::string src;
            if (!read_file_text(entry.path(), src))
                return false;
            std::ofstream out(dir.path / "lib" / entry.path().filename(),
                              std::ios::binary | std::ios::trunc);
            out.write(src.data(), static_cast<std::streamsize>(src.size()));
            if (!out)
                return false;
        }
        return !ec;
    };

    // 1. Live Per-Mod Frame-Time Profiler (`vise.perf`) + `perf_hud.luau` smoke.
    {
        TempDir dir("modder-dx-perf");
        CHECK(!dir.path.empty());
        CHECK(copy_libs(dir));

        std::string perf_hud_src;
        CHECK(read_file_text(examples_dir / "perf_hud.luau", perf_hud_src));
        CHECK(dir.write("perf_hud.luau", perf_hud_src));
        CHECK(dir.write("worker_heavy.luau", R"lua(
            local acc = 0
            vise.on_tick(function()
                for i = 1, 2000 do
                    acc = (acc + i) % 1000003
                end
            end)
        )lua"));
        CHECK(dir.write("perf_verify.luau", R"lua(
            local step = 0
            local t0 = vise.perf.now_ms()
            assert(type(t0) == "number" and t0 >= 0)
            vise.on_tick(function()
                step += 1
                if step == 4 then
                    local snap = vise.perf.stats()
                    assert(type(snap) == "table")
                    assert(snap.ticks >= 3)
                    assert(snap.total_last_ms >= 0 and snap.total_avg_ms >= 0 and snap.total_max_ms >= snap.total_last_ms)
                    assert(type(snap.scripts) == "table" and #snap.scripts == 3)
                    local found = {}
                    for i, s in ipairs(snap.scripts) do
                        assert(type(s.name) == "string" and #s.name > 0)
                        assert(s.ticks >= 2)
                        assert(s.last_ms >= 0 and s.avg_ms >= 0 and s.max_ms >= s.last_ms and s.total_ms >= 0)
                        assert(s.memory_kb > 0)
                        assert(s.handlers >= 1)
                        assert(s.timers >= 0)
                        found[s.name] = true
                        if i > 1 then
                            assert(snap.scripts[i - 1].avg_ms >= s.avg_ms)
                        end
                    end
                    assert(found["perf_hud.luau"] and found["worker_heavy.luau"] and found["perf_verify.luau"])
                    local t1 = vise.perf.now_ms()
                    assert(t1 >= t0)
                    local ticks_before = vise.stats().ticks
                    vise.perf.reset()
                    local after = vise.perf.stats()
                    assert(after.ticks == 0 and after.total_max_ms == 0)
                    for _, s in ipairs(after.scripts) do
                        assert(s.ticks == 0 and s.max_ms == 0 and s.avg_ms == 0)
                    end
                    assert(vise.stats().ticks == ticks_before)
                    vise.log("perf_api_ok")
                end
            end)
        )lua"));

        Host host;
        CHECK(host.start());
        CHECK(host.watch(dir.path) == VISE_OK);
        CHECK(host.core.dispatch(0.0) == VISE_OK);
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        for (int i = 0; i < 5; ++i)
            CHECK(host.core.dispatch(0.05) == VISE_OK);
        CHECK(host.logs.reload_failures == 0u && host.logs.tick_failures == 0u);
        bool saw_ok = false;
        for (const auto& line : host.logs.infos)
            saw_ok = saw_ok || line == "perf_api_ok";
        CHECK(saw_ok);
        host.plugin.stop();
    }

    // 2. Compact 4K `ui_kit` Density Mode (normal / compact / auto + lossless restore).
    {
        TempDir dir("modder-dx-density");
        CHECK(!dir.path.empty());
        CHECK(copy_libs(dir));
        CHECK(dir.write("density_test.luau", R"lua(
            local UI = require("ui_kit")
            local Look = UI.look
            local Draw = UI.draw
            Draw.use("record")

            assert(UI.density() == "normal" and UI.density_mode() == "normal")
            local norm_panel_w = Look.pause.panel_w
            local norm_home_pitch = Look.pause.home_pitch
            local norm_sub_pitch = Look.pause.sub_pitch
            local norm_page_pitch = Look.page.pitch
            local norm_hint_btn = Look.hints.button
            local norm_home_rows = Look.pause.max_rows(true)
            local norm_sub_rows = Look.pause.max_rows(false)
            local panel = UI.panel({ title = "Info", lines = { "A", "B" } })
            local norm_pw, norm_ph = panel:size()

            assert(UI.set_density("compact") == "compact")
            assert(UI.density() == "compact" and UI.density_mode() == "compact" and Look.is_compact())
            assert(Look.pause.panel_w < norm_panel_w)
            assert(Look.pause.home_pitch < norm_home_pitch)
            assert(Look.pause.sub_pitch < norm_sub_pitch)
            assert(Look.page.pitch < norm_page_pitch)
            assert(Look.hints.button < norm_hint_btn)
            assert(Look.pause.max_rows(true) > norm_home_rows)
            assert(Look.pause.max_rows(false) > norm_sub_rows)
            local comp_pw, comp_ph = panel:size()
            assert(comp_pw < norm_pw and comp_ph < norm_ph)

            -- Switching back to normal restores exact baseline dimensions.
            assert(UI.set_density("normal") == "normal")
            assert(Look.pause.panel_w == norm_panel_w)
            assert(Look.pause.home_pitch == norm_home_pitch)
            assert(Look.pause.sub_pitch == norm_sub_pitch)
            assert(Look.page.pitch == norm_page_pitch)
            assert(Look.hints.button == norm_hint_btn)
            local rest_pw, rest_ph = panel:size()
            assert(rest_pw == norm_pw and rest_ph == norm_ph)

            -- Auto density reacts to screen resolution (1080p -> normal, 4K -> compact).
            Draw.set_screen(1920, 1080)
            assert(UI.set_density("auto") == "normal")
            assert(UI.density_mode() == "auto" and UI.density() == "normal")

            local screen_w, screen_h = 3840, 2160
            UI.hooks.screen = function() return screen_w, screen_h end
            local page = UI.page({
                title = "Compact Test",
                tabs = { { name = "General", rows = {
                    UI.toggle("Toggle", true),
                    UI.choice("Mode", { "A", "B" }, 1),
                    UI.slider("Speed", { min = 0, max = 10, value = 5 }),
                } } },
            })
            page:open()

            local tick_n = 0
            vise.on_tick(function(dt)
                tick_n += 1
                UI.tick(dt)
                if tick_n == 1 then
                    assert(UI.density() == "compact")
                    assert(Look.page.pitch < norm_page_pitch)
                    screen_w, screen_h = 1920, 1080
                    Draw.set_screen(screen_w, screen_h)
                elseif tick_n == 2 then
                    assert(UI.density() == "normal")
                    assert(Look.page.pitch == norm_page_pitch)
                    vise.log("density_ok")
                end
            end)
        )lua"));

        Host host;
        CHECK(host.start());
        CHECK(host.watch(dir.path) == VISE_OK);
        CHECK(host.core.dispatch(0.0) == VISE_OK);
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(host.logs.reload_failures == 0u && host.logs.tick_failures == 0u);
        CHECK(host.logs.last_info() == "density_ok");
        host.plugin.stop();
    }

    // 3. Entity-Bound Persistent Metadata (`entity_meta.luau`): GC cleanup + persistence.
    {
        TempDir dir("modder-dx-entity-meta");
        CHECK(!dir.path.empty());
        CHECK(copy_libs(dir));
        CHECK(dir.write("meta_test.luau", R"lua(
            local EntityMeta = require("entity_meta")
            local H1 = "ENT0000000000001"
            local H2 = "ENT0000000000002"
            local H3 = "ENT0000000000003"
            local H4 = "ENT0000000000004"

            local alive = { [H1] = true, [H2] = true, [H3] = true, [H4] = true }
            local dead = { [H2] = false }
            local now_t = 0
            EntityMeta.hooks.entity_exists = function(h) return alive[h] == true end
            EntityMeta.hooks.entity_dead = function(h) return dead[h] == true end
            EntityMeta.hooks.clock = function() return now_t end

            local pruned_log = {}
            EntityMeta.on_prune(function(ent, data, reason)
                table.insert(pruned_log, { ent = ent, reason = reason, tag = data.tag })
            end)

            assert(EntityMeta.set(H1, "tag", "despawn_me"))
            assert(EntityMeta.patch(H2, { tag = "die_me", hp = 100 }, { prune_dead = true }))
            assert(EntityMeta.set(H3, "tag", "expire_me", { ttl_s = 2.0 }))
            assert(EntityMeta.set(H4, "tag", "survivor"))
            assert(EntityMeta.count() == 4)
            assert(EntityMeta.get(H2, "hp") == 100)
            assert(#EntityMeta.entities("tag", "survivor") == 1)

            -- Trigger despawn, death, and TTL expiration.
            alive[H1] = false
            dead[H2] = true
            now_t = 2.5
            local n_pruned = EntityMeta.prune()
            assert(n_pruned == 3)
            assert(EntityMeta.count() == 1)
            assert(EntityMeta.has(H4, "tag") and not EntityMeta.has(H1) and not EntityMeta.has(H2) and not EntityMeta.has(H3))
            local reasons = {}
            for _, item in ipairs(pruned_log) do
                reasons[item.ent] = item.reason
            end
            assert(reasons[H1] == "despawned")
            assert(reasons[H2] == "dead")
            assert(reasons[H3] == "expired")

            -- Scoped store with stable-ID persistence across load/save.
            local veh_store = EntityMeta.scope("vehicles", { auto_save = true })
            assert(veh_store:bind_id(H4, "personal_banshee"))
            assert(veh_store:set(H4, "fuel", 0.62))
            assert(veh_store:set(H4, "plate", "VISE6"))
            assert(veh_store:save())

            local restored = EntityMeta.scope("vehicles_reloaded", { storage_key = "entity_meta:vehicles" })
            assert(restored:load() == 1)
            local H5 = "ENT0000000000005"
            assert(restored:bind_id(H5, "personal_banshee"))
            assert(restored:get(H5, "plate") == "VISE6")
            assert(math.abs(restored:get(H5, "fuel") - 0.62) < 1e-6)
            assert(restored:entity_for_id("personal_banshee") == H5)

            -- A listener that unsubscribes itself while it is told does not hide the next one.
            local once_store = EntityMeta.scope("unsubscribe_in_callback")
            local heard = {}
            local unsubscribe_once
            unsubscribe_once = once_store:on_prune(function()
                table.insert(heard, "once")
                unsubscribe_once()
            end)
            once_store:on_prune(function() table.insert(heard, "always") end)
            local H6 = "ENT0000000000006"
            assert(once_store:set(H6, "k", 1) and once_store:clear_entity(H6))
            assert(table.concat(heard, ",") == "once,always", table.concat(heard, ","))
            assert(once_store:set(H6, "k", 1) and once_store:clear_entity(H6))
            assert(table.concat(heard, ",") == "once,always,always", table.concat(heard, ","))

            vise.log("entity_meta_ok")
        )lua"));

        Host host;
        CHECK(host.start());
        CHECK(host.watch(dir.path) == VISE_OK);
        CHECK(host.core.dispatch(0.0) == VISE_OK);
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.logs.reload_failures == 0u && host.logs.tick_failures == 0u);
        CHECK(host.logs.last_info() == "entity_meta_ok");
        host.plugin.stop();
    }

    // 4. Composable Interaction-Prompt Coordinator (`prompt_hub.luau`): local + cross-script arbitration.
    {
        TempDir dir("modder-dx-prompt-hub");
        CHECK(!dir.path.empty());
        CHECK(copy_libs(dir));

        CHECK(dir.write("prompt_low.luau", R"lua(
            local Hub = require("prompt_hub")
            local next_id = 100
            local active_native = {}
            local pressed_id = nil
            Hub.hooks.player_pos = function() return 0, 0, 0 end
            Hub.hooks.prompt_at = function(x, y, z, text)
                next_id += 1
                active_native[next_id] = { x = x, y = y, z = z, text = text }
                return next_id, nil
            end
            Hub.hooks.prompt_set_text = function(id, text)
                if active_native[id] then active_native[id].text = text; return true, nil end
                return false, "missing"
            end
            Hub.hooks.prompt_exists = function(id) return active_native[id] ~= nil end
            Hub.hooks.prompt_pressed = function(id)
                if pressed_id == id then pressed_id = nil; return true end
                return false
            end
            Hub.hooks.prompt_remove = function(id) active_native[id] = nil; return true, nil end

            local press_count = 0
            local near_label = "OPEN NEAR"
            local far = Hub.register({
                id = "far_box",
                pos = { 4, 0, 0 },
                range = 10,
                priority = 10,
                text = "OPEN FAR",
            })
            local near = Hub.register({
                id = "near_box",
                pos = { 1, 0, 0 },
                range = 10,
                priority = 10,
                cooldown_s = 0.5,
                text = function() return near_label end,
                on_press = function() press_count += 1 end,
            })

            local step = 0
            vise.on_tick(function(dt)
                step += 1
                Hub.tick(dt)
                if step == 1 then
                    -- Tie priority (10 vs 10): closer prompt wins locally.
                    assert(near:is_active() and not far:is_active())
                    -- Trigger press + dynamic text update.
                    for id in pairs(active_native) do pressed_id = id end
                    near_label = "OPENED"
                elseif step == 2 then
                    assert(press_count == 1)
                elseif step == 3 then
                    -- Cooldown suppresses `near_box` so `far_box` takes over cleanly.
                    assert(far:is_active() and not near:is_active())
                elseif step == 6 then
                    -- By tick 6, peer `prompt_high.luau` has claimed priority 50 and displaced us.
                    assert(not near:is_active() and not far:is_active())
                    vise.log("low_yielded_ok")
                elseif step == 8 then
                    -- After `prompt_high.luau` is removed, `near_box` regains control.
                    assert(near:is_active())
                    vise.log("low_recovered_ok")
                end
            end)
        )lua"));

        Host host;
        CHECK(host.start());
        CHECK(host.watch(dir.path) == VISE_OK);
        CHECK(host.core.dispatch(0.0) == VISE_OK);  // poll 1
        CHECK(host.core.dispatch(0.25) == VISE_OK); // poll 2: loads prompt_low, tick 1
        CHECK(host.core.dispatch(0.05) == VISE_OK); // tick 2: press handled, cooldown starts
        CHECK(host.core.dispatch(0.05) == VISE_OK); // tick 3: far takes over during cooldown

        // Drop in a higher-priority peer script and let it take over.
        CHECK(dir.write("prompt_high.luau", R"lua(
            local Hub = require("prompt_hub")
            local next_id = 500
            local active_native = {}
            Hub.hooks.player_pos = function() return 0, 0, 0 end
            Hub.hooks.prompt_at = function(x, y, z, text)
                next_id += 1
                active_native[next_id] = text
                return next_id, nil
            end
            Hub.hooks.prompt_exists = function(id) return active_native[id] ~= nil end
            Hub.hooks.prompt_pressed = function() return false end
            Hub.hooks.prompt_remove = function(id) active_native[id] = nil; return true, nil end

            local vip = Hub.register({
                id = "vip_door",
                pos = { 3, 0, 0 },
                range = 10,
                priority = 50,
                text = "ENTER VIP",
            })
            local n = 0
            vise.on_tick(function(dt)
                n += 1
                Hub.tick(dt)
                if n == 2 then
                    assert(vip:is_active())
                    vise.log("high_active_ok")
                end
            end)
        )lua"));

        CHECK(host.core.dispatch(0.3) == VISE_OK); // tick 4: directory poll sees new high (settles next poll)
        CHECK(host.core.dispatch(0.3) == VISE_OK); // tick 5: high loads + tick 1 (claims priority 50)
        CHECK(host.core.dispatch(0.1) == VISE_OK); // tick 6: high tick 2, low yields
        CHECK(host.logs.reload_failures == 0u && host.logs.tick_failures == 0u);

        // Remove the higher-priority peer script; low script should immediately reclaim.
        std::error_code ec;
        std::filesystem::remove(dir.path / "prompt_high.luau", ec);
        CHECK(!ec);
        CHECK(host.core.dispatch(0.3) == VISE_OK); // tick 7: poll sees removal
        CHECK(host.core.dispatch(0.3) == VISE_OK); // tick 8: high unloads & emits bye, low recovers
        CHECK(host.logs.reload_failures == 0u && host.logs.tick_failures == 0u);

        bool saw_high = false, saw_yielded = false, saw_recovered = false;
        for (const auto& line : host.logs.infos) {
            saw_high = saw_high || line == "high_active_ok";
            saw_yielded = saw_yielded || line == "low_yielded_ok";
            saw_recovered = saw_recovered || line == "low_recovered_ok";
        }
        CHECK(saw_high && saw_yielded && saw_recovered);
        host.plugin.stop();
    }

    return true;
}

bool phone_call_screen_tests()
{
    struct CallBridge {
        bool supported = false;
        bool screen_registered = false;
        uint32_t next_id = 1u;
        uint32_t active_id = 0u;
        uint32_t state = VISE_GAMEUI_PHONE_CALL_IDLE;
        uint32_t applied = 0u;
        uint32_t is_on_call = 0u;
        std::string caller;
        std::string status_text;
        uint64_t icon_key = 0u;
        uint64_t bg_key = 0u;
        uint32_t end_calls = 0u;
        uint32_t groups = 0u;
        int32_t choice = 0;
    } state;

    vise_gameui_api_v1 bridge{};
    bridge.size = sizeof(bridge);
    bridge.version = VISE_GAMEUI_API_VERSION;
    bridge.available = 1u;
    bridge.ctx = &state;
    bridge.status = [](void* ctx, const char** out) -> vise_status_t {
        *out = static_cast<CallBridge*>(ctx)->supported
                   ? "phone=ready; phone_call_screen=ready"
                   : "phone=not_supported; phone_call_screen=not_supported";
        return VISE_OK;
    };
    bridge.phone_call_show = [](void* ctx, const char* caller, const char* status_text,
                                uint64_t icon, uint64_t bg, int32_t initial_state,
                                uint32_t* out_id) -> vise_status_t {
        auto& s = *static_cast<CallBridge*>(ctx);
        if (!s.supported)
            return VISE_ERR_NOT_SUPPORTED;
        if (!caller || !*caller ||
            (initial_state != static_cast<int32_t>(VISE_GAMEUI_PHONE_CALL_RINGING) &&
             initial_state != static_cast<int32_t>(VISE_GAMEUI_PHONE_CALL_CONNECTED)))
            return VISE_ERR_INVALID_ARG;
        s.active_id = s.next_id++;
        s.state = static_cast<uint32_t>(initial_state);
        s.caller = caller;
        s.status_text = status_text ? status_text : "";
        s.icon_key = icon;
        s.bg_key = bg;
        s.is_on_call =
            initial_state == static_cast<int32_t>(VISE_GAMEUI_PHONE_CALL_CONNECTED) ? 1u : 0u;
        s.applied = s.screen_registered ? 1u : 0u;
        *out_id = s.active_id;
        return s.screen_registered ? VISE_OK : VISE_ERR_UNAVAILABLE;
    };
    bridge.phone_call_update = [](void* ctx, uint32_t id, const char* caller,
                                  const char* status_text, uint64_t icon, uint64_t bg,
                                  int32_t next_state) -> vise_status_t {
        auto& s = *static_cast<CallBridge*>(ctx);
        if (!s.supported)
            return VISE_ERR_NOT_SUPPORTED;
        if (s.active_id == 0u || s.active_id != id)
            return VISE_ERR_NOT_FOUND;
        if (caller && *caller)
            s.caller = caller;
        if (status_text && *status_text)
            s.status_text = status_text;
        if (icon != 0u)
            s.icon_key = icon;
        if (bg != 0u)
            s.bg_key = bg;
        if (next_state != -1) {
            s.state = static_cast<uint32_t>(next_state);
            s.is_on_call =
                next_state == static_cast<int32_t>(VISE_GAMEUI_PHONE_CALL_CONNECTED) ? 1u : 0u;
        }
        s.applied = s.screen_registered ? 1u : 0u;
        return s.screen_registered ? VISE_OK : VISE_ERR_UNAVAILABLE;
    };
    bridge.phone_call_end = [](void* ctx, uint32_t id) -> vise_status_t {
        auto& s = *static_cast<CallBridge*>(ctx);
        if (!s.supported)
            return VISE_ERR_NOT_SUPPORTED;
        if (id != 0u && s.active_id != id)
            return VISE_ERR_NOT_FOUND;
        ++s.end_calls;
        s.active_id = 0u;
        s.state = VISE_GAMEUI_PHONE_CALL_ENDED;
        s.applied = 0u;
        s.is_on_call = 0u;
        return VISE_OK;
    };
    bridge.phone_call_state = [](void* ctx, vise_gameui_phone_call_info_t* out) -> vise_status_t {
        auto& s = *static_cast<CallBridge*>(ctx);
        out->size = sizeof(*out);
        out->state = s.state;
        out->active_id = s.active_id;
        out->screen_registered = s.screen_registered ? 1u : 0u;
        out->applied = s.applied;
        out->is_on_call = s.is_on_call;
        out->can_launch = 0u;
        out->reserved = 0u;
        return VISE_OK;
    };

    // Legacy table without phone_call_* pointers returns not_supported cleanly.
    {
        auto legacy = bridge;
        legacy.size = static_cast<uint32_t>(offsetof(vise_gameui_api_v1, phone_call_show));
        Host host;
        CHECK(host.start() && host.set_gameui_bridge != nullptr);
        CHECK(host.set_gameui_bridge(&legacy) == VISE_OK);
        CHECK(host.queue(R"lua(
            local id, err = vise.gameui.phone.call_show("The Handler")
            assert(id == false and err == "not_supported")
            local ok, why = vise.gameui.phone.call_update(1, "X")
            assert(ok == false and why == "not_supported")
            local ended, ewhy = vise.gameui.phone.call_end(1)
            assert(ended == false and ewhy == "not_supported")
            local info, swhy = vise.gameui.phone.call_state()
            assert(info == false and swhy == "not_supported")
            vise.log("LEGACY_CALL_OK")
        )lua") == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(has_info(host.logs, "LEGACY_CALL_OK"));
        host.plugin.stop();
    }

    // Raw vise.gameui.phone.call_* lifecycle, armed vs live, validation, and auto-cleanup on unload.
    {
        state = {};
        state.supported = true;
        state.screen_registered = false;
        Host host;
        CHECK(host.start() && host.set_gameui_bridge != nullptr);
        CHECK(host.set_gameui_bridge(&bridge) == VISE_OK);
        CHECK(host.queue(R"lua(
            local bad, berr = vise.gameui.phone.call_show("Handler", "Ring", nil, nil, "bogus")
            assert(bad == false and berr == "invalid_arg")
            local id, err = vise.gameui.phone.call_show("The Handler", "Incoming", "0x1234", "0x5678", "ringing")
            assert(type(id) == "number" and id == 1 and err == "unavailable")
            local st = vise.gameui.phone.call_state()
            assert(type(st) == "table" and st.state == "ringing" and st.active_id == 1)
            assert(st.screen_registered == false and st.applied == false and st.is_on_call == false and st.can_launch == false)
            local wrong, werr = vise.gameui.phone.call_update(999, "Nobody")
            assert(wrong == false and werr == "not_found")
            vise.log("CALL_ARMED_OK")
        )lua") == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(has_info(host.logs, "CALL_ARMED_OK"));
        CHECK(state.caller == "The Handler" && state.status_text == "Incoming" &&
              state.icon_key == 0x1234u && state.bg_key == 0x5678u && state.active_id == 1u);
        // Stopping/unloading the script automatically ends its owned call.
        host.plugin.stop();
        CHECK(state.end_calls == 1u && state.active_id == 0u);
        CHECK(host.logs.reload_failures == 0u && host.logs.tick_failures == 0u);
    }

    // Live UiCallScreen flow: ringing -> connected -> explicit call_end.
    {
        state = {};
        state.supported = true;
        state.screen_registered = true;
        Host host;
        CHECK(host.start() && host.set_gameui_bridge != nullptr);
        CHECK(host.set_gameui_bridge(&bridge) == VISE_OK);
        CHECK(host.queue(R"lua(
            local id, err = vise.gameui.phone.call_show("Diana", "Ringing...", 0, 0, "ringing")
            assert(type(id) == "number" and err == nil)
            local ok, uerr = vise.gameui.phone.call_update(id, nil, "00:05", nil, nil, "connected")
            assert(ok == true and uerr == nil)
            local st = vise.gameui.phone.call_state()
            assert(st.state == "connected" and st.applied == true and st.is_on_call == true and st.screen_registered == true)
            local eok, eerr = vise.gameui.phone.call_end(id)
            assert(eok == true and eerr == nil)
            local st2 = vise.gameui.phone.call_state()
            assert(st2.state == "ended" and st2.active_id == 0)
            vise.log("CALL_LIVE_OK")
        )lua") == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(has_info(host.logs, "CALL_LIVE_OK"));
        CHECK(state.end_calls == 1u);
        host.plugin.stop();
        CHECK(host.logs.reload_failures == 0u && host.logs.tick_failures == 0u);
    }

    // GameUI facade + native adapter integration.
    {
        state = {};
        state.supported = true;
        state.screen_registered = true;
        const auto lib = std::filesystem::path(luau_examples_dir).parent_path() / "lib";
        TempDir dir("phone-call-screen");
        CHECK(!dir.path.empty());
        std::error_code ec;
        CHECK(std::filesystem::create_directories(dir.path / "lib", ec) && !ec);
        for (const char* name : {"game_ui", "game_ui_native", "prompt_helpers", "list_menu_helpers"}) {
            std::string source;
            const auto path = std::string(name) + ".luau";
            CHECK(read_file_text(lib / path, source));
            CHECK(dir.write(("lib/" + path).c_str(), source));
        }
        CHECK(dir.write("call_screen.luau", R"lua(
            local GameUI = require("game_ui")
            local ran = false
            vise.on_tick(function()
                if ran then
                    return
                end
                ran = true
                GameUI.update()
                assert(GameUI.capabilities.phone_call == "native")
                local id, err = GameUI.phone.call_show({
                    caller = "Contract Broker",
                    status = "Incoming Call",
                    icon_key = "0xABCD",
                    state = "ringing",
                })
                assert(type(id) == "number" and err == nil)
                local ok, uerr = GameUI.phone.call_update(id, { status = "Connected", state = "connected" })
                assert(ok == true and uerr == nil)
                local info, serr = GameUI.phone.call_state()
                assert(type(info) == "table" and serr == nil and info.state == "connected" and info.is_on_call == true)
                GameUI.close_all()
                local after = GameUI.phone.call_state()
                assert(after.state == "ended" and after.active_id == 0)
                vise.log("CALL_FACADE_OK")
            end)
        )lua"));
        Host host;
        CHECK(host.start() && host.set_gameui_bridge != nullptr);
        CHECK(host.set_gameui_bridge(&bridge) == VISE_OK);
        CHECK(host.watch(dir.path) == VISE_OK);
        for (int i = 0; i < 4 && !has_info(host.logs, "CALL_FACADE_OK"); ++i)
            CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(has_info(host.logs, "CALL_FACADE_OK"));
        CHECK(state.caller == "Contract Broker" && state.status_text == "Connected" &&
              state.icon_key == 0xABCDu && state.end_calls >= 1u);
        host.plugin.stop();
        CHECK(host.logs.reload_failures == 0u && host.logs.tick_failures == 0u);
    }
    // Drive PhoneComms through the native call bridge without creating legacy prompt groups.
    {
        state = {};
        state.supported = true;
        bridge.group_show = [](void* ctx, const char*, const char* const*,
                               uint32_t, uint32_t* id) -> vise_status_t {
            auto& s = *static_cast<CallBridge*>(ctx);
            *id = ++s.groups;
            return VISE_OK;
        };
        bridge.group_poll = [](void*, uint32_t, int32_t* choice) -> vise_status_t {
            *choice = 0;
            return VISE_OK;
        };
        bridge.group_close = [](void*, uint32_t) -> vise_status_t { return VISE_OK; };
        TempDir dir("phone-comms-input");
        std::error_code ec;
        CHECK(std::filesystem::create_directories(dir.path / "lib", ec) && !ec);
        std::string source;
        CHECK(read_file_text(std::filesystem::path(luau_examples_dir).parent_path() /
                             "lib/phone_comms.luau", source));
        CHECK(dir.write("lib/phone_comms.luau", source));
        CHECK(dir.write("incoming.luau", R"lua(
            local calls = require("phone_comms")
            local sam = calls.contact({ id = "sam", name = "Sam", callable = false })
            local tick = 0
            vise.on_tick(function()
                tick += 1
                if tick == 1 then
                    assert(calls.incoming_call(sam, {
                        on_answer = function() vise.log("ANSWERED") end,
                        on_decline = function() vise.log("DECLINED") end,
                        on_hangup = function(_, why) vise.log("ENDED " .. why) end,
                    }))
                elseif tick == 2 then
                    assert(sam:answer())
                elseif tick == 7 then
                    assert(sam:hangup())
                elseif tick == 8 then
                    assert(calls.incoming_call(sam, {
                        on_answer = function() vise.log("ANSWERED") end,
                        on_decline = function() vise.log("DECLINED") end,
                        on_hangup = function(_, why) vise.log("ENDED " .. why) end,
                    }))
                elseif tick == 9 then
                    assert(sam:decline())
                end
            end)
        )lua"));
        Host host;
        CHECK(host.start() && host.set_gameui_bridge != nullptr);
        CHECK(host.set_gameui_bridge(&bridge) == VISE_OK && host.watch(dir.path) == VISE_OK);
        // Wait for watcher to load incoming.luau and ring through native call bridge (no generic prompt group).
        for (int i = 0; i < 4 && state.state != VISE_GAMEUI_PHONE_CALL_RINGING; ++i)
            CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(state.groups == 0u && state.state == VISE_GAMEUI_PHONE_CALL_RINGING);
        // Tick 2: answer transitions to connected with 00:00 timer.
        CHECK(host.core.dispatch(0.25) == VISE_OK && has_info(host.logs, "ANSWERED"));
        CHECK(state.groups == 0u && state.state == VISE_GAMEUI_PHONE_CALL_CONNECTED &&
              state.status_text == "00:00");
        // Ticks 3..6: 1.0s elapsed updates timer to 00:01.
        for (int i = 0; i < 4; ++i)
            CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(state.status_text == "00:01");
        // Tick 7: hangup ends call #1.
        CHECK(host.core.dispatch(0.25) == VISE_OK && has_info(host.logs, "ENDED hangup"));
        // Tick 8: call #2 rings.
        CHECK(host.core.dispatch(0.25) == VISE_OK &&
              state.state == VISE_GAMEUI_PHONE_CALL_RINGING && state.groups == 0u);
        // Tick 9: decline ends call #2.
        CHECK(host.core.dispatch(0.25) == VISE_OK && has_info(host.logs, "DECLINED"));
        CHECK(state.end_calls == 2u && !state.active_id && has_info(host.logs, "ENDED decline"));
        CHECK(state.groups == 0u);
        host.plugin.stop();
        CHECK(host.logs.reload_failures == 0u && host.logs.tick_failures == 0u);
    }
    return true;
}

// The clock and date functions a script needs (vise.time, over Luau's os library, whose
// global stays absent), and a callback stopped for running too long saying where it was.
bool script_basics_tests()
{
    // Part 1: vise.time.now / date / clock / diff; the os global stays absent.
    {
        Host host;
        CHECK(host.start());
        CHECK(host.queue(R"(
            assert(os == nil)
            local now = vise.time.now()
            assert(type(now) == "number" and now > 1700000000)
            assert(vise.time.date("!%Y-%m-%d %H:%M:%S", 0) == "1970-01-01 00:00:00")
            local t = vise.time.date("!*t", 86400 + 3600)
            assert(t.year == 1970 and t.month == 1 and t.day == 2 and t.hour == 1)
            assert(type(vise.time.date()) == "string")
            local noon = vise.time.now({year = 2026, month = 1, day = 1, hour = 12})
            assert(type(noon) == "number" and noon > 1700000000)
            assert(type(vise.time.clock()) == "number" and vise.time.clock() >= 0)
            assert(vise.time.diff(10, 4) == 6)
            assert(math.abs(vise.time.diff(10.9, 4.1) - 6.8) < 1e-9) -- not cut to whole seconds
            assert(not pcall(vise.time.date, {}))
            -- Numbers Luau would cast to int or time_t unchecked (undefined behaviour) are refused.
            local function refused(f, ...)
                local ok, err = pcall(f, ...)
                return not ok and string.find(tostring(err), "range", 1, true) ~= nil
            end
            assert(refused(vise.time.now, {year = 0 / 0, month = 1, day = 1}))
            assert(refused(vise.time.now, {year = 1e12, month = 1, day = 1}))
            assert(refused(vise.time.now, {year = 1e8, month = 1, day = 1})) -- would overflow Luau's int date maths
            assert(refused(vise.time.now, {year = 2026, month = 1e8, day = 1}))
            assert(vise.time.now({year = 1970, month = 1, day = 2, hour = 0}) == 86400) -- fields are UTC
            assert(refused(vise.time.now, {year = 2026, month = 1, day = 1, sec = math.huge}))
            assert(refused(vise.time.date, "%Y", 0 / 0))
            assert(refused(vise.time.date, "%Y", 1e300))
            assert(refused(vise.time.diff, 0 / 0, 1))
            assert(refused(vise.time.diff, 1, -math.huge))
            assert(vise.time.now({year = 2026, month = 13, day = 1}) > 1700000000) -- out-of-range months still roll over
            -- A date before 1970 cannot be turned into a time on any system (Luau works it out
            -- itself); it raises an error, never a nil the types do not allow.
            local ok_old, err_old = pcall(vise.time.now, {year = 1900, month = 1, day = 1})
            assert(not ok_old and string.find(tostring(err_old), "before 1970", 1, true), tostring(err_old))
            -- Local dates before 1970 are refused on every system (Luau refuses them itself).
            local ok_local, err_local = pcall(vise.time.date, "%Y", -1e9)
            assert(not ok_local and string.find(tostring(err_local), "on this system", 1, true), tostring(err_local))
            -- A UTC time the C library cannot show as a date (Windows: before 1970, after 3000)
            -- raises an error that says so.
            for _, convert in {
                function() return vise.time.date("!%Y", -1e9) end,
                function() return vise.time.date("!*t", -1e9) end,
            } do
                local ok, result = pcall(convert)
                assert((ok and result ~= nil) or (not ok and string.find(tostring(result), "on this system", 1, true)),
                    "unconvertible time gave " .. tostring(result))
                assert(ok == (vise.platform() ~= "windows"), "expected Windows to refuse, got " .. tostring(result))
            end
            assert(not pcall(function() vise.time.now = nil end))
            assert(not pcall(function() vise.time = nil end))
            vise.log("os_ok:" .. vise.time.date("!%Y", 0))
        )") == VISE_OK);
        CHECK(host.core.dispatch(0.0) == VISE_OK);
        CHECK(host.logs.reload_failures == 0);
        CHECK(host.logs.last_info() == "os_ok:1970");
        host.plugin.stop();
    }

    const auto has_error = [](const Logs& logs, std::string_view needle) {
        for (const auto& line : logs.errors)
            if (line.find(needle) != std::string::npos)
                return true;
        return false;
    };
    const auto count_errors = [](const Logs& logs, std::string_view needle) {
        std::size_t n = 0;
        for (const auto& line : logs.errors)
            if (line.find(needle) != std::string::npos)
                ++n;
        return n;
    };

    // Part 2: a timer that never ends names the budget, the function and its line.
    {
        Host host;
        CHECK(host.start());
        CHECK(host.queue("local function spin_forever()\n"
                         "    while true do end\n"
                         "end\n"
                         "vise.timer.after(0, function() spin_forever() end)\n") == VISE_OK);
        CHECK(host.core.dispatch(0.0) == VISE_OK);
        CHECK(host.core.dispatch(0.02) == VISE_OK);
        CHECK(host.logs.timer_failures == 1);
        CHECK(has_error(host.logs, "Luau execution budget exceeded"));
        CHECK(has_error(host.logs, "split long work"));
        CHECK(has_error(host.logs, "  at "));
        CHECK(has_error(host.logs, "spin_forever"));
        CHECK(has_error(host.logs, "offline Luau:2"));
        host.plugin.stop();
    }

    // Part 3: the same from an event handler.
    {
        Host host;
        CHECK(host.start());
        CHECK(host.queue("local function busy_listener()\n"
                         "    local n = 0\n"
                         "    while true do n += 1 end\n"
                         "end\n"
                         "vise.events.on(\"basics.ping\", function() busy_listener() end)\n"
                         "vise.on_tick(function() vise.events.emit(\"basics.ping\", {}) vise.wait(60000) end)\n") ==
              VISE_OK);
        CHECK(host.core.dispatch(0.0) == VISE_OK);
        CHECK(host.core.dispatch(0.02) == VISE_OK);
        CHECK(host.core.dispatch(0.02) == VISE_OK);
        CHECK(host.logs.event_failures >= 1u);
        CHECK(has_error(host.logs, "busy_listener"));
        CHECK(has_error(host.logs, "offline Luau:3"));
        host.plugin.stop();
    }

    // Part 4: a tick handler over budget shows its trace once, not twice.
    {
        Host host;
        CHECK(host.start());
        CHECK(host.queue("local function hot_loop()\n"
                         "    while true do end\n"
                         "end\n"
                         "vise.on_tick(function() hot_loop() end)\n") == VISE_OK);
        CHECK(host.core.dispatch(0.0) == VISE_OK);
        CHECK(host.core.dispatch(0.02) == VISE_OK);
        CHECK(host.logs.tick_failures == 1);
        CHECK(has_error(host.logs, "Luau execution budget exceeded"));
        CHECK(count_errors(host.logs, "hot_loop") == 1u);
        host.plugin.stop();
    }

    // Part 5: an ordinary error keeps its usual message and adds no budget trace.
    {
        Host host;
        CHECK(host.start());
        CHECK(host.queue("vise.timer.after(0, function() error(\"plain failure\") end)\n") == VISE_OK);
        CHECK(host.core.dispatch(0.0) == VISE_OK);
        CHECK(host.core.dispatch(0.02) == VISE_OK);
        CHECK(host.logs.timer_failures == 1);
        CHECK(has_error(host.logs, "plain failure"));
        CHECK(!has_error(host.logs, "split long work"));
        host.plugin.stop();
    }
    return true;
}

// vise.hot: a script hands a copy of its state to the version that replaces it on a reload.
bool hot_reload_tests()
{
    const auto has_error = [](const Logs& logs, std::string_view needle) {
        for (const auto& line : logs.errors)
            if (line.find(needle) != std::string::npos)
                return true;
        return false;
    };
    const auto has_info = [](const Logs& logs, std::string_view needle) {
        for (const auto& line : logs.infos)
            if (line == needle)
                return true;
        return false;
    };
    const std::string counter = R"(
        local state = vise.hot.take() or { n = 0 }
        state.n += 1
        vise.hot.keep(function() return state end)
        vise.log("n=" .. state.n)
    )";

    // Part 1: a counter survives each reload; a fresh load and a second take() get nil.
    {
        Host host;
        CHECK(host.start());
        CHECK(host.queue(R"(
            assert(vise.hot.take() == nil)
            assert(not pcall(function() vise.hot = nil end))
            assert(not pcall(function() vise.hot.take = nil end))
            assert(not pcall(vise.hot.keep, 5))
            vise.hot.keep(function() return { n = 41 } end)
            vise.log("first")
        )") == VISE_OK);
        CHECK(host.core.dispatch(0.0) == VISE_OK);
        CHECK(host.logs.last_info() == "first");
        CHECK(host.queue(counter) == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(host.logs.last_info() == "n=42");
        CHECK(host.queue(counter + "\nassert(vise.hot.take() == nil)\n") == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(host.logs.last_info() == "n=43");
        CHECK(host.queue(counter) == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(host.logs.last_info() == "n=44");
        CHECK(host.logs.reload_failures == 0 && host.logs.errors.empty());
        host.plugin.stop();
    }

    // Part 2: strings with any bytes, buffers, booleans, numbers, any key type, shared tables
    // and cycles come back as they were; the copy is a snapshot.
    {
        Host host;
        CHECK(host.start());
        CHECK(host.queue(R"(
            local shared = { label = "shared" }
            local state = {
                handle = string.char(0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 255),
                list = { 1, 2.5, -3, "four", false },
                nested = { deeper = { deepest = { value = 7 } } },
                a = shared, b = shared,
                buf = buffer.fromstring("ab\0c"),
                twin = buffer.fromstring("ab\0c"),
                [true] = "yes", [10] = "ten", [0.5] = "half",
                ["two words"] = 2,
            }
            state.self = state
            state[shared] = "table key"
            state.buf_again = state.buf
            state.by_buf = { [state.buf] = 7 }
            vise.hot.keep(function() return state end)
            vise.on_tick(function() state.list[1] = 100 end)
        )") == VISE_OK);
        CHECK(host.core.dispatch(0.0) == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(host.queue(R"(
            local s = vise.hot.take()
            assert(type(s) == "table")
            assert(s.handle == string.char(0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 255) and #s.handle == 16)
            assert(s.list[1] == 100 and s.list[2] == 2.5 and s.list[3] == -3)
            assert(s.list[4] == "four" and s.list[5] == false and #s.list == 5)
            assert(s.nested.deeper.deepest.value == 7)
            assert(rawequal(s.a, s.b) and s.a.label == "shared")
            assert(rawequal(s.self, s))
            assert(s[s.a] == "table key")
            assert(buffer.tostring(s.buf) == "ab\0c")
            -- One buffer used twice stays one buffer (so it still finds itself as a key);
            -- two buffers with the same bytes stay two.
            assert(rawequal(s.buf_again, s.buf) and s.by_buf[s.buf] == 7)
            assert(not rawequal(s.twin, s.buf) and buffer.tostring(s.twin) == "ab\0c")
            assert(s[true] == "yes" and s[10] == "ten" and s[0.5] == "half")
            assert(s["two words"] == 2)
            assert(getmetatable(s) == nil)
            vise.log("rich_ok")
        )") == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(host.logs.last_info() == "rich_ok");
        CHECK(host.logs.reload_failures == 0);
        host.plugin.stop();
    }

    // Part 3: a keep function that errors, or returns something that cannot be copied, is
    // logged with where it was; the new version still loads, with nil.
    {
        Host host;
        CHECK(host.start());
        CHECK(host.queue("vise.hot.keep(function() error(\"cannot save\") end)\n") == VISE_OK);
        CHECK(host.core.dispatch(0.0) == VISE_OK);
        CHECK(host.queue(R"(
            assert(vise.hot.take() == nil)
            vise.hot.keep(function() return { ok = 1, inner = { on_hit = function() end } } end)
            vise.log("second")
        )") == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(host.logs.last_info() == "second");
        CHECK(has_error(host.logs, "Luau hot state not kept"));
        CHECK(has_error(host.logs, "cannot save"));
        CHECK(host.queue("assert(vise.hot.take() == nil)\nvise.log(\"third\")\n") == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(host.logs.last_info() == "third");
        CHECK(has_error(host.logs, "cannot keep a function (at state.inner.on_hit)"));
        CHECK(host.logs.reload_failures == 0);
        host.plugin.stop();
    }

    // Part 4: an edit that fails to load leaves the running version and its state alone; the
    // next good edit still gets the state. take() outside init is nil; keep(nil) clears.
    {
        Host host;
        CHECK(host.start());
        CHECK(host.queue(counter) == VISE_OK);
        CHECK(host.core.dispatch(0.0) == VISE_OK);
        CHECK(host.logs.last_info() == "n=1");
        CHECK(host.queue("local broken = (\n") == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(host.logs.reload_failures == 1);
        CHECK(host.queue(counter + R"(
            vise.on_tick(function()
                assert(vise.hot.take() == nil)
                vise.log("tick_take_nil")
                vise.wait(60000)
            end)
        )") == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(has_info(host.logs, "n=2"));
        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(host.logs.last_info() == "tick_take_nil");
        CHECK(host.queue("vise.hot.keep(function() return 5 end)\nvise.hot.keep(nil)\n") == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(host.queue("assert(vise.hot.take() == nil)\nvise.log(\"cleared\")\n") == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(host.logs.last_info() == "cleared");
        CHECK(host.logs.reload_failures == 1 && host.logs.tick_failures == 0);
        host.plugin.stop();
    }

    // Part 5: the keep function cannot call natives, and state over the size limit is refused.
    {
        Host host;
        CHECK(host.start());
        CHECK(host.queue(R"(
            vise.hot.keep(function()
                local ok = pcall(vise.native.call, "PLAYER::PLAYER_PED_ID", "->i32")
                return { native_ok = ok, big = string.rep("x", 4 * 1024 * 1024 + 1) }
            end)
        )") == VISE_OK);
        CHECK(host.core.dispatch(0.0) == VISE_OK);
        CHECK(host.queue("assert(vise.hot.take() == nil)\nvise.log(\"big_refused\")\n") == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(host.logs.last_info() == "big_refused");
        CHECK(has_error(host.logs, "kept state is over 4 MiB (at state.big)"));
        host.plugin.stop();
    }

    // Part 5b: a native that a tick handler calls fine is still refused to the keep function
    // (the native is really there, so only the keep rule can refuse it).
    {
        int calls = 0;
        const auto ping = [](void* user, vise::core::NativeCallContext& ctx) noexcept {
            ++*static_cast<int*>(user);
            ctx.return_count = 1u;
            ctx.returns[0] = 99u;
            return VISE_OK;
        };
        vise::core::NativeRegistry registry;
        CHECK(registry.register_native(0x1122334455667788ULL, ping, &calls, "TEST::PING_NATIVE") ==
              VISE_OK);
        Host host;
        host.core.set_native_registry(&registry);
        CHECK(host.start());
        CHECK(host.queue(R"(
            local done = false
            vise.on_tick(function()
                if done then return end
                done = true
                assert(vise.native.call("TEST::PING_NATIVE", "->i32") == 99)
                vise.log("tick_native_ok")
            end)
            vise.hot.keep(function()
                local ok = pcall(vise.native.call, "TEST::PING_NATIVE", "->i32")
                return ok
            end)
        )") == VISE_OK);
        CHECK(host.core.dispatch(0.0) == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(host.logs.last_info() == "tick_native_ok");
        CHECK(calls == 1);
        CHECK(host.queue("assert(vise.hot.take() == false)\nvise.log(\"no_natives\")\n") == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(host.logs.last_info() == "no_natives");
        CHECK(calls == 1);
        host.plugin.stop();
    }

    // Part 6: saving a watched script keeps its state (the real hot-reload path).
    {
        TempDir dir("hot-reload-watch");
        CHECK(!dir.path.empty());
        CHECK(dir.write("counter.luau", counter + "-- v1\n"));
        Host host;
        CHECK(host.start());
        CHECK(host.watch(dir.path) == VISE_OK);
        auto poll = [&] { return host.core.dispatch(0.25) == VISE_OK; };
        CHECK(poll() && poll());
        CHECK(host.logs.last_info() == "n=1");
        CHECK(dir.write("counter.luau", counter + "-- v2\n"));
        CHECK(poll() && poll());
        CHECK(host.logs.last_info() == "n=2");
        CHECK(dir.write("counter.luau", counter + "-- v3\n"));
        CHECK(poll() && poll());
        CHECK(host.logs.last_info() == "n=3");
        CHECK(host.logs.reload_failures == 0);
        host.plugin.stop();
    }
    return true;
}

// vise.exports: one script provides functions under a name and other scripts call them.
bool exports_tests()
{
    const auto has_error = [](const Logs& logs, std::string_view needle) {
        for (const auto& line : logs.errors)
            if (line.find(needle) != std::string::npos)
                return true;
        return false;
    };
    const auto has_info = [](const Logs& logs, std::string_view needle) {
        for (const auto& line : logs.infos)
            if (line == needle)
                return true;
        return false;
    };
    const auto info_count = [](const Logs& logs, std::string_view needle) {
        return std::count(logs.infos.begin(), logs.infos.end(), needle);
    };

    TempDir dir("exports");
    CHECK(!dir.path.empty());
    const std::string provider = R"(
        local count = 0
        vise.exports.provide("counter.add", function(n)
            count += n
            return count, "ok"
        end)
        vise.exports.provide("counter.fail", function() error("out of stock") end)
        vise.exports.provide("counter.echo", function(...) return ... end)
        vise.exports.provide("counter.bad_return", function() return function() end end)
        vise.exports.provide("counter.spin", function() while true do end end)
        vise.exports.provide("counter.waits", function() vise.wait(10) return 1 end)
        vise.exports.provide("counter.raises_table", function() error({code = 7}) end)
        vise.exports.provide("counter.reenter", function() return vise.exports.call("user.ping") end)
        vise.exports.provide("counter.version", function() return VERSION end)
        vise.exports.provide("counter.ping_native", function() return vise.native.call("TEST::PING_NATIVE", "->i32") end)
        vise.exports.provide("counter.many", function(n) return table.unpack(table.create(n, 1)) end)
        vise.exports.provide("counter.twice", function(n) local t = table.create(n, 1) return t, t end)
        assert(not pcall(vise.exports.call, "counter.ping_native")) -- no natives while loading
        vise.exports.provide("counter.temp", function() return 1 end)
        assert(vise.exports.revoke("counter.temp") == true)
        assert(vise.exports.revoke("counter.temp") == false)
        assert(vise.exports.call("counter.add", 0) == 0) -- its own entry, while still loading
    )";
    CHECK(dir.write("provider.luau", "local VERSION = 1\n" + provider));
    CHECK(dir.write("user.luau", R"(
        vise.exports.provide("user.ping", function() return "pong" end)
        vise.exports.provide("user.recurse", function(n) return vise.exports.call("user.recurse", n + 1) end)
        assert(not pcall(function() vise.exports = nil end))
        assert(not pcall(function() vise.exports.call = nil end))
        assert(not pcall(vise.exports.provide, "", function() end))
        assert(not pcall(vise.exports.provide, string.rep("n", 129), function() end))
        assert(not pcall(vise.exports.provide, "user.not_function", 5))
        local done = false
        vise.on_tick(function()
            if done then
                local ok, v = pcall(vise.exports.call, "counter.version")
                vise.log("version:" .. (ok and tostring(v) or "gone"))
                vise.log("has:" .. tostring(vise.exports.has("counter.add")))
                return
            end
            done = true
            assert(vise.exports.has("counter.add") and not vise.exports.has("counter.temp"))
            local total, status = vise.exports.call("counter.add", 5)
            assert(total == 5 and status == "ok")
            assert(vise.exports.call("counter.add", 2) == 7)

            local ok, err = pcall(vise.exports.call, "counter.fail")
            assert(not ok and string.find(err, "out of stock", 1, true), err)
            assert(string.find(err, "vise.exports.call('counter.fail') failed", 1, true), err)
            assert(string.find(err, "provider.luau:", 1, true), err)

            local nested = { 1, { deep = "y" }, "z", handle = nil }
            local a, b, c, d = vise.exports.call("counter.echo", nested, "two", nil, true)
            assert(a ~= nested and a[2].deep == "y" and a[3] == "z")
            assert(b == "two" and c == nil and d == true)
            assert(select("#", vise.exports.call("counter.echo", 1, nil, nil)) == 3)

            ok, err = pcall(vise.exports.call, "counter.bad_return")
            assert(not ok and string.find(err, "return value 1", 1, true), err)
            ok, err = pcall(vise.exports.call, "counter.echo", function() end)
            assert(not ok and string.find(err, "argument", 1, true), err)
            ok, err = pcall(vise.exports.call, "nobody.home")
            assert(not ok and string.find(err, "no script provides 'nobody.home'", 1, true), err)

            assert(vise.exports.call("counter.reenter") == "pong")
            ok, err = pcall(vise.exports.call, "user.recurse", 0)
            assert(not ok and string.find(err, "call depth", 1, true), err)
            ok, err = pcall(vise.exports.call, "counter.spin")
            assert(not ok and string.find(err, "budget", 1, true), err)
            ok, err = pcall(vise.exports.call, "counter.waits")
            assert(not ok and string.find(err, "cannot pause a function offered with vise.exports.provide", 1, true), err)
            ok, err = pcall(vise.exports.call, "counter.raises_table")
            assert(not ok and string.find(err, "it raised a table instead of a message", 1, true), err)
            assert(vise.exports.call("counter.add", 1) == 8) -- the provider still works

            -- A tick handler may call natives, so the function it calls may too.
            assert(vise.exports.call("counter.ping_native") == 99)
            -- At most 16 results, and 1,024 values in all for the arguments and for the
            -- results: a table passed or returned twice counts twice.
            assert(select("#", vise.exports.call("counter.many", 16)) == 16)
            ok, err = pcall(vise.exports.call, "counter.many", 17)
            assert(not ok and string.find(err, "more than 16 values", 1, true), err)
            local t1, t2 = vise.exports.call("counter.twice", 400)
            assert(#t1 == 400 and #t2 == 400)
            ok, err = pcall(vise.exports.call, "counter.twice", 600)
            assert(not ok and string.find(err, "node limit", 1, true), err)
            local big = table.create(600, 1)
            assert(#vise.exports.call("counter.echo", big) == 600)
            ok, err = pcall(vise.exports.call, "counter.echo", big, big)
            assert(not ok and string.find(err, "node limit", 1, true), err)

            local names = vise.exports.list()
            assert(table.find(names, "counter.add") and table.find(names, "user.ping"))
            assert(not table.find(names, "counter.temp"))
            for i = 2, #names do assert(names[i - 1] < names[i]) end
            vise.log("exports_ok")
        end)
    )"));

    int native_calls = 0;
    const auto ping = [](void* user, vise::core::NativeCallContext& ctx) noexcept {
        ++*static_cast<int*>(user);
        ctx.return_count = 1u;
        ctx.returns[0] = 99u;
        return VISE_OK;
    };
    vise::core::NativeRegistry registry;
    CHECK(registry.register_native(0x1122334455667788ULL, ping, &native_calls,
                                   "TEST::PING_NATIVE") == VISE_OK);

    Host host;
    host.core.set_native_registry(&registry);
    CHECK(host.start());
    CHECK(host.watch(dir.path) == VISE_OK);
    auto poll = [&] { return host.core.dispatch(0.25) == VISE_OK; };
    CHECK(poll() && poll());
    CHECK(has_info(host.logs, "exports_ok"));
    CHECK(native_calls == 1);
    CHECK(host.logs.tick_failures == 0 && host.logs.reload_failures == 0);

    // A different script cannot take a name another script provides.
    CHECK(dir.write("rival.luau", "vise.exports.provide(\"counter.add\", function() return 0 end)\n"));
    CHECK(poll() && poll());
    CHECK(host.logs.reload_failures == 1);
    CHECK(has_error(host.logs, "'counter.add' is already provided by provider.luau"));
    CHECK(std::filesystem::remove(dir.path / "rival.luau"));

    // Saving the provider hands the names to the new version without a gap.
    CHECK(poll() && poll());
    CHECK(has_info(host.logs, "version:1"));
    CHECK(dir.write("provider.luau", "local VERSION = 2\n" + provider));
    CHECK(poll() && poll());
    CHECK(has_info(host.logs, "version:2"));
    CHECK(info_count(host.logs, "version:gone") == 0);
    CHECK(host.logs.reload_failures == 1);

    // An edit that fails to load leaves the running provider in place.
    CHECK(dir.write("provider.luau", "local VERSION = 3\n" + provider + "\nerror('broken')\n"));
    CHECK(poll() && poll());
    CHECK(host.logs.reload_failures == 2);
    CHECK(poll());
    CHECK(host.logs.last_info() == "has:true");
    CHECK(info_count(host.logs, "version:3") == 0);

    // Removing the provider removes its names.
    CHECK(std::filesystem::remove(dir.path / "provider.luau"));
    CHECK(poll() && poll());
    CHECK(host.logs.last_info() == "has:false");
    CHECK(has_info(host.logs, "version:gone"));
    CHECK(host.logs.tick_failures == 0);
    host.plugin.stop();
    return true;
}

// ---------------------------------------------------------------------------
// scripts/lib/debug_draw.luau: world lines/boxes/spheres/labels + values panel.
// ---------------------------------------------------------------------------

struct DebugDrawUi {
    struct Line {
        float x1, y1, x2, y2, r, g, b, a, thickness;
    };
    struct Text {
        float x, y;
        std::string s;
        float r, g, b, a;
    };
    std::vector<Line> lines;
    std::vector<Text> texts;
    unsigned rects = 0;

    void clear()
    {
        lines.clear();
        texts.clear();
        rects = 0;
    }

    const Text* find(std::string_view needle) const
    {
        for (const auto& t : texts) {
            if (t.s.find(needle) != std::string::npos)
                return &t;
        }
        return nullptr;
    }

    vise_luau_ui_bridge_v1 table()
    {
        vise_luau_ui_bridge_v1 b{};
        b.size = sizeof(b);
        b.ctx = this;
        b.begin_window = [](void*, const char*, float, float, float, float, uint32_t) -> int { return 1; };
        b.end_window = [](void*) {};
        b.text = [](void*, const char*) {};
        b.button = [](void*, const char*) -> int { return 0; };
        b.checkbox = [](void*, const char*, int*) -> int { return 0; };
        b.slider_float = [](void*, const char*, float*, float, float) -> int { return 0; };
        b.slider_int = [](void*, const char*, int*, int, int) -> int { return 0; };
        b.separator = [](void*) {};
        b.same_line = [](void*) {};
        b.push_color = [](void*, uint32_t, float, float, float, float) {};
        b.pop_color = [](void*, int) {};
        b.draw_rect = [](void* ctx, float, float, float, float, float, float, float, float, float) {
            ++static_cast<DebugDrawUi*>(ctx)->rects;
        };
        b.draw_text = [](void* ctx, float x, float y, const char* s, float r, float g, float bl, float a) {
            static_cast<DebugDrawUi*>(ctx)->texts.push_back({x, y, s ? s : "", r, g, bl, a});
        };
        b.draw_line = [](void* ctx, float x1, float y1, float x2, float y2, float r, float g, float bl, float a,
                         float thickness) {
            static_cast<DebugDrawUi*>(ctx)->lines.push_back({x1, y1, x2, y2, r, g, bl, a, thickness});
        };
        b.get_viewport_size = [](void*, float* w, float* h) {
            *w = 1000.0f;
            *h = 500.0f;
        };
        return b;
    }
};

// A pinhole camera at the origin looking along +Y: x right, z up.
vise_status_t mock_debug_project(void*, vise::core::NativeCallContext& ctx) noexcept
{
    const uint64_t xy = ctx.arg_u64(0u);
    const float x = std::bit_cast<float>(static_cast<uint32_t>(xy));
    const float y = std::bit_cast<float>(static_cast<uint32_t>(xy >> 32u));
    const float z = std::bit_cast<float>(static_cast<uint32_t>(ctx.arg_u64(1u)));
    auto* out_x = static_cast<float*>(ctx.arg_ptr(2u));
    auto* out_y = static_cast<float*>(ctx.arg_ptr(3u));
    bool on = false;
    if (y > 0.1f && out_x != nullptr && out_y != nullptr) {
        const float sx = 0.5f + (x / y) * 0.5f;
        const float sy = 0.5f - (z / y) * 0.5f;
        on = sx >= 0.0f && sx <= 1.0f && sy >= 0.0f && sy <= 1.0f;
        *out_x = sx;
        *out_y = sy;
    }
    ctx.set_return_u64(on ? 1u : 0u, 0u);
    return VISE_OK;
}

vise_status_t mock_debug_entity_coords(void*, vise::core::NativeCallContext& ctx) noexcept
{
    const uint32_t bx = std::bit_cast<uint32_t>(2.0f);
    const uint32_t by = std::bit_cast<uint32_t>(20.0f);
    const uint32_t bz = std::bit_cast<uint32_t>(0.0f);
    ctx.set_return_u64(static_cast<uint64_t>(bx) | (static_cast<uint64_t>(by) << 32u), 0u);
    ctx.set_return_u64(static_cast<uint64_t>(bz), 1u);
    return VISE_OK;
}

bool debug_draw_tests()
{
    const auto lib = std::filesystem::path(luau_examples_dir).parent_path() / "lib";
    const auto close_to = [](float a, float b) { return std::fabs(a - b) < 0.01f; };

    // The script queues shapes on its own tick count; the library projects them on the next
    // tick, so the HUD after tick N shows what was queued on tick N-1.
    const char* probe = R"lua(
        local Debug = require("debug_draw")
        local n = 0
        local ped = string.rep("\1", 16)

        local ok, err = pcall(Debug.line, 5, { 0, 0, 0 })
        assert(not ok and string.find(tostring(err), "debug_draw: a position", 1, true), tostring(err))
        ok, err = pcall(Debug.sphere, { 1, 2 }, 1)
        assert(not ok and string.find(tostring(err), "needs x, y and z", 1, true), tostring(err))
        -- NaN or infinite positions are refused at the call, not passed on to the HUD.
        for _, bad in { { 0 / 0, 0, 0 }, { x = 1, y = math.huge, z = 0 } } do
            ok, err = pcall(Debug.text, bad, "x")
            assert(not ok and string.find(tostring(err), "finite", 1, true), tostring(err))
        end

        vise.on_tick(function()
            n += 1
            vise.log("dd:tick " .. n)
            if n == 1 then
                Debug.line({ -5, 10, 0 }, { 5, 10, 0 })
                Debug.watch("speed", 12.5)
                Debug.watch("count", 3)
                Debug.watch("pos", { x = 1, y = 2, z = 3 })
                Debug.watch("gone", true)
                Debug.unwatch("gone")
            elseif n == 3 then
                Debug.line({ -5, 10, 0 }, { 5, 10, 0 }, { color = "red", seconds = 1, thickness = 4 })
            elseif n == 8 then
                Debug.box({ x = 0, y = 10, z = 0 }, 1)
            elseif n == 9 then
                Debug.sphere({ 0, 10, 0 }, 1, { color = { 0.1, 0.2, 0.3, 0.5 } })
            elseif n == 10 then
                Debug.text(ped, "suspect")
                Debug.line(ped, { 2, 10, 0 })
                Debug.line({ 0, -10, 0 }, { 0, 10, 0 }) -- partly behind the camera
            elseif n == 12 or n == 13 then
                for _ = 1, 300 do
                    Debug.sphere({ 0, 10, 0 }, 1)
                end
            elseif n == 15 then
                Debug.set_enabled(false)
                Debug.line({ -5, 10, 0 }, { 5, 10, 0 })
            elseif n == 16 then
                assert(Debug.enabled() == false)
                Debug.set_enabled(true)
                for _ = 1, 2100 do
                    Debug.point({ 0, 10, 0 }, { seconds = 60 })
                end
            elseif n == 18 then
                Debug.point({ 0, 10, 0 })
                Debug.clear()
            elseif n == 20 then
                -- Options that are not finite fall back to the defaults instead of reaching the
                -- HUD, where one bad value would stop all drawing.
                Debug.line({ -5, 10, 0 }, { 5, 10, 0 }, { thickness = 0 / 0, color = { 0 / 0, 1, 1e39 } })
                Debug.text({ 0, 10, 0 }, "nan colour", { color = { 1, 0 / 0, 1 } })
                Debug.line({ -5, 10, 0 }, { 5, 10, 0 }, { color = { 2, -1, 0.5, 9 } })
            elseif n == 22 then
                Debug.watch("keep", "x")
            elseif n == 23 then
                -- A new name per entity: the panel keeps 32 rows, the stalest giving way.
                for i = 1, 200 do
                    Debug.watch("e" .. i, i)
                end
            elseif n == 25 then
                Debug.clear()
                Debug.watch(string.rep("k", 300), 1)
            end
        end)
    )lua";

    {
        TempDir dir("debug-draw");
        CHECK(!dir.path.empty());
        CHECK(std::filesystem::create_directories(dir.path / "lib"));
        CHECK(std::filesystem::copy_file(lib / "debug_draw.luau", dir.path / "lib" / "debug_draw.luau"));
        CHECK(dir.write("probe.luau", probe));

        vise::core::NativeRegistry reg;
        CHECK(reg.register_native(0x3374F13934AF2850ULL, mock_debug_project, nullptr,
                                  "GRAPHICS::GET_SCREEN_COORD_FROM_WORLD_COORD") == VISE_OK);
        CHECK(reg.register_native(0x6C660BB25792A0F9ULL, mock_debug_entity_coords, nullptr,
                                  "ENTITY::GET_ENTITY_COORDS") == VISE_OK);

        Host host;
        host.core.set_native_registry(&reg);
        CHECK(host.start());
        DebugDrawUi ui;
        const auto bridge = ui.table();
        CHECK(host.set_ui_bridge(&bridge) == VISE_OK);
        CHECK(host.watch(dir.path) == VISE_OK);

        // Runs until the script has ticked `target` times, then draws one HUD frame.
        const auto latest_tick = [&]() -> int {
            for (auto it = host.logs.infos.rbegin(); it != host.logs.infos.rend(); ++it) {
                if (it->starts_with("dd:tick "))
                    return std::atoi(it->c_str() + 8);
            }
            return 0;
        };
        const auto frame = [&](int target) -> bool {
            for (int guard = 0; latest_tick() < target && guard < 64; ++guard) {
                if (host.core.dispatch(0.25) != VISE_OK)
                    return false;
            }
            if (latest_tick() != target)
                return false;
            ui.clear();
            return host.dispatch_ui(1) == VISE_OK;
        };

        CHECK(host.core.dispatch(0.0) == VISE_OK);
        CHECK(frame(1));
        CHECK(ui.lines.empty());

        // A 10 m line split into 2 m pieces, drawn for one frame in the default green.
        CHECK(frame(2));
        CHECK(ui.lines.size() == 5u);
        CHECK(close_to(ui.lines.front().x1, 250.0f) && close_to(ui.lines.front().y1, 250.0f));
        CHECK(close_to(ui.lines.back().x2, 750.0f) && close_to(ui.lines.back().y2, 250.0f));
        for (std::size_t i = 1; i < ui.lines.size(); ++i)
            CHECK(close_to(ui.lines[i].x1, ui.lines[i - 1].x2));
        CHECK(close_to(ui.lines.front().r, 0.3f) && close_to(ui.lines.front().g, 1.0f) && close_to(ui.lines.front().thickness, 2.0f));
        // The values panel: name and value per row, a removed row is gone.
        CHECK(ui.find("speed") != nullptr && ui.find("12.500") != nullptr);
        CHECK(ui.find("count") != nullptr);
        CHECK(std::any_of(ui.texts.begin(), ui.texts.end(), [](const auto& t) { return t.s == "3"; }));
        CHECK(ui.find("(1.00, 2.00, 3.00)") != nullptr);
        CHECK(ui.find("gone") == nullptr);
        CHECK(ui.find("speed")->r > 0.5f && close_to(ui.find("12.500")->r, 1.0f));
        CHECK(ui.rects >= 1u);

        CHECK(frame(3));
        CHECK(ui.lines.empty());

        // seconds = 1 at 0.25 s ticks: drawn on three frames, gone on the fourth.
        for (int f = 4; f <= 6; ++f) {
            CHECK(frame(f));
            CHECK(ui.lines.size() == 5u);
            CHECK(close_to(ui.lines.front().r, 1.0f) && close_to(ui.lines.front().g, 0.27f));
            CHECK(close_to(ui.lines.front().thickness, 4.0f));
        }
        CHECK(frame(7));
        CHECK(ui.lines.empty());

        // A 1 m cube: 12 edges.
        CHECK(frame(9));
        CHECK(ui.lines.size() == 12u);
        // A sphere: three circles of 24 pieces, in the colour asked for.
        CHECK(frame(10));
        CHECK(ui.lines.size() == 72u);
        CHECK(close_to(ui.lines.front().b, 0.3f) && close_to(ui.lines.front().a, 0.5f));

        // A label over an entity (at 2, 20, 0, lifted 1 m), a line from the entity, and a line
        // that starts behind the camera (only its 4 pieces in front are drawn).
        CHECK(frame(11));
        const auto* label = ui.find("suspect");
        CHECK(label != nullptr);
        CHECK(label->x < 550.0f && label->x > 450.0f);
        CHECK(label->y < 237.5f && label->y > 200.0f);
        CHECK(ui.lines.size() == 9u);
        CHECK(close_to(ui.lines.front().x1, 550.0f) && close_to(ui.lines.front().y1, 250.0f));

        // Old rows turn grey after two seconds without an update.
        CHECK(close_to(ui.find("12.500")->r, 0.55f));

        // 300 one-frame spheres on two ticks: 28 fit in a tick's 4096 points. The rest are not
        // drawn late (their frame is over) and do not pile up; the panel says how many were left out.
        CHECK(frame(13));
        CHECK(ui.lines.size() == 28u * 72u);
        CHECK(ui.find("272 shapes not drawn") != nullptr);
        CHECK(ui.find("shapes waiting") == nullptr);
        CHECK(frame(14));
        CHECK(ui.lines.size() == 28u * 72u);
        CHECK(ui.find("272 shapes not drawn") != nullptr);

        // Turned off on tick 15: nothing drawn; back on at tick 16, the waiting shapes are gone.
        CHECK(frame(15));
        CHECK(ui.lines.empty() && ui.texts.empty() && ui.rects == 0u);
        CHECK(frame(16));
        CHECK(ui.lines.empty());
        CHECK(ui.find("speed") != nullptr);
        CHECK(ui.find("shapes waiting") == nullptr);

        // 2100 points for 60 s: 2048 are kept (the queue's cap), 682 of them fit this tick and
        // the rest wait their turn; the 52 over the cap are left out.
        CHECK(frame(17));
        CHECK(ui.lines.size() == 682u * 3u);
        CHECK(ui.find("1366 shapes waiting") != nullptr);
        CHECK(ui.find("52 shapes not drawn") != nullptr);

        // clear() removes queued shapes and the panel rows.
        CHECK(frame(19));
        CHECK(ui.lines.empty() && ui.texts.empty());

        // Bad thickness and colours: drawn with the defaults, and the HUD keeps drawing.
        CHECK(frame(21));
        CHECK(host.logs.ui_failures == 0);
        CHECK(ui.lines.size() == 10u);
        CHECK(close_to(ui.lines.front().thickness, 2.0f) && close_to(ui.lines.front().r, 0.3f));
        CHECK(close_to(ui.lines.back().r, 1.0f) && close_to(ui.lines.back().g, 0.0f) && close_to(ui.lines.back().a, 1.0f));
        CHECK(ui.find("nan colour") != nullptr);

        // The values panel holds 32 rows: a new name when it is full replaces the row updated
        // longest ago (the oldest of those on a tie), so a name per entity cannot grow it forever.
        const auto has_text = [&](std::string_view s) {
            return std::any_of(ui.texts.begin(), ui.texts.end(), [&](const auto& t) { return t.s == s; });
        };
        CHECK(frame(22));
        CHECK(has_text("keep"));
        CHECK(frame(23));
        const auto entity_rows = std::count_if(ui.texts.begin(), ui.texts.end(), [](const auto& t) {
            return t.s.size() > 1 && t.s[0] == 'e' && t.s.find_first_not_of("0123456789", 1) == std::string::npos;
        });
        CHECK(entity_rows == 32);
        CHECK(has_text("e200") && has_text("e169") && !has_text("e168") && !has_text("keep"));
        // A long name is cut like a long value.
        CHECK(frame(25));
        CHECK(has_text(std::string(45, 'k') + "..."));

        CHECK(host.logs.reload_failures == 0 && host.logs.tick_failures == 0 && host.logs.ui_failures == 0);
        host.plugin.stop();
    }

    // Without the game (no natives): nothing is drawn in the world, the panel still works.
    {
        TempDir dir("debug-draw-offline");
        CHECK(!dir.path.empty());
        CHECK(std::filesystem::create_directories(dir.path / "lib"));
        CHECK(std::filesystem::copy_file(lib / "debug_draw.luau", dir.path / "lib" / "debug_draw.luau"));
        CHECK(dir.write("probe.luau", R"lua(
            local Debug = require("debug_draw")
            vise.on_tick(function()
                Debug.sphere({ 0, 10, 0 }, 1)
                Debug.text(string.rep("\1", 16), "x")
                Debug.watch("state", "idle")
            end)
        )lua"));

        Host host;
        CHECK(host.start());
        DebugDrawUi ui;
        const auto bridge = ui.table();
        CHECK(host.set_ui_bridge(&bridge) == VISE_OK);
        CHECK(host.watch(dir.path) == VISE_OK);
        CHECK(host.core.dispatch(0.0) == VISE_OK);
        for (int i = 0; i < 3; ++i)
            CHECK(host.core.dispatch(0.25) == VISE_OK);
        ui.clear();
        CHECK(host.dispatch_ui(1) == VISE_OK);
        CHECK(ui.lines.empty());
        CHECK(ui.find("state") != nullptr && ui.find("idle") != nullptr);
        CHECK(host.logs.reload_failures == 0 && host.logs.tick_failures == 0 && host.logs.ui_failures == 0);
        host.plugin.stop();
    }
    return true;
}


bool story_tests()
{
    uint32_t node = 0;
    vise::core::NativeRegistry registry;
    const auto run = [](void* user, vise::core::NativeCallContext& call) noexcept {
        *static_cast<uint32_t*>(user) = static_cast<uint32_t>(call.arg_u64(0));
        call.set_return_i32(1);
        return VISE_OK;
    };
    const auto status = [](void* user, vise::core::NativeCallContext& call) noexcept {
        call.set_return_u64(*static_cast<uint32_t*>(user));
        call.set_return_i32(static_cast<int32_t>(vise::story::FlowStatus::queued), 1);
        return VISE_OK;
    };
    CHECK(registry.register_native(vise::story::flow_run_hash, run, &node) == VISE_OK);
    CHECK(registry.register_native(vise::story::flow_status_hash, status, &node) == VISE_OK);
    Host host;
    host.core.set_native_registry(&registry);
    CHECK(host.start());
    CHECK(host.queue(R"luau(
        local list = vise.story.list_missions()
        assert(#list == 266 and list[1].title == "Prologue")
        assert(vise.story.run_flow(list[1].node) == nil)
        vise.on_tick(function()
            local active, missing = vise.story.is_mission_active()
            assert(active == nil and type(missing) == "string")
            local result, reason = vise.story.run_flow("Prologue")
            assert(result == nil and string.find(reason, "ambiguous"))
            assert(vise.story.run_flow(0x100000000) == nil)
            assert(vise.story.run_flow("INT_CHASE"))
            local state, node = vise.story.flow_status()
            assert(state == "queued" and node == 0x8584206E)
            vise.log("story_ok")
        end)
    )luau") == VISE_OK);
    CHECK(host.core.dispatch(0.016) == VISE_OK);
    CHECK(host.logs.reload_failures == 0 && host.logs.tick_failures == 0);
    CHECK(host.logs.last_info() == "story_ok");
    CHECK(node == 0x8584206Eu);
    host.plugin.stop();
    return true;
}

uint32_t v070_parse_u32(std::string_view text)
{
    uint32_t value = 0;
    if (text.empty())
        return 0;
    for (const char ch : text) {
        if (ch < '0' || ch > '9')
            return 0;
        const uint32_t digit = static_cast<uint32_t>(ch - '0');
        if (value > (UINT32_MAX - digit) / 10u)
            return 0;
        value = value * 10u + digit;
    }
    return value;
}

bool v070_saw(const uint32_t* values, uint32_t count, uint32_t want)
{
    for (uint32_t i = 0; i < count; ++i) {
        if (values[i] == want)
            return true;
    }
    return false;
}

bool v070_api_tests()
{
    constexpr uint32_t served_hash = 0x7100ABCDu;
    vise::core::game_ui_text_reset();
    vise::core::GameUiRuntime runtime{};
    runtime.thread_ready = &map_labels_thread;
    runtime.game.text_exists = &map_labels_title_has;
    vise::core::game_ui_set_text_ready(runtime, true);
    const vise_gameui_api_v1* api = vise::core::make_game_ui_api(runtime);
    CHECK(api && api->text_set && api->text_clear && api->text_key);

    TempDir dir("v070-text");
    CHECK(!dir.path.empty());
    CHECK(dir.write("held.luau", R"lua(
        local step = 0
        vise.on_tick(function()
            if step ~= 0 then
                return
            end
            step = 1
            local zero, zero_why = vise.gameui.text_set(0, "nope")
            assert(zero == false and type(zero_why) == "string")
            local empty, empty_why = vise.gameui.text_set(0x7100ABCD, "")
            assert(empty == false and empty_why == "invalid_arg")
            local bad, bad_why = vise.gameui.text_set(0x7100ABCD, string.char(255))
            assert(bad == false and bad_why == "invalid_arg")
            local broken, broken_why = vise.gameui.text_set(0x7100ABCD, string.char(194))
            assert(broken == false and broken_why == "invalid_arg")
            local hash, hash_why = vise.gameui.text_key("Held words")
            assert(type(hash) == "number" and hash_why == nil)
            local again = vise.gameui.text_key("Held words")
            assert(again == hash)
            local set_ok, set_why = vise.gameui.text_set(0x7100ABCD, "Night Drive")
            assert(set_ok == true, tostring(set_why))
            assert(vise.gameui.text_set(0x7100ABCD, "Night Drive 2") == true)
            local missing, missing_why = vise.gameui.text_clear(0x7100ABCE)
            assert(missing == false and missing_why == "not_found")
            assert(vise.gameui.text_clear(0x7100ABCD) == true)
            local stays, stays_why = vise.gameui.text_set(0x7100ABCD, "Stays")
            assert(stays == true, tostring(stays_why))
            vise.log("KEY " .. string.format("%d", hash))
            vise.log("TEXT_OK")
        end)
    )lua"));

    {
        Host host;
        CHECK(host.start());
        CHECK(host.set_gameui_bridge(api) == VISE_OK);
        CHECK(host.watch(dir.path) == VISE_OK);
        for (int i = 0; i < 8 && !has_info(host.logs, "TEXT_OK"); ++i)
            CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(has_info(host.logs, "TEXT_OK"));
        CHECK(host.logs.reload_failures == 0 && host.logs.tick_failures == 0);
        uint32_t held_hash = 0;
        for (const auto& line : host.logs.infos) {
            constexpr std::string_view prefix = "KEY ";
            if (line.compare(0, prefix.size(), prefix) == 0)
                held_hash = v070_parse_u32(std::string_view(line).substr(prefix.size()));
        }
        CHECK(held_hash != 0u && held_hash != served_hash);
        CHECK(vise::core::game_ui_text_is_ours(held_hash));
        CHECK(vise::core::game_ui_text_is_ours(served_hash));
        CHECK(vise::core::game_ui_text_lookup_entry(served_hash) != nullptr);

        std::error_code ec;
        CHECK(dir.write("held.luau", "vise.log('RELOADED')\n"));
        std::filesystem::last_write_time(
            dir.path / "held.luau",
            std::filesystem::file_time_type::clock::now() + std::chrono::seconds(2), ec);
        CHECK(!ec);
        for (int i = 0; i < 8 && !has_info(host.logs, "RELOADED"); ++i)
            CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(has_info(host.logs, "RELOADED"));
        CHECK(host.logs.reload_failures == 0 && host.logs.tick_failures == 0 &&
              host.logs.unload_failures == 0);
        CHECK(!vise::core::game_ui_text_is_ours(held_hash));
        CHECK(!vise::core::game_ui_text_is_ours(served_hash));
        CHECK(vise::core::game_ui_text_lookup_entry(served_hash) == nullptr);
        host.plugin.stop();
    }
    vise::core::game_ui_text_reset();

    struct State {
        uint64_t count_cell[2]{};
        uint32_t count_calls = 0;
        uint64_t get_ped = 99;
        uint32_t get_index = 99;
        uint32_t has_item = 0;
        uint64_t has_ped = 99;
        uint32_t add_item = 0;
        uint32_t add_slot = 99;
        uint64_t add_ped = 99;
        std::pair<uint32_t, int32_t> passes[4]{};
        uint32_t pass_count = 0;
        int32_t durations[2]{-1, -1};
        uint32_t shows = 0;
        uint32_t cleared[4]{};
        uint32_t clear_count = 0;
    } state;

    vise::core::NativeRegistry registry;
    const auto is_running = [](void*, vise::core::NativeCallContext& call) noexcept {
        call.set_return_i32(1);
        return VISE_OK;
    };
    const auto active_count = [](void*, vise::core::NativeCallContext& call) noexcept {
        call.set_return_u64(2);
        return VISE_OK;
    };
    const auto active_node = [](void*, vise::core::NativeCallContext& call) noexcept {
        const uint32_t index = static_cast<uint32_t>(call.arg_u64(0));
        const uint32_t nodes[] = {0x11111111u, 0x22222222u};
        call.set_return_u64(index < 2u ? nodes[index] : 0u);
        return VISE_OK;
    };
    const auto refresh = [](void*, vise::core::NativeCallContext& call) noexcept {
        call.set_return_i32(1);
        return VISE_OK;
    };
    const auto pass_node = [](void* user, vise::core::NativeCallContext& call) noexcept {
        auto& live = *static_cast<State*>(user);
        if (live.pass_count < 4u) {
            live.passes[live.pass_count++] = {
                static_cast<uint32_t>(call.arg_u64(0)),
                static_cast<int32_t>(call.arg_u64(1)),
            };
        }
        call.set_return_i32(1);
        return VISE_OK;
    };
    const auto show = [](void* user, vise::core::NativeCallContext& call) noexcept {
        auto& live = *static_cast<State*>(user);
        if (live.shows < 2u)
            live.durations[live.shows] = static_cast<int32_t>(call.arg_u64(1));
        ++live.shows;
        call.set_return_u64(live.shows == 1u ? 7u : 8u);
        return VISE_OK;
    };
    const auto clear = [](void* user, vise::core::NativeCallContext& call) noexcept {
        auto& live = *static_cast<State*>(user);
        if (live.clear_count < 4u)
            live.cleared[live.clear_count++] = static_cast<uint32_t>(call.arg_u64(0));
        call.set_return_i32(1);
        return VISE_OK;
    };
    const auto count = [](void* user, vise::core::NativeCallContext& call) noexcept {
        auto& live = *static_cast<State*>(user);
        if (live.count_calls < 2u)
            live.count_cell[live.count_calls] = call.arg_u64(0);
        ++live.count_calls;
        call.set_return_u64(3);
        return VISE_OK;
    };
    const auto get_item = [](void* user, vise::core::NativeCallContext& call) noexcept {
        auto& live = *static_cast<State*>(user);
        live.get_ped = call.arg_u64(0);
        live.get_index = static_cast<uint32_t>(call.arg_u64(1));
        call.set_return_u64(0xABCu);
        return VISE_OK;
    };
    const auto has_item = [](void* user, vise::core::NativeCallContext& call) noexcept {
        auto& live = *static_cast<State*>(user);
        live.has_ped = call.arg_u64(0);
        live.has_item = static_cast<uint32_t>(call.arg_u64(1));
        call.set_return_i32(0);
        return VISE_OK;
    };
    const auto add_item = [](void* user, vise::core::NativeCallContext& call) noexcept {
        auto& live = *static_cast<State*>(user);
        live.add_ped = call.arg_u64(0);
        live.add_item = static_cast<uint32_t>(call.arg_u64(1));
        live.add_slot = static_cast<uint32_t>(call.arg_u64(2));
        call.set_return_i32(1);
        return VISE_OK;
    };
    CHECK(registry.register_native(vise::story::flow_is_running_hash, is_running, &state) == VISE_OK);
    CHECK(registry.register_native(vise::story::flow_active_count_hash, active_count, &state) == VISE_OK);
    CHECK(registry.register_native(vise::story::flow_active_node_hash, active_node, &state) == VISE_OK);
    CHECK(registry.register_native(vise::story::flow_refresh_hash, refresh, &state) == VISE_OK);
    CHECK(registry.register_native(vise::story::flow_pass_node_hash, pass_node, &state) == VISE_OK);
    CHECK(registry.register_native(vise::core::subtitle_show_native_hash, show, &state) == VISE_OK);
    CHECK(registry.register_native(vise::core::subtitle_clear_native_hash, clear, &state) == VISE_OK);
    CHECK(registry.register_native(vise::core::wardrobe_item_count_native_hash, count, &state) == VISE_OK);
    CHECK(registry.register_native(vise::core::wardrobe_get_item_native_hash, get_item, &state) == VISE_OK);
    CHECK(registry.register_native(vise::core::wardrobe_has_item_native_hash, has_item, &state) == VISE_OK);
    CHECK(registry.register_native(vise::core::wardrobe_add_item_native_hash, add_item, &state) == VISE_OK);

    TempDir flow_dir("v070-flow");
    CHECK(!flow_dir.path.empty());
    CHECK(flow_dir.write("flow.luau", R"lua(
        assert(vise.story.flow_is_running() == nil)
        local step = 0
        vise.on_tick(function()
            if step ~= 0 then
                return
            end
            step = 1
            assert(vise.story.flow_is_running() == true)
            assert(vise.story.flow_active_count() == 2)
            assert(vise.story.flow_active_node(0) == 0x11111111)
            assert(vise.story.flow_active_node(1) == 0x22222222)
            assert(vise.story.flow_active_node(2) == 0)
            assert(vise.story.flow_active_node(-1) == nil)
            assert(vise.story.flow_refresh() == true)
            assert(vise.story.flow_pass_node(0x11111111) == true)
            assert(vise.story.flow_pass_node(0x22222222, 4) == true)
            assert(vise.story.flow_pass_node(0) == nil)
            assert(vise.story.flow_pass_node(0x11111111, 5) == nil)
            local hello = vise.subtitle.show("Hello", 1500)
            assert(hello == 7)
            assert(vise.subtitle.clear(hello) == true)
            local stay = vise.subtitle.show("Stay")
            assert(stay == 8)
            assert(vise.wardrobe.count() == 3)
            assert(vise.wardrobe.count(0) == 3)
            assert(vise.wardrobe.get(1) == 0xABC)
            assert(vise.wardrobe.has(0xABC) == false)
            assert(vise.wardrobe.add(0xABC, 0, 0) == true)
            vise.log("V070_OK")
        end)
    )lua"));
    Host host;
    host.core.set_native_registry(&registry);
    CHECK(host.start());
    CHECK(host.watch(flow_dir.path) == VISE_OK);
    // Directory watch confirms a file on the second 0.25s poll.
    for (int i = 0; i < 8 && host.logs.last_info() != "V070_OK"; ++i)
        CHECK(host.core.dispatch(0.25) == VISE_OK);
    CHECK(host.logs.reload_failures == 0 && host.logs.tick_failures == 0);
    CHECK(host.logs.last_info() == "V070_OK");
    CHECK(state.count_calls == 2u && state.count_cell[0] == 0u && state.count_cell[1] == 0u);
    CHECK(state.get_ped == 0u && state.get_index == 1u);
    CHECK(state.has_ped == 0u && state.has_item == 0xABCu);
    CHECK(state.add_ped == 0u && state.add_item == 0xABCu && state.add_slot == 0u);
    CHECK(state.pass_count == 2u);
    CHECK(state.passes[0].first == 0x11111111u && state.passes[0].second == 0);
    CHECK(state.passes[1].first == 0x22222222u && state.passes[1].second == 4);
    CHECK(state.durations[0] == 1500 && state.durations[1] == 0);
    CHECK(state.shows == 2u);
    CHECK(v070_saw(state.cleared, state.clear_count, 7u));
    CHECK(!v070_saw(state.cleared, state.clear_count, 8u));
    std::error_code flow_ec;
    CHECK(flow_dir.write("flow.luau", "vise.log('FLOW_RELOADED')\n"));
    std::filesystem::last_write_time(
        flow_dir.path / "flow.luau",
        std::filesystem::file_time_type::clock::now() + std::chrono::seconds(2), flow_ec);
    CHECK(!flow_ec);
    for (int i = 0; i < 8 && !has_info(host.logs, "FLOW_RELOADED"); ++i)
        CHECK(host.core.dispatch(0.25) == VISE_OK);
    CHECK(has_info(host.logs, "FLOW_RELOADED"));
    CHECK(v070_saw(state.cleared, state.clear_count, 8u));
    CHECK(host.logs.tick_failures == 0 && host.logs.unload_failures == 0);
    host.plugin.stop();
    return true;
}

bool gameui_script_resource_release()
{
    struct State {
        uint32_t next_row = 0;
        std::vector<uint32_t> live_rows;
        std::vector<uint32_t> removed_rows;
        std::map<uint64_t, uint32_t> picture_holds;
        std::vector<uint64_t> released_pictures;
        std::map<uint32_t, std::string> texts;
        std::vector<uint32_t> cleared_texts;
    } state;
    constexpr uint32_t text_hash = 0x7100ABCDu;
    constexpr uint64_t file_key = 0xA1u;
    constexpr uint64_t rgba_key = 0xC1u;

    vise_gameui_api_v1 bridge{};
    bridge.size = sizeof(bridge);
    bridge.version = VISE_GAMEUI_API_VERSION;
    bridge.available = 1u;
    bridge.ctx = &state;
    bridge.settings_row_add_ex = [](void* ctx, uint32_t, const char*, int32_t, int32_t,
                                    uint32_t* id) -> vise_status_t {
        auto& live = *static_cast<State*>(ctx);
        *id = ++live.next_row;
        live.live_rows.push_back(*id);
        return VISE_OK;
    };
    bridge.settings_row_remove = [](void* ctx, uint32_t id) -> vise_status_t {
        auto& live = *static_cast<State*>(ctx);
        live.removed_rows.push_back(id);
        const auto it = std::find(live.live_rows.begin(), live.live_rows.end(), id);
        if (it == live.live_rows.end())
            return VISE_ERR_NOT_FOUND;
        live.live_rows.erase(it);
        return VISE_OK;
    };
    bridge.picture_load = [](void* ctx, const char* path, const char*, uint64_t* out) -> vise_status_t {
        if (!path || std::strcmp(path, "a.png") != 0)
            return VISE_ERR_NOT_FOUND;
        auto& live = *static_cast<State*>(ctx);
        *out = 0xA1u;
        ++live.picture_holds[0xA1u];
        return VISE_OK;
    };
    bridge.picture_rgba = [](void* ctx, const char* name, uint32_t, uint32_t, const uint8_t*,
                             size_t, uint64_t* out) -> vise_status_t {
        if (!name || std::strcmp(name, "dot") != 0)
            return VISE_ERR_INVALID_ARG;
        auto& live = *static_cast<State*>(ctx);
        *out = 0xC1u;
        ++live.picture_holds[0xC1u];
        return VISE_OK;
    };
    bridge.picture_release = [](void* ctx, uint64_t key) -> vise_status_t {
        auto& live = *static_cast<State*>(ctx);
        live.released_pictures.push_back(key);
        const auto it = live.picture_holds.find(key);
        if (it == live.picture_holds.end() || it->second == 0u)
            return VISE_ERR_NOT_FOUND;
        if (--it->second == 0u)
            live.picture_holds.erase(it);
        return VISE_OK;
    };
    bridge.text_set = [](void* ctx, uint32_t hash, const char* text) -> vise_status_t {
        static_cast<State*>(ctx)->texts[hash] = text ? text : "";
        return VISE_OK;
    };
    bridge.text_clear = [](void* ctx, uint32_t hash) -> vise_status_t {
        auto& live = *static_cast<State*>(ctx);
        live.cleared_texts.push_back(hash);
        live.texts.erase(hash);
        return VISE_OK;
    };

    TempDir dir("gameui-release");
    CHECK(!dir.path.empty());
    CHECK(dir.write("owner.luau", R"lua(
        local step = 0
        vise.on_tick(function()
            if step ~= 0 then
                return
            end
            step = 1
            local keep = assert(vise.gameui.settings.row_add(1, "Keep"))
            local drop = assert(vise.gameui.settings.row_add(1, "Drop"))
            assert(keep ~= drop)
            assert(vise.gameui.settings.row_remove(drop) == true)
            local first = assert(vise.gameui.picture_load("a.png"))
            local second = assert(vise.gameui.picture_load("a.png"))
            assert(first == second)
            assert(vise.gameui.picture_release(first) == true)
            assert(vise.gameui.picture_rgba("dot", 1, 1, string.char(1, 2, 3, 4)))
            assert(vise.gameui.text_set(0x7100ABCD, "from-a") == true)
            vise.log("OWN_READY")
        end)
    )lua"));
    CHECK(dir.write("writer.luau", R"lua(
        local step = 0
        vise.on_tick(function()
            if step ~= 0 then
                return
            end
            step = 1
            assert(vise.gameui.text_set(0x7100ABCD, "from-b") == true)
            vise.log("WRITER_READY")
        end)
    )lua"));

    Host host;
    CHECK(host.start() && host.set_gameui_bridge);
    CHECK(host.set_gameui_bridge(&bridge) == VISE_OK);
    CHECK(host.watch(dir.path) == VISE_OK);
    for (int i = 0; i < 8 && !(has_info(host.logs, "OWN_READY") && has_info(host.logs, "WRITER_READY"));
         ++i)
        CHECK(host.core.dispatch(0.25) == VISE_OK);
    CHECK(has_info(host.logs, "OWN_READY") && has_info(host.logs, "WRITER_READY"));
    CHECK(host.logs.reload_failures == 0 && host.logs.tick_failures == 0);
    CHECK(state.live_rows == std::vector<uint32_t>({1u}));
    CHECK(state.removed_rows == std::vector<uint32_t>({2u}));
    CHECK(state.picture_holds[file_key] == 1u);
    CHECK(state.picture_holds[rgba_key] == 1u);
    CHECK(state.released_pictures == std::vector<uint64_t>({file_key}));
    CHECK(state.texts[text_hash] == "from-b");
    CHECK(state.cleared_texts.empty());

    // Reloading the first writer must drop its rows and pictures, and must not
    // clear the hash the second script has since overwritten.
    CHECK(dir.write("owner.luau", "vise.log('OWNER_RELOADED')\n"));
    std::error_code ec;
    std::filesystem::last_write_time(
        dir.path / "owner.luau",
        std::filesystem::file_time_type::clock::now() + std::chrono::seconds(2), ec);
    CHECK(!ec);
    for (int i = 0; i < 8 && !has_info(host.logs, "OWNER_RELOADED"); ++i)
        CHECK(host.core.dispatch(0.25) == VISE_OK);
    CHECK(has_info(host.logs, "OWNER_RELOADED"));
    CHECK(host.logs.reload_failures == 0 && host.logs.tick_failures == 0 &&
          host.logs.unload_failures == 0);
    CHECK(state.live_rows.empty());
    CHECK(state.removed_rows == std::vector<uint32_t>({2u, 1u}));
    CHECK(state.picture_holds.empty());
    CHECK(std::count(state.released_pictures.begin(), state.released_pictures.end(), file_key) == 2);
    CHECK(std::count(state.released_pictures.begin(), state.released_pictures.end(), rgba_key) == 1);
    CHECK(state.texts[text_hash] == "from-b");
    CHECK(state.cleared_texts.empty());

    CHECK(std::filesystem::remove(dir.path / "writer.luau"));
    for (int i = 0; i < 8 && state.cleared_texts.empty(); ++i)
        CHECK(host.core.dispatch(0.25) == VISE_OK);
    CHECK(state.texts.empty());
    CHECK(state.cleared_texts == std::vector<uint32_t>({text_hash}));
    CHECK(host.logs.tick_failures == 0 && host.logs.unload_failures == 0);
    host.plugin.stop();
    CHECK(state.cleared_texts == std::vector<uint32_t>({text_hash}));
    CHECK(state.removed_rows == std::vector<uint32_t>({2u, 1u}));

    // A subtitle clear that returns false keeps the handle so unload can retry.
    {
        struct Subtitles {
            uint32_t shows = 0;
            uint32_t clears = 0;
            uint32_t cleared_handle = 0;
        } subtitles;
        vise::core::NativeRegistry registry;
        const auto show = [](void* user, vise::core::NativeCallContext& call) noexcept {
            ++static_cast<Subtitles*>(user)->shows;
            call.set_return_u64(11u);
            return VISE_OK;
        };
        const auto clear = [](void* user, vise::core::NativeCallContext& call) noexcept {
            auto& live = *static_cast<Subtitles*>(user);
            live.cleared_handle = static_cast<uint32_t>(call.arg_u64(0));
            ++live.clears;
            call.set_return_i32(live.clears == 1u ? 0 : 1);
            return VISE_OK;
        };
        CHECK(registry.register_native(vise::core::subtitle_show_native_hash, show, &subtitles) ==
              VISE_OK);
        CHECK(registry.register_native(vise::core::subtitle_clear_native_hash, clear, &subtitles) ==
              VISE_OK);
        Host sub_host;
        sub_host.core.set_native_registry(&registry);
        CHECK(sub_host.start());
        CHECK(sub_host.queue(R"lua(
            local step = 0
            vise.on_tick(function()
                if step ~= 0 then
                    return
                end
                step = 1
                local handle = vise.subtitle.show("Stay")
                assert(handle == 11)
                assert(vise.subtitle.clear(handle) == false)
                vise.log("STILL_HELD")
            end)
        )lua") == VISE_OK);
        CHECK(sub_host.core.dispatch(0.016) == VISE_OK);
        CHECK(has_info(sub_host.logs, "STILL_HELD"));
        CHECK(subtitles.shows == 1u && subtitles.clears == 1u);
        CHECK(subtitles.cleared_handle == 11u);
        CHECK(sub_host.queue("vise.log('SUB_RELOADED')\n") == VISE_OK);
        CHECK(sub_host.core.dispatch(0.016) == VISE_OK);
        CHECK(has_info(sub_host.logs, "SUB_RELOADED"));
        CHECK(subtitles.clears == 2u && subtitles.cleared_handle == 11u);
        CHECK(sub_host.logs.reload_failures == 0 && sub_host.logs.tick_failures == 0 &&
              sub_host.logs.unload_failures == 0);
        sub_host.plugin.stop();
        CHECK(subtitles.clears == 2u);
    }
    return true;
}

bool anim_library_tests()
{
    using vise::luau::anim::AnimPlayOptions;
    using vise::luau::anim::CustomAnimAsset;
    using vise::luau::anim::ScriptedAnimParams;
    static_assert(sizeof(ScriptedAnimParams) == 0x90u);
    static_assert(alignof(ScriptedAnimParams) == 16u);
    static_assert(offsetof(ScriptedAnimParams, anim_dict_hash) == 0x08u);
    static_assert(offsetof(ScriptedAnimParams, anim_clip_hash) == 0x0Cu);
    static_assert(offsetof(ScriptedAnimParams, start_phase) == 0x10u);
    static_assert(offsetof(ScriptedAnimParams, playback_rate) == 0x14u);
    static_assert(offsetof(ScriptedAnimParams, weight) == 0x18u);
    static_assert(offsetof(ScriptedAnimParams, filter_hash) == 0x1Cu);
    static_assert(offsetof(ScriptedAnimParams, blend_in_duration) == 0x20u);
    static_assert(offsetof(ScriptedAnimParams, blend_out_duration) == 0x24u);
    static_assert(offsetof(ScriptedAnimParams, duration_ms) == 0x28u);
    static_assert(offsetof(ScriptedAnimParams, anim_flags) == 0x38u);
    static_assert(offsetof(ScriptedAnimParams, secondary_flags) == 0x40u);
    static_assert(offsetof(ScriptedAnimParams, ik_control_flags) == 0x48u);
    static_assert(offsetof(ScriptedAnimParams, blend_in_override) == 0x50u);
    static_assert(offsetof(ScriptedAnimParams, initial_pos) == 0x58u);
    static_assert(offsetof(ScriptedAnimParams, initial_rot) == 0x68u);
    static_assert(offsetof(ScriptedAnimParams, facial_clip_hash) == 0x78u);
    static_assert(offsetof(ScriptedAnimParams, b_flag) == 0x88u);
    CHECK(vise::luau::anim::joaat32_lower("Custom@Wave") == vise::luau::anim::joaat32_lower("custom@wave"));
    CHECK(vise::luau::anim::joaat32_lower("custom@wave") == 1982667354u);

    const auto hex = vise::luau::anim::parse_anim_hash_text("0xA7B3C1D2");
    CHECK(hex.kind == vise::luau::anim::HashParseKind::ok && hex.value == 0xA7B3C1D2u);
    CHECK(vise::luau::anim::parse_anim_hash_text("").kind == vise::luau::anim::HashParseKind::empty);
    CHECK(vise::luau::anim::parse_anim_hash_text("0x").kind == vise::luau::anim::HashParseKind::invalid);
    CHECK(vise::luau::anim::parse_anim_hash_text("0x1FFFFFFFF").kind ==
          vise::luau::anim::HashParseKind::invalid);

    AnimPlayOptions options;
    options.blend_in = std::numeric_limits<float>::quiet_NaN();
    options.blend_out = 100.0f;
    options.rate = std::numeric_limits<float>::infinity();
    options.start_phase = -2.0f;
    options.weight = 4.0f;
    options.duration_ms = 250;
    options.loop = true;
    options.hold_last_frame = true;
    options.upper_body = true;
    options.secondary = true;
    options.additive = true;
    options.block_ik = true;
    options.extra_flags = vise::luau::anim::kFlagUpperBodyOnly;
    options.secondary_flags = 0x3u;
    options.ik_flags = vise::luau::anim::kIkDisableAll;
    options.filter_hash_lo = vise::luau::anim::joaat32_lower("bonemask");
    options.pos[0] = 1.0f;
    options.pos[1] = std::numeric_limits<float>::quiet_NaN();
    options.pos[2] = 3.0f;
    const ScriptedAnimParams params =
        vise::luau::anim::build_scripted_anim_params(11u, 22u, options);
    CHECK(params.anim_dict_hash == 11u && params.anim_clip_hash == 22u);
    CHECK(params.start_phase == 0.0f);
    CHECK(params.playback_rate == 1.0f);
    CHECK(params.weight == 1.0f);
    CHECK(params.filter_hash == vise::luau::anim::joaat32_lower("bonemask"));
    CHECK(params.blend_in_duration == 0.25f);
    CHECK(params.blend_out_duration == (1.0f / vise::luau::anim::kMaxLegacyBlendRate));
    CHECK(params.duration_ms == 250);
    CHECK(params.blend_in_override == -1.0f);
    CHECK((params.anim_flags & vise::luau::anim::kFlagLoop) != 0u);
    CHECK((params.anim_flags & vise::luau::anim::kFlagHoldLastFrame) != 0u);
    CHECK((params.anim_flags & vise::luau::anim::kFlagUpperBody) != 0u);
    CHECK((params.anim_flags & vise::luau::anim::kFlagSecondary) != 0u);
    CHECK((params.anim_flags & vise::luau::anim::kFlagAdditive) != 0u);
    CHECK((params.anim_flags & vise::luau::anim::kFlagBlockIk) != 0u);
    CHECK((params.anim_flags & vise::luau::anim::kFlagUpperBodyOnly) != 0u);
    CHECK(params.secondary_flags == 0x3u);
    CHECK(params.ik_control_flags == vise::luau::anim::kIkDisableAll);
    CHECK(params.initial_pos[0] == 1.0f && params.initial_pos[1] == 0.0f && params.initial_pos[2] == 3.0f);
    CHECK(vise::luau::anim::sanitize_blend_duration_sec(4.0f) == 0.25f);
    CHECK(vise::luau::anim::sanitize_blend_duration_sec(-4.0f) == 0.25f);
    CHECK(vise::luau::anim::sanitize_blend_duration_sec(0.5f) == 0.5f);
    CHECK(vise::luau::anim::sanitize_blend_duration_sec(0.0f) == 0.0f);

    const char* escaped =
        R"({"kind":"clip_dict","name":"a\"b","hash32":5,"str_index":9,"addon":true,"path":"C:\\mods","clips":[{"name":"wave_hi","hash32":1908544294,"duration":1.25}]})";
    CustomAnimAsset parsed;
    CHECK(vise::luau::anim::parse_custom_anim_json(escaped, parsed));
    CHECK(parsed.name == "a\"b");
    CHECK(parsed.path == "C:\\mods");
    CHECK(parsed.addon && parsed.str_index == 9u && parsed.hash32 == 5u);
    CHECK(parsed.clips.size() == 1u);
    CHECK(parsed.clips[0].name == "wave_hi");
    CHECK(parsed.clips[0].hash32 == 1908544294u);
    CHECK(parsed.clips[0].duration == 1.25);
    CHECK(!vise::luau::anim::parse_custom_anim_json("{\"kind\":\"clip_dict\"", parsed));
    CHECK(parsed.name == "a\"b");
    std::vector<CustomAnimAsset> rows;
    CHECK(!vise::luau::anim::parse_custom_anim_array_json("[{\"name\":", rows));
    CHECK(rows.empty());

    vise::luau::anim::clear_custom_catalog();
    CHECK(vise::luau::anim::ingest_registered_payload(escaped));
    CHECK(vise::luau::anim::list_custom_assets().size() == 1u);
    CHECK(!vise::luau::anim::ingest_registered_payload("{truncated"));
    CHECK(vise::luau::anim::list_custom_assets().size() == 1u);
    CHECK(vise::luau::anim::list_custom_assets()[0].clips.size() == 1u);
    vise::luau::anim::clear_custom_catalog();

    Host offline;
    CHECK(offline.start());
    CHECK(offline.queue(R"lua(
        local function fails(fn)
            local ok = pcall(fn)
            assert(ok == false)
        end
        fails(function() vise.anim.hash("") end)
        fails(function() vise.anim.hash("0x") end)
        fails(function() vise.anim.hash("0x1FFFFFFFF") end)
        fails(function() vise.anim.hash(-1) end)
        fails(function() vise.anim.hash(1.5) end)
        fails(function() vise.anim.hash(nil) end)
        assert(vise.anim.hash("Custom@Wave") == vise.anim.hash("custom@wave"))
        assert(vise.anim.hash("custom@wave") == 1982667354)
        assert(vise.anim.hash("0xA7B3C1D2") == 0xA7B3C1D2)
        assert(vise.anim.hash(2813243498) == 2813243498)
        assert(vise.anim.flags.LOOP == 1)
        assert(vise.anim.flags.HOLD_LAST_FRAME == 2)
        assert(vise.anim.flags.UPPER_BODY == 16)
        assert(vise.anim.flags.SECONDARY == 32)
        assert(vise.anim.flags.ADDITIVE == 131072)
        assert(vise.anim.flags.UPPER_BODY_ONLY == 2097152)
        assert(vise.anim.flags.BLOCK_IK == 67108864)
        assert(vise.anim.ik_flags.DISABLE_LEG_IK == 1)
        assert(vise.anim.ik_flags.DISABLE_ARM_IK == 2)
        assert(vise.anim.ik_flags.DISABLE_HEAD_IK == 4)
        assert(vise.anim.ik_flags.DISABLE_TORSO_IK == 8)
        assert(vise.anim.ik_flags.DISABLE_ALL == 15)
        fails(function() vise.anim.flags.LOOP = 0 end)
        fails(function() vise.anim.ik_flags.DISABLE_ALL = 0 end)
        fails(function() vise.anim.play = nil end)
        local ent = string.char(0x11,0,0,0,0,0,0,0, 0x22,0,0,0,0,0,0,0)
        local result = vise.anim.play(ent, "custom@wave", "wave_hi", { loop = true, rate = 0/0 })
        assert(result.status == "unavailable")
        assert(result.dict_hash == vise.anim.hash("custom@wave"))
        assert(result.clip_hash == vise.anim.hash("wave_hi"))
        assert(vise.anim.stop(ent) == false)
        assert(vise.anim.is_playing(ent, "custom@wave", "wave_hi") == false)
        assert(vise.anim.dict_exists("custom@wave") == false)
        vise.log("anim_offline_ok")
    )lua") == VISE_OK);
    CHECK(offline.core.dispatch(0.016) == VISE_OK);
    CHECK(offline.logs.reload_failures == 0u && offline.logs.tick_failures == 0u);
    CHECK(offline.logs.last_info() == "anim_offline_ok");
    offline.plugin.stop();

    struct AnimNativeState {
        bool loaded = false;
        int requests = 0;
        int removes = 0;
        int plays = 0;
        int stops = 0;
        uint32_t last_dict = 0;
        uint64_t entity_lo = 0;
        uint64_t entity_hi = 0;
        uint32_t played_dict = 0;
        uint32_t played_clip = 0;
        uint32_t played_filter = 0;
        float played_blend_in = 0.0f;
        float played_blend_out = 0.0f;
        int32_t played_duration_ms = 0;
        float played_blend_override = 0.0f;
        uint64_t played_flags = 0;
        int arg_count = 0;
    } natives;

    const auto request = [](void* user, vise::core::NativeCallContext& call) noexcept {
        auto& state = *static_cast<AnimNativeState*>(user);
        ++state.requests;
        state.last_dict = static_cast<uint32_t>(call.arg_u64(0));
        return VISE_OK;
    };
    const auto remove = [](void* user, vise::core::NativeCallContext& call) noexcept {
        auto& state = *static_cast<AnimNativeState*>(user);
        ++state.removes;
        state.last_dict = static_cast<uint32_t>(call.arg_u64(0));
        return VISE_OK;
    };
    const auto has = [](void* user, vise::core::NativeCallContext& call) noexcept {
        auto& state = *static_cast<AnimNativeState*>(user);
        call.return_count = 1u;
        call.returns[0] = state.loaded ? 1u : 0u;
        return VISE_OK;
    };
    const auto play = [](void* user, vise::core::NativeCallContext& call) noexcept {
        auto& state = *static_cast<AnimNativeState*>(user);
        ++state.plays;
        state.arg_count = static_cast<int>(call.arg_count);
        state.entity_lo = call.arg_u64(0);
        state.entity_hi = call.arg_u64(1);
        const auto* params = reinterpret_cast<const ScriptedAnimParams*>(
            static_cast<std::uintptr_t>(call.arg_u64(2)));
        if (params != nullptr) {
            state.played_dict = params->anim_dict_hash;
            state.played_clip = params->anim_clip_hash;
            state.played_filter = params->filter_hash;
            state.played_blend_in = params->blend_in_duration;
            state.played_blend_out = params->blend_out_duration;
            state.played_duration_ms = params->duration_ms;
            state.played_blend_override = params->blend_in_override;
            state.played_flags = params->anim_flags;
        }
        return VISE_OK;
    };
    const auto stop_task = [](void* user, vise::core::NativeCallContext& call) noexcept {
        ++static_cast<AnimNativeState*>(user)->stops;
        (void)call;
        return VISE_OK;
    };

    vise::core::NativeRegistry registry;
    CHECK(registry.register_native(vise::luau::anim::kRequestAnimDict, request, &natives) == VISE_OK);
    CHECK(registry.register_native(vise::luau::anim::kRemoveAnimDict, remove, &natives) == VISE_OK);
    CHECK(registry.register_native(vise::luau::anim::kHasAnimDictLoaded, has, &natives) == VISE_OK);
    CHECK(registry.register_native(vise::luau::anim::kPlayEntityScriptedAnim, play, &natives) == VISE_OK);
    CHECK(registry.register_native(vise::luau::anim::kStopAnimTask, stop_task, &natives) == VISE_OK);
    CHECK(registry.register_native(vise::luau::anim::kStopAnimPlayback, stop_task, &natives) == VISE_OK);

    Host live;
    live.core.set_native_registry(&registry);
    CHECK(live.start());
    CHECK(live.queue(R"lua(
        local ent = string.char(0x11,0,0,0,0,0,0,0, 0x22,0,0,0,0,0,0,0)
        local step = 0
        vise.on_tick(function()
            step += 1
            if step == 1 then
                assert(vise.anim.request_dict("custom@wave") == true)
                local queued = vise.anim.play(ent, "custom@wave", "wave_hi", {
                    loop = true, upper_body = true, secondary = true, filter = "bonemask"
                })
                assert(queued.status == "queued")
                vise.log("anim_queued")
            elseif step == 2 then
                vise.log("anim_wait")
            end
        end)
        vise.on_unload(function()
            vise.log("anim_unload")
        end)
    )lua") == VISE_OK);
    CHECK(live.core.dispatch(0.016) == VISE_OK);
    CHECK(live.logs.last_info() == "anim_queued");
    CHECK(natives.requests >= 1);
    CHECK(natives.plays == 0);
    CHECK(natives.last_dict == vise::luau::anim::joaat32_lower("custom@wave"));
    natives.loaded = true;
    CHECK(live.core.dispatch(0.05) == VISE_OK);
    CHECK(natives.plays == 1);
    CHECK(natives.arg_count == 3);
    CHECK(natives.entity_lo == 0x11u && natives.entity_hi == 0x22u);
    CHECK(natives.played_dict == vise::luau::anim::joaat32_lower("custom@wave"));
    CHECK(natives.played_clip == vise::luau::anim::joaat32_lower("wave_hi"));
    CHECK(natives.played_filter == vise::luau::anim::joaat32_lower("bonemask"));
    CHECK(natives.played_blend_in == 0.25f);
    CHECK(natives.played_blend_out == 0.25f);
    CHECK(natives.played_duration_ms == -1);
    CHECK(natives.played_blend_override == -1.0f);
    CHECK((natives.played_flags & vise::luau::anim::kFlagLoop) != 0u);
    CHECK((natives.played_flags & vise::luau::anim::kFlagUpperBody) != 0u);
    CHECK((natives.played_flags & vise::luau::anim::kFlagSecondary) != 0u);
    const int removes_before = natives.removes;
    CHECK(live.queue("vise.log('anim_reloaded')\n") == VISE_OK);
    CHECK(live.core.dispatch(0.016) == VISE_OK);
    CHECK(live.logs.last_info() == "anim_reloaded");
    CHECK(natives.removes == removes_before + 1);
    CHECK(natives.last_dict == vise::luau::anim::joaat32_lower("custom@wave"));
    CHECK(live.logs.reload_failures == 0u && live.logs.tick_failures == 0u);
    live.plugin.stop();

    Host bus;
    CHECK(bus.start());
    CHECK(bus.queue(R"lua(
        local hits = 0
        vise.events.on("vise.vfs.anim_registered", function()
            hits += 1
            local list = vise.anim.list_custom()
            assert(#list == 1)
            assert(list[1].kind == "clip_dict")
            assert(list[1].name == "custom@wave")
            assert(list[1].hash32 == 2813243498)
            assert(list[1].str_index == 12345)
            assert(list[1].addon == true)
            assert(list[1].path == "C:\\mods\\wave")
            assert(#list[1].clips == 1)
            assert(list[1].clips[1].name == "wave_hi")
            assert(list[1].clips[1].hash32 == 1908544294)
            assert(list[1].clips[1].duration == 1.25)
            vise.log("anim_catalog_ok")
        end)
        vise.on_tick(function()
            vise.log("count:" .. tostring(#vise.anim.list_custom()))
        end)
    )lua") == VISE_OK);
    CHECK(bus.core.dispatch(0.016) == VISE_OK);
    const char* payload =
        R"({"kind":"clip_dict","name":"custom@wave","hash32":2813243498,"str_index":12345,"addon":true,"path":"C:\\mods\\wave","clips":[{"name":"wave_hi","hash32":1908544294,"duration":1.25}]})";
    CHECK(bus.core.emit_event("vise.vfs.anim_registered", payload) == VISE_OK);
    CHECK(bus.core.dispatch(0.016) == VISE_OK);
    bool saw_catalog = false;
    for (const auto& line : bus.logs.infos) {
        if (line == "anim_catalog_ok")
            saw_catalog = true;
    }
    CHECK(saw_catalog);
    CHECK(bus.core.emit_event("vise.vfs.anim_registered", "{truncated") == VISE_OK);
    CHECK(bus.core.dispatch(0.016) == VISE_OK);
    CHECK(bus.logs.last_info() == "count:1");
    CHECK(bus.logs.reload_failures == 0u && bus.logs.tick_failures == 0u && bus.logs.event_failures == 0u);
    bus.plugin.stop();

    static_assert(vise::luau::anim::kSendSignalToPed == 0x78C7A7C05A6882F3ULL);
    static_assert(vise::luau::anim::kPedBlackboardTriggerEvent == 0xAEAA97FF9C8439D2ULL);
    static_assert(vise::luau::anim::kSetPedBlackboardBool == 0xE734F08A346BFE06ULL);
    static_assert(vise::luau::anim::kSetPedBlackboardFloat == 0xB0141D42BC83F724ULL);
    static_assert(vise::luau::anim::kSetPedBlackboardInt == 0xB3C09450A0ACFEF3ULL);
    static_assert(vise::luau::anim::kSetPedBlackboardHash == 0x30E9A1F2589D3629ULL);
    static_assert(vise::luau::anim::kGetPedBlackboardBool == 0x67D296BAB670D188ULL);
    static_assert(vise::luau::anim::kGetPedBlackboardFloat == 0xEE704BA1A91A72B2ULL);
    static_assert(vise::luau::anim::kGetPedBlackboardInt == 0xEA39920003C072AFULL);
    static_assert(vise::luau::anim::kGetPedBlackboardHash == 0x4406F5C340A186E4ULL);
    static_assert(vise::luau::anim::kRequestTaskInteractionStateTransition == 0x12066AC5987D965FULL);

    const char* network_payload =
        R"({"kind":"network_def","name":"move_wave","hash32":17,"str_index":9,"addon":true,"path":"C:\\mods\\move_wave.mrf","clips":[]})";
    const char* graph_meta_json =
        R"({"kind":"network_def","name":"move_wave","hash32":17,"str_index":9,"addon":true,"path":"C:\\mods\\move_wave.mrf","name_hash":42,"version":19,"signal_count":2,"signals":[{"hash":99,"kind":"request","name":"wave"},{"hash":100,"kind":"type_9"}],"state_count":2,"subnetworks":[],"clips":[]})";
    const char* graph_empty_json =
        R"({"kind":"network_def","name":"empty_graph","hash32":18,"str_index":1,"addon":false,"path":"C:\\mods\\empty.mrf","name_hash":18,"version":19,"signal_count":0,"signals":[],"clips":[]})";
    const char* clip_payload =
        R"({"kind":"clip_dict","name":"custom@wave","hash32":2813243498,"str_index":1,"addon":false,"path":"C:\\mods\\wave","clips":[]})";
    vise::luau::anim::clear_custom_catalog();
    CHECK(vise::luau::anim::list_network_defs().empty());
    CHECK(vise::luau::anim::ingest_registered_payload(clip_payload));
    CHECK(vise::luau::anim::list_network_defs().empty());
    CHECK(vise::luau::anim::ingest_registered_payload(network_payload));
    const auto defs = vise::luau::anim::list_network_defs();
    CHECK(defs.size() == 1u);
    CHECK(defs[0].kind == "network_def");
    CHECK(defs[0].name == "move_wave");
    CHECK(defs[0].hash32 == 17u);
    CHECK(vise::luau::anim::has_network_def(17u, "", false));
    CHECK(vise::luau::anim::has_network_def(0u, "MOVE_WAVE", true));
    CHECK(!vise::luau::anim::has_network_def(1u, "custom@wave", true));
    CHECK(!vise::luau::anim::has_network_def(0u, "missing", true));

    CustomAnimAsset meta_asset;
    CHECK(vise::luau::anim::parse_custom_anim_json(graph_meta_json, meta_asset));
    CHECK(meta_asset.has_version && meta_asset.version == 19u);
    CHECK(meta_asset.has_name_hash && meta_asset.name_hash == 42u);
    CHECK(meta_asset.has_state_count && meta_asset.state_count == 2u);
    CHECK(meta_asset.has_signal_count && meta_asset.signal_count == 2u);
    CHECK(meta_asset.has_signals && meta_asset.signals.size() == 2u);
    CHECK(meta_asset.signals[0].has_hash && meta_asset.signals[0].hash == 99u);
    CHECK(meta_asset.signals[0].has_kind && meta_asset.signals[0].kind == "request");
    CHECK(meta_asset.signals[0].name == "wave");
    CHECK(meta_asset.signals[1].hash == 100u && meta_asset.signals[1].kind == "type_9" &&
          meta_asset.signals[1].name.empty());
    CustomAnimAsset empty_asset;
    CHECK(vise::luau::anim::parse_custom_anim_json(graph_empty_json, empty_asset));
    CHECK(empty_asset.has_version && empty_asset.version == 19u);
    CHECK(empty_asset.has_signals && empty_asset.signals.empty());
    CHECK(!empty_asset.has_state_count);
    CHECK(!vise::luau::anim::parse_custom_anim_json(
        R"({"kind":"network_def","name":"bad","signals":[{"kind":"request"}]})", meta_asset));
    CHECK(!vise::luau::anim::parse_custom_anim_json(
        R"({"kind":"network_def","name":"bad","signals":[1]})", meta_asset));
    CHECK(!vise::luau::anim::parse_custom_anim_json(
        R"({"kind":"network_def","name":"bad","version":-1})", meta_asset));
    CHECK(!vise::luau::anim::parse_custom_anim_json(
        R"({"kind":"network_def","name":"bad","state_count":1.5})", meta_asset));
    CHECK(meta_asset.name == "move_wave" && meta_asset.version == 19u && meta_asset.state_count == 2u &&
          meta_asset.signals.size() == 2u);

    vise::luau::anim::clear_custom_catalog();
    CHECK(vise::luau::anim::ingest_registered_payload(graph_meta_json));
    CHECK(!vise::luau::anim::ingest_registered_payload(
        R"({"kind":"network_def","name":"bad","hash32":3,"signals":[{"kind":"bool"}]})"));
    CHECK(vise::luau::anim::list_network_defs().size() == 1u);
    CHECK(vise::luau::anim::ingest_registered_payload(graph_empty_json));
    CHECK(vise::luau::anim::list_network_defs().size() == 2u);
    CustomAnimAsset found;
    CHECK(vise::luau::anim::find_network_def(17u, "", false, found));
    CHECK(found.name == "move_wave" && found.state_count == 2u && found.signals.size() == 2u);
    CHECK(vise::luau::anim::find_network_def(0u, "MOVE_WAVE", true, found));
    CHECK(found.hash32 == 17u && found.signals[0].kind == "request");
    CHECK(vise::luau::anim::find_network_def(42u, "", false, found));
    CHECK(found.name == "move_wave");
    CHECK(vise::luau::anim::find_network_def(18u, "", false, found));
    CHECK(found.name == "empty_graph" && !found.has_state_count && found.signals.empty());
    CHECK(!vise::luau::anim::find_network_def(1u, "missing", true, found));
    CHECK(found.name == "empty_graph" && found.hash32 == 18u);
    CHECK(!vise::luau::anim::find_network_def(0u, "custom@wave", true, found));
    CHECK(found.name == "empty_graph");
    vise::luau::anim::clear_custom_catalog();

    Host graph_off;
    CHECK(graph_off.start());
    CHECK(graph_off.queue(R"lua(
        local function fails(fn)
            local ok = pcall(fn)
            assert(ok == false)
        end
        assert(type(vise.anim.graph) == "table")
        assert(type(vise.anim.graph.list) == "function")
        assert(type(vise.anim.graph.info) == "function")
        assert(type(vise.anim.graph.has) == "function")
        assert(type(vise.anim.graph.send_signal) == "function")
        assert(type(vise.anim.graph.trigger_event) == "function")
        assert(type(vise.anim.graph.set_bool) == "function")
        assert(type(vise.anim.graph.set_float) == "function")
        assert(type(vise.anim.graph.set_int) == "function")
        assert(type(vise.anim.graph.set_hash) == "function")
        assert(type(vise.anim.graph.get_bool) == "function")
        assert(type(vise.anim.graph.get_float) == "function")
        assert(type(vise.anim.graph.get_int) == "function")
        assert(type(vise.anim.graph.get_hash) == "function")
        assert(type(vise.anim.graph.request_transition) == "function")
        fails(function() vise.anim.graph.list = nil end)
        fails(function() vise.anim.graph = nil end)
        local ped = string.char(0x11,0,0,0,0,0,0,0, 0x22,0,0,0,0,0,0,0)
        local bad = string.char(1, 2, 3)
        fails(function() vise.anim.graph.send_signal(nil, "MoveSignal") end)
        fails(function() vise.anim.graph.send_signal(bad, "MoveSignal") end)
        fails(function() vise.anim.graph.send_signal(ped) end)
        fails(function() vise.anim.graph.send_signal(ped, "") end)
        fails(function() vise.anim.graph.send_signal(ped, "  ") end)
        fails(function() vise.anim.graph.send_signal(ped, "0x") end)
        fails(function() vise.anim.graph.send_signal(ped, "0x1FFFFFFFF") end)
        fails(function() vise.anim.graph.send_signal(ped, -1) end)
        fails(function() vise.anim.graph.send_signal(ped, 1.5) end)
        fails(function() vise.anim.graph.send_signal(ped, nil) end)
        fails(function() vise.anim.graph.trigger_event(ped, "") end)
        fails(function() vise.anim.graph.set_bool(ped, "k") end)
        fails(function() vise.anim.graph.set_bool(ped, "k", 1) end)
        fails(function() vise.anim.graph.set_bool(ped, "", true) end)
        fails(function() vise.anim.graph.set_bool(ped, "k", true, 1.5) end)
        fails(function() vise.anim.graph.set_bool(ped, "k", true, 1e20) end)
        fails(function() vise.anim.graph.set_float(ped, "k", 0/0) end)
        fails(function() vise.anim.graph.set_float(ped, "k", "1") end)
        fails(function() vise.anim.graph.set_int(ped, "k", 1.5) end)
        fails(function() vise.anim.graph.set_int(ped, "k", true) end)
        fails(function() vise.anim.graph.set_hash(ped, "k", "") end)
        fails(function() vise.anim.graph.set_hash(ped, "k", nil) end)
        fails(function() vise.anim.graph.get_bool(bad, "k") end)
        fails(function() vise.anim.graph.get_float(ped, -1) end)
        fails(function() vise.anim.graph.get_int(ped, 1.5) end)
        fails(function() vise.anim.graph.get_hash(ped, "") end)
        fails(function() vise.anim.graph.request_transition(ped, "") end)
        fails(function() vise.anim.graph.request_transition(ped, "Idle", 1) end)
        fails(function() vise.anim.graph.has("") end)
        fails(function() vise.anim.graph.has("0x") end)
        fails(function() vise.anim.graph.has(-1) end)
        fails(function() vise.anim.graph.has(nil) end)
        fails(function() vise.anim.graph.info(nil) end)
        fails(function() vise.anim.graph.info(17) end)
        fails(function() vise.anim.graph.info(true) end)
        fails(function() vise.anim.graph.info("") end)
        fails(function() vise.anim.graph.info("  ") end)
        fails(function() vise.anim.graph.info("0x") end)
        fails(function() vise.anim.graph.info("0x1FFFFFFFF") end)
        assert(vise.anim.graph.info("move_wave") == nil)
        assert(vise.anim.hash("MoveSignal") == vise.anim.hash("movesignal"))
        assert(vise.anim.graph.send_signal(ped, "MoveSignal") == false)
        assert(vise.anim.graph.trigger_event(ped, "MoveSignal") == false)
        assert(vise.anim.graph.set_bool(ped, "IsAiming", true) == false)
        assert(vise.anim.graph.set_float(ped, "Speed", 1.5) == false)
        assert(vise.anim.graph.set_int(ped, "Count", -3) == false)
        assert(vise.anim.graph.set_hash(ped, "State", "IdleState") == false)
        assert(vise.anim.graph.get_bool(ped, "IsAiming") == false)
        assert(vise.anim.graph.get_float(ped, "Speed") == false)
        assert(vise.anim.graph.get_int(ped, "Count") == false)
        assert(vise.anim.graph.get_hash(ped, "State") == false)
        assert(vise.anim.graph.request_transition(ped, "Idle") == false)
        local listed = vise.anim.graph.list()
        assert(type(listed) == "table")
        assert(#listed == 0)
        assert(vise.anim.graph.has("move_wave") == false)
        assert(vise.anim.graph.has(17) == false)
        vise.log("graph_offline_ok")
    )lua") == VISE_OK);
    CHECK(graph_off.core.dispatch(0.016) == VISE_OK);
    CHECK(graph_off.logs.reload_failures == 0u && graph_off.logs.tick_failures == 0u);
    CHECK(graph_off.logs.last_info() == "graph_offline_ok");
    graph_off.plugin.stop();

    struct GraphLog {
        struct Rec {
            uint64_t native = 0;
            uint32_t argc = 0;
            uint64_t args[6]{};
        };
        Rec recs[24]{};
        int n = 0;
        int transitions = 0;

        void add(uint64_t native, const vise::core::NativeCallContext& call) noexcept
        {
            if (n >= 24)
                return;
            Rec& rec = recs[n++];
            rec.native = native;
            rec.argc = call.arg_count;
            const uint32_t narg = call.arg_count < 6u ? call.arg_count : 6u;
            for (uint32_t i = 0; i < narg; ++i)
                rec.args[i] = call.arg_u64(i);
        }
    } graph_log;

    const auto on_signal = [](void* user, vise::core::NativeCallContext& call) noexcept {
        static_cast<GraphLog*>(user)->add(vise::luau::anim::kSendSignalToPed, call);
        return VISE_OK;
    };
    const auto on_event = [](void* user, vise::core::NativeCallContext& call) noexcept {
        static_cast<GraphLog*>(user)->add(vise::luau::anim::kPedBlackboardTriggerEvent, call);
        return VISE_OK;
    };
    const auto on_set_bool = [](void* user, vise::core::NativeCallContext& call) noexcept {
        static_cast<GraphLog*>(user)->add(vise::luau::anim::kSetPedBlackboardBool, call);
        return VISE_OK;
    };
    const auto on_set_float = [](void* user, vise::core::NativeCallContext& call) noexcept {
        static_cast<GraphLog*>(user)->add(vise::luau::anim::kSetPedBlackboardFloat, call);
        return VISE_OK;
    };
    const auto on_set_int = [](void* user, vise::core::NativeCallContext& call) noexcept {
        static_cast<GraphLog*>(user)->add(vise::luau::anim::kSetPedBlackboardInt, call);
        return VISE_OK;
    };
    const auto on_set_hash = [](void* user, vise::core::NativeCallContext& call) noexcept {
        static_cast<GraphLog*>(user)->add(vise::luau::anim::kSetPedBlackboardHash, call);
        return VISE_OK;
    };
    const auto on_get_bool = [](void* user, vise::core::NativeCallContext& call) noexcept {
        static_cast<GraphLog*>(user)->add(vise::luau::anim::kGetPedBlackboardBool, call);
        call.set_return_u64(1u);
        return VISE_OK;
    };
    const auto on_get_float = [](void* user, vise::core::NativeCallContext& call) noexcept {
        static_cast<GraphLog*>(user)->add(vise::luau::anim::kGetPedBlackboardFloat, call);
        call.set_return_f32(1.5f);
        return VISE_OK;
    };
    const auto on_get_int = [](void* user, vise::core::NativeCallContext& call) noexcept {
        static_cast<GraphLog*>(user)->add(vise::luau::anim::kGetPedBlackboardInt, call);
        call.set_return_i32(-3);
        return VISE_OK;
    };
    const auto on_get_hash = [](void* user, vise::core::NativeCallContext& call) noexcept {
        static_cast<GraphLog*>(user)->add(vise::luau::anim::kGetPedBlackboardHash, call);
        call.set_return_u64(0xA7B3C1D2u);
        return VISE_OK;
    };
    const auto on_transition = [](void* user, vise::core::NativeCallContext& call) noexcept {
        auto* log = static_cast<GraphLog*>(user);
        log->add(vise::luau::anim::kRequestTaskInteractionStateTransition, call);
        ++log->transitions;
        call.set_return_u64(log->transitions == 1 ? 1u : 0u);
        return VISE_OK;
    };

    vise::core::NativeRegistry graph_registry;
    CHECK(graph_registry.register_native(vise::luau::anim::kSendSignalToPed, on_signal, &graph_log) ==
          VISE_OK);
    CHECK(graph_registry.register_native(vise::luau::anim::kPedBlackboardTriggerEvent, on_event,
                                          &graph_log) == VISE_OK);
    CHECK(graph_registry.register_native(vise::luau::anim::kSetPedBlackboardBool, on_set_bool,
                                          &graph_log) == VISE_OK);
    CHECK(graph_registry.register_native(vise::luau::anim::kSetPedBlackboardFloat, on_set_float,
                                          &graph_log) == VISE_OK);
    CHECK(graph_registry.register_native(vise::luau::anim::kSetPedBlackboardInt, on_set_int, &graph_log) ==
          VISE_OK);
    CHECK(graph_registry.register_native(vise::luau::anim::kSetPedBlackboardHash, on_set_hash,
                                          &graph_log) == VISE_OK);
    CHECK(graph_registry.register_native(vise::luau::anim::kGetPedBlackboardBool, on_get_bool, &graph_log) ==
          VISE_OK);
    CHECK(graph_registry.register_native(vise::luau::anim::kGetPedBlackboardFloat, on_get_float,
                                          &graph_log) == VISE_OK);
    CHECK(graph_registry.register_native(vise::luau::anim::kGetPedBlackboardInt, on_get_int, &graph_log) ==
          VISE_OK);
    CHECK(graph_registry.register_native(vise::luau::anim::kGetPedBlackboardHash, on_get_hash, &graph_log) ==
          VISE_OK);
    CHECK(graph_registry.register_native(vise::luau::anim::kRequestTaskInteractionStateTransition,
                                          on_transition, &graph_log) == VISE_OK);

    Host graph_live;
    graph_live.core.set_native_registry(&graph_registry);
    CHECK(graph_live.start());
    CHECK(graph_live.queue(R"lua(
        local ped = string.char(0x11,0,0,0,0,0,0,0, 0x22,0,0,0,0,0,0,0)
        assert(vise.anim.graph.send_signal(ped, "MoveSignal") == true)
        assert(vise.anim.graph.send_signal(ped, vise.anim.hash("MoveSignal")) == true)
        assert(vise.anim.graph.trigger_event(ped, "0xA7B3C1D2") == true)
        assert(vise.anim.graph.set_bool(ped, "IsAiming", true) == true)
        assert(vise.anim.graph.set_bool(ped, "IsAiming", false, 250) == true)
        assert(vise.anim.graph.set_float(ped, "Speed", 1.5, -4) == true)
        assert(vise.anim.graph.set_int(ped, "Count", -3) == true)
        assert(vise.anim.graph.set_hash(ped, "State", "IdleState") == true)
        assert(vise.anim.graph.set_hash(ped, vise.anim.hash("State"), 0xA7B3C1D2, 0) == true)
        assert(vise.anim.graph.get_bool(ped, "IsAiming") == true)
        assert(vise.anim.graph.get_float(ped, "Speed") == 1.5)
        assert(vise.anim.graph.get_int(ped, "Count") == -3)
        assert(vise.anim.graph.get_hash(ped, "State") == 0xA7B3C1D2)
        assert(vise.anim.graph.request_transition(ped, "Idle") == true)
        assert(vise.anim.graph.request_transition(ped, 0xA7B3C1D2, true) == false)
        vise.log("graph_natives_ok")
    )lua") == VISE_OK);
    CHECK(graph_live.core.dispatch(0.016) == VISE_OK);
    CHECK(graph_live.logs.reload_failures == 0u && graph_live.logs.tick_failures == 0u);
    CHECK(graph_live.logs.last_info() == "graph_natives_ok");
    CHECK(graph_log.n == 15);
    CHECK(graph_log.transitions == 2);
    const uint32_t signal_hash = vise::luau::anim::joaat32_lower("MoveSignal");
    const uint32_t aiming_hash = vise::luau::anim::joaat32_lower("IsAiming");
    const uint32_t speed_hash = vise::luau::anim::joaat32_lower("Speed");
    const uint32_t count_hash = vise::luau::anim::joaat32_lower("Count");
    const uint32_t state_hash = vise::luau::anim::joaat32_lower("State");
    const uint32_t idle_hash = vise::luau::anim::joaat32_lower("IdleState");
    const uint32_t idle_name_hash = vise::luau::anim::joaat32_lower("Idle");
    for (int i = 0; i < graph_log.n; ++i) {
        CHECK(graph_log.recs[i].args[0] == 0x11u);
        CHECK(graph_log.recs[i].args[1] == 0x22u);
    }
    CHECK(graph_log.recs[0].native == vise::luau::anim::kSendSignalToPed);
    CHECK(graph_log.recs[0].argc == 3u);
    CHECK(graph_log.recs[0].args[2] == signal_hash);
    CHECK(graph_log.recs[1].native == vise::luau::anim::kSendSignalToPed);
    CHECK(graph_log.recs[1].argc == 3u);
    CHECK(graph_log.recs[1].args[2] == signal_hash);
    CHECK(graph_log.recs[2].native == vise::luau::anim::kPedBlackboardTriggerEvent);
    CHECK(graph_log.recs[2].argc == 3u);
    CHECK(graph_log.recs[2].args[2] == 0xA7B3C1D2u);
    CHECK(graph_log.recs[3].native == vise::luau::anim::kSetPedBlackboardBool);
    CHECK(graph_log.recs[3].argc == 5u);
    CHECK(graph_log.recs[3].args[2] == aiming_hash);
    CHECK(graph_log.recs[3].args[3] == 1u);
    CHECK(graph_log.recs[3].args[4] == 0u);
    CHECK(graph_log.recs[4].native == vise::luau::anim::kSetPedBlackboardBool);
    CHECK(graph_log.recs[4].argc == 5u);
    CHECK(graph_log.recs[4].args[3] == 0u);
    CHECK(graph_log.recs[4].args[4] == 250u);
    CHECK(graph_log.recs[5].native == vise::luau::anim::kSetPedBlackboardFloat);
    CHECK(graph_log.recs[5].argc == 5u);
    CHECK(graph_log.recs[5].args[2] == speed_hash);
    CHECK(graph_log.recs[5].args[3] == static_cast<uint64_t>(std::bit_cast<uint32_t>(1.5f)));
    CHECK(static_cast<uint32_t>(graph_log.recs[5].args[4]) == static_cast<uint32_t>(int32_t{-4}));
    CHECK(graph_log.recs[6].native == vise::luau::anim::kSetPedBlackboardInt);
    CHECK(graph_log.recs[6].argc == 5u);
    CHECK(graph_log.recs[6].args[2] == count_hash);
    CHECK(static_cast<uint32_t>(graph_log.recs[6].args[3]) == static_cast<uint32_t>(int32_t{-3}));
    CHECK(graph_log.recs[6].args[4] == 0u);
    CHECK(graph_log.recs[7].native == vise::luau::anim::kSetPedBlackboardHash);
    CHECK(graph_log.recs[7].argc == 5u);
    CHECK(graph_log.recs[7].args[2] == state_hash);
    CHECK(graph_log.recs[7].args[3] == idle_hash);
    CHECK(graph_log.recs[7].args[4] == 0u);
    CHECK(graph_log.recs[8].native == vise::luau::anim::kSetPedBlackboardHash);
    CHECK(graph_log.recs[8].argc == 5u);
    CHECK(graph_log.recs[8].args[2] == state_hash);
    CHECK(graph_log.recs[8].args[3] == 0xA7B3C1D2u);
    CHECK(graph_log.recs[8].args[4] == 0u);
    CHECK(graph_log.recs[9].native == vise::luau::anim::kGetPedBlackboardBool);
    CHECK(graph_log.recs[9].argc == 3u);
    CHECK(graph_log.recs[9].args[2] == aiming_hash);
    CHECK(graph_log.recs[10].native == vise::luau::anim::kGetPedBlackboardFloat);
    CHECK(graph_log.recs[10].argc == 3u);
    CHECK(graph_log.recs[10].args[2] == speed_hash);
    CHECK(graph_log.recs[11].native == vise::luau::anim::kGetPedBlackboardInt);
    CHECK(graph_log.recs[11].argc == 3u);
    CHECK(graph_log.recs[11].args[2] == count_hash);
    CHECK(graph_log.recs[12].native == vise::luau::anim::kGetPedBlackboardHash);
    CHECK(graph_log.recs[12].argc == 3u);
    CHECK(graph_log.recs[12].args[2] == state_hash);
    CHECK(graph_log.recs[13].native == vise::luau::anim::kRequestTaskInteractionStateTransition);
    CHECK(graph_log.recs[13].argc == 4u);
    CHECK(graph_log.recs[13].args[2] == idle_name_hash);
    CHECK(graph_log.recs[13].args[3] == 0u);
    CHECK(graph_log.recs[14].native == vise::luau::anim::kRequestTaskInteractionStateTransition);
    CHECK(graph_log.recs[14].argc == 4u);
    CHECK(graph_log.recs[14].args[2] == 0xA7B3C1D2u);
    CHECK(graph_log.recs[14].args[3] == 1u);
    graph_live.plugin.stop();

    vise::luau::anim::clear_custom_catalog();
    Host graph_bus;
    CHECK(graph_bus.start());
    CHECK(graph_bus.queue(R"lua(
        vise.events.on("vise.vfs.anim_registered", function()
            local list = vise.anim.graph.list()
            if #list < 1 then
                return
            end
            assert(#list == 1)
            assert(list[1].kind == "network_def")
            assert(list[1].name == "move_wave")
            assert(list[1].hash32 == 17)
            assert(list[1].str_index == 9)
            assert(list[1].addon == true)
            assert(list[1].path == "C:\\mods\\move_wave.mrf")
            assert(#list[1].clips == 0)
            assert(list[1].version == nil)
            assert(list[1].state_count == nil)
            assert(list[1].signals == nil)
            local plain = vise.anim.graph.info("move_wave")
            assert(plain ~= nil and plain.name == "move_wave" and plain.hash32 == 17)
            assert(vise.anim.graph.info("0x11").name == "move_wave")
            assert(vise.anim.graph.info("missing") == nil)
            assert(vise.anim.graph.has("move_wave") == true)
            assert(vise.anim.graph.has("MOVE_WAVE") == true)
            assert(vise.anim.graph.has(17) == true)
            assert(vise.anim.graph.has("0x11") == true)
            assert(vise.anim.graph.has("custom@wave") == false)
            assert(vise.anim.graph.has(2813243498) == false)
            vise.log("graph_catalog_ok")
        end)
    )lua") == VISE_OK);
    CHECK(graph_bus.core.dispatch(0.016) == VISE_OK);
    CHECK(graph_bus.core.emit_event("vise.vfs.anim_registered", clip_payload) == VISE_OK);
    CHECK(graph_bus.core.emit_event("vise.vfs.anim_registered", network_payload) == VISE_OK);
    CHECK(graph_bus.core.dispatch(0.016) == VISE_OK);
    bool saw_graph_catalog = false;
    for (const auto& line : graph_bus.logs.infos) {
        if (line == "graph_catalog_ok")
            saw_graph_catalog = true;
    }
    CHECK(saw_graph_catalog);
    CHECK(graph_bus.logs.reload_failures == 0u && graph_bus.logs.tick_failures == 0u &&
          graph_bus.logs.event_failures == 0u);
    graph_bus.plugin.stop();
    vise::luau::anim::clear_custom_catalog();

    Host graph_meta;
    CHECK(graph_meta.start());
    CHECK(graph_meta.queue(R"lua(
        local function fails(fn)
            local ok = pcall(fn)
            assert(ok == false)
        end
        vise.events.on("vise.vfs.anim_registered", function()
            local list = vise.anim.graph.list()
            if #list < 2 then
                return
            end
            assert(#list == 2)
            local wave = list[1]
            local empty = list[2]
            assert(wave.name == "move_wave")
            assert(wave.kind == "network_def")
            assert(wave.hash32 == 17)
            assert(wave.version == 19)
            assert(wave.state_count == 2)
            assert(wave.name_hash == 42)
            assert(wave.signal_count == 2)
            assert(#wave.signals == 2)
            assert(wave.signals[1].hash == 99)
            assert(wave.signals[1].kind == "request")
            assert(wave.signals[1].name == "wave")
            assert(wave.signals[2].hash == 100)
            assert(wave.signals[2].kind == "type_9")
            assert(wave.signals[2].name == nil)
            assert(#wave.clips == 0)
            assert(empty.name == "empty_graph")
            assert(empty.version == 19)
            assert(empty.state_count == nil)
            assert(empty.signal_count == 0)
            assert(#empty.signals == 0)
            assert(empty.name_hash == 18)
            local by_name = vise.anim.graph.info("move_wave")
            assert(by_name ~= nil)
            assert(by_name.name == "move_wave")
            assert(by_name.state_count == 2)
            assert(by_name.version == 19)
            assert(by_name.signals[1].kind == "request")
            assert(vise.anim.graph.info("MOVE_WAVE").hash32 == 17)
            assert(vise.anim.graph.info("  move_wave  ").name == "move_wave")
            assert(vise.anim.graph.info("0x11").name == "move_wave")
            assert(vise.anim.graph.info("0x00000011").hash32 == 17)
            assert(vise.anim.graph.info("0x2A").name == "move_wave")
            assert(vise.anim.graph.info("empty_graph").state_count == nil)
            assert(vise.anim.graph.info("0x12").name == "empty_graph")
            assert(vise.anim.graph.info("missing") == nil)
            assert(vise.anim.graph.info("custom@wave") == nil)
            fails(function() vise.anim.graph.info(17) end)
            fails(function() vise.anim.graph.info(nil) end)
            fails(function() vise.anim.graph.info(true) end)
            fails(function() vise.anim.graph.info("") end)
            fails(function() vise.anim.graph.info("0x") end)
            vise.log("graph_meta_ok")
        end)
    )lua") == VISE_OK);
    CHECK(graph_meta.core.dispatch(0.016) == VISE_OK);
    CHECK(graph_meta.core.emit_event("vise.vfs.anim_registered", clip_payload) == VISE_OK);
    CHECK(graph_meta.core.emit_event("vise.vfs.anim_registered", graph_meta_json) == VISE_OK);
    CHECK(graph_meta.core.emit_event("vise.vfs.anim_registered", graph_empty_json) == VISE_OK);
    CHECK(graph_meta.core.dispatch(0.016) == VISE_OK);
    bool saw_graph_meta = false;
    for (const auto& line : graph_meta.logs.infos) {
        if (line == "graph_meta_ok")
            saw_graph_meta = true;
    }
    CHECK(saw_graph_meta);
    CHECK(graph_meta.logs.reload_failures == 0u && graph_meta.logs.tick_failures == 0u &&
          graph_meta.logs.event_failures == 0u);
    graph_meta.plugin.stop();
    vise::luau::anim::clear_custom_catalog();
    return true;
}

struct PoseBridgeCapture {
    vise_anim_pose_override_v1 sets[8]{};
    uint64_t peds[8]{};
    uint64_t owners[8]{};
    int count = 0;
    int clears = 0;
};

vise_status_t VISE_CALL pose_scale_test_set(void* ctx, uint64_t ped, uint64_t owner,
                                            const vise_anim_pose_override_v1* ov) noexcept
{
    auto& cap = *static_cast<PoseBridgeCapture*>(ctx);
    if (ov == nullptr || cap.count >= 8)
        return VISE_ERR_INVALID_ARG;
    cap.sets[cap.count] = *ov;
    cap.peds[cap.count] = ped;
    cap.owners[cap.count] = owner;
    ++cap.count;
    return VISE_OK;
}

vise_status_t VISE_CALL pose_scale_test_clear(void* ctx, uint64_t) noexcept
{
    auto& cap = *static_cast<PoseBridgeCapture*>(ctx);
    ++cap.clears;
    return VISE_OK;
}

int32_t VISE_CALL pose_scale_test_active(void*) noexcept
{
    return 1;
}

bool anim_pose_scale_tests()
{
    PoseBridgeCapture capture;
    vise_anim_pose_api_v1 api{};
    api.size = static_cast<uint32_t>(sizeof(api));
    api.ctx = &capture;
    api.set_override = &pose_scale_test_set;
    api.clear_ped = &pose_scale_test_clear;
    api.clear_owner = &pose_scale_test_clear;
    api.is_hook_active = &pose_scale_test_active;

    Host host;
    const auto bind = host.module.symbol<vise_luau_set_anim_pose_bridge_fn>("vise_luau_set_anim_pose_bridge");
    CHECK(bind != nullptr);
    CHECK(host.start());
    CHECK(bind(&api) == VISE_OK);
    CHECK(host.queue(R"lua(
        local function fails_with(fn, needle)
            local ok, err = pcall(fn)
            assert(ok == false, "expected an error")
            assert(string.find(tostring(err), needle, 1, true) ~= nil, tostring(err))
        end
        assert(vise.anim.pose.is_available() == true)
        local ok_scale, err_scale = vise.anim.pose.set(7, 0, {
            scale = { x = 1.5, y = 2.0, z = 0.5 },
        })
        assert(ok_scale == true, tostring(err_scale))
        local ok_both, err_both = vise.anim.pose.set(7, 11, {
            rot = { x = 0, y = 0, z = 0, w = 1 },
            pos = { x = 0.25, y = -1, z = 3 },
            scale = { 1.5, 2.0, 0.5 },
            weight = 0.5,
            additive = true,
        })
        assert(ok_both == true, tostring(err_both))
        local ok_uniform, err_uniform = vise.anim.pose.set(7, 3, { scale = 1.25 })
        assert(ok_uniform == true, tostring(err_uniform))
        fails_with(function()
            vise.anim.pose.set(7, "skel_head", { scale = { x = 0/0, y = 1, z = 1 } })
        end, "finite")
        fails_with(function()
            vise.anim.pose.set(7, "skel_head", { scale = { x = 1.5, y = 2.0 } })
        end, "number")
        fails_with(function()
            vise.anim.pose.set(7, "skel_head", { scale = 0/0 })
        end, "finite")
        fails_with(function()
            vise.anim.pose.set(7, "skel_head", {})
        end, "pose options need rot, pos, or scale")
        vise.log("pose_scale_ok")
    )lua") == VISE_OK);
    CHECK(host.core.dispatch(0.016) == VISE_OK);
    CHECK(host.logs.reload_failures == 0u && host.logs.tick_failures == 0u);
    CHECK(host.logs.last_info() == "pose_scale_ok");
    CHECK(capture.count == 3);
    CHECK(capture.peds[0] == 7u && capture.owners[0] != 0u);
    CHECK(capture.sets[0].size == static_cast<uint32_t>(sizeof(vise_anim_pose_override_v1)));
    CHECK(capture.sets[0].bone == 0u);
    CHECK(capture.sets[0].flags == static_cast<uint32_t>(VISE_ANIM_POSE_WRITE_SCALE));
    CHECK(capture.sets[0].weight == 1.0f);
    CHECK(capture.sets[0].scale_x == 1.5f);
    CHECK(capture.sets[0].scale_y == 2.0f);
    CHECK(capture.sets[0].scale_z == 0.5f);
    CHECK(capture.sets[0].rot_w == 1.0f);
    CHECK(capture.sets[0].pos_x == 0.0f && capture.sets[0].pos_y == 0.0f && capture.sets[0].pos_z == 0.0f);

    CHECK(capture.peds[1] == 7u);
    CHECK(capture.sets[1].bone == 11u);
    const uint32_t combined_flags =
        static_cast<uint32_t>(VISE_ANIM_POSE_WRITE_ROTATION) |
        static_cast<uint32_t>(VISE_ANIM_POSE_WRITE_TRANSLATION) |
        static_cast<uint32_t>(VISE_ANIM_POSE_WRITE_SCALE) |
        static_cast<uint32_t>(VISE_ANIM_POSE_ADDITIVE);
    CHECK(capture.sets[1].flags == combined_flags);
    CHECK(capture.sets[1].weight == 0.5f);
    CHECK(capture.sets[1].rot_x == 0.0f && capture.sets[1].rot_y == 0.0f);
    CHECK(capture.sets[1].rot_z == 0.0f && capture.sets[1].rot_w == 1.0f);
    CHECK(capture.sets[1].pos_x == 0.25f && capture.sets[1].pos_y == -1.0f && capture.sets[1].pos_z == 3.0f);
    CHECK(capture.sets[1].scale_x == 1.5f && capture.sets[1].scale_y == 2.0f && capture.sets[1].scale_z == 0.5f);

    CHECK(capture.sets[2].bone == 3u);
    CHECK(capture.sets[2].flags == static_cast<uint32_t>(VISE_ANIM_POSE_WRITE_SCALE));
    CHECK(capture.sets[2].scale_x == 1.25f && capture.sets[2].scale_y == 1.25f && capture.sets[2].scale_z == 1.25f);

    host.plugin.stop();
    CHECK(capture.clears >= 1);
    return true;
}

struct PoseHandleSet {
    uint64_t lo = 0u;
    uint64_t hi = 0u;
    uint64_t owner = 0u;
    uint32_t bone = 0u;
};

struct PoseHandleClear {
    uint64_t lo = 0u;
    uint64_t hi = 0u;
    uint32_t bone = 0u;
    int one_bone = 0;
};

struct PoseHandleCapture {
    PoseHandleSet sets[12]{};
    int set_count = 0;
    PoseHandleClear clears[12]{};
    int clear_count = 0;
    int public_calls = 0;
    int owner_clears = 0;
};

vise_status_t VISE_CALL pose_handle_public_set(void* ctx, uint64_t, uint64_t,
                                               const vise_anim_pose_override_v1*) noexcept
{
    ++static_cast<PoseHandleCapture*>(ctx)->public_calls;
    return VISE_ERR_INVALID_ARG;
}

vise_status_t VISE_CALL pose_handle_public_clear(void* ctx, uint64_t) noexcept
{
    ++static_cast<PoseHandleCapture*>(ctx)->public_calls;
    return VISE_ERR_INVALID_ARG;
}

vise_status_t VISE_CALL pose_handle_clear_owner(void* ctx, uint64_t) noexcept
{
    ++static_cast<PoseHandleCapture*>(ctx)->owner_clears;
    return VISE_OK;
}

vise_status_t VISE_CALL pose_handle_set(void* ctx, uint64_t ped_lo, uint64_t ped_hi, uint64_t owner,
                                        const vise_anim_pose_override_v1* ov) noexcept
{
    auto& cap = *static_cast<PoseHandleCapture*>(ctx);
    if (ov == nullptr || cap.set_count >= 12)
        return VISE_ERR_INVALID_ARG;
    PoseHandleSet& slot = cap.sets[cap.set_count++];
    slot.lo = ped_lo;
    slot.hi = ped_hi;
    slot.owner = owner;
    slot.bone = ov->bone;
    return VISE_OK;
}

vise_status_t VISE_CALL pose_handle_clear_ped(void* ctx, uint64_t ped_lo, uint64_t ped_hi) noexcept
{
    auto& cap = *static_cast<PoseHandleCapture*>(ctx);
    if (cap.clear_count >= 12)
        return VISE_ERR_INVALID_ARG;
    PoseHandleClear& slot = cap.clears[cap.clear_count++];
    slot.lo = ped_lo;
    slot.hi = ped_hi;
    slot.one_bone = 0;
    return VISE_OK;
}

vise_status_t VISE_CALL pose_handle_clear_bone(void* ctx, uint64_t ped_lo, uint64_t ped_hi,
                                               uint32_t bone) noexcept
{
    auto& cap = *static_cast<PoseHandleCapture*>(ctx);
    if (cap.clear_count >= 12)
        return VISE_ERR_INVALID_ARG;
    PoseHandleClear& slot = cap.clears[cap.clear_count++];
    slot.lo = ped_lo;
    slot.hi = ped_hi;
    slot.bone = bone;
    slot.one_bone = 1;
    return VISE_OK;
}

vise_status_t VISE_CALL pose_handle_bone_count(void*, uint64_t, uint64_t, uint32_t* out_count) noexcept
{
    if (out_count == nullptr)
        return VISE_ERR_INVALID_ARG;
    *out_count = 8u;
    return VISE_OK;
}

vise_status_t VISE_CALL pose_handle_resolve_name(void*, uint64_t, uint64_t, uint32_t name_hash,
                                                 uint32_t* out_index) noexcept
{
    if (out_index == nullptr)
        return VISE_ERR_INVALID_ARG;
    if (name_hash == vise::luau::anim::joaat32_lower("skel_head")) {
        *out_index = 2u;
        return VISE_OK;
    }
    if (name_hash == vise::luau::anim::joaat32_lower("skel_tail0")) {
        *out_index = 4u;
        return VISE_OK;
    }
    return VISE_ERR_NOT_FOUND;
}

bool anim_pose_handle_bone_tests()
{
    PoseHandleCapture capture;
    vise::AnimPoseApiExt api{};
    api.base.size = static_cast<uint32_t>(sizeof(api));
    api.base.ctx = &capture;
    api.base.set_override = &pose_handle_public_set;
    api.base.clear_ped = &pose_handle_public_clear;
    api.base.clear_owner = &pose_handle_clear_owner;
    api.base.is_hook_active = &pose_scale_test_active;
    api.set_override_handle = &pose_handle_set;
    api.clear_ped_handle = &pose_handle_clear_ped;
    api.clear_bone_handle = &pose_handle_clear_bone;
    api.bone_count = &pose_handle_bone_count;
    api.resolve_bone_name = &pose_handle_resolve_name;

    Host host;
    const auto bind = host.module.symbol<vise_luau_set_anim_pose_bridge_fn>("vise_luau_set_anim_pose_bridge");
    CHECK(bind != nullptr);
    CHECK(host.start());
    CHECK(bind(&api.base) == VISE_OK);
    CHECK(host.queue(R"lua(
        local function fails_with(fn, needle)
            local ok, err = pcall(fn)
            assert(ok == false, "expected an error")
            assert(string.find(tostring(err), needle, 1, true) ~= nil, tostring(err))
        end
        local function u64le(n)
            local parts = {}
            for i = 1, 8 do
                parts[i] = string.char(n % 256)
                n = math.floor(n / 256)
            end
            return table.concat(parts)
        end
        local lo = 17
        local hi1 = 34
        local hi2 = 51
        local h1 = u64le(lo) .. u64le(hi1)
        local h2 = u64le(lo) .. u64le(hi2)
        assert(#h1 == 16 and #h2 == 16)

        local ok, err = vise.anim.pose.set(h1, "skel_head", { scale = 1 })
        assert(ok == true, tostring(err))
        ok, err = vise.anim.pose.set(h1, "no_such_bone", { scale = 1 })
        assert(ok == false and err == "bone_not_found", tostring(err))
        ok, err = vise.anim.pose.set(h1, 8, { scale = 1 })
        assert(ok == false and err == "bone_out_of_range", tostring(err))
        ok, err = vise.anim.pose.set(h2, 3, { scale = 1.5 })
        assert(ok == true, tostring(err))
        ok, err = vise.anim.pose.set({ lo = lo, hi = hi2 }, 1, { pos = { x = 0, y = 0, z = 1 } })
        assert(ok == true, tostring(err))
        ok, err = vise.anim.pose.set({ lo, hi2 }, 6, { scale = 1 })
        assert(ok == true, tostring(err))
        ok, err = vise.anim.pose.set("00000000000000110000000000000022", "skel_tail0", { scale = 2 })
        assert(ok == true, tostring(err))
        ok, err = vise.anim.pose.set("0x00000000000000110000000000000022", 5, { scale = 1 })
        assert(ok == true, tostring(err))
        ok, err = vise.anim.pose.set("0x100000001", 0, { scale = 1 })
        assert(ok == true, tostring(err))
        ok, err = vise.anim.pose.set(h2, 7, { scale = 1 })
        assert(ok == true, tostring(err))

        ok, err = vise.anim.pose.clear(h1, "skel_head")
        assert(ok == true, tostring(err))
        ok, err = vise.anim.pose.clear(h1, "no_such_bone")
        assert(ok == false and err == "bone_not_found", tostring(err))
        ok, err = vise.anim.pose.clear(h1, 8)
        assert(ok == false and err == "bone_out_of_range", tostring(err))
        ok, err = vise.anim.pose.clear(h2)
        assert(ok == true, tostring(err))
        ok, err = vise.anim.pose.clear(h1, 7)
        assert(ok == true, tostring(err))

        fails_with(function() vise.anim.pose.set("", 0, { scale = 1 }) end, "ped")
        fails_with(function() vise.anim.pose.set("abcdefgh", 0, { scale = 1 }) end, "ped")
        fails_with(function() vise.anim.pose.set(h1, "", { scale = 1 }) end, "empty")
        fails_with(function() vise.anim.pose.set(h1, -1, { scale = 1 }) end, "uint32")
        fails_with(function() vise.anim.pose.set(h1, 0/0, { scale = 1 }) end, "uint32")
        fails_with(function() vise.anim.pose.set(h1, math.huge, { scale = 1 }) end, "uint32")
        vise.log("pose_handle_ok")
    )lua") == VISE_OK);
    CHECK(host.core.dispatch(0.016) == VISE_OK);
    CHECK(host.logs.reload_failures == 0u && host.logs.tick_failures == 0u);
    CHECK(host.logs.last_info() == "pose_handle_ok");
    CHECK(capture.public_calls == 0);
    CHECK(capture.set_count == 8);
    const PoseHandleSet expect_sets[8] = {
        {17u, 34u, 0u, 2u}, {17u, 51u, 0u, 3u}, {17u, 51u, 0u, 1u}, {17u, 51u, 0u, 6u},
        {17u, 34u, 0u, 4u}, {17u, 34u, 0u, 5u}, {0x100000001ull, 0u, 0u, 0u}, {17u, 51u, 0u, 7u},
    };
    for (int i = 0; i < 8; ++i) {
        CHECK(capture.sets[i].lo == expect_sets[i].lo);
        CHECK(capture.sets[i].hi == expect_sets[i].hi);
        CHECK(capture.sets[i].bone == expect_sets[i].bone);
        CHECK(capture.sets[i].owner != 0u);
    }
    CHECK(capture.sets[0].lo == capture.sets[1].lo);
    CHECK(capture.sets[0].hi != capture.sets[1].hi);
    CHECK(capture.clear_count == 3);
    CHECK(capture.clears[0].one_bone == 1 && capture.clears[0].lo == 17u && capture.clears[0].hi == 34u &&
          capture.clears[0].bone == 2u);
    CHECK(capture.clears[1].one_bone == 0 && capture.clears[1].lo == 17u && capture.clears[1].hi == 51u);
    CHECK(capture.clears[2].one_bone == 1 && capture.clears[2].lo == 17u && capture.clears[2].hi == 34u &&
          capture.clears[2].bone == 7u);

    host.plugin.stop();
    CHECK(capture.owner_clears >= 1);
    return true;
}

struct PoseManyHandle {
    uint64_t lo = 0u;
    uint64_t hi = 0u;
    uint64_t owner = 0u;
    vise_anim_pose_override_v1 ov{};
};

struct PoseManyBatch {
    uint64_t lo = 0u;
    uint64_t hi = 0u;
    uint64_t owner = 0u;
    std::vector<vise_anim_pose_override_v1> rows;
};

struct PoseManyCapture {
    std::vector<PoseManyBatch> batches;
    std::vector<PoseManyHandle> handles;
    int public_sets = 0;
    int bone_count_calls = 0;
    int ped_from_handle_calls = 0;
    int publish_calls = 0;
};

vise_status_t VISE_CALL pose_many_public_set(void* ctx, uint64_t, uint64_t,
                                             const vise_anim_pose_override_v1*) noexcept
{
    ++static_cast<PoseManyCapture*>(ctx)->public_sets;
    return VISE_ERR_INVALID_ARG;
}

vise_status_t VISE_CALL pose_many_public_clear(void*, uint64_t) noexcept
{
    return VISE_OK;
}

vise_status_t VISE_CALL pose_many_clear_owner(void*, uint64_t) noexcept
{
    return VISE_OK;
}

vise_status_t VISE_CALL pose_many_clear_ped_handle(void*, uint64_t, uint64_t) noexcept
{
    return VISE_OK;
}

vise_status_t VISE_CALL pose_many_clear_bone_handle(void*, uint64_t, uint64_t, uint32_t) noexcept
{
    return VISE_OK;
}

vise_status_t VISE_CALL pose_many_handle_set(void* ctx, uint64_t ped_lo, uint64_t ped_hi, uint64_t owner,
                                            const vise_anim_pose_override_v1* ov) noexcept
{
    auto& cap = *static_cast<PoseManyCapture*>(ctx);
    if (ov == nullptr)
        return VISE_ERR_INVALID_ARG;
    PoseManyHandle slot;
    slot.lo = ped_lo;
    slot.hi = ped_hi;
    slot.owner = owner;
    slot.ov = *ov;
    cap.handles.push_back(slot);
    return VISE_OK;
}

vise_status_t VISE_CALL pose_many_batch(void* ctx, uint64_t ped_lo, uint64_t ped_hi, uint64_t owner,
                                       const vise_anim_pose_override_v1* overrides, uint32_t count) noexcept
{
    auto& cap = *static_cast<PoseManyCapture*>(ctx);
    ++cap.ped_from_handle_calls;
    ++cap.publish_calls;
    if (overrides == nullptr || count == 0u || count > 64u)
        return VISE_ERR_INVALID_ARG;
    PoseManyBatch batch;
    batch.lo = ped_lo;
    batch.hi = ped_hi;
    batch.owner = owner;
    batch.rows.assign(overrides, overrides + count);
    cap.batches.push_back(std::move(batch));
    return VISE_OK;
}

vise_status_t VISE_CALL pose_many_bone_count(void* ctx, uint64_t, uint64_t, uint32_t* out_count) noexcept
{
    if (out_count == nullptr)
        return VISE_ERR_INVALID_ARG;
    ++static_cast<PoseManyCapture*>(ctx)->bone_count_calls;
    *out_count = 48u;
    return VISE_OK;
}

const vise_anim_pose_override_v1* find_pose_row(const PoseManyBatch& batch, uint32_t bone)
{
    const vise_anim_pose_override_v1* found = nullptr;
    for (const vise_anim_pose_override_v1& row : batch.rows) {
        if (row.bone == bone)
            found = &row;
    }
    return found;
}

bool pose_rows_are_bones(const PoseManyBatch& batch, uint32_t count)
{
    if (batch.rows.size() != count)
        return false;
    std::vector<int> seen(count, 0);
    for (const vise_anim_pose_override_v1& row : batch.rows) {
        if (row.bone >= count)
            return false;
        ++seen[row.bone];
    }
    for (int hits : seen) {
        if (hits != 1)
            return false;
    }
    return true;
}

bool anim_pose_set_many_tests()
{
    PoseManyCapture capture;
    vise::AnimPoseApiExt api{};
    api.base.size = static_cast<uint32_t>(sizeof(api));
    api.base.ctx = &capture;
    api.base.set_override = &pose_many_public_set;
    api.base.clear_ped = &pose_many_public_clear;
    api.base.clear_owner = &pose_many_clear_owner;
    api.base.is_hook_active = &pose_scale_test_active;
    api.set_override_handle = &pose_many_handle_set;
    api.clear_ped_handle = &pose_many_clear_ped_handle;
    api.clear_bone_handle = &pose_many_clear_bone_handle;
    api.bone_count = &pose_many_bone_count;
    api.resolve_bone_name = &pose_handle_resolve_name;
    api.set_overrides_batch = &pose_many_batch;

    {
    Host host;
    const auto bind = host.module.symbol<vise_luau_set_anim_pose_bridge_fn>("vise_luau_set_anim_pose_bridge");
    CHECK(bind != nullptr);
    CHECK(host.start());
    CHECK(bind(&api.base) == VISE_OK);
    CHECK(host.queue(R"lua(
        local function fails_with(fn, needle)
            local ok, err = pcall(fn)
            assert(ok == false, "expected an error")
            assert(string.find(tostring(err), needle, 1, true) ~= nil, tostring(err))
        end
        local function u64le(n)
            local parts = {}
            for i = 1, 8 do
                parts[i] = string.char(n % 256)
                n = math.floor(n / 256)
            end
            return table.concat(parts)
        end
        local lo = 17
        local hi = 34
        local h1 = u64le(lo) .. u64le(hi)
        assert(#h1 == 16)

        local ok, err = vise.anim.pose.set_many(11, {})
        assert(ok == false and err == "pose batch is empty", tostring(err))
        fails_with(function() vise.anim.pose.set_many(11, "nope") end, "table")

        ok, err = vise.anim.pose.set_many(h1, {
            [0] = { rot = { x = 0, y = 0, z = 0, w = 1 } },
            [1] = { pos = { x = 1, y = 2, z = 3 } },
        })
        assert(ok == true, tostring(err))

        ok, err = vise.anim.pose.set_many({ lo = lo, hi = hi }, {
            [1] = { rot = { x = 0, y = 0, z = 0, w = 1 } },
        })
        assert(ok == true, tostring(err))

        ok, err = vise.anim.pose.set_many("00000000000000110000000000000022", {
            { bone = 3, scale = 1.5 },
        })
        assert(ok == true, tostring(err))

        ok, err = vise.anim.pose.set_many(h1, {
            { bone = 4, scale = 1 },
            { bone = 4, scale = 3 },
        })
        assert(ok == true, tostring(err))

        local ten = {}
        for i = 0, 9 do
            ten[i] = { pos = { x = i, y = 0, z = 0 } }
        end
        ok, err = vise.anim.pose.set_many(h1, ten)
        assert(ok == true, tostring(err))

        local wide = {}
        for i = 0, 31 do
            wide[i] = { scale = 1 }
        end
        ok, err = vise.anim.pose.set_many(h1, wide)
        assert(ok == true, tostring(err))

        ok, err = vise.anim.pose.set_many(h1, {
            [5] = { rot = { x = 0, y = 0, z = 0, w = 1 }, weight = 0.5 },
            skel_head = { pos = { x = 0, y = 0, z = 0.5 } },
        }, { weight = 0.25, additive = true, ttl_ms = 500 })
        assert(ok == true, tostring(err))

        ok, err = vise.anim.pose.set_many(h1, {
            [0] = { rot = { x = 0, y = 0, z = 0, w = 1 }, weight = 0.25 },
            [1] = { rot = { x = 0, y = 0, z = 0, w = 1 }, weight = 0.5 },
        })
        assert(ok == false and err == "pose_option_conflict", tostring(err))

        ok, err = vise.anim.pose.set(h1, 2, { scale = 1.5 })
        assert(ok == true, tostring(err))

        ok, err = vise.anim.pose.set_many(h1, {
            [0] = { scale = 1 },
            [1] = { scale = 1 },
            missing_bone = { scale = 1 },
            skel_head = { scale = 1 },
            [3] = { scale = 1 },
        })
        assert(ok == false and err == "bone_not_found", tostring(err))

        ok, err = vise.anim.pose.set_many(h1, {
            [0] = { scale = 1 },
            [48] = { scale = 1 },
        })
        assert(ok == false and err == "bone_out_of_range", tostring(err))

        fails_with(function()
            vise.anim.pose.set_many(h1, {
                [0] = { scale = 1, ttl = 10, ttl_ms = 20 },
            })
        end, "conflicts")
        vise.log("pose_set_many_ok")
    )lua") == VISE_OK);
    CHECK(host.core.dispatch(0.016) == VISE_OK);
    CHECK(host.logs.reload_failures == 0u && host.logs.tick_failures == 0u);
    CHECK(host.logs.last_info() == "pose_set_many_ok");
    CHECK(capture.public_sets == 0);
    CHECK(capture.batches.size() == 7u);
    CHECK(capture.ped_from_handle_calls == 7);
    CHECK(capture.publish_calls == 7);
    CHECK(capture.bone_count_calls == 10);
    CHECK(capture.handles.size() == 1u);

    std::size_t row_total = 0u;
    for (const PoseManyBatch& batch : capture.batches) {
        CHECK(batch.lo == 17u && batch.hi == 34u);
        CHECK(batch.owner != 0u);
        row_total += batch.rows.size();
    }
    CHECK(row_total == 50u);
    CHECK(capture.ped_from_handle_calls == 7);

    const PoseManyBatch& roots = capture.batches[0];
    CHECK(roots.rows.size() == 2u);
    const vise_anim_pose_override_v1* bone0 = find_pose_row(roots, 0u);
    const vise_anim_pose_override_v1* bone1 = find_pose_row(roots, 1u);
    CHECK(bone0 != nullptr && bone1 != nullptr);
    CHECK(bone0->flags == static_cast<uint32_t>(VISE_ANIM_POSE_WRITE_ROTATION));
    CHECK(bone0->rot_w == 1.0f);
    CHECK(bone1->flags == static_cast<uint32_t>(VISE_ANIM_POSE_WRITE_TRANSLATION));
    CHECK(bone1->pos_x == 1.0f && bone1->pos_y == 2.0f && bone1->pos_z == 3.0f);

    CHECK(capture.batches[1].rows.size() == 1u);
    CHECK(capture.batches[1].rows[0].bone == 1u);
    CHECK(capture.batches[1].rows[0].flags == static_cast<uint32_t>(VISE_ANIM_POSE_WRITE_ROTATION));

    CHECK(capture.batches[2].rows.size() == 1u);
    CHECK(capture.batches[2].rows[0].bone == 3u);
    CHECK(capture.batches[2].rows[0].flags == static_cast<uint32_t>(VISE_ANIM_POSE_WRITE_SCALE));
    CHECK(capture.batches[2].rows[0].scale_x == 1.5f);
    CHECK(capture.batches[2].rows[0].scale_y == 1.5f);
    CHECK(capture.batches[2].rows[0].scale_z == 1.5f);

    CHECK(capture.batches[3].rows.size() == 2u);
    CHECK(capture.batches[3].rows[0].bone == 4u && capture.batches[3].rows[1].bone == 4u);
    CHECK(capture.batches[3].rows[0].scale_x == 1.0f);
    CHECK(capture.batches[3].rows[1].scale_x == 3.0f);

    CHECK(pose_rows_are_bones(capture.batches[4], 10u));
    const vise_anim_pose_override_v1* bone7 = find_pose_row(capture.batches[4], 7u);
    CHECK(bone7 != nullptr && bone7->pos_x == 7.0f);
    CHECK(pose_rows_are_bones(capture.batches[5], 32u));

    const PoseManyBatch& shared = capture.batches[6];
    CHECK(shared.rows.size() == 2u);
    const vise_anim_pose_override_v1* weighted = find_pose_row(shared, 5u);
    const vise_anim_pose_override_v1* head = find_pose_row(shared, 2u);
    CHECK(weighted != nullptr && head != nullptr);
    const uint32_t additive_rot = static_cast<uint32_t>(VISE_ANIM_POSE_WRITE_ROTATION) |
                                  static_cast<uint32_t>(VISE_ANIM_POSE_ADDITIVE);
    const uint32_t additive_pos = static_cast<uint32_t>(VISE_ANIM_POSE_WRITE_TRANSLATION) |
                                  static_cast<uint32_t>(VISE_ANIM_POSE_ADDITIVE);
    CHECK(weighted->flags == additive_rot);
    CHECK(head->flags == additive_pos);
    CHECK(weighted->weight == 0.5f && head->weight == 0.5f);
    CHECK(weighted->ttl_ms == 500 && head->ttl_ms == 500);
    CHECK(head->pos_z == 0.5f);

    const PoseManyHandle& prior = capture.handles[0];
    CHECK(prior.lo == 17u && prior.hi == 34u);
    CHECK(prior.owner != 0u);
    CHECK(prior.ov.bone == 2u);
    CHECK(prior.ov.flags == static_cast<uint32_t>(VISE_ANIM_POSE_WRITE_SCALE));
    CHECK(prior.ov.scale_x == 1.5f && prior.ov.scale_y == 1.5f && prior.ov.scale_z == 1.5f);
    host.plugin.stop();
    }

    PoseManyCapture older;
    vise::AnimPoseApiExt old_api{};
    old_api.base.size = static_cast<uint32_t>(offsetof(vise::AnimPoseApiExt, set_overrides_batch));
    old_api.base.ctx = &older;
    old_api.base.set_override = &pose_many_public_set;
    old_api.base.clear_ped = &pose_many_public_clear;
    old_api.base.clear_owner = &pose_many_clear_owner;
    old_api.base.is_hook_active = &pose_scale_test_active;
    old_api.set_override_handle = &pose_many_handle_set;
    old_api.clear_ped_handle = &pose_many_clear_ped_handle;
    old_api.clear_bone_handle = &pose_many_clear_bone_handle;
    old_api.bone_count = &pose_many_bone_count;
    old_api.resolve_bone_name = &pose_handle_resolve_name;

    Host fallback;
    const auto bind_old = fallback.module.symbol<vise_luau_set_anim_pose_bridge_fn>("vise_luau_set_anim_pose_bridge");
    CHECK(bind_old != nullptr);
    CHECK(fallback.start());
    CHECK(bind_old(&old_api.base) == VISE_OK);
    CHECK(fallback.queue(R"lua(
        local function u64le(n)
            local parts = {}
            for i = 1, 8 do
                parts[i] = string.char(n % 256)
                n = math.floor(n / 256)
            end
            return table.concat(parts)
        end
        local h1 = u64le(17) .. u64le(34)
        local ok, err = vise.anim.pose.set_many(h1, {
            { bone = 0, scale = 1 },
            { bone = 1, scale = 1 },
            { bone = 2, rot = { x = 0, y = 0, z = 0, w = 1 } },
        })
        assert(ok == true, tostring(err))
        ok, err = vise.anim.pose.set(h1, 4, { scale = 1 })
        assert(ok == true, tostring(err))
        vise.log("pose_set_many_fallback_ok")
    )lua") == VISE_OK);
    CHECK(fallback.core.dispatch(0.016) == VISE_OK);
    CHECK(fallback.logs.reload_failures == 0u && fallback.logs.tick_failures == 0u);
    CHECK(fallback.logs.last_info() == "pose_set_many_fallback_ok");
    CHECK(older.batches.empty());
    CHECK(older.ped_from_handle_calls == 0);
    CHECK(older.publish_calls == 0);
    CHECK(older.public_sets == 0);
    CHECK(older.bone_count_calls == 2);
    CHECK(older.handles.size() == 4u);
    CHECK(older.handles[0].ov.bone == 0u);
    CHECK(older.handles[1].ov.bone == 1u);
    CHECK(older.handles[2].ov.bone == 2u);
    CHECK(older.handles[2].ov.flags == static_cast<uint32_t>(VISE_ANIM_POSE_WRITE_ROTATION));
    CHECK(older.handles[3].ov.bone == 4u);
    CHECK(older.handles[3].lo == 17u && older.handles[3].hi == 34u);
    CHECK(older.handles[0].owner != 0u);
    fallback.plugin.stop();
    return true;
}

bool dev_bridge_tests()
{
    auto parse_obj = [](std::string_view json, vise::luau::DataObject& out_obj) -> bool {
        vise::luau::DataValue root;
        if (!vise::luau::parse_json(json, root, 256u * 1024u, 32u, 4096u) || !root.is_object())
            return false;
        out_obj = std::move(std::get<vise::luau::DataObject>(root.value));
        return true;
    };

    auto eval_with_ticks = [](Host& host, std::string_view code, uint32_t timeout_ms,
                              std::string& out_json, vise_status_t& out_status) -> bool {
        std::atomic<bool> done{false};
        std::thread worker([&]() {
            std::vector<char> buf(64u * 1024u);
            std::size_t out_len = 0u;
            vise_status_t st =
                host.dev_eval(code.data(), code.size(), timeout_ms, buf.data(), buf.size(), &out_len);
            if (st == VISE_ERR_OUT_OF_MEMORY && out_len > buf.size()) {
                buf.resize(out_len);
                st = host.dev_eval(code.data(), code.size(), timeout_ms, buf.data(), buf.size(),
                                   &out_len);
            }
            out_status = st;
            if (st == VISE_OK)
                out_json.assign(buf.data(), out_len);
            done.store(true, std::memory_order_release);
        });
        for (int i = 0; i < 200 && !done.load(std::memory_order_acquire); ++i) {
            (void)host.core.dispatch(0.016);
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        worker.join();
        return done.load(std::memory_order_acquire);
    };

    // 1. Core dev_eval scenarios: expressions, statements + print capture, cycles, depth cap,
    //    syntax error, runtime error, infinite-loop budget guard, timeout, buffer-too-small retry.
    {
        Host host;
        CHECK(host.start());
        CHECK(host.dev_eval != nullptr);
        CHECK(host.dev_list_scripts != nullptr);
        CHECK(host.dev_reload != nullptr);

        // Invalid args
        {
            char small[16]{};
            std::size_t len = 0u;
            CHECK(host.dev_eval(nullptr, 4u, 100u, small, sizeof(small), &len) ==
                  VISE_ERR_INVALID_ARG);
            CHECK(host.dev_eval("1", 1u, 100u, nullptr, 10u, &len) == VISE_ERR_INVALID_ARG);
            CHECK(host.dev_eval("1", 1u, 100u, nullptr, 0u, nullptr) == VISE_ERR_INVALID_ARG);
            CHECK(host.dev_list_scripts(nullptr, 10u, &len) == VISE_ERR_INVALID_ARG);
            CHECK(host.dev_list_scripts(nullptr, 0u, nullptr) == VISE_ERR_INVALID_ARG);
            CHECK(host.dev_reload(nullptr, 10u, &len) == VISE_ERR_INVALID_ARG);
            CHECK(host.dev_reload(nullptr, 0u, nullptr) == VISE_ERR_INVALID_ARG);
        }

        // Expression return (number)
        {
            std::string json;
            vise_status_t st = VISE_ERR_INTERNAL;
            CHECK(eval_with_ticks(host, "1 + 2 * 3", 2000u, json, st));
            CHECK(st == VISE_OK);
            vise::luau::DataObject obj;
            CHECK(parse_obj(json, obj));
            CHECK(obj["ok"].is_bool() && std::get<bool>(obj["ok"].value));
            CHECK(obj["result"].is_number() && std::get<double>(obj["result"].value) == 7.0);
            CHECK(obj["prints"].is_array() && std::get<vise::luau::DataArray>(obj["prints"].value).empty());
            CHECK(obj["error"].is_string() && std::get<std::string>(obj["error"].value).empty());
            CHECK(obj["elapsed_ms"].is_number() && std::get<double>(obj["elapsed_ms"].value) >= 0.0);
        }

        // Table + multi-return expressions
        {
            std::string json;
            vise_status_t st = VISE_ERR_INTERNAL;
            CHECK(eval_with_ticks(host, "{ a = 1, b = 'ok', c = {10, 20} }", 2000u, json, st));
            CHECK(st == VISE_OK);
            vise::luau::DataObject obj;
            CHECK(parse_obj(json, obj));
            CHECK(std::get<bool>(obj["ok"].value));
            CHECK(obj["result"].is_object());
            const auto& res = std::get<vise::luau::DataObject>(obj["result"].value);
            CHECK(std::get<double>(res.at("a").value) == 1.0);
            CHECK(std::get<std::string>(res.at("b").value) == "ok");
            CHECK(res.at("c").is_array() && std::get<vise::luau::DataArray>(res.at("c").value).size() == 2u);

            CHECK(eval_with_ticks(host, "10, 'hi', true", 2000u, json, st));
            CHECK(st == VISE_OK);
            CHECK(parse_obj(json, obj));
            CHECK(std::get<bool>(obj["ok"].value));
            CHECK(obj["result"].is_array());
            const auto& arr = std::get<vise::luau::DataArray>(obj["result"].value);
            CHECK(arr.size() == 3u);
            CHECK(std::get<double>(arr[0].value) == 10.0);
            CHECK(std::get<std::string>(arr[1].value) == "hi");
            CHECK(std::get<bool>(arr[2].value) == true);
        }

        // Statement chunk + print(...) capture
        {
            std::string json;
            vise_status_t st = VISE_ERR_INTERNAL;
            CHECK(eval_with_ticks(
                host, "print('hello', 42)\nprint('second')\nlocal x = 7\nreturn x * 3", 2000u, json,
                st));
            CHECK(st == VISE_OK);
            vise::luau::DataObject obj;
            CHECK(parse_obj(json, obj));
            CHECK(std::get<bool>(obj["ok"].value));
            CHECK(std::get<double>(obj["result"].value) == 21.0);
            const auto& prints = std::get<vise::luau::DataArray>(obj["prints"].value);
            CHECK(prints.size() == 2u);
            CHECK(std::get<std::string>(prints[0].value) == "hello\t42");
            CHECK(std::get<std::string>(prints[1].value) == "second");
        }

        // Table cycle & depth cap
        {
            std::string json;
            vise_status_t st = VISE_ERR_INTERNAL;
            CHECK(eval_with_ticks(host, "local t = { k = 1 }; t.self = t; return t", 2000u, json,
                                  st));
            CHECK(st == VISE_OK);
            vise::luau::DataObject obj;
            CHECK(parse_obj(json, obj));
            CHECK(std::get<bool>(obj["ok"].value));
            const auto& res = std::get<vise::luau::DataObject>(obj["result"].value);
            CHECK(std::get<double>(res.at("k").value) == 1.0);
            CHECK(std::get<std::string>(res.at("self").value) == "<cycle>");

            CHECK(eval_with_ticks(
                host, "local t = {}; local c = t; for i = 1, 20 do c.n = {}; c = c.n end; return t",
                2000u, json, st));
            CHECK(st == VISE_OK);
            CHECK(json.find("<max depth>") != std::string::npos);
        }

        // Syntax error
        {
            std::string json;
            vise_status_t st = VISE_ERR_INTERNAL;
            CHECK(eval_with_ticks(host, "function (", 2000u, json, st));
            CHECK(st == VISE_OK);
            vise::luau::DataObject obj;
            CHECK(parse_obj(json, obj));
            CHECK(!std::get<bool>(obj["ok"].value));
            CHECK(obj["result"].is_null());
            CHECK(!std::get<std::string>(obj["error"].value).empty());
        }

        // Runtime error (with prints preserved)
        {
            std::string json;
            vise_status_t st = VISE_ERR_INTERNAL;
            CHECK(eval_with_ticks(host, "print('before_boom')\nerror('boom_42')", 2000u, json, st));
            CHECK(st == VISE_OK);
            vise::luau::DataObject obj;
            CHECK(parse_obj(json, obj));
            CHECK(!std::get<bool>(obj["ok"].value));
            CHECK(obj["result"].is_null());
            const auto& prints = std::get<vise::luau::DataArray>(obj["prints"].value);
            CHECK(prints.size() == 1u && std::get<std::string>(prints[0].value) == "before_boom");
            CHECK(std::get<std::string>(obj["error"].value).find("boom_42") != std::string::npos);
        }

        // Infinite-loop instruction budget guard
        {
            std::string json;
            vise_status_t st = VISE_ERR_INTERNAL;
            CHECK(eval_with_ticks(host, "while true do end", 2000u, json, st));
            CHECK(st == VISE_OK);
            vise::luau::DataObject obj;
            CHECK(parse_obj(json, obj));
            CHECK(!std::get<bool>(obj["ok"].value));
            CHECK(obj["result"].is_null());
            CHECK(std::get<std::string>(obj["error"].value).find("budget exceeded") !=
                  std::string::npos);
        }

        // Timeout (no tick dispatched)
        {
            std::vector<char> buf(4096u);
            std::size_t out_len = 0u;
            const vise_status_t st =
                host.dev_eval("1 + 1", 5u, 60u, buf.data(), buf.size(), &out_len);
            CHECK(st == VISE_OK);
            vise::luau::DataObject obj;
            CHECK(parse_obj(std::string_view(buf.data(), out_len), obj));
            CHECK(!std::get<bool>(obj["ok"].value));
            CHECK(obj["result"].is_null());
            CHECK(std::get<std::string>(obj["error"].value).find("timed out") != std::string::npos);
            // A subsequent tick must cleanly skip the cancelled timed-out job.
            CHECK(host.core.dispatch(0.016) == VISE_OK);
        }

        // Buffer-too-small retry on dev_eval
        {
            std::atomic<bool> done{false};
            vise_status_t first_status = VISE_OK;
            std::size_t required = 0u;
            std::string retry_json;
            vise_status_t retry_status = VISE_ERR_INTERNAL;
            std::thread worker([&]() {
                char tiny[8]{};
                first_status = host.dev_eval("'buffer_retry_ok'", 17u, 2000u, tiny, sizeof(tiny),
                                             &required);
                if (first_status == VISE_ERR_OUT_OF_MEMORY && required > sizeof(tiny)) {
                    std::vector<char> grown(required);
                    std::size_t actual = 0u;
                    retry_status = host.dev_eval("'buffer_retry_ok'", 17u, 2000u, grown.data(),
                                                 grown.size(), &actual);
                    if (retry_status == VISE_OK)
                        retry_json.assign(grown.data(), actual);
                }
                done.store(true, std::memory_order_release);
            });
            for (int i = 0; i < 200 && !done.load(std::memory_order_acquire); ++i) {
                (void)host.core.dispatch(0.016);
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
            worker.join();
            CHECK(first_status == VISE_ERR_OUT_OF_MEMORY);
            CHECK(required > 8u);
            CHECK(retry_status == VISE_OK);
            vise::luau::DataObject obj;
            CHECK(parse_obj(retry_json, obj));
            CHECK(std::get<bool>(obj["ok"].value));
            CHECK(std::get<std::string>(obj["result"].value) == "buffer_retry_ok");
        }

        host.plugin.stop();
    }

    // 2. Watched directory: dev_list_scripts, dev_reload (background + script thread), and
    //    scripts/lib/debug_inspect.luau via require("debug_inspect").
    {
        TempDir dir("dev-bridge");
        CHECK(!dir.path.empty());
        CHECK(dir.write("good.luau",
                        "vise.exports.provide('devtest:ping', function() return 'v1' end)\n"));
        CHECK(dir.write("broken.luau", "error('broken_script_init')\n"));

        // Copy scripts/lib/debug_inspect.luau into <temp>/lib/debug_inspect.luau
        std::error_code ec;
        const auto lib_dir = dir.path / "lib";
        CHECK(std::filesystem::create_directories(lib_dir, ec) && !ec);
        const auto src_inspect =
            std::filesystem::path(luau_examples_dir).parent_path() / "lib" / "debug_inspect.luau";
        std::string inspect_source;
        CHECK(read_file_text(src_inspect, inspect_source));
        {
            std::ofstream out(lib_dir / "debug_inspect.luau", std::ios::binary | std::ios::trunc);
            out.write(inspect_source.data(), static_cast<std::streamsize>(inspect_source.size()));
            CHECK(!!out);
        }

        Host host;
        CHECK(host.start());
        CHECK(host.watch(dir.path) == VISE_OK);
        // Two polls settle DirectoryWatch's stability check.
        CHECK(host.core.dispatch(0.5) == VISE_OK);
        CHECK(host.core.dispatch(0.5) == VISE_OK);

        // dev_list_scripts buffer-too-small retry + full check
        {
            char tiny[4]{};
            std::size_t required = 0u;
            CHECK(host.dev_list_scripts(tiny, sizeof(tiny), &required) == VISE_ERR_OUT_OF_MEMORY);
            CHECK(required > sizeof(tiny));
            std::vector<char> buf(required);
            std::size_t actual = 0u;
            CHECK(host.dev_list_scripts(buf.data(), buf.size(), &actual) == VISE_OK);
            CHECK(actual + 1u == required);
            CHECK(buf[actual] == '\0');

            vise::luau::DataObject obj;
            CHECK(parse_obj(std::string_view(buf.data(), actual), obj));
            CHECK(std::get<bool>(obj["ok"].value));
            CHECK(obj["scripts"].is_array());
            const auto& scripts = std::get<vise::luau::DataArray>(obj["scripts"].value);
            CHECK(scripts.size() == 2u);

            const auto& broken = std::get<vise::luau::DataObject>(scripts[0].value);
            const auto& good = std::get<vise::luau::DataObject>(scripts[1].value);
            CHECK(std::get<std::string>(broken.at("name").value) == "broken.luau");
            CHECK(std::get<bool>(broken.at("active").value) == false);
            CHECK(std::get<std::string>(broken.at("last_error").value).find("broken_script_init") !=
                  std::string::npos);
            CHECK(std::get<double>(broken.at("memory_bytes").value) == 0.0);

            CHECK(std::get<std::string>(good.at("name").value) == "good.luau");
            CHECK(std::get<bool>(good.at("active").value) == true);
            CHECK(std::get<std::string>(good.at("last_error").value).empty());
            CHECK(std::get<double>(good.at("memory_bytes").value) > 0.0);
            CHECK(std::get<std::string>(good.at("path").value).find("good.luau") !=
                  std::string::npos);
        }

        // Verify v1 export via dev_eval
        {
            std::string json;
            vise_status_t st = VISE_ERR_INTERNAL;
            CHECK(eval_with_ticks(host, "vise.exports.call('devtest:ping')", 2000u, json, st));
            CHECK(st == VISE_OK);
            vise::luau::DataObject obj;
            CHECK(parse_obj(json, obj));
            CHECK(std::get<bool>(obj["ok"].value));
            CHECK(std::get<std::string>(obj["result"].value) == "v1");
        }

        // Edit good.luau -> v2, trigger dev_reload from background thread while ticking
        CHECK(dir.write("good.luau",
                        "vise.exports.provide('devtest:ping', function() return 'v2' end)\n"));
        {
            std::atomic<bool> done{false};
            vise_status_t st = VISE_ERR_INTERNAL;
            std::string reload_json;
            std::thread worker([&]() {
                std::vector<char> buf(4096u);
                std::size_t out_len = 0u;
                st = host.dev_reload(buf.data(), buf.size(), &out_len);
                if (st == VISE_OK)
                    reload_json.assign(buf.data(), out_len);
                done.store(true, std::memory_order_release);
            });
            for (int i = 0; i < 200 && !done.load(std::memory_order_acquire); ++i) {
                (void)host.core.dispatch(0.016);
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
            worker.join();
            CHECK(st == VISE_OK);
            vise::luau::DataObject obj;
            CHECK(parse_obj(reload_json, obj));
            CHECK(std::get<bool>(obj["ok"].value));
            CHECK(std::get<double>(obj["reloaded"].value) >= 1.0);
            CHECK(!std::get<std::string>(obj["message"].value).empty());
        }

        {
            std::string json;
            vise_status_t st = VISE_ERR_INTERNAL;
            CHECK(eval_with_ticks(host, "vise.exports.call('devtest:ping')", 2000u, json, st));
            CHECK(st == VISE_OK);
            vise::luau::DataObject obj;
            CHECK(parse_obj(json, obj));
            CHECK(std::get<bool>(obj["ok"].value));
            CHECK(std::get<std::string>(obj["result"].value) == "v2");
        }

        // Edit good.luau -> v3, trigger dev_reload synchronously on script thread + buffer retry
        CHECK(dir.write("good.luau",
                        "vise.exports.provide('devtest:ping', function() return 'v3' end)\n"));
        {
            char tiny[4]{};
            std::size_t required = 0u;
            CHECK(host.dev_reload(tiny, sizeof(tiny), &required) == VISE_ERR_OUT_OF_MEMORY);
            CHECK(required > sizeof(tiny));
            std::vector<char> buf(required);
            std::size_t actual = 0u;
            CHECK(host.dev_reload(buf.data(), buf.size(), &actual) == VISE_OK);
            vise::luau::DataObject obj;
            CHECK(parse_obj(std::string_view(buf.data(), actual), obj));
            CHECK(std::get<bool>(obj["ok"].value));
            CHECK(std::get<double>(obj["reloaded"].value) >= 1.0);
        }

        {
            std::string json;
            vise_status_t st = VISE_ERR_INTERNAL;
            CHECK(eval_with_ticks(host, "vise.exports.call('devtest:ping')", 2000u, json, st));
            CHECK(st == VISE_OK);
            vise::luau::DataObject obj;
            CHECK(parse_obj(json, obj));
            CHECK(std::get<bool>(obj["ok"].value));
            CHECK(std::get<std::string>(obj["result"].value) == "v3");
        }

        // Test debug_inspect.luau via require("debug_inspect") inside dev_eval
        {
            std::string json;
            vise_status_t st = VISE_ERR_INTERNAL;
            CHECK(eval_with_ticks(host, "local ins = require('debug_inspect'); return ins.env()",
                                  2000u, json, st));
            CHECK(st == VISE_OK);
            vise::luau::DataObject obj;
            CHECK(parse_obj(json, obj));
            CHECK(std::get<bool>(obj["ok"].value));
            const auto& env = std::get<vise::luau::DataObject>(obj["result"].value);
            CHECK(std::get<bool>(env.at("ok").value));
            CHECK(std::get<std::string>(env.at("engine").value) == "luau");
            CHECK(std::get<bool>(env.at("game_ui_available").value) == false);
            CHECK(std::get<bool>(env.at("pose_available").value) == false);
            CHECK(std::get<double>(env.at("custom_anim_packs").value) == 0.0);

            CHECK(eval_with_ticks(
                host, "local ins = require('debug_inspect'); return ins.anim('test_dict', 'clip1')",
                2000u, json, st));
            CHECK(st == VISE_OK);
            CHECK(parse_obj(json, obj));
            CHECK(std::get<bool>(obj["ok"].value));
            const auto& anim = std::get<vise::luau::DataObject>(obj["result"].value);
            CHECK(std::get<bool>(anim.at("ok").value));
            CHECK(std::get<std::string>(anim.at("dict").value) == "test_dict");
            CHECK(std::get<bool>(anim.at("dict_exists").value) == false);
            CHECK(std::get<bool>(anim.at("is_playing").value) == false);
            CHECK(std::get<bool>(anim.at("pose_available").value) == false);

            CHECK(eval_with_ticks(
                host, "local ins = require('debug_inspect'); return ins.player()", 2000u, json, st));
            CHECK(st == VISE_OK);
            CHECK(parse_obj(json, obj));
            CHECK(std::get<bool>(obj["ok"].value));
            const auto& player = std::get<vise::luau::DataObject>(obj["result"].value);
            CHECK(std::get<bool>(player.at("ok").value) == false);
            CHECK(std::get<bool>(player.at("natives_available").value) == false);

            CHECK(eval_with_ticks(
                host,
                "local ins = require('debug_inspect'); return ins.probe_native('PLAYER::PLAYER_PED_ID', '->h')",
                2000u, json, st));
            CHECK(st == VISE_OK);
            CHECK(parse_obj(json, obj));
            CHECK(std::get<bool>(obj["ok"].value));
            const auto& probe = std::get<vise::luau::DataObject>(obj["result"].value);
            CHECK(std::get<bool>(probe.at("ok").value) == false);
            CHECK(!std::get<std::string>(probe.at("error").value).empty());
        }

        host.plugin.stop();
    }

    return true;
}

std::string addon_record(std::string_view id, std::string_view name)
{
    const std::uint64_t hash = vise::luau::model_hash64(id);
    static constexpr char digits[] = "0123456789abcdef";
    char hex[16];
    std::uint64_t value = hash;
    for (int i = 15; i >= 0; --i) {
        hex[i] = digits[value & 0xFu];
        value >>= 4u;
    }
    std::string line;
    line.reserve(id.size() + name.size() + 18u);
    line.append(id);
    line.push_back('\t');
    line.append(hex, 16u);
    line.push_back('\t');
    line.append(name);
    line.push_back('\n');
    return line;
}

std::string generic_utf8(const std::filesystem::path& path)
{
    const auto text = path.generic_u8string();
    return std::string(text.begin(), text.end());
}

bool same_path(const std::filesystem::path& left, const std::filesystem::path& right)
{
    return left.lexically_normal() == right.lexically_normal();
}

const vise::luau::VehicleAddon* find_addon(const std::vector<vise::luau::VehicleAddon>& rows,
                                           std::string_view id)
{
    for (const auto& row : rows) {
        if (row.id == id)
            return &row;
    }
    return nullptr;
}

bool vehicle_addons_tests()
{
    constexpr std::uint64_t kCreekHash = 5212437989764621ULL;
    constexpr std::string_view kCreekHex = "001284af4acb2e0d";
    constexpr std::uint64_t kKestrelHash = 0xb9b296cd940e3afeULL;
    constexpr std::string_view kKestrelHex = "b9b296cd940e3afe";
    constexpr std::uint64_t kExactHashLimit = 9007199254740992ULL;

    CHECK(vise::luau::model_hash64("forge_kestrel") == kKestrelHash);
    CHECK(vise::luau::model_hash64("ckw") == kCreekHash);
    CHECK(vise::luau::model_hash64("CKW") == kCreekHash);
    static_assert(static_cast<double>(kCreekHash) == 5212437989764621.0);
    static_assert(kCreekHash <= kExactHashLimit);
    static_assert(kKestrelHash > kExactHashLimit);

    std::uint64_t parsed_hash = 1u;
    CHECK(vise::luau::addon_hash_from_number(0.0, parsed_hash) && parsed_hash == 0u);
    CHECK(vise::luau::addon_hash_from_number(static_cast<double>(kCreekHash), parsed_hash) &&
          parsed_hash == kCreekHash);
    CHECK(vise::luau::addon_hash_from_number(static_cast<double>(kExactHashLimit), parsed_hash) &&
          parsed_hash == kExactHashLimit);
    CHECK(!vise::luau::addon_hash_from_number(-1.0, parsed_hash));
    CHECK(!vise::luau::addon_hash_from_number(1.5, parsed_hash));
    CHECK(!vise::luau::addon_hash_from_number(static_cast<double>(kExactHashLimit) + 2.0, parsed_hash));
    CHECK(!vise::luau::addon_hash_from_number(std::numeric_limits<double>::quiet_NaN(), parsed_hash));
    CHECK(!vise::luau::addon_hash_from_number(std::numeric_limits<double>::infinity(), parsed_hash));
    CHECK(!vise::luau::addon_hash_from_number(static_cast<double>(kKestrelHash), parsed_hash));

    const auto creek_name = vise::luau::parse_addon_query("  Creek  ");
    CHECK(creek_name.kind == vise::luau::AddonQueryKind::name);
    CHECK(creek_name.name == "Creek");
    const auto creek_hex = vise::luau::parse_addon_query(std::string(" ") + std::string(kCreekHex) + " ");
    CHECK(creek_hex.kind == vise::luau::AddonQueryKind::hash && creek_hex.hash == kCreekHash);
    const auto creek_prefixed = vise::luau::parse_addon_query(std::string("0X") + std::string(kCreekHex));
    CHECK(creek_prefixed.kind == vise::luau::AddonQueryKind::hash && creek_prefixed.hash == kCreekHash);
    const auto kestrel_hex = vise::luau::parse_addon_query(std::string(kKestrelHex));
    CHECK(kestrel_hex.kind == vise::luau::AddonQueryKind::hash && kestrel_hex.hash == kKestrelHash);
    const std::string kestrel_upper = [&] {
        std::string text(kKestrelHex);
        for (char& ch : text) {
            if (ch >= 'a' && ch <= 'f')
                ch = static_cast<char>(ch - 'a' + 'A');
        }
        return text;
    }();
    const auto kestrel_upper_query = vise::luau::parse_addon_query(kestrel_upper);
    CHECK(kestrel_upper_query.kind == vise::luau::AddonQueryKind::hash);
    CHECK(kestrel_upper_query.hash == kKestrelHash);
    CHECK(vise::luau::parse_addon_query("").kind == vise::luau::AddonQueryKind::invalid);
    CHECK(vise::luau::parse_addon_query("   ").kind == vise::luau::AddonQueryKind::invalid);
    CHECK(vise::luau::parse_addon_query("0x").kind == vise::luau::AddonQueryKind::invalid);
    CHECK(vise::luau::parse_addon_query(std::string("0x") + std::string(16u, 'f') + "1").kind ==
          vise::luau::AddonQueryKind::invalid);
    CHECK(vise::luau::parse_addon_query(std::string("\tckw\n")).kind == vise::luau::AddonQueryKind::invalid);
    CHECK(vise::luau::parse_addon_query(std::string(129u, 'a')).kind == vise::luau::AddonQueryKind::invalid);
    const auto long_name = vise::luau::parse_addon_query(std::string(128u, 'a'));
    CHECK(long_name.kind == vise::luau::AddonQueryKind::name && long_name.name.size() == 128u);
    const auto decimal_text = vise::luau::parse_addon_query(std::to_string(kCreekHash));
    CHECK(decimal_text.kind == vise::luau::AddonQueryKind::hash);
    CHECK(decimal_text.hash != kCreekHash);
    const auto decimal_name = vise::luau::parse_addon_query("521243798976462");
    CHECK(decimal_name.kind == vise::luau::AddonQueryKind::name);

    CHECK(vise::luau::vehicle_addon_root_for_scripts_dir({}).empty());
    CHECK(vise::luau::list_vehicle_addons({}).empty());

    TempDir missing("addon-missing");
    CHECK(!missing.path.empty());
    CHECK(vise::luau::list_vehicle_addons(missing.path).empty());
    CHECK(vise::luau::list_vehicle_addons(missing.path / "no-such").empty());
    CHECK(vise::luau::vehicle_addon_root_for_scripts_dir(missing.path / "scripts").empty());
    CHECK(write_text_file(missing.path / "not-a-dir", "x"));
    CHECK(vise::luau::vehicle_addon_root_for_scripts_dir(missing.path / "not-a-dir").empty());

    const auto scripts = missing.path / "scripts";
    CHECK(std::filesystem::create_directories(scripts));
    CHECK(same_path(vise::luau::vehicle_addon_root_for_scripts_dir(scripts),
                    missing.path / "mods" / "stream"));

    CHECK(write_text_file(missing.path / "vise-vfs.ini",
                          "[other]\nstream_dir = wrong\n[VFS]\nStream_Dir = \"packs/quoted\" ; note\n"));
    CHECK(same_path(vise::luau::vehicle_addon_root_for_scripts_dir(scripts),
                    missing.path / "packs" / "quoted"));
    CHECK(write_text_file(missing.path / "vise-vfs.ini", "[vfs]\nstream_dir = ../outside\n"));
    CHECK(same_path(vise::luau::vehicle_addon_root_for_scripts_dir(scripts),
                    missing.path / "mods" / "stream"));
    CHECK(write_text_file(missing.path / "vise-vfs.ini", "[vfs]\nstream_dir =\n"));
    CHECK(same_path(vise::luau::vehicle_addon_root_for_scripts_dir(scripts),
                    missing.path / "mods" / "stream"));
    CHECK(write_text_file(scripts / "vise-vfs.ini", "[vfs]\nstream_dir = from-scripts\n"));
    CHECK(write_text_file(missing.path / "vise-vfs.ini", "[vfs]\nstream_dir = from-game\n"));
    CHECK(same_path(vise::luau::vehicle_addon_root_for_scripts_dir(scripts),
                    missing.path / "from-game"));
    CHECK(std::filesystem::remove(missing.path / "vise-vfs.ini"));
    CHECK(same_path(vise::luau::vehicle_addon_root_for_scripts_dir(scripts),
                    missing.path / "from-scripts"));
    CHECK(std::filesystem::remove(scripts / "vise-vfs.ini"));

    TempDir absolute_root("addon-abs");
    CHECK(!absolute_root.path.empty());
    CHECK(write_text_file(missing.path / "vise-vfs.ini",
                          "[vfs]\nstream_dir = " + generic_utf8(absolute_root.path) + "\n"));
    CHECK(same_path(vise::luau::vehicle_addon_root_for_scripts_dir(scripts), absolute_root.path));
    CHECK(write_text_file(absolute_root.path / "VehicleForge" / "addons.tsv",
                          addon_record("ckw", "Creek")));
    const auto absolute_rows = vise::luau::list_vehicle_addons(
        vise::luau::vehicle_addon_root_for_scripts_dir(scripts));
    CHECK(absolute_rows.size() == 1u);
    CHECK(absolute_rows[0].id == "ckw");
    CHECK(absolute_rows[0].hash == kCreekHex);
    std::string huge_ini(65537u, ' ');
    huge_ini.replace(0u, 24u, "[vfs]\nstream_dir = nope\n");
    CHECK(write_text_file(missing.path / "vise-vfs.ini", huge_ini));
    CHECK(same_path(vise::luau::vehicle_addon_root_for_scripts_dir(scripts),
                    missing.path / "mods" / "stream"));

    TempDir catalog("addon-catalog");
    CHECK(!catalog.path.empty());
    const auto stream = catalog.path / "mods" / "stream";
    const std::string kestrel = addon_record("forge_kestrel", "Kestrel");
    const std::string creek = addon_record("ckw", "Creek");
    CHECK(creek.find(std::string(kCreekHex)) != std::string::npos);
    CHECK(kestrel.find(std::string(kKestrelHex)) != std::string::npos);

    CHECK(vise::luau::list_vehicle_addons(catalog.path).empty());
    CHECK(write_text_file(stream / "VehicleSDKStudio" / "addons.tsv", kestrel));
    const auto legacy_only = vise::luau::list_vehicle_addons(stream);
    CHECK(legacy_only.size() == 1u);
    CHECK(legacy_only[0].id == "forge_kestrel");
    CHECK(legacy_only[0].name == "Kestrel");
    CHECK(legacy_only[0].model == "forge_kestrel");
    CHECK(legacy_only[0].hash == kKestrelHex);
    CHECK(legacy_only[0].hash_value == kKestrelHash);
    CHECK(legacy_only[0].maker.empty() && legacy_only[0].category.empty());
    CHECK(legacy_only[0].path.ends_with("VehicleSDKStudio/addons.tsv"));
    const auto nested = vise::luau::list_vehicle_addons(catalog.path);
    CHECK(nested.size() == 1u && nested[0].id == "forge_kestrel");

    CHECK(write_text_file(stream / "VehicleForge" / "addons.tsv", ""));
    CHECK(vise::luau::list_vehicle_addons(stream).empty());
    CHECK(vise::luau::list_vehicle_addons(catalog.path).empty());

    CHECK(write_text_file(stream / "VehicleForge" / "addons.tsv", "this is not a record\n"));
    CHECK(vise::luau::list_vehicle_addons(stream).empty());

    CHECK(std::filesystem::remove(stream / "VehicleForge" / "addons.tsv"));
    CHECK(vise::luau::list_vehicle_addons(stream).size() == 1u);

    std::string mixed;
    mixed += creek;
    mixed += "\n";
    mixed += "not a record\n";
    mixed += "CKW\t" + std::string(kCreekHex) + "\tNope\n";
    mixed += "ckw\t" + kestrel_upper + "\tBadHex\n";
    mixed += "ckw\t0000000000000001\tMismatch\n";
    mixed += std::string(65u, 'a') + "\t" + std::string(kCreekHex) + "\tTooLongId\n";
    mixed += addon_record("edge", std::string(65u, 'B'));
    mixed += addon_record(std::string(64u, 'a'), "Boundary");
    mixed += addon_record("edge", std::string(64u, 'C'));
    mixed += "ckw\t" + std::string(kCreekHex) + "\tCreek\textra\n";
    mixed += "abcdef0123456789\t" + std::string(kCreekHex) + "\tWrongHash\n";
    mixed += kestrel;
    mixed += creek;
    std::string crlf_bus = addon_record("crlf_bus", "Bus");
    CHECK(!crlf_bus.empty() && crlf_bus.back() == '\n');
    crlf_bus.pop_back();
    crlf_bus += "\r\n";
    mixed += crlf_bus;
    mixed += addon_record("abcdef0123456789", "Hex Id");
    std::string bom_mixed;
    bom_mixed.push_back(static_cast<char>(0xEF));
    bom_mixed.push_back(static_cast<char>(0xBB));
    bom_mixed.push_back(static_cast<char>(0xBF));
    bom_mixed += mixed;
    CHECK(write_text_file(stream / "VehicleForge" / "addons.tsv", bom_mixed));

    const auto rows = vise::luau::list_vehicle_addons(stream);
    CHECK(rows.size() == 6u);
    CHECK(rows[0].id == "ckw" && rows[0].name == "Creek" && rows[0].model == "ckw");
    CHECK(rows[0].hash == kCreekHex && rows[0].hash_value == kCreekHash);
    CHECK(rows[0].maker.empty() && rows[0].category.empty());
    CHECK(rows[0].path.ends_with("VehicleForge/addons.tsv"));
    CHECK(rows[1].id == std::string(64u, 'a') && rows[1].name == "Boundary");
    CHECK(rows[2].id == "edge" && rows[2].name == std::string(64u, 'C'));
    CHECK(rows[3].id == "forge_kestrel" && rows[3].name == "Kestrel");
    CHECK(rows[4].id == "crlf_bus" && rows[4].name == "Bus");
    CHECK(rows[5].id == "abcdef0123456789" && rows[5].name == "Hex Id");
    CHECK(find_addon(rows, "ckw") != nullptr && find_addon(rows, "CKW") == nullptr);
    const auto* hex_id = find_addon(rows, "abcdef0123456789");
    CHECK(hex_id != nullptr);
    const auto hex_id_query = vise::luau::parse_addon_query(hex_id->id);
    CHECK(hex_id_query.kind == vise::luau::AddonQueryKind::hash);
    CHECK(hex_id_query.hash != hex_id->hash_value);
    CHECK(vise::luau::addon_matches(*hex_id, hex_id_query));

    CHECK(vise::luau::any_addon_matches(rows, vise::luau::parse_addon_query("ckw")));
    CHECK(vise::luau::any_addon_matches(rows, vise::luau::parse_addon_query("CKW")));
    CHECK(vise::luau::any_addon_matches(rows, vise::luau::parse_addon_query("  creek  ")));
    CHECK(vise::luau::any_addon_matches(rows, vise::luau::parse_addon_query("FORGE_KESTREL")));
    CHECK(vise::luau::any_addon_matches(rows, vise::luau::parse_addon_query("kestrel")));
    CHECK(vise::luau::any_addon_matches(rows, creek_hex));
    CHECK(vise::luau::any_addon_matches(rows, creek_prefixed));
    CHECK(vise::luau::any_addon_matches(rows, kestrel_hex));
    CHECK(vise::luau::any_addon_matches(rows, vise::luau::parse_addon_query(std::string("0x") + std::string(kKestrelHex))));
    vise::luau::AddonQuery creek_number;
    creek_number.kind = vise::luau::AddonQueryKind::hash;
    creek_number.hash = kCreekHash;
    CHECK(vise::luau::any_addon_matches(rows, creek_number));
    CHECK(!vise::luau::any_addon_matches(rows, vise::luau::parse_addon_query("missing")));
    CHECK(!vise::luau::any_addon_matches(rows, vise::luau::parse_addon_query(std::to_string(kCreekHash))));
    CHECK(!vise::luau::any_addon_matches(rows, vise::luau::parse_addon_query("")));
    vise::luau::AddonQuery other_number;
    other_number.kind = vise::luau::AddonQueryKind::hash;
    other_number.hash = 1u;
    CHECK(!vise::luau::any_addon_matches(rows, other_number));
    CHECK(!vise::luau::any_addon_matches({}, creek_number));

    std::string capped;
    for (int i = 0; i < 257; ++i) {
        std::string id = "car_";
        if (i < 100)
            id.push_back('0');
        if (i < 10)
            id.push_back('0');
        id += std::to_string(i);
        capped += addon_record(id, "N");
    }
    CHECK(write_text_file(stream / "VehicleForge" / "addons.tsv", capped));
    const auto capped_rows = vise::luau::list_vehicle_addons(stream);
    CHECK(capped_rows.size() == 256u);
    CHECK(capped_rows.front().id == "car_000");
    CHECK(capped_rows.back().id == "car_255");
    CHECK(find_addon(capped_rows, "car_256") == nullptr);

    std::string exact = creek;
    CHECK(exact.size() < 65536u);
    exact.append(65536u - exact.size(), '\n');
    CHECK(exact.size() == 65536u);
    CHECK(write_text_file(stream / "VehicleForge" / "addons.tsv", exact));
    const auto exact_rows = vise::luau::list_vehicle_addons(stream);
    CHECK(exact_rows.size() == 1u && exact_rows[0].id == "ckw");
    exact.push_back('x');
    CHECK(exact.size() == 65537u);
    CHECK(write_text_file(stream / "VehicleForge" / "addons.tsv", exact));
    CHECK(vise::luau::list_vehicle_addons(stream).empty());

    CHECK(std::filesystem::remove_all(stream / "VehicleForge"));
    CHECK(std::filesystem::create_directory(stream / "VehicleForge"));
    CHECK(write_text_file(stream / "VehicleSDKStudio" / "addons.tsv", kestrel));
    CHECK(vise::luau::list_vehicle_addons(stream).size() == 1u);
    CHECK(std::filesystem::create_directories(stream / "VehicleForge" / "addons.tsv"));
    CHECK(vise::luau::list_vehicle_addons(stream).empty());
    CHECK(std::filesystem::remove_all(stream / "VehicleForge"));
    CHECK(write_text_file(stream / "VehicleForge", "not-a-directory"));
    CHECK(vise::luau::list_vehicle_addons(stream).empty());

    // Fallback root (e.g. %LOCALAPPDATA% on Windows) is consulted only when primary is absent.
    TempDir fb_dir("addon-fallback");
    CHECK(!fb_dir.path.empty());
    CHECK(write_text_file(fb_dir.path / "VehicleForge" / "addons.tsv", creek));
    const auto empty_primary = fb_dir.path / "empty_primary";
    CHECK(std::filesystem::create_directories(empty_primary));
    const auto fb_rows = vise::luau::list_vehicle_addons_with_fallback(empty_primary, fb_dir.path);
    CHECK(fb_rows.size() == 1u && fb_rows[0].id == "ckw");
    // An empty primary index is authoritative and does not fall back.
    CHECK(write_text_file(empty_primary / "VehicleForge" / "addons.tsv", ""));
    CHECK(vise::luau::list_vehicle_addons_with_fallback(empty_primary, fb_dir.path).empty());

    Host bare;
    CHECK(bare.start());
    CHECK(bare.queue(R"lua(
        assert(type(vise.vehicle_addons) == "table")
        assert(type(vise.vehicle_addons.list) == "function")
        assert(type(vise.vehicle_addons.has) == "function")
        assert(#vise.vehicle_addons.list() == 0)
        assert(vise.vehicle_addons.has("ckw") == false)
        assert(vise.vehicle_addons.has("Creek") == false)
        assert(vise.vehicle_addons.has(5212437989764621) == false)
        local function fails(fn)
            assert(pcall(fn) == false)
        end
        fails(function() vise.vehicle_addons.has(nil) end)
        fails(function() vise.vehicle_addons.has(true) end)
        fails(function() vise.vehicle_addons.has({}) end)
        fails(function() vise.vehicle_addons.list = nil end)
        fails(function() vise.vehicle_addons.extra = 1 end)
        vise.log("addons_unwatched_ok")
    )lua") == VISE_OK);
    CHECK(bare.core.dispatch(0.016) == VISE_OK);
    CHECK(bare.logs.reload_failures == 0u && bare.logs.tick_failures == 0u);
    CHECK(bare.logs.last_info() == "addons_unwatched_ok");
    bare.plugin.stop();

    TempDir watched_missing("addon-watch-missing");
    CHECK(!watched_missing.path.empty());
    const auto missing_scripts = watched_missing.path / "scripts";
    CHECK(write_text_file(missing_scripts / "probe.luau", R"lua(
        assert(#vise.vehicle_addons.list() == 0)
        assert(vise.vehicle_addons.has("ckw") == false)
        assert(vise.vehicle_addons.has("001284af4acb2e0d") == false)
        assert(vise.vehicle_addons.has(5212437989764621) == false)
        vise.log("addons_missing_ok")
    )lua"));
    Host missing_host;
    CHECK(missing_host.start());
    CHECK(missing_host.watch(missing_scripts) == VISE_OK);
    CHECK(missing_host.core.dispatch(0.0) == VISE_OK);
    CHECK(missing_host.core.dispatch(0.25) == VISE_OK);
    CHECK(missing_host.logs.reload_failures == 0u && missing_host.logs.tick_failures == 0u);
    CHECK(missing_host.logs.last_info() == "addons_missing_ok");
    missing_host.plugin.stop();

    TempDir watched_forge("addon-watch-forge");
    CHECK(!watched_forge.path.empty());
    const auto forge_scripts = watched_forge.path / "scripts";
    const auto forge_stream = watched_forge.path / "data" / "stream";
    std::string forge_catalog = creek;
    forge_catalog += "not a record\n";
    forge_catalog += "CKW\t" + std::string(kCreekHex) + "\tNope\n";
    forge_catalog += std::string(65u, 'd') + "\t" + std::string(kCreekHex) + "\tToo\n";
    forge_catalog += kestrel;
    forge_catalog += creek;
    CHECK(write_text_file(forge_stream / "VehicleForge" / "addons.tsv", forge_catalog));
    CHECK(write_text_file(forge_stream / "VehicleSDKStudio" / "addons.tsv",
                          addon_record("legacy_only", "Legacy")));
    CHECK(write_text_file(watched_forge.path / "vise-vfs.ini", "[vfs]\nstream_dir = data/stream\n"));
    const auto forge_rows = vise::luau::list_vehicle_addons(forge_stream);
    CHECK(forge_rows.size() == 2u);
    CHECK(forge_rows[0].id == "ckw" && forge_rows[1].id == "forge_kestrel");
    const std::string forge_source =
        "local list = vise.vehicle_addons.list()\n"
        "assert(#list == 2)\n"
        "local function row(item, id, name, hash)\n"
        "    assert(item.id == id)\n"
        "    assert(item.name == name)\n"
        "    assert(item.model == id)\n"
        "    assert(item.hash == hash)\n"
        "    assert(item.maker == \"\")\n"
        "    assert(item.category == \"\")\n"
        "    assert(string.find(item.path, \"VehicleForge/addons.tsv\", 1, true) ~= nil)\n"
        "end\n"
        "row(list[1], \"ckw\", \"Creek\", \"" + std::string(kCreekHex) + "\")\n"
        "row(list[2], \"forge_kestrel\", \"Kestrel\", \"" + std::string(kKestrelHex) + "\")\n"
        "assert(vise.vehicle_addons.has(\"ckw\") == true)\n"
        "assert(vise.vehicle_addons.has(\"CKW\") == true)\n"
        "assert(vise.vehicle_addons.has(\"  Creek  \") == true)\n"
        "assert(vise.vehicle_addons.has(\"FORGE_KESTREL\") == true)\n"
        "assert(vise.vehicle_addons.has(\"kestrel\") == true)\n"
        "assert(vise.vehicle_addons.has(\"legacy_only\") == false)\n"
        "assert(vise.vehicle_addons.has(\"" + std::string(kCreekHex) + "\") == true)\n"
        "assert(vise.vehicle_addons.has(\"0x" + std::string(kCreekHex) + "\") == true)\n"
        "assert(vise.vehicle_addons.has(\"0X" + std::string(kKestrelHex) + "\") == true)\n"
        "assert(vise.vehicle_addons.has(" + std::to_string(kCreekHash) + ") == true)\n"
        "assert(vise.vehicle_addons.has(\"" + std::to_string(kCreekHash) + "\") == false)\n"
        "assert(vise.vehicle_addons.has(\"missing\") == false)\n"
        "assert(vise.vehicle_addons.has(\"\") == false)\n"
        "assert(vise.vehicle_addons.has(-1) == false)\n"
        "assert(vise.vehicle_addons.has(1.5) == false)\n"
        "assert(vise.vehicle_addons.has(0/0) == false)\n"
        "assert(vise.vehicle_addons.has(1/0) == false)\n"
        "assert(vise.vehicle_addons.has(9007199254740994) == false)\n"
        "assert(vise.vehicle_addons.has(string.rep(\"a\", 129)) == false)\n"
        "assert(vise.vehicle_addons.has(string.char(1)) == false)\n"
        "local function fails(fn)\n"
        "    assert(pcall(fn) == false)\n"
        "end\n"
        "fails(function() vise.vehicle_addons.has(nil) end)\n"
        "fails(function() vise.vehicle_addons.has({}) end)\n"
        "vise.log(\"addons_forge_ok\")\n";
    CHECK(write_text_file(forge_scripts / "probe.luau", forge_source));
    Host forge_host;
    CHECK(forge_host.start());
    CHECK(forge_host.watch(forge_scripts) == VISE_OK);
    CHECK(forge_host.core.dispatch(0.0) == VISE_OK);
    CHECK(forge_host.core.dispatch(0.25) == VISE_OK);
    CHECK(forge_host.logs.reload_failures == 0u && forge_host.logs.tick_failures == 0u);
    CHECK(forge_host.logs.last_info() == "addons_forge_ok");
    forge_host.plugin.stop();

    TempDir watched_legacy("addon-watch-legacy");
    CHECK(!watched_legacy.path.empty());
    const auto legacy_scripts = watched_legacy.path / "scripts";
    CHECK(write_text_file(watched_legacy.path / "mods" / "stream" / "VehicleSDKStudio" / "addons.tsv",
                          kestrel));
    CHECK(write_text_file(legacy_scripts / "probe.luau", R"lua(
        local list = vise.vehicle_addons.list()
        assert(#list == 1)
        assert(list[1].id == "forge_kestrel")
        assert(list[1].name == "Kestrel")
        assert(list[1].model == "forge_kestrel")
        assert(list[1].hash == "b9b296cd940e3afe")
        assert(list[1].maker == "")
        assert(list[1].category == "")
        assert(string.find(list[1].path, "VehicleSDKStudio/addons.tsv", 1, true) ~= nil)
        assert(vise.vehicle_addons.has("forge_kestrel") == true)
        assert(vise.vehicle_addons.has("KESTREL") == true)
        assert(vise.vehicle_addons.has("0xb9b296cd940e3afe") == true)
        assert(vise.vehicle_addons.has("ckw") == false)
        vise.log("addons_legacy_ok")
    )lua"));
    Host legacy_host;
    CHECK(legacy_host.start());
    CHECK(legacy_host.watch(legacy_scripts) == VISE_OK);
    CHECK(legacy_host.core.dispatch(0.0) == VISE_OK);
    CHECK(legacy_host.core.dispatch(0.25) == VISE_OK);
    CHECK(legacy_host.logs.reload_failures == 0u && legacy_host.logs.tick_failures == 0u);
    CHECK(legacy_host.logs.last_info() == "addons_legacy_ok");
    legacy_host.plugin.stop();

    return true;
}

namespace {

// Sparse little-endian image. The same walker runs against this map and live memory.
constexpr std::uint64_t kImageBase = 0x140000000ull;
constexpr std::uint64_t kDb = 0x200000000ull;
constexpr std::uint64_t kWeaponHeader = 0x220000000ull;
constexpr std::uint64_t kAmmoHeader = 0x220000200ull;
constexpr std::uint64_t kWeaponOffsets = 0x220000400ull;
constexpr std::uint64_t kAmmoOffsets = 0x220000600ull;
constexpr std::uint64_t kEmptyCanonical = 0x240000000ull;
constexpr std::uint64_t kTruncatedAmmo = 0x235000000ull;
constexpr std::uint64_t kDbGlobal =
    kImageBase + static_cast<std::uint64_t>(vise::luau::weapon::kItemDatabaseBaseRva);
constexpr std::uint64_t kWeaponGlobal =
    kImageBase + static_cast<std::uint64_t>(vise::luau::weapon::kWeaponCatalogRva);
constexpr std::uint64_t kAmmoGlobal =
    kImageBase + static_cast<std::uint64_t>(vise::luau::weapon::kAmmoCatalogRva);
constexpr std::uint64_t kWeaponVtable =
    kImageBase + static_cast<std::uint64_t>(vise::luau::weapon::kWeaponCatalogVtableRva);
constexpr std::uint64_t kAmmoVtable =
    kImageBase + static_cast<std::uint64_t>(vise::luau::weapon::kAmmoCatalogVtableRva);

constexpr std::uint32_t kAmmoPistol = 0x743D4F54u;
constexpr std::uint32_t kAmmoRifle0 = 0x0D05319Fu;
constexpr std::uint32_t kAmmoRifle1 = 0x30240037u;
constexpr std::uint32_t kAmmoFrag = 0x2144350Eu;
constexpr std::uint32_t kAmmoNullInner = 0x03B11851u;
constexpr std::uint32_t kAmmoUnreadKind = 0x0FBFDA6Fu;
constexpr std::uint32_t kAmmoKindZero = 0x0000005Au;
constexpr std::uint32_t kPistolSlot = 0xBB3A4EE1u;
constexpr std::uint32_t kRifleSlot0 = 0xA11F0000u;
constexpr std::uint32_t kRifleSlot1 = 0xA11F0001u;
constexpr std::uint32_t kKnifeSlot = 0x2267EC88u;
constexpr std::uint32_t kBinoGroup = 0xC715F939u;

static_assert(vise::luau::weapon::joaat32("WEAPON_TEST_PISTOL") == 0x14982FDFu);
static_assert(vise::luau::weapon::joaat32("WEAPON_TEST_RIFLE") == 0xD45BFE23u);
static_assert(vise::luau::weapon::joaat32("WEAPON_TEST_KNIFE") == 0xCC51D28Fu);
static_assert(vise::luau::weapon::joaat32("WEAPON_TEST_BINOCULARS") == 0xF6D80DADu);
static_assert(vise::luau::weapon::joaat32("WEAPON_TEST_WIDE") == 0xF92F1D7Fu);
static_assert(vise::luau::weapon::joaat32("weapon_test_pistol") == 0x14982FDFu);

struct WeaponSynth {
    std::map<std::uint64_t, std::uint8_t> bytes;

    void write_bytes(std::uint64_t addr, const void* data, std::size_t size)
    {
        const auto* src = static_cast<const std::uint8_t*>(data);
        for (std::size_t i = 0; i < size; ++i)
            bytes[addr + static_cast<std::uint64_t>(i)] = src[i];
    }

    void write_u8(std::uint64_t addr, std::uint8_t value) { write_bytes(addr, &value, sizeof(value)); }
    void write_u16(std::uint64_t addr, std::uint16_t value) { write_bytes(addr, &value, sizeof(value)); }
    void write_u32(std::uint64_t addr, std::uint32_t value) { write_bytes(addr, &value, sizeof(value)); }
    void write_u64(std::uint64_t addr, std::uint64_t value) { write_bytes(addr, &value, sizeof(value)); }

    void erase(std::uint64_t addr, std::size_t size)
    {
        for (std::size_t i = 0; i < size; ++i)
            bytes.erase(addr + static_cast<std::uint64_t>(i));
    }

    static bool read(void* ctx, std::uintptr_t addr, void* out, std::size_t size) noexcept
    {
        if (ctx == nullptr || out == nullptr || size == 0u)
            return false;
        const auto base = static_cast<std::uint64_t>(addr);
        if (size > (std::numeric_limits<std::uint64_t>::max)() - base)
            return false;
        const auto* self = static_cast<const WeaponSynth*>(ctx);
        auto* dst = static_cast<std::uint8_t*>(out);
        for (std::size_t i = 0; i < size; ++i) {
            const auto it = self->bytes.find(base + static_cast<std::uint64_t>(i));
            if (it == self->bytes.end())
                return false;
            dst[i] = it->second;
        }
        return true;
    }
};

bool fail_read(void*, std::uintptr_t, void*, std::size_t) noexcept
{
    return false;
}

struct SlotRow {
    std::uint32_t slot_hash = 0u;
    int ammo_index = -1;
};

struct WeaponRow {
    std::uint32_t hash = 0u;
    std::uint32_t group_hash = 0u;
    std::uint16_t slot_count = 0u;
    std::vector<SlotRow> slots;
};

struct AmmoRow {
    std::uint32_t hash = 0u;
    bool has_inner = false;
    bool write_kind = false;
    std::uint8_t kind = 0u;
};

struct CatalogImage {
    std::uint32_t weapon_capacity = 0u;
    std::uint32_t ammo_capacity = 0u;
    std::uint8_t sorted = 0u;
    std::uint8_t dirty = 0u;
    std::vector<WeaponRow> weapons;
    std::vector<AmmoRow> ammo;
};

std::uint32_t weapon_db_offset(std::uint32_t index)
{
    return 0x1000u + index * 0x400u;
}

std::uint32_t ammo_db_offset(std::uint32_t index)
{
    return 0x3000u + index * 0x100u;
}

std::uint64_t weapon_entry_addr(std::uint32_t index)
{
    return kDb + weapon_db_offset(index);
}

std::uint64_t ammo_entry_addr(std::uint32_t index)
{
    return kDb + ammo_db_offset(index);
}

std::uint64_t info_addr(std::uint32_t index)
{
    return 0x230000000ull + static_cast<std::uint64_t>(index) * 0x200ull;
}

std::uint64_t spec_addr(std::uint32_t index)
{
    return 0x231000000ull + static_cast<std::uint64_t>(index) * 0x80ull;
}

std::uint64_t slot_array_addr(std::uint32_t index)
{
    return 0x232000000ull + static_cast<std::uint64_t>(index) * 0x100ull;
}

std::uint64_t slot_addr(std::uint32_t weapon, std::uint32_t slot)
{
    return 0x233000000ull + static_cast<std::uint64_t>(weapon) * 0x400ull +
           static_cast<std::uint64_t>(slot) * 0x40ull;
}

std::uint64_t inner_addr(std::uint32_t index)
{
    return 0x234000000ull + static_cast<std::uint64_t>(index) * 0x40ull;
}

void write_weapon_header(WeaponSynth& mem, std::uint64_t header, std::uint32_t capacity,
                         std::uint32_t count, std::uint64_t offsets, std::uint8_t sorted,
                         std::uint8_t dirty)
{
    mem.write_u64(header + 0x00u, kWeaponVtable);
    mem.write_u32(header + 0x08u, vise::luau::weapon::kWeaponCatalogTypeTag);
    mem.write_u32(header + 0x10u, capacity);
    mem.write_u32(header + 0x14u, count);
    mem.write_u64(header + 0x18u, offsets);
    mem.write_u8(header + 0x20u, sorted);
    mem.write_u8(header + 0x21u, dirty);
}

void write_ammo_header(WeaponSynth& mem, std::uint32_t capacity, std::uint32_t count, std::uint64_t offsets)
{
    mem.write_u64(kAmmoHeader + 0x00u, kAmmoVtable);
    mem.write_u32(kAmmoHeader + 0x08u, vise::luau::weapon::kAmmoCatalogTypeTag);
    mem.write_u32(kAmmoHeader + 0x10u, capacity);
    mem.write_u32(kAmmoHeader + 0x14u, count);
    mem.write_u64(kAmmoHeader + 0x18u, offsets);
}

void write_catalog(WeaponSynth& mem, const CatalogImage& image)
{
    write_weapon_header(mem, kWeaponHeader, image.weapon_capacity,
                        static_cast<std::uint32_t>(image.weapons.size()), kWeaponOffsets, image.sorted,
                        image.dirty);
    write_ammo_header(mem, image.ammo_capacity, static_cast<std::uint32_t>(image.ammo.size()),
                      image.ammo.empty() ? 0ull : kAmmoOffsets);
    mem.write_u64(kDbGlobal, kDb);
    mem.write_u64(kWeaponGlobal, kWeaponHeader);
    mem.write_u64(kAmmoGlobal, kAmmoHeader);

    for (std::size_t i = 0; i < image.weapons.size(); ++i) {
        const auto index = static_cast<std::uint32_t>(i);
        const auto& weapon = image.weapons[i];
        const std::uint64_t entry = weapon_entry_addr(index);
        const std::uint64_t info = info_addr(index);
        mem.write_u32(kWeaponOffsets + static_cast<std::uint64_t>(index) * 4u, weapon_db_offset(index));
        mem.write_u32(entry + 0x20u, weapon.hash);
        mem.write_u64(entry + 0x28u, info);
        mem.write_u64(info + 0x10u, spec_addr(index));
        mem.write_u32(spec_addr(index) + 0x2Cu, weapon.group_hash);
        mem.write_u16(info + 0x118u, weapon.slot_count);
        if (weapon.slot_count == 0u) {
            mem.write_u64(info + 0x110u, 0ull);
        } else {
            mem.write_u64(info + 0x110u, slot_array_addr(index));
            for (std::size_t s = 0; s < weapon.slots.size(); ++s) {
                const auto slot_index = static_cast<std::uint32_t>(s);
                const auto& slot = weapon.slots[s];
                const std::uint64_t object = slot_addr(index, slot_index);
                mem.write_u64(slot_array_addr(index) + static_cast<std::uint64_t>(slot_index) * 8u, object);
                mem.write_u32(object + 0x20u, slot.slot_hash);
                const std::uint64_t ammo_ptr =
                    slot.ammo_index < 0 ? 0ull : ammo_entry_addr(static_cast<std::uint32_t>(slot.ammo_index));
                mem.write_u64(object + 0x28u, ammo_ptr);
            }
        }
    }

    for (std::size_t i = 0; i < image.ammo.size(); ++i) {
        const auto index = static_cast<std::uint32_t>(i);
        const auto& ammo = image.ammo[i];
        const std::uint64_t entry = ammo_entry_addr(index);
        mem.write_u32(kAmmoOffsets + static_cast<std::uint64_t>(index) * 4u, ammo_db_offset(index));
        mem.write_u32(entry + 0x20u, ammo.hash);
        if (!ammo.has_inner) {
            mem.write_u64(entry + 0x10u, 0ull);
            continue;
        }
        mem.write_u64(entry + 0x10u, inner_addr(index));
        if (ammo.write_kind)
            mem.write_u8(inner_addr(index) + 0x20u, ammo.kind);
    }
}

WeaponRow make_weapon(std::uint32_t hash, std::uint32_t group_hash, std::uint16_t slot_count,
                      std::initializer_list<SlotRow> slots)
{
    WeaponRow row;
    row.hash = hash;
    row.group_hash = group_hash;
    row.slot_count = slot_count;
    row.slots.assign(slots.begin(), slots.end());
    return row;
}

AmmoRow make_ammo(std::uint32_t hash, bool has_inner, bool write_kind, std::uint8_t kind)
{
    AmmoRow row;
    row.hash = hash;
    row.has_inner = has_inner;
    row.write_kind = write_kind;
    row.kind = kind;
    return row;
}

CatalogImage valid_image()
{
    CatalogImage image;
    image.weapon_capacity = 8u;
    image.ammo_capacity = 16u;
    image.sorted = 1u;
    image.dirty = 0u;
    image.weapons.push_back(make_weapon(vise::luau::weapon::joaat32("WEAPON_TEST_PISTOL"), 0x18D5FA97u, 1u,
                                        {SlotRow{kPistolSlot, 0}}));
    image.weapons.push_back(make_weapon(vise::luau::weapon::joaat32("WEAPON_TEST_RIFLE"), 0x39D5C192u, 2u,
                                        {SlotRow{kRifleSlot0, 1}, SlotRow{kRifleSlot1, 2}}));
    image.weapons.push_back(make_weapon(vise::luau::weapon::joaat32("WEAPON_TEST_KNIFE"), 0xD49321D4u, 1u,
                                        {SlotRow{kKnifeSlot, -1}}));
    image.weapons.push_back(make_weapon(vise::luau::weapon::joaat32("WEAPON_TEST_BINOCULARS"), kBinoGroup, 0u, {}));
    image.ammo.push_back(make_ammo(kAmmoPistol, true, true, 4u));
    image.ammo.push_back(make_ammo(kAmmoRifle0, true, true, 4u));
    image.ammo.push_back(make_ammo(kAmmoRifle1, true, true, 4u));
    image.ammo.push_back(make_ammo(kAmmoFrag, true, true, 6u));
    image.ammo.push_back(make_ammo(kAmmoNullInner, false, false, 0u));
    image.ammo.push_back(make_ammo(kAmmoUnreadKind, true, false, 0u));
    image.ammo.push_back(make_ammo(kAmmoKindZero, true, true, 0u));
    return image;
}

CatalogImage wide_image()
{
    CatalogImage image;
    image.weapon_capacity = 4u;
    image.ammo_capacity = 4u;
    image.sorted = 0u;
    image.dirty = 1u;
    WeaponRow wide;
    wide.hash = vise::luau::weapon::joaat32("WEAPON_TEST_WIDE");
    wide.group_hash = 0xA27A4F9Fu;
    wide.slot_count = 20u;
    wide.slots.resize(16u);
    for (std::uint32_t i = 0; i < 16u; ++i) {
        wide.slots[i].slot_hash = 0x51070000u + i;
        wide.slots[i].ammo_index = -1;
    }
    image.weapons.push_back(std::move(wide));
    return image;
}

vise::luau::weapon::WeaponCatalogSnapshot walk_synth(const WeaponSynth& mem)
{
    return vise::luau::weapon::walk_weapon_catalog(static_cast<std::uintptr_t>(kImageBase), &WeaponSynth::read,
                                                   const_cast<WeaponSynth*>(&mem));
}

bool group_names_match()
{
    struct Row {
        std::uint32_t hash;
        const char* name;
    };
    static constexpr Row kRows[] = {
        {0x18D5FA97u, "GROUP_PISTOL"},   {0xBE5B8969u, "GROUP_REVOLVER"},
        {0xC6E9A5C5u, "GROUP_SMG"},      {0x33431399u, "GROUP_SHOTGUN"},
        {0x39D5C192u, "GROUP_RIFLE"},    {0xB7BBD827u, "GROUP_SNIPER"},
        {0xA27A4F9Fu, "GROUP_HEAVY"},    {0x992827F7u, "GROUP_LAUNCHER"},
        {0x5C4C5883u, "GROUP_THROWN"},   {0xD49321D4u, "GROUP_MELEE"},
    };
    for (const auto& row : kRows) {
        const char* name = vise::luau::weapon::group_name(row.hash);
        CHECK(name != nullptr);
        CHECK(std::strcmp(name, row.name) == 0);
    }
    CHECK(vise::luau::weapon::group_name(kBinoGroup) == nullptr);
    CHECK(vise::luau::weapon::group_name(0x29268262u) == nullptr);
    CHECK(vise::luau::weapon::group_name(0u) == nullptr);
    return true;
}

bool check_weapon(const vise::luau::weapon::WeaponCatalogEntry& entry, std::uint32_t hash,
                  std::uint32_t group_hash, const char* group, std::uint32_t default_ammo, std::size_t slots)
{
    CHECK(entry.hash == hash);
    CHECK(entry.group_hash == group_hash);
    CHECK(entry.group_name == vise::luau::weapon::group_name(group_hash));
    if (group == nullptr) {
        CHECK(entry.group_name == nullptr);
    } else {
        CHECK(entry.group_name != nullptr);
        CHECK(std::strcmp(entry.group_name, group) == 0);
    }
    CHECK(entry.default_ammo_hash == default_ammo);
    CHECK(entry.ammo_slots.size() == slots);
    return true;
}

bool check_valid(const vise::luau::weapon::WeaponCatalogSnapshot& snap)
{
    CHECK(snap.available);
    CHECK(snap.capacity == 8u);
    CHECK(snap.count == 4u);
    CHECK(snap.sorted);
    CHECK(!snap.dirty);
    CHECK(snap.ammo_capacity == 16u);
    CHECK(snap.ammo_count == 7u);
    CHECK(snap.weapons.size() == 4u);
    CHECK(snap.ammo.size() == 7u);

    if (!check_weapon(snap.weapons[0], vise::luau::weapon::joaat32("WEAPON_TEST_PISTOL"), 0x18D5FA97u,
                      "GROUP_PISTOL", kAmmoPistol, 1u))
        return false;
    CHECK(snap.weapons[0].ammo_slots[0].slot_hash == kPistolSlot);
    CHECK(snap.weapons[0].ammo_slots[0].ammo_hash == kAmmoPistol);

    if (!check_weapon(snap.weapons[1], vise::luau::weapon::joaat32("WEAPON_TEST_RIFLE"), 0x39D5C192u, "GROUP_RIFLE",
                      kAmmoRifle0, 2u))
        return false;
    CHECK(snap.weapons[1].ammo_slots[0].slot_hash == kRifleSlot0);
    CHECK(snap.weapons[1].ammo_slots[0].ammo_hash == kAmmoRifle0);
    CHECK(snap.weapons[1].ammo_slots[1].slot_hash == kRifleSlot1);
    CHECK(snap.weapons[1].ammo_slots[1].ammo_hash == kAmmoRifle1);

    if (!check_weapon(snap.weapons[2], vise::luau::weapon::joaat32("WEAPON_TEST_KNIFE"), 0xD49321D4u, "GROUP_MELEE", 0u,
                      1u))
        return false;
    CHECK(snap.weapons[2].ammo_slots[0].slot_hash == kKnifeSlot);
    CHECK(snap.weapons[2].ammo_slots[0].ammo_hash == 0u);

    if (!check_weapon(snap.weapons[3], vise::luau::weapon::joaat32("WEAPON_TEST_BINOCULARS"), kBinoGroup, nullptr, 0u,
                      0u))
        return false;

    const std::uint32_t ammo_hashes[] = {kAmmoPistol,     kAmmoRifle0, kAmmoRifle1,    kAmmoFrag,
                                         kAmmoNullInner, kAmmoUnreadKind, kAmmoKindZero};
    const std::uint8_t ammo_kinds[] = {4u, 4u, 4u, 6u, 0u, 0u, 0u};
    const bool ammo_known[] = {true, true, true, true, false, false, true};
    for (std::size_t i = 0; i < 7u; ++i) {
        CHECK(snap.ammo[i].hash == ammo_hashes[i]);
        CHECK(snap.ammo[i].has_inner_kind == ammo_known[i]);
        CHECK(snap.ammo[i].inner_kind == ammo_kinds[i]);
    }

    const auto* pistol = vise::luau::weapon::find_weapon(snap, snap.weapons[0].hash);
    CHECK(pistol == &snap.weapons[0]);
    CHECK(vise::luau::weapon::find_weapon(snap, 1u) == nullptr);
    return true;
}

bool expect_rejected(const WeaponSynth& mem)
{
    const auto snap = walk_synth(mem);
    CHECK(!snap.available);
    CHECK(snap.count == 0u);
    CHECK(snap.capacity == 0u);
    CHECK(snap.ammo_count == 0u);
    CHECK(snap.ammo_capacity == 0u);
    CHECK(!snap.sorted);
    CHECK(!snap.dirty);
    CHECK(snap.weapons.empty());
    CHECK(snap.ammo.empty());
    CHECK(vise::luau::weapon::find_weapon(snap, 0x14982FDFu) == nullptr);
    return true;
}

bool check_wide(const vise::luau::weapon::WeaponCatalogSnapshot& snap)
{
    CHECK(snap.available);
    CHECK(snap.capacity == 4u);
    CHECK(snap.count == 1u);
    CHECK(!snap.sorted);
    CHECK(snap.dirty);
    CHECK(snap.ammo_capacity == 4u);
    CHECK(snap.ammo_count == 0u);
    CHECK(snap.ammo.empty());
    CHECK(snap.weapons.size() == 1u);
    if (!check_weapon(snap.weapons[0], vise::luau::weapon::joaat32("WEAPON_TEST_WIDE"), 0xA27A4F9Fu, "GROUP_HEAVY",
                      0u, 16u))
        return false;
    CHECK(snap.weapons[0].ammo_slots.front().slot_hash == 0x51070000u);
    CHECK(snap.weapons[0].ammo_slots.front().ammo_hash == 0u);
    CHECK(snap.weapons[0].ammo_slots.back().slot_hash == 0x5107000Fu);
    CHECK(snap.weapons[0].ammo_slots.back().ammo_hash == 0u);
    return true;
}

struct FakeWeaponBridge {
    uint32_t weapon_hash = 0u;
    uint32_t spec_hash = 0u;
    uint32_t template_hash = 0u;
    uint32_t register_calls = 0u;
    bool available = true;
    char label[256]{};
    char icon_name[256]{};
    char template_icon_name[256]{};
    uint64_t icon_key = 0u;
    uint64_t template_icon_key = 0u;

    static void copy_text(char* out, size_t cap, const char* text) noexcept
    {
        if (!out || cap == 0u)
            return;
        out[0] = '\0';
        if (!text)
            return;
        size_t i = 0u;
        for (; i + 1u < cap && text[i] != '\0'; ++i)
            out[i] = text[i];
        out[i] = '\0';
    }

    static vise_status_t VISE_CALL register_weapon(void* ctx,
                                                   const vise_weapon_register_v1* request,
                                                   vise_weapon_info_v1* out) noexcept
    {
        auto& self = *static_cast<FakeWeaponBridge*>(ctx);
        if (!request || !out)
            return VISE_ERR_INVALID_ARG;
        ++self.register_calls;
        self.weapon_hash = request->weapon_hash;
        self.spec_hash = request->spec_hash;
        self.template_hash = request->template_hash;
        self.icon_key = request->icon_key;
        self.template_icon_key = request->template_icon_key;
        copy_text(self.label, sizeof(self.label), request->label);
        copy_text(self.icon_name, sizeof(self.icon_name), request->icon_name);
        copy_text(self.template_icon_name, sizeof(self.template_icon_name),
                  request->template_icon_name);
        out->weapon_hash = request->weapon_hash;
        out->spec_hash = request->spec_hash;
        out->template_weapon_hash = 0x28950C71u;
        out->template_spec_hash = 0xED6E6008u;
        out->label_text = 0x1234u;
        out->icon_key = request->icon_key != 0u ? request->icon_key : 0x0123456789ABCDEFull;
        out->template_icon_key = request->template_icon_key != 0u ? request->template_icon_key
                                                                   : 0x35033DB14F5A016Eull;
        out->icon_swapped = 3u;
        out->droppable = 1u;
        out->label = request->label;
        out->icon_name = request->icon_name;
        return VISE_OK;
    }

    static int32_t VISE_CALL is_registered(void* ctx, uint32_t key) noexcept
    {
        const auto& self = *static_cast<FakeWeaponBridge*>(ctx);
        return key != 0u && (key == self.weapon_hash || key == self.spec_hash) ? 1 : 0;
    }

    static uint32_t VISE_CALL registered_count(void* ctx) noexcept
    {
        return static_cast<FakeWeaponBridge*>(ctx)->register_calls != 0u ? 1u : 0u;
    }

    static vise_status_t VISE_CALL list_registered(void* ctx, vise_weapon_info_v1* out,
                                                   uint32_t cap, uint32_t* out_count) noexcept
    {
        const auto& self = *static_cast<FakeWeaponBridge*>(ctx);
        if (!out_count)
            return VISE_ERR_INVALID_ARG;
        if (cap == 0u || !out || self.register_calls == 0u) {
            *out_count = 0u;
            return VISE_OK;
        }
        if (out[0].size < sizeof(vise_weapon_info_v1))
            return VISE_ERR_ABI_MISMATCH;
        out[0].weapon_hash = self.weapon_hash;
        out[0].spec_hash = self.spec_hash;
        out[0].template_weapon_hash = 0x28950C71u;
        out[0].template_spec_hash = 0xED6E6008u;
        out[0].label_text = 0x1234u;
        out[0].icon_key = self.icon_key;
        out[0].template_icon_key = self.template_icon_key;
        out[0].icon_swapped = 3u;
        out[0].droppable = 1u;
        out[0].label = self.label[0] != '\0' ? self.label : nullptr;
        out[0].icon_name = self.icon_name[0] != '\0' ? self.icon_name : nullptr;
        *out_count = 1u;
        return VISE_OK;
    }

    static int32_t VISE_CALL is_available(void* ctx) noexcept
    {
        return static_cast<FakeWeaponBridge*>(ctx)->available ? 1 : 0;
    }
};

const char kWeaponRegisterBridgeScript[] = R"lua(
local ok, info = vise.weapon.register({
    name = "WEAPON_VISE_KATANA",
    spec = "WEAPONSPEC_VISE_KATANA_DEFAULT",
    template = "WEAPONSPEC_MELEE_MACHETE_DEFAULT",
    label = "Katana",
    icon = "weaponspec_vise_katana_default",
})
assert(ok == true)
assert(info.weapon_hash == vise.joaat("WEAPON_VISE_KATANA"))
assert(info.spec_hash == vise.joaat("WEAPONSPEC_VISE_KATANA_DEFAULT"))
assert(info.item_hash == info.spec_hash)
assert(info.template_weapon_hash == 0x28950C71)
assert(info.template_spec_hash == 0xED6E6008)
assert(info.label == "Katana")
assert(info.label_text == 0x1234)
assert(info.icon == "weaponspec_vise_katana_default")
assert(info.icon_key == "0x0123456789ABCDEF")
assert(info.template_icon_key == "0x35033DB14F5A016E")
assert(info.icon_swapped == 3)
assert(info.droppable == true)
assert(vise.weapon.can_register() == true)
assert(vise.weapon.is_registered("WEAPON_VISE_KATANA") == true)
assert(vise.weapon.is_registered("WEAPONSPEC_VISE_KATANA_DEFAULT") == true)
assert(vise.weapon.is_registered("NOPE") == false)
assert(vise.weapon.registered_count() == 1)
local rows = vise.weapon.list_registered()
assert(#rows == 1)
assert(rows[1].weapon_hash == info.weapon_hash and rows[1].label == "Katana")
local bad, why = vise.weapon.register({ name = "", template = "WEAPON_TEST_PISTOL" })
assert(bad == false and type(why) == "string")
bad, why = vise.weapon.register({ name = "X", template = "Y", droppable = false })
assert(bad == false and why == "droppable=false is not supported; weapons drop natively")
bad, why = vise.weapon.register({ name = "X", template = 1.5 })
assert(bad == false and why == "invalid template")
vise.log("weapon_register_bridge_ok")
)lua";

const char kOfflineWeaponScript[] = R"lua(
assert(type(vise.weapon) == "table")
assert(type(vise.weapon.is_available) == "function")
assert(type(vise.weapon.catalog) == "function")
assert(type(vise.weapon.find) == "function")
assert(type(vise.weapon.ammo_catalog) == "function")
assert(type(vise.weapon.default_ammo) == "function")
local function fails(fn)
    assert(pcall(fn) == false)
end
fails(function() vise.weapon.extra = 1 end)
fails(function() vise.weapon.is_available = nil end)
fails(function() vise.weapon = {} end)
fails(function() vise.weapon.find(nil) end)
fails(function() vise.weapon.find(true) end)
fails(function() vise.weapon.find({}) end)
fails(function() vise.weapon.find() end)
fails(function() vise.weapon.default_ammo(nil) end)
fails(function() vise.weapon.default_ammo(true) end)
fails(function() vise.weapon.default_ammo({}) end)
assert(vise.weapon.is_available() == false)
local cat = vise.weapon.catalog()
assert(type(cat) == "table")
assert(cat.available == false)
assert(cat.count == 0)
assert(cat.capacity == 0)
assert(type(cat.weapons) == "table")
assert(#cat.weapons == 0)
assert(cat.weapons[1] == nil)
assert(vise.weapon.find(0x14982FDF) == nil)
assert(vise.weapon.find("WEAPON_TEST_PISTOL") == nil)
assert(vise.weapon.find("weapon_test_pistol") == nil)
assert(vise.weapon.find(1.5) == nil)
assert(vise.weapon.find(-1) == nil)
assert(vise.weapon.find(0/0) == nil)
assert(vise.weapon.find(4294967296) == nil)
local ammo = vise.weapon.ammo_catalog()
assert(ammo.available == false)
assert(ammo.count == 0)
assert(ammo.capacity == 0)
assert(type(ammo.ammo) == "table")
assert(#ammo.ammo == 0)
assert(vise.weapon.default_ammo("WEAPON_TEST_PISTOL") == nil)
assert(vise.weapon.default_ammo(0x14982FDF) == nil)
assert(vise.weapon.default_ammo(1.5) == nil)
assert(type(vise.weapon.can_register) == "function")
assert(type(vise.weapon.register) == "function")
assert(type(vise.weapon.is_registered) == "function")
assert(type(vise.weapon.registered_count) == "function")
assert(type(vise.weapon.list_registered) == "function")
assert(vise.weapon.can_register() == false)
local ok_register, reason = vise.weapon.register({
    name = "WEAPON_TEST_OFFLINE",
    template = "WEAPON_TEST_PISTOL",
})
assert(ok_register == false and reason == "weapon registration unavailable")
assert(vise.weapon.is_registered("WEAPON_TEST_OFFLINE") == false)
assert(vise.weapon.registered_count() == 0)
assert(#vise.weapon.list_registered() == 0)
local bad_call, bad_reason = vise.weapon.register()
assert(bad_call == false and type(bad_reason) == "string")
bad_call, bad_reason = vise.weapon.register(1)
assert(bad_call == false and type(bad_reason) == "string")
vise.log("weapon_catalog_offline_ok")
)lua";

const char kOnlineWeaponScript[] = R"lua(
assert(vise.weapon.is_available() == true)
local cat = vise.weapon.catalog()
assert(cat.available == true)
assert(cat.count == 4)
assert(cat.capacity == 8)
assert(#cat.weapons == 4)
local pistol_hash = vise.joaat("WEAPON_TEST_PISTOL")
local rifle_hash = vise.joaat("WEAPON_TEST_RIFLE")
local knife_hash = vise.joaat("WEAPON_TEST_KNIFE")
local bino_hash = vise.joaat("WEAPON_TEST_BINOCULARS")
local pistol = cat.weapons[1]
assert(pistol.hash == pistol_hash)
assert(pistol.group_hash == 0x18D5FA97)
assert(pistol.group == "GROUP_PISTOL")
assert(pistol.default_ammo == 0x743D4F54)
assert(#pistol.ammo_slots == 1)
assert(pistol.ammo_slots[1].slot_hash == 0xBB3A4EE1)
assert(pistol.ammo_slots[1].ammo_hash == 0x743D4F54)
local rifle = cat.weapons[2]
assert(rifle.hash == rifle_hash)
assert(rifle.group_hash == 0x39D5C192)
assert(rifle.group == "GROUP_RIFLE")
assert(rifle.default_ammo == 0x0D05319F)
assert(#rifle.ammo_slots == 2)
assert(rifle.ammo_slots[1].slot_hash == 0xA11F0000)
assert(rifle.ammo_slots[1].ammo_hash == 0x0D05319F)
assert(rifle.ammo_slots[2].slot_hash == 0xA11F0001)
assert(rifle.ammo_slots[2].ammo_hash == 0x30240037)
local knife = cat.weapons[3]
assert(knife.hash == knife_hash)
assert(knife.group == "GROUP_MELEE")
assert(knife.group_hash == 0xD49321D4)
assert(knife.default_ammo == 0)
assert(#knife.ammo_slots == 1)
assert(knife.ammo_slots[1].slot_hash == 0x2267EC88)
assert(knife.ammo_slots[1].ammo_hash == 0)
local bino = cat.weapons[4]
assert(bino.hash == bino_hash)
assert(bino.group == nil)
assert(bino.group_hash == 0xC715F939)
assert(bino.default_ammo == 0)
assert(#bino.ammo_slots == 0)
local by_hash = vise.weapon.find(pistol_hash)
assert(by_hash ~= nil)
assert(by_hash.hash == pistol_hash)
assert(by_hash.group == "GROUP_PISTOL")
assert(by_hash.default_ammo == 0x743D4F54)
assert(vise.weapon.find("WEAPON_TEST_PISTOL").hash == pistol_hash)
assert(vise.weapon.find("weapon_test_pistol").hash == pistol_hash)
assert(vise.weapon.find("WeApOn_TeSt_PiStOl").hash == pistol_hash)
assert(vise.weapon.find(" WEAPON_TEST_PISTOL") == nil)
assert(vise.weapon.find("WEAPON_DOES_NOT_EXIST") == nil)
assert(vise.weapon.find(1) == nil)
assert(vise.weapon.find(1.5) == nil)
assert(vise.weapon.find(-1) == nil)
assert(vise.weapon.find(0/0) == nil)
assert(vise.weapon.find(1/0) == nil)
assert(vise.weapon.find(4294967295) == nil)
assert(vise.weapon.find(4294967296) == nil)
assert(vise.weapon.find("") == nil)
assert(vise.weapon.default_ammo("WEAPON_TEST_PISTOL") == 0x743D4F54)
assert(vise.weapon.default_ammo(pistol_hash) == 0x743D4F54)
assert(vise.weapon.default_ammo("weapon_test_rifle") == 0x0D05319F)
assert(vise.weapon.default_ammo(rifle_hash) == 0x0D05319F)
assert(vise.weapon.default_ammo("WEAPON_TEST_KNIFE") == nil)
assert(vise.weapon.default_ammo(knife_hash) == nil)
assert(vise.weapon.default_ammo("WEAPON_TEST_BINOCULARS") == nil)
assert(vise.weapon.default_ammo("NOPE") == nil)
assert(vise.weapon.default_ammo(1.5) == nil)
assert(vise.weapon.default_ammo(-1) == nil)
assert(vise.weapon.default_ammo(4294967296) == nil)
local ammo = vise.weapon.ammo_catalog()
assert(ammo.available == true)
assert(ammo.count == 7)
assert(ammo.capacity == 16)
assert(ammo.capacity ~= cat.capacity)
assert(#ammo.ammo == 7)
assert(ammo.ammo[1].hash == 0x743D4F54 and ammo.ammo[1].kind == 4)
assert(ammo.ammo[2].hash == 0x0D05319F and ammo.ammo[2].kind == 4)
assert(ammo.ammo[3].hash == 0x30240037 and ammo.ammo[3].kind == 4)
assert(ammo.ammo[4].hash == 0x2144350E and ammo.ammo[4].kind == 6)
assert(ammo.ammo[5].hash == 0x03B11851 and ammo.ammo[5].kind == nil)
assert(ammo.ammo[6].hash == 0x0FBFDA6F and ammo.ammo[6].kind == nil)
assert(ammo.ammo[7].hash == 0x5A and ammo.ammo[7].kind == 0)
local function fails(fn)
    assert(pcall(fn) == false)
end
fails(function() vise.weapon.extra = 1 end)
fails(function() vise.weapon = {} end)
fails(function() vise.weapon.find(nil) end)
fails(function() vise.weapon.find(true) end)
fails(function() vise.weapon.find({}) end)
fails(function() vise.weapon.default_ammo(nil) end)
vise.log("weapon_catalog_ok")
)lua";

bool run_logged(Host& host, std::string_view source, std::string_view marker)
{
    CHECK(host.queue(source) == VISE_OK);
    CHECK(host.core.dispatch(0.016) == VISE_OK);
    CHECK(host.logs.reload_failures == 0u);
    CHECK(host.logs.tick_failures == 0u);
    CHECK(host.logs.last_info() == marker);
    return true;
}

bool weapon_catalog_tests()
{
    if (!group_names_match())
        return false;

    vise::luau::weapon::set_weapon_catalog_override(0u, nullptr, nullptr);
    CHECK(!vise::luau::weapon::current_weapon_catalog(0u).available);
    CHECK(!vise::luau::weapon::walk_weapon_catalog(static_cast<std::uintptr_t>(kImageBase), nullptr, nullptr)
               .available);
    CHECK(!vise::luau::weapon::walk_weapon_catalog(0u, &WeaponSynth::read, nullptr).available);
    CHECK(!vise::luau::weapon::walk_weapon_catalog(static_cast<std::uintptr_t>(kImageBase), &fail_read, nullptr)
               .available);

    const CatalogImage image = valid_image();
    WeaponSynth valid;
    write_catalog(valid, image);
    const auto snap = walk_synth(valid);
    if (!check_valid(snap))
        return false;

    WeaponSynth at_weapon_cap = valid;
    at_weapon_cap.write_u32(kWeaponHeader + 0x10u, 4096u);
    const auto capped = walk_synth(at_weapon_cap);
    CHECK(capped.available);
    CHECK(capped.capacity == 4096u);
    CHECK(capped.count == 4u);
    CHECK(capped.weapons.size() == 4u);

    WeaponSynth at_ammo_cap = valid;
    at_ammo_cap.write_u32(kAmmoHeader + 0x10u, 512u);
    const auto ammo_capped = walk_synth(at_ammo_cap);
    CHECK(ammo_capped.available);
    CHECK(ammo_capped.ammo_capacity == 512u);
    CHECK(ammo_capped.ammo_count == 7u);

    // Capacity drops below a still-readable count. A missing compare would return the rows.
    WeaponSynth weapon_count_over = valid;
    weapon_count_over.write_u32(kWeaponHeader + 0x10u, 3u);
    if (!expect_rejected(weapon_count_over))
        return false;
    WeaponSynth weapon_cap_over = valid;
    weapon_cap_over.write_u32(kWeaponHeader + 0x10u, 4097u);
    if (!expect_rejected(weapon_cap_over))
        return false;
    WeaponSynth ammo_count_over = valid;
    ammo_count_over.write_u32(kAmmoHeader + 0x10u, 2u);
    if (!expect_rejected(ammo_count_over))
        return false;
    WeaponSynth ammo_cap_over = valid;
    ammo_cap_over.write_u32(kAmmoHeader + 0x10u, 513u);
    if (!expect_rejected(ammo_cap_over))
        return false;

    WeaponSynth db_zero = valid;
    db_zero.write_u64(kDbGlobal, 0ull);
    if (!expect_rejected(db_zero))
        return false;
    WeaponSynth db_low = valid;
    db_low.write_u64(kDbGlobal, 0x20ull);
    if (!expect_rejected(db_low))
        return false;
    WeaponSynth db_missing = valid;
    db_missing.erase(kDbGlobal, 8u);
    if (!expect_rejected(db_missing))
        return false;

    WeaponSynth weapon_null = valid;
    weapon_null.write_u64(kWeaponGlobal, 0ull);
    if (!expect_rejected(weapon_null))
        return false;
    WeaponSynth weapon_low = valid;
    weapon_low.write_u64(kWeaponGlobal, 0x20ull);
    if (!expect_rejected(weapon_low))
        return false;
    WeaponSynth ammo_null = valid;
    ammo_null.write_u64(kAmmoGlobal, 0ull);
    if (!expect_rejected(ammo_null))
        return false;

    WeaponSynth bad_vtable = valid;
    bad_vtable.write_u64(kWeaponHeader, kWeaponVtable + 0x10u);
    if (!expect_rejected(bad_vtable))
        return false;
    WeaponSynth bad_tag = valid;
    bad_tag.write_u32(kWeaponHeader + 0x08u, vise::luau::weapon::kWeaponCatalogTypeTag ^ 1u);
    if (!expect_rejected(bad_tag))
        return false;
    WeaponSynth bad_ammo_tag = valid;
    bad_ammo_tag.write_u32(kAmmoHeader + 0x08u, vise::luau::weapon::kAmmoCatalogTypeTag ^ 1u);
    if (!expect_rejected(bad_ammo_tag))
        return false;

    // Shifted header still holds every field. Alignment is the only reason to reject it.
    WeaponSynth unaligned_header = valid;
    write_weapon_header(unaligned_header, kWeaponHeader + 1u, 8u, 4u, kWeaponOffsets, 1u, 0u);
    unaligned_header.write_u64(kWeaponGlobal, kWeaponHeader + 1u);
    if (!expect_rejected(unaligned_header))
        return false;

    WeaponSynth unaligned_offsets = valid;
    for (std::uint32_t i = 0; i < 4u; ++i)
        unaligned_offsets.write_u32(0x220000401ull + static_cast<std::uint64_t>(i) * 4u, weapon_db_offset(i));
    unaligned_offsets.write_u64(kWeaponHeader + 0x18u, 0x220000401ull);
    if (!expect_rejected(unaligned_offsets))
        return false;

    WeaponSynth short_offsets = valid;
    short_offsets.erase(kWeaponOffsets + 12u, 4u);
    if (!expect_rejected(short_offsets))
        return false;
    WeaponSynth extra_count = valid;
    extra_count.write_u32(kWeaponHeader + 0x14u, 5u);
    if (!expect_rejected(extra_count))
        return false;

    WeaponSynth empty_info = valid;
    empty_info.write_u64(weapon_entry_addr(0u) + 0x28u, kEmptyCanonical);
    if (!expect_rejected(empty_info))
        return false;
    WeaponSynth shifted_info = valid;
    const std::uint64_t shifted = info_addr(0u) + 1u;
    shifted_info.write_u64(weapon_entry_addr(0u) + 0x28u, shifted);
    shifted_info.write_u64(shifted + 0x10u, spec_addr(0u));
    shifted_info.write_u64(shifted + 0x110u, slot_array_addr(0u));
    shifted_info.write_u16(shifted + 0x118u, 1u);
    if (!expect_rejected(shifted_info))
        return false;
    WeaponSynth missing_group = valid;
    missing_group.erase(spec_addr(0u) + 0x2Cu, 4u);
    if (!expect_rejected(missing_group))
        return false;

    WeaponSynth null_slot = valid;
    null_slot.write_u64(slot_array_addr(0u), 0ull);
    if (!expect_rejected(null_slot))
        return false;
    WeaponSynth short_slots = valid;
    short_slots.erase(slot_array_addr(1u) + 8u, 8u);
    if (!expect_rejected(short_slots))
        return false;
    WeaponSynth bad_ammo_ptr = valid;
    bad_ammo_ptr.write_u64(slot_addr(0u, 0u) + 0x28u, 0x21ull);
    if (!expect_rejected(bad_ammo_ptr))
        return false;
    WeaponSynth truncated_ammo = valid;
    truncated_ammo.write_u64(slot_addr(0u, 0u) + 0x28u, kTruncatedAmmo);
    if (!expect_rejected(truncated_ammo))
        return false;

    // A bad ammo inner is optional. The catalog stays up and that row has no kind.
    WeaponSynth odd_inner = valid;
    odd_inner.write_u64(ammo_entry_addr(5u) + 0x10u, 0x8ull);
    const auto odd = walk_synth(odd_inner);
    CHECK(odd.available);
    CHECK(odd.ammo.size() == 7u);
    CHECK(!odd.ammo[5].has_inner_kind);
    CHECK(odd.ammo[5].inner_kind == 0u);
    CHECK(odd.weapons.size() == 4u);

    WeaponSynth wide_mem;
    write_catalog(wide_mem, wide_image());
    const auto wide_snap = walk_synth(wide_mem);
    if (!check_wide(wide_snap))
        return false;
    WeaponSynth wide_short = wide_mem;
    wide_short.erase(slot_array_addr(0u) + 15u * 8u, 8u);
    if (!expect_rejected(wide_short))
        return false;

    struct ExeOverrideGuard {
        ~ExeOverrideGuard() { vise::luau::weapon::set_weapon_catalog_override(0u, nullptr, nullptr); }
    } exe_guard;
    (void)exe_guard;
    vise::luau::weapon::set_weapon_catalog_override(static_cast<std::uintptr_t>(kImageBase), &WeaponSynth::read,
                                                    &valid);
    const auto hooked = vise::luau::weapon::current_weapon_catalog(0u);
    if (!check_valid(hooked))
        return false;
    const auto hooked_over_live = vise::luau::weapon::current_weapon_catalog(0x1u);
    CHECK(hooked_over_live.available);
    CHECK(hooked_over_live.count == 4u);
    vise::luau::weapon::set_weapon_catalog_override(static_cast<std::uintptr_t>(kImageBase), nullptr, &valid);
    CHECK(!vise::luau::weapon::current_weapon_catalog(0u).available);
    vise::luau::weapon::set_weapon_catalog_override(0u, &WeaponSynth::read, &valid);
    CHECK(!vise::luau::weapon::current_weapon_catalog(0u).available);

    {
        Host offline;
        CHECK(offline.start());
        if (!run_logged(offline, kOfflineWeaponScript, "weapon_catalog_offline_ok"))
            return false;
        offline.plugin.stop();
    }

    Host live;
    CHECK(live.start());
    {
        using SetWeaponBridge = vise_status_t (VISE_CALL*)(const vise_weapon_api_v1*);
        const auto set_bridge = live.module.symbol<SetWeaponBridge>("vise_luau_set_weapon_bridge");
        CHECK(set_bridge != nullptr);
        FakeWeaponBridge fake{};
        vise_weapon_api_v1 api{};
        api.size = static_cast<uint32_t>(sizeof(api));
        api.version = VISE_WEAPON_API_VERSION;
        api.ctx = &fake;
        api.register_weapon = &FakeWeaponBridge::register_weapon;
        api.is_registered = &FakeWeaponBridge::is_registered;
        api.registered_count = &FakeWeaponBridge::registered_count;
        api.list_registered = &FakeWeaponBridge::list_registered;
        api.is_available = &FakeWeaponBridge::is_available;
        CHECK(set_bridge(&api) == VISE_OK);
        if (!run_logged(live, kWeaponRegisterBridgeScript, "weapon_register_bridge_ok"))
            return false;
        CHECK(fake.register_calls == 1u);
        CHECK(fake.weapon_hash == vise::luau::weapon::joaat32("WEAPON_VISE_KATANA"));
        CHECK(fake.spec_hash == vise::luau::weapon::joaat32("WEAPONSPEC_VISE_KATANA_DEFAULT"));
        CHECK(fake.template_hash == vise::luau::weapon::joaat32("WEAPONSPEC_MELEE_MACHETE_DEFAULT"));
        CHECK(std::strcmp(fake.label, "Katana") == 0);
        CHECK(std::strcmp(fake.icon_name, "weaponspec_vise_katana_default") == 0);
        CHECK(std::strcmp(fake.template_icon_name, "WEAPONSPEC_MELEE_MACHETE_DEFAULT") == 0);
        CHECK(set_bridge(nullptr) == VISE_OK);
    }
    using SetWeaponCatalog = void (VISE_CALL*)(std::uintptr_t, vise::luau::weapon::ReadMemFn, void*);
    const auto set_catalog = live.module.symbol<SetWeaponCatalog>("vise_luau_set_test_weapon_catalog");
    CHECK(set_catalog != nullptr);
    struct DllOverrideGuard {
        SetWeaponCatalog set = nullptr;
        ~DllOverrideGuard()
        {
            if (set != nullptr)
                set(0u, nullptr, nullptr);
        }
    } dll_guard;
    dll_guard.set = set_catalog;
    set_catalog(static_cast<std::uintptr_t>(kImageBase), &WeaponSynth::read, &valid);
    if (!run_logged(live, kOnlineWeaponScript, "weapon_catalog_ok"))
        return false;
    live.plugin.stop();
    return true;
}

} // namespace

int main(int argc, char** argv)
{
    const std::string_view scenario = argc == 2 ? argv[1] : "";
    if (scenario == "story")
        return story_tests() ? 0 : 1;
    if (scenario == "unit")
        return (unit_storage_and_input() && package_watch_fast_poll_tests() &&
                package_watch_asset_subsystem_unit_tests())
                   ? 0
                   : 1;
    if (scenario == "events")
        return (events_pubsub_and_hot_reload() && native_to_luau_event_channel()) ? 0 : 1;
    if (scenario == "storage")
        return storage_persistence_and_isolation() ? 0 : 1;
    if (scenario == "input")
        return input_offline_and_invalid_keys() ? 0 : 1;
    if (scenario == "linux_evdev_input")
        return linux_evdev_input_tests() ? 0 : 1;
    if (scenario == "diagnostics")
        return (runtime_diagnostics_and_telemetry() && dev_bridge_tests()) ? 0 : 1;
    if (scenario == "dev_bridge")
        return dev_bridge_tests() ? 0 : 1;
    if (scenario == "showcases")
        return showcases_smoke() ? 0 : 1;
    if (scenario == "timers_hashes")
        return timers_and_hashes() ? 0 : 1;
    if (scenario == "gameui_choices")
        return gameui_choices() ? 0 : 1;
    if (scenario == "gameui_demo")
        return gameui_demo() ? 0 : 1;
    if (scenario == "gameui_ownership")
        return gameui_ownership() ? 0 : 1;
    if (scenario == "gameui_pages")
        return gameui_pages() ? 0 : 1;
    if (scenario == "gameui_cleanup")
        return gameui_partial_bridge() && gameui_cleanup() && gameui_radio_owners() &&
                       gameui_script_resource_release()
                   ? 0
                   : 1;
    if (scenario == "settings_callbacks")
        return settings_callbacks() ? 0 : 1;
    if (scenario == "module_reload")
        return module_reload() ? 0 : 1;
    if (scenario == "require_and_config")
        return require_and_config_limits() ? 0 : 1;
    if (scenario == "menu_owners")
        return menu_owner_tests() ? 0 : 1;
    if (scenario == "menu_bridge_and_libs")
        return menu_bridge_and_libs_tests() ? 0 : 1;
    if (scenario == "list_menu_helpers")
        return list_menu_helpers_tests() ? 0 : 1;
    if (scenario == "packages")
        return packages_tests() ? 0 : 1;
    if (scenario == "directory_watch")
        return directory_watch_unit_tests() ? 0 : 1;
    if (scenario == "unload")
        return unload_handlers_tests() ? 0 : 1;
    if (scenario == "audio_opus")
        return audio_opus_tests() ? 0 : 1;
    if (scenario == "audio_spatial")
        return audio_spatial_tests() ? 0 : 1;
    if (scenario == "audio_engine")
        return audio_engine_tests() ? 0 : 1;
    if (scenario == "game_ui_map_points")
        return game_ui_map_points_tests() ? 0 : 1;
    if (scenario == "game_ui_labels")
        return game_ui_labels_tests() ? 0 : 1;
    if (scenario == "error_messages")
        return error_messages_tests() ? 0 : 1;
    if (scenario == "phone_canvas")
        return phone_canvas_tests() ? 0 : 1;
    if (scenario == "phone_contacts")
        return phone_contacts_tests() ? 0 : 1;
    if (scenario == "phone_home_apps")
        return phone_home_apps_tests() && phone_lifecycle_and_overlay_tests() ? 0 : 1;
    if (scenario == "phone_call_screen")
        return phone_call_screen_tests() ? 0 : 1;
    if (scenario == "ui_kit")
        return ui_kit_tests() ? 0 : 1;
    if (scenario == "gameui_atlas")
        return gameui_atlas_tests() ? 0 : 1;
    if (scenario == "game_ui_map")
        return game_ui_map_tests() ? 0 : 1;
    if (scenario == "modder_dx")
        return modder_dx_tests() ? 0 : 1;
    if (scenario == "script_basics")
        return script_basics_tests() ? 0 : 1;
    if (scenario == "hot_reload")
        return hot_reload_tests() ? 0 : 1;
    if (scenario == "exports")
        return exports_tests() ? 0 : 1;
    if (scenario == "debug_draw")
        return debug_draw_tests() ? 0 : 1;
    if (scenario == "v070")
        return v070_api_tests() ? 0 : 1;
    if (scenario == "anim")
        return anim_library_tests() && anim_pose_scale_tests() && anim_pose_handle_bone_tests() &&
                       anim_pose_set_many_tests()
                   ? 0
                   : 1;
    if (scenario == "vehicle_addons")
        return vehicle_addons_tests() ? 0 : 1;
    if (scenario == "weapon_catalog")
        return weapon_catalog_tests() ? 0 : 1;
    std::fputs(
        "Expected unit, story, events, storage, input, linux_evdev_input, diagnostics, showcases, timers_hashes, require_and_config, module_reload, settings_callbacks, gameui_cleanup, gameui_pages, gameui_ownership, gameui_demo, gameui_choices, menu_owners, menu_bridge_and_libs, list_menu_helpers, directory_watch, packages, unload, audio_opus, audio_spatial, audio_engine, game_ui_map_points, game_ui_labels, error_messages, phone_canvas, phone_contacts, phone_home_apps, phone_call_screen, ui_kit, gameui_atlas, modder_dx, debug_draw, script_basics, hot_reload, exports, game_ui_map, v070, anim, vehicle_addons, or weapon_catalog\n",
        stderr);
    return 2;
}
