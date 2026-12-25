#include <vicehook/main.h>
#include <vise/compat/vicehook_host.hpp>
#include <vise/compat/vicehook_v010.h>

#include <array>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <cwchar>

namespace {
std::array<std::atomic<SHORT>, 256> physical{};
HWND window = nullptr;
bool searching = true;
bool pad_blocking = false;
int letters = 0;
int releases = 0;
int bad_flags = 0;

SHORT WINAPI physical_key(int vk)
{
    return vk >= 0 && vk < 256 ? physical[static_cast<std::size_t>(vk)].load() : 0;
}
HWND WINAPI foreground() { return window; }

BOOL WINAPI test_module(DWORD flags, LPCWSTR name, HMODULE* module)
{
    if (!flags && name && std::wcscmp(name, L"xinput1_4.dll") == 0)
        name = L"native_keyboard_fixture.dll";
    return GetModuleHandleExW(flags, name, module);
}

HMODULE WINAPI test_module_handle(LPCWSTR name)
{
    if (name && std::wcscmp(name, L"xinput1_4.dll") == 0)
        name = L"native_keyboard_fixture.dll";
    return GetModuleHandleW(name);
}

struct ImportPatch {
    void** slot = nullptr;
    void* original = nullptr;
    bool install(HMODULE module, const char* name, void* replacement)
    {
        auto* base = reinterpret_cast<unsigned char*>(module);
        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
        const auto rva = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress;
        auto* desc = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR*>(base + rva);
        for (; desc->Name; ++desc) {
            if (!desc->OriginalFirstThunk)
                continue;
            auto* names = reinterpret_cast<const IMAGE_THUNK_DATA*>(base + desc->OriginalFirstThunk);
            auto* iat = reinterpret_cast<IMAGE_THUNK_DATA*>(base + desc->FirstThunk);
            for (; names->u1.AddressOfData; ++names, ++iat) {
                if (IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal))
                    continue;
                const auto* import = reinterpret_cast<const IMAGE_IMPORT_BY_NAME*>(base + names->u1.AddressOfData);
                if (std::strcmp(import->Name, name) != 0)
                    continue;
                slot = reinterpret_cast<void**>(&iat->u1.Function);
                original = *slot;
                DWORD old = 0;
                if (!VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &old))
                    return false;
                *slot = replacement;
                DWORD ignored = 0;
                VirtualProtect(slot, sizeof(void*), old, &ignored);
                return true;
            }
        }
        return false;
    }
    ~ImportPatch()
    {
        if (!slot || !original)
            return;
        DWORD old = 0;
        if (VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &old)) {
            *slot = original;
            DWORD ignored = 0;
            VirtualProtect(slot, sizeof(void*), old, &ignored);
        }
    }
};

void handler(DWORD vk, WORD count, BYTE scan, BOOL extended, BOOL alt, BOOL previous, BOOL up)
{
    if (count != 1 || scan != (MapVirtualKeyW(vk, MAPVK_VK_TO_VSC) & 0xffu) ||
        extended || previous != up || (vk == VK_RIGHT && !alt))
        ++bad_flags;
    if (up) { ++releases; return; }
    if (vk == 'A') {
        char text[16]{};
        if (keyToText(vk, text, sizeof(text)) > 0)
            ++letters;
    } else if (vk == VK_BACK) {
        --letters;
    } else if (vk == VK_ESCAPE || vk == VK_RETURN) {
        searching = false;
    }
}
void search_script()
{
    while (searching) {
        blockGameInput(VH_BLOCK_KEYBOARD);
        blockGameKey(VK_ESCAPE);
        blockGameKey(VK_BACK);
        WAIT(0);
    }
}

void pad_block_script()
{
    while (pad_blocking) {
        blockGameInput(VH_BLOCK_PAD_NAV);
        WAIT(0);
    }
}
}

int test_vicehook_keyboard_search()
{
    const auto dll = GetModuleHandleW(L"ViceHook.dll");
    wchar_t path[MAX_PATH]{};
    if (!dll || !GetModuleFileNameW(dll, path, MAX_PATH))
        return 1;
    struct Window {
        Window() { window = CreateWindowExW(0, L"STATIC", L"keyboard fixture", 0, 0, 0, 1, 1, nullptr, nullptr, nullptr, nullptr); }
        ~Window() { DestroyWindow(window); window = nullptr; }
    } hidden;
    if (!window)
        return 1;
    vise::offline::Core core(nullptr, nullptr, true);
    vise::compat::ViceHookHostAttachment attachment(core);
    vise_vh_compat_services_v1 services{};
    services.size = sizeof(services);
    services.live_game = 1u;
    if (!attachment.attach_from_path(path, &services))
        return 1;
    struct Fixture {
        HMODULE module = LoadLibraryW(L"native_keyboard_fixture.dll");
        ~Fixture() { if (module) FreeLibrary(module); }
    } fixture;
    if (!fixture.module)
        return 1;
    const auto proc = GetProcAddress(fixture.module, "driver_thread_id");
    DWORD (WINAPI* driver_thread)() = nullptr;
    std::memcpy(&driver_thread, &proc, sizeof(proc));
    void (WINAPI* mask_reset)() = nullptr;
    int (WINAPI* mask_sets)() = nullptr;
    int (WINAPI* mask_clears)() = nullptr;
    WORD (WINAPI* mask_value)() = nullptr;
    const auto p_reset = GetProcAddress(fixture.module, "compat_mask_reset");
    const auto p_sets = GetProcAddress(fixture.module, "compat_mask_sets");
    const auto p_clears = GetProcAddress(fixture.module, "compat_mask_clears");
    const auto p_value = GetProcAddress(fixture.module, "compat_mask_value");
    std::memcpy(&mask_reset, &p_reset, sizeof(mask_reset));
    std::memcpy(&mask_sets, &p_sets, sizeof(mask_sets));
    std::memcpy(&mask_clears, &p_clears, sizeof(mask_clears));
    std::memcpy(&mask_value, &p_value, sizeof(mask_value));
    ImportPatch keys, focus, modules, mod_handle;
    if (!driver_thread || !mask_reset || !mask_sets || !mask_clears || !mask_value ||
        !modules.install(dll, "GetModuleHandleExW", reinterpret_cast<void*>(&test_module)) ||
        !mod_handle.install(dll, "GetModuleHandleW", reinterpret_cast<void*>(&test_module_handle)) ||
        !keys.install(dll, "GetAsyncKeyState", reinterpret_cast<void*>(&physical_key)) ||
        !focus.install(dll, "GetForegroundWindow", reinterpret_cast<void*>(&foreground)))
        return 1;
    keyboardHandlerRegister(&handler);
    const auto module = reinterpret_cast<HMODULE>(&search_script);
    int failures = 0;
    const auto check = [&](bool ok) { if (!ok) ++failures; };
    const auto tick = [&] { check(core.dispatch(0.016) == VISE_OK); };
    const auto press = [&](int vk) {
        physical[static_cast<std::size_t>(vk)].store(static_cast<SHORT>(0x8000u));
        tick();
    };
    const auto release = [&](int vk) {
        physical[static_cast<std::size_t>(vk)].store(0);
        tick();
    };
    // Establish a real WndProc source first. The text guard subsequently eats
    // every WM_KEY*/WM_CHAR; only unfiltered ViceHook polling can see input.
    check(core.dispatch_key(VK_F4, true, 0) == VISE_OK);
    check(core.dispatch_key(VK_F4, false, 0) == VISE_OK);
    tick();
    for (int close : {VK_ESCAPE, VK_RETURN}) {
        searching = true;
        letters = 0;
        releases = 0;
        scriptRegister(module, &search_script);
        tick();
        check(attachment.control().key_blocked('A') == 1);
        // One tick, including a late repeat and release, with game input masked.
        for (DWORD key : {static_cast<DWORD>('A'), DWORD(VK_BACK), DWORD(VK_RIGHT)}) {
            check(core.dispatch_key(key, true, VISE_KEY_MOD_ALT) == VISE_OK);
            check(core.dispatch_key(key, true, VISE_KEY_MOD_ALT | VISE_KEY_MOD_REPEAT) == VISE_OK);
            check(core.dispatch_key(key, false, VISE_KEY_MOD_ALT) == VISE_OK);
            tick();
        }
        check(letters == 0 && releases == 3 && bad_flags == 0);
        press('A');
        check(letters == 1);
        release('A');
        press(VK_BACK);
        check(letters == 0);
        release(VK_BACK);
        check(releases >= 2);
        press(close);
        check(!searching && bad_flags == 0);
        check(attachment.control().key_blocked('A') == 0);
        release(close);
        scriptUnregister(module);
        tick();
    }
    // Continuous per-frame VH_BLOCK_PAD_NAV must hold the compat suppress mask
    // steady without dropping to 0 between ticks (prevents XInputGetStateEx tap
    // chatter / runaway menu scroll in Kerosene), then release once when stopped.
    mask_reset();
    pad_blocking = true;
    const auto pad_module = reinterpret_cast<HMODULE>(&pad_block_script);
    scriptRegister(pad_module, &pad_block_script);
    for (int i = 0; i < 5; ++i)
        tick();
    check(mask_value() == 0x300Fu);
    check(mask_sets() == 1);
    check(mask_clears() == 0);
    pad_blocking = false;
    tick(); // fiber exits without calling blockGameInput(VH_BLOCK_PAD_NAV)
    tick(); // next tick observes no VH_BLOCK_PAD_NAV and releases suppression once
    check(mask_value() == 0u);
    check(mask_clears() == 1);
    tick();
    check(mask_clears() == 1);
    scriptUnregister(pad_module);
    tick();

    for (int i = 0; i < 500 && !driver_thread(); ++i)
        Sleep(2);
    check(driver_thread() && driver_thread() != GetCurrentThreadId());
    keyboardHandlerUnregister(&handler);
    attachment.detach();
    if (failures)
        std::fprintf(stderr, "keyboard search: %d failures\n", failures);
    return failures ? 1 : 0;
}

int test_vicehook_keyboard_imports()
{
    const auto dll = GetModuleHandleW(L"ViceHook.dll");
    wchar_t path[MAX_PATH]{};
    if (!dll || !GetModuleFileNameW(dll, path, MAX_PATH))
        return 1;
    const auto exe = GetModuleHandleW(nullptr);
    ImportPatch host_async, host_key;
    if (!host_async.install(exe, "GetAsyncKeyState", reinterpret_cast<void*>(&physical_key)) ||
        !host_key.install(exe, "GetKeyState", reinterpret_cast<void*>(&physical_key)))
        return 1;
    physical[VK_INSERT].store(static_cast<SHORT>(0x8000u));
    physical[VK_F4].store(static_cast<SHORT>(0x8000u));

    int failures = 0;
    const auto check = [&](bool ok) { if (!ok) ++failures; };
    for (bool load_early : {true, false}) {
        struct NativeModule {
            HMODULE handle = nullptr;
            ~NativeModule() { if (handle) FreeLibrary(handle); }
        } mod;
        ImportPatch mod_async, mod_key;
        using Poll = SHORT(WINAPI*)(int);
        Poll poll_async = nullptr, poll_key = nullptr;
        const auto load_mod = [&]() {
            mod.handle = LoadLibraryW(L"native_keyboard_fixture.dll");
            if (!mod.handle)
                return false;
            const auto async_proc = GetProcAddress(mod.handle, "poll_async");
            const auto key_proc = GetProcAddress(mod.handle, "poll_key");
            std::memcpy(&poll_async, &async_proc, sizeof(poll_async));
            std::memcpy(&poll_key, &key_proc, sizeof(poll_key));
            return poll_async && poll_key &&
                   mod_async.install(mod.handle, "GetAsyncKeyState", reinterpret_cast<void*>(&physical_key)) &&
                   mod_key.install(mod.handle, "GetKeyState", reinterpret_cast<void*>(&physical_key));
        };
        vise::offline::Core core(nullptr, nullptr, true);
        vise::compat::ViceHookHostAttachment attachment(core);
        vise_vh_compat_services_v1 services{};
        services.size = sizeof(services);
        services.live_game = 1u;
        if (load_early && !load_mod())
            return 1;
        if (!attachment.attach_from_path(path, &services))
            return 1;
        if (!load_early && !load_mod())
            return 1;

        // Keep the block armed across multiple polls. Both menu hotkeys must
        // remain visible in native mods, while the host sees them as released.
        for (int i = 0; i < 3; ++i) {
            blockGameInput(VH_BLOCK_KEYBOARD);
        blockGameKey(VK_ESCAPE);
        blockGameKey(VK_BACK);
            for (int vk : {VK_INSERT, VK_F4}) {
                check(GetAsyncKeyState(vk) == 0);
                check(GetKeyState(vk) == 0);
                check(poll_async(vk) == physical_key(vk));
                check(poll_key(vk) == physical_key(vk));
            }
        }
        Sleep(static_cast<DWORD>(vise::compat::kVhKeyboardBlockExpiryMs + 20u));
        check(GetAsyncKeyState(VK_INSERT) == physical_key(VK_INSERT));
        check(GetKeyState(VK_F4) == physical_key(VK_F4));
        attachment.detach();
        check(GetAsyncKeyState(VK_INSERT) == physical_key(VK_INSERT));
        check(GetKeyState(VK_F4) == physical_key(VK_F4));
    }
    if (failures)
        std::fprintf(stderr, "keyboard imports: %d failures\n", failures);
    return failures ? 1 : 0;
}
