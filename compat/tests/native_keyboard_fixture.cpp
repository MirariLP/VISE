#include <windows.h>
#include <atomic>

// Emulate a slow disconnected slot. Record where it was queried so the
// regression test does not depend on wall-clock scheduling of its own tick.
static std::atomic<DWORD> driver_thread{};
static std::atomic<int> compat_mask_set_calls{};
static std::atomic<int> compat_mask_clear_calls{};
static std::atomic<WORD> compat_mask_last{};

extern "C" __declspec(dllexport) DWORD WINAPI vise_xinput_get_compat_state(DWORD index, void*)
{
    if (!index) {
        driver_thread.store(GetCurrentThreadId());
        Sleep(24);
    }
    return ERROR_DEVICE_NOT_CONNECTED;
}

extern "C" __declspec(dllexport) void WINAPI vise_xinput_set_compat_suppress_mask(WORD mask)
{
    compat_mask_last.store(mask);
    if (mask != 0u)
        compat_mask_set_calls.fetch_add(1);
    else
        compat_mask_clear_calls.fetch_add(1);
}

extern "C" __declspec(dllexport) void WINAPI compat_mask_reset()
{
    compat_mask_set_calls.store(0);
    compat_mask_clear_calls.store(0);
    compat_mask_last.store(0);
}

extern "C" __declspec(dllexport) int WINAPI compat_mask_sets()
{
    return compat_mask_set_calls.load();
}

extern "C" __declspec(dllexport) int WINAPI compat_mask_clears()
{
    return compat_mask_clear_calls.load();
}

extern "C" __declspec(dllexport) WORD WINAPI compat_mask_value()
{
    return compat_mask_last.load();
}

extern "C" __declspec(dllexport) DWORD WINAPI driver_thread_id()
{
    return driver_thread.load();
}

extern "C" __declspec(dllexport) SHORT WINAPI poll_async(int vk)
{
    return GetAsyncKeyState(vk);
}

extern "C" __declspec(dllexport) SHORT WINAPI poll_key(int vk)
{
    return GetKeyState(vk);
}
