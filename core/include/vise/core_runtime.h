#ifndef VISE_CORE_RUNTIME_H
#define VISE_CORE_RUNTIME_H

/*
 * VISE core runtime C entry points for proxy adapters and host harnesses.
 */

#include <stddef.h>
#include <stdint.h>
#include <wchar.h>

#include <vise.h>

#ifdef __cplusplus
extern "C" {
#endif

#if defined(_WIN32)
#  ifdef VISE_BUILDING_CORE_DLL
#    define VISE_CORE_API __declspec(dllexport)
#  else
#    define VISE_CORE_API __declspec(dllimport)
#  endif
#else
#  if defined(__GNUC__) || defined(__clang__)
#    define VISE_CORE_API __attribute__((visibility("default")))
#  else
#    define VISE_CORE_API
#  endif
#endif

typedef enum vise_core_state {
    VISE_CORE_STOPPED = 0,
    VISE_CORE_WAITING_FOR_IMAGE = 1,
    VISE_CORE_ACTIVE = 2,
    VISE_CORE_FAILED = 3
} vise_core_state_t;

#define VISE_CORE_STATUS_INFO_V1_SIZE 24u

typedef struct vise_core_status_info {
    uint32_t size;
    int32_t state;
    uint32_t loaded_plugins;
    uint32_t failed_plugins;
    uint64_t matched_image_base;
    uint64_t tick_count;
    uint32_t luau_watch_active;
    uint32_t reserved;
} vise_core_status_info_t;

/* Starts the core runtime asynchronously using root_dir (or the directory of
 * vise_core.dll when root_dir is NULL or empty). Idempotent; returns 1 when
 * started or already running, 0 on error. */
VISE_CORE_API int VISE_CALL vise_core_bootstrap(const wchar_t* root_dir);

/* Optional Windows loader handoff, before bootstrap or while waiting for an
 * image. The worker validates the hint against loaded profiles before use.
 * NULL/zero clears the hint. The loader keeps the mapping alive. */
#ifdef _WIN32
VISE_CORE_API void VISE_CALL vise_core_set_game_image(const void* image_base, uint64_t image_size);
#endif

/* UTF-8 variant of vise_core_bootstrap(). Starts the core runtime
 * asynchronously using a non-empty UTF-8 root_dir directly. When root_dir is
 * NULL or empty, Windows uses the directory of vise_core.dll, whereas the
 * Linux preload runtime resolves VISE_ROOT_DIR first, then the core module
 * directory, falling back to the current working directory if unavailable.
 * Idempotent; returns 1 when started or already running, 0 on error. */
VISE_CORE_API int VISE_CALL vise_core_bootstrap_utf8(const char* root_dir);

/* Signals shutdown, waits for the worker thread to unload plugins and exit,
 * resets state to VISE_CORE_STOPPED, and closes the runtime log file.
 * Safe to call multiple times; must be called outside the OS loader lock. */
VISE_CORE_API void VISE_CALL vise_core_shutdown(void);

/* Writes a lock-free snapshot of the current runtime state into out_status.
 * Caller must initialize out_status->size >= VISE_CORE_STATUS_INFO_V1_SIZE (24)
 * (passing either the legacy 24-byte size or sizeof(vise_core_status_info_t)).
 * Copies up to min(out_status->size, sizeof(*out_status)) bytes and updates
 * out_status->size to the number of bytes written.
 * Returns 1 on success, 0 on invalid argument or insufficient size. */
VISE_CORE_API int VISE_CALL vise_core_get_status(vise_core_status_info_t* out_status);

/* Queues a native plugin reload on the runtime worker. Pass a UTF-8 filename,
 * stem, or path, or NULL to reload all eligible plugins. The return value
 * indicates whether the request was queued. Results are written to vise.log. */
VISE_CORE_API int VISE_CALL vise_core_reload_plugin(const char* name_or_path);

/* Snapshot of eligible native plugins, including quarantined generations. */
VISE_CORE_API uint32_t VISE_CALL vise_core_get_reloadable_plugin_count(void);

/* Copies the host's ImGui/Canvas UI draw bridge (ViseUiDrawBridge) into
 * `out_bridge` up to `bridge_size` bytes. Returns 1 on success, 0 on error. */
VISE_CORE_API int VISE_CALL vise_core_get_ui_bridge(void* out_bridge, uint32_t bridge_size);

/* Copies the game UI table (vise_gameui_api_v1, <vise/game_ui.hpp>) that
 * vise-luau.asi receives into `out_api`, up to `api_size` bytes; the copy's
 * `size` field is the number of bytes written, so check
 * size >= offsetof(field) + sizeof(field) before calling an appended field.
 * Returns 1 once the core has published the table for the matched build (the
 * table's `available` and `status` tell which surfaces were verified), 0 before
 * that or on an invalid argument. The functions keep the threading rules
 * documented in game_ui.hpp. A native caller releases what it added (prompts,
 * rows, pictures, apps) from its script fiber: vise_plugin_shutdown runs on
 * the worker thread, where the game-thread removals answer
 * VISE_ERR_UNAVAILABLE. */
VISE_CORE_API int VISE_CALL vise_core_get_gameui_api(void* out_api, uint32_t api_size);

#ifdef _WIN32
/* Optional script-thread export for native map renderers. The caller must
 * hold the base name through map_sprite_add. On success, record points to
 * the immutable primary record and key identifies its secondary record.
 * Neither output confers a hold. See docs/ui/map.md for lifetime and limits. */
struct vise_gameui_map_sprite_v1;
VISE_CORE_API vise_status_t VISE_CALL vise_world_map_variant_v1(
    const struct vise_gameui_map_sprite_v1* sprite, uint32_t* key, const void** record);
#endif

/* Reports whether a VISE overlay/menu is currently open and capturing input. */
VISE_CORE_API void VISE_CALL vise_core_set_menu_open(int32_t open);

#ifdef __cplusplus
}
#endif

#endif /* VISE_CORE_RUNTIME_H */
