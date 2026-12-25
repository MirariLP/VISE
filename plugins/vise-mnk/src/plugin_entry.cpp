#include "focus_gate.hpp"
#include "menu_ext.hpp"
#include "mnk_config.hpp"
#include "mnk_mapper.hpp"
#include "sdl3_bridge.hpp"
#include "xinput_bridge.hpp"

#include <vise.hpp>

#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <Windows.h>
#  include <TlHelp32.h>
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

// Optional vise-menu.asi C11 extension table (menu_ext.hpp).
using vise_mnk::vise_menu_action_fn;
using vise_mnk::vise_menu_ext_handle_t;
using vise_mnk::vise_menu_ext_v1;
using vise_mnk::vise_menu_get_ext_v1_fn;
using vise_mnk::vise_menu_toggle_fn;

constexpr const char* kMenuPageId = "vise_mnk";

#ifdef _WIN32
constexpr wchar_t kRawInputWndClass[] = L"ViseMnkRawInputMsgWnd";

LRESULT CALLBACK raw_input_wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) noexcept {
    if (msg == WM_INPUT) {
        auto* acc = reinterpret_cast<vise_mnk::RawMouseAccumulator*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (acc != nullptr) {
            alignas(8) std::uint8_t buf[128]{};
            UINT size = sizeof(buf);
            const UINT copied = GetRawInputData(
                reinterpret_cast<HRAWINPUT>(lparam),
                RID_INPUT,
                buf,
                &size,
                sizeof(RAWINPUTHEADER));
            if (copied != static_cast<UINT>(-1) &&
                copied >= offsetof(RAWINPUT, data.mouse) + sizeof(RAWMOUSE)) {
                const auto* raw = reinterpret_cast<const RAWINPUT*>(buf);
                if (raw->header.dwType == RIM_TYPEMOUSE) {
                    if ((raw->data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE) == 0u) {
                        acc->add_delta(raw->data.mouse.lLastX, raw->data.mouse.lLastY);
                    }
                    if ((raw->data.mouse.usButtonFlags & RI_MOUSE_WHEEL) != 0u) {
                        const auto delta = static_cast<SHORT>(raw->data.mouse.usButtonData);
                        acc->add_wheel(static_cast<std::int64_t>(delta));
                    }
                }
            }
        }
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

HMODULE current_module_handle() noexcept {
    HMODULE mod = nullptr;
    if (!GetModuleHandleExW(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(&current_module_handle),
            &mod)) {
        return nullptr;
    }
    return mod;
}

std::filesystem::path current_module_dir() {
    HMODULE mod = current_module_handle();
    if (mod == nullptr) {
        return std::filesystem::current_path();
    }
    wchar_t path_buf[MAX_PATH * 4u]{};
    const DWORD len = GetModuleFileNameW(mod, path_buf, static_cast<DWORD>(std::size(path_buf)));
    if (len == 0u || len >= std::size(path_buf)) {
        return std::filesystem::current_path();
    }
    return std::filesystem::path(path_buf).parent_path();
}

// Basenames of modules loaded in this process. A renamed runner exe still
// standbys when bogdy / tequila / nerr / pengvin (or another native-MnK
// runner) shows up as a loaded module.
std::string collect_process_module_names() {
    std::string names;
    const HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, GetCurrentProcessId());
    if (snap == INVALID_HANDLE_VALUE) {
        return names;
    }
    MODULEENTRY32W entry{};
    entry.dwSize = static_cast<DWORD>(sizeof(entry));
    if (Module32FirstW(snap, &entry) != FALSE) {
        do {
            try {
                const std::string leaf = vise_mnk::utf8_filename(std::filesystem::path(entry.szModule));
                if (!leaf.empty()) {
                    if (!names.empty()) {
                        names.push_back('\n');
                    }
                    names += leaf;
                }
            } catch (...) {
            }
            entry.dwSize = static_cast<DWORD>(sizeof(entry));
        } while (Module32NextW(snap, &entry) != FALSE);
    }
    CloseHandle(snap);
    return names;
}

bool get_window_client_screen_rect(HWND hwnd, RECT& out_rect) noexcept {
    RECT client{};
    if (hwnd == nullptr || !GetClientRect(hwnd, &client)) {
        return false;
    }
    POINT pts[2] = {
        {client.left, client.top},
        {client.right, client.bottom},
    };
    if (MapWindowPoints(hwnd, nullptr, pts, 2) == 0 && GetLastError() != 0u) {
        return false;
    }
    out_rect.left = pts[0].x;
    out_rect.top = pts[0].y;
    out_rect.right = pts[1].x;
    out_rect.bottom = pts[1].y;
    return out_rect.right > out_rect.left && out_rect.bottom > out_rect.top;
}
#endif

struct MnkRuntime {
    const vise_host_api_v1* host = nullptr;
    vise_handle_t tick_handle{};
    std::filesystem::path plugin_dir;
    std::filesystem::path base_dir;
    std::filesystem::path config_path;

    std::mutex config_mutex{};
    std::mutex config_io_mutex{};
    vise_mnk::MnkConfig config{};

    vise_mnk::XInputVirtualBridge bridge{};
    vise_mnk::Sdl3VirtualBridge sdl_bridge{};
    std::atomic<bool> shutting_down{false};
    std::atomic<bool> enabled_atomic{true};
    std::atomic<bool> has_core_menu_open_api{false};
    std::atomic<bool> sdl_bridge_logged{false};
    std::atomic<bool> sdl_physical_pad_detected{false};
    std::atomic<bool> xinput_physical_pad_detected{false};
    std::atomic<bool> mouse_look_desired{false};
    std::atomic<bool> menu_refresh_needed{false};
    std::atomic<bool> status_dump_requested{false};
    std::atomic<uint64_t> tick_counter{0u};
    bool native_mnk_runner_detected = false;
    const char* native_mnk_runner_reason = nullptr;

#ifdef _WIN32
    HANDLE stop_event = nullptr;
    std::thread poll_thread{};
    std::atomic<bool> poll_running{false};
#endif

    // What vise-menu's is_menu_open said on the last host tick (menu extension
    // ABI 1.1), for the poll thread. False without vise-menu or on older builds.
    std::atomic<bool> menu_reported_open{false};

    // Optional vise-menu extension handles (mutated strictly on the VISE host thread).
    // menu_query is any compatible table, kept even when the submenu could not be
    // registered; menu_ext is set once the submenu is registered.
#ifdef _WIN32
    HMODULE menu_module = nullptr;
#endif
    const vise_menu_ext_v1* menu_query = nullptr;
    const vise_menu_ext_v1* menu_ext = nullptr;
    vise_menu_ext_handle_t submenu_handle = 0u;
    std::vector<vise_menu_ext_handle_t> menu_item_handles{};
    std::string last_menu_status_label{};

    ~MnkRuntime() noexcept {
        shutting_down.store(true, std::memory_order_release);
#ifdef _WIN32
        if (poll_running.exchange(false, std::memory_order_acq_rel)) {
            if (stop_event != nullptr) {
                SetEvent(stop_event);
            }
            if (poll_thread.joinable()) {
                poll_thread.join();
            }
        }
        if (stop_event != nullptr) {
            CloseHandle(stop_event);
            stop_event = nullptr;
        }
#endif
    }
};

std::unique_ptr<MnkRuntime> g_rt;

void log_msg(const vise_host_api_v1* host, vise_log_level_t level, const std::string& msg) noexcept {
    if (host == nullptr) {
        return;
    }
    try {
        vise::Host(host).log(level, msg);
    } catch (...) {
    }
}

vise_mnk::MnkConfig snapshot_config(MnkRuntime& rt) {
    std::lock_guard lock(rt.config_mutex);
    return rt.config;
}

void persist_config(MnkRuntime& rt) {
    if (rt.config_path.empty()) {
        return;
    }
    std::lock_guard io_lock(rt.config_io_mutex);
    const auto cfg = snapshot_config(rt);
    (void)vise_mnk::save_mnk_config(rt.config_path, cfg);
}

[[nodiscard]] bool has_xinput_physical_pad(const MnkRuntime& rt) noexcept {
    for (uint32_t slot = 0u; slot < 4u; ++slot) {
        if (rt.bridge.has_physical_pad(slot)) {
            return true;
        }
    }
    return false;
}

void log_sdl3_attached_once(MnkRuntime& rt) {
    if (!rt.sdl_bridge.available()) {
        return;
    }
    if (rt.sdl_bridge_logged.exchange(true, std::memory_order_acq_rel)) {
        return;
    }
    char ver[32]{};
    vise_mnk::format_sdl_version(rt.sdl_bridge.sdl_version(), ver, sizeof(ver));
    char buf[160]{};
    std::snprintf(buf, sizeof(buf), "[vise-mnk] SDL3 bridge attached (SDL %s)", ver);
    log_msg(rt.host, VISE_LOG_INFO, buf);
    rt.menu_refresh_needed.store(true, std::memory_order_release);
}

std::string format_menu_status_label(MnkRuntime& rt, const vise_mnk::MnkConfig& cfg) {
    const bool physical_pad =
        rt.xinput_physical_pad_detected.load(std::memory_order_acquire) ||
        rt.sdl_physical_pad_detected.load(std::memory_order_acquire) ||
        has_xinput_physical_pad(rt);
    const bool look = rt.mouse_look_desired.load(std::memory_order_acquire);

    std::string backend;
    if (physical_pad) {
        backend = "Physical Controller Active";
    } else {
        const bool has_sdl = rt.sdl_bridge.available();
        const bool has_xi = rt.bridge.available();
        if (has_sdl) {
            char ver[32]{};
            vise_mnk::format_sdl_version(rt.sdl_bridge.sdl_version(), ver, sizeof(ver));
            backend = std::string("SDL3 ") + ver;
            if (has_xi) {
                backend += " + XInput";
            }
        } else if (has_xi) {
            backend = "XInput";
        } else {
            backend = "Standby";
        }
    }

    std::string suffix;
    if (!cfg.enabled) {
        if (rt.native_mnk_runner_detected) {
            return "Status: Native Runner MnK (Standby)";
        }
        suffix = " | Disabled";
    } else {
        suffix = look ? " | Look: ON" : " | Look: OFF";
    }
    return "Status: " + backend + suffix;
}

void log_status_snapshot(MnkRuntime& rt) {
    const auto cfg = snapshot_config(rt);
    char sdl_desc[48]{};
    if (rt.sdl_bridge.available()) {
        char ver[32]{};
        vise_mnk::format_sdl_version(rt.sdl_bridge.sdl_version(), ver, sizeof(ver));
        std::snprintf(sdl_desc, sizeof(sdl_desc), "attached(%s)", ver);
    } else {
        std::snprintf(sdl_desc, sizeof(sdl_desc), "standby");
    }
    const bool physical_pad =
        has_xinput_physical_pad(rt) ||
        rt.xinput_physical_pad_detected.load(std::memory_order_acquire) ||
        rt.sdl_physical_pad_detected.load(std::memory_order_acquire);
    char buf[512]{};
    std::snprintf(
        buf,
        sizeof(buf),
        "[vise-mnk] status: xinput=%s sdl3=%s enabled=%s physical_pad=%s mouse_look=%s "
        "sens=%.2f aim_mult=%.2f dz=%.2f smooth=%.2f invert_y=%s wheel=%s",
        rt.bridge.available() ? "connected" : "standby",
        sdl_desc,
        cfg.enabled ? "on" : "off",
        physical_pad ? "detected" : "none",
        rt.mouse_look_desired.load(std::memory_order_acquire) ? "locked" : "unlocked",
        static_cast<double>(cfg.sensitivity),
        static_cast<double>(cfg.aim_sens_mult),
        static_cast<double>(cfg.deadzone_comp),
        static_cast<double>(cfg.mouse_smoothing),
        cfg.invert_y ? "on" : "off",
        cfg.mouse_wheel_enabled ? "on" : "off");
    log_msg(rt.host, VISE_LOG_INFO, buf);
}

#ifdef _WIN32
void poll_thread_main(MnkRuntime* rt) {
    if (rt == nullptr) {
        return;
    }

    const HINSTANCE hinst = current_module_handle();
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &raw_input_wnd_proc;
    wc.hInstance = hinst;
    wc.lpszClassName = kRawInputWndClass;
    const bool owns_class = (RegisterClassExW(&wc) != 0u);
    const bool class_available = owns_class || (GetLastError() == ERROR_CLASS_ALREADY_EXISTS);

    vise_mnk::RawMouseAccumulator raw_acc{};
    HWND msg_hwnd = nullptr;
    bool raw_mouse_registered = false;
    if (class_available) {
        msg_hwnd = CreateWindowExW(
            0u,
            kRawInputWndClass,
            L"",
            0u,
            0, 0, 0, 0,
            HWND_MESSAGE,
            nullptr,
            hinst,
            nullptr);
        if (msg_hwnd != nullptr) {
            SetWindowLongPtrW(msg_hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&raw_acc));
        }
    }

    // Register Raw Input strictly on demand when vise-mnk is enabled and no physical pad is
    // connected. Windows Raw Input for mouse is process-wide (one hwndTarget per process), so
    // registering while disabled would hijack WM_INPUT from runners that provide native MnK
    // (LarpCity, CNF-Larp, LARPSLOP).
    auto set_raw_mouse_capture = [&](bool want_capture) noexcept {
        if (want_capture == raw_mouse_registered) {
            return;
        }
        if (want_capture) {
            if (msg_hwnd == nullptr) {
                return;
            }
            RAWINPUTDEVICE rid{};
            rid.usUsagePage = 0x01u; // Generic Desktop Controls
            rid.usUsage = 0x02u;     // Mouse
            // Message-only hwnd is never foreground, so a focused capture needs
            // INPUTSINK to see WM_INPUT. Callers pass false while unfocused so
            // this flag is never registered against other apps. See focus_gate.hpp.
            static_assert(vise_mnk::kRawMouseInputSink == RIDEV_INPUTSINK,
                          "focus gate INPUTSINK literal drifted from WinUser.h");
            rid.dwFlags = vise_mnk::kRawMouseInputSink;
            rid.hwndTarget = msg_hwnd;
            raw_mouse_registered = (RegisterRawInputDevices(&rid, 1u, sizeof(rid)) != FALSE);
        } else {
            RAWINPUTDEVICE rid{};
            rid.usUsagePage = 0x01u;
            rid.usUsage = 0x02u;
            rid.dwFlags = RIDEV_REMOVE;
            rid.hwndTarget = nullptr;
            (void)RegisterRawInputDevices(&rid, 1u, sizeof(rid));
            raw_mouse_registered = false;
            raw_acc.clear();
        }
    };

    const DWORD self_pid = GetCurrentProcessId();
    vise_mnk::MnkMapper mapper{};
    bool f2_was_down = false;
    bool cursor_clipped = false;
    bool virtual_pad_active = false;
    bool sdl_virtual_pad_active = false;
    bool sdl_physical_pad = false;
    int sdl_probe_ticks = 0;
    int sdl_phys_scan_ticks = 0;

    using Clock = std::chrono::steady_clock;
    constexpr auto kStepInterval = std::chrono::milliseconds(8);
    auto next_step = Clock::now();

    auto key_down = [](int vk) noexcept -> bool {
        return (GetAsyncKeyState(vk) & 0x8000) != 0;
    };

    for (;;) {
        const auto now = Clock::now();
        DWORD wait_ms = 0u;
        if (next_step > now) {
            const auto rem = std::chrono::duration_cast<std::chrono::milliseconds>(next_step - now);
            wait_ms = static_cast<DWORD>(std::clamp<long long>(rem.count(), 1, 50));
        }

        const DWORD wait_res = MsgWaitForMultipleObjects(
            1u,
            &rt->stop_event,
            FALSE,
            wait_ms,
            QS_ALLINPUT);
        if (wait_res == WAIT_OBJECT_0) {
            break;
        }

        if (msg_hwnd != nullptr) {
            MSG msg{};
            while (PeekMessageW(&msg, msg_hwnd, 0u, 0u, PM_REMOVE)) {
                DispatchMessageW(&msg);
            }
        }

        const auto step_now = Clock::now();
        if (step_now < next_step) {
            continue;
        }
        next_step = step_now + kStepInterval;

        // Consume raw mouse deltas collected during this 8 ms window.
        float sample_dx = 0.0f;
        float sample_dy = 0.0f;
        int sample_wheel = 0;
        raw_acc.consume(sample_dx, sample_dy, sample_wheel);

        // Lazily attach to SDL3.dll once the runner initializes SDL_INIT_GAMEPAD.
        if (!rt->sdl_bridge.available()) {
            if (sdl_probe_ticks <= 0) {
                if (rt->sdl_bridge.try_attach()) {
                    log_sdl3_attached_once(*rt);
                    sdl_phys_scan_ticks = 0;
                }
                sdl_probe_ticks = 25; // ~200 ms between probes
            } else {
                --sdl_probe_ticks;
            }
        }
        if (rt->sdl_bridge.available()) {
            if (sdl_phys_scan_ticks <= 0) {
                sdl_physical_pad = rt->sdl_bridge.has_physical_pad();
                rt->sdl_physical_pad_detected.store(sdl_physical_pad, std::memory_order_release);
                sdl_phys_scan_ticks = 12; // ~96 ms between physical controller scans
            } else {
                --sdl_phys_scan_ticks;
            }
        } else {
            sdl_physical_pad = false;
            rt->sdl_physical_pad_detected.store(false, std::memory_order_release);
        }

        const vise_mnk::MnkConfig cfg = snapshot_config(*rt);
        const bool xinput_physical_pad = has_xinput_physical_pad(*rt);
        rt->xinput_physical_pad_detected.store(xinput_physical_pad, std::memory_order_release);
        const bool physical_pad = xinput_physical_pad || sdl_physical_pad;
        // Check core ABI 1.2 menu_open first; also fall back to XInput suppress masks
        // (including ViceHook compat menus such as Kerosene) and vise-menu's extension table.
        const bool menu_open = vise::Host(rt->host).is_menu_open() ||
                               (rt->bridge.suppress_mask() != 0u) ||
                               (rt->bridge.compat_suppress_mask() != 0u) ||
                               rt->menu_reported_open.load(std::memory_order_acquire);

        const HWND fg = GetForegroundWindow();
        DWORD fg_pid = 0u;
        if (fg != nullptr) {
            GetWindowThreadProcessId(fg, &fg_pid);
        }
        const bool focused = (fg != nullptr && fg_pid == self_pid);

        // F2 toggles Mouse Look Lock while game window is focused and vise-menu is closed.
        // Runs before the focus gate so this tick's edge is visible to mouse_look_active.
        const bool f2_down = focused && !menu_open && cfg.enabled && !physical_pad && key_down(VK_F2);
        if (f2_down && !f2_was_down) {
            const bool next_lock = !rt->mouse_look_desired.load(std::memory_order_acquire);
            rt->mouse_look_desired.store(next_lock, std::memory_order_release);
            rt->menu_refresh_needed.store(true, std::memory_order_release);
            log_msg(rt->host, VISE_LOG_INFO,
                    std::string("[vise-mnk] mouse look ") + (next_lock ? "LOCKED (F2)" : "UNLOCKED (F2)"));
        }
        f2_was_down = f2_down;

        // Sticky mouse-look survives Alt-Tab. Disable and a physical pad still clear it.
        // mouse_look_active / ClipCursor / raw capture are off while unfocused (focus_gate.hpp).
        const vise_mnk::FocusGateDecision focus_gate = vise_mnk::decide_focus_gate({
            cfg.enabled,
            focused,
            physical_pad,
            menu_open,
            rt->mouse_look_desired.load(std::memory_order_acquire),
        });
        if (focus_gate.clear_mouse_look_desired) {
            rt->mouse_look_desired.store(false, std::memory_order_release);
            rt->menu_refresh_needed.store(true, std::memory_order_release);
        }

        const bool mouse_look_active = focus_gate.mouse_look_active;
        // Standby and disabled install nothing. ClipCursor(nullptr) runs only to
        // undo a confinement this plugin created (cursor_clipped). Never ShowCursor,
        // and never touch the runner's F6 cursor lock.
        const bool native_standby = !cfg.enabled && rt->native_mnk_runner_detected;
        const vise_mnk::MouseHookPolicy hooks = vise_mnk::decide_mouse_hook_policy(
            cfg.enabled,
            native_standby,
            focus_gate.raw_mouse_capture,
            focus_gate.clip_cursor,
            cursor_clipped);

        RECT client_rect{};
        const bool has_client_rect = focused && get_window_client_screen_rect(fg, client_rect);

        // Manage ClipCursor cleanly: lock ONLY when actively mouse-looking in focused gameplay;
        // release IMMEDIATELY on Alt-Tab, vise-menu open, F2 unlock, disable, or physical pad.
        bool skip_mouse_delta_this_tick = false;
        const bool apply_clip = hooks.clip_cursor && has_client_rect;
        if (apply_clip) {
            const std::int64_t cx64 = static_cast<std::int64_t>(client_rect.left) +
                                      (static_cast<std::int64_t>(client_rect.right) -
                                       static_cast<std::int64_t>(client_rect.left)) / 2;
            const std::int64_t cy64 = static_cast<std::int64_t>(client_rect.top) +
                                      (static_cast<std::int64_t>(client_rect.bottom) -
                                       static_cast<std::int64_t>(client_rect.top)) / 2;
            const int cx = static_cast<int>(cx64);
            const int cy = static_cast<int>(cy64);
            if (ClipCursor(&client_rect) != FALSE) {
                if (!cursor_clipped) {
                    SetCursorPos(cx, cy);
                    cursor_clipped = true;
                    skip_mouse_delta_this_tick = true;
                } else {
                    POINT pt{};
                    if (GetCursorPos(&pt)) {
                        const std::int64_t dx64 = static_cast<std::int64_t>(pt.x) - cx64;
                        const std::int64_t dy64 = static_cast<std::int64_t>(pt.y) - cy64;
                        if (dx64 > 24 || dx64 < -24 || dy64 > 24 || dy64 < -24) {
                            SetCursorPos(cx, cy);
                        }
                    }
                }
            }
        } else if (cursor_clipped) {
            // Our clip only. A runner F6 lock stays in place when cursor_clipped is false.
            ClipCursor(nullptr);
            cursor_clipped = false;
        }

        if (!cfg.enabled || physical_pad) {
            set_raw_mouse_capture(hooks.register_raw_mouse);
            mapper.reset();
            if (physical_pad || rt->native_mnk_runner_detected) {
                if (virtual_pad_active) {
                    rt->bridge.set_virtual_pad(nullptr, false);
                    virtual_pad_active = false;
                }
                if (sdl_virtual_pad_active) {
                    rt->sdl_bridge.set_virtual_pad(nullptr, false);
                    sdl_virtual_pad_active = false;
                }
            } else {
                // Keep the only controller connected at rest to avoid the game's disconnect prompt.
                if (const auto rest = vise_mnk::idle_virtual_pad(virtual_pad_active); rest && rt->bridge.available()) {
                    rt->bridge.set_virtual_pad(&*rest, true);
                }
                if (const auto rest = vise_mnk::idle_virtual_pad(sdl_virtual_pad_active);
                    rest && rt->sdl_bridge.available()) {
                    rt->sdl_bridge.set_virtual_pad(&*rest, true);
                }
            }
            if (!cfg.enabled && !cursor_clipped && !virtual_pad_active && !sdl_virtual_pad_active) {
                next_step = step_now + std::chrono::milliseconds(50);
            }
            continue;
        }
        set_raw_mouse_capture(hooks.register_raw_mouse);

        vise_mnk::MnkInputSnapshot snap{};
        snap.focused = focused;
        snap.menu_open = menu_open;
        snap.mouse_look_active = mouse_look_active;

        if (focused && !menu_open) {
            if (mouse_look_active) {
                snap.mouse_buttons_allowed = true;
            } else if (has_client_rect) {
                POINT cursor_pt{};
                snap.mouse_buttons_allowed =
                    (GetCursorPos(&cursor_pt) != FALSE) && (PtInRect(&client_rect, cursor_pt) != FALSE);
            } else {
                snap.mouse_buttons_allowed = false;
            }

            // Left Stick (WASD + Left Alt walk)
            snap.key_w = key_down('W');
            snap.key_s = key_down('S');
            snap.key_a = key_down('A');
            snap.key_d = key_down('D');
            snap.key_left_alt = key_down(VK_LMENU);

            // Keyboard camera fallback (I/J/K/L)
            snap.key_i = key_down('I');
            snap.key_j = key_down('J');
            snap.key_k = key_down('K');
            snap.key_l = key_down('L');

            // Mouse buttons + hardware relative deltas
            snap.mouse_lmb = key_down(VK_LBUTTON);
            snap.mouse_rmb = key_down(VK_RBUTTON);
            snap.mouse_mmb = key_down(VK_MBUTTON);
            if (mouse_look_active && !skip_mouse_delta_this_tick) {
                snap.mouse_dx = sample_dx;
                snap.mouse_dy = sample_dy;
            }
            snap.mouse_wheel = sample_wheel;

            // Face buttons (X key -> Xbox X ONLY, fixing QTEs!)
            snap.key_x = key_down('X');
            snap.key_space = key_down(VK_SPACE);
            snap.key_shift = key_down(VK_LSHIFT) || key_down(VK_RSHIFT);
            snap.key_enter = key_down(VK_RETURN);
            snap.key_r = key_down('R');
            snap.key_backspace = key_down(VK_BACK);
            snap.key_f = key_down('F');

            // Bumpers & stick clicks
            snap.key_tab = key_down(VK_TAB);
            snap.key_q = key_down('Q');
            snap.key_left_ctrl = key_down(VK_LCONTROL);
            snap.key_c = key_down('C');

            // Menu & D-Pad
            snap.key_v = key_down('V');
            snap.key_esc = key_down(VK_ESCAPE);
            snap.key_p = key_down('P');
            snap.key_e = key_down('E');
            snap.key_z = key_down('Z');
            snap.key_up = key_down(VK_UP);
            snap.key_down = key_down(VK_DOWN);
            snap.key_left = key_down(VK_LEFT);
            snap.key_right = key_down(VK_RIGHT);
        }

        const vise_mnk::VirtualGamepad pad = mapper.update(snap, cfg);
        if (rt->bridge.available()) {
            rt->bridge.set_virtual_pad(&pad, true);
            virtual_pad_active = true;
        }
        if (rt->sdl_bridge.available()) {
            rt->sdl_bridge.set_virtual_pad(&pad, true);
            sdl_virtual_pad_active = true;
        }
    }

    if (cursor_clipped) {
        ClipCursor(nullptr);
    }
    if (virtual_pad_active) {
        rt->bridge.set_virtual_pad(nullptr, false);
    }
    if (sdl_virtual_pad_active) {
        rt->sdl_bridge.set_virtual_pad(nullptr, false);
    }
    rt->sdl_physical_pad_detected.store(false, std::memory_order_release);
    rt->xinput_physical_pad_detected.store(false, std::memory_order_release);

    set_raw_mouse_capture(false);
    if (msg_hwnd != nullptr) {
        SetWindowLongPtrW(msg_hwnd, GWLP_USERDATA, 0);
        DestroyWindow(msg_hwnd);
    }
    if (owns_class) {
        UnregisterClassW(kRawInputWndClass, hinst);
    }
}

void start_poll_thread(MnkRuntime& rt) {
    if (rt.poll_running.load(std::memory_order_acquire) ||
        (!rt.bridge.available() && !rt.sdl_bridge.available())) {
        return;
    }
    if (rt.stop_event == nullptr) {
        rt.stop_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (rt.stop_event == nullptr) {
            return;
        }
    } else {
        ResetEvent(rt.stop_event);
    }
    rt.poll_running.store(true, std::memory_order_release);
    try {
        rt.poll_thread = std::thread(&poll_thread_main, &rt);
    } catch (...) {
        rt.poll_running.store(false, std::memory_order_release);
        throw;
    }
}

void stop_poll_thread(MnkRuntime& rt) noexcept {
    if (rt.poll_running.exchange(false, std::memory_order_acq_rel)) {
        if (rt.stop_event != nullptr) {
            SetEvent(rt.stop_event);
        }
        if (rt.poll_thread.joinable()) {
            rt.poll_thread.join();
        }
    }
    if (rt.stop_event != nullptr) {
        CloseHandle(rt.stop_event);
        rt.stop_event = nullptr;
    }
}
#endif

// --- vise-menu extension callbacks (thread-safe: mutate config/atomics only; UI refresh happens on host tick) ---

void VISE_CALL menu_on_dump_status(void* user) {
    auto* rt = static_cast<MnkRuntime*>(user);
    if (rt == nullptr || rt->shutting_down.load(std::memory_order_acquire)) {
        return;
    }
    rt->status_dump_requested.store(true, std::memory_order_release);
    rt->menu_refresh_needed.store(true, std::memory_order_release);
}

void VISE_CALL menu_on_toggle_enabled(void* user, int32_t enabled) {
    auto* rt = static_cast<MnkRuntime*>(user);
    if (rt == nullptr || rt->shutting_down.load(std::memory_order_acquire)) {
        return;
    }
    bool now_enabled = false;
    {
        std::lock_guard lock(rt->config_mutex);
        rt->config.enabled = (enabled != 0);
        now_enabled = rt->config.enabled;
    }
    rt->enabled_atomic.store(now_enabled, std::memory_order_release);
    if (!now_enabled) {
        rt->mouse_look_desired.store(false, std::memory_order_release);
    }
    persist_config(*rt);
    rt->menu_refresh_needed.store(true, std::memory_order_release);
    log_msg(rt->host, VISE_LOG_INFO,
            std::string("[vise-mnk] PC Mouse & Keyboard ") + (now_enabled ? "ENABLED" : "DISABLED"));
}

void VISE_CALL menu_on_toggle_mouse_look(void* user, int32_t enabled) {
    auto* rt = static_cast<MnkRuntime*>(user);
    if (rt == nullptr || rt->shutting_down.load(std::memory_order_acquire)) {
        return;
    }
    const bool cfg_enabled = snapshot_config(*rt).enabled;
    const bool on = cfg_enabled && (enabled != 0);
    rt->mouse_look_desired.store(on, std::memory_order_release);
    rt->menu_refresh_needed.store(true, std::memory_order_release);
    log_msg(rt->host, VISE_LOG_INFO,
            std::string("[vise-mnk] mouse look ") + (on ? "LOCKED (via menu)" : "UNLOCKED (via menu)"));
}

void adjust_sensitivity(MnkRuntime& rt, float delta) {
    float val = 0.0f;
    {
        std::lock_guard lock(rt.config_mutex);
        const float raw = rt.config.sensitivity + delta;
        rt.config.sensitivity = vise_mnk::detail::clamp_finite(
            std::round(raw * 100.0f) / 100.0f,
            vise_mnk::kSensitivityDefault,
            vise_mnk::kSensitivityMin,
            vise_mnk::kSensitivityMax);
        val = rt.config.sensitivity;
    }
    persist_config(rt);
    rt.menu_refresh_needed.store(true, std::memory_order_release);
    char buf[160]{};
    std::snprintf(buf, sizeof(buf), "[vise-mnk] mouse sensitivity set to %.2f", static_cast<double>(val));
    log_msg(rt.host, VISE_LOG_INFO, buf);
}

void adjust_aim_sens_mult(MnkRuntime& rt, float delta) {
    float val = 0.0f;
    {
        std::lock_guard lock(rt.config_mutex);
        const float raw = rt.config.aim_sens_mult + delta;
        rt.config.aim_sens_mult = vise_mnk::detail::clamp_finite(
            std::round(raw * 100.0f) / 100.0f,
            vise_mnk::kAimSensMultDefault,
            vise_mnk::kAimSensMultMin,
            vise_mnk::kAimSensMultMax);
        val = rt.config.aim_sens_mult;
    }
    persist_config(rt);
    rt.menu_refresh_needed.store(true, std::memory_order_release);
    char buf[160]{};
    std::snprintf(buf, sizeof(buf), "[vise-mnk] aim sensitivity (RMB) multiplier set to %.2f",
                  static_cast<double>(val));
    log_msg(rt.host, VISE_LOG_INFO, buf);
}

void adjust_deadzone_comp(MnkRuntime& rt, float delta) {
    float val = 0.0f;
    {
        std::lock_guard lock(rt.config_mutex);
        const float raw = rt.config.deadzone_comp + delta;
        rt.config.deadzone_comp = vise_mnk::detail::clamp_finite(
            std::round(raw * 100.0f) / 100.0f,
            vise_mnk::kDeadzoneCompDefault,
            vise_mnk::kDeadzoneCompMin,
            vise_mnk::kDeadzoneCompMax);
        val = rt.config.deadzone_comp;
    }
    persist_config(rt);
    rt.menu_refresh_needed.store(true, std::memory_order_release);
    char buf[160]{};
    std::snprintf(buf, sizeof(buf), "[vise-mnk] deadzone compensation set to %.2f", static_cast<double>(val));
    log_msg(rt.host, VISE_LOG_INFO, buf);
}

void VISE_CALL menu_on_sens_up(void* user) {
    auto* rt = static_cast<MnkRuntime*>(user);
    if (rt != nullptr && !rt->shutting_down.load(std::memory_order_acquire)) {
        adjust_sensitivity(*rt, 0.15f);
    }
}

void VISE_CALL menu_on_sens_down(void* user) {
    auto* rt = static_cast<MnkRuntime*>(user);
    if (rt != nullptr && !rt->shutting_down.load(std::memory_order_acquire)) {
        adjust_sensitivity(*rt, -0.15f);
    }
}

void VISE_CALL menu_on_aim_sens_up(void* user) {
    auto* rt = static_cast<MnkRuntime*>(user);
    if (rt != nullptr && !rt->shutting_down.load(std::memory_order_acquire)) {
        adjust_aim_sens_mult(*rt, 0.05f);
    }
}

void VISE_CALL menu_on_aim_sens_down(void* user) {
    auto* rt = static_cast<MnkRuntime*>(user);
    if (rt != nullptr && !rt->shutting_down.load(std::memory_order_acquire)) {
        adjust_aim_sens_mult(*rt, -0.05f);
    }
}

void VISE_CALL menu_on_deadzone_up(void* user) {
    auto* rt = static_cast<MnkRuntime*>(user);
    if (rt != nullptr && !rt->shutting_down.load(std::memory_order_acquire)) {
        adjust_deadzone_comp(*rt, 0.02f);
    }
}

void VISE_CALL menu_on_deadzone_down(void* user) {
    auto* rt = static_cast<MnkRuntime*>(user);
    if (rt != nullptr && !rt->shutting_down.load(std::memory_order_acquire)) {
        adjust_deadzone_comp(*rt, -0.02f);
    }
}

void VISE_CALL menu_on_toggle_invert_y(void* user, int32_t enabled) {
    auto* rt = static_cast<MnkRuntime*>(user);
    if (rt == nullptr || rt->shutting_down.load(std::memory_order_acquire)) {
        return;
    }
    bool inv = false;
    {
        std::lock_guard lock(rt->config_mutex);
        rt->config.invert_y = (enabled != 0);
        inv = rt->config.invert_y;
    }
    persist_config(*rt);
    rt->menu_refresh_needed.store(true, std::memory_order_release);
    log_msg(rt->host, VISE_LOG_INFO,
            std::string("[vise-mnk] invert mouse Y ") + (inv ? "ON" : "OFF"));
}

void VISE_CALL menu_on_toggle_mouse_wheel(void* user, int32_t enabled) {
    auto* rt = static_cast<MnkRuntime*>(user);
    if (rt == nullptr || rt->shutting_down.load(std::memory_order_acquire)) {
        return;
    }
    bool wheel_on = false;
    {
        std::lock_guard lock(rt->config_mutex);
        rt->config.mouse_wheel_enabled = (enabled != 0);
        wheel_on = rt->config.mouse_wheel_enabled;
    }
    persist_config(*rt);
    rt->menu_refresh_needed.store(true, std::memory_order_release);
    log_msg(rt->host, VISE_LOG_INFO,
            std::string("[vise-mnk] mouse wheel -> D-Pad Up/Down ") + (wheel_on ? "ON" : "OFF"));
}

void VISE_CALL menu_on_reset_defaults(void* user) {
    auto* rt = static_cast<MnkRuntime*>(user);
    if (rt == nullptr || rt->shutting_down.load(std::memory_order_acquire)) {
        return;
    }
    bool now_enabled = true;
    {
        std::lock_guard lock(rt->config_mutex);
        rt->config = vise_mnk::MnkConfig{};
        if (rt->native_mnk_runner_detected) {
            rt->config.enabled = false;
        }
        now_enabled = rt->config.enabled;
    }
    rt->enabled_atomic.store(now_enabled, std::memory_order_release);
    rt->mouse_look_desired.store(false, std::memory_order_release);
    persist_config(*rt);
    rt->menu_refresh_needed.store(true, std::memory_order_release);
    log_msg(rt->host, VISE_LOG_INFO, "[vise-mnk] reset all MnK settings to defaults and saved vise-mnk.ini");
}

bool is_menu_ext_alive(const MnkRuntime& rt) noexcept {
    if (rt.menu_ext == nullptr) {
        return false;
    }
#ifdef _WIN32
    return rt.menu_module != nullptr && GetModuleHandleW(L"vise-menu.asi") == rt.menu_module;
#else
    return true;
#endif
}

void clear_vise_menu_handles(MnkRuntime& rt) noexcept {
    rt.menu_item_handles.clear();
    rt.last_menu_status_label.clear();
    rt.submenu_handle = 0u;
    rt.menu_ext = nullptr;
#ifdef _WIN32
    rt.menu_module = nullptr;
#endif
}

void rebuild_vise_menu_items(MnkRuntime& rt) {
    if (rt.menu_ext == nullptr || rt.submenu_handle == 0u) {
        return;
    }
    if (!is_menu_ext_alive(rt)) {
        clear_vise_menu_handles(rt);
        return;
    }

    const auto cfg = snapshot_config(rt);
    const std::string status_label = format_menu_status_label(rt, cfg);
    const bool mouse_look = rt.mouse_look_desired.load(std::memory_order_acquire);

    const std::string sens_str = vise_mnk::detail::format_fixed_2(cfg.sensitivity);
    const std::string aim_str = vise_mnk::detail::format_fixed_2(cfg.aim_sens_mult);
    const std::string dz_str = vise_mnk::detail::format_fixed_2(cfg.deadzone_comp);

    const std::string sens_up_label = "Mouse Sensitivity: " + sens_str + " (+0.15)";
    const std::string sens_dn_label = "Mouse Sensitivity: " + sens_str + " (-0.15)";
    const std::string aim_up_label = "Aim Sensitivity (RMB): " + aim_str + " (+0.05)";
    const std::string aim_dn_label = "Aim Sensitivity (RMB): " + aim_str + " (-0.05)";
    const std::string dz_up_label = "Deadzone Comp: " + dz_str + " (+0.02)";
    const std::string dz_dn_label = "Deadzone Comp: " + dz_str + " (-0.02)";

    // Register the refreshed items FIRST, then unregister old handles so the submenu is never
    // momentarily empty and vise-menu keeps the user's selected row index intact.
    std::vector<vise_menu_ext_handle_t> next_handles;
    next_handles.reserve(12u);

    auto add_action = [&](const std::string& label, const char* desc, vise_menu_action_fn fn) {
        vise_menu_ext_handle_t h = 0u;
        if (rt.menu_ext->register_action(kMenuPageId, label.c_str(), desc, fn, &rt, &h) == VISE_OK && h != 0u) {
            next_handles.push_back(h);
        }
    };
    auto add_toggle = [&](const char* label, const char* desc, bool initial, vise_menu_toggle_fn fn) {
        vise_menu_ext_handle_t h = 0u;
        if (rt.menu_ext->register_toggle(kMenuPageId, label, desc, initial ? 1 : 0, fn, &rt, &h) == VISE_OK &&
            h != 0u) {
            next_handles.push_back(h);
        }
    };

    add_action(
        status_label,
        "Live backend & Mouse Look status (read-only). Press Enter to dump full MnK diagnostics to vise.log.",
        &menu_on_dump_status);

    add_toggle(
        "Enable PC Mouse & Keyboard",
        "Inject virtual SDL3/XInput gamepad from PC keyboard & mouse when no physical controller is connected.",
        cfg.enabled,
        &menu_on_toggle_enabled);

    add_toggle(
        "Mouse Look Lock [F2]",
        "Lock cursor to game window and map raw mouse movement to Right Stick look (also toggled with F2).",
        mouse_look,
        &menu_on_toggle_mouse_look);

    add_action(
        sens_up_label,
        "Increase hip-fire mouse look sensitivity by +0.15 (range 0.10 - 5.00). Auto-saves to vise-mnk.ini.",
        &menu_on_sens_up);

    add_action(
        sens_dn_label,
        "Decrease hip-fire mouse look sensitivity by -0.15 (range 0.10 - 5.00). Auto-saves to vise-mnk.ini.",
        &menu_on_sens_down);

    add_action(
        aim_up_label,
        "Increase Aim-Down-Sights (RMB) sensitivity multiplier by +0.05 (range 0.15 - 1.50). Auto-saves.",
        &menu_on_aim_sens_up);

    add_action(
        aim_dn_label,
        "Decrease Aim-Down-Sights (RMB) sensitivity multiplier by -0.05 (range 0.15 - 1.50). Auto-saves.",
        &menu_on_aim_sens_down);

    add_action(
        dz_up_label,
        "Increase right-stick inner deadzone compensation by +0.02 (range 0.00 - 0.35). Auto-saves.",
        &menu_on_deadzone_up);

    add_action(
        dz_dn_label,
        "Decrease right-stick inner deadzone compensation by -0.02 (range 0.00 - 0.35). Auto-saves.",
        &menu_on_deadzone_down);

    add_toggle(
        "Invert Y Axis",
        "Invert vertical mouse look direction. Auto-saves to vise-mnk.ini.",
        cfg.invert_y,
        &menu_on_toggle_invert_y);

    add_toggle(
        "Mouse Wheel -> D-Pad Up/Down",
        "Optional scroll wheel pulses to D-Pad Up / D-Pad Down (OFF by default to prevent accidental phone open).",
        cfg.mouse_wheel_enabled,
        &menu_on_toggle_mouse_wheel);

    add_action(
        "Reset Defaults",
        "Restore all vise-mnk settings to recommended defaults (sens=1.00, aim=0.60, dz=0.14) and save.",
        &menu_on_reset_defaults);

    for (const auto old_h : rt.menu_item_handles) {
        if (old_h != 0u) {
            (void)rt.menu_ext->unregister_item(old_h);
        }
    }
    rt.menu_item_handles = std::move(next_handles);
    rt.last_menu_status_label = status_label;
}

void try_attach_vise_menu(MnkRuntime& rt) {
    if (rt.menu_ext != nullptr) {
        return;
    }
#ifdef _WIN32
    HMODULE menu_mod = rt.menu_module;
    if (menu_mod != nullptr && GetModuleHandleW(L"vise-menu.asi") != menu_mod) {
        clear_vise_menu_handles(rt);
        rt.menu_query = nullptr;
        rt.menu_reported_open.store(false, std::memory_order_release);
        menu_mod = nullptr;
    }
    const vise_menu_ext_v1* ext = rt.menu_query;
    if (ext == nullptr) {
        menu_mod = GetModuleHandleW(L"vise-menu.asi");
        if (menu_mod == nullptr) {
            return;
        }
        auto getter = reinterpret_cast<vise_menu_get_ext_v1_fn>(
            GetProcAddress(menu_mod, "vise_menu_get_ext_v1"));
        if (getter == nullptr) {
            return;
        }
        ext = getter();
    }

    // Keeps the table for the open-state query even if the submenu can't be
    // registered yet; the tick retries the registration.
    const bool attached = vise_mnk::attach_menu_ext(
        ext,
        rt.menu_query,
        kMenuPageId,
        "PC Mouse & Keyboard (vise-mnk)",
        "Universal PC MnK -> virtual SDL3/XInput gamepad (X=Xbox X QTE fix, F2=Mouse Look, RMB=ADS mult).",
        rt.submenu_handle);
    if (rt.menu_query != nullptr) {
        rt.menu_module = menu_mod;
    }
    if (!attached) {
        return;
    }

    rt.menu_ext = ext;
    rebuild_vise_menu_items(rt);
    log_msg(rt.host, VISE_LOG_INFO, "[vise-mnk] registered submenu inside vise-menu Extensions");
#else
    (void)rt;
#endif
}

void detach_vise_menu(MnkRuntime& rt) noexcept {
    rt.menu_query = nullptr;
    rt.menu_reported_open.store(false, std::memory_order_release);
    if (rt.menu_ext == nullptr) {
        return;
    }
    if (is_menu_ext_alive(rt)) {
        try {
            for (const auto h : rt.menu_item_handles) {
                if (h != 0u) {
                    (void)rt.menu_ext->unregister_item(h);
                }
            }
            if (rt.submenu_handle != 0u) {
                (void)rt.menu_ext->unregister_submenu(rt.submenu_handle);
            }
        } catch (...) {
        }
    }
    clear_vise_menu_handles(rt);
}

void VISE_CALL on_tick(void* user, double /*dt_seconds*/) {
    auto* rt = static_cast<MnkRuntime*>(user);
    if (rt == nullptr || rt->shutting_down.load(std::memory_order_acquire)) {
        return;
    }

    // Immediate atomic standby fast-path: when a native-MnK runner (e.g. victory-amd.exe)
    // is active and vise-mnk is disabled, return in <1 us with zero GetModuleHandleW,
    // zero config_mutex locks, zero cross-DLL calls, and zero string allocations.
    const bool enabled_now = rt->enabled_atomic.load(std::memory_order_acquire);
    if (!enabled_now && rt->native_mnk_runner_detected) {
        if (rt->menu_ext != nullptr) {
            if (rt->menu_refresh_needed.load(std::memory_order_acquire) &&
                rt->menu_refresh_needed.exchange(false, std::memory_order_acq_rel)) {
                rebuild_vise_menu_items(*rt);
            }
            if (rt->status_dump_requested.load(std::memory_order_acquire) &&
                rt->status_dump_requested.exchange(false, std::memory_order_acq_rel)) {
                log_status_snapshot(*rt);
            }
            return;
        }
        const uint64_t tick = rt->tick_counter.fetch_add(1u, std::memory_order_relaxed) + 1u;
        const bool menu_probe = (tick <= 300u) ? ((tick % 30u) == 0u) : ((tick % 120u) == 0u);
        if (menu_probe) {
            try_attach_vise_menu(*rt);
        }
        if (rt->status_dump_requested.load(std::memory_order_acquire) &&
            rt->status_dump_requested.exchange(false, std::memory_order_acq_rel)) {
            log_status_snapshot(*rt);
        }
        return;
    }

    const uint64_t tick = rt->tick_counter.fetch_add(1u, std::memory_order_relaxed) + 1u;
    const bool probe_slot = (tick <= 300u) ? ((tick % 30u) == 0u) : ((tick % 60u) == 0u);
#ifdef _WIN32
    const bool poll_active = rt->poll_running.load(std::memory_order_acquire);
#else
    const bool poll_active = false;
#endif
    // If the user just opted in from native standby, attach bridges immediately instead of waiting.
    const bool want_bridge_probe = probe_slot || (enabled_now && !poll_active);

    // Retry xinput1_4 / SDL3 virtual pad bridge attachment if loaded lazily while poll thread is standby.
    if (!rt->bridge.available() && want_bridge_probe) {
        if (rt->bridge.attach()) {
#ifdef _WIN32
            start_poll_thread(*rt);
#endif
            rt->menu_refresh_needed.store(true, std::memory_order_release);
            log_msg(rt->host, VISE_LOG_INFO, "[vise-mnk] attached to xinput1_4 virtual pad bridge");
        }
    }
    if (!rt->sdl_bridge.available() && want_bridge_probe) {
        if (!poll_active && rt->sdl_bridge.try_attach()) {
#ifdef _WIN32
            start_poll_thread(*rt);
#endif
            log_sdl3_attached_once(*rt);
        }
    }
#ifdef _WIN32
    if (enabled_now && !rt->poll_running.load(std::memory_order_acquire) &&
        (rt->bridge.available() || rt->sdl_bridge.available())) {
        start_poll_thread(*rt);
    }
#endif

    // Retry vise-menu extension registration if vise-mnk loaded before vise-menu.
    if (rt->menu_ext == nullptr && probe_slot) {
        try_attach_vise_menu(*rt);
    }
    const bool core_menu_api = rt->has_core_menu_open_api.load(std::memory_order_relaxed);
#ifdef _WIN32
    // Avoid acquiring LdrpLoaderLock via GetModuleHandleW on every frame; verify module
    // liveness on the probe cadence or when menu_query fallback is actively needed.
    if (rt->menu_query != nullptr && (probe_slot || !core_menu_api) &&
        (rt->menu_module == nullptr || GetModuleHandleW(L"vise-menu.asi") != rt->menu_module)) {
        clear_vise_menu_handles(*rt);
        rt->menu_query = nullptr;
    }
#endif
    if (!core_menu_api) {
        rt->menu_reported_open.store(vise_mnk::menu_ext_reports_open(rt->menu_query),
                                     std::memory_order_release);
    } else if (rt->menu_reported_open.load(std::memory_order_relaxed)) {
        rt->menu_reported_open.store(false, std::memory_order_release);
    }

    // Keep live status row and numeric values synchronized in vise-menu without per-frame churn.
    if (rt->menu_ext != nullptr) {
        bool should_rebuild = rt->menu_refresh_needed.load(std::memory_order_acquire) &&
                              rt->menu_refresh_needed.exchange(false, std::memory_order_acq_rel);
        if (!should_rebuild && (tick % 15u) == 0u) {
            const auto cfg = snapshot_config(*rt);
            const std::string cur_status = format_menu_status_label(*rt, cfg);
            if (cur_status != rt->last_menu_status_label) {
                should_rebuild = true;
            }
        }
        if (should_rebuild) {
            rebuild_vise_menu_items(*rt);
        }
    }

    if (rt->status_dump_requested.load(std::memory_order_acquire) &&
        rt->status_dump_requested.exchange(false, std::memory_order_acq_rel)) {
        log_status_snapshot(*rt);
    }
}

} // namespace

VISE_PLUGIN_ENTRY(const vise_host_api_v1* host, vise_plugin_info_v1* info) {
    try {
        vise::Host api(host);
        if (const auto st = api.check(); st != VISE_OK) {
            return st;
        }
        if (const auto st = vise::fill_info(info, "vise-mnk", "0.2.0", "VISE"); st != VISE_OK) {
            return st;
        }

        if (g_rt) {
            auto prev = std::move(g_rt);
            prev->shutting_down.store(true, std::memory_order_release);
            if (prev->host != nullptr && vise_handle_valid(prev->tick_handle)) {
                vise::Host(prev->host).unregister_tick(prev->tick_handle);
                prev->tick_handle = {};
            }
            detach_vise_menu(*prev);
#ifdef _WIN32
            // The poll thread releases a clip it owns before it exits.
            // ClipCursor(nullptr) here would unlock the runner's own F6 capture.
            stop_poll_thread(*prev);
#endif
            prev->sdl_bridge.detach();
            prev->bridge.detach();
        }

        auto rt = std::make_unique<MnkRuntime>();
        rt->host = host;
#ifdef _WIN32
        rt->plugin_dir = current_module_dir();
#else
        rt->plugin_dir = std::filesystem::current_path();
#endif
        rt->base_dir = vise_mnk::resolve_base_dir(rt->plugin_dir);
        rt->config_path = rt->plugin_dir / "vise-mnk.ini";

        bool found_cfg = false;
        bool enabled_explicit = false;
        rt->config = vise_mnk::load_config_file(rt->config_path, &found_cfg, &enabled_explicit);
        if (!found_cfg) {
            const auto alt_cfg = rt->base_dir / "vise-mnk.ini";
            rt->config = vise_mnk::load_config_file(alt_cfg, &found_cfg, &enabled_explicit);
            if (found_cfg) {
                rt->config_path = alt_cfg;
            }
        }

        // Detect runners that already provide native 1:1 PC mouse & keyboard
        // (LarpCity, CNF-Larp, LARPSLOP, VODKA, VictoryBogdy, Tequila, NERR, PengVIn)
        // and start in standby with zero Raw Input registration unless the user
        // explicitly set `enabled = 1` or `force_enable = 1` in vise-mnk.ini.
        std::string host_exe_name;
        std::string host_exe_full;
        std::string module_names;
        std::string directory_hints;
        bool has_larp_env = false;
        bool has_controls_ini = false;
        bool has_bindings_ini = false;
        bool has_native_mnk_marker = false;
#ifdef _WIN32
        {
            wchar_t exe_buf[MAX_PATH * 4]{};
            const DWORD exe_len = GetModuleFileNameW(nullptr, exe_buf, static_cast<DWORD>(std::size(exe_buf)));
            if (exe_len > 0u && exe_len < std::size(exe_buf)) {
                const std::filesystem::path exe_path(exe_buf);
                host_exe_name = vise_mnk::utf8_filename(exe_path);
                host_exe_full = vise_mnk::utf8_path(exe_path);
                directory_hints = vise_mnk::native_mnk_directory_hints(exe_path);
                const auto exe_dir = exe_path.parent_path();
                auto absorb_markers = [&](const std::filesystem::path& dir) {
                    const vise_mnk::NativeMnkMarkerHits hits = vise_mnk::scan_native_mnk_markers(dir);
                    has_bindings_ini = has_bindings_ini || hits.has_bindings_ini;
                    has_controls_ini = has_controls_ini || hits.has_controls_ini;
                    has_native_mnk_marker = has_native_mnk_marker || hits.has_native_mnk_marker;
                };
                absorb_markers(exe_dir);
                absorb_markers(exe_dir.parent_path());
                absorb_markers(rt->base_dir);
                const std::string base_hints = vise_mnk::native_mnk_directory_hints(rt->base_dir);
                if (!base_hints.empty()) {
                    if (!directory_hints.empty()) {
                        directory_hints.push_back('\n');
                    }
                    directory_hints += base_hints;
                }
            }
            try {
                module_names = collect_process_module_names();
            } catch (...) {
                module_names.clear();
            }
            static constexpr const wchar_t* kLarpEnvVars[] = {
                L"LARP_MOUSE_CAMERA",
                L"LARP_PROMPTS",
                L"LARP_CONTROLS",
                L"LARP_CONTROLS_INI",
                L"LARP_CACHE_DIR",
            };
            for (const wchar_t* var : kLarpEnvVars) {
                if (GetEnvironmentVariableW(var, nullptr, 0u) > 0u) {
                    has_larp_env = true;
                    break;
                }
            }
        }
#endif
        const std::string& exe_for_probe = host_exe_full.empty() ? host_exe_name : host_exe_full;
        const vise_mnk::NativeMnkRunnerProbe runner_probe{
            exe_for_probe,
            has_larp_env,
            has_controls_ini,
            module_names,
            directory_hints,
            has_bindings_ini,
            has_native_mnk_marker,
        };
        const char* native_reason = nullptr;
        if (vise_mnk::should_auto_standby_for_native_runner(
                enabled_explicit && rt->config.enabled, runner_probe, &native_reason)) {
            rt->config.enabled = false;
            rt->config.mouse_look_on_start = false;
            rt->native_mnk_runner_detected = true;
            rt->native_mnk_runner_reason = native_reason;
        } else if (native_reason != nullptr) {
            rt->native_mnk_runner_detected = true;
            rt->native_mnk_runner_reason = native_reason;
        }

        rt->enabled_atomic.store(rt->config.enabled, std::memory_order_release);
        rt->has_core_menu_open_api.store(
            host != nullptr &&
                host->size >= offsetof(vise_host_api_v1, is_menu_open) + sizeof(host->is_menu_open) &&
                host->is_menu_open != nullptr,
            std::memory_order_release);
        rt->mouse_look_desired.store(
            rt->config.enabled && rt->config.mouse_look_on_start,
            std::memory_order_release);

        const bool native_standby = !rt->config.enabled && rt->native_mnk_runner_detected;
        if (native_standby) {
            const std::string runner = host_exe_name.empty() ? "unknown executable" : host_exe_name;
            log_msg(rt->host, VISE_LOG_INFO,
                    "[vise-mnk] standby: " + runner + " provides native mouse and keyboard (" +
                    rt->native_mnk_runner_reason +
                    "). Set enabled=1 or force_enable=1 in vise-mnk.ini to opt in.");
        } else {
            const bool bridge_ok = rt->bridge.attach();
            const bool sdl_ok = rt->sdl_bridge.try_attach();
            if (bridge_ok || sdl_ok) {
#ifdef _WIN32
                start_poll_thread(*rt);
#endif
                log_sdl3_attached_once(*rt);
                char buf[360]{};
                std::snprintf(
                    buf,
                    sizeof(buf),
                    "[vise-mnk] active: universal PC MnK -> virtual XInput/SDL3 gamepad "
                    "(enabled=%s, sens=%.2f, aim_mult=%.2f, dz=%.2f, invert_y=%s, F2=Mouse Look, X=Xbox X QTE fix)",
                    rt->config.enabled ? "on" : "off",
                    static_cast<double>(rt->config.sensitivity),
                    static_cast<double>(rt->config.aim_sens_mult),
                    static_cast<double>(rt->config.deadzone_comp),
                    rt->config.invert_y ? "on" : "off");
                log_msg(rt->host, VISE_LOG_INFO, buf);
            } else {
                log_msg(rt->host, VISE_LOG_INFO,
                        "[vise-mnk] xinput1_4 virtual pad bridge not present (standby mode)");
            }
        }

        try_attach_vise_menu(*rt);

        const auto tick_status = api.register_tick(&on_tick, rt.get(), &rt->tick_handle);
        if (tick_status != VISE_OK) {
            rt->shutting_down.store(true, std::memory_order_release);
            detach_vise_menu(*rt);
#ifdef _WIN32
            stop_poll_thread(*rt);
#endif
            rt->sdl_bridge.detach();
            rt->bridge.detach();
            return tick_status;
        }

        g_rt = std::move(rt);
        return VISE_OK;
    } catch (...) {
        return VISE_ERR_INTERNAL;
    }
}

VISE_PLUGIN_SHUTDOWN(const vise_host_api_v1* host) {
    try {
        if (!g_rt) {
            return;
        }
        auto rt = std::move(g_rt);
        rt->shutting_down.store(true, std::memory_order_release);

        const vise_host_api_v1* active_host = (host != nullptr) ? host : rt->host;
        if (active_host != nullptr && vise_handle_valid(rt->tick_handle)) {
            vise::Host(active_host).unregister_tick(rt->tick_handle);
            rt->tick_handle = {};
        }

        detach_vise_menu(*rt);

#ifdef _WIN32
        // Do not call ClipCursor(nullptr) on the way out. Standby never confined
        // the cursor, and a blanket release drops the runner's F6 mouse lock.
        // The poll thread releases only a clip it installed.
        stop_poll_thread(*rt);
#endif
        rt->sdl_bridge.detach();
        rt->bridge.detach();
        log_msg(active_host, VISE_LOG_INFO, "[vise-mnk] unloaded cleanly");
    } catch (...) {
    }
}
