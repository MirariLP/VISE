#include <vise/object_spawn.hpp>

#include <bit>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <string>

namespace {

int g_failures = 0;

void check(bool condition, const char* expr, int line)
{
    if (!condition) {
        std::fprintf(stderr, "FAIL [line %d]: %s\n", line, expr);
        ++g_failures;
    }
}

#define CHECK(expr) check((expr), #expr, __LINE__)

using Ctx = vise::core::ObjectSpawnCall;

int g_request_calls = 0;
uint64_t g_request_model = 0u;
int g_loaded_calls = 0;
uint64_t g_loaded_return = 0u;
int g_collector_calls = 0;
int g_create_calls = 0;
uint64_t g_create_args[11]{};
uint64_t g_create_result = 0x28400000u;

void trigger_fault()
{
#if defined(_WIN32)
    const volatile uintptr_t addr = 0x40u;
    *reinterpret_cast<volatile int*>(addr) = 1;
#else
    std::raise(SIGSEGV);
#endif
}

void fake_request_model(Ctx* ctx)
{
    ++g_request_calls;
    g_request_model = ctx->args[0];
    ctx->result[0] = 0u;
}

void fake_has_model_loaded(Ctx* ctx)
{
    ++g_loaded_calls;
    ctx->result[0] = g_loaded_return;
}

void fake_create_object(Ctx* ctx)
{
    ++g_create_calls;
    for (int i = 0; i < 11; ++i)
        g_create_args[i] = ctx->args[i];
    ctx->result[0] = g_create_result;
}

void fault_handler(Ctx*)
{
    trigger_fault();
}

int g_pin_calls = 0;
uint32_t g_pin_handle_seq = 0u;
uint64_t g_pinned_task = 0u;
void* g_pin_holder = nullptr;
bool g_pin_write_handle = false;

void fake_pin_task(void* holder, void* task)
{
    ++g_pin_calls;
    g_pin_holder = holder;
    g_pinned_task = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(task));
    if (g_pin_write_handle)
        *static_cast<uint32_t*>(holder) = ++g_pin_handle_seq;
}

void fault_pin_task(void*, void*)
{
    trigger_fault();
}

uint32_t g_unpin_calls = 0u;
uint32_t g_complete_handle = 0u;
uintptr_t g_collector_owner = 1u;
bool g_thread_is_ready = true;

void fake_unpin_task(void* holder, void*)
{
    if (*static_cast<uint32_t*>(holder) != 0u)
        ++g_unpin_calls;
}

void fault_unpin_task(void*, void*)
{
    trigger_fault();
}

int g_dispatch_calls = 0;
uint32_t g_dispatch_arg_count = 0u;
uint64_t g_dispatch_args[32]{};
uint64_t g_dispatch_result = 0x28400000u;
vise_status_t g_dispatch_status = VISE_OK;
uint32_t g_fake_token = 0x5678u;

vise_status_t fake_dispatch_create_object(void*, vise::core::NativeCallContext& ctx) noexcept
{
    ++g_dispatch_calls;
    g_dispatch_arg_count = ctx.arg_count;
    for (uint32_t i = 0u; i < ctx.arg_count && i < 32u; ++i)
        g_dispatch_args[i] = ctx.args[i];
    if (g_dispatch_status != VISE_OK)
        return g_dispatch_status;
    ctx.set_return_u64(g_dispatch_result);
    return VISE_OK;
}

uint32_t fake_find_token() noexcept
{
    return g_fake_token;
}

bool thread_ready() noexcept
{
    return g_thread_is_ready;
}

bool thread_not_ready() noexcept
{
    return false;
}

uintptr_t fake_collector() noexcept
{
    ++g_collector_calls;
    return g_collector_owner;
}

bool fake_finished(uintptr_t, uint32_t handle) noexcept
{
    return handle != 0u && handle <= g_complete_handle;
}

std::string g_last_fault_step;
int g_fault_callbacks = 0;

void record_fault(const char* step, const void*, const vise::core::FaultReport&) noexcept
{
    ++g_fault_callbacks;
    g_last_fault_step = step ? step : "";
}

void reset_fakes()
{
    g_request_calls = 0;
    g_request_model = 0u;
    g_loaded_calls = 0;
    g_loaded_return = 0u;
    g_collector_calls = 0;
    g_create_calls = 0;
    for (auto& arg : g_create_args)
        arg = 0u;
    g_create_result = 0x28400000u;
    g_pin_calls = 0;
    g_pin_handle_seq = 0u;
    g_pinned_task = 0u;
    g_pin_holder = nullptr;
    g_pin_write_handle = false;
    g_unpin_calls = 0u;
    g_complete_handle = 0u;
    g_collector_owner = 1u;
    g_thread_is_ready = true;
    g_dispatch_calls = 0;
    g_dispatch_arg_count = 0u;
    for (auto& arg : g_dispatch_args)
        arg = 0u;
    g_dispatch_result = 0x28400000u;
    g_dispatch_status = VISE_OK;
    g_fake_token = 0x5678u;
    g_last_fault_step.clear();
    g_fault_callbacks = 0;
}

vise::core::NativeCallContext make_call_3(uint64_t model, float x, float y, float z)
{
    vise::core::NativeCallContext ctx{};
    ctx.push_u64(model);
    const uint64_t lo = static_cast<uint64_t>(std::bit_cast<uint32_t>(x)) |
                        (static_cast<uint64_t>(std::bit_cast<uint32_t>(y)) << 32u);
    ctx.push_u64(lo);
    ctx.push_u64(static_cast<uint64_t>(std::bit_cast<uint32_t>(z)));
    return ctx;
}

vise::core::NativeCallContext make_call_4(uint64_t model, float x, float y, float z, bool dynamic)
{
    auto ctx = make_call_3(model, x, y, z);
    ctx.push_u64(dynamic ? 1u : 0u);
    return ctx;
}

void test_direct_handler_dynamic_true_false_and_default()
{
    reset_fakes();
    vise::core::ObjectSpawnNative native{};
    native.game.request_model = reinterpret_cast<void*>(&fake_request_model);
    native.game.create_object = reinterpret_cast<void*>(&fake_create_object);
    native.pin_task = &fake_pin_task;
    native.thread_ready = &thread_ready;

    // 4-arg dynamic = true
    auto ctx_dyn = make_call_4(0x1122334455667788ull, 12.5f, -4.25f, 30.0f, true);
    CHECK(vise::core::object_spawn_native(&native, ctx_dyn) == VISE_OK);
    CHECK(ctx_dyn.return_i32() == 1);
    CHECK(g_request_calls == 1);
    CHECK(g_request_model == 0x1122334455667788ull);
    CHECK(g_create_calls == 1);
    CHECK(g_create_args[0] == 0x1122334455667788ull);
    CHECK(g_create_args[1] == ctx_dyn.args[1]);
    CHECK(g_create_args[2] == ctx_dyn.args[2]);
    CHECK(g_create_args[3] == 0u); // bRegisterAsNetworkObject
    CHECK(g_create_args[4] == 1u); // bScriptHostObject
    CHECK(g_create_args[5] == 0u); // mandatory unread padding
    CHECK(g_create_args[6] == 1u); // bDynamic = true
    CHECK(g_create_args[7] == 0u); // bForceToBeObject
    CHECK(g_create_args[8] == 0u); // flags
    CHECK(g_create_args[9] == 0u); // owner/callback
    CHECK(g_create_args[10] == 0u);
    CHECK(g_pin_calls == 1);
    CHECK(g_pinned_task == g_create_result);
    CHECK(g_pin_holder != nullptr);

    // 4-arg dynamic = false
    auto ctx_static = make_call_4(0xAABBCCDDu, 1.0f, 2.0f, 3.0f, false);
    CHECK(vise::core::object_spawn_native(&native, ctx_static) == VISE_OK);
    CHECK(ctx_static.return_i32() == 1);
    CHECK(g_create_args[6] == 0u); // bDynamic = false

    // 3-arg shorthand defaults dynamic = true
    auto ctx_default = make_call_3(0xCAFEBABEu, 5.0f, 6.0f, 7.0f);
    CHECK(vise::core::object_spawn_native(&native, ctx_default) == VISE_OK);
    CHECK(ctx_default.return_i32() == 1);
    CHECK(g_create_args[6] == 1u); // bDynamic defaults to true
}

void test_dispatches_with_token_and_pins()
{
    reset_fakes();
    vise::core::NativeRegistry registry;
    CHECK(registry.register_native(0xB5D931480F975EE7ull, &fake_dispatch_create_object) == VISE_OK);

    vise::core::ObjectSpawnNative native{};
    native.game.request_model = reinterpret_cast<void*>(&fake_request_model);
    native.natives = &registry;
    native.find_object_task_token = &fake_find_token;
    native.pin_task = &fake_pin_task;
    native.thread_ready = &thread_ready;

    auto ctx = make_call_4(0xAABBCCDDu, 12.5f, -4.25f, 30.0f, false);
    CHECK(vise::core::object_spawn_native(&native, ctx) == VISE_OK);
    CHECK(ctx.return_i32() == 1);
    CHECK(g_request_calls == 1);
    CHECK(g_dispatch_calls == 1);
    CHECK(g_dispatch_arg_count == 11u);
    CHECK(g_dispatch_args[0] == 0xAABBCCDDu);
    CHECK(g_dispatch_args[1] == ctx.args[1]);
    CHECK(g_dispatch_args[2] == ctx.args[2]);
    CHECK(g_dispatch_args[3] == 0u);
    CHECK(g_dispatch_args[4] == 1u);
    CHECK(g_dispatch_args[5] == 0u);
    CHECK(g_dispatch_args[6] == 0u); // dynamic = false
    CHECK(g_dispatch_args[7] == 0u);
    CHECK(g_dispatch_args[8] == 0u);
    CHECK(g_dispatch_args[9] == 0u);
    CHECK(g_dispatch_args[10] == 0x5678u); // object task token
    CHECK(g_pin_calls == 1);
    CHECK(g_pinned_task == 0x28400000u);

    // 3-arg shorthand via dispatcher defaults dynamic = true
    auto ctx3 = make_call_3(0xDEADBEEFu, 10.0f, 20.0f, 30.0f);
    CHECK(vise::core::object_spawn_native(&native, ctx3) == VISE_OK);
    CHECK(ctx3.return_i32() == 1);
    CHECK(g_dispatch_calls == 2);
    CHECK(g_dispatch_arg_count == 11u);
    CHECK(g_dispatch_args[6] == 1u); // dynamic defaults to true
    CHECK(g_dispatch_args[10] == 0x5678u);
}

void test_refuses_without_task_token()
{
    reset_fakes();
    g_fake_token = 0u;
    vise::core::NativeRegistry registry;
    CHECK(registry.register_native(0xB5D931480F975EE7ull, &fake_dispatch_create_object) == VISE_OK);

    vise::core::ObjectSpawnNative native{};
    native.game.request_model = reinterpret_cast<void*>(&fake_request_model);
    native.natives = &registry;
    native.find_object_task_token = &fake_find_token;
    native.pin_task = &fake_pin_task;
    native.thread_ready = &thread_ready;

    auto ctx = make_call_4(1u, 0.0f, 0.0f, 30.0f, true);
    CHECK(vise::core::object_spawn_native(&native, ctx) == VISE_OK);
    CHECK(ctx.return_i32() == 0);
    CHECK(g_request_calls == 1);
    CHECK(g_dispatch_calls == 0);
    CHECK(g_pin_calls == 0);
}

void test_waits_for_collector_discovery()
{
    reset_fakes();
    g_collector_owner = 0u;
    g_pin_write_handle = true;
    vise::core::NativeRegistry registry;
    CHECK(registry.register_native(0xB5D931480F975EE7ull, &fake_dispatch_create_object) == VISE_OK);
    vise::core::ObjectSpawnNative native{};
    native.game.request_model = reinterpret_cast<void*>(&fake_request_model);
    native.natives = &registry;
    native.find_object_task_token = &fake_find_token;
    native.collector = &fake_collector;
    native.finished = &fake_finished;
    native.pin_task = &fake_pin_task;
    native.unpin_task = &fake_unpin_task;
    native.thread_ready = &thread_ready;

    auto ctx = make_call_4(1u, 0.0f, 0.0f, 30.0f, true);
    CHECK(vise::core::object_spawn_native(&native, ctx) == VISE_OK);
    CHECK(ctx.return_i32() == 0);
    CHECK(g_request_calls == 0 && g_dispatch_calls == 0 && g_pin_calls == 0);
    g_collector_owner = 1u;
    CHECK(vise::core::object_spawn_native(&native, ctx) == VISE_OK);
    CHECK(ctx.return_i32() == 1);
    CHECK(native.pending.load() == 1u && g_pin_calls == 1);
}

void test_rejects_bad_input_without_calling_game()
{
    reset_fakes();
    vise::core::ObjectSpawnNative native{};
    native.game.request_model = reinterpret_cast<void*>(&fake_request_model);
    native.game.create_object = reinterpret_cast<void*>(&fake_create_object);
    native.thread_ready = &thread_ready;

    auto zero_model = make_call_4(0u, 0.0f, 0.0f, 0.0f, true);
    CHECK(vise::core::object_spawn_native(&native, zero_model) == VISE_ERR_INVALID_ARG);

    const float nan_val = std::numeric_limits<float>::quiet_NaN();
    const float inf_val = std::numeric_limits<float>::infinity();

    auto nan_x = make_call_4(1u, nan_val, 0.0f, 0.0f, true);
    CHECK(vise::core::object_spawn_native(&native, nan_x) == VISE_ERR_INVALID_ARG);

    auto nan_y = make_call_4(1u, 0.0f, nan_val, 0.0f, true);
    CHECK(vise::core::object_spawn_native(&native, nan_y) == VISE_ERR_INVALID_ARG);

    auto inf_z = make_call_4(1u, 0.0f, 0.0f, inf_val, true);
    CHECK(vise::core::object_spawn_native(&native, inf_z) == VISE_ERR_INVALID_ARG);

    auto short_call = make_call_3(1u, 0.0f, 0.0f, 0.0f);
    short_call.arg_count = 2u;
    CHECK(vise::core::object_spawn_native(&native, short_call) == VISE_ERR_INVALID_ARG);

    CHECK(g_request_calls == 0);
    CHECK(g_create_calls == 0);
}

void test_refuses_coordinate_bounds_without_calling_game()
{
    reset_fakes();
    vise::core::ObjectSpawnNative native{};
    native.game.request_model = reinterpret_cast<void*>(&fake_request_model);
    native.game.create_object = reinterpret_cast<void*>(&fake_create_object);
    native.thread_ready = &thread_ready;

    const float outside_xy[] = {32768.0f, -32768.0f};
    for (const float value : outside_xy) {
        auto east_west = make_call_4(1u, value, 0.0f, 30.0f, true);
        CHECK(vise::core::object_spawn_native(&native, east_west) == VISE_OK);
        CHECK(east_west.return_i32() == 0);

        auto north_south = make_call_4(1u, 0.0f, value, 30.0f, true);
        CHECK(vise::core::object_spawn_native(&native, north_south) == VISE_OK);
        CHECK(north_south.return_i32() == 0);
    }

    const float outside_z[] = {2700.0f, -2700.0f, 5000.0f};
    for (const float value : outside_z) {
        auto vertical = make_call_4(1u, 0.0f, 0.0f, value, true);
        CHECK(vise::core::object_spawn_native(&native, vertical) == VISE_OK);
        CHECK(vertical.return_i32() == 0);
    }

    CHECK(g_request_calls == 0);
    CHECK(g_create_calls == 0);

    auto inside_hi = make_call_4(1u, 32767.0f, -32767.0f, 2699.5f, true);
    CHECK(vise::core::object_spawn_native(&native, inside_hi) == VISE_OK);
    CHECK(inside_hi.return_i32() == 1);

    auto inside_lo = make_call_4(1u, -32767.0f, 32767.0f, -2699.5f, false);
    CHECK(vise::core::object_spawn_native(&native, inside_lo) == VISE_OK);
    CHECK(inside_lo.return_i32() == 1);

    CHECK(g_request_calls == 1);
    CHECK(g_create_calls == 2);
}

void test_reports_game_and_dispatcher_refusal()
{
    reset_fakes();
    g_create_result = 0u;
    vise::core::ObjectSpawnNative native{};
    native.game.request_model = reinterpret_cast<void*>(&fake_request_model);
    native.game.create_object = reinterpret_cast<void*>(&fake_create_object);
    native.pin_task = &fake_pin_task;
    native.thread_ready = &thread_ready;

    auto ctx = make_call_4(1u, 0.0f, 0.0f, 30.0f, true);
    CHECK(vise::core::object_spawn_native(&native, ctx) == VISE_OK);
    CHECK(ctx.return_i32() == 0);
    CHECK(g_request_calls == 1);
    CHECK(g_create_calls == 1);
    CHECK(g_pin_calls == 0);

    // Dispatcher error returns VISE_OK with 0 and does not pin.
    reset_fakes();
    g_dispatch_status = VISE_ERR_UNAVAILABLE;
    vise::core::NativeRegistry registry;
    CHECK(registry.register_native(0xB5D931480F975EE7ull, &fake_dispatch_create_object) == VISE_OK);
    vise::core::ObjectSpawnNative dispatched{};
    dispatched.game.request_model = reinterpret_cast<void*>(&fake_request_model);
    dispatched.natives = &registry;
    dispatched.find_object_task_token = &fake_find_token;
    dispatched.pin_task = &fake_pin_task;
    dispatched.thread_ready = &thread_ready;

    auto ctx2 = make_call_4(1u, 0.0f, 0.0f, 30.0f, true);
    CHECK(vise::core::object_spawn_native(&dispatched, ctx2) == VISE_OK);
    CHECK(ctx2.return_i32() == 0);
    CHECK(g_dispatch_calls == 1);
    CHECK(g_pin_calls == 0);
}

void test_holder_exhaustion_collection_recycle_and_shutdown()
{
    reset_fakes();
    g_pin_write_handle = true;

    vise::core::ObjectSpawnNative state{};
    state.game.request_model = reinterpret_cast<void*>(&fake_request_model);
    state.game.create_object = reinterpret_cast<void*>(&fake_create_object);
    state.thread_ready = &thread_ready;
    state.collector = &fake_collector;
    state.finished = &fake_finished;
    state.pin_task = &fake_pin_task;
    state.unpin_task = &fake_unpin_task;

    for (unsigned i = 0u; i < 32u; ++i) {
        auto ctx = make_call_4(100u + i, 0.0f, 0.0f, 10.0f, true);
        CHECK(vise::core::object_spawn_native(&state, ctx) == VISE_OK);
        CHECK(ctx.return_i32() == 1);
    }
    CHECK(state.pending.load() == 32u);
    CHECK(g_pin_calls == 32);
    CHECK(g_unpin_calls == 0u);

    // 33rd spawn while all 32 holders are in-flight must be refused cleanly.
    auto full_ctx = make_call_4(999u, 0.0f, 0.0f, 10.0f, true);
    CHECK(vise::core::object_spawn_native(&state, full_ctx) == VISE_OK);
    CHECK(full_ctx.return_i32() == 0);
    CHECK(g_create_calls == 32);

    // Wrong collector or off-thread collection must not release handles.
    g_complete_handle = 1u;
    g_collector_owner = 2u;
    vise::core::collect_object_tasks(state);
    CHECK(g_unpin_calls == 0u);

    g_collector_owner = 1u;
    g_thread_is_ready = false;
    vise::core::collect_object_tasks(state);
    CHECK(g_unpin_calls == 0u);

    // On-thread with matching collector: next spawn collects finished slot 1 and reuses it.
    g_thread_is_ready = true;
    auto recycled_ctx = make_call_4(1000u, 0.0f, 0.0f, 10.0f, false);
    CHECK(vise::core::object_spawn_native(&state, recycled_ctx) == VISE_OK);
    CHECK(recycled_ctx.return_i32() == 1);
    CHECK(g_unpin_calls == 1u);
    CHECK(g_pin_calls == 33);
    CHECK(state.pending.load() == 32u);

    // Stopping refuses new spawns while draining all completed tasks to pending == 0.
    state.stopping.store(true);
    g_complete_handle = g_pin_handle_seq;
    vise::core::collect_object_tasks(state);
    vise::core::collect_object_tasks(state);
    CHECK(state.pending.load() == 0u);
    CHECK(g_unpin_calls == g_pin_handle_seq);

    auto stopped_ctx = make_call_4(1001u, 0.0f, 0.0f, 10.0f, true);
    CHECK(vise::core::object_spawn_native(&state, stopped_ctx) == VISE_ERR_UNAVAILABLE);
}

void test_faults_disable_native()
{
    // 1. request_model fault
    reset_fakes();
    {
        vise::core::ObjectSpawnNative native{};
        native.game.request_model = reinterpret_cast<void*>(&fault_handler);
        native.game.create_object = reinterpret_cast<void*>(&fake_create_object);
        native.thread_ready = &thread_ready;
        native.on_fault = &record_fault;

        auto first = make_call_4(1u, 0.0f, 0.0f, 0.0f, true);
        CHECK(vise::core::object_spawn_native(&native, first) == VISE_ERR_INTERNAL);
        CHECK(native.disabled.load());
        CHECK(g_fault_callbacks == 1);
        CHECK(g_last_fault_step == "request_model");

        auto second = make_call_4(1u, 0.0f, 0.0f, 0.0f, true);
        CHECK(vise::core::object_spawn_native(&native, second) == VISE_ERR_UNAVAILABLE);
    }

    // 2. create_object fault
    reset_fakes();
    {
        vise::core::ObjectSpawnNative native{};
        native.game.request_model = reinterpret_cast<void*>(&fake_request_model);
        native.game.create_object = reinterpret_cast<void*>(&fault_handler);
        native.thread_ready = &thread_ready;
        native.on_fault = &record_fault;

        auto ctx = make_call_4(1u, 0.0f, 0.0f, 0.0f, true);
        CHECK(vise::core::object_spawn_native(&native, ctx) == VISE_ERR_INTERNAL);
        CHECK(native.disabled.load());
        CHECK(g_last_fault_step == "create_object");
    }

    // 3. pin_task fault
    reset_fakes();
    {
        vise::core::ObjectSpawnNative native{};
        native.game.request_model = reinterpret_cast<void*>(&fake_request_model);
        native.game.create_object = reinterpret_cast<void*>(&fake_create_object);
        native.pin_task = &fault_pin_task;
        native.thread_ready = &thread_ready;
        native.on_fault = &record_fault;

        auto ctx = make_call_4(1u, 0.0f, 0.0f, 30.0f, true);
        CHECK(vise::core::object_spawn_native(&native, ctx) == VISE_ERR_INTERNAL);
        CHECK(native.disabled.load());
        CHECK(g_create_calls == 1);
        CHECK(g_last_fault_step == "pin_task");
    }

    // 4. unpin_task fault during collect_object_tasks disables and decrements pending
    reset_fakes();
    g_pin_write_handle = true;
    {
        vise::core::ObjectSpawnNative native{};
        native.game.request_model = reinterpret_cast<void*>(&fake_request_model);
        native.game.create_object = reinterpret_cast<void*>(&fake_create_object);
        native.thread_ready = &thread_ready;
        native.collector = &fake_collector;
        native.finished = &fake_finished;
        native.pin_task = &fake_pin_task;
        native.unpin_task = &fault_unpin_task;
        native.on_fault = &record_fault;

        auto ctx = make_call_4(1u, 0.0f, 0.0f, 10.0f, true);
        CHECK(vise::core::object_spawn_native(&native, ctx) == VISE_OK);
        CHECK(ctx.return_i32() == 1);
        CHECK(native.pending.load() == 1u);

        g_complete_handle = g_pin_handle_seq;
        vise::core::collect_object_tasks(native);
        CHECK(native.pending.load() == 0u);
        CHECK(native.disabled.load());
        CHECK(g_last_fault_step == "unpin_task");
    }
}

void test_refuses_off_thread_and_null_or_missing_handlers()
{
    reset_fakes();
    auto ctx = make_call_4(1u, 0.0f, 0.0f, 30.0f, true);
    CHECK(vise::core::object_spawn_native(nullptr, ctx) == VISE_ERR_INTERNAL);

    vise::core::ObjectSpawnNative off_thread{};
    off_thread.game.request_model = reinterpret_cast<void*>(&fake_request_model);
    off_thread.game.create_object = reinterpret_cast<void*>(&fake_create_object);
    off_thread.thread_ready = &thread_not_ready;
    CHECK(vise::core::object_spawn_native(&off_thread, ctx) == VISE_ERR_UNAVAILABLE);

    vise::core::ObjectSpawnNative no_thread_cb{};
    no_thread_cb.game.request_model = reinterpret_cast<void*>(&fake_request_model);
    no_thread_cb.game.create_object = reinterpret_cast<void*>(&fake_create_object);
    CHECK(vise::core::object_spawn_native(&no_thread_cb, ctx) == VISE_ERR_UNAVAILABLE);

    vise::core::ObjectSpawnNative missing_request{};
    missing_request.game.create_object = reinterpret_cast<void*>(&fake_create_object);
    missing_request.thread_ready = &thread_ready;
    CHECK(vise::core::object_spawn_native(&missing_request, ctx) == VISE_ERR_INTERNAL);
    CHECK(!missing_request.disabled.load());

    vise::core::ObjectSpawnNative missing_create{};
    missing_create.game.request_model = reinterpret_cast<void*>(&fake_request_model);
    missing_create.thread_ready = &thread_ready;
    CHECK(vise::core::object_spawn_native(&missing_create, ctx) == VISE_ERR_INTERNAL);
    CHECK(!missing_create.disabled.load());

    vise::core::ObjectSpawnNative half_unpin{};
    half_unpin.game.request_model = reinterpret_cast<void*>(&fake_request_model);
    half_unpin.game.create_object = reinterpret_cast<void*>(&fake_create_object);
    half_unpin.thread_ready = &thread_ready;
    half_unpin.unpin_task = &fake_unpin_task; // missing finished & pin_task
    CHECK(vise::core::object_spawn_native(&half_unpin, ctx) == VISE_ERR_UNAVAILABLE);

    CHECK(g_request_calls == 0);
    CHECK(g_create_calls == 0);
}

void test_object_request_poll_and_unknown_id()
{
    reset_fakes();
    vise::core::NativeRegistry registry;
    vise::core::ObjectSpawnNative native{};
    native.game.request_model = reinterpret_cast<void*>(&fake_request_model);
    native.game.create_object = reinterpret_cast<void*>(&fake_create_object);
    native.thread_ready = &thread_ready;
    native.natives = &registry;

    auto ctx = make_call_4(0x44u, 1.0f, 2.0f, 3.0f, true);
    CHECK(vise::core::object_spawn_native(&native, ctx) == VISE_OK);
    CHECK(ctx.return_i32() == 1);
    const uint64_t id = ctx.return_u64(1);
    CHECK(vise::core::object_spawn_poll_handle(native, id) == 0u);
    CHECK(vise::core::object_spawn_resolve_ticket(native, id, 77u));
    CHECK(vise::core::object_spawn_poll_handle(native, id) == 77u);
    CHECK(vise::core::object_spawn_poll_handle(native, 123456u) == 0u);
    CHECK(registry.contains(vise::core::object_spawn_poll_native_hash));

    auto again = make_call_4(0x44u, 8.0f, 9.0f, 1.0f, false);
    const int requests_before = g_request_calls;
    CHECK(vise::core::object_spawn_native(&native, again) == VISE_OK);
    CHECK(g_request_calls == requests_before);
}

void test_loaded_model_skips_request_and_single_collector_lookup()
{
    reset_fakes();
    g_pin_write_handle = true;
    g_loaded_return = 1u;

    vise::core::ObjectSpawnNative native{};
    native.game.request_model = reinterpret_cast<void*>(&fake_request_model);
    native.game.has_model_loaded = reinterpret_cast<void*>(&fake_has_model_loaded);
    native.game.create_object = reinterpret_cast<void*>(&fake_create_object);
    native.thread_ready = &thread_ready;
    native.collector = &fake_collector;
    native.finished = &fake_finished;
    native.pin_task = &fake_pin_task;
    native.unpin_task = &fake_unpin_task;

    for (uint64_t i = 0u; i < 6u; ++i) {
        g_collector_calls = 0;
        auto ctx = make_call_4(0x6000u + i, 1.0f, 2.0f, 3.0f, true);
        CHECK(vise::core::object_spawn_native(&native, ctx) == VISE_OK);
        CHECK(ctx.return_i32() == 1);
        CHECK(g_collector_calls == 1);
    }
    CHECK(g_loaded_calls == 6);
    CHECK(g_request_calls == 0);
}

} // namespace

int main()
{
    test_direct_handler_dynamic_true_false_and_default();
    test_dispatches_with_token_and_pins();
    test_refuses_without_task_token();
    test_waits_for_collector_discovery();
    test_rejects_bad_input_without_calling_game();
    test_refuses_coordinate_bounds_without_calling_game();
    test_reports_game_and_dispatcher_refusal();
    test_holder_exhaustion_collection_recycle_and_shutdown();
    test_faults_disable_native();
    test_refuses_off_thread_and_null_or_missing_handlers();
    test_object_request_poll_and_unknown_id();
    test_loaded_model_skips_request_and_single_collector_lookup();
    if (g_failures != 0) {
        std::fprintf(stderr, "%d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("object spawn tests passed\n");
    return 0;
}
