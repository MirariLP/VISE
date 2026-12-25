# VISE C/C++ `.asi` SDK Quickstart

Go from zero to a built, offline-tested GTA VI (`1.0.2.1`) `.asi` plugin with verified native helpers and a live `vise-menu` submenu in five minutes.

For the full ABI specification, C++20 built-in native wrappers, and `1.0.2.1` native tables, see [docs/abi.md](abi.md), [docs/cpp-builtins-sdk.md](cpp-builtins-sdk.md), [docs/natives-abi-1.1.md](natives-abi-1.1.md), and [docs/modding-guide.md](modding-guide.md).

---

## Prerequisites

- **Windows x64:** Visual Studio 2022 (MSVC C11 / C++20) and CMake `>= 3.24`.
- **SDK package:** Download and extract `VISE-Offline-Luau-*-windows-x64.zip` (e.g. to `C:\SDK\VISE-Offline-Luau-0.1.0-windows-x64`). It ships:
  - `include/` — `vise.h` (C11 ABI 1.7), `vise.hpp` (thin C++20 wrapper), `vise_natives.hpp` (1.0.2.1 hash constants), `vise_game.hpp` (header-only C++20 game helpers), and `vise_story.hpp` (1.0.2.1 Story Flow catalog & helpers).
  - `lib/cmake/VISE/` — CMake config exporting `vise::sdk` (C11) and `vise::sdk_cpp` (C++20).
  - `bin/vise-sdk-host.exe` — offline plugin host for testing `.asi` modules without launching GTA VI.
  - `examples/sdk-consumer/` — ready-to-build C11 and C++20 consumer project.

---

## 1. Minimal C11 and C++20 Plugins (ABI 1.7)

Built-in natives you can call once `invoke_native` is live on `1.0.2.1` (see [story-flow.md](story-flow.md) and [luau-cookbook.md](luau-cookbook.md)): `VISE::_SHOW_SUBTITLE` / `_CLEAR_SUBTITLE`, `VISE::_WARDROBE_ITEM_COUNT` / `_WARDROBE_GET_ITEM` / `_WARDROBE_HAS_ITEM` / `_WARDROBE_ADD_ITEM`, and `VISE::_FLOW_IS_RUNNING` / `_FLOW_ACTIVE_COUNT` / `_FLOW_ACTIVE_NODE` / `_FLOW_REFRESH` / `_FLOW_PASS_NODE`. Dynamic text hashes and phone home occupancy are `text_set` / `text_clear` and `phone_screen_state` / `phone_overlay_set` on `vise_gameui_api_v1` ([ui/c-abi.md](ui/c-abi.md)). Luau binds the phone pair as `vise.gameui.phone.screen_state` and `overlay_set`.

Every VISE `.asi` exports two `extern "C"` entry points declared by `VISE_PLUGIN_ENTRY` (`vise_plugin_init`) and `VISE_PLUGIN_SHUTDOWN` (`vise_plugin_shutdown`). Only C types cross the DLL boundary; always verify host compatibility before calling any vtable function.

### Minimal C11 Plugin (`plugin.c`)

```c
#include <vise.h>

#include <string.h>

static struct {
    const vise_host_api_v1 *host;
    vise_handle_t tick;
} g_session;

static vise_str_view_t make_view(const char *text)
{
    const vise_str_view_t v = {text, strlen(text)};
    return v;
}

static void VISE_CALL on_tick(void *user, double dt_seconds)
{
    (void)user;
    if (dt_seconds > 0.0)
        g_session.host->log(g_session.host->ctx, VISE_LOG_INFO, make_view("my-c-mod tick"));
}

VISE_PLUGIN_ENTRY(const vise_host_api_v1 *host, vise_plugin_info_v1 *info)
{
    if (!vise_host_compatible(host))
        return VISE_ERR_ABI_MISMATCH;
    if (!info || !host->log || !host->register_tick || !host->unregister_tick)
        return VISE_ERR_INVALID_ARG;
    if (g_session.host)
        return VISE_ERR_ALREADY_REGISTERED;

    const vise_status_t st = host->register_tick(host->ctx, on_tick, NULL, &g_session.tick);
    if (st != VISE_OK)
        return st;

    *info = (vise_plugin_info_v1){
        sizeof(*info), VISE_ABI_MAJOR, VISE_ABI_MINOR,
        make_view("my-c-mod"), make_view("1.0.0"), make_view("YourName")
    };
    g_session.host = host;
    host->log(host->ctx, VISE_LOG_INFO, make_view("my-c-mod initialized"));
    return VISE_OK;
}

VISE_PLUGIN_SHUTDOWN(const vise_host_api_v1 *host)
{
    if (!g_session.host || host != g_session.host)
        return;
    host->unregister_tick(host->ctx, g_session.tick);
    host->log(host->ctx, VISE_LOG_INFO, make_view("my-c-mod shutdown"));
    g_session.host = NULL;
}
```

### Minimal C++20 Plugin (`plugin.cpp`)

```cpp
#include <vise.hpp>

namespace {

vise::Host g_host(nullptr);
vise_handle_t g_tick{};

void VISE_CALL on_tick(void*, double dt_seconds)
{
    if (dt_seconds > 0.0)
        g_host.log(VISE_LOG_INFO, "my-cpp-mod tick");
}

} // namespace

VISE_PLUGIN_ENTRY(const vise_host_api_v1* host, vise_plugin_info_v1* info)
{
    const vise::Host api(host);
    if (const auto st = api.check(); st != VISE_OK)
        return st;
    if (g_host)
        return VISE_ERR_ALREADY_REGISTERED;
    if (!host->unregister_tick || !api.has_capability("script_tick"))
        return VISE_ERR_NOT_SUPPORTED;
    if (const auto st = vise::fill_info(info, "my-cpp-mod", "1.0.0", "YourName"); st != VISE_OK)
        return st;
    if (const auto st = api.register_tick(on_tick, nullptr, &g_tick); st != VISE_OK)
        return st;

    g_host = api;
    g_host.log(VISE_LOG_INFO, "my-cpp-mod initialized");
    return VISE_OK;
}

VISE_PLUGIN_SHUTDOWN(const vise_host_api_v1* host)
{
    if (g_host.get() != host)
        return;
    (void)g_host.unregister_tick(g_tick);
    g_host.log(VISE_LOG_INFO, "my-cpp-mod shutdown");
    g_host = vise::Host(nullptr);
}
```

---

## 2. Build with `find_package(VISE CONFIG REQUIRED)` & Test Offline

Create a `CMakeLists.txt` next to your plugin source:

```cmake
cmake_minimum_required(VERSION 3.24)
project(MyVisePlugin LANGUAGES C CXX)

find_package(VISE CONFIG REQUIRED)

add_library(my_c_mod MODULE plugin.c)
target_link_libraries(my_c_mod PRIVATE vise::sdk)
target_compile_features(my_c_mod PRIVATE c_std_11)

add_library(my_cpp_mod MODULE plugin.cpp)
target_link_libraries(my_cpp_mod PRIVATE vise::sdk_cpp)

foreach(target IN ITEMS my_c_mod my_cpp_mod)
    set_target_properties(${target} PROPERTIES
        PREFIX ""
        SUFFIX ".asi"
    )
endforeach()
```

Configure, build, and smoke-test against the extracted offline kit **without launching GTA VI**:

```powershell
$kit = 'C:\SDK\VISE-Offline-Luau-0.1.0-windows-x64'

cmake -S . -B build -A x64 `
    "-DCMAKE_PREFIX_PATH=$kit" `
    -DCMAKE_COMPILE_WARNING_AS_ERROR=ON

cmake --build build --config Release --parallel 4

# Run init -> ticks -> shutdown cleanly in the offline host:
& "$kit\bin\vise-sdk-host.exe" .\build\Release\my_cpp_mod.asi
& "$kit\bin\vise-sdk-host.exe" .\build\Release\my_c_mod.asi
```

Expected output from `vise-sdk-host.exe`:

```text
my-cpp-mod initialized
my-cpp-mod tick
my-cpp-mod tick
my-cpp-mod shutdown
VISE SDK host finished.
```

> **Tip:** `vise-sdk-host.exe` exercises ABI handshake (`vise_plugin_init`), `script_tick` dispatch, and clean teardown (`vise_plugin_shutdown`), while reporting `has_natives() == false`. Guard native calls with `if (!inv.ready()) return;` so your plugin stays testable offline.

---

## 3. Calling Verified 1.0.2.1 Natives via `vise::game`

Include `<vise_game.hpp>` (pure header-only C++20, zero `<Windows.h>` dependency) to call binary-verified GTA VI `1.0.2.1` natives without hand-packing script cells or hitting ABI traps:

- **16-byte entity handles** (`vise::NativeHandle`) vs **4-byte `int32_t` blip & camera handles**.
- **Radians** for entity/camera headings and rotations (explicit `*_rad()` / `*_deg()` helpers).
- **16-byte aligned out-buffers** (`alignas(16)` `AlignedVec3` / `NativeHandle`) for SIMD `vmovaps` / `vmovups` stores.
- **Safe entity collision** via 5-cell `Entity::set_entity_collision()` (prefer over `SET_ENTITY_COMPLETELY_DISABLE_COLLISION`, which corrupts physics across repeated toggles).

```cpp
#include <vise_game.hpp>

void run_game_tick(vise::Host host, int32_t& marker_blip)
{
    const vise::game::NativeInvoker inv(host);
    if (!inv.ready())
        return; // Running offline in vise-sdk-host.exe or natives not yet bound.

    const auto player = vise::game::Player::local(inv);
    auto ped = player.ped();
    if (!ped.valid() || ped.is_entity_dead())
        return;

    // 1. Safe 16B-aligned Ground-Z & surface normal probe
    const vise::game::World world(inv);
    const vise::Vec3 pos = ped.coords();
    if (const auto ground = world.get_ground_z_and_normal({pos.x, pos.y, pos.z + 25.0f})) {
        // 2. Minimap blip (4-byte i32 handle + JOAAT32 style/sprite hashes)
        const vise::game::Map map(inv);
        if (marker_blip == 0 || !map.does_blip_exist(marker_blip)) {
            marker_blip = map.add_blip_for_coords(
                vise::game::Map::kBlipStyleDebugPink,
                {pos.x, pos.y, ground->z});
            if (marker_blip != 0) {
                map.set_blip_sprite(marker_blip, vise::game::Map::kBlipCompassNorth, true);
                map.set_blip_scale(marker_blip, 1.25f);
            }
        }
    }

    // 3. Safe entity control (5-cell SET_ENTITY_COLLISION + 3-cell FREEZE_ENTITY_POSITION)
    if (const auto veh = player.current_vehicle(); veh.valid()) {
        veh.set_entity_collision(true, true, false);
        veh.freeze_entity_position(false);
    }
}

void cleanup_mod(vise::Host host, int32_t& marker_blip, vise::NativeHandle& spawned_prop)
{
    const vise::game::NativeInvoker inv(host);
    if (!inv.ready())
        return;

    // Safe 4-byte out-ref zeroing (MAP::REMOVE_BLIP zeroes exactly 4 bytes)
    const vise::game::Map map(inv);
    (void)map.remove_blip(marker_blip); // sets marker_blip = 0

    // Safe 16-byte aligned delete (ENTITY::DELETE_ENTITY zeroes 16 bytes via vmovups)
    (void)vise::game::Entity::delete_entity_safe(inv, spawned_prop, /*claim_mission_entity=*/true);
}
```

---

## 4. Register a Live Submenu in `vise-menu` (`Extensions & Custom Menus`)

You do not need to build a custom D3D11 overlay to add toggles and buttons. `vise-menu.asi` exports an append-only C11 vtable via `vise_menu_get_ext_v1()`. Resolve it at runtime so your plugin still runs cleanly even when `vise-menu.asi` is absent:

```cpp
#include <vise.h>

#include <atomic>
#include <cstdint>

#ifdef _WIN32
#  define WIN32_LEAN_AND_MEAN
#  include <windows.h>
#endif

// C11 extension vtable matching vise-menu.asi (see sdk/examples/custom_menu_plugin.cpp)
extern "C" {
#define VISE_MENU_EXT_ABI_MAJOR 1
#define VISE_MENU_EXT_ABI_MINOR 2

typedef uint64_t vise_menu_ext_handle_t;
typedef void (VISE_CALL *vise_menu_action_fn)(void* user);
typedef void (VISE_CALL *vise_menu_toggle_fn)(void* user, int32_t enabled);
typedef void (VISE_CALL *vise_menu_int_fn)(void* user, int32_t value);
typedef void (VISE_CALL *vise_menu_float_fn)(void* user, float value);

typedef struct vise_menu_ext_v1 {
    uint32_t size;
    uint16_t abi_major;
    uint16_t abi_minor;
    vise_status_t (VISE_CALL *register_submenu)(const char* page_id, const char* title,
                                                const char* description,
                                                vise_menu_ext_handle_t* out_handle);
    vise_status_t (VISE_CALL *unregister_submenu)(vise_menu_ext_handle_t handle);
    vise_status_t (VISE_CALL *register_action)(const char* page_id, const char* label,
                                               const char* description, vise_menu_action_fn fn,
                                               void* user, vise_menu_ext_handle_t* out_handle);
    vise_status_t (VISE_CALL *register_toggle)(const char* page_id, const char* label,
                                               const char* description, int32_t initial_value,
                                               vise_menu_toggle_fn fn, void* user,
                                               vise_menu_ext_handle_t* out_handle);
    vise_status_t (VISE_CALL *unregister_item)(vise_menu_ext_handle_t handle);
    vise_status_t (VISE_CALL *set_toggle_state)(vise_menu_ext_handle_t handle, int32_t enabled);
    /* Appended in menu extension ABI 1.1: 1 while the menu is open, any thread. */
    int32_t (VISE_CALL *is_menu_open)(void);

    /* Appended in ABI 1.2: number, list and heading rows. */
    vise_status_t (VISE_CALL *register_int)(
        const char* page_id, const char* label, const char* description,
        int32_t initial_value, int32_t min_value, int32_t max_value, int32_t step,
        vise_menu_int_fn fn, void* user, vise_menu_ext_handle_t* out_handle);
    vise_status_t (VISE_CALL *register_float)(
        const char* page_id, const char* label, const char* description,
        float initial_value, float min_value, float max_value, float step,
        vise_menu_float_fn fn, void* user, vise_menu_ext_handle_t* out_handle);
    vise_status_t (VISE_CALL *register_list)(
        const char* page_id, const char* label, const char* description,
        const char* const* options, uint32_t option_count, int32_t initial_index,
        vise_menu_int_fn fn, void* user, vise_menu_ext_handle_t* out_handle);
    vise_status_t (VISE_CALL *register_header)(
        const char* page_id, const char* label, vise_menu_ext_handle_t* out_handle);
    vise_status_t (VISE_CALL *set_int)(vise_menu_ext_handle_t handle, int32_t value);
    vise_status_t (VISE_CALL *set_float)(vise_menu_ext_handle_t handle, float value);
    vise_status_t (VISE_CALL *set_list_index)(vise_menu_ext_handle_t handle, int32_t index);

    /* Appended after set_list_index, same ABI 1.2. */
    vise_status_t (VISE_CALL *register_info)(
        const char* page_id, const char* label, const char* text, vise_menu_ext_handle_t* out_handle);
    vise_status_t (VISE_CALL *set_info_text)(vise_menu_ext_handle_t handle, const char* text);
    vise_status_t (VISE_CALL *set_label)(vise_menu_ext_handle_t handle, const char* label);
    vise_status_t (VISE_CALL *set_description)(vise_menu_ext_handle_t handle, const char* description);
    vise_status_t (VISE_CALL *set_visible)(vise_menu_ext_handle_t handle, int32_t visible);
} vise_menu_ext_v1;

typedef const vise_menu_ext_v1* (VISE_CALL *vise_menu_get_ext_v1_fn)(void);
}

static std::atomic<bool> g_feature_enabled{false};
static std::atomic<bool> g_reset_requested{false};
static const vise_menu_ext_v1* g_menu_ext = nullptr;
static vise_menu_ext_handle_t g_submenu = 0, g_toggle = 0, g_action = 0;

// IMPORTANT: Menu callbacks run on the overlay thread.
// Mutate atomics only — invoke game natives inside your script tick callback!
static void VISE_CALL on_toggle(void*, int32_t enabled)
{
    g_feature_enabled.store(enabled != 0, std::memory_order_relaxed);
}

static void VISE_CALL on_reset(void*)
{
    g_reset_requested.store(true, std::memory_order_release);
}

void attach_vise_menu()
{
#ifdef _WIN32
    HMODULE mod = GetModuleHandleW(L"vise-menu.asi");
    if (!mod)
        return;
    auto get_ext = reinterpret_cast<vise_menu_get_ext_v1_fn>(
        GetProcAddress(mod, "vise_menu_get_ext_v1"));
    const vise_menu_ext_v1* ext = get_ext ? get_ext() : nullptr;
    // offsetof, not sizeof: a 1.0 vise-menu (no is_menu_open) is still fine here.
    if (!ext || ext->size < offsetof(vise_menu_ext_v1, is_menu_open) ||
        ext->abi_major != VISE_MENU_EXT_ABI_MAJOR)
        return;

    if (ext->register_submenu("my_cpp_mod", "My C++ Mod",
                              "Controls mounted via vise_menu_ext_v1.", &g_submenu) == VISE_OK) {
        ext->register_toggle("my_cpp_mod", "Enable Feature", "Toggle live feature",
                             0, on_toggle, nullptr, &g_toggle);
        ext->register_action("my_cpp_mod", "Reset", "Reset state on next script tick",
                             on_reset, nullptr, &g_action);
        g_menu_ext = ext;
    }
#endif
}

void detach_vise_menu()
{
    if (!g_menu_ext)
        return;
    if (g_action)  g_menu_ext->unregister_item(g_action);
    if (g_toggle)  g_menu_ext->unregister_item(g_toggle);
    if (g_submenu) g_menu_ext->unregister_submenu(g_submenu);
    g_action = g_toggle = g_submenu = 0;
    g_menu_ext = nullptr;
}
```

### Numbers, lists and headings (menu extension ABI 1.2)

`register_int`, `register_float` and `register_list` add rows the player changes with left and right;
`register_header` adds a heading and `register_info` adds a read-only row with text on the right.
Check that `ext->size` covers a field before calling it, since an older vise-menu has a shorter table.
Values are clamped to the row's range and a list takes 1 to 64 options. `unregister_item` and
`unregister_submenu` remove these rows like any other.

Change a row later from your own code:

| Call | Does |
|---|---|
| `set_int`, `set_float`, `set_list_index` | Set the value of that kind of row. The row's callback is not called. |
| `set_info_text` | Set the text of an info row (up to 120 bytes). |
| `set_label`, `set_description` | Rename any row you registered. The label cannot be empty. |
| `set_visible` | `0` hides a row, anything else shows it. A hidden row keeps its value and handle and still counts towards the 512-item limit. |

The calls return `VISE_ERR_NOT_FOUND` for a handle that is gone or the wrong kind of row, and
`VISE_ERR_INVALID_ARG` for handle `0` or a bad value. The menu picks up changes the next time it
rebuilds the page.

See the complete compilable reference in [`sdk/examples/custom_menu_plugin.cpp`](../sdk/examples/custom_menu_plugin.cpp), including lazy retry if `vise-menu.asi` loads after your plugin.

---

## 5. Packaging a `.asi` for VISE / Ignition

1. **Build in Release x64** (`--config Release`) with the `.asi` suffix and no `lib` prefix.
2. **Verify exports** — only `vise_plugin_init` and `vise_plugin_shutdown` need to be exported:
   ```powershell
   dumpbin /exports .\build\Release\my_cpp_mod.asi
   ```
3. **Run the offline host check** (`vise-sdk-host.exe my_cpp_mod.asi`) to confirm clean init, tick, and shutdown with exit code `0`.
4. **Install into `plugins/`:** drop your compiled module at:
   ```text
   <GTA VI / Ignition install root>/
     plugins/
       my_cpp_mod.asi
   ```
   VISE loads every `plugins/*.asi` automatically on startup; if `vise-menu.asi` is present, your registered submenu appears under **Extensions & Custom Menus**.
