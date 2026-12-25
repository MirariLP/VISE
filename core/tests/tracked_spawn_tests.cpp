#include <vise/tracked_spawn.hpp>

#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unordered_map>

namespace {

int g_failures = 0;

void fail(const char* expr, int line)
{
    std::fprintf(stderr, "FAIL tracked_spawn_tests.cpp:%d: %s\n", line, expr);
    ++g_failures;
}

#define CHECK(expr)               \
    do {                          \
        if (!(expr))              \
            fail(#expr, __LINE__); \
    } while (0)

uint64_t pack_xy(float x, float y) noexcept
{
    const uint64_t lo = static_cast<uint64_t>(std::bit_cast<uint32_t>(x));
    const uint64_t hi = static_cast<uint64_t>(std::bit_cast<uint32_t>(y));
    return lo | (hi << 32u);
}

uint64_t pack_z(float z) noexcept
{
    return static_cast<uint64_t>(std::bit_cast<uint32_t>(z));
}

struct FakeTaskRecord {
    bool finished = false;
    bool succeeded = false;
    uint64_t handle_lo = 0u;
    uint64_t handle_hi = 0u;
    bool unpinned = false;
};

struct FakeGameEnv {
    bool on_script_thread = true;
    uintptr_t collector_owner = 0x11223344u;
    uint32_t ped_token = 0x101u;
    uint32_t vehicle_token = 0x202u;
    uint32_t object_token = 0x303u;
    uint32_t next_strong = 100u;
    uint32_t request_model_calls = 0u;
    uint32_t has_model_loaded_calls = 0u;
    uint64_t has_model_loaded_return = 0u;
    uint32_t collector_calls = 0u;
    uint64_t last_requested_model = 0u;
    uint64_t last_ped_model = 0u;
    uint64_t last_vehicle_model = 0u;
    uint64_t last_object_model = 0u;
    bool last_object_dynamic = false;
    uint32_t last_vehicle_arg_count = 0u;
    uint32_t last_vehicle_token_seen = 0u;
    uint64_t next_task_ptr = 0x200000u;
    bool return_zero_task = false;
    int pin_calls = 0;
    int unpin_calls = 0;
    std::unordered_map<uint32_t, FakeTaskRecord> tasks;
};

FakeGameEnv* g_env = nullptr;

bool fake_thread_ready() noexcept { return g_env && g_env->on_script_thread; }
uintptr_t fake_collector() noexcept
{
    if (!g_env)
        return 0u;
    ++g_env->collector_calls;
    return g_env->collector_owner;
}
uint32_t fake_ped_token() noexcept { return g_env ? g_env->ped_token : 0u; }
uint32_t fake_vehicle_token() noexcept { return g_env ? g_env->vehicle_token : 0u; }
uint32_t fake_object_token() noexcept { return g_env ? g_env->object_token : 0u; }

void fake_request_model(vise::core::TrackedSpawnCall* call)
{
    if (!g_env || !call || call->arg_count < 1)
        return;
    ++g_env->request_model_calls;
    g_env->last_requested_model = call->args[0];
}

void fake_has_model_loaded(vise::core::TrackedSpawnCall* call)
{
    if (!g_env || !call || call->arg_count < 1 || !call->result)
        return;
    ++g_env->has_model_loaded_calls;
    call->result[0] = g_env->has_model_loaded_return;
}

void fault_has_model_loaded(vise::core::TrackedSpawnCall*)
{
    const volatile uintptr_t addr = 0x40u;
    *reinterpret_cast<volatile int*>(addr) = 1;
}

void fake_pin_task(void* holder, void* task)
{
    if (!g_env || !holder || !task)
        return;
    ++g_env->pin_calls;
    const uint32_t strong = g_env->next_strong++;
    auto* words = static_cast<uint32_t*>(holder);
    words[0] = strong;
    words[1] = 0u;
    words[2] = 0u;
    words[3] = 0u;
    g_env->tasks[strong] = FakeTaskRecord{};
}

void fake_unpin_task(void* holder, void*)
{
    if (!g_env || !holder)
        return;
    ++g_env->unpin_calls;
    auto* words = static_cast<uint32_t*>(holder);
    const uint32_t strong = words[0];
    if (auto it = g_env->tasks.find(strong); it != g_env->tasks.end())
        it->second.unpinned = true;
    words[0] = 0u;
}

bool fake_probe_task(uintptr_t collector, uint32_t strong_handle,
                     vise::core::TrackedSpawnTaskProbe& out) noexcept
{
    if (!g_env || collector != g_env->collector_owner)
        return false;
    const auto it = g_env->tasks.find(strong_handle);
    if (it == g_env->tasks.end())
        return false;
    out.finished = it->second.finished;
    out.succeeded = it->second.succeeded;
    out.handle_lo = it->second.handle_lo;
    out.handle_hi = it->second.handle_hi;
    return true;
}

vise_status_t fake_create_ped(void*, vise::core::NativeCallContext& ctx) noexcept
{
    if (!g_env || ctx.arg_count != 14u)
        return VISE_ERR_INVALID_ARG;
    g_env->last_ped_model = ctx.arg_u64(0);
    ctx.set_return_u64(g_env->return_zero_task ? 0u : (g_env->next_task_ptr += 0x100u));
    return VISE_OK;
}

vise_status_t fake_create_vehicle(void*, vise::core::NativeCallContext& ctx) noexcept
{
    if (!g_env || ctx.arg_count != 14u)
        return VISE_ERR_INVALID_ARG;
    g_env->last_vehicle_model = ctx.arg_u64(0);
    g_env->last_vehicle_arg_count = ctx.arg_count;
    g_env->last_vehicle_token_seen = static_cast<uint32_t>(ctx.arg_u64(13));
    ctx.set_return_u64(g_env->return_zero_task ? 0u : (g_env->next_task_ptr += 0x100u));
    return VISE_OK;
}

vise_status_t fake_create_object(void*, vise::core::NativeCallContext& ctx) noexcept
{
    if (!g_env || ctx.arg_count != 11u)
        return VISE_ERR_INVALID_ARG;
    g_env->last_object_model = ctx.arg_u64(0);
    g_env->last_object_dynamic = ctx.arg_u64(6) != 0u;
    ctx.set_return_u64(g_env->return_zero_task ? 0u : (g_env->next_task_ptr += 0x100u));
    return VISE_OK;
}

void setup_fixture(FakeGameEnv& env, vise::core::NativeRegistry& registry,
                   vise::core::TrackedSpawnNative& state)
{
    g_env = &env;
    CHECK(registry.register_native(0x84FAC91ED5FE7B56ull, &fake_create_ped, nullptr,
                                   "PED::_CREATE_PED_OUTFIT_VARIANT") == VISE_OK);
    CHECK(registry.register_native(0xE964952958DEF7B3ull, &fake_create_vehicle, nullptr,
                                   "VEHICLE::_CREATE_VEHICLE_FROM_SETUP_ASYNC") == VISE_OK);
    CHECK(registry.register_native(0xB5D931480F975EE7ull, &fake_create_object, nullptr,
                                   "OBJECT::CREATE_OBJECT_NO_OFFSET") == VISE_OK);

    state.request_model = reinterpret_cast<void*>(&fake_request_model);
    state.natives = &registry;
    state.find_ped_task_token = &fake_ped_token;
    state.find_vehicle_task_token = &fake_vehicle_token;
    state.find_object_task_token = &fake_object_token;
    state.thread_ready = &fake_thread_ready;
    state.pin_task = &fake_pin_task;
    state.unpin_task = &fake_unpin_task;
    state.collector = &fake_collector;
    state.probe_task = &fake_probe_task;
    CHECK(vise::core::register_tracked_spawn_natives(registry, state) == VISE_OK);
}

uint32_t submit_ped(vise::core::NativeRegistry& registry, uint64_t model, float x, float y,
                    float z, float hdg)
{
    vise::core::NativeCallContext ctx{};
    ctx.push_u64(model);
    ctx.push_u64(pack_xy(x, y));
    ctx.push_u64(pack_z(z));
    ctx.push_f32(hdg);
    CHECK(registry.invoke(vise::core::tracked_ped_spawn_native_hash, ctx) == VISE_OK);
    return static_cast<uint32_t>(ctx.return_u64(0));
}

uint32_t submit_vehicle(vise::core::NativeRegistry& registry, uint64_t model, float x, float y,
                        float z, float hdg)
{
    vise::core::NativeCallContext ctx{};
    ctx.push_u64(model);
    ctx.push_u64(pack_xy(x, y));
    ctx.push_u64(pack_z(z));
    ctx.push_f32(hdg);
    CHECK(registry.invoke(vise::core::tracked_vehicle_spawn_native_hash, ctx) == VISE_OK);
    return static_cast<uint32_t>(ctx.return_u64(0));
}

uint32_t submit_object(vise::core::NativeRegistry& registry, uint64_t model, float x, float y,
                       float z, bool dynamic, bool pass_dynamic = true)
{
    vise::core::NativeCallContext ctx{};
    ctx.push_u64(model);
    ctx.push_u64(pack_xy(x, y));
    ctx.push_u64(pack_z(z));
    if (pass_dynamic)
        ctx.push_u64(dynamic ? 1u : 0u);
    CHECK(registry.invoke(vise::core::tracked_object_spawn_native_hash, ctx) == VISE_OK);
    return static_cast<uint32_t>(ctx.return_u64(0));
}

struct PollOut {
    int32_t state = 0;
    uint64_t lo = 0u;
    uint64_t hi = 0u;
};

PollOut poll_result(vise::core::NativeRegistry& registry, uint32_t id)
{
    vise::core::NativeCallContext ctx{};
    ctx.push_u64(id);
    CHECK(registry.invoke(vise::core::tracked_spawn_result_native_hash, ctx) == VISE_OK);
    return {ctx.return_i32(0), ctx.return_u64(1), ctx.return_u64(2)};
}

int32_t release_request(vise::core::NativeRegistry& registry, uint32_t id)
{
    vise::core::NativeCallContext ctx{};
    ctx.push_u64(id);
    CHECK(registry.invoke(vise::core::tracked_spawn_release_native_hash, ctx) == VISE_OK);
    return ctx.return_i32(0);
}

void test_ped_vehicle_object_roundtrip()
{
    FakeGameEnv env{};
    vise::core::NativeRegistry registry{};
    vise::core::TrackedSpawnNative state{};
    setup_fixture(env, registry, state);

    const uint32_t ped_id = submit_ped(registry, 0x1111222233334444ull, 10.0f, 20.0f, 5.0f, 1.5f);
    const uint32_t veh_id = submit_vehicle(registry, 0x72FF33CB56CBAFCBull, 30.0f, 40.0f, 6.0f, 0.25f);
    const uint32_t obj_id = submit_object(registry, 0xAABBCCDDEEFF0011ull, 50.0f, 60.0f, 7.0f, false);

    CHECK(ped_id == 1u);
    CHECK(veh_id == 2u);
    CHECK(obj_id == 3u);
    CHECK(env.last_ped_model == 0x1111222233334444ull);
    CHECK(env.last_vehicle_model == 0x72FF33CB56CBAFCBull);
    CHECK(env.last_vehicle_arg_count == 14u);
    CHECK(env.last_vehicle_token_seen == env.vehicle_token);
    CHECK(env.last_object_model == 0xAABBCCDDEEFF0011ull);
    CHECK(!env.last_object_dynamic);
    CHECK(env.pin_calls == 3);
    CHECK(state.pending.load() == 3u);

    // Pending before task finishes.
    const PollOut p0 = poll_result(registry, ped_id);
    CHECK(p0.state == static_cast<int32_t>(vise::core::TrackedSpawnState::pending));
    CHECK(p0.lo == 0u && p0.hi == 0u);

    // Resolve ped (ready), fail vehicle (error), resolve object (ready).
    env.tasks[100u] = {true, true, 0xAAAABBBBCCCCDDDDull, 0x0102030405060708ull, false};
    env.tasks[101u] = {true, false, 0u, 0u, false};
    env.tasks[102u] = {true, true, 0x9988776655443322ull, 0x1122334455667788ull, false};

    const PollOut pr = poll_result(registry, ped_id);
    CHECK(pr.state == static_cast<int32_t>(vise::core::TrackedSpawnState::ready));
    CHECK(pr.lo == 0xAAAABBBBCCCCDDDDull && pr.hi == 0x0102030405060708ull);

    const PollOut vr = poll_result(registry, veh_id);
    CHECK(vr.state == static_cast<int32_t>(vise::core::TrackedSpawnState::failed));
    CHECK(vr.lo == 0u && vr.hi == 0u);

    const PollOut or_ = poll_result(registry, obj_id);
    CHECK(or_.state == static_cast<int32_t>(vise::core::TrackedSpawnState::ready));
    CHECK(or_.lo == 0x9988776655443322ull && or_.hi == 0x1122334455667788ull);

    // All three tasks were unpinned automatically upon completion.
    CHECK(env.unpin_calls == 3);
    CHECK(state.pending.load() == 0u);

    // Polling again stays ready until released.
    const PollOut pr2 = poll_result(registry, ped_id);
    CHECK(pr2.state == static_cast<int32_t>(vise::core::TrackedSpawnState::ready));
    CHECK(pr2.lo == 0xAAAABBBBCCCCDDDDull && pr2.hi == 0x0102030405060708ull);

    CHECK(release_request(registry, ped_id) == 1);
    CHECK(release_request(registry, ped_id) == 0);
    const PollOut after_release = poll_result(registry, ped_id);
    CHECK(after_release.state == static_cast<int32_t>(vise::core::TrackedSpawnState::unknown));
    CHECK(after_release.lo == 0u && after_release.hi == 0u);
}

void test_release_while_pending_keeps_pin_until_game_finishes()
{
    FakeGameEnv env{};
    vise::core::NativeRegistry registry{};
    vise::core::TrackedSpawnNative state{};
    setup_fixture(env, registry, state);

    const uint32_t id = submit_object(registry, 0x42424242ull, 1.0f, 2.0f, 3.0f, true, false);
    CHECK(id != 0u);
    CHECK(env.last_object_dynamic); // omitted dynamic defaults to true
    CHECK(state.pending.load() == 1u);

    // Caller releases while still pending: id immediately disappears, but GC pin stays live.
    CHECK(release_request(registry, id) == 1);
    const PollOut gone = poll_result(registry, id);
    CHECK(gone.state == static_cast<int32_t>(vise::core::TrackedSpawnState::unknown));
    CHECK(env.unpin_calls == 0);
    CHECK(state.pending.load() == 1u);

    // Once the game finishes the detached task, collection unpins it and reclaims the slot.
    env.tasks[100u] = {true, true, 0x1234u, 0x5678u, false};
    vise::core::collect_tracked_spawns(state);
    CHECK(env.unpin_calls == 1);
    CHECK(state.pending.load() == 0u);
    CHECK(state.live_mask == 0u);
}

void test_ids_never_reused_while_held_and_capacity_refuses()
{
    FakeGameEnv env{};
    vise::core::NativeRegistry registry{};
    vise::core::TrackedSpawnNative state{};
    setup_fixture(env, registry, state);

    uint32_t ids[vise::core::tracked_spawn_capacity]{};
    for (std::size_t i = 0u; i < vise::core::tracked_spawn_capacity; ++i) {
        ids[i] = submit_ped(registry, 0x1000ull + i, 1.0f, 2.0f, 3.0f, 0.0f);
        CHECK(ids[i] != 0u);
    }

    // Table is full: new spawn is refused (0), existing ids remain untouched.
    CHECK(submit_ped(registry, 0x9999ull, 1.0f, 2.0f, 3.0f, 0.0f) == 0u);
    CHECK(poll_result(registry, ids[0]).state ==
          static_cast<int32_t>(vise::core::TrackedSpawnState::pending));

    // Resolve and release slot 0, then verify wrap-around skips still-held IDs.
    env.tasks[100u] = {true, true, 0xAAu, 0xBBu, false};
    CHECK(poll_result(registry, ids[0]).state ==
          static_cast<int32_t>(vise::core::TrackedSpawnState::ready));
    CHECK(release_request(registry, ids[0]) == 1);

    // Force next_id right before ids[1] to verify collision avoidance on u32 wrap.
    state.next_id = ids[1] - 1u;
    const uint32_t wrapped = submit_vehicle(registry, 0xBEEFull, 5.0f, 6.0f, 7.0f, 0.0f);
    CHECK(wrapped != 0u);
    CHECK(wrapped != ids[1]);
    for (std::size_t i = 1u; i < vise::core::tracked_spawn_capacity; ++i)
        CHECK(wrapped != ids[i]);
}

void test_script_thread_only_interceptor_and_stopping()
{
    FakeGameEnv env{};
    vise::core::NativeRegistry registry{};
    vise::core::TrackedSpawnNative state{};
    vise::core::SpawnInterceptor interceptor{};
    state.interceptor = &interceptor;
    setup_fixture(env, registry, state);

    // Off-script-thread calls return VISE_ERR_UNAVAILABLE.
    env.on_script_thread = false;
    {
        vise::core::NativeCallContext ctx{};
        ctx.push_u64(0x5555ull);
        ctx.push_u64(pack_xy(1.0f, 2.0f));
        ctx.push_u64(pack_z(3.0f));
        ctx.push_f32(0.0f);
        CHECK(registry.invoke(vise::core::tracked_vehicle_spawn_native_hash, ctx) ==
              VISE_ERR_UNAVAILABLE);
    }
    {
        vise::core::NativeCallContext ctx{};
        ctx.push_u64(1u);
        CHECK(registry.invoke(vise::core::tracked_spawn_result_native_hash, ctx) ==
              VISE_ERR_UNAVAILABLE);
        CHECK(registry.invoke(vise::core::tracked_spawn_release_native_hash, ctx) ==
              VISE_ERR_UNAVAILABLE);
    }

    // SpawnInterceptor block and replace work on tracked ped & vehicle spawns.
    env.on_script_thread = true;
    const uint64_t blocked_veh = 0x1234ull;
    vise_spawn_rule_v1 block_rule{};
    block_rule.size = sizeof(block_rule);
    block_rule.kind_mask = VISE_SPAWN_KIND_VEHICLE;
    block_rule.priority = 0;
    block_rule.action = VISE_SPAWN_ACTION_BLOCK;
    block_rule.match_models = &blocked_veh;
    block_rule.match_count = 1u;
    block_rule.chance = 1.0f;
    vise_handle_t block_handle{};
    CHECK(interceptor.register_rule(1u, block_rule, block_handle) == VISE_OK);
    CHECK(block_handle.id != 0u);
    CHECK(submit_vehicle(registry, 0x1234ull, 1.0f, 2.0f, 3.0f, 0.0f) == 0u);

    const uint64_t match_ped = 0x5555ull;
    const uint64_t replace_ped = 0x6666ull;
    vise_spawn_rule_v1 replace_rule{};
    replace_rule.size = sizeof(replace_rule);
    replace_rule.kind_mask = VISE_SPAWN_KIND_PED;
    replace_rule.priority = 0;
    replace_rule.action = VISE_SPAWN_ACTION_REPLACE;
    replace_rule.match_models = &match_ped;
    replace_rule.match_count = 1u;
    replace_rule.replace_models = &replace_ped;
    replace_rule.replace_count = 1u;
    replace_rule.chance = 1.0f;
    vise_handle_t replace_handle{};
    CHECK(interceptor.register_rule(1u, replace_rule, replace_handle) == VISE_OK);
    CHECK(replace_handle.id != 0u);
    const uint32_t replaced_id = submit_ped(registry, 0x5555ull, 1.0f, 2.0f, 3.0f, 0.0f);
    CHECK(replaced_id != 0u);
    CHECK(env.last_ped_model == 0x6666ull);

    // Stopping refuses new tracked spawns and release_all detaches pending slots.
    state.stopping.store(true, std::memory_order_release);
    {
        vise::core::NativeCallContext ctx{};
        ctx.push_u64(0x7777ull);
        ctx.push_u64(pack_xy(1.0f, 2.0f));
        ctx.push_u64(pack_z(3.0f));
        ctx.push_f32(0.0f);
        CHECK(registry.invoke(vise::core::tracked_ped_spawn_native_hash, ctx) ==
              VISE_ERR_UNAVAILABLE);
    }
    vise::core::release_all_tracked_spawns(state);
    CHECK(poll_result(registry, replaced_id).state ==
          static_cast<int32_t>(vise::core::TrackedSpawnState::unknown));
    env.tasks[100u] = {true, true, 0x1u, 0x2u, false};
    vise::core::collect_tracked_spawns(state);
    CHECK(state.pending.load() == 0u);
}

void test_loaded_model_skips_request_and_single_collector_lookup()
{
    FakeGameEnv env{};
    vise::core::NativeRegistry registry{};
    vise::core::TrackedSpawnNative state{};
    setup_fixture(env, registry, state);
    state.has_model_loaded = reinterpret_cast<void*>(&fake_has_model_loaded);

    // Preloaded models across 8 distinct hashes skip STREAMING::REQUEST_MODEL.
    env.has_model_loaded_return = 0x12340001ull;
    for (uint64_t i = 0u; i < 8u; ++i) {
        env.collector_calls = 0u;
        const uint32_t id = submit_ped(registry, 0x8000ull + i, 1.0f, 2.0f, 3.0f, 0.0f);
        CHECK(id != 0u);
        // Even with prior tasks pending, prepare_tracked_submit calls collector() once.
        CHECK(env.collector_calls == 1u);
    }
    CHECK(env.has_model_loaded_calls == 8u);
    CHECK(env.request_model_calls == 0u);

    // Unloaded model requests once, skips duplicate while still loading, then
    // forgets once loaded so a later unload re-requests it.
    env.has_model_loaded_return = 0xABCD0000ull;
    CHECK(submit_vehicle(registry, 0x9001ull, 1.0f, 2.0f, 3.0f, 0.0f) != 0u);
    CHECK(submit_vehicle(registry, 0x9001ull, 2.0f, 3.0f, 4.0f, 0.0f) != 0u);
    CHECK(env.request_model_calls == 1u);

    env.has_model_loaded_return = 1u;
    CHECK(submit_object(registry, 0x9001ull, 3.0f, 4.0f, 5.0f, true) != 0u);
    CHECK(env.request_model_calls == 1u);

    env.has_model_loaded_return = 0u;
    CHECK(submit_object(registry, 0x9001ull, 4.0f, 5.0f, 6.0f, true) != 0u);
    CHECK(env.request_model_calls == 2u);

    // Faulting has_model_loaded disables tracked spawns cleanly.
    static const char* fault_step = nullptr;
    fault_step = nullptr;
    state.has_model_loaded = reinterpret_cast<void*>(&fault_has_model_loaded);
    state.on_fault = [](const char* step, const void*, const vise::core::FaultReport&) noexcept {
        fault_step = step;
    };
    vise::core::NativeCallContext bad{};
    bad.push_u64(0x9999ull);
    bad.push_u64(pack_xy(1.0f, 2.0f));
    bad.push_u64(pack_z(3.0f));
    bad.push_f32(0.0f);
    CHECK(registry.invoke(vise::core::tracked_ped_spawn_native_hash, bad) == VISE_ERR_INTERNAL);
    CHECK(state.disabled.load());
    CHECK(fault_step != nullptr);
    CHECK(std::strcmp(fault_step, "has_model_loaded") == 0);
}

} // namespace

int main()
{
    test_ped_vehicle_object_roundtrip();
    test_release_while_pending_keeps_pin_until_game_finishes();
    test_ids_never_reused_while_held_and_capacity_refuses();
    test_script_thread_only_interceptor_and_stopping();
    test_loaded_model_skips_request_and_single_collector_lookup();
    if (g_failures != 0) {
        std::fprintf(stderr, "tracked_spawn_tests: %d failure(s)\n", g_failures);
        return EXIT_FAILURE;
    }
    std::printf("tracked_spawn_tests: all checks passed\n");
    return EXIT_SUCCESS;
}
