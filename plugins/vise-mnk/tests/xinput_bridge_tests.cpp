// XInputVirtualBridge against the real XInput proxy DLL: merge mode and raw reads.

#include "xinput_bridge.hpp"

#include <cstdint>
#include <cstdio>
#include <string>

namespace {

using GetVirtualPadModeFn = std::uint32_t(__cdecl*)(void);
using GetRawStateFn = DWORD(WINAPI*)(DWORD, void*);
using SetCompatSuppressMaskFn = void(WINAPI*)(std::uint16_t);

int fail(const char* msg)
{
    std::fprintf(stderr, "vise_mnk_xinput_bridge_tests FAIL: %s\n", msg);
    return 1;
}

std::wstring utf8_to_wide(const char* s)
{
    const int needed = MultiByteToWideChar(CP_UTF8, 0, s, -1, nullptr, 0);
    if (needed <= 1) {
        return {};
    }
    std::wstring out(static_cast<std::size_t>(needed - 1), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s, -1, out.data(), needed);
    return out;
}

} // namespace

int main(int argc, char** argv)
{
    if (argc < 2) {
        return fail("missing path to xinput1_4.dll");
    }
    SetEnvironmentVariableW(L"VISE_XINPUT_NO_BOOTSTRAP", L"1");

    vise_mnk::XInputVirtualBridge bridge{};

    // Asked for before the proxy is loaded: remembered, applied once attached.
    if (bridge.set_virtual_pad_merge(true)) {
        return fail("set_virtual_pad_merge must report false while no proxy is attached");
    }

    const std::wstring dll_path = utf8_to_wide(argv[1]);
    HMODULE proxy = LoadLibraryExW(
        dll_path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (proxy == nullptr) {
        return fail("could not load xinput1_4.dll");
    }
    const auto get_mode = reinterpret_cast<GetVirtualPadModeFn>(
        reinterpret_cast<void*>(GetProcAddress(proxy, "vise_xinput_get_virtual_pad_mode")));
    const auto get_raw_state = reinterpret_cast<GetRawStateFn>(
        reinterpret_cast<void*>(GetProcAddress(proxy, "vise_xinput_get_raw_state")));
    const auto set_compat_suppress_mask = reinterpret_cast<SetCompatSuppressMaskFn>(
        reinterpret_cast<void*>(GetProcAddress(proxy, "vise_xinput_set_compat_suppress_mask")));
    if (get_mode == nullptr || get_raw_state == nullptr || set_compat_suppress_mask == nullptr) {
        return fail("the proxy is missing required VISE xinput exports");
    }

    if (!bridge.attach()) {
        return fail("attach to the proxy failed");
    }
    if (get_mode() != 1u) {
        return fail("attach must apply a merge request made before it");
    }
    if (!bridge.set_virtual_pad_merge(false) || get_mode() != 0u) {
        return fail("set_virtual_pad_merge(false) must put the proxy in fallback mode");
    }
    if (!bridge.set_virtual_pad_merge(true) || get_mode() != 1u) {
        return fail("set_virtual_pad_merge(true) must put the proxy in merge mode");
    }

    // Raw reads go to the proxy's vise_xinput_get_raw_state: the same answer.
    vise_mnk::RawPadState raw{};
    std::uint8_t direct[16]{};
    const bool bridge_has_pad = bridge.get_raw_state(0u, raw);
    const bool proxy_has_pad = get_raw_state(0u, direct) == ERROR_SUCCESS;
    if (bridge_has_pad != proxy_has_pad) {
        return fail("get_raw_state(0) must agree with vise_xinput_get_raw_state about a real pad on slot 0");
    }
    if (bridge.get_raw_state(4u, raw)) {
        return fail("get_raw_state must report no pad for slot 4");
    }

    // Compat suppress mask (set by ViceHook menus such as Kerosene) must be visible to vise-mnk.
    if (bridge.compat_suppress_mask() != 0u) {
        return fail("initial compat_suppress_mask must be 0");
    }
    set_compat_suppress_mask(0x300Fu);
    if (bridge.compat_suppress_mask() != 0x300Fu) {
        return fail("compat_suppress_mask must reflect vise_xinput_set_compat_suppress_mask");
    }
    set_compat_suppress_mask(0u);
    if (bridge.compat_suppress_mask() != 0u) {
        return fail("clearing compat suppress mask must be reflected immediately");
    }

    // Detaching hands the proxy back in fallback mode.
    bridge.detach();
    if (get_mode() != 0u) {
        return fail("detach must put the proxy back in fallback mode");
    }
    if (bridge.set_virtual_pad_merge(true) || get_mode() != 0u) {
        return fail("after detach a merge request must wait for the next attach");
    }

    FreeLibrary(proxy);
    std::printf("vise_mnk_xinput_bridge_tests: all checks passed\n");
    return 0;
}
