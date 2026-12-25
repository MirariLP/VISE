#pragma once

// Tracked async entity spawning for GTA VI 1.0.2.1 (#435):
//
// Keeps VISE::_CREATE_PED, VISE::_CREATE_VEHICLE, and VISE::_CREATE_OBJECT
// unchanged while adding request-tracked variants that return the exact 16-byte
// scrGuid entity handle once the game's async spawn task completes:
//
//   VISE::_CREATE_PED_TRACKED     (u64,v3,f32->u32)      -> request id (0 = refused)
//   VISE::_CREATE_VEHICLE_TRACKED (u64,v3,f32->u32)      -> request id (0 = refused)
//   VISE::_CREATE_OBJECT_TRACKED  (u64,v3[,b]->u32)      -> request id (0 = refused)
//   VISE::_CREATE_RESULT          (u32->i32,h)           -> (state, entity handle)
//   VISE::_CREATE_RELEASE         (u32->b or u32->)      -> drops id without deleting entity
//
// State values returned by VISE::_CREATE_RESULT:
//   0 = unknown / invalid / already released
//   1 = pending (async spawn in flight)
//   2 = ready   (second return value is the created 16-byte entity handle)
//   3 = failed  (game refused or failed the spawn)
//
// Guarantees:
//   - Script thread only (thread_ready() must hold).
//   - Request IDs are non-zero u32 values and are never reused while held by a caller.
//   - VISE::_CREATE_RELEASE drops the request ID without deleting the entity; if the
//     underlying GC task is still running, VISE retains the pin privately until the
//     game completes it and unpins it cleanly.
//   - Stopping the runtime refuses new spawns and drains active pins cleanly.

#include <vise.h>
#include <vise/fault_guard.hpp>
#include <vise/native_registry.hpp>
#include <vise/spawn_intercept.hpp>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>

namespace vise::core {

inline constexpr uint64_t tracked_ped_spawn_native_hash = 0x5649534554525031ull;     // "VISETRP1"
inline constexpr const char* tracked_ped_spawn_native_name = "VISE::_CREATE_PED_TRACKED";
inline constexpr uint32_t tracked_ped_spawn_native_args = 4u; // model + v3 (2 cells) + heading

inline constexpr uint64_t tracked_vehicle_spawn_native_hash = 0x5649534554525631ull; // "VISETRV1"
inline constexpr const char* tracked_vehicle_spawn_native_name = "VISE::_CREATE_VEHICLE_TRACKED";
inline constexpr uint32_t tracked_vehicle_spawn_native_args = 4u; // model + v3 (2 cells) + heading

inline constexpr uint64_t tracked_object_spawn_native_hash = 0x5649534554524F31ull;  // "VISETRO1"
inline constexpr const char* tracked_object_spawn_native_name = "VISE::_CREATE_OBJECT_TRACKED";
inline constexpr uint32_t tracked_object_spawn_native_min_args = 3u; // model + v3 (+ optional dynamic)

inline constexpr uint64_t tracked_spawn_result_native_hash = 0x5649534554525231ull;  // "VISETRR1"
inline constexpr const char* tracked_spawn_result_native_name = "VISE::_CREATE_RESULT";

inline constexpr uint64_t tracked_spawn_release_native_hash = 0x5649534554525831ull; // "VISETRX1"
inline constexpr const char* tracked_spawn_release_native_name = "VISE::_CREATE_RELEASE";

inline constexpr std::size_t tracked_spawn_capacity = 64u;

enum class TrackedSpawnState : int32_t {
    unknown = 0,
    pending = 1,
    ready = 2,
    failed = 3,
};

struct TrackedSpawnTaskProbe {
    bool finished = false;
    bool succeeded = false;
    uint64_t handle_lo = 0u;
    uint64_t handle_hi = 0u;
};

struct TrackedSpawnCall {
    uint64_t* args;
    uint64_t* result;
    int32_t arg_count;
    int32_t reserved;
};

struct TrackedSpawnNative {
    struct Slot {
        uint32_t id = 0u;
        TrackedSpawnState state = TrackedSpawnState::unknown;
        bool occupied = false;
        bool detached = false;
        bool pinned = false;
        uint64_t handle_lo = 0u;
        uint64_t handle_hi = 0u;
        std::array<uint32_t, 4> holder_words{};
        uintptr_t collector = 0u;
    };

    // Game STREAMING::REQUEST_MODEL and optional STREAMING::HAS_MODEL_LOADED
    // native handlers (optional in offline tests).
    void* request_model = nullptr;
    void* has_model_loaded = nullptr;
    // Production native dispatcher used for PED::_CREATE_PED_OUTFIT_VARIANT,
    // VEHICLE::_CREATE_VEHICLE_FROM_SETUP_ASYNC, and OBJECT::CREATE_OBJECT_NO_OFFSET.
    NativeRegistry* natives = nullptr;
    uint32_t (*find_ped_task_token)() noexcept = nullptr;
    uint32_t (*find_vehicle_task_token)() noexcept = nullptr;
    uint32_t (*find_object_task_token)() noexcept = nullptr;
    bool (*thread_ready)() noexcept = nullptr;
    void (*pin_task)(void* holder, void* task) = nullptr;
    void (*unpin_task)(void* holder, void* unused) = nullptr;
    uintptr_t (*collector)() noexcept = nullptr;
    bool (*probe_task)(uintptr_t collector, uint32_t strong_handle,
                       TrackedSpawnTaskProbe& out) noexcept = nullptr;
    void (*on_fault)(const char* step, const void* target,
                     const FaultReport& report) noexcept = nullptr;
    SpawnInterceptor* interceptor = nullptr;

    std::atomic<bool> stopping{false};
    std::atomic<std::size_t> pending{0u};
    std::atomic<bool> disabled{false};

    std::array<Slot, tracked_spawn_capacity> slots{};
    uint64_t live_mask = 0u;
    uint32_t next_id = 0u;
    uint8_t hot_cursor = 0u;
    std::array<uint64_t, 16> hot_models{};
};

void collect_tracked_spawns(TrackedSpawnNative& native) noexcept;
void release_all_tracked_spawns(TrackedSpawnNative& native) noexcept;

vise_status_t tracked_ped_spawn_native(void* user, NativeCallContext& ctx) noexcept;
vise_status_t tracked_vehicle_spawn_native(void* user, NativeCallContext& ctx) noexcept;
vise_status_t tracked_object_spawn_native(void* user, NativeCallContext& ctx) noexcept;
vise_status_t tracked_spawn_result_native(void* user, NativeCallContext& ctx) noexcept;
vise_status_t tracked_spawn_release_native(void* user, NativeCallContext& ctx) noexcept;

vise_status_t register_tracked_spawn_natives(NativeRegistry& registry,
                                             TrackedSpawnNative& native);

} // namespace vise::core
