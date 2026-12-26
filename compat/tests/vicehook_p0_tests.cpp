#include <vicehook/main.h>
#include <vise/compat/vicehook_host.hpp>
#include <vise/compat/vicehook_v010.h>
#include <vise/native_registry.hpp>
#include <vise/offline_core.hpp>

#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <string>

#ifdef _WIN32

namespace {

int fail(const char* message)
{
    std::fprintf(stderr, "vicehook_p0_tests FAIL: %s\n", message);
    return 1;
}

#define CHECK(cond)                                                     \
    do {                                                                \
        if (!(cond)) {                                                  \
            return fail(#cond);                                         \
        }                                                               \
    } while (0)

struct P0Fixture {
    vise::core::NativeRegistry natives;
    std::atomic<int> fault_native_calls{0};
    std::atomic<int> ok_native_calls{0};
    int fiber_steps = 0;
    bool fiber_ok = false;
    std::string fiber_err;

    bool register_natives()
    {
        using vise::core::NativeCallContext;
        bool ok = true;
        ok = ok && (natives.register_native(
                        0xDEAD0000BEEF0001ULL,
                        [](void* user, NativeCallContext&) noexcept -> vise_status_t {
                            auto* fx = static_cast<P0Fixture*>(user);
                            fx->fault_native_calls.fetch_add(1, std::memory_order_relaxed);
                            volatile int* bad = nullptr;
                            *bad = 42;
                            return VISE_OK;
                        },
                        this) == VISE_OK);
        ok = ok && (natives.register_native(
                        0x1111222233334444ULL,
                        [](void* user, NativeCallContext& call) noexcept -> vise_status_t {
                            auto* fx = static_cast<P0Fixture*>(user);
                            fx->ok_native_calls.fetch_add(1, std::memory_order_relaxed);
                            call.set_return_u64(0xCAFEULL, 0u);
                            return VISE_OK;
                        },
                        this) == VISE_OK);
        return ok;
    }
};

P0Fixture* g_p0_fx = nullptr;

void p0_fiber_main()
{
    auto* fx = g_p0_fx;
    if (!fx) {
        return;
    }

    // 1. Trigger 3 consecutive SEH faults on 0xDEAD0000BEEF0001ULL -> 4th/5th calls must be tripped.
    for (int i = 0; i < 5; ++i) {
        nativeInit(0xDEAD0000BEEF0001ULL);
        nativePush64(static_cast<uint64_t>(i));
        (void)nativeCall();
    }
    if (fx->fault_native_calls.load(std::memory_order_relaxed) != 3) {
        fx->fiber_err = "3-fault circuit breaker did not trip after 3 consecutive faults";
        WAIT(0);
        return;
    }

    // 2. Unrelated healthy native must still succeed after another native tripped.
    nativeInit(0x1111222233334444ULL);
    uint64_t* res = nativeCall();
    if (!res || res[0] != 0xCAFEULL || fx->ok_native_calls.load(std::memory_order_relaxed) != 1) {
        fx->fiber_err = "healthy native failed after unrelated native tripped";
        WAIT(0);
        return;
    }

    // 3. VH_BLOCK_MOUSE accepted by blockGameInput.
    blockGameInput(VH_BLOCK_MOUSE);

    fx->fiber_steps += 1;
    fx->fiber_ok = true;
    WAIT(0);
}

void p0_keyboard_block_fiber()
{
    blockGameInput(VH_BLOCK_KEYBOARD);
}

} // namespace

int test_vicehook_p0()
{
    // 1. Verify exact ordinal bindings @80, @81, @82.
    const HMODULE dll = GetModuleHandleW(L"ViceHook.dll");
    wchar_t file[MAX_PATH]{};
    CHECK(dll != nullptr && GetModuleFileNameW(dll, file, MAX_PATH) > 0);
    constexpr const char* p0_exports[] = {"getPadKind", "getMouseState", "getHookFeature"};
    for (int i = 0; i < 3; ++i) {
        const WORD ordinal = static_cast<WORD>(80 + i);
        const auto by_name = GetProcAddress(dll, p0_exports[i]);
        const auto by_ord = GetProcAddress(dll, MAKEINTRESOURCEA(ordinal));
        CHECK(by_name != nullptr && by_name == by_ord);
    }
    CHECK(getHookVersion() == 0x002200u);

    // 2. Verify vh_pad_kind_observe state transitions.
    {
        using namespace vise::compat;
        CHECK(vh_pad_kind_observe(0, false, false, false, false, 0) == 0);
        CHECK(vh_pad_kind_observe(0, true, false, false, false, 0) == VH_PAD_XBOX);
        CHECK(vh_pad_kind_observe(VH_PAD_XBOX, true, false, true, false, 5) == VH_PAD_XBOX);
        CHECK(vh_pad_kind_observe(VH_PAD_XBOX, true, false, true, true, 5) == VH_PAD_PLAYSTATION);
        CHECK(vh_pad_kind_observe(VH_PAD_PLAYSTATION, false, false, true, true, 1) == VH_PAD_OTHER);
    }

    // 3. Verify vh_mouse_eat + button/wheel helpers.
    {
        using namespace vise::compat;
        uint32_t btns = 0u;
        vh_mouse_set_button(btns, 1u, true);
        vh_mouse_set_button(btns, 2u, true);
        CHECK(btns == 3u);
        vh_mouse_set_button(btns, 1u, false);
        CHECK(btns == 2u);

        int32_t wheel = 0;
        vh_mouse_add_wheel(wheel, 120);
        vh_mouse_add_wheel(wheel, -60);
        CHECK(wheel == 60);

        CHECK(vh_mouse_eat(VH_BLOCK_MOUSE, true, 1u, true, 0u));
        CHECK(!vh_mouse_eat(VH_BLOCK_MOUSE, true, 1u, false, 1u));
        CHECK(vh_mouse_eat(VH_BLOCK_MOUSE, true, 1u, false, 0u));
        CHECK(!vh_mouse_eat(VH_BLOCK_MOUSE, false, 1u, true, 0u));
        CHECK(!vh_mouse_eat(0u, true, 1u, true, 0u));
    }

    // 3b. VH_BLOCK_KEYBOARD gating, 500 ms expiry, plugin and menu stay unblocked.
    {
        using namespace vise::compat;
        constexpr uint64_t armed = 1000u;
        constexpr uint64_t fresh = armed + 10u;
        constexpr uint64_t almost = armed + 499u;
        constexpr uint64_t expired = armed + 500u;

        CHECK(vh_keyboard_is_key(0x08) && vh_keyboard_is_key(0xFE));
        CHECK(!vh_keyboard_is_key(0x07) && !vh_keyboard_is_key(0xFF) && !vh_keyboard_is_key(VK_LBUTTON));

        CHECK(vh_keyboard_hide_key(VH_BLOCK_KEYBOARD, false, VhKeyCaller::Game, VK_ESCAPE, fresh, armed));
        CHECK(vh_keyboard_hide_key(VH_BLOCK_KEYBOARD, false, VhKeyCaller::Game, 'V', fresh, armed));
        CHECK(vh_keyboard_hide_key(VH_BLOCK_KEYBOARD, false, VhKeyCaller::Game, VK_SHIFT, fresh, armed));
        CHECK(!vh_keyboard_hide_key(VH_BLOCK_KEYBOARD, false, VhKeyCaller::Game, VK_LBUTTON, fresh, armed));
        CHECK(!vh_keyboard_hide_key(VH_BLOCK_KEYBOARD, false, VhKeyCaller::Game, 0xFF, fresh, armed));
        CHECK(!vh_keyboard_hide_key(VH_BLOCK_KEYBOARD, false, VhKeyCaller::Plugin, VK_ESCAPE, fresh, armed));
        CHECK(!vh_keyboard_hide_key(VH_BLOCK_KEYBOARD, false, VhKeyCaller::Plugin, 'V', fresh, armed));
        CHECK(!vh_keyboard_hide_key(VH_BLOCK_KEYBOARD, false, VhKeyCaller::ViseMenu, VK_ESCAPE, fresh, armed));
        CHECK(!vh_keyboard_hide_key(VH_BLOCK_KEYBOARD, false, VhKeyCaller::ViseMenu, 'V', fresh, armed));
        CHECK(vh_keyboard_hide_key(VH_BLOCK_KEYBOARD, false, VhKeyCaller::Game, VK_ESCAPE, almost, armed));
        CHECK(!vh_keyboard_hide_key(VH_BLOCK_KEYBOARD, false, VhKeyCaller::Game, VK_ESCAPE, expired, armed));
        CHECK(!vh_keyboard_hide_key(VH_BLOCK_KEYBOARD, false, VhKeyCaller::Game, 'V', expired, armed));
        CHECK(!vh_keyboard_hide_key(VH_BLOCK_KEYBOARD, false, VhKeyCaller::Game, VK_ESCAPE, fresh, 0u));
        CHECK(!vh_keyboard_hide_key(VH_BLOCK_KEYBOARD, false, VhKeyCaller::Game, VK_ESCAPE, armed - 1u, armed));
        CHECK(!vh_keyboard_hide_key(VH_BLOCK_PAD_NAV, false, VhKeyCaller::Game, VK_ESCAPE, fresh, armed));
        CHECK(!vh_keyboard_hide_key(VH_BLOCK_MOUSE, false, VhKeyCaller::Game, VK_ESCAPE, fresh, armed));

        CHECK(vh_keyboard_hide_key(0u, true, VhKeyCaller::Game, 'Z', fresh, armed));
        CHECK(vh_keyboard_hide_key(0u, true, VhKeyCaller::Game, VK_LBUTTON, fresh, armed));
        CHECK(!vh_keyboard_hide_key(0u, true, VhKeyCaller::Plugin, 'Z', fresh, armed));
        CHECK(!vh_keyboard_hide_key(0u, true, VhKeyCaller::ViseMenu, 'Z', fresh, armed));
        CHECK(!vh_keyboard_hide_key(0u, true, VhKeyCaller::Game, 'Z', expired, armed));

        CHECK(vh_keyboard_filter_async(0x8001, true) == 0);
        CHECK(vh_keyboard_filter_async(0x8001, false) == 0x8001);
        CHECK(vh_keyboard_clear_down_bit(static_cast<unsigned char>(0x81), true) == 0x01);
        CHECK(vh_keyboard_clear_down_bit(static_cast<unsigned char>(0x81), false) == 0x81);

        std::array<unsigned char, 256> state{};
        state.fill(static_cast<unsigned char>(0x81));
        for (int vk = 0; vk < 256; ++vk) {
            const bool hide = vh_keyboard_hide_key(VH_BLOCK_KEYBOARD, false, VhKeyCaller::Game, vk, fresh, armed);
            state[static_cast<size_t>(vk)] = vh_keyboard_clear_down_bit(state[static_cast<size_t>(vk)], hide);
        }
        CHECK(state[VK_ESCAPE] == 0x01);
        CHECK(state[static_cast<size_t>('V')] == 0x01);
        CHECK(state[VK_SHIFT] == 0x01);
        CHECK(state[VK_LBUTTON] == 0x81);

        std::array<unsigned char, 256> plugin_state{};
        plugin_state.fill(static_cast<unsigned char>(0x80));
        for (int vk = 0; vk < 256; ++vk) {
            const bool hide = vh_keyboard_hide_key(VH_BLOCK_KEYBOARD, false, VhKeyCaller::Plugin, vk, fresh, armed);
            plugin_state[static_cast<size_t>(vk)] =
                vh_keyboard_clear_down_bit(plugin_state[static_cast<size_t>(vk)], hide);
        }
        CHECK(plugin_state[VK_ESCAPE] == 0x80);
        CHECK(plugin_state[static_cast<size_t>('V')] == 0x80);
        CHECK(plugin_state[VK_LBUTTON] == 0x80);

        CHECK(vh_keyboard_force_raw_up(true, true));
        CHECK(!vh_keyboard_force_raw_up(false, true));
        CHECK(!vh_keyboard_force_raw_up(true, false));
        CHECK(vh_keyboard_raw_message(0x100u, true) == 0x101u);
        CHECK(vh_keyboard_raw_message(0x104u, true) == 0x105u);
        CHECK(vh_keyboard_raw_message(0x101u, true) == 0x101u);
        CHECK(vh_keyboard_raw_message(0x100u, false) == 0x100u);
        CHECK(vh_keyboard_raw_stride(25u) == 32u);
        CHECK(vh_keyboard_raw_stride(40u) == 40u);
        CHECK(vh_keyboard_raw_flags(0u, true) == 1u);
        CHECK(vh_keyboard_raw_flags(0x4u, true) == 0x5u);
        CHECK(vh_keyboard_raw_flags(0u, false) == 0u);
    }

    // 4. Verify getMouseState null/size guards and getHookFeature probes.
    {
        CHECK(getMouseState(nullptr) == FALSE);
        VhMouse small{};
        small.size = 4u;
        CHECK(getMouseState(&small) == FALSE);

        CHECK(getHookFeature(nullptr) == -1);
        CHECK(getHookFeature("") == -1);
        CHECK(getHookFeature("totallyUnknownFeatureXYZ") == -1);
        CHECK(getHookFeature("getPadKind") == 1);
        CHECK(getHookFeature("getMouseState") == 1);
        CHECK(getHookFeature("getHookFeature") == 1);
        CHECK(getHookFeature("memRead") == 1);
        CHECK(getHookFeature("audioPlay") == 1);
    }

    // 5. Verify off-fiber nativeCall refusal + in-fiber 3-fault SEH circuit breaker.
    {
        P0Fixture fx{};
        CHECK(fx.register_natives());
        g_p0_fx = &fx;

        vise::offline::Core core(nullptr, nullptr, true);
        core.set_native_registry(&fx.natives);
        std::array<uint8_t, 64> fake_image{};
        core.set_target_image(reinterpret_cast<uintptr_t>(fake_image.data()), fake_image.size(),
                              1794606036u, "1.0.2.1");

        vise::compat::ViceHookHostAttachment attachment(core);
        CHECK(attachment.attach_from_path(file, nullptr));

        // Off-fiber native call must be refused without invoking host.
        nativeInit(0x1111222233334444ULL);
        uint64_t* off_res = nativeCall();
        CHECK(off_res != nullptr && off_res[0] == 0u);
        CHECK(fx.ok_native_calls.load(std::memory_order_relaxed) == 0);
        CHECK(getPadKind() == 0);

        // Run fiber to verify 3-fault circuit breaker and healthy native isolation.
        const HMODULE fake_mod = reinterpret_cast<HMODULE>(0x24680ULL);
        scriptRegister(fake_mod, &p0_fiber_main);
        CHECK(core.dispatch(0.016) == VISE_OK);
        CHECK(core.dispatch(0.016) == VISE_OK);

        // Distinct module: scriptUnregister only flags a fiber that is still live,
        // and the next tick would also cancel a second script on the same module.
        const HMODULE keyboard_mod = reinterpret_cast<HMODULE>(static_cast<uintptr_t>(0x33400u));
        scriptRegister(keyboard_mod, &p0_keyboard_block_fiber);
        CHECK(core.dispatch(0.016) == VISE_OK);
        const auto& control = attachment.control();
        CHECK(control.key_blocked(VK_ESCAPE) == 1);
        CHECK(control.key_blocked(static_cast<uint32_t>('V')) == 1);
        CHECK(control.key_blocked(VK_LBUTTON) == 0);
        CHECK(core.dispatch(0.016) == VISE_OK);
        CHECK(getHookKey(VH_KEY_CONSOLE) == 0);
        const int reload_key = getHookKey(VH_KEY_RELOAD);
        const auto blocked_after_tick = [&](uint32_t vk) {
            return (vk != 0u && vk == static_cast<uint32_t>(reload_key)) ? 1 : 0;
        };
        CHECK(control.key_blocked(VK_ESCAPE) == blocked_after_tick(VK_ESCAPE));
        CHECK(control.key_blocked(static_cast<uint32_t>('V')) == blocked_after_tick(static_cast<uint32_t>('V')));
        CHECK(control.key_blocked(VK_LBUTTON) == 0);

        scriptUnregister(keyboard_mod);
        scriptUnregister(fake_mod);
        attachment.detach();
        g_p0_fx = nullptr;

        if (!fx.fiber_err.empty()) {
            return fail(fx.fiber_err.c_str());
        }
        CHECK(fx.fiber_ok && fx.fiber_steps == 1);
    }

    return 0;
}

#endif
