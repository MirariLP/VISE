#include <vise/tracked_spawn.hpp>

#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace vise::core {
namespace {

constexpr uint64_t kCreatePedOutfitVariantHash = 0x84FAC91ED5FE7B56ull;
constexpr uint64_t kCreateVehicleFromSetupAsyncHash = 0xE964952958DEF7B3ull;
constexpr uint64_t kCreateObjectNoOffsetHash = 0xB5D931480F975EE7ull;

constexpr float kSpawnCoordLimitXY = 32768.0f;
constexpr float kSpawnCoordLimitZ = 2700.0f;

using GameNativeHandler = void (*)(TrackedSpawnCall*);

float pos_x(uint64_t lo) noexcept
{
    return std::bit_cast<float>(static_cast<uint32_t>(lo));
}

float pos_y(uint64_t lo) noexcept
{
    return std::bit_cast<float>(static_cast<uint32_t>(lo >> 32u));
}

float pos_z(uint64_t hi) noexcept
{
    return std::bit_cast<float>(static_cast<uint32_t>(hi));
}

struct HandlerCall {
    GameNativeHandler handler = nullptr;
    TrackedSpawnCall ctx{};
};

void call_handler_thunk(void* user)
{
    auto& call = *static_cast<HandlerCall*>(user);
    call.handler(&call.ctx);
}

struct PinCall {
    void (*fn)(void*, void*) = nullptr;
    void* holder = nullptr;
    void* task = nullptr;
};

void pin_thunk(void* user)
{
    auto& call = *static_cast<PinCall*>(user);
    call.fn(call.holder, call.task);
}

bool model_is_hot(const TrackedSpawnNative& native, uint64_t model) noexcept
{
    for (const uint64_t cached : native.hot_models) {
        if (cached == model)
            return true;
    }
    return false;
}

void remember_model(TrackedSpawnNative& native, uint64_t model) noexcept
{
    native.hot_models[native.hot_cursor % native.hot_models.size()] = model;
    native.hot_cursor = static_cast<uint8_t>((native.hot_cursor + 1u) % native.hot_models.size());
}

void forget_model(TrackedSpawnNative& native, uint64_t model) noexcept
{
    for (uint64_t& cached : native.hot_models) {
        if (cached == model)
            cached = 0u;
    }
}

bool request_model_if_needed(TrackedSpawnNative& native, uint64_t model) noexcept
{
    if (!native.request_model)
        return true;
    alignas(32) uint64_t arg_cells[4]{model, 0u, 0u, 0u};
    alignas(32) uint64_t result_cells[16]{};
    if (native.has_model_loaded) {
        HandlerCall loaded_call{
            reinterpret_cast<GameNativeHandler>(native.has_model_loaded),
            TrackedSpawnCall{arg_cells, result_cells, 1, 0},
        };
        const FaultReport report = invoke_guarded(call_handler_thunk, &loaded_call);
        if (report.faulted) {
            if (native.on_fault)
                native.on_fault("has_model_loaded", native.has_model_loaded, report);
            native.disabled.store(true, std::memory_order_release);
            return false;
        }
        if ((result_cells[0] & 0xFFu) != 0u) {
            forget_model(native, model);
            return true;
        }
        result_cells[0] = 0u;
    }
    if (model_is_hot(native, model))
        return true;
    HandlerCall call{
        reinterpret_cast<GameNativeHandler>(native.request_model),
        TrackedSpawnCall{arg_cells, result_cells, 1, 0},
    };
    const FaultReport report = invoke_guarded(call_handler_thunk, &call);
    if (report.faulted) {
        if (native.on_fault)
            native.on_fault("request_model", native.request_model, report);
        native.disabled.store(true, std::memory_order_release);
        return false;
    }
    remember_model(native, model);
    return true;
}

void collect_tracked_spawns_with_owner(TrackedSpawnNative& native, uintptr_t owner) noexcept
{
    if (owner == 0u || native.live_mask == 0u || !native.probe_task)
        return;

    uint64_t mask = native.live_mask;
    while (mask != 0u) {
        const unsigned bit = static_cast<unsigned>(std::countr_zero(mask));
        mask &= mask - 1u;
        if (bit >= native.slots.size())
            break;
        auto& slot = native.slots[bit];
        if (!slot.occupied || slot.collector != owner)
            continue;

        TrackedSpawnTaskProbe probe{};
        if (!native.probe_task(owner, slot.holder_words[0], probe) || !probe.finished)
            continue;

        bool unpin_faulted = false;
        if (slot.pinned && native.unpin_task) {
            PinCall call{native.unpin_task, slot.holder_words.data(), nullptr};
            const FaultReport report = invoke_guarded(pin_thunk, &call);
            if (report.faulted) {
                unpin_faulted = true;
                native.disabled.store(true, std::memory_order_release);
                if (native.on_fault) {
                    native.on_fault("unpin_task",
                                    reinterpret_cast<const void*>(native.unpin_task), report);
                }
            }
        }

        native.live_mask &= ~(uint64_t{1} << bit);
        native.pending.fetch_sub(1u, std::memory_order_release);
        slot.pinned = false;
        slot.collector = 0u;
        slot.holder_words = {};

        if (slot.detached) {
            slot = {};
        } else if (!unpin_faulted && probe.succeeded &&
                   (probe.handle_lo != 0u || probe.handle_hi != 0u)) {
            slot.state = TrackedSpawnState::ready;
            slot.handle_lo = probe.handle_lo;
            slot.handle_hi = probe.handle_hi;
        } else {
            slot.state = TrackedSpawnState::failed;
            slot.handle_lo = 0u;
            slot.handle_hi = 0u;
        }

        if (unpin_faulted)
            return;
    }
}

bool id_in_use(const TrackedSpawnNative& native, uint32_t id) noexcept
{
    if (id == 0u)
        return true;
    for (const auto& slot : native.slots) {
        if (slot.occupied && !slot.detached && slot.id == id)
            return true;
    }
    return false;
}

uint32_t allocate_request_id(TrackedSpawnNative& native) noexcept
{
    uint32_t candidate = native.next_id;
    for (std::size_t tries = 0u; tries <= tracked_spawn_capacity + 1u; ++tries) {
        ++candidate;
        if (candidate == 0u)
            candidate = 1u;
        if (!id_in_use(native, candidate)) {
            native.next_id = candidate;
            return candidate;
        }
    }
    return 0u;
}

std::size_t find_free_slot(const TrackedSpawnNative& native) noexcept
{
    for (std::size_t i = 0u; i < native.slots.size(); ++i) {
        if (!native.slots[i].occupied)
            return i;
    }
    return tracked_spawn_capacity;
}

TrackedSpawnNative::Slot* find_active_slot(TrackedSpawnNative& native, uint32_t id) noexcept
{
    if (id == 0u)
        return nullptr;
    for (auto& slot : native.slots) {
        if (slot.occupied && !slot.detached && slot.id == id)
            return &slot;
    }
    return nullptr;
}

bool pin_slot_task(TrackedSpawnNative& native, std::size_t slot_index, uintptr_t owner,
                   uint64_t task) noexcept
{
    auto& slot = native.slots[slot_index];
    if (!native.pin_task || !native.unpin_task || !native.probe_task || owner == 0u) {
        // Offline/test host without GC task pinning: leave pending for synthetic tests
        // or treat task pointer directly if caller injected a probe without pin_task.
        if (native.probe_task && owner != 0u) {
            slot.holder_words[0] = static_cast<uint32_t>(task);
            slot.collector = owner;
            slot.pinned = false;
            native.live_mask |= (uint64_t{1} << static_cast<unsigned>(slot_index));
            native.pending.fetch_add(1u, std::memory_order_release);
            return true;
        }
        return false;
    }
    if (task < 0x10000u)
        return false;
    PinCall call{native.pin_task, slot.holder_words.data(),
                 reinterpret_cast<void*>(static_cast<uintptr_t>(task))};
    const FaultReport report = invoke_guarded(pin_thunk, &call);
    if (report.faulted) {
        if (native.on_fault)
            native.on_fault("pin_task", reinterpret_cast<const void*>(native.pin_task), report);
        native.disabled.store(true, std::memory_order_release);
        return false;
    }
    if (slot.holder_words[0] == 0u)
        return false;
    slot.collector = owner;
    slot.pinned = true;
    native.live_mask |= (uint64_t{1} << static_cast<unsigned>(slot_index));
    native.pending.fetch_add(1u, std::memory_order_release);
    return true;
}

bool prepare_tracked_submit(TrackedSpawnNative& native, std::size_t& out_slot_index,
                            uintptr_t& out_owner) noexcept
{
    if (native.stopping.load(std::memory_order_acquire) ||
        native.disabled.load(std::memory_order_acquire)) {
        if (native.live_mask != 0u && native.collector && native.probe_task)
            collect_tracked_spawns_with_owner(native, native.collector());
        return false;
    }
    out_owner = native.collector ? native.collector() : 0u;
    if (out_owner != 0u && native.live_mask != 0u && native.probe_task) {
        collect_tracked_spawns_with_owner(native, out_owner);
        if (native.stopping.load(std::memory_order_acquire) ||
            native.disabled.load(std::memory_order_acquire))
            return false;
    }
    if (!native.natives)
        return false;
    if (out_owner == 0u || !native.probe_task)
        return false;
    if (native.unpin_task && !native.pin_task)
        return false;
    out_slot_index = find_free_slot(native);
    return out_slot_index < tracked_spawn_capacity;
}

uint32_t finish_tracked_submit(TrackedSpawnNative& native, std::size_t slot_index,
                               uintptr_t owner, uint64_t task) noexcept
{
    if (task == 0u)
        return 0u;
    auto& slot = native.slots[slot_index];
    slot = {};
    if (!pin_slot_task(native, slot_index, owner, task)) {
        slot = {};
        return 0u;
    }
    const uint32_t id = allocate_request_id(native);
    if (id == 0u) {
        // Should be unreachable while a free slot existed, but keep pin alive if it happened.
        slot.occupied = true;
        slot.detached = true;
        slot.state = TrackedSpawnState::pending;
        return 0u;
    }
    slot.id = id;
    slot.occupied = true;
    slot.detached = false;
    slot.state = TrackedSpawnState::pending;
    return id;
}

} // namespace

void collect_tracked_spawns(TrackedSpawnNative& native) noexcept
{
    if (native.live_mask == 0u || !native.thread_ready || !native.thread_ready() ||
        !native.collector || !native.probe_task)
        return;
    collect_tracked_spawns_with_owner(native, native.collector());
}

void release_all_tracked_spawns(TrackedSpawnNative& native) noexcept
{
    collect_tracked_spawns(native);
    for (std::size_t i = 0u; i < native.slots.size(); ++i) {
        auto& slot = native.slots[i];
        if (!slot.occupied)
            continue;
        if ((native.live_mask & (uint64_t{1} << static_cast<unsigned>(i))) != 0u) {
            slot.detached = true;
            slot.id = 0u;
        } else {
            slot = {};
        }
    }
}

vise_status_t tracked_ped_spawn_native(void* user, NativeCallContext& ctx) noexcept
{
    auto* const native_ptr = static_cast<TrackedSpawnNative*>(user);
    if (!native_ptr)
        return VISE_ERR_INTERNAL;
    auto& native = *native_ptr;
    if (native.disabled.load(std::memory_order_acquire))
        return VISE_ERR_UNAVAILABLE;
    if (!native.thread_ready || !native.thread_ready())
        return VISE_ERR_UNAVAILABLE;
    if (!native.natives || !native.find_ped_task_token)
        return VISE_ERR_INTERNAL;
    if (ctx.arg_count < tracked_ped_spawn_native_args)
        return VISE_ERR_INVALID_ARG;

    uint64_t model = ctx.arg_u64(0);
    const uint64_t pos_lo = ctx.arg_u64(1);
    const uint64_t pos_hi = ctx.arg_u64(2);
    const float heading = ctx.arg_f32(3);
    const float x = pos_x(pos_lo);
    const float y = pos_y(pos_lo);
    const float z = pos_z(pos_hi);
    if (model == 0u || !std::isfinite(x) || !std::isfinite(y) ||
        !std::isfinite(z) || !std::isfinite(heading)) {
        return VISE_ERR_INVALID_ARG;
    }
    if (std::fabs(x) >= kSpawnCoordLimitXY || std::fabs(y) >= kSpawnCoordLimitXY) {
        ctx.set_return_u64(0u);
        return VISE_OK;
    }

    if (native.interceptor) {
        SpawnRequest req{};
        req.kind = SpawnKind::ped;
        req.source = SpawnSource::vise_native;
        req.model_hash = model;
        req.x = x;
        req.y = y;
        req.z = z;
        req.heading = heading;
        const SpawnDecision decision = native.interceptor->evaluate(req);
        if (decision.action == SpawnAction::block) {
            ctx.set_return_u64(0u);
            return VISE_OK;
        }
        if (decision.action == SpawnAction::replace && decision.model_hash != 0u)
            model = decision.model_hash;
    }

    std::size_t slot_index = tracked_spawn_capacity;
    uintptr_t owner = 0u;
    if (!prepare_tracked_submit(native, slot_index, owner)) {
        if (native.stopping.load(std::memory_order_acquire) ||
            native.disabled.load(std::memory_order_acquire))
            return VISE_ERR_UNAVAILABLE;
        ctx.set_return_u64(0u);
        return VISE_OK;
    }

    const uint32_t token = native.find_ped_task_token();
    if (token == 0u) {
        ctx.set_return_u64(0u);
        return VISE_OK;
    }

    SpawnInterceptor::ScopedBypass game_hook_bypass;
    if (!request_model_if_needed(native, model))
        return VISE_ERR_INTERNAL;

    NativeCallContext inner{};
    inner.push_u64(model);
    inner.push_u64(pos_lo);
    inner.push_u64(pos_hi);
    inner.push_f32(heading);
    inner.push_u64(1u);
    inner.push_u64(0u);
    inner.push_u64(1u);
    inner.push_u64(0u);
    inner.push_u64(0u);
    inner.push_u64(static_cast<uint64_t>(static_cast<uint32_t>(-15793149)));
    inner.push_u64(1u);
    inner.push_u64(0u);
    inner.push_u64(0u);
    inner.push_u64(static_cast<uint64_t>(token));
    if (native.natives->invoke(kCreatePedOutfitVariantHash, inner) != VISE_OK) {
        ctx.set_return_u64(0u);
        return VISE_OK;
    }
    const uint64_t task = inner.return_count != 0u ? inner.returns[0] : 0u;
    const uint32_t id = finish_tracked_submit(native, slot_index, owner, task);
    if (native.disabled.load(std::memory_order_acquire))
        return VISE_ERR_INTERNAL;
    ctx.set_return_u64(static_cast<uint64_t>(id));
    return VISE_OK;
}

vise_status_t tracked_vehicle_spawn_native(void* user, NativeCallContext& ctx) noexcept
{
    auto* const native_ptr = static_cast<TrackedSpawnNative*>(user);
    if (!native_ptr)
        return VISE_ERR_INTERNAL;
    auto& native = *native_ptr;
    if (native.disabled.load(std::memory_order_acquire))
        return VISE_ERR_UNAVAILABLE;
    if (!native.thread_ready || !native.thread_ready())
        return VISE_ERR_UNAVAILABLE;
    if (!native.natives || !native.find_vehicle_task_token)
        return VISE_ERR_INTERNAL;
    if (ctx.arg_count < tracked_vehicle_spawn_native_args)
        return VISE_ERR_INVALID_ARG;

    uint64_t model = ctx.arg_u64(0);
    const uint64_t pos_lo = ctx.arg_u64(1);
    const uint64_t pos_hi = ctx.arg_u64(2);
    const float heading = ctx.arg_f32(3);
    const float x = pos_x(pos_lo);
    const float y = pos_y(pos_lo);
    const float z = pos_z(pos_hi);
    if (model == 0u || !std::isfinite(x) || !std::isfinite(y) ||
        !std::isfinite(z) || !std::isfinite(heading)) {
        return VISE_ERR_INVALID_ARG;
    }
    if (std::fabs(x) >= kSpawnCoordLimitXY || std::fabs(y) >= kSpawnCoordLimitXY) {
        ctx.set_return_u64(0u);
        return VISE_OK;
    }

    if (native.interceptor) {
        SpawnRequest req{};
        req.kind = SpawnKind::vehicle;
        req.source = SpawnSource::vise_native;
        req.model_hash = model;
        req.x = x;
        req.y = y;
        req.z = z;
        req.heading = heading;
        const SpawnDecision decision = native.interceptor->evaluate(req);
        if (decision.action == SpawnAction::block) {
            ctx.set_return_u64(0u);
            return VISE_OK;
        }
        if (decision.action == SpawnAction::replace && decision.model_hash != 0u)
            model = decision.model_hash;
    }

    std::size_t slot_index = tracked_spawn_capacity;
    uintptr_t owner = 0u;
    if (!prepare_tracked_submit(native, slot_index, owner)) {
        if (native.stopping.load(std::memory_order_acquire) ||
            native.disabled.load(std::memory_order_acquire))
            return VISE_ERR_UNAVAILABLE;
        ctx.set_return_u64(0u);
        return VISE_OK;
    }

    const uint32_t token = native.find_vehicle_task_token();
    if (token == 0u) {
        ctx.set_return_u64(0u);
        return VISE_OK;
    }

    SpawnInterceptor::ScopedBypass game_hook_bypass;
    if (!request_model_if_needed(native, model))
        return VISE_ERR_INTERNAL;

    // VEHICLE::_CREATE_VEHICLE_FROM_SETUP_ASYNC (0xE964952958DEF7B3, 14 cells):
    // Verified 1.0.2.1 layout matching scarlett::make_vehicle_create_task_call.
    NativeCallContext inner{};
    inner.push_u64(model);
    inner.push_u64(0u);
    inner.push_u64(0u);
    inner.push_u64(0xFFFFFFFF00000000ull); // region -1
    inner.push_u64(pos_lo);
    inner.push_u64(pos_hi);
    inner.push_f32(heading);
    inner.push_u64(0x10100u);
    inner.push_u64(0u);
    inner.push_u64(0u);
    inner.push_u64(0xBF80000000000000ull);
    inner.push_u64(0u);
    inner.push_u64(0u);
    inner.push_u64(static_cast<uint64_t>(token));
    if (native.natives->invoke(kCreateVehicleFromSetupAsyncHash, inner) != VISE_OK) {
        ctx.set_return_u64(0u);
        return VISE_OK;
    }
    const uint64_t task = inner.return_count != 0u ? inner.returns[0] : 0u;
    const uint32_t id = finish_tracked_submit(native, slot_index, owner, task);
    if (native.disabled.load(std::memory_order_acquire))
        return VISE_ERR_INTERNAL;
    ctx.set_return_u64(static_cast<uint64_t>(id));
    return VISE_OK;
}

vise_status_t tracked_object_spawn_native(void* user, NativeCallContext& ctx) noexcept
{
    auto* const native_ptr = static_cast<TrackedSpawnNative*>(user);
    if (!native_ptr)
        return VISE_ERR_INTERNAL;
    auto& native = *native_ptr;
    if (native.disabled.load(std::memory_order_acquire))
        return VISE_ERR_UNAVAILABLE;
    if (!native.thread_ready || !native.thread_ready())
        return VISE_ERR_UNAVAILABLE;
    if (!native.natives || !native.find_object_task_token)
        return VISE_ERR_INTERNAL;
    if (ctx.arg_count < tracked_object_spawn_native_min_args)
        return VISE_ERR_INVALID_ARG;

    const uint64_t model = ctx.arg_u64(0);
    const uint64_t pos_lo = ctx.arg_u64(1);
    const uint64_t pos_hi = ctx.arg_u64(2);
    const bool dynamic = (ctx.arg_count >= 4u) ? (ctx.arg_u64(3) != 0u) : true;
    const float x = pos_x(pos_lo);
    const float y = pos_y(pos_lo);
    const float z = pos_z(pos_hi);
    if (model == 0u || !std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z))
        return VISE_ERR_INVALID_ARG;
    if (std::fabs(x) >= kSpawnCoordLimitXY || std::fabs(y) >= kSpawnCoordLimitXY ||
        std::fabs(z) >= kSpawnCoordLimitZ) {
        ctx.set_return_u64(0u);
        return VISE_OK;
    }

    std::size_t slot_index = tracked_spawn_capacity;
    uintptr_t owner = 0u;
    if (!prepare_tracked_submit(native, slot_index, owner)) {
        if (native.stopping.load(std::memory_order_acquire) ||
            native.disabled.load(std::memory_order_acquire))
            return VISE_ERR_UNAVAILABLE;
        ctx.set_return_u64(0u);
        return VISE_OK;
    }

    const uint32_t token = native.find_object_task_token();
    if (token == 0u) {
        ctx.set_return_u64(0u);
        return VISE_OK;
    }

    if (!request_model_if_needed(native, model))
        return VISE_ERR_INTERNAL;

    NativeCallContext inner{};
    inner.push_u64(model);
    inner.push_u64(pos_lo);
    inner.push_u64(pos_hi);
    inner.push_u64(0u);                // bRegisterAsNetworkObject = false
    inner.push_u64(1u);                // bScriptHostObject = true
    inner.push_u64(0u);                // mandatory unread padding
    inner.push_u64(dynamic ? 1u : 0u); // bDynamic
    inner.push_u64(0u);                // bForceToBeObject = false
    inner.push_u64(0u);                // flags = 0
    inner.push_u64(0u);                // owner/callback = 0
    inner.push_u64(static_cast<uint64_t>(token));
    if (native.natives->invoke(kCreateObjectNoOffsetHash, inner) != VISE_OK) {
        ctx.set_return_u64(0u);
        return VISE_OK;
    }
    const uint64_t task = inner.return_count != 0u ? inner.returns[0] : 0u;
    const uint32_t id = finish_tracked_submit(native, slot_index, owner, task);
    if (native.disabled.load(std::memory_order_acquire))
        return VISE_ERR_INTERNAL;
    ctx.set_return_u64(static_cast<uint64_t>(id));
    return VISE_OK;
}

vise_status_t tracked_spawn_result_native(void* user, NativeCallContext& ctx) noexcept
{
    auto* const native_ptr = static_cast<TrackedSpawnNative*>(user);
    if (!native_ptr)
        return VISE_ERR_INTERNAL;
    auto& native = *native_ptr;
    if (!native.thread_ready || !native.thread_ready())
        return VISE_ERR_UNAVAILABLE;
    if (ctx.arg_count < 1u)
        return VISE_ERR_INVALID_ARG;

    collect_tracked_spawns(native);
    const uint32_t id = static_cast<uint32_t>(ctx.arg_u64(0));
    const TrackedSpawnNative::Slot* const slot = find_active_slot(native, id);
    if (!slot) {
        ctx.set_return_i32(static_cast<int32_t>(TrackedSpawnState::unknown), 0u);
        ctx.set_return_u64(0u, 1u);
        ctx.set_return_u64(0u, 2u);
        return VISE_OK;
    }

    ctx.set_return_i32(static_cast<int32_t>(slot->state), 0u);
    if (slot->state == TrackedSpawnState::ready) {
        ctx.set_return_u64(slot->handle_lo, 1u);
        ctx.set_return_u64(slot->handle_hi, 2u);
    } else {
        ctx.set_return_u64(0u, 1u);
        ctx.set_return_u64(0u, 2u);
    }
    return VISE_OK;
}

vise_status_t tracked_spawn_release_native(void* user, NativeCallContext& ctx) noexcept
{
    auto* const native_ptr = static_cast<TrackedSpawnNative*>(user);
    if (!native_ptr)
        return VISE_ERR_INTERNAL;
    auto& native = *native_ptr;
    if (!native.thread_ready || !native.thread_ready())
        return VISE_ERR_UNAVAILABLE;
    if (ctx.arg_count < 1u)
        return VISE_ERR_INVALID_ARG;

    collect_tracked_spawns(native);
    const uint32_t id = static_cast<uint32_t>(ctx.arg_u64(0));
    TrackedSpawnNative::Slot* const slot = find_active_slot(native, id);
    if (!slot) {
        ctx.set_return_i32(0);
        return VISE_OK;
    }
    const std::size_t index = static_cast<std::size_t>(slot - native.slots.data());
    if ((native.live_mask & (uint64_t{1} << static_cast<unsigned>(index))) != 0u) {
        // Still pinned in the game's GC table: drop the caller's request id now
        // and let collect_tracked_spawns unpin and reclaim the slot once finished.
        slot->detached = true;
        slot->id = 0u;
    } else {
        *slot = {};
    }
    ctx.set_return_i32(1);
    return VISE_OK;
}

vise_status_t register_tracked_spawn_natives(NativeRegistry& registry,
                                             TrackedSpawnNative& native)
{
    struct Entry {
        uint64_t hash;
        NativeHandler fn;
        const char* name;
    };
    const Entry entries[] = {
        {tracked_ped_spawn_native_hash, &tracked_ped_spawn_native, tracked_ped_spawn_native_name},
        {tracked_vehicle_spawn_native_hash, &tracked_vehicle_spawn_native,
         tracked_vehicle_spawn_native_name},
        {tracked_object_spawn_native_hash, &tracked_object_spawn_native,
         tracked_object_spawn_native_name},
        {tracked_spawn_result_native_hash, &tracked_spawn_result_native,
         tracked_spawn_result_native_name},
        {tracked_spawn_release_native_hash, &tracked_spawn_release_native,
         tracked_spawn_release_native_name},
    };
    for (const auto& entry : entries) {
        if (registry.contains(entry.hash))
            return VISE_ERR_ALREADY_REGISTERED;
    }
    for (const auto& entry : entries) {
        const vise_status_t status =
            registry.register_native(entry.hash, entry.fn, &native, entry.name);
        if (status != VISE_OK)
            return status;
    }
    return VISE_OK;
}

} // namespace vise::core
