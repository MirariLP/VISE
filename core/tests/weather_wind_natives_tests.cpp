#include <vise/weather_wind_natives.hpp>

#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <set>
#include <vector>

namespace {

int g_failures = 0;

#define CHECK(expr)                                                                                \
    do {                                                                                           \
        if (!(expr)) {                                                                             \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr);                   \
            ++g_failures;                                                                          \
        }                                                                                          \
    } while (0)

struct FakeWeatherWorld {
    uint32_t weather_count = 0u;
    uintptr_t weather_table_ptr = 0u;
    std::vector<uint8_t> weather_table_bytes;

    float surface_wetness = 0.0f;
    float snow_override = vise::core::weather_override_clear_value;
    float wetness_override = vise::core::weather_override_clear_value;

    std::array<float, 4> wind_dir_vec{0.0f, 0.0f, 0.0f, 0.0f};
    uint8_t wind_dir_active = 0u;

    int32_t ms_per_minute = vise::core::clock_default_ms_per_minute;

    std::set<uintptr_t> poisoned_addrs;
    bool fault_on_read = false;
    bool fault_on_write = false;
    int fault_callbacks = 0;

    void set_weather_hashes(const std::vector<uint32_t>& hashes)
    {
        weather_count = static_cast<uint32_t>(hashes.size());
        weather_table_bytes.assign(hashes.size() * vise::core::weather_type_entry_stride, 0u);
        for (std::size_t i = 0u; i < hashes.size(); ++i) {
            std::memcpy(weather_table_bytes.data() + i * vise::core::weather_type_entry_stride,
                        &hashes[i], sizeof(uint32_t));
        }
        weather_table_ptr =
            weather_table_bytes.empty() ? 0u : reinterpret_cast<uintptr_t>(weather_table_bytes.data());
    }
};

FakeWeatherWorld* g_world = nullptr;
bool g_thread_ok = true;

bool mock_thread_ready() noexcept { return g_thread_ok; }

bool mock_read(uintptr_t addr, void* dst, std::size_t size) noexcept
{
    if (!g_world || !dst || size == 0u || addr < 0x10000u)
        return false;
    if (g_world->fault_on_read) {
        // Trigger a real hardware SIGSEGV/AV without tripping UBSan's null-pointer check.
        const volatile uintptr_t bad_addr = 0x40u;
        *reinterpret_cast<volatile int*>(bad_addr) = 1;
    }
    for (const uintptr_t bad : g_world->poisoned_addrs) {
        if (bad >= addr && bad < addr + size)
            return false;
    }
    std::memcpy(dst, reinterpret_cast<const void*>(addr), size);
    return true;
}

bool mock_write(uintptr_t addr, const void* src, std::size_t size) noexcept
{
    if (!g_world || !src || size == 0u || addr < 0x10000u)
        return false;
    if (g_world->fault_on_write) {
        const volatile uintptr_t bad_addr = 0x40u;
        *reinterpret_cast<volatile int*>(bad_addr) = 1;
    }
    for (const uintptr_t bad : g_world->poisoned_addrs) {
        if (bad >= addr && bad < addr + size)
            return false;
    }
    std::memcpy(reinterpret_cast<void*>(addr), src, size);
    return true;
}

void mock_on_fault(const char*, const void*, const vise::core::FaultReport&) noexcept
{
    if (g_world)
        ++g_world->fault_callbacks;
}

void bind_world(FakeWeatherWorld& world, vise::core::WeatherWindNativesState& state) noexcept
{
    state.game = {};
    state.game.weather_type_count_addr = reinterpret_cast<uintptr_t>(&world.weather_count);
    state.game.weather_type_table_ptr_addr = reinterpret_cast<uintptr_t>(&world.weather_table_ptr);
    state.game.weather_surface_wetness_addr = reinterpret_cast<uintptr_t>(&world.surface_wetness);
    state.game.weather_snow_override_addr = reinterpret_cast<uintptr_t>(&world.snow_override);
    state.game.weather_wetness_override_addr = reinterpret_cast<uintptr_t>(&world.wetness_override);
    state.game.wind_dir_override_vec_addr = reinterpret_cast<uintptr_t>(world.wind_dir_vec.data());
    state.game.wind_dir_override_active_addr = reinterpret_cast<uintptr_t>(&world.wind_dir_active);
    state.game.clock_ms_per_minute_addr = reinterpret_cast<uintptr_t>(&world.ms_per_minute);
    state.thread_ready = &mock_thread_ready;
    state.read_bytes = &mock_read;
    state.write_bytes = &mock_write;
    state.on_fault = &mock_on_fault;
    state.reset_tracking();
    state.disabled.store(false, std::memory_order_release);
}

void test_resolve_weather_wind_game()
{
    using namespace vise::core;
    WeatherWindGame game{};

    // Reject null / small base, undersized image (< 0x0B06D000), and address overflow.
    CHECK(!resolve_weather_wind_game(0u, weather_wind_min_image_size, game));
    CHECK(!resolve_weather_wind_game(0x1000u, weather_wind_min_image_size, game));
    CHECK(!resolve_weather_wind_game(0x140000000ull, weather_wind_min_image_size - 1u, game));
    CHECK(!resolve_weather_wind_game(0x140000000ull, 0x0A000000u, game));
    CHECK(!resolve_weather_wind_game((std::numeric_limits<uintptr_t>::max)() - 0x1000u,
                                     weather_wind_min_image_size, game));

    // Accept stock 1.0.2.1 image size (0x0B06D000).
    CHECK(resolve_weather_wind_game(0x140000000ull, weather_wind_min_image_size, game));
    CHECK(game.weather_type_count_addr == 0x140000000ull + weather_type_count_rva);
    CHECK(game.weather_type_table_ptr_addr == 0x140000000ull + weather_type_table_ptr_rva);
    CHECK(game.weather_surface_wetness_addr == 0x140000000ull + weather_surface_wetness_rva);
    CHECK(game.weather_snow_override_addr == 0x140000000ull + weather_snow_override_rva);
    CHECK(game.weather_wetness_override_addr == 0x140000000ull + weather_wetness_override_rva);
    CHECK(game.wind_dir_override_vec_addr == 0x140000000ull + wind_dir_override_vec_rva);
    CHECK(game.wind_dir_override_active_addr == 0x140000000ull + wind_dir_override_active_rva);
    CHECK(game.clock_ms_per_minute_addr == 0x140000000ull + clock_ms_per_minute_rva);

    // Accept extended image size (> 0x0B06D000).
    CHECK(resolve_weather_wind_game(0x7FF600000000ull, 0x0D06D000u, game));
    CHECK(game.clock_ms_per_minute_addr == 0x7FF600000000ull + clock_ms_per_minute_rva);
}

void test_weather_table_bounds_and_clamping()
{
    using namespace vise::core;
    FakeWeatherWorld world{};
    // Binary-verified weather hashes: THUNDER, HAIL, RAIN, SNOW, FOG, SUN, WIND.
    world.set_weather_hashes(
        {0xB677829Fu, 0x75A9E268u, 0x54A69840u, 0xEFB6EFF6u, 0xD61BDE01u, 0x47AE791Au, 0x35369828u});
    g_world = &world;

    NativeRegistry registry;
    WeatherWindNativesState state{};
    bind_world(world, state);
    CHECK(register_weather_wind_natives(registry, state) == VISE_OK);
    CHECK(register_weather_wind_natives(registry, state) == VISE_ERR_ALREADY_REGISTERED);

    auto get_count = [&]() {
        NativeCallContext ctx{};
        CHECK(registry.invoke(weather_type_count_hash, ctx) == VISE_OK);
        return ctx.return_i32();
    };
    auto get_at = [&](int32_t idx) {
        NativeCallContext ctx{};
        ctx.push_i32(idx);
        CHECK(registry.invoke(weather_type_at_hash, ctx) == VISE_OK);
        return static_cast<uint32_t>(ctx.return_u64());
    };

    CHECK(get_count() == 7);
    CHECK(get_at(0) == 0xB677829Fu);
    CHECK(get_at(1) == 0x75A9E268u);
    CHECK(get_at(6) == 0x35369828u);
    CHECK(get_at(-1) == 0u);
    CHECK(get_at(7) == 0u);
    CHECK(get_at(1000) == 0u);

    // Clamp huge count to weather_type_max_count (256).
    std::vector<uint32_t> big(300u, 0u);
    for (uint32_t i = 0u; i < 300u; ++i)
        big[i] = 0x10000000u + i;
    world.set_weather_hashes(big);
    CHECK(get_count() == static_cast<int32_t>(weather_type_max_count));
    CHECK(get_at(0) == 0x10000000u);
    CHECK(get_at(255) == 0x10000000u + 255u);
    CHECK(get_at(256) == 0u); // clamped out of bounds

    // Null table pointer gracefully returns 0 without faulting.
    world.weather_table_ptr = 0u;
    CHECK(get_at(0) == 0u);

    g_world = nullptr;
}

void test_snow_wetness_and_nan_refusal()
{
    using namespace vise::core;
    FakeWeatherWorld world{};
    world.surface_wetness = 0.42f;
    world.snow_override = weather_override_clear_value;
    world.wetness_override = weather_override_clear_value;
    g_world = &world;

    NativeRegistry registry;
    WeatherWindNativesState state{};
    bind_world(world, state);
    CHECK(register_weather_wind_natives(registry, state) == VISE_OK);

    const float nan_val = std::numeric_limits<float>::quiet_NaN();
    const float inf_val = std::numeric_limits<float>::infinity();

    auto get_snow = [&]() {
        NativeCallContext ctx{};
        CHECK(registry.invoke(weather_get_snow_override_hash, ctx) == VISE_OK);
        return ctx.return_f32();
    };
    auto set_snow = [&](float v) {
        NativeCallContext ctx{};
        ctx.push_f32(v);
        CHECK(registry.invoke(weather_set_snow_override_hash, ctx) == VISE_OK);
        return ctx.return_u64() != 0u;
    };
    auto clear_snow = [&]() {
        NativeCallContext ctx{};
        CHECK(registry.invoke(weather_clear_snow_override_hash, ctx) == VISE_OK);
        return ctx.return_u64() != 0u;
    };
    auto get_wetness = [&]() {
        NativeCallContext ctx{};
        CHECK(registry.invoke(weather_get_wetness_hash, ctx) == VISE_OK);
        return ctx.return_f32();
    };
    auto set_wetness = [&](float v) {
        NativeCallContext ctx{};
        ctx.push_f32(v);
        CHECK(registry.invoke(weather_set_wetness_override_hash, ctx) == VISE_OK);
        return ctx.return_u64() != 0u;
    };
    auto clear_wetness = [&]() {
        NativeCallContext ctx{};
        CHECK(registry.invoke(weather_clear_wetness_override_hash, ctx) == VISE_OK);
        return ctx.return_u64() != 0u;
    };

    // Initial reads.
    CHECK(get_snow() < 0.0f);
    CHECK(std::fabs(get_wetness() - 0.42f) < 1e-5f);

    // Reject NaN / +/-Inf / out-of-range for snow.
    CHECK(!set_snow(nan_val));
    CHECK(!set_snow(inf_val));
    CHECK(!set_snow(-inf_val));
    CHECK(!set_snow(-0.001f));
    CHECK(!set_snow(1.001f));
    CHECK(world.snow_override < 0.0f);

    // Valid [0.0, 1.0] snow writes and clear.
    CHECK(set_snow(0.0f));
    CHECK(std::fabs(get_snow() - 0.0f) < 1e-6f);
    CHECK(set_snow(0.75f));
    CHECK(std::fabs(get_snow() - 0.75f) < 1e-6f);
    CHECK(set_snow(1.0f));
    CHECK(std::fabs(get_snow() - 1.0f) < 1e-6f);
    CHECK(clear_snow());
    CHECK(std::fabs(world.snow_override - weather_override_clear_value) < 1e-6f);
    CHECK(get_snow() < 0.0f);

    // Reject NaN / +/-Inf / out-of-range for wetness.
    CHECK(!set_wetness(nan_val));
    CHECK(!set_wetness(inf_val));
    CHECK(!set_wetness(-inf_val));
    CHECK(!set_wetness(-0.1f));
    CHECK(!set_wetness(1.5f));
    CHECK(world.wetness_override < 0.0f);

    // Valid wetness override write and clear.
    CHECK(set_wetness(0.85f));
    CHECK(std::fabs(world.wetness_override - 0.85f) < 1e-6f);
    CHECK(clear_wetness());
    CHECK(std::fabs(world.wetness_override - weather_override_clear_value) < 1e-6f);

    g_world = nullptr;
}

void test_wind_direction_normalization_and_validation()
{
    using namespace vise::core;
    FakeWeatherWorld world{};
    g_world = &world;

    NativeRegistry registry;
    WeatherWindNativesState state{};
    bind_world(world, state);
    CHECK(register_weather_wind_natives(registry, state) == VISE_OK);

    const float nan_val = std::numeric_limits<float>::quiet_NaN();
    const float inf_val = std::numeric_limits<float>::infinity();

    auto set_wind = [&](float x, float y, float z) {
        NativeCallContext ctx{};
        ctx.push_f32(x);
        ctx.push_f32(y);
        ctx.push_f32(z);
        CHECK(registry.invoke(wind_set_direction_override_hash, ctx) == VISE_OK);
        return ctx.return_u64() != 0u;
    };
    auto clear_wind = [&]() {
        NativeCallContext ctx{};
        CHECK(registry.invoke(wind_clear_direction_override_hash, ctx) == VISE_OK);
        return ctx.return_u64() != 0u;
    };

    // Refuse zero, near-zero, NaN, and Inf vectors.
    CHECK(!set_wind(0.0f, 0.0f, 0.0f));
    CHECK(!set_wind(1e-9f, 0.0f, 0.0f));
    CHECK(!set_wind(nan_val, 1.0f, 0.0f));
    CHECK(!set_wind(1.0f, inf_val, 0.0f));
    CHECK(!set_wind(1.0f, 0.0f, -inf_val));
    CHECK(world.wind_dir_active == 0u);

    // Normalize (3, 4, 0) -> (0.6, 0.8, 0.0, 0.0) and set active=1.
    world.wind_dir_vec[3] = 99.0f;
    CHECK(set_wind(3.0f, 4.0f, 0.0f));
    CHECK(world.wind_dir_active == 1u);
    CHECK(std::fabs(world.wind_dir_vec[0] - 0.6f) < 1e-5f);
    CHECK(std::fabs(world.wind_dir_vec[1] - 0.8f) < 1e-5f);
    CHECK(std::fabs(world.wind_dir_vec[2] - 0.0f) < 1e-5f);
    CHECK(std::fabs(world.wind_dir_vec[3] - 0.0f) < 1e-6f);

    // Normalize 3D vector (-2, 0, 2) -> (-sqrt(0.5), 0, sqrt(0.5), 0).
    CHECK(set_wind(-2.0f, 0.0f, 2.0f));
    const float inv_sqrt2 = 0.70710678f;
    CHECK(std::fabs(world.wind_dir_vec[0] - (-inv_sqrt2)) < 1e-5f);
    CHECK(std::fabs(world.wind_dir_vec[1] - 0.0f) < 1e-5f);
    CHECK(std::fabs(world.wind_dir_vec[2] - inv_sqrt2) < 1e-5f);
    CHECK(std::fabs(world.wind_dir_vec[3] - 0.0f) < 1e-6f);
    CHECK(world.wind_dir_active == 1u);

    // Clear deactivates override.
    CHECK(clear_wind());
    CHECK(world.wind_dir_active == 0u);

    g_world = nullptr;
}

void test_clock_speed_and_stock_restore()
{
    using namespace vise::core;
    FakeWeatherWorld world{};
    world.ms_per_minute = 2500; // Non-5000 stock baseline to verify capture & restore.
    g_world = &world;

    NativeRegistry registry;
    WeatherWindNativesState state{};
    bind_world(world, state);
    CHECK(register_weather_wind_natives(registry, state) == VISE_OK);

    auto get_ms = [&]() {
        NativeCallContext ctx{};
        CHECK(registry.invoke(clock_get_ms_per_minute_hash, ctx) == VISE_OK);
        return ctx.return_i32();
    };
    auto set_ms = [&](int32_t ms) {
        NativeCallContext ctx{};
        ctx.push_i32(ms);
        CHECK(registry.invoke(clock_set_ms_per_minute_hash, ctx) == VISE_OK);
        return ctx.return_u64() != 0u;
    };

    CHECK(get_ms() == 2500);

    // Reject out-of-range values (< 100 except 0, or > 600000).
    CHECK(!set_ms(-500));
    CHECK(!set_ms(99));
    CHECK(!set_ms(600001));
    CHECK(world.ms_per_minute == 2500);

    // Accept boundary values [100, 600000].
    CHECK(set_ms(100));
    CHECK(get_ms() == 100);
    CHECK(set_ms(600000));
    CHECK(get_ms() == 600000);

    // Passing 0 restores captured stock baseline (2500).
    CHECK(set_ms(0));
    CHECK(get_ms() == 2500);

    // Fresh state with no captured baseline: passing 0 restores default 5000.
    state.reset_tracking();
    world.ms_per_minute = 1234;
    CHECK(set_ms(0));
    CHECK(get_ms() == clock_default_ms_per_minute);

    g_world = nullptr;
}

void test_teardown_cleanup_restores_all_modified_globals()
{
    using namespace vise::core;
    FakeWeatherWorld world{};
    world.snow_override = -0.01f;
    world.wetness_override = 0.25f;
    world.wind_dir_vec = {0.0f, 1.0f, 0.0f, 0.0f};
    world.wind_dir_active = 0u;
    world.ms_per_minute = 5000;
    g_world = &world;

    NativeRegistry registry;
    WeatherWindNativesState state{};
    bind_world(world, state);
    CHECK(register_weather_wind_natives(registry, state) == VISE_OK);

    // Mutate all 4 override domains.
    {
        NativeCallContext ctx{};
        ctx.push_f32(0.9f);
        CHECK(registry.invoke(weather_set_snow_override_hash, ctx) == VISE_OK);
        CHECK(ctx.return_u64() == 1u);
    }
    {
        NativeCallContext ctx{};
        ctx.push_f32(0.8f);
        CHECK(registry.invoke(weather_set_wetness_override_hash, ctx) == VISE_OK);
        CHECK(ctx.return_u64() == 1u);
    }
    {
        NativeCallContext ctx{};
        ctx.push_f32(1.0f);
        ctx.push_f32(0.0f);
        ctx.push_f32(0.0f);
        CHECK(registry.invoke(wind_set_direction_override_hash, ctx) == VISE_OK);
        CHECK(ctx.return_u64() == 1u);
    }
    {
        NativeCallContext ctx{};
        ctx.push_i32(250);
        CHECK(registry.invoke(clock_set_ms_per_minute_hash, ctx) == VISE_OK);
        CHECK(ctx.return_u64() == 1u);
    }

    CHECK(std::fabs(world.snow_override - 0.9f) < 1e-6f);
    CHECK(std::fabs(world.wetness_override - 0.8f) < 1e-6f);
    CHECK(world.wind_dir_active == 1u);
    CHECK(std::fabs(world.wind_dir_vec[0] - 1.0f) < 1e-6f);
    CHECK(world.ms_per_minute == 250);

    // Teardown restores every modified global cleanly to stock.
    state.restore_all_overrides();

    CHECK(std::fabs(world.snow_override - (-0.01f)) < 1e-6f);
    CHECK(std::fabs(world.wetness_override - 0.25f) < 1e-6f);
    CHECK(world.wind_dir_active == 0u);
    CHECK(std::fabs(world.wind_dir_vec[0] - 0.0f) < 1e-6f);
    CHECK(std::fabs(world.wind_dir_vec[1] - 1.0f) < 1e-6f);
    CHECK(world.ms_per_minute == 5000);

    // Calling teardown a second time is a safe no-op (does not overwrite later game writes).
    world.ms_per_minute = 4200;
    state.restore_all_overrides();
    CHECK(world.ms_per_minute == 4200);

    g_world = nullptr;
}

void test_off_thread_and_fault_guard_latch()
{
    using namespace vise::core;
    FakeWeatherWorld world{};
    world.set_weather_hashes({0xB677829Fu});
    g_world = &world;

    NativeRegistry registry;
    WeatherWindNativesState state{};
    bind_world(world, state);
    CHECK(register_weather_wind_natives(registry, state) == VISE_OK);

    // Off-thread guard returns VISE_ERR_UNAVAILABLE.
    g_thread_ok = false;
    {
        NativeCallContext ctx{};
        CHECK(registry.invoke(weather_type_count_hash, ctx) == VISE_ERR_UNAVAILABLE);
        CHECK(registry.invoke(clock_get_ms_per_minute_hash, ctx) == VISE_ERR_UNAVAILABLE);
    }
    g_thread_ok = true;

    // Hardware fault on read is caught, reports once, and latches state.disabled.
    world.fault_on_read = true;
    {
        NativeCallContext ctx{};
        CHECK(registry.invoke(weather_get_wetness_hash, ctx) == VISE_OK);
        CHECK(std::fabs(ctx.return_f32() - 0.0f) < 1e-6f);
    }
    CHECK(world.fault_callbacks == 1);
    CHECK(state.disabled.load(std::memory_order_acquire));

    // Once latched disabled, all subsequent calls return VISE_ERR_UNAVAILABLE.
    world.fault_on_read = false;
    {
        NativeCallContext ctx{};
        CHECK(registry.invoke(weather_type_count_hash, ctx) == VISE_ERR_UNAVAILABLE);
        CHECK(registry.invoke(weather_get_snow_override_hash, ctx) == VISE_ERR_UNAVAILABLE);
        CHECK(registry.invoke(clock_get_ms_per_minute_hash, ctx) == VISE_ERR_UNAVAILABLE);
        ctx.push_f32(0.5f);
        CHECK(registry.invoke(weather_set_snow_override_hash, ctx) == VISE_ERR_UNAVAILABLE);
    }

    // Hardware fault on write also latches cleanly.
    state.disabled.store(false, std::memory_order_release);
    world.fault_on_write = true;
    {
        NativeCallContext ctx{};
        ctx.push_i32(1000);
        CHECK(registry.invoke(clock_set_ms_per_minute_hash, ctx) == VISE_OK);
        CHECK(ctx.return_u64() == 0u);
    }
    CHECK(world.fault_callbacks == 2);
    CHECK(state.disabled.load(std::memory_order_acquire));

    // Teardown does not attempt writes after a fault has latched.
    world.fault_on_write = false;
    state.restore_all_overrides();
    CHECK(world.fault_callbacks == 2);

    g_world = nullptr;
}

void test_default_guarded_read_write_helpers()
{
    using namespace vise::core;
    uint32_t out = 0xDEADBEEFu;
    CHECK(!default_weather_wind_read(0u, &out, sizeof(out)));
    CHECK(!default_weather_wind_read(0x1234u, &out, sizeof(out)));
    CHECK(!default_weather_wind_write(0u, &out, sizeof(out)));
    CHECK(!default_weather_wind_writable(0u, sizeof(out)));

    uint32_t slot = 0x11223344u;
    const auto addr = reinterpret_cast<uintptr_t>(&slot);
    CHECK(default_weather_wind_writable(addr, sizeof(slot)));
    CHECK(default_weather_wind_read(addr, &out, sizeof(out)));
    CHECK(out == 0x11223344u);

    const uint32_t next = 0x55667788u;
    CHECK(default_weather_wind_write(addr, &next, sizeof(next)));
    CHECK(slot == 0x55667788u);
}

} // namespace

int main()
{
    test_resolve_weather_wind_game();
    test_weather_table_bounds_and_clamping();
    test_snow_wetness_and_nan_refusal();
    test_wind_direction_normalization_and_validation();
    test_clock_speed_and_stock_restore();
    test_teardown_cleanup_restores_all_modified_globals();
    test_off_thread_and_fault_guard_latch();
    test_default_guarded_read_write_helpers();
    if (g_failures != 0) {
        std::fprintf(stderr, "vise_weather_wind_natives_tests: %d failure(s)\n", g_failures);
        return 1;
    }
    return 0;
}
