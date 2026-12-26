#include <vise/dx12_hook_discovery.hpp>

#ifdef _WIN32

#include <vise/core_config.hpp>

#include <d3d12.h>
#include <dxgi1_4.h>
#include <wrl/client.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <thread>

namespace vise::core {
namespace {

using Microsoft::WRL::ComPtr;

BOOL CALLBACK find_visible_process_window(HWND window, LPARAM param) noexcept
{
    DWORD pid = 0;
    GetWindowThreadProcessId(window, &pid);
    if (pid != GetCurrentProcessId() || !IsWindowVisible(window))
        return TRUE;

    *reinterpret_cast<bool*>(param) = true;
    return FALSE;
}

constexpr UINT kProbeWidth = 64u;
constexpr UINT kProbeHeight = 64u;
constexpr UINT kProbeBufferCount = 2u;

std::atomic<uint64_t> g_probe_class_sequence{0u};

HRESULT last_win32_hr() noexcept
{
    const DWORD error = GetLastError();
    return (error != 0u) ? HRESULT_FROM_WIN32(error) : E_FAIL;
}

void append_literal(wchar_t* dst,
                    std::size_t capacity,
                    std::size_t& pos,
                    const wchar_t* text) noexcept
{
    if (dst == nullptr || text == nullptr || capacity == 0u)
        return;

    while (*text != L'\0' && pos + 1u < capacity) {
        dst[pos++] = *text++;
    }
    dst[pos] = L'\0';
}

void append_hex(wchar_t* dst,
                std::size_t capacity,
                std::size_t& pos,
                uint64_t value) noexcept
{
    static constexpr wchar_t kHexDigits[] = L"0123456789ABCDEF";
    if (dst == nullptr || capacity == 0u)
        return;

    wchar_t reversed[16]{};
    std::size_t count = 0u;
    do {
        reversed[count++] = kHexDigits[value & 0xFu];
        value >>= 4u;
    } while (value != 0u && count < 16u);

    while (count > 0u && pos + 1u < capacity) {
        dst[pos++] = reversed[--count];
    }
    dst[pos] = L'\0';
}

LRESULT CALLBACK probe_window_proc(HWND hwnd,
                                   UINT message,
                                   WPARAM wparam,
                                   LPARAM lparam)
{
    return DefWindowProcW(hwnd, message, wparam, lparam);
}

HINSTANCE current_module_instance() noexcept
{
    HMODULE module = nullptr;
    const DWORD flags = GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                        GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT;
    if (GetModuleHandleExW(flags, reinterpret_cast<LPCWSTR>(&g_probe_class_sequence), &module) &&
        module != nullptr) {
        return module;
    }
    return GetModuleHandleW(nullptr);
}

struct TempProbeWindow {
    HINSTANCE instance = nullptr;
    HWND hwnd = nullptr;
    wchar_t class_name[96]{};
    bool class_registered = false;

    ~TempProbeWindow() noexcept
    {
        if (hwnd != nullptr) {
            DestroyWindow(hwnd);
            hwnd = nullptr;
        }
        if (class_registered) {
            UnregisterClassW(class_name, instance);
            class_registered = false;
        }
    }

    TempProbeWindow() noexcept = default;
    TempProbeWindow(const TempProbeWindow&) = delete;
    TempProbeWindow& operator=(const TempProbeWindow&) = delete;

    HRESULT create() noexcept
    {
        instance = current_module_instance();

        const uint64_t seq = g_probe_class_sequence.fetch_add(1u, std::memory_order_relaxed) + 1u;
        std::size_t pos = 0u;
        append_literal(class_name, sizeof(class_name) / sizeof(class_name[0]), pos, L"ViseDx12Probe_");
        append_hex(class_name, sizeof(class_name) / sizeof(class_name[0]), pos,
                   static_cast<uint64_t>(GetCurrentProcessId()));
        append_literal(class_name, sizeof(class_name) / sizeof(class_name[0]), pos, L"_");
        append_hex(class_name, sizeof(class_name) / sizeof(class_name[0]), pos,
                   static_cast<uint64_t>(GetCurrentThreadId()));
        append_literal(class_name, sizeof(class_name) / sizeof(class_name[0]), pos, L"_");
        append_hex(class_name, sizeof(class_name) / sizeof(class_name[0]), pos, seq);

        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.style = CS_HREDRAW | CS_VREDRAW;
        wc.lpfnWndProc = probe_window_proc;
        wc.hInstance = instance;
        wc.lpszClassName = class_name;

        if (RegisterClassExW(&wc) == 0u)
            return last_win32_hr();
        class_registered = true;

        const DWORD style = WS_OVERLAPPEDWINDOW;
        RECT rect{0, 0, static_cast<LONG>(kProbeWidth), static_cast<LONG>(kProbeHeight)};
        if (!AdjustWindowRect(&rect, style, FALSE))
            return last_win32_hr();

        hwnd = CreateWindowExW(
            0u,
            class_name,
            L"VISE DX12 Probe",
            style,
            CW_USEDEFAULT,
            CW_USEDEFAULT,
            rect.right - rect.left,
            rect.bottom - rect.top,
            nullptr,
            nullptr,
            instance,
            nullptr);
        if (hwnd == nullptr)
            return last_win32_hr();

        return S_OK;
    }
};

struct TempDx12Objects {
    ComPtr<IDXGIFactory4> factory;
    ComPtr<IDXGIAdapter1> adapter;
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12CommandQueue> command_queue;
    ComPtr<IDXGISwapChain1> swap_chain1;
    ComPtr<IDXGISwapChain3> swap_chain;
    bool using_warp = false;

    ~TempDx12Objects() noexcept
    {
        swap_chain.Reset();
        swap_chain1.Reset();
        command_queue.Reset();
        device.Reset();
        adapter.Reset();
        factory.Reset();
    }

    TempDx12Objects() noexcept = default;
    TempDx12Objects(const TempDx12Objects&) = delete;
    TempDx12Objects& operator=(const TempDx12Objects&) = delete;

    HRESULT create_warp_device() noexcept
    {
        ComPtr<IDXGIAdapter1> warp_adapter;
        HRESULT hr = factory->EnumWarpAdapter(IID_PPV_ARGS(&warp_adapter));
        if (FAILED(hr))
            return hr;

        ComPtr<ID3D12Device> warp_device;
        hr = D3D12CreateDevice(warp_adapter.Get(),
                               D3D_FEATURE_LEVEL_11_0,
                               IID_PPV_ARGS(&warp_device));
        if (FAILED(hr))
            return hr;

        adapter = warp_adapter;
        device = warp_device;
        using_warp = true;
        return S_OK;
    }

    HRESULT create_hardware_device() noexcept
    {
        HRESULT last_hr = DXGI_ERROR_NOT_FOUND;
        for (UINT index = 0u;; ++index) {
            ComPtr<IDXGIAdapter1> candidate;
            const HRESULT enum_hr = factory->EnumAdapters1(index, &candidate);
            if (enum_hr == DXGI_ERROR_NOT_FOUND)
                break;
            if (FAILED(enum_hr))
                return enum_hr;

            DXGI_ADAPTER_DESC1 desc{};
            if (FAILED(candidate->GetDesc1(&desc)))
                continue;
            if ((desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0u)
                continue;

            ComPtr<ID3D12Device> hw_device;
            const HRESULT create_hr = D3D12CreateDevice(candidate.Get(),
                                                        D3D_FEATURE_LEVEL_11_0,
                                                        IID_PPV_ARGS(&hw_device));
            if (SUCCEEDED(create_hr)) {
                adapter = candidate;
                device = hw_device;
                using_warp = false;
                return S_OK;
            }
            last_hr = create_hr;
        }
        return last_hr;
    }

    HRESULT initialize(HWND hwnd, bool prefer_warp) noexcept
    {
        HRESULT hr = CreateDXGIFactory1(IID_PPV_ARGS(&factory));
        if (FAILED(hr))
            return hr;

        if (prefer_warp) {
            hr = create_warp_device();
            if (FAILED(hr))
                hr = create_hardware_device();
        } else {
            hr = create_hardware_device();
            if (FAILED(hr))
                hr = create_warp_device();
        }
        if (FAILED(hr))
            return hr;

        D3D12_COMMAND_QUEUE_DESC queue_desc{};
        queue_desc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        queue_desc.Priority = D3D12_COMMAND_QUEUE_PRIORITY_NORMAL;
        queue_desc.Flags = D3D12_COMMAND_QUEUE_FLAG_NONE;
        queue_desc.NodeMask = 0u;

        hr = device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&command_queue));
        if (FAILED(hr))
            return hr;

        DXGI_SWAP_CHAIN_DESC1 swap_desc{};
        swap_desc.Width = kProbeWidth;
        swap_desc.Height = kProbeHeight;
        swap_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        swap_desc.Stereo = FALSE;
        swap_desc.SampleDesc.Count = 1u;
        swap_desc.SampleDesc.Quality = 0u;
        swap_desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        swap_desc.BufferCount = kProbeBufferCount;
        swap_desc.Scaling = DXGI_SCALING_STRETCH;
        swap_desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        swap_desc.AlphaMode = DXGI_ALPHA_MODE_UNSPECIFIED;
        swap_desc.Flags = 0u;

        hr = factory->CreateSwapChainForHwnd(command_queue.Get(),
                                             hwnd,
                                             &swap_desc,
                                             nullptr,
                                             nullptr,
                                             &swap_chain1);
        if (FAILED(hr))
            return hr;

        (void)factory->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);

        hr = swap_chain1.As(&swap_chain);
        if (FAILED(hr))
            return hr;

        return S_OK;
    }
};

} // namespace

bool dx12_overlay_ready() noexcept
{
    const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    if (ntdll != nullptr && GetProcAddress(ntdll, "wine_get_version") != nullptr)
        return true;

    if (GetModuleHandleW(L"D3D12Core.dll") == nullptr)
        return false;

    bool visible = false;
    EnumWindows(&find_visible_process_window, reinterpret_cast<LPARAM>(&visible));
    return visible;
}

bool wait_for_dx12_overlay_ready(std::stop_token stop,
                                 bool (*install_pending)() noexcept,
                                 bool (*boot_settled)() noexcept)
{
    // Boot settle is checked first so the long VODKA shader compile does not
    // spend 30-90s calling EnumWindows. Neither check creates a D3D12 device.
    const auto ready = [install_pending, boot_settled] {
        if (boot_settled != nullptr && !boot_settled())
            return false;
        if (install_pending != nullptr && install_pending())
            return false;
        return dx12_overlay_ready();
    };
    if (stop.stop_requested() || ready())
        return !stop.stop_requested();

    std::mutex mutex;
    std::condition_variable_any wake;
    std::unique_lock lock(mutex);
    while (!stop.stop_requested()) {
        if (wake.wait_for(lock, stop, std::chrono::milliseconds(50), ready))
            return !stop.stop_requested();
    }
    return false;
}

Dx12ProbeMatch compare_dx12_probes(const Dx12VtableDiscovery& first,
                                   const Dx12VtableDiscovery& second) noexcept
{
    const auto executable = [](const void* address) {
        MEMORY_BASIC_INFORMATION info{};
        constexpr DWORD flags = PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE |
                                PAGE_EXECUTE_WRITECOPY;
        return address && VirtualQuery(address, &info, sizeof(info)) == sizeof(info) &&
               info.State == MEM_COMMIT && !(info.Protect & PAGE_GUARD) && (info.Protect & flags);
    };
    const auto valid = [&](const Dx12VtableDiscovery& probe) {
        return SUCCEEDED(probe.hr) && executable(probe.swapchain_present) &&
               executable(probe.swapchain_resize_buffers) && executable(probe.command_queue_execute_lists);
    };
    if (!valid(first) || !valid(second))
        return Dx12ProbeMatch::invalid;
    if (first.swapchain_present != second.swapchain_present ||
        first.swapchain_resize_buffers != second.swapchain_resize_buffers ||
        first.command_queue_execute_lists != second.command_queue_execute_lists)
        return Dx12ProbeMatch::wrapped;
    return Dx12ProbeMatch::shared;
}

Dx12VtableDiscovery probe_dx12_vtables(bool prefer_warp) noexcept
{
    // Temporary D3D12CreateDevice + swap chain, released before return.
    // Live installers must call this only after evaluate_overlay_probe()
    // returns probe. During VODKA boot this collides with nvwgf2umx
    // PipelineMake / PipelineWait and the process never reaches frame 3's
    // script tick. Unit tests and the DX12 fixture call it on purpose.
    Dx12VtableDiscovery result{};

    // Declaration order guarantees all DX12/DXGI objects are released before
    // the temporary HWND and window class are destroyed.
    TempProbeWindow window;
    HRESULT hr = window.create();
    if (FAILED(hr)) {
        result.hr = hr;
        return result;
    }

    TempDx12Objects dx12;
    hr = dx12.initialize(window.hwnd, prefer_warp);
    if (FAILED(hr)) {
        result.hr = hr;
        return result;
    }

    void** const swapchain_vtable = *reinterpret_cast<void***>(dx12.swap_chain.Get());
    void** const queue_vtable = *reinterpret_cast<void***>(dx12.command_queue.Get());
    if (swapchain_vtable == nullptr || queue_vtable == nullptr) {
        result.hr = E_POINTER;
        return result;
    }

    void* const present = swapchain_vtable[Dx12VtableDiscovery::swapchain_present_slot];
    void* const resize_buffers = swapchain_vtable[Dx12VtableDiscovery::swapchain_resize_buffers_slot];
    void* const execute_lists = queue_vtable[Dx12VtableDiscovery::command_queue_execute_lists_slot];
    if (present == nullptr || resize_buffers == nullptr || execute_lists == nullptr) {
        result.hr = E_POINTER;
        return result;
    }

    result.swapchain_present = present;
    result.swapchain_resize_buffers = resize_buffers;
    result.command_queue_execute_lists = execute_lists;
    result.used_warp = dx12.using_warp;
    result.hr = S_OK;
    return result;
}

namespace {

// Same names as frame_gen_module_kind() and scripts/vise-manage.py
// FRAME_GEN_MODULE_FILES. nvngx_dlss.dll is upscale-only and is not listed.
constexpr const wchar_t* kFrameGenFiles[] = {
    L"sl.interposer.dll",
    L"sl.dlss_g.dll",
    L"sl.dlssg.dll",
    L"nvngx_dlssg.dll",
    L"amd_fidelityfx_dx12.dll",
    L"amd_fidelityfx_framegeneration_dx12.dll",
    L"ffx_framegeneration_dx12.dll",
    L"ffx_frameinterpolation_x64.dll",
    L"libxess_fg.dll",
};

constexpr const wchar_t* kFrameGenSubdirs[] = {
    L"plugins",
    L"mods",
    L"bin",
    L"streamline",
    L"nvidia",
    L"ngx",
    L"_nvngx",
};

constexpr LONG kFrameGenSharedMagic = 0x56474631L; // 'VFG1'

struct FrameGenSharedHooks {
    volatile LONG magic;
    volatile LONG version;
    void* volatile slots[frame_gen_slot_count];
    void* volatile reals[frame_gen_slot_count];
};

struct FrameGenWatch {
    std::mutex mutex;
    std::condition_variable wake;
    std::atomic<bool> stop{false};
    std::atomic<bool> started{false};
    std::thread thread;

    ~FrameGenWatch()
    {
        stop.store(true, std::memory_order_release);
        wake.notify_all();
        if (thread.joinable())
            thread.join();
    }
};

FrameGenWatch& frame_gen_watch()
{
    static FrameGenWatch watch;
    return watch;
}

std::atomic<bool> g_frame_gen_install_skipped{false};
std::atomic<bool> g_frame_gen_shared_slots_restored{false};

bool append_wide_path(wchar_t* dst,
                      std::size_t capacity,
                      const wchar_t* dir,
                      const wchar_t* leaf) noexcept
{
    if (dst == nullptr || dir == nullptr || leaf == nullptr || capacity == 0u)
        return false;

    std::size_t index = 0u;
    for (; dir[index] != L'\0'; ++index) {
        if (index + 1u >= capacity)
            return false;
        dst[index] = dir[index];
    }
    if (index > 0u && dir[index - 1u] != L'\\' && dir[index - 1u] != L'/') {
        if (index + 1u >= capacity)
            return false;
        dst[index++] = L'\\';
    }
    for (std::size_t leaf_index = 0u; leaf[leaf_index] != L'\0'; ++leaf_index) {
        if (index + 1u >= capacity)
            return false;
        dst[index++] = leaf[leaf_index];
    }
    dst[index] = L'\0';
    return true;
}

bool regular_file_exists(const wchar_t* path) noexcept
{
    if (path == nullptr)
        return false;
    const DWORD attributes = GetFileAttributesW(path);
    return attributes != INVALID_FILE_ATTRIBUTES &&
           (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0u;
}

bool module_exports_streamline(const wchar_t* module_name) noexcept
{
    const HMODULE module = GetModuleHandleW(module_name);
    if (module == nullptr)
        return false;
    return GetProcAddress(module, "slInit") != nullptr ||
           GetProcAddress(module, "slSetD3DDevice") != nullptr;
}

bool narrow_ascii_base(const wchar_t* path, char* out, std::size_t capacity) noexcept
{
    if (path == nullptr || out == nullptr || capacity == 0u)
        return false;
    const wchar_t* base = path;
    for (const wchar_t* cursor = path; *cursor != L'\0'; ++cursor) {
        if (*cursor == L'\\' || *cursor == L'/')
            base = cursor + 1;
    }
    std::size_t index = 0u;
    for (; base[index] != L'\0'; ++index) {
        if (index + 1u >= capacity || base[index] > 127)
            return false;
        out[index] = static_cast<char>(base[index]);
    }
    out[index] = '\0';
    return true;
}

bool host_exe_path(wchar_t* path, std::size_t capacity) noexcept
{
    if (path == nullptr || capacity < 2u || capacity > static_cast<std::size_t>(MAX_PATH))
        return false;
    const DWORD written = GetModuleFileNameW(nullptr, path, static_cast<DWORD>(capacity));
    return written != 0u && static_cast<std::size_t>(written) < capacity;
}

bool frame_gen_module_is_loaded() noexcept
{
    for (const wchar_t* file_name : kFrameGenFiles) {
        if (GetModuleHandleW(file_name) != nullptr)
            return true;
    }
    return module_exports_streamline(L"dxgi.dll") || module_exports_streamline(L"d3d12.dll") ||
           module_exports_streamline(L"d3d11.dll");
}

bool frame_gen_module_is_beside_host() noexcept
{
    wchar_t directory[MAX_PATH]{};
    if (!host_exe_path(directory, MAX_PATH))
        return false;
    wchar_t* slash = nullptr;
    for (wchar_t* cursor = directory; *cursor != L'\0'; ++cursor) {
        if (*cursor == L'\\' || *cursor == L'/')
            slash = cursor;
    }
    if (slash == nullptr)
        return false;
    *slash = L'\0';

    for (const wchar_t* file_name : kFrameGenFiles) {
        wchar_t full[MAX_PATH]{};
        if (append_wide_path(full, MAX_PATH, directory, file_name) && regular_file_exists(full))
            return true;
        for (const wchar_t* subdir : kFrameGenSubdirs) {
            wchar_t relative[96]{};
            if (!append_wide_path(relative, 96u, subdir, file_name))
                continue;
            if (append_wide_path(full, MAX_PATH, directory, relative) && regular_file_exists(full))
                return true;
        }
    }
    return false;
}

bool host_is_vodka_runner() noexcept
{
    wchar_t path[MAX_PATH]{};
    char base[MAX_PATH]{};
    if (!host_exe_path(path, MAX_PATH) || !narrow_ascii_base(path, base, MAX_PATH))
        return false;
    return frame_gen_host_is_vodka_runner(base);
}

void* read_shared_pointer(void* volatile* slot) noexcept
{
    if (slot == nullptr)
        return nullptr;
    return InterlockedCompareExchangePointer(slot, nullptr, nullptr);
}

FrameGenSharedHooks* frame_gen_shared_hooks() noexcept
{
    static FrameGenSharedHooks* record = []() noexcept -> FrameGenSharedHooks* {
        // Process-lifetime mapping shared by vise_core.dll and vise-menu.asi.
        // The handle and view are intentionally not released.
        const HANDLE mapping = CreateFileMappingW(
            INVALID_HANDLE_VALUE,
            nullptr,
            PAGE_READWRITE,
            0u,
            static_cast<DWORD>(sizeof(FrameGenSharedHooks)),
            L"Local\\VISE.FrameGen.SharedHooks.v1");
        if (mapping == nullptr)
            return nullptr;
        void* const view = MapViewOfFile(mapping, FILE_MAP_ALL_ACCESS, 0u, 0u, sizeof(FrameGenSharedHooks));
        if (view == nullptr) {
            CloseHandle(mapping);
            return nullptr;
        }
        auto* hooks = static_cast<FrameGenSharedHooks*>(view);
        if (InterlockedCompareExchange(&hooks->magic, kFrameGenSharedMagic, 0L) == 0L)
            hooks->version = 1L;
        return hooks;
    }();
    return record;
}

bool frame_gen_module_arrived() noexcept
{
    return frame_gen_module_is_loaded() || frame_gen_module_is_beside_host();
}

} // namespace

Dx12CodeModule classify_dx12_code_module(const void* address) noexcept
{
    if (address == nullptr)
        return Dx12CodeModule::unknown;

    HMODULE module = nullptr;
    const DWORD flags = GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                        GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT;
    if (!GetModuleHandleExW(flags, reinterpret_cast<LPCWSTR>(address), &module) || module == nullptr)
        return Dx12CodeModule::unknown;

    wchar_t path[MAX_PATH]{};
    const DWORD written = GetModuleFileNameW(module, path, MAX_PATH);
    if (written == 0u || written >= MAX_PATH)
        return Dx12CodeModule::unknown;

    char base[MAX_PATH]{};
    if (!narrow_ascii_base(path, base, MAX_PATH))
        return Dx12CodeModule::other_module;
    return dx12_code_module_from_filename(base);
}

FrameGenCompatMode resolve_frame_gen_mode(FrameGenCompatMode fallback) noexcept
{
    try {
        wchar_t path[MAX_PATH]{};
        if (!host_exe_path(path, MAX_PATH))
            return fallback;
        const std::filesystem::path ini = std::filesystem::path(path).parent_path() / L"vise.ini";
        const CoreConfigResult loaded = load_core_config_file(ini);
        if (!loaded.file_found)
            return fallback;
        return loaded.config.frame_gen_compat;
    } catch (...) {
        return fallback;
    }
}

FrameGenSignals query_frame_gen_signals(FrameGenCompatMode mode) noexcept
{
    FrameGenSignals signals{};
    signals.mode = mode;
    signals.module_loaded = frame_gen_module_is_loaded();
    signals.module_beside_host = frame_gen_module_is_beside_host();
    signals.host_is_vodka_runner = host_is_vodka_runner();
    return signals;
}

bool publish_frame_gen_shared_slot(std::size_t index, void** slot, void* real_fn) noexcept
{
    if (slot == nullptr || real_fn == nullptr || index >= frame_gen_slot_count)
        return false;

    const Dx12CodeModule module = classify_dx12_code_module(real_fn);
    const bool shared_target = (index == frame_gen_slot_execute) ? module == Dx12CodeModule::d3d12
                                                                 : module == Dx12CodeModule::dxgi;
    if (!shared_target)
        return false;

    FrameGenSharedHooks* hooks = frame_gen_shared_hooks();
    if (hooks == nullptr)
        return false;

    void* const previous = InterlockedCompareExchangePointer(&hooks->reals[index], real_fn, nullptr);
    if (previous != nullptr)
        return false;
    InterlockedExchangePointer(&hooks->slots[index], static_cast<void*>(slot));
    return true;
}

void restore_frame_gen_shared_slots() noexcept
{
    FrameGenSharedHooks* hooks = frame_gen_shared_hooks();
    if (hooks == nullptr || hooks->magic != kFrameGenSharedMagic)
        return;

    for (std::size_t index = 0u; index < frame_gen_slot_count; ++index) {
        void** const slot = static_cast<void**>(read_shared_pointer(&hooks->slots[index]));
        void* const real = read_shared_pointer(&hooks->reals[index]);
        if (slot == nullptr || real == nullptr)
            continue;

        DWORD previous_protect = 0u;
        if (!VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &previous_protect))
            continue;
        InterlockedExchangePointer(reinterpret_cast<void* volatile*>(slot), real);
        DWORD ignored = 0u;
        (void)VirtualProtect(slot, sizeof(void*), previous_protect, &ignored);
    }
}

void start_frame_gen_release_watch() noexcept
{
    try {
        FrameGenWatch& watch = frame_gen_watch();
        bool expected = false;
        if (!watch.started.compare_exchange_strong(expected, true, std::memory_order_acq_rel))
            return;

        try {
            watch.thread = std::thread([] {
                FrameGenWatch& state = frame_gen_watch();
                for (;;) {
                    {
                        std::unique_lock lock(state.mutex);
                        if (state.wake.wait_for(lock, std::chrono::milliseconds(50), [&state] {
                                return state.stop.load(std::memory_order_acquire);
                            }))
                            return;
                    }
                    if (!frame_gen_module_arrived())
                        continue;
                    restore_frame_gen_shared_slots();
                    g_frame_gen_shared_slots_restored.store(true, std::memory_order_release);
                    OutputDebugStringA(
                        "VISE: restored shared dxgi.dll Present/Present1/ResizeBuffers and "
                        "d3d12.dll ExecuteCommandLists after a frame-generation module loaded\n");
                    return;
                }
            });
        } catch (...) {
            watch.started.store(false, std::memory_order_release);
        }
    } catch (...) {
    }
}

bool frame_gen_install_skipped() noexcept
{
    return g_frame_gen_install_skipped.load(std::memory_order_acquire);
}

void note_frame_gen_install_skipped() noexcept
{
    g_frame_gen_install_skipped.store(true, std::memory_order_release);
}

bool frame_gen_shared_slots_restored() noexcept
{
    return g_frame_gen_shared_slots_restored.load(std::memory_order_acquire);
}

} // namespace vise::core

#endif // _WIN32
