#include <vise/dx12_imgui_overlay.hpp>
#include <vise/dev_bridge.hpp>
#include <vise/external_hud.hpp>
#include <vise/overlay_asset_validation.hpp>
#include <vise/overlay_hdr.hpp>
#include "pause_button_icons.hpp"

#ifdef _WIN32

#if defined(VISE_HAS_IMGUI_OVERLAY) && VISE_HAS_IMGUI_OVERLAY
#  include <imgui.h>
#  include <imgui_internal.h>
#  include <imgui_impl_dx12.h>
#  include <imgui_impl_win32.h>

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(
    HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);
#endif

#include <algorithm>
#include <cctype>
#include <cfloat>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <mutex>
#include <string_view>
#include <utility>
#include <vector>

#include <objbase.h>
#include <wincodec.h>
#include <dxgi1_6.h>

#if defined(VISE_HAS_IMGUI_OVERLAY) && VISE_HAS_IMGUI_OVERLAY
#  include <d3dcompiler.h>
#endif

namespace vise::core {

Dx12ImGuiOverlay* g_active_overlay = nullptr;

namespace {

using Microsoft::WRL::ComPtr;

#if defined(VISE_HAS_IMGUI_OVERLAY) && VISE_HAS_IMGUI_OVERLAY
IWICImagingFactory* wic_factory() noexcept
{
    static IWICImagingFactory* factory = nullptr;
    static std::once_flag once;
    std::call_once(once, []() noexcept {
        // RPC_E_CHANGED_MODE (COM already initialized as STA) is harmless here.
        (void)CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        IWICImagingFactory* created = nullptr;
        if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr,
                                       CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&created))))
            factory = created;
    });
    return factory;
}

#endif

constexpr UINT kTempWidth = 64u;
constexpr UINT kTempHeight = 64u;
constexpr UINT kTempBufferCount = 2u;

using SwapChainPresentFn = HRESULT(WINAPI*)(IDXGISwapChain* swap_chain,
                                            UINT sync_interval,
                                            UINT flags);
using SwapChainPresent1Fn = HRESULT(WINAPI*)(IDXGISwapChain1* swap_chain,
                                             UINT sync_interval,
                                             UINT present_flags,
                                             const DXGI_PRESENT_PARAMETERS* present_parameters);
using SwapChainResizeBuffersFn = HRESULT(WINAPI*)(IDXGISwapChain* swap_chain,
                                                  UINT buffer_count,
                                                  UINT width,
                                                  UINT height,
                                                  DXGI_FORMAT new_format,
                                                  UINT swap_chain_flags);
using SwapChainResizeBuffers1Fn = HRESULT(WINAPI*)(IDXGISwapChain3* swap_chain,
                                                   UINT buffer_count,
                                                   UINT width,
                                                   UINT height,
                                                   DXGI_FORMAT format,
                                                   UINT swap_chain_flags,
                                                   const UINT* creation_node_mask,
                                                   IUnknown* const* present_queue);
using QueueExecuteCommandListsFn = void(WINAPI*)(ID3D12CommandQueue* queue,
                                                 UINT num_command_lists,
                                                 ID3D12CommandList* const* command_lists);

// ReShade / RenoDX add-ons can upgrade or wrap swapchain backbuffers with
// TYPELESS formats; D3D12 RTVs and ImGui's DX12 PSO require a typed format.
DXGI_FORMAT normalize_rtv_format(DXGI_FORMAT fmt) noexcept
{
    switch (fmt) {
    case DXGI_FORMAT_R8G8B8A8_TYPELESS:
        return DXGI_FORMAT_R8G8B8A8_UNORM;
    case DXGI_FORMAT_B8G8R8A8_TYPELESS:
        return DXGI_FORMAT_B8G8R8A8_UNORM;
    case DXGI_FORMAT_R10G10B10A2_TYPELESS:
        return DXGI_FORMAT_R10G10B10A2_UNORM;
    case DXGI_FORMAT_R16G16B16A16_TYPELESS:
        return DXGI_FORMAT_R16G16B16A16_FLOAT;
    default:
        return fmt;
    }
}

struct SrwExclusiveLock {
    explicit SrwExclusiveLock(SRWLOCK& lock) noexcept
        : lock_(lock)
    {
        AcquireSRWLockExclusive(&lock_);
    }

    ~SrwExclusiveLock() noexcept
    {
        ReleaseSRWLockExclusive(&lock_);
    }

    SrwExclusiveLock(const SrwExclusiveLock&) = delete;
    SrwExclusiveLock& operator=(const SrwExclusiveLock&) = delete;

private:
    SRWLOCK& lock_;
};

struct SrwSharedLock {
    explicit SrwSharedLock(SRWLOCK& lock) noexcept
        : lock_(lock)
    {
        AcquireSRWLockShared(&lock_);
    }

    ~SrwSharedLock() noexcept
    {
        ReleaseSRWLockShared(&lock_);
    }

    SrwSharedLock(const SrwSharedLock&) = delete;
    SrwSharedLock& operator=(const SrwSharedLock&) = delete;

private:
    SRWLOCK& lock_;
};

struct CriticalSectionGuard {
    explicit CriticalSectionGuard(CRITICAL_SECTION& cs) noexcept
        : cs_(cs)
    {
        EnterCriticalSection(&cs_);
    }

    ~CriticalSectionGuard() noexcept
    {
        LeaveCriticalSection(&cs_);
    }

    CriticalSectionGuard(const CriticalSectionGuard&) = delete;
    CriticalSectionGuard& operator=(const CriticalSectionGuard&) = delete;

private:
    CRITICAL_SECTION& cs_;
};

struct ScopedInternalGuard {
    explicit ScopedInternalGuard(bool& flag) noexcept
        : flag_(flag), previous_(flag)
    {
        flag_ = true;
    }

    ~ScopedInternalGuard() noexcept
    {
        flag_ = previous_;
    }

    ScopedInternalGuard(const ScopedInternalGuard&) = delete;
    ScopedInternalGuard& operator=(const ScopedInternalGuard&) = delete;

private:
    bool& flag_;
    bool previous_;
};

SRWLOCK g_overlay_hook_lock = SRWLOCK_INIT;
CONDITION_VARIABLE g_overlay_detour_cv = CONDITION_VARIABLE_INIT;
#if defined(VISE_HAS_IMGUI_OVERLAY) && VISE_HAS_IMGUI_OVERLAY
ImFont* g_draw_text_fonts[kTextWeightCount][std::size(kDrawTextSizesPx)]{};
std::atomic<uint32_t> g_text_weights_wanted{1u};
float g_text_pixel_scale = 1.0f;
#endif
std::atomic<SwapChainPresentFn> g_orig_present{nullptr};
std::atomic<SwapChainPresent1Fn> g_orig_present1{nullptr};
std::atomic<SwapChainResizeBuffersFn> g_orig_resize_buffers{nullptr};
std::atomic<SwapChainResizeBuffers1Fn> g_orig_resize_buffers1{nullptr};
std::atomic<QueueExecuteCommandListsFn> g_orig_execute_lists{nullptr};
std::atomic<bool> g_execute_lists_latched{false};
std::atomic<uint32_t> g_overlay_active_detours{0u};
std::atomic<DWORD> g_overlay_detour_tid{0u};
std::atomic<bool> g_overlay_uninstall_waiting{false};
uint64_t g_overlay_generation = 0u;
std::atomic<bool> g_overlay_resizing{false};

void leave_overlay_detour() noexcept
{
    g_overlay_detour_tid.store(0u, std::memory_order_release);
    if (g_overlay_active_detours.fetch_sub(1u, std::memory_order_seq_cst) == 1u &&
        g_overlay_uninstall_waiting.load(std::memory_order_seq_cst)) {
        SrwExclusiveLock lock(g_overlay_hook_lock);
        WakeAllConditionVariable(&g_overlay_detour_cv);
    }
}

SRWLOCK g_wndproc_lock = SRWLOCK_INIT;
Dx12ImGuiOverlay* g_wndproc_overlay = nullptr;
WNDPROC g_orig_wndproc = nullptr;
// Calls inside detour_wndproc on any thread, and this thread's nesting in it.
std::atomic<uint32_t> g_wndproc_inflight{0u};
thread_local uint32_t g_wndproc_depth = 0u;

std::atomic<uint64_t> g_temp_class_seq{0u};
thread_local bool g_in_overlay_internal = false;
thread_local ID3D12CommandQueue* g_tls_direct_queue = nullptr;
thread_local uint32_t g_present_depth = 0u;
thread_local uint32_t g_execute_lists_depth = 0u;
thread_local uint32_t g_resize_depth = 0u;
std::atomic<bool> g_present_cycle_detected{false};
std::atomic<bool> g_execute_cycle_detected{false};
std::atomic<bool> g_resize_cycle_detected{false};
std::atomic<bool> g_streamline_present_noted{false};

struct ScopedDepthGuard {
    uint32_t& depth;

    explicit ScopedDepthGuard(uint32_t& depth_ref) noexcept
        : depth(depth_ref)
    {
        ++depth;
    }

    ~ScopedDepthGuard() noexcept
    {
        --depth;
    }

    ScopedDepthGuard(const ScopedDepthGuard&) = delete;
    ScopedDepthGuard& operator=(const ScopedDepthGuard&) = delete;
};

void note_cycle_once(std::atomic<bool>& flag, const char* message) noexcept
{
    bool expected = false;
    if (flag.compare_exchange_strong(expected, true, std::memory_order_relaxed))
        OutputDebugStringA(message);
}

void append_vise_log_line(std::string_view line) noexcept
{
    try {
        HMODULE module = nullptr;
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                    GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                reinterpret_cast<LPCWSTR>(&append_vise_log_line),
                                &module)) {
            return;
        }
        wchar_t module_path[1024]{};
        const DWORD length = GetModuleFileNameW(module, module_path, 1024u);
        if (length == 0u || length >= 1024u)
            return;

        std::filesystem::path dir = std::filesystem::path(module_path).parent_path();
        std::filesystem::path chosen;
        for (int hop = 0; hop < 4 && !dir.empty(); ++hop) {
            std::error_code ec;
            const std::filesystem::path candidate = dir / L"vise.log";
            if (std::filesystem::is_regular_file(candidate, ec) && !ec) {
                chosen = candidate;
                break;
            }
            dir = dir.parent_path();
        }
        if (chosen.empty())
            chosen = std::filesystem::path(module_path).parent_path() / L"vise.log";

        FILE* file = nullptr;
        if (_wfopen_s(&file, chosen.c_str(), L"ab") != 0 || file == nullptr)
            return;
        if (!line.empty())
            (void)std::fwrite(line.data(), 1u, line.size(), file);
        (void)std::fputc('\n', file);
        (void)std::fclose(file);
    } catch (...) {
    }
}

void note_overlay_log_once(std::atomic<bool>& flag, const char* message) noexcept
{
    bool expected = false;
    if (message == nullptr ||
        !flag.compare_exchange_strong(expected, true, std::memory_order_relaxed))
        return;
    OutputDebugStringA(message);
    OutputDebugStringA("\n");
    append_vise_log_line(message);
}

bool address_in_loaded_module(const void* address, HMODULE module) noexcept
{
    if (address == nullptr || module == nullptr)
        return false;
    HMODULE owner = nullptr;
    const DWORD flags = GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                        GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT;
    if (!GetModuleHandleExW(flags, reinterpret_cast<LPCWSTR>(address), &owner))
        return false;
    return owner == module;
}

void note_streamline_present_slot(const void* present_fn) noexcept
{
    HMODULE streamline = GetModuleHandleW(L"sl.interposer.dll");
    if (!address_in_loaded_module(present_fn, streamline))
        return;
    note_cycle_once(
        g_streamline_present_noted,
        "VISE: swapchain Present vtable entry is inside sl.interposer.dll; "
        "DX12 present-depth guard is active\n");
}

HRESULT last_win32_hr() noexcept
{
    const DWORD error = GetLastError();
    return (error != 0u) ? HRESULT_FROM_WIN32(error) : E_FAIL;
}

HMODULE pin_module_for_address(const void* address) noexcept
{
    if (address == nullptr)
        return nullptr;
    HMODULE module = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                            reinterpret_cast<LPCWSTR>(address),
                            &module)) {
        return nullptr;
    }
    return module;
}

HINSTANCE current_module_instance() noexcept
{
    HMODULE module = nullptr;
    const DWORD flags = GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                        GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT;
    if (GetModuleHandleExW(flags, reinterpret_cast<LPCWSTR>(&g_temp_class_seq), &module) &&
        module != nullptr) {
        return module;
    }
    return GetModuleHandleW(nullptr);
}

LRESULT CALLBACK temp_window_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    return DefWindowProcW(hwnd, msg, wp, lp);
}

struct ScopedTempWindow {
    HINSTANCE instance = nullptr;
    HWND hwnd = nullptr;
    wchar_t class_name[96]{};
    bool registered = false;

    ScopedTempWindow() noexcept = default;
    ScopedTempWindow(const ScopedTempWindow&) = delete;
    ScopedTempWindow& operator=(const ScopedTempWindow&) = delete;

    ~ScopedTempWindow() noexcept
    {
        if (hwnd != nullptr) {
            DestroyWindow(hwnd);
            hwnd = nullptr;
        }
        if (registered) {
            UnregisterClassW(class_name, instance);
            registered = false;
        }
    }

    HRESULT create() noexcept
    {
        instance = current_module_instance();
        const uint64_t seq = g_temp_class_seq.fetch_add(1u, std::memory_order_relaxed) + 1u;
        std::swprintf(class_name,
                      sizeof(class_name) / sizeof(class_name[0]),
                      L"ViseDx12ImGuiTemp_%lu_%lu_%llu",
                      static_cast<unsigned long>(GetCurrentProcessId()),
                      static_cast<unsigned long>(GetCurrentThreadId()),
                      static_cast<unsigned long long>(seq));

        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.style = CS_HREDRAW | CS_VREDRAW;
        wc.lpfnWndProc = temp_window_proc;
        wc.hInstance = instance;
        wc.lpszClassName = class_name;

        if (RegisterClassExW(&wc) == 0u)
            return last_win32_hr();
        registered = true;

        hwnd = CreateWindowExW(
            0u,
            class_name,
            L"VISE DX12 Temp",
            WS_OVERLAPPEDWINDOW,
            CW_USEDEFAULT,
            CW_USEDEFAULT,
            static_cast<int>(kTempWidth),
            static_cast<int>(kTempHeight),
            nullptr,
            nullptr,
            instance,
            nullptr);
        if (hwnd == nullptr)
            return last_win32_hr();

        return S_OK;
    }
};

struct ScopedTempDx12 {
    ComPtr<IDXGIFactory4> factory;
    ComPtr<IDXGIAdapter1> adapter;
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12CommandQueue> command_queue;
    ComPtr<IDXGISwapChain1> swap_chain1;
    ComPtr<IDXGISwapChain3> swap_chain;

    ScopedTempDx12() noexcept = default;
    ScopedTempDx12(const ScopedTempDx12&) = delete;
    ScopedTempDx12& operator=(const ScopedTempDx12&) = delete;

    ~ScopedTempDx12() noexcept
    {
        swap_chain.Reset();
        swap_chain1.Reset();
        command_queue.Reset();
        device.Reset();
        adapter.Reset();
        factory.Reset();
    }

    HRESULT create_warp() noexcept
    {
        ComPtr<IDXGIAdapter1> warp;
        HRESULT hr = factory->EnumWarpAdapter(IID_PPV_ARGS(&warp));
        if (FAILED(hr))
            return hr;
        ComPtr<ID3D12Device> dev;
        hr = D3D12CreateDevice(warp.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&dev));
        if (FAILED(hr))
            return hr;
        adapter = warp;
        device = dev;
        return S_OK;
    }

    HRESULT create_hardware() noexcept
    {
        HRESULT last_hr = DXGI_ERROR_NOT_FOUND;
        for (UINT index = 0u;; ++index) {
            ComPtr<IDXGIAdapter1> cand;
            const HRESULT enum_hr = factory->EnumAdapters1(index, &cand);
            if (enum_hr == DXGI_ERROR_NOT_FOUND)
                break;
            if (FAILED(enum_hr))
                return enum_hr;

            DXGI_ADAPTER_DESC1 desc{};
            if (FAILED(cand->GetDesc1(&desc)))
                continue;
            if ((desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0u)
                continue;

            ComPtr<ID3D12Device> dev;
            const HRESULT create_hr = D3D12CreateDevice(
                cand.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&dev));
            if (SUCCEEDED(create_hr)) {
                adapter = cand;
                device = dev;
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
            hr = create_warp();
            if (FAILED(hr))
                hr = create_hardware();
        } else {
            hr = create_hardware();
            if (FAILED(hr))
                hr = create_warp();
        }
        if (FAILED(hr))
            return hr;

        D3D12_COMMAND_QUEUE_DESC qdesc{};
        qdesc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        qdesc.Priority = D3D12_COMMAND_QUEUE_PRIORITY_NORMAL;
        qdesc.Flags = D3D12_COMMAND_QUEUE_FLAG_NONE;
        qdesc.NodeMask = 0u;
        hr = device->CreateCommandQueue(&qdesc, IID_PPV_ARGS(&command_queue));
        if (FAILED(hr))
            return hr;

        if (hwnd != nullptr) {
            DXGI_SWAP_CHAIN_DESC1 sdesc{};
            sdesc.Width = kTempWidth;
            sdesc.Height = kTempHeight;
            sdesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            sdesc.Stereo = FALSE;
            sdesc.SampleDesc.Count = 1u;
            sdesc.SampleDesc.Quality = 0u;
            sdesc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
            sdesc.BufferCount = kTempBufferCount;
            sdesc.Scaling = DXGI_SCALING_STRETCH;
            sdesc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
            sdesc.AlphaMode = DXGI_ALPHA_MODE_UNSPECIFIED;
            sdesc.Flags = 0u;

            hr = factory->CreateSwapChainForHwnd(
                command_queue.Get(), hwnd, &sdesc, nullptr, nullptr, &swap_chain1);
            if (FAILED(hr))
                return hr;

            (void)factory->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);
            hr = swap_chain1.As(&swap_chain);
            if (FAILED(hr))
                return hr;
        }

        return S_OK;
    }
};

bool is_mouse_message(UINT msg) noexcept
{
    return (msg >= WM_MOUSEFIRST && msg <= WM_MOUSELAST) ||
           msg == WM_MOUSEHOVER ||
           msg == WM_MOUSELEAVE ||
           msg == WM_SETCURSOR;
}

bool is_keyboard_message(UINT msg) noexcept
{
    return msg == WM_KEYDOWN ||
           msg == WM_KEYUP ||
           msg == WM_SYSKEYDOWN ||
           msg == WM_SYSKEYUP ||
           msg == WM_CHAR ||
           msg == WM_SYSCHAR ||
           msg == WM_UNICHAR;
}

#if defined(VISE_HAS_IMGUI_OVERLAY) && VISE_HAS_IMGUI_OVERLAY

void apply_vise_dark_theme() noexcept
{
    ImGuiStyle& style = ImGui::GetStyle();
    ImGui::StyleColorsDark(&style);

    style.WindowRounding = 6.0f;
    style.ChildRounding = 4.0f;
    style.FrameRounding = 4.0f;
    style.PopupRounding = 4.0f;
    style.ScrollbarRounding = 4.0f;
    style.GrabRounding = 3.0f;
    style.TabRounding = 4.0f;
    style.WindowBorderSize = 1.0f;
    style.FrameBorderSize = 0.0f;
    style.WindowPadding = ImVec2(12.0f, 10.0f);
    style.FramePadding = ImVec2(8.0f, 4.0f);
    style.ItemSpacing = ImVec2(8.0f, 6.0f);

    ImVec4* colors = style.Colors;
    colors[ImGuiCol_Text]                 = ImVec4(0.93f, 0.95f, 0.98f, 1.00f);
    colors[ImGuiCol_TextDisabled]         = ImVec4(0.52f, 0.56f, 0.64f, 1.00f);
    colors[ImGuiCol_WindowBg]             = ImVec4(0.08f, 0.09f, 0.12f, 0.94f);
    colors[ImGuiCol_ChildBg]              = ImVec4(0.10f, 0.12f, 0.16f, 0.88f);
    colors[ImGuiCol_PopupBg]              = ImVec4(0.09f, 0.10f, 0.14f, 0.96f);
    colors[ImGuiCol_Border]               = ImVec4(0.22f, 0.27f, 0.36f, 0.72f);
    colors[ImGuiCol_FrameBg]              = ImVec4(0.14f, 0.17f, 0.23f, 1.00f);
    colors[ImGuiCol_FrameBgHovered]       = ImVec4(0.20f, 0.25f, 0.34f, 1.00f);
    colors[ImGuiCol_FrameBgActive]        = ImVec4(0.24f, 0.32f, 0.45f, 1.00f);
    colors[ImGuiCol_TitleBg]              = ImVec4(0.07f, 0.08f, 0.11f, 1.00f);
    colors[ImGuiCol_TitleBgActive]        = ImVec4(0.11f, 0.15f, 0.22f, 1.00f);
    colors[ImGuiCol_TitleBgCollapsed]     = ImVec4(0.07f, 0.08f, 0.11f, 0.85f);
    colors[ImGuiCol_Header]               = ImVec4(0.18f, 0.29f, 0.46f, 0.75f);
    colors[ImGuiCol_HeaderHovered]        = ImVec4(0.24f, 0.41f, 0.66f, 0.88f);
    colors[ImGuiCol_HeaderActive]         = ImVec4(0.28f, 0.48f, 0.78f, 1.00f);
    colors[ImGuiCol_Button]               = ImVec4(0.18f, 0.28f, 0.44f, 0.90f);
    colors[ImGuiCol_ButtonHovered]        = ImVec4(0.25f, 0.42f, 0.68f, 1.00f);
    colors[ImGuiCol_ButtonActive]         = ImVec4(0.30f, 0.51f, 0.82f, 1.00f);
    colors[ImGuiCol_Tab]                  = ImVec4(0.11f, 0.14f, 0.20f, 0.90f);
    colors[ImGuiCol_TabHovered]           = ImVec4(0.25f, 0.42f, 0.68f, 0.90f);
    colors[ImGuiCol_TabSelected]          = ImVec4(0.20f, 0.35f, 0.58f, 1.00f);
    colors[ImGuiCol_TabDimmed]            = ImVec4(0.09f, 0.11f, 0.16f, 0.85f);
    colors[ImGuiCol_TabDimmedSelected]    = ImVec4(0.15f, 0.24f, 0.38f, 0.95f);
    colors[ImGuiCol_Separator]            = ImVec4(0.22f, 0.27f, 0.36f, 0.65f);
    colors[ImGuiCol_CheckMark]            = ImVec4(0.38f, 0.68f, 1.00f, 1.00f);
    colors[ImGuiCol_SliderGrab]           = ImVec4(0.32f, 0.56f, 0.90f, 1.00f);
    colors[ImGuiCol_SliderGrabActive]     = ImVec4(0.42f, 0.68f, 1.00f, 1.00f);
}

struct CoreTabRenderState {
    vise::offline::Core::UiTabObserver observer = nullptr;
    void* observer_ctx = nullptr;
    uint32_t tab_count = 0u;
};

void observe_core_tab_for_imgui(void* ctx, vise_str_view_t tab_name) noexcept
{
    auto* state = static_cast<CoreTabRenderState*>(ctx);
    if (state == nullptr)
        return;
    ++state->tab_count;
    if (state->observer != nullptr)
        state->observer(state->observer_ctx, tab_name);
    if (tab_name.data != nullptr && tab_name.len > 0u) {
        ImGui::BulletText("%.*s",
                          static_cast<int>(tab_name.len),
                          tab_name.data);
    }
}

thread_local int g_bridge_style_color_depth = 0;

ImGuiCol map_bridge_color_target(uint32_t target) noexcept
{
    switch (target) {
    case 0u: return ImGuiCol_WindowBg;
    case 1u: return ImGuiCol_Text;
    case 2u: return ImGuiCol_Button;
    case 3u: return ImGuiCol_ButtonHovered;
    case 4u: return ImGuiCol_Border;
    case 5u: return ImGuiCol_TitleBgActive;
    default: return ImGuiCol_Text;
    }
}

int VISE_CALL bridge_begin_window(void*, const char* title,
                                  float x, float y, float w, float h,
                                  uint32_t flags)
{
    if (ImGui::GetCurrentContext() == nullptr)
        return 0;
    if (x >= 0.0f && y >= 0.0f)
        ImGui::SetNextWindowPos(ImVec2(x, y), ImGuiCond_FirstUseEver);
    if (w > 0.0f && h > 0.0f)
        ImGui::SetNextWindowSize(ImVec2(w, h), ImGuiCond_FirstUseEver);

    ImGuiWindowFlags im_flags = ImGuiWindowFlags_None;
    if ((flags & 0x01u) != 0u) im_flags |= ImGuiWindowFlags_NoTitleBar;
    if ((flags & 0x02u) != 0u) im_flags |= ImGuiWindowFlags_NoResize;
    if ((flags & 0x04u) != 0u) im_flags |= ImGuiWindowFlags_NoMove;
    if ((flags & 0x08u) != 0u) im_flags |= ImGuiWindowFlags_NoBackground;
    if ((flags & 0x10u) != 0u) im_flags |= ImGuiWindowFlags_AlwaysAutoResize;

    return ImGui::Begin(title != nullptr ? title : "VISE", nullptr, im_flags) ? 1 : 0;
}

void VISE_CALL bridge_end_window(void*)
{
    if (ImGui::GetCurrentContext() == nullptr)
        return;
    ImGui::End();
}

void VISE_CALL bridge_text(void*, const char* text)
{
    if (ImGui::GetCurrentContext() == nullptr)
        return;
    ImGui::TextUnformatted(text != nullptr ? text : "");
}

int VISE_CALL bridge_button(void*, const char* label)
{
    if (ImGui::GetCurrentContext() == nullptr)
        return 0;
    return ImGui::Button(label != nullptr ? label : "") ? 1 : 0;
}

int VISE_CALL bridge_checkbox(void*, const char* label, int* in_out_checked)
{
    if (ImGui::GetCurrentContext() == nullptr || in_out_checked == nullptr)
        return 0;
    bool value = (*in_out_checked != 0);
    const bool changed = ImGui::Checkbox(label != nullptr ? label : "", &value);
    *in_out_checked = value ? 1 : 0;
    return changed ? 1 : 0;
}

int VISE_CALL bridge_slider_float(void*, const char* label,
                                  float* in_out_val, float min_v, float max_v)
{
    if (ImGui::GetCurrentContext() == nullptr || in_out_val == nullptr)
        return 0;
    return ImGui::SliderFloat(label != nullptr ? label : "", in_out_val, min_v, max_v) ? 1 : 0;
}

int VISE_CALL bridge_slider_int(void*, const char* label,
                                int* in_out_val, int min_v, int max_v)
{
    if (ImGui::GetCurrentContext() == nullptr || in_out_val == nullptr)
        return 0;
    return ImGui::SliderInt(label != nullptr ? label : "", in_out_val, min_v, max_v) ? 1 : 0;
}

void VISE_CALL bridge_separator(void*)
{
    if (ImGui::GetCurrentContext() == nullptr)
        return;
    ImGui::Separator();
}

void VISE_CALL bridge_same_line(void*)
{
    if (ImGui::GetCurrentContext() == nullptr)
        return;
    ImGui::SameLine();
}

void VISE_CALL bridge_push_style_color(void*, uint32_t target,
                                       float r, float g, float b, float a)
{
    if (ImGui::GetCurrentContext() == nullptr)
        return;
    ImGui::PushStyleColor(map_bridge_color_target(target), ImVec4(r, g, b, a));
    ++g_bridge_style_color_depth;
}

void VISE_CALL bridge_pop_style_color(void*, int count)
{
    if (ImGui::GetCurrentContext() == nullptr || count <= 0 || g_bridge_style_color_depth <= 0)
        return;
    const int to_pop = (count < g_bridge_style_color_depth) ? count : g_bridge_style_color_depth;
    ImGui::PopStyleColor(to_pop);
    g_bridge_style_color_depth -= to_pop;
}

void VISE_CALL bridge_draw_rect(void*, float x, float y, float w, float h,
                                float r, float g, float b, float a, float rounding)
{
    if (auto* ext = current_external_hud_capture()) {
        ext->record_rect(x, y, w, h, r, g, b, a, rounding);
        return;
    }
    if (ImGui::GetCurrentContext() == nullptr)
        return;
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    if (dl == nullptr)
        return;
    const ImU32 color = ImGui::ColorConvertFloat4ToU32(ImVec4(r, g, b, a));
    dl->AddRectFilled(ImVec2(x, y), ImVec2(x + w, y + h), color, rounding);
}

void VISE_CALL bridge_draw_text(void*, float x, float y, const char* text,
                                float r, float g, float b, float a)
{
    if (auto* ext = current_external_hud_capture()) {
        ext->record_text(x, y, text, 0.0f, 1.0f, VISE_TEXT_WEIGHT_REGULAR,
                         r, g, b, a, VISE_TEXT_ALIGN_LEFT);
        return;
    }
    if (ImGui::GetCurrentContext() == nullptr || text == nullptr)
        return;
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    if (dl == nullptr)
        return;
    const ImU32 color = ImGui::ColorConvertFloat4ToU32(ImVec4(r, g, b, a));
    dl->AddText(ImVec2(x, y), color, text);
}

void VISE_CALL bridge_draw_line(void*, float x1, float y1, float x2, float y2,
                                float r, float g, float b, float a, float thickness)
{
    if (auto* ext = current_external_hud_capture()) {
        ext->record_line(x1, y1, x2, y2, r, g, b, a, thickness);
        return;
    }
    if (ImGui::GetCurrentContext() == nullptr)
        return;
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    if (dl == nullptr)
        return;
    const ImU32 color = ImGui::ColorConvertFloat4ToU32(ImVec4(r, g, b, a));
    dl->AddLine(ImVec2(x1, y1), ImVec2(x2, y2), color, thickness);
}

int VISE_CALL bridge_draw_image(void*, const char* path,
                                float x, float y, float w, float h,
                                float r, float g, float b, float a)
{
    if (path == nullptr || g_active_overlay == nullptr)
        return 0;
    return g_active_overlay->draw_image_texture(path, x, y, w, h, r, g, b, a) ? 1 : 0;
}

uint32_t VISE_CALL bridge_load_font(void*, const char* path, float size_px)
{
    if (path == nullptr || g_active_overlay == nullptr)
        return 0u;
    return g_active_overlay->load_font(path, size_px);
}

int VISE_CALL bridge_push_font(void*, uint32_t font_id)
{
    if (g_active_overlay == nullptr)
        return 0;
    return g_active_overlay->push_font(font_id);
}

void VISE_CALL bridge_pop_font(void*)
{
    if (g_active_overlay != nullptr)
        g_active_overlay->pop_font();
}

void VISE_CALL bridge_measure_text(void*, const char* text, uint32_t font_id,
                                   float* out_w, float* out_h)
{
    if (auto* ext = current_external_hud_capture()) {
        ext->measure_text(text, 0.0f, 1.0f, VISE_TEXT_WEIGHT_REGULAR, out_w, out_h);
        return;
    }
    if (g_active_overlay == nullptr) {
        if (out_w != nullptr)
            *out_w = 0.0f;
        if (out_h != nullptr)
            *out_h = 0.0f;
        return;
    }
    g_active_overlay->measure_text(text, font_id, out_w, out_h);
}

void VISE_CALL bridge_draw_text_ex(void*, float x, float y, const char* text,
                                   float r, float g, float b, float a, uint32_t font_id)
{
    if (auto* ext = current_external_hud_capture()) {
        ext->record_text(x, y, text, 0.0f, 1.0f, VISE_TEXT_WEIGHT_REGULAR,
                         r, g, b, a, VISE_TEXT_ALIGN_LEFT);
        return;
    }
    if (g_active_overlay != nullptr)
        g_active_overlay->draw_text_ex(x, y, text, r, g, b, a, font_id);
}

uint32_t VISE_CALL bridge_create_canvas(void*, uint32_t width, uint32_t height)
{
    if (g_active_overlay == nullptr)
        return 0u;
    try {
        return g_active_overlay->create_canvas(width, height);
    } catch (...) {
        return 0u;
    }
}

int VISE_CALL bridge_update_canvas(void*, uint32_t canvas_id,
                                   const uint8_t* rgba, std::size_t byte_len,
                                   uint32_t stride_bytes)
{
    if (g_active_overlay == nullptr)
        return 0;
    try {
        return g_active_overlay->update_canvas(canvas_id, rgba, byte_len, stride_bytes) ? 1 : 0;
    } catch (...) {
        return 0;
    }
}

int VISE_CALL bridge_draw_canvas(void*, uint32_t canvas_id,
                                 float x, float y, float w, float h,
                                 float r, float g, float b, float a)
{
    if (g_active_overlay == nullptr)
        return 0;
    try {
        return g_active_overlay->draw_canvas(canvas_id, x, y, w, h, r, g, b, a) ? 1 : 0;
    } catch (...) {
        return 0;
    }
}

void VISE_CALL bridge_destroy_canvas(void*, uint32_t canvas_id)
{
    if (g_active_overlay == nullptr)
        return;
    try {
        g_active_overlay->destroy_canvas(canvas_id);
    } catch (...) {
    }
}

void VISE_CALL bridge_get_viewport_size(void*, float* out_w, float* out_h)
{
    if (auto* ext = current_external_hud_capture()) {
        if (out_w != nullptr)
            *out_w = ext->viewport_w();
        if (out_h != nullptr)
            *out_h = ext->viewport_h();
        return;
    }
    if (g_active_overlay == nullptr) {
        if (external_hud_buffer().is_external_active(frame_gen_shared_slots_restored())) {
            external_hud_buffer().get_viewport_size(out_w, out_h);
            return;
        }
        if (out_w != nullptr)
            *out_w = 0.0f;
        if (out_h != nullptr)
            *out_h = 0.0f;
        return;
    }
    g_active_overlay->get_viewport_size(out_w, out_h);
}

void VISE_CALL bridge_push_clip_rect(void*, float x, float y, float w, float h)
{
    if (auto* ext = current_external_hud_capture()) {
        ext->record_push_clip_rect(x, y, w, h);
        return;
    }
    if (g_active_overlay != nullptr)
        g_active_overlay->push_clip_rect(x, y, w, h);
}

void VISE_CALL bridge_pop_clip_rect(void*)
{
    if (auto* ext = current_external_hud_capture()) {
        ext->record_pop_clip_rect();
        return;
    }
    if (g_active_overlay != nullptr)
        g_active_overlay->pop_clip_rect();
}

void VISE_CALL bridge_draw_rect_outline(void*, float x, float y, float w, float h,
                                        float r, float g, float b, float a,
                                        float rounding, float thickness)
{
    if (auto* ext = current_external_hud_capture()) {
        ext->record_rect_outline(x, y, w, h, r, g, b, a, rounding, thickness);
        return;
    }
    if (g_active_overlay != nullptr)
        g_active_overlay->draw_rect_outline(x, y, w, h, r, g, b, a, rounding, thickness);
}

int VISE_CALL bridge_draw_game_atlas(void*, float x, float y, float w, float h,
                                     float u0, float v0, float u1, float v1,
                                     float r, float g, float b, float a)
{
    if (g_active_overlay == nullptr)
        return 0;
    try {
        return g_active_overlay->draw_game_atlas(x, y, w, h, u0, v0, u1, v1, r, g, b, a) ? 1 : 0;
    } catch (...) {
        return 0;
    }
}

ImFont* default_font()
{
    ImFontAtlas* atlas = ImGui::GetIO().Fonts;
    return atlas != nullptr && !atlas->Fonts.empty() ? atlas->Fonts[0] : nullptr;
}

ImFont* baked_text_font(std::size_t weight, float font_size, const char* begin, const char* end)
{
    ImFont* baked = g_draw_text_fonts[weight][nearest_draw_text_size(font_size)];
    if (baked == nullptr || !baked->IsLoaded())
        return nullptr;
    for (const char* at = begin; at < end;) {
        unsigned int c = 0u;
        const int used = ImTextCharFromUtf8(&c, at, end);
        if (used <= 0)
            break;
        at += used;
        if (c >= 0x20u && baked->FindGlyphNoFallback(static_cast<ImWchar>(c)) == nullptr)
            return nullptr;
    }
    return baked;
}

ImFont* draw_text_font(ImFont* current, float font_size, const char* begin, const char* end)
{
    if (current == nullptr || current != default_font())
        return current;
    ImFont* baked = baked_text_font(0u, font_size, begin, end);
    return baked != nullptr ? baked : current;
}

ImFont* weighted_text_font(float size_px, int32_t weight, const char* begin, const char* end)
{
    const std::size_t index = text_weight_index(weight);
    const uint32_t bit = 1u << index;
    if ((g_text_weights_wanted.fetch_or(bit) & bit) == 0u && g_active_overlay != nullptr)
        g_active_overlay->request_font_rebuild();
    if (ImFont* font = baked_text_font(index, size_px, begin, end))
        return font;
    if (ImFont* font = baked_text_font(0u, size_px, begin, end))
        return font;
    return default_font();
}

float snap_to_pixel(float v)
{
    const float s = g_text_pixel_scale;
    return s > 0.0f ? std::round(v * s) / s : v;
}

void VISE_CALL public_draw_text(void*, float x, float y, vise_str_view_t text,
                                float font_scale, float r, float g, float b, float a,
                                int32_t align)
{
    if (auto* ext = current_external_hud_capture()) {
        ext->record_text_view(x, y, text.data, text.len, 0.0f, font_scale,
                              VISE_TEXT_WEIGHT_REGULAR, r, g, b, a, align);
        return;
    }
    if (ImGui::GetCurrentContext() == nullptr || !text.data || text.len == 0u)
        return;
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    if (dl == nullptr)
        return;
    ImFont* font = ImGui::GetFont();
    const float base_size = (font != nullptr && font->FontSize > 0.0f) ? font->FontSize : 13.0f;
    const float scale = (font_scale > 0.0f) ? font_scale : 1.0f;
    const float font_size = base_size * scale;
    const char* begin = text.data;
    const char* end = text.data + text.len;
    font = draw_text_font(font, font_size, begin, end);
    float draw_x = x;
    if (font != nullptr && (align == VISE_TEXT_ALIGN_CENTER || align == VISE_TEXT_ALIGN_RIGHT)) {
        const ImVec2 sz = font->CalcTextSizeA(font_size, FLT_MAX, 0.0f, begin, end);
        if (align == VISE_TEXT_ALIGN_CENTER)
            draw_x -= sz.x * 0.5f;
        else
            draw_x -= sz.x;
    }
    const ImU32 color = ImGui::ColorConvertFloat4ToU32(ImVec4(r, g, b, a));
    if (font != ImGui::GetFont()) {
        draw_x = snap_to_pixel(draw_x);
        y = snap_to_pixel(y);
    }
    dl->AddText(font, font_size, ImVec2(draw_x, y), color, begin, end);
}

void VISE_CALL public_measure_text(void*, vise_str_view_t text, float font_scale,
                                   float* out_width, float* out_height)
{
    if (auto* ext = current_external_hud_capture()) {
        ext->measure_text_view(text.data, text.len, 0.0f, font_scale,
                               VISE_TEXT_WEIGHT_REGULAR, out_width, out_height);
        return;
    }
    float w = 0.0f;
    float h = 0.0f;
    if (ImGui::GetCurrentContext() != nullptr && text.data && text.len > 0u) {
        ImFont* font = ImGui::GetFont();
        const float base_size = (font != nullptr && font->FontSize > 0.0f) ? font->FontSize : 13.0f;
        const float scale = (font_scale > 0.0f) ? font_scale : 1.0f;
        const float font_size = base_size * scale;
        font = draw_text_font(font, font_size, text.data, text.data + text.len);
        if (font != nullptr) {
            const ImVec2 sz =
                font->CalcTextSizeA(font_size, FLT_MAX, 0.0f, text.data, text.data + text.len);
            w = sz.x;
            h = sz.y;
        }
    }
    if (out_width != nullptr)
        *out_width = w;
    if (out_height != nullptr)
        *out_height = h;
}

void VISE_CALL public_draw_text_px(void*, float x, float y, vise_str_view_t text, float size_px,
                                   int32_t weight, float r, float g, float b, float a, int32_t align)
{
    if (auto* ext = current_external_hud_capture()) {
        if (!std::isfinite(size_px) || size_px <= 0.0f)
            return;
        ext->record_text_view(x, y, text.data, text.len, size_px, 1.0f,
                              weight, r, g, b, a, align);
        return;
    }
    if (ImGui::GetCurrentContext() == nullptr || !text.data || text.len == 0u ||
        !std::isfinite(size_px) || size_px <= 0.0f)
        return;
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    const char* begin = text.data;
    const char* end = text.data + text.len;
    ImFont* font = weighted_text_font(size_px, weight, begin, end);
    if (dl == nullptr || font == nullptr)
        return;
    float draw_x = x;
    if (align == VISE_TEXT_ALIGN_CENTER || align == VISE_TEXT_ALIGN_RIGHT) {
        const ImVec2 sz = font->CalcTextSizeA(size_px, FLT_MAX, 0.0f, begin, end);
        draw_x -= align == VISE_TEXT_ALIGN_CENTER ? sz.x * 0.5f : sz.x;
    }
    const ImU32 color = ImGui::ColorConvertFloat4ToU32(ImVec4(r, g, b, a));
    dl->AddText(font, size_px, ImVec2(snap_to_pixel(draw_x), snap_to_pixel(y)), color, begin, end);
}

void VISE_CALL public_measure_text_px(void*, vise_str_view_t text, float size_px, int32_t weight,
                                      float* out_width, float* out_height)
{
    if (auto* ext = current_external_hud_capture()) {
        if (!std::isfinite(size_px) || size_px <= 0.0f) {
            if (out_width != nullptr)
                *out_width = 0.0f;
            if (out_height != nullptr)
                *out_height = 0.0f;
            return;
        }
        ext->measure_text_view(text.data, text.len, size_px, 1.0f, weight, out_width, out_height);
        return;
    }
    float w = 0.0f;
    float h = 0.0f;
    if (ImGui::GetCurrentContext() != nullptr && text.data && text.len > 0u &&
        std::isfinite(size_px) && size_px > 0.0f) {
        if (ImFont* font = weighted_text_font(size_px, weight, text.data, text.data + text.len)) {
            const ImVec2 sz =
                font->CalcTextSizeA(size_px, FLT_MAX, 0.0f, text.data, text.data + text.len);
            w = sz.x;
            h = sz.y;
        }
    }
    if (out_width != nullptr)
        *out_width = w;
    if (out_height != nullptr)
        *out_height = h;
}

void VISE_CALL public_draw_rect_gradient(void*, float x, float y, float w, float h,
                                         float r0, float g0, float b0, float a0,
                                         float r1, float g1, float b1, float a1,
                                         int32_t direction)
{
    if (auto* ext = current_external_hud_capture()) {
        ext->record_rect_gradient(x, y, w, h, r0, g0, b0, a0, r1, g1, b1, a1, direction);
        return;
    }
    if (ImGui::GetCurrentContext() == nullptr ||
        !std::isfinite(x) || !std::isfinite(y) || !std::isfinite(w) || !std::isfinite(h) ||
        w <= 0.0f || h <= 0.0f) {
        return;
    }
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    if (dl == nullptr)
        return;
    const float x_max = x + w;
    const float y_max = y + h;
    if (!std::isfinite(x_max) || !std::isfinite(y_max))
        return;
    const ImU32 c0 = ImGui::ColorConvertFloat4ToU32(ImVec4(r0, g0, b0, a0));
    const ImU32 c1 = ImGui::ColorConvertFloat4ToU32(ImVec4(r1, g1, b1, a1));
    const ImVec2 p_min(x, y);
    const ImVec2 p_max(x_max, y_max);
    if (direction == VISE_GRADIENT_VERTICAL) {
        dl->AddRectFilledMultiColor(p_min, p_max, c0, c0, c1, c1);
    } else {
        dl->AddRectFilledMultiColor(p_min, p_max, c0, c1, c1, c0);
    }
}

vise_str_view_t cstr_view(const char* text)
{
    vise_str_view_t view{};
    view.data = text;
    view.len = 0;
    if (text != nullptr) {
        while (text[view.len] != '\0' && view.len < 4096u)
            ++view.len;
    }
    return view;
}

void VISE_CALL bridge_draw_rect_gradient(void*, float x, float y, float w, float h,
                                         float r0, float g0, float b0, float a0,
                                         float r1, float g1, float b1, float a1,
                                         int32_t direction)
{
    public_draw_rect_gradient(nullptr, x, y, w, h, r0, g0, b0, a0, r1, g1, b1, a1, direction);
}

void VISE_CALL bridge_draw_text_px(void*, float x, float y, const char* text, float size_px,
                                   int32_t weight, float r, float g, float b, float a, int32_t align)
{
    public_draw_text_px(nullptr, x, y, cstr_view(text), size_px, weight, r, g, b, a, align);
}

void VISE_CALL bridge_measure_text_px(void*, const char* text, float size_px, int32_t weight,
                                      float* out_w, float* out_h)
{
    public_measure_text_px(nullptr, cstr_view(text), size_px, weight, out_w, out_h);
}

int32_t VISE_CALL public_update_canvas(void* ctx, uint32_t canvas_id,
                                       const uint8_t* rgba, std::size_t byte_len,
                                       uint32_t stride_bytes)
{
    return static_cast<int32_t>(bridge_update_canvas(ctx, canvas_id, rgba, byte_len, stride_bytes));
}

int32_t VISE_CALL public_draw_canvas(void* ctx, uint32_t canvas_id,
                                     float x, float y, float w, float h,
                                     float r, float g, float b, float a)
{
    return static_cast<int32_t>(bridge_draw_canvas(ctx, canvas_id, x, y, w, h, r, g, b, a));
}

#else

int VISE_CALL bridge_begin_window(void*, const char*, float, float, float, float, uint32_t) { return 0; }
void VISE_CALL bridge_end_window(void*) {}
void VISE_CALL bridge_text(void*, const char*) {}
int VISE_CALL bridge_button(void*, const char*) { return 0; }
int VISE_CALL bridge_checkbox(void*, const char*, int*) { return 0; }
int VISE_CALL bridge_slider_float(void*, const char*, float*, float, float) { return 0; }
int VISE_CALL bridge_slider_int(void*, const char*, int*, int, int) { return 0; }
void VISE_CALL bridge_separator(void*) {}
void VISE_CALL bridge_same_line(void*) {}
void VISE_CALL bridge_push_style_color(void*, uint32_t, float, float, float, float) {}
void VISE_CALL bridge_pop_style_color(void*, int) {}
void VISE_CALL bridge_draw_rect(void*, float, float, float, float, float, float, float, float, float) {}
void VISE_CALL bridge_draw_text(void*, float, float, const char*, float, float, float, float) {}
void VISE_CALL bridge_draw_line(void*, float, float, float, float, float, float, float, float, float) {}
int VISE_CALL bridge_draw_image(void*, const char*, float, float, float, float,
                                float, float, float, float) { return 0; }
uint32_t VISE_CALL bridge_load_font(void*, const char*, float) { return 0u; }
int VISE_CALL bridge_push_font(void*, uint32_t) { return 0; }
void VISE_CALL bridge_pop_font(void*) {}
void VISE_CALL bridge_measure_text(void*, const char*, uint32_t, float* out_w, float* out_h)
{
    if (out_w != nullptr)
        *out_w = 0.0f;
    if (out_h != nullptr)
        *out_h = 0.0f;
}
void VISE_CALL bridge_draw_text_ex(void*, float, float, const char*, float, float, float, float,
                                   uint32_t) {}
uint32_t VISE_CALL bridge_create_canvas(void*, uint32_t, uint32_t) { return 0u; }
int VISE_CALL bridge_update_canvas(void*, uint32_t, const uint8_t*, std::size_t, uint32_t) { return 0; }
int VISE_CALL bridge_draw_canvas(void*, uint32_t, float, float, float, float,
                                 float, float, float, float) { return 0; }
void VISE_CALL bridge_destroy_canvas(void*, uint32_t) {}
void VISE_CALL bridge_get_viewport_size(void*, float* out_w, float* out_h)
{
    if (out_w != nullptr)
        *out_w = 0.0f;
    if (out_h != nullptr)
        *out_h = 0.0f;
}
void VISE_CALL bridge_push_clip_rect(void*, float, float, float, float) {}
void VISE_CALL bridge_pop_clip_rect(void*) {}
void VISE_CALL bridge_draw_rect_outline(void*, float, float, float, float,
                                        float, float, float, float, float, float) {}
int VISE_CALL bridge_draw_game_atlas(void*, float, float, float, float,
                                     float, float, float, float,
                                     float, float, float, float) { return 0; }

void VISE_CALL public_draw_text(void*, float, float, vise_str_view_t,
                                float, float, float, float, float, int32_t) {}

void VISE_CALL public_measure_text(void*, vise_str_view_t, float,
                                   float* out_width, float* out_height)
{
    if (out_width != nullptr)
        *out_width = 0.0f;
    if (out_height != nullptr)
        *out_height = 0.0f;
}

void VISE_CALL public_draw_text_px(void*, float, float, vise_str_view_t, float, int32_t,
                                   float, float, float, float, int32_t) {}

void VISE_CALL public_measure_text_px(void*, vise_str_view_t, float, int32_t,
                                      float* out_width, float* out_height)
{
    if (out_width != nullptr)
        *out_width = 0.0f;
    if (out_height != nullptr)
        *out_height = 0.0f;
}

void VISE_CALL public_draw_rect_gradient(void*, float, float, float, float,
                                         float, float, float, float,
                                         float, float, float, float, int32_t) {}

void VISE_CALL bridge_draw_rect_gradient(void*, float, float, float, float,
                                         float, float, float, float,
                                         float, float, float, float, int32_t) {}
void VISE_CALL bridge_draw_text_px(void*, float, float, const char*, float, int32_t,
                                   float, float, float, float, int32_t) {}
void VISE_CALL bridge_measure_text_px(void*, const char*, float, int32_t,
                                      float* out_w, float* out_h)
{
    if (out_w != nullptr)
        *out_w = 0.0f;
    if (out_h != nullptr)
        *out_h = 0.0f;
}

int32_t VISE_CALL public_update_canvas(void*, uint32_t, const uint8_t*, std::size_t, uint32_t)
{
    return 0;
}

int32_t VISE_CALL public_draw_canvas(void*, uint32_t, float, float, float, float,
                                     float, float, float, float)
{
    return 0;
}

#endif // VISE_HAS_IMGUI_OVERLAY

} // namespace

ViseUiDrawBridge make_imgui_ui_draw_bridge() noexcept
{
    ViseUiDrawBridge bridge{};
    bridge.size = sizeof(ViseUiDrawBridge);
    bridge.ctx = nullptr;
    bridge.begin_window = &bridge_begin_window;
    bridge.end_window = &bridge_end_window;
    bridge.text = &bridge_text;
    bridge.button = &bridge_button;
    bridge.checkbox = &bridge_checkbox;
    bridge.slider_float = &bridge_slider_float;
    bridge.slider_int = &bridge_slider_int;
    bridge.separator = &bridge_separator;
    bridge.same_line = &bridge_same_line;
    bridge.push_style_color = &bridge_push_style_color;
    bridge.pop_style_color = &bridge_pop_style_color;
    bridge.draw_rect = &bridge_draw_rect;
    bridge.draw_text = &bridge_draw_text;
    bridge.draw_line = &bridge_draw_line;
    bridge.draw_image = &bridge_draw_image;
    bridge.load_font = &bridge_load_font;
    bridge.push_font = &bridge_push_font;
    bridge.pop_font = &bridge_pop_font;
    bridge.measure_text = &bridge_measure_text;
    bridge.draw_text_ex = &bridge_draw_text_ex;
    bridge.create_canvas = &bridge_create_canvas;
    bridge.update_canvas = &bridge_update_canvas;
    bridge.draw_canvas = &bridge_draw_canvas;
    bridge.destroy_canvas = &bridge_destroy_canvas;
    bridge.get_viewport_size = &bridge_get_viewport_size;
    bridge.push_clip_rect = &bridge_push_clip_rect;
    bridge.pop_clip_rect = &bridge_pop_clip_rect;
    bridge.draw_rect_outline = &bridge_draw_rect_outline;
    bridge.draw_game_atlas = &bridge_draw_game_atlas;
    bridge.draw_rect_gradient = &bridge_draw_rect_gradient;
    bridge.draw_text_px = &bridge_draw_text_px;
    bridge.measure_text_px = &bridge_measure_text_px;
    return bridge;
}

bool store_installed_game_atlas(const uint8_t* rgba, uint32_t width, uint32_t height) noexcept
{
    if (g_active_overlay == nullptr)
        return true;
    try {
        return g_active_overlay->upload_game_atlas(rgba, width, height);
    } catch (...) {
        return false;
    }
}

vise_draw_api_v1 make_public_overlay_draw_api(const Dx12ImGuiOverlay* overlay) noexcept
{
    vise_draw_api_v1 api{};
    api.size = sizeof(vise_draw_api_v1);
    api.ctx = nullptr;
    float w = 0.0f;
    float h = 0.0f;
    if (overlay != nullptr)
        overlay->get_viewport_size(&w, &h);
    api.viewport_width = w;
    api.viewport_height = h;
    api.draw_rect = &bridge_draw_rect;
    api.draw_rect_outline = &bridge_draw_rect_outline;
    api.draw_line = &bridge_draw_line;
    api.draw_text = &public_draw_text;
    api.measure_text = &public_measure_text;
    api.draw_text_px = &public_draw_text_px;
    api.measure_text_px = &public_measure_text_px;
    api.draw_rect_gradient = &public_draw_rect_gradient;
    api.push_clip_rect = &bridge_push_clip_rect;
    api.pop_clip_rect = &bridge_pop_clip_rect;
    api.create_canvas = &bridge_create_canvas;
    api.update_canvas = &public_update_canvas;
    api.draw_canvas = &public_draw_canvas;
    api.destroy_canvas = &bridge_destroy_canvas;
    return api;
}

vise_draw_api_v1 make_external_overlay_draw_api(float viewport_w, float viewport_h) noexcept
{
    vise_draw_api_v1 api = make_public_overlay_draw_api(nullptr);
    api.viewport_width = (std::isfinite(viewport_w) && viewport_w > 0.0f) ? viewport_w : 0.0f;
    api.viewport_height = (std::isfinite(viewport_h) && viewport_h > 0.0f) ? viewport_h : 0.0f;
    return api;
}

Dx12ImGuiOverlay::Dx12ImGuiOverlay() noexcept
{
    InitializeCriticalSection(&imgui_lock_);
}

Dx12ImGuiOverlay::~Dx12ImGuiOverlay() noexcept
{
    uninstall();
    DeleteCriticalSection(&imgui_lock_);
}

void Dx12ImGuiOverlay::release_pinned_modules() noexcept
{
    if (pinned_queue_module_ != nullptr) {
        FreeLibrary(pinned_queue_module_);
        pinned_queue_module_ = nullptr;
    }
    if (pinned_swapchain_module_ != nullptr) {
        FreeLibrary(pinned_swapchain_module_);
        pinned_swapchain_module_ = nullptr;
    }
}

HRESULT Dx12ImGuiOverlay::install(bool prefer_warp) noexcept
{
#if !(defined(VISE_HAS_IMGUI_OVERLAY) && VISE_HAS_IMGUI_OVERLAY)
    (void)prefer_warp;
    last_hr_.store(E_NOTIMPL, std::memory_order_relaxed);
    return E_NOTIMPL;
#else
    ScopedInternalGuard internal_guard(g_in_overlay_internal);

    // Do not call CreateDXGIFactory / D3D12CreateDevice / CreateSwapChain while
    // frame generation is in play. That dummy swap chain is either tracked by
    // sl.interposer.dll or it hands back the shared dxgi.dll vtable, and
    // patching that vtable is what makes DLSS-G / FSR FG refuse to enable.
    const FrameGenInstallDecision decision =
        decide_frame_gen_install(effective_frame_gen_signals());
    if (decision == FrameGenInstallDecision::skip_shared_vtable)
        return frame_gen_skip_hr();

    // probe_dx12_vtables and the temp device below each call D3D12CreateDevice.
    // The live installer in core_dll waits until the first script tick plus the
    // settle window before it gets here. Calling this during VODKA boot
    // deadlocks nvwgf2umx against PipelineMake.
    const Dx12VtableDiscovery disc = probe_dx12_vtables(prefer_warp);
    if (FAILED(disc.hr)) {
        last_hr_.store(disc.hr, std::memory_order_relaxed);
        return disc.hr;
    }

    ScopedTempWindow temp_window;
    HRESULT hr = temp_window.create();
    if (FAILED(hr)) {
        last_hr_.store(hr, std::memory_order_relaxed);
        return hr;
    }

    ScopedTempDx12 temp_dx12;
    hr = temp_dx12.initialize(temp_window.hwnd, prefer_warp);
    if (FAILED(hr)) {
        last_hr_.store(hr, std::memory_order_relaxed);
        return hr;
    }

    return install_slots(temp_dx12.swap_chain.Get(), temp_dx12.command_queue.Get(), nullptr, &disc);
#endif
}

HRESULT Dx12ImGuiOverlay::install_for(IDXGISwapChain3* swap_chain,
                                      ID3D12CommandQueue* command_queue) noexcept
{
#if !(defined(VISE_HAS_IMGUI_OVERLAY) && VISE_HAS_IMGUI_OVERLAY)
    (void)swap_chain;
    (void)command_queue;
    last_hr_.store(E_NOTIMPL, std::memory_order_relaxed);
    return E_NOTIMPL;
#else
    if (swap_chain == nullptr) {
        last_hr_.store(E_INVALIDARG, std::memory_order_relaxed);
        return E_INVALIDARG;
    }

    ScopedInternalGuard internal_guard(g_in_overlay_internal);

    // A missing queue is filled from a temporary device. That device's queue
    // vtable is the shared d3d12.dll one (or sl.interposer.dll's). Do not
    // create it while frame generation safe mode is in effect.
    if (command_queue == nullptr) {
        const FrameGenInstallDecision decision =
            decide_frame_gen_install(effective_frame_gen_signals());
        if (decision == FrameGenInstallDecision::skip_shared_vtable)
            return frame_gen_skip_hr();
    }

    ScopedTempDx12 temp_dx12;
    ID3D12CommandQueue* queue_to_hook = command_queue;
    if (queue_to_hook == nullptr) {
        const HRESULT hr = temp_dx12.initialize(nullptr, /*prefer_warp=*/false);
        if (FAILED(hr)) {
            last_hr_.store(hr, std::memory_order_relaxed);
            return hr;
        }
        queue_to_hook = temp_dx12.command_queue.Get();
    }

    return install_slots(swap_chain, queue_to_hook, command_queue, nullptr);
#endif
}

HRESULT Dx12ImGuiOverlay::install_slots(IDXGISwapChain3* swap_chain,
                                        ID3D12CommandQueue* queue_to_hook,
                                        ID3D12CommandQueue* command_queue,
                                        const Dx12VtableDiscovery* probe) noexcept
{
    ComPtr<IDXGISwapChain3> retained_chain = swap_chain;
    ComPtr<ID3D12CommandQueue> retained_queue = queue_to_hook;
    ComPtr<ID3D12CommandQueue> observed = command_queue;
    void** const swap_vtable = *reinterpret_cast<void***>(swap_chain);
    void** const queue_vtable = *reinterpret_cast<void***>(queue_to_hook);
    if (swap_vtable == nullptr || queue_vtable == nullptr) {
        last_hr_.store(E_POINTER, std::memory_order_relaxed);
        return E_POINTER;
    }

    const Dx12VtableDiscovery live{S_OK, swap_vtable[present_vtable_slot],
                                    swap_vtable[resize_buffers_vtable_slot],
                                    queue_vtable[execute_lists_vtable_slot], false};
    const auto match = compare_dx12_probes(probe ? *probe : live, live);
    wrapped_.store(match == Dx12ProbeMatch::wrapped, std::memory_order_relaxed);
    if (match == Dx12ProbeMatch::invalid) {
        last_hr_.store(E_POINTER, std::memory_order_relaxed);
        return E_POINTER;
    }

    SrwExclusiveLock lock(g_overlay_hook_lock);
    if (installed_.load(std::memory_order_acquire) || g_active_overlay != nullptr) {
        last_hr_.store(E_UNEXPECTED, std::memory_order_relaxed);
        return E_UNEXPECTED;
    }

    // Per-slot gate. The raw dxgi.dll swap-chain vtable and the raw d3d12.dll
    // command-queue vtable stay untouched while frame generation is in play.
    // A Streamline / ReShade / other private target may still be patched.
    const FrameGenSignals fg_signals = effective_frame_gen_signals();
    const FrameGenCompatMode fg_mode = fg_signals.mode;
    const FrameGenInstallDecision fg_decision = decide_frame_gen_install(fg_signals);
    const bool remember_shared = fg_mode == FrameGenCompatMode::automatic &&
                                 !fg_signals.in_process_overlay_required &&
                                 fg_decision == FrameGenInstallDecision::hook_shared_vtable;
    const Dx12CodeModule swap_image = classify_dx12_code_module(swap_vtable);
    const Dx12CodeModule queue_image = classify_dx12_code_module(queue_vtable);
    void* const present1_fn = swap_vtable[present1_vtable_slot];
    void* const resize1_fn = swap_vtable[resize_buffers1_vtable_slot];
    const bool patch_present = frame_gen_may_patch_slot(
        fg_decision, FrameGenSlotId::present, classify_dx12_code_module(live.swapchain_present),
        swap_image);
    const bool patch_present1 = frame_gen_may_patch_slot(
        fg_decision, FrameGenSlotId::present1, classify_dx12_code_module(present1_fn), swap_image);
    const bool patch_resize = frame_gen_may_patch_slot(
        fg_decision, FrameGenSlotId::resize,
        classify_dx12_code_module(live.swapchain_resize_buffers), swap_image);
    const bool patch_resize1 = frame_gen_may_patch_slot(
        fg_decision, FrameGenSlotId::resize1, classify_dx12_code_module(resize1_fn), swap_image);
    const bool patch_execute = frame_gen_may_patch_slot(
        fg_decision, FrameGenSlotId::execute,
        classify_dx12_code_module(live.command_queue_execute_lists), queue_image);
    if (!patch_present) {
        return frame_gen_skip_hr();
    }

    pinned_swapchain_module_ = pin_module_for_address(swap_vtable);
    pinned_queue_module_ = pin_module_for_address(queue_vtable);
    note_streamline_present_slot(live.swapchain_present);

    g_execute_lists_latched.store(false, std::memory_order_release);

    bool published_shared = false;
    void* orig_present = nullptr;
    if (!present_hook_.install(swap_chain,
                               present_vtable_slot,
                               reinterpret_cast<void*>(&detour_present),
                               &orig_present, live.swapchain_present) ||
        orig_present == nullptr ||
        orig_present == reinterpret_cast<void*>(&detour_present)) {
        present_hook_.uninstall();
        g_orig_present.store(nullptr, std::memory_order_release);
        release_pinned_modules();
        last_hr_.store(E_FAIL, std::memory_order_relaxed);
        return E_FAIL;
    }
    g_orig_present.store(reinterpret_cast<PresentFn>(orig_present), std::memory_order_release);
    if (remember_shared &&
        publish_frame_gen_shared_slot(frame_gen_slot_present, &swap_vtable[present_vtable_slot],
                                      orig_present))
        published_shared = true;

    g_orig_resize_buffers.store(nullptr, std::memory_order_release);
    if (patch_resize) {
        void* orig_resize = nullptr;
        if (!resize_buffers_hook_.install(swap_chain,
                                          resize_buffers_vtable_slot,
                                          reinterpret_cast<void*>(&detour_resize_buffers),
                                          &orig_resize, live.swapchain_resize_buffers)) {
            present_hook_.uninstall();
            g_orig_present.store(nullptr, std::memory_order_release);
            release_pinned_modules();
            last_hr_.store(E_FAIL, std::memory_order_relaxed);
            return E_FAIL;
        }
        g_orig_resize_buffers.store(reinterpret_cast<ResizeBuffersFn>(orig_resize),
                                    std::memory_order_release);
        if (remember_shared &&
            publish_frame_gen_shared_slot(frame_gen_slot_resize, &swap_vtable[resize_buffers_vtable_slot],
                                          orig_resize))
            published_shared = true;
    }

    // Optional IDXGISwapChain1::Present1 (slot 22) and IDXGISwapChain3::ResizeBuffers1 (slot 39)
    // hooks for runners and wrappers (e.g. ReShade 6.8+ / RenoDX) that present or resize via the
    // extended swapchain methods instead of Present / ResizeBuffers.
    g_orig_present1.store(nullptr, std::memory_order_release);
    if (patch_present1 &&
        present1_fn != nullptr &&
        present1_fn != live.swapchain_present &&
        present1_fn != reinterpret_cast<void*>(&detour_present) &&
        present1_fn != reinterpret_cast<void*>(&detour_present1)) {
        void* orig_present1 = nullptr;
        if (present1_hook_.install(swap_chain,
                                   present1_vtable_slot,
                                   reinterpret_cast<void*>(&detour_present1),
                                   &orig_present1, present1_fn)) {
            g_orig_present1.store(reinterpret_cast<Present1Fn>(orig_present1),
                                  std::memory_order_release);
            if (remember_shared &&
                publish_frame_gen_shared_slot(frame_gen_slot_present1,
                                              &swap_vtable[present1_vtable_slot], orig_present1))
                published_shared = true;
        }
    }

    g_orig_resize_buffers1.store(nullptr, std::memory_order_release);
    if (patch_resize1 &&
        resize1_fn != nullptr &&
        resize1_fn != live.swapchain_resize_buffers &&
        resize1_fn != reinterpret_cast<void*>(&detour_resize_buffers) &&
        resize1_fn != reinterpret_cast<void*>(&detour_resize_buffers1)) {
        void* orig_resize1 = nullptr;
        if (resize_buffers1_hook_.install(swap_chain,
                                          resize_buffers1_vtable_slot,
                                          reinterpret_cast<void*>(&detour_resize_buffers1),
                                          &orig_resize1, resize1_fn)) {
            g_orig_resize_buffers1.store(reinterpret_cast<ResizeBuffers1Fn>(orig_resize1),
                                         std::memory_order_release);
            if (remember_shared &&
                publish_frame_gen_shared_slot(frame_gen_slot_resize1,
                                              &swap_vtable[resize_buffers1_vtable_slot], orig_resize1))
                published_shared = true;
        }
    }

    g_orig_execute_lists.store(nullptr, std::memory_order_release);
    if (patch_execute) {
        void* orig_exec = nullptr;
        if (!execute_lists_hook_.install(queue_to_hook,
                                         execute_lists_vtable_slot,
                                         reinterpret_cast<void*>(&detour_execute_command_lists),
                                         &orig_exec, live.command_queue_execute_lists) ||
            orig_exec == nullptr ||
            orig_exec == reinterpret_cast<void*>(&detour_execute_command_lists)) {
            execute_lists_hook_.uninstall();
            g_orig_execute_lists.store(nullptr, std::memory_order_release);
            g_orig_present.store(nullptr, std::memory_order_release);
            g_orig_present1.store(nullptr, std::memory_order_release);
            g_orig_resize_buffers.store(nullptr, std::memory_order_release);
            g_orig_resize_buffers1.store(nullptr, std::memory_order_release);
            resize_buffers1_hook_.uninstall();
            present1_hook_.uninstall();
            resize_buffers_hook_.uninstall();
            present_hook_.uninstall();
            release_pinned_modules();
            last_hr_.store(E_FAIL, std::memory_order_relaxed);
            return E_FAIL;
        }
        g_orig_execute_lists.store(reinterpret_cast<ExecuteCommandListsFn>(orig_exec),
                                   std::memory_order_release);
        if (remember_shared &&
            publish_frame_gen_shared_slot(frame_gen_slot_execute, &queue_vtable[execute_lists_vtable_slot],
                                          orig_exec))
            published_shared = true;
    }

    target_swap_chain_ = probe ? nullptr : swap_chain;
    target_command_queue_ = command_queue;
    // Only keep strong refs to temporary probe objects when their vtable does
    // not live inside a pinned module. Keeping a dummy probe swapchain alive
    // after ScopedTempWindow destroys its HWND leaves a zombie flip-model
    // swapchain attached to a dead window for the rest of the process.
    const bool keep_chain_ref = (probe == nullptr) || (pinned_swapchain_module_ == nullptr);
    const bool keep_queue_ref = (probe == nullptr) || (pinned_queue_module_ == nullptr);
    hook_chain_ = keep_chain_ref ? std::move(retained_chain) : ComPtr<IDXGISwapChain3>{};
    hook_queue_ = keep_queue_ref ? std::move(retained_queue) : ComPtr<ID3D12CommandQueue>{};
    observed_queue_ = std::move(observed);
    last_bound_present_ms_ = 0u;
    rebind_candidate_ = nullptr;
    rebind_candidate_hits_ = 0u;
    cross_thread_queue_wait_presents_ = 0u;
    dual_swapchain_noted_.store(false, std::memory_order_relaxed);
    gpu_wait_timeout_noted_.store(false, std::memory_order_relaxed);
    frames_rendered_.store(0u, std::memory_order_relaxed);
    present_calls_.store(0u, std::memory_order_relaxed);
    execute_lists_calls_.store(0u, std::memory_order_relaxed);
    width_.store(0u, std::memory_order_relaxed);
    height_.store(0u, std::memory_order_relaxed);
    display_width_.store(0.0f, std::memory_order_relaxed);
    display_height_.store(0.0f, std::memory_order_relaxed);
    reported_buffer_count_.store(0u, std::memory_order_relaxed);
    resize_count_.store(0u, std::memory_order_relaxed);
    last_hr_.store(S_OK, std::memory_order_relaxed);
    fps_x100_.store(0u, std::memory_order_relaxed);
    fps_window_start_ms_ = 0u;
    fps_window_frames_ = 0u;
    {
        std::lock_guard<std::mutex> slock(screenshot_mutex_);
        screenshot_shutting_down_ = false;
        pending_screenshot_ = PendingScreenshot{};
        screenshot_pending_.store(false, std::memory_order_release);
    }

    ++g_overlay_generation;
    vise::offline::pause_icons::bump_overlay_generation();
    g_overlay_resizing.store(false, std::memory_order_release);
    g_active_overlay = this;
    installed_.store(true, std::memory_order_release);
    // automatic may have hooked the shared vtables before a frame-generation
    // DLL existed. The watch puts the real functions back if one shows up.
    // `off` does not watch: that mode keeps the hook and leaves FG disabled.
    const auto installed_present = g_orig_present.load(std::memory_order_relaxed);
    const auto installed_exec = g_orig_execute_lists.load(std::memory_order_relaxed);
    if (remember_shared &&
        (published_shared ||
         classify_dx12_code_module(reinterpret_cast<const void*>(installed_present)) ==
             Dx12CodeModule::dxgi ||
         (installed_exec != nullptr &&
          classify_dx12_code_module(reinterpret_cast<const void*>(installed_exec)) ==
              Dx12CodeModule::d3d12)))
        start_frame_gen_release_watch();
    return S_OK;
}

void Dx12ImGuiOverlay::uninstall() noexcept
{
    abort_pending_screenshot("DX12 overlay uninstalled");
    {
        SrwExclusiveLock lock(g_overlay_hook_lock);
        if (!installed_.load(std::memory_order_acquire))
            return;

        g_execute_lists_latched.store(false, std::memory_order_release);

        present_hook_.uninstall();
        present1_hook_.uninstall();
        resize_buffers_hook_.uninstall();
        resize_buffers1_hook_.uninstall();
        execute_lists_hook_.uninstall();

        if (g_active_overlay == this)
            g_active_overlay = nullptr;

        g_overlay_uninstall_waiting.store(true, std::memory_order_seq_cst);
        const DWORD current_tid = GetCurrentThreadId();
        while (g_overlay_active_detours.load(std::memory_order_seq_cst) > 0u &&
               g_overlay_detour_tid.load(std::memory_order_acquire) != current_tid) {
            (void)SleepConditionVariableSRW(
                &g_overlay_detour_cv, &g_overlay_hook_lock, INFINITE, 0);
        }
        g_overlay_uninstall_waiting.store(false, std::memory_order_release);

        installed_.store(false, std::memory_order_release);
    }

    unhook_wndproc();
    shutdown_renderer();
    {
        std::lock_guard<std::mutex> lock(canvas_mutex_);
        canvases_.clear();
        compat_layer_id_.store(0u, std::memory_order_release);
    }

    device_lost_.store(false, std::memory_order_release);
    device_lost_noted_.store(false, std::memory_order_release);
    extent_rejected_noted_.store(false, std::memory_order_release);
    lost_device_.Reset();

    target_swap_chain_ = nullptr;
    target_command_queue_ = nullptr;
    observed_queue_.Reset();
    queue_latched_.store(false, std::memory_order_release);
    queue_rebind_pending_.store(false, std::memory_order_release);
    present_queue_authoritative_ = false;
    last_bound_present_ms_ = 0u;
    rebind_candidate_ = nullptr;
    rebind_candidate_hits_ = 0u;
    cross_thread_queue_wait_presents_ = 0u;
    hook_chain_.Reset();
    hook_queue_.Reset();

    release_pinned_modules();
}

bool Dx12ImGuiOverlay::installed() const noexcept
{
    return installed_.load(std::memory_order_acquire);
}

void Dx12ImGuiOverlay::set_cursor_visible(bool visible) noexcept
{
    cursor_visible_.store(visible, std::memory_order_release);
}

void Dx12ImGuiOverlay::set_text_input_active(bool active) noexcept
{
    text_input_active_.store(active, std::memory_order_release);
}

void Dx12ImGuiOverlay::set_status_toggle_key(UINT vk) noexcept
{
    status_toggle_vk_.store(vk, std::memory_order_release);
}

void Dx12ImGuiOverlay::set_status_visible(bool visible) noexcept
{
    status_visible_.store(visible, std::memory_order_release);
}

void Dx12ImGuiOverlay::set_input_swallow(bool swallow) noexcept
{
    swallow_keys_.store(swallow, std::memory_order_release);
}

void Dx12ImGuiOverlay::set_visible(bool visible) noexcept
{
    visible_.store(visible, std::memory_order_release);
}

void Dx12ImGuiOverlay::toggle_visible() noexcept
{
    bool expected = visible_.load(std::memory_order_acquire);
    while (!visible_.compare_exchange_weak(
        expected, !expected, std::memory_order_acq_rel, std::memory_order_acquire)) {
    }
}

bool Dx12ImGuiOverlay::visible() const noexcept
{
    return visible_.load(std::memory_order_acquire);
}

void Dx12ImGuiOverlay::set_toggle_keys(UINT primary_vk, UINT secondary_vk) noexcept
{
    primary_toggle_vk_.store(primary_vk, std::memory_order_relaxed);
    secondary_toggle_vk_.store(secondary_vk, std::memory_order_relaxed);
}

void Dx12ImGuiOverlay::set_status(const Dx12OverlayStatus& status)
{
    std::lock_guard<std::mutex> lock(config_mutex_);
    status_ = status;
}

void Dx12ImGuiOverlay::set_status_provider(StatusProvider provider)
{
    std::lock_guard<std::mutex> lock(config_mutex_);
    status_provider_ = std::move(provider);
}

void Dx12ImGuiOverlay::set_render_callback(RenderCallback callback, void* user) noexcept
{
    std::lock_guard<std::mutex> lock(config_mutex_);
    render_callback_ = callback;
    render_callback_user_ = user;
}

void Dx12ImGuiOverlay::set_config(const Config& config) noexcept
{
    prefer_warp_cfg_.store(config.prefer_warp, std::memory_order_relaxed);
    use_default_window_.store(config.use_default_window, std::memory_order_relaxed);
    primary_toggle_vk_.store(config.enable_insert_toggle ? VK_INSERT : 0u, std::memory_order_relaxed);
    secondary_toggle_vk_.store(config.enable_f2_toggle ? VK_F2 : 0u, std::memory_order_relaxed);
    frame_gen_mode_cfg_.store(static_cast<std::uint8_t>(config.frame_gen_compat),
                              std::memory_order_relaxed);
    in_process_overlay_required_.store(config.in_process_overlay_required,
                                       std::memory_order_relaxed);
}

Dx12ImGuiOverlay::Config Dx12ImGuiOverlay::config() const noexcept
{
    Config out{};
    out.prefer_warp = prefer_warp_cfg_.load(std::memory_order_relaxed);
    out.enable_insert_toggle = (primary_toggle_vk_.load(std::memory_order_relaxed) != 0u);
    out.enable_f2_toggle = (secondary_toggle_vk_.load(std::memory_order_relaxed) != 0u);
    out.use_default_window = use_default_window_.load(std::memory_order_relaxed);
    out.frame_gen_compat = static_cast<FrameGenCompatMode>(
        frame_gen_mode_cfg_.load(std::memory_order_relaxed));
    out.in_process_overlay_required =
        in_process_overlay_required_.load(std::memory_order_relaxed);
    return out;
}

FrameGenSignals Dx12ImGuiOverlay::effective_frame_gen_signals() const noexcept
{
    FrameGenSignals signals = query_frame_gen_signals(effective_frame_gen_mode());
    signals.in_process_overlay_required =
        in_process_overlay_required_.load(std::memory_order_relaxed);
    return signals;
}

FrameGenCompatMode Dx12ImGuiOverlay::effective_frame_gen_mode() const noexcept
{
    const auto fallback = static_cast<FrameGenCompatMode>(
        frame_gen_mode_cfg_.load(std::memory_order_relaxed));
    return resolve_frame_gen_mode(fallback);
}

HRESULT Dx12ImGuiOverlay::frame_gen_skip_hr() noexcept
{
    note_frame_gen_install_skipped();
    OutputDebugStringA(frame_gen_safe_skip_message());
    OutputDebugStringA("\n");
    last_hr_.store(static_cast<HRESULT>(frame_gen_safe_skip_hr), std::memory_order_relaxed);
    return static_cast<HRESULT>(frame_gen_safe_skip_hr);
}

void Dx12ImGuiOverlay::set_asset_root(const std::filesystem::path& root)
{
    set_asset_roots({root});
}

void Dx12ImGuiOverlay::set_asset_roots(const std::vector<std::filesystem::path>& roots)
{
    std::lock_guard<std::mutex> lock(config_mutex_);
    asset_roots_ = roots;
}

HRESULT Dx12ImGuiOverlay::install_auto_hook(const Config& config) noexcept
{
    set_config(config);
    return install(config.prefer_warp);
}

HRESULT Dx12ImGuiOverlay::install_auto_hook() noexcept
{
    return install_auto_hook(config());
}

void Dx12ImGuiOverlay::set_render_fn(RenderFn fn)
{
    std::lock_guard<std::mutex> lock(config_mutex_);
    render_fn_ = std::move(fn);
}

void Dx12ImGuiOverlay::set_hud_fn(RenderFn fn)
{
    std::lock_guard<std::mutex> lock(config_mutex_);
    const bool has_fn = static_cast<bool>(fn);
    hud_fn_ = std::move(fn);
    has_hud_fn_.store(has_fn, std::memory_order_release);
}

void Dx12ImGuiOverlay::set_hud_active_fn(HudActiveFn fn, void* user) noexcept
{
    // Clear predicate first so a concurrent reader never pairs a new callback
    // with a stale user pointer.
    hud_active_fn_.store(nullptr, std::memory_order_release);
    hud_active_user_.store(fn != nullptr ? user : nullptr, std::memory_order_release);
    hud_active_fn_.store(fn, std::memory_order_release);
}

void Dx12ImGuiOverlay::set_key_fn(KeyFn fn, std::function<bool(uint32_t)> blocked,
                                  InputFilter filter)
{
    std::lock_guard<std::mutex> lock(config_mutex_);
    const bool has_fn = static_cast<bool>(fn);
    key_fn_ = std::move(fn);
    key_blocked_ = std::move(blocked);
    input_filter_ = std::move(filter);
    has_key_fn_.store(has_fn, std::memory_order_release);
}

void Dx12ImGuiOverlay::set_core(vise::offline::Core* core,
                                vise::offline::Core::UiTabObserver observer,
                                void* observer_ctx) noexcept
{
    std::lock_guard<std::mutex> lock(config_mutex_);
    core_ = core;
    core_observer_ = observer;
    core_observer_ctx_ = observer_ctx;
}

Dx12ImGuiStats Dx12ImGuiOverlay::stats() const noexcept
{
    Dx12ImGuiStats out{};
    out.frames_rendered = frames_rendered_.load(std::memory_order_relaxed);
    out.present_calls = present_calls_.load(std::memory_order_relaxed);
    out.execute_lists_calls = execute_lists_calls_.load(std::memory_order_relaxed);
    out.width = width_.load(std::memory_order_relaxed);
    out.height = height_.load(std::memory_order_relaxed);
    out.buffer_count = reported_buffer_count_.load(std::memory_order_relaxed);
    out.resize_count = resize_count_.load(std::memory_order_relaxed);
    out.fps = static_cast<double>(fps_x100_.load(std::memory_order_relaxed)) / 100.0;
    out.imgui_initialized = renderer_ready_.load(std::memory_order_acquire);
    out.visible = visible_.load(std::memory_order_acquire);
    out.wndproc_hooked = wndproc_hooked_.load(std::memory_order_acquire);
    out.last_hr = last_hr_.load(std::memory_order_relaxed);
    return out;
}

HWND Dx12ImGuiOverlay::window() const noexcept
{
    return hwnd_;
}

void Dx12ImGuiOverlay::abort_pending_screenshot(const char* reason) noexcept
{
    try {
        std::lock_guard<std::mutex> lock(screenshot_mutex_);
        screenshot_shutting_down_ = true;
        screenshot_pending_.store(false, std::memory_order_release);
        if (pending_screenshot_.requested) {
            pending_screenshot_.requested = false;
            pending_screenshot_.completed = true;
            pending_screenshot_.result = Dx12ScreenshotResult{};
            pending_screenshot_.result.ok = false;
            pending_screenshot_.result.error = reason != nullptr ? reason : "screenshot aborted";
        }
        screenshot_cv_.notify_all();
    } catch (...) {
    }
}

void Dx12ImGuiOverlay::release_screenshot_gpu_resources() noexcept
{
    if (screenshot_fence_event_ != nullptr) {
        CloseHandle(screenshot_fence_event_);
        screenshot_fence_event_ = nullptr;
    }
    screenshot_fence_.Reset();
    screenshot_cmd_list_.Reset();
    screenshot_allocator_.Reset();
    screenshot_fence_value_ = 0u;
}

Dx12ScreenshotResult Dx12ImGuiOverlay::capture_backbuffer(uint32_t timeout_ms) noexcept
{
    Dx12ScreenshotResult res{};
    try {
        if (!installed_.load(std::memory_order_acquire) ||
            !renderer_ready_.load(std::memory_order_acquire) ||
            device_lost_.load(std::memory_order_acquire)) {
            res.error = "DX12 overlay renderer not active";
            return res;
        }

        const uint32_t clamped_ms = std::clamp(timeout_ms, 50u, 10000u);
        std::lock_guard<std::mutex> call_lock(screenshot_call_mutex_);

        std::unique_lock<std::mutex> lock(screenshot_mutex_);
        if (screenshot_shutting_down_ || !renderer_ready_.load(std::memory_order_acquire)) {
            res.error = "DX12 overlay renderer not active";
            return res;
        }

        pending_screenshot_ = PendingScreenshot{};
        pending_screenshot_.requested = true;
        screenshot_pending_.store(true, std::memory_order_release);

        const bool done = screenshot_cv_.wait_for(
            lock,
            std::chrono::milliseconds(clamped_ms),
            [&]() { return pending_screenshot_.completed || screenshot_shutting_down_; });

        if (!done) {
            pending_screenshot_.requested = false;
            screenshot_pending_.store(false, std::memory_order_release);
            res.error = "timed out waiting for DX12 Present frame";
            return res;
        }

        if (pending_screenshot_.completed) {
            res = std::move(pending_screenshot_.result);
            pending_screenshot_ = PendingScreenshot{};
            return res;
        }

        res.error = "DX12 overlay shutting down";
        return res;
    } catch (...) {
        res.ok = false;
        res.rgba.clear();
        res.error = "unexpected error during DX12 screenshot capture";
        return res;
    }
}

void Dx12ImGuiOverlay::process_pending_screenshot() noexcept
{
    auto finish = [this](Dx12ScreenshotResult out) noexcept {
        try {
            std::lock_guard<std::mutex> lock(screenshot_mutex_);
            pending_screenshot_.result = std::move(out);
            pending_screenshot_.completed = true;
            screenshot_cv_.notify_all();
        } catch (...) {
        }
    };

    try {
        {
            std::lock_guard<std::mutex> lock(screenshot_mutex_);
            if (!pending_screenshot_.requested) {
                screenshot_pending_.store(false, std::memory_order_release);
                return;
            }
            pending_screenshot_.requested = false;
            screenshot_pending_.store(false, std::memory_order_release);
        }

        Dx12ScreenshotResult result{};
        if (!swap_chain_ || !device_ || !command_queue_ || buffers_need_recreate_) {
            result.error = "DX12 swapchain not ready for readback";
            finish(std::move(result));
            return;
        }

        if (is_dxgi_device_lost(device_->GetDeviceRemovedReason())) {
            result.error = "DX12 device lost";
            finish(std::move(result));
            return;
        }

        const UINT bb_idx = swap_chain_->GetCurrentBackBufferIndex();
        ComPtr<ID3D12Resource> back_buffer;
        HRESULT hr = swap_chain_->GetBuffer(bb_idx, IID_PPV_ARGS(&back_buffer));
        if (FAILED(hr) || !back_buffer) {
            result.error = "failed to acquire current DX12 backbuffer";
            finish(std::move(result));
            return;
        }

        const D3D12_RESOURCE_DESC bb_desc = back_buffer->GetDesc();
        if (bb_desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D ||
            bb_desc.Width == 0u || bb_desc.Height == 0u ||
            bb_desc.Width > kOverlayMaxClientExtent || bb_desc.Height > kOverlayMaxClientExtent ||
            bb_desc.SampleDesc.Count != 1u) {
            result.error = "unsupported DX12 backbuffer dimensions or MSAA";
            finish(std::move(result));
            return;
        }

        DevBridgePixelFormat pixel_fmt = DevBridgePixelFormat::rgba8_unorm;
        switch (bb_desc.Format) {
        case DXGI_FORMAT_R8G8B8A8_UNORM:
        case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
        case DXGI_FORMAT_R8G8B8A8_TYPELESS:
            pixel_fmt = DevBridgePixelFormat::rgba8_unorm;
            break;
        case DXGI_FORMAT_B8G8R8A8_UNORM:
        case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
        case DXGI_FORMAT_B8G8R8A8_TYPELESS:
            pixel_fmt = DevBridgePixelFormat::bgra8_unorm;
            break;
        case DXGI_FORMAT_R10G10B10A2_UNORM:
        case DXGI_FORMAT_R10G10B10A2_TYPELESS:
            pixel_fmt = DevBridgePixelFormat::r10g10b10a2_unorm;
            break;
        case DXGI_FORMAT_R16G16B16A16_FLOAT:
        case DXGI_FORMAT_R16G16B16A16_TYPELESS:
            pixel_fmt = DevBridgePixelFormat::r16g16b16a16_float;
            break;
        default:
            result.error = "unsupported DX12 backbuffer pixel format";
            finish(std::move(result));
            return;
        }

        if (!screenshot_allocator_) {
            hr = device_->CreateCommandAllocator(
                D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&screenshot_allocator_));
            if (FAILED(hr) || !screenshot_allocator_) {
                result.error = "failed to create DX12 screenshot command allocator";
                finish(std::move(result));
                return;
            }
        }
        if (!screenshot_cmd_list_) {
            hr = device_->CreateCommandList(
                0u, D3D12_COMMAND_LIST_TYPE_DIRECT, screenshot_allocator_.Get(),
                nullptr, IID_PPV_ARGS(&screenshot_cmd_list_));
            if (FAILED(hr) || !screenshot_cmd_list_) {
                result.error = "failed to create DX12 screenshot command list";
                finish(std::move(result));
                return;
            }
            hr = screenshot_cmd_list_->Close();
            if (FAILED(hr)) {
                screenshot_cmd_list_.Reset();
                result.error = "failed to close DX12 screenshot command list";
                finish(std::move(result));
                return;
            }
        }
        if (!screenshot_fence_) {
            hr = device_->CreateFence(0u, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&screenshot_fence_));
            if (FAILED(hr) || !screenshot_fence_) {
                result.error = "failed to create DX12 screenshot fence";
                finish(std::move(result));
                return;
            }
        }
        if (screenshot_fence_event_ == nullptr) {
            screenshot_fence_event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
            if (screenshot_fence_event_ == nullptr) {
                result.error = "failed to create DX12 screenshot fence event";
                finish(std::move(result));
                return;
            }
        }

        D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
        UINT num_rows = 0u;
        UINT64 row_size = 0u;
        UINT64 total_size = 0u;
        device_->GetCopyableFootprints(&bb_desc, 0u, 1u, 0u, &footprint,
                                       &num_rows, &row_size, &total_size);
        if (total_size == 0u || total_size > 256ull * 1024ull * 1024ull ||
            num_rows < bb_desc.Height || footprint.Offset >= total_size) {
            result.error = "invalid DX12 backbuffer copy footprint";
            finish(std::move(result));
            return;
        }

        D3D12_HEAP_PROPERTIES rb_heap{};
        rb_heap.Type = D3D12_HEAP_TYPE_READBACK;
        rb_heap.CreationNodeMask = 1u;
        rb_heap.VisibleNodeMask = 1u;

        D3D12_RESOURCE_DESC rb_desc{};
        rb_desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        rb_desc.Width = total_size;
        rb_desc.Height = 1u;
        rb_desc.DepthOrArraySize = 1u;
        rb_desc.MipLevels = 1u;
        rb_desc.Format = DXGI_FORMAT_UNKNOWN;
        rb_desc.SampleDesc.Count = 1u;
        rb_desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

        ComPtr<ID3D12Resource> readback;
        hr = device_->CreateCommittedResource(
            &rb_heap, D3D12_HEAP_FLAG_NONE, &rb_desc,
            D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&readback));
        if (FAILED(hr) || !readback) {
            result.error = "failed to allocate DX12 readback buffer";
            finish(std::move(result));
            return;
        }

        hr = screenshot_allocator_->Reset();
        if (FAILED(hr)) {
            result.error = "failed to reset DX12 screenshot allocator";
            finish(std::move(result));
            return;
        }
        hr = screenshot_cmd_list_->Reset(screenshot_allocator_.Get(), nullptr);
        if (FAILED(hr)) {
            result.error = "failed to reset DX12 screenshot command list";
            finish(std::move(result));
            return;
        }

        D3D12_RESOURCE_BARRIER to_copy{};
        to_copy.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        to_copy.Transition.pResource = back_buffer.Get();
        to_copy.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        to_copy.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
        to_copy.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
        screenshot_cmd_list_->ResourceBarrier(1u, &to_copy);

        D3D12_TEXTURE_COPY_LOCATION dst_loc{};
        dst_loc.pResource = readback.Get();
        dst_loc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        dst_loc.PlacedFootprint = footprint;

        D3D12_TEXTURE_COPY_LOCATION src_loc{};
        src_loc.pResource = back_buffer.Get();
        src_loc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        src_loc.SubresourceIndex = 0u;

        screenshot_cmd_list_->CopyTextureRegion(&dst_loc, 0u, 0u, 0u, &src_loc, nullptr);

        D3D12_RESOURCE_BARRIER to_present{};
        to_present.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        to_present.Transition.pResource = back_buffer.Get();
        to_present.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        to_present.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_SOURCE;
        to_present.Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;
        screenshot_cmd_list_->ResourceBarrier(1u, &to_present);

        hr = screenshot_cmd_list_->Close();
        if (FAILED(hr)) {
            result.error = "failed to close DX12 screenshot copy list";
            finish(std::move(result));
            return;
        }

        ID3D12CommandList* lists[] = {screenshot_cmd_list_.Get()};
        command_queue_->ExecuteCommandLists(1u, lists);

        const UINT64 target = ++screenshot_fence_value_;
        hr = command_queue_->Signal(screenshot_fence_.Get(), target);
        if (FAILED(hr)) {
            result.error = "failed to signal DX12 screenshot fence";
            finish(std::move(result));
            return;
        }

        const UINT64 completed = screenshot_fence_->GetCompletedValue();
        if (completed == (std::numeric_limits<UINT64>::max)()) {
            result.error = "DX12 device removed during screenshot fence";
            finish(std::move(result));
            return;
        }
        if (completed < target) {
            hr = screenshot_fence_->SetEventOnCompletion(target, screenshot_fence_event_);
            if (FAILED(hr)) {
                result.error = "failed to arm DX12 screenshot fence event";
                finish(std::move(result));
                return;
            }
            const DWORD wait_rc = WaitForSingleObject(screenshot_fence_event_, 2000u);
            if (wait_rc != WAIT_OBJECT_0) {
                result.error = "DX12 screenshot GPU readback timed out";
                finish(std::move(result));
                return;
            }
        }

        const D3D12_RANGE read_range{0u, static_cast<SIZE_T>(total_size)};
        void* mapped = nullptr;
        hr = readback->Map(0u, &read_range, &mapped);
        if (FAILED(hr) || mapped == nullptr) {
            result.error = "failed to map DX12 readback buffer";
            finish(std::move(result));
            return;
        }

        const auto* base = static_cast<const uint8_t*>(mapped) + footprint.Offset;
        const std::size_t avail = static_cast<std::size_t>(total_size - footprint.Offset);
        const uint32_t w = static_cast<uint32_t>(bb_desc.Width);
        const uint32_t h = bb_desc.Height;
        const bool converted = convert_dxgi_rows_to_rgba8(
            base, avail, w, h, footprint.Footprint.RowPitch, pixel_fmt, result.rgba);

        const D3D12_RANGE write_none{0u, 0u};
        readback->Unmap(0u, &write_none);

        if (!converted) {
            result.rgba.clear();
            result.error = "failed to convert DX12 backbuffer pixels";
            finish(std::move(result));
            return;
        }

        result.ok = true;
        result.width = w;
        result.height = h;
        finish(std::move(result));
    } catch (...) {
        Dx12ScreenshotResult err{};
        err.error = "exception during DX12 screenshot readback";
        finish(std::move(err));
    }
}

bool Dx12ImGuiOverlay::draw_image_resolved(const std::filesystem::path& target,
                                           float x, float y, float w, float h,
                                           float r, float g, float b, float a)
{
#if !(defined(VISE_HAS_IMGUI_OVERLAY) && VISE_HAS_IMGUI_OVERLAY)
    (void)target; (void)x; (void)y; (void)w; (void)h;
    (void)r; (void)g; (void)b; (void)a;
    return false;
#else
    if (!imgui_in_frame_ || !srv_heap_ || !device_ || !command_list_ ||
        ImGui::GetCurrentContext() == nullptr)
        return false;
    if (!are_finite_floats({x, y, w, h, r, g, b, a}) || w <= 0.0f)
        return false;
    if (!has_allowed_extension(target, {".png", ".jpg", ".jpeg", ".bmp", ".gif", ".tif", ".tiff"}))
        return false;

    const std::u8string key_u8 = target.u8string();
    const std::string key(reinterpret_cast<const char*>(key_u8.data()), key_u8.size());
    auto found = images_.find(key);
    if (found == images_.end()) {
        // Bail before decoding/uploading when the shared heap is full: a failed
        // load is not cached, so this would otherwise repeat every frame.
        bool has_slot = false;
        for (uint32_t i = 0u; i < srv_heap_capacity; ++i) {
            if (!srv_used_mask_.test(i)) {
                has_slot = true;
                break;
            }
        }
        if (!has_slot)
            return false;
        IWICImagingFactory* factory = wic_factory();
        if (factory == nullptr)
            return false;

        ComPtr<IWICBitmapDecoder> decoder;
        HRESULT hr = factory->CreateDecoderFromFilename(
            target.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &decoder);
        if (FAILED(hr) || !decoder)
            return false;

        ComPtr<IWICBitmapFrameDecode> frame;
        hr = decoder->GetFrame(0u, &frame);
        if (FAILED(hr) || !frame)
            return false;

        UINT width = 0u;
        UINT height = 0u;
        hr = frame->GetSize(&width, &height);
        if (FAILED(hr) || width == 0u || height == 0u ||
            width > 4096u || height > 4096u ||
            static_cast<uint64_t>(width) * static_cast<uint64_t>(height) > 16u * 1024u * 1024u)
            return false;

        ComPtr<IWICFormatConverter> converter;
        hr = factory->CreateFormatConverter(&converter);
        if (FAILED(hr) || !converter)
            return false;
        hr = converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppRGBA,
                                   WICBitmapDitherTypeNone, nullptr, 0.0,
                                   WICBitmapPaletteTypeCustom);
        if (FAILED(hr))
            return false;

        D3D12_RESOURCE_DESC desc{};
        desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        desc.Width = width;
        desc.Height = height;
        desc.DepthOrArraySize = 1u;
        desc.MipLevels = 1u;
        desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.SampleDesc.Count = 1u;
        desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;

        D3D12_HEAP_PROPERTIES default_heap{};
        default_heap.Type = D3D12_HEAP_TYPE_DEFAULT;
        default_heap.CreationNodeMask = 1u;
        default_heap.VisibleNodeMask = 1u;

        ComPtr<ID3D12Resource> resource;
        hr = device_->CreateCommittedResource(
            &default_heap, D3D12_HEAP_FLAG_NONE, &desc,
            D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&resource));
        if (FAILED(hr) || !resource)
            return false;

        D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
        UINT num_rows = 0u;
        UINT64 row_size = 0u;
        UINT64 total_size = 0u;
        device_->GetCopyableFootprints(&desc, 0u, 1u, 0u, &footprint,
                                       &num_rows, &row_size, &total_size);
        uint32_t copy_buffer_bytes = 0u;
        if (num_rows < height ||
            !validate_image_copy_footprint(width, height, footprint.Footprint.RowPitch,
                                           row_size, total_size, footprint.Offset,
                                           copy_buffer_bytes))
            return false;

        D3D12_RESOURCE_DESC upload_desc{};
        upload_desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        upload_desc.Width = total_size;
        upload_desc.Height = 1u;
        upload_desc.DepthOrArraySize = 1u;
        upload_desc.MipLevels = 1u;
        upload_desc.Format = DXGI_FORMAT_UNKNOWN;
        upload_desc.SampleDesc.Count = 1u;
        upload_desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

        D3D12_HEAP_PROPERTIES upload_heap{};
        upload_heap.Type = D3D12_HEAP_TYPE_UPLOAD;
        upload_heap.CreationNodeMask = 1u;
        upload_heap.VisibleNodeMask = 1u;

        ComPtr<ID3D12Resource> upload;
        hr = device_->CreateCommittedResource(
            &upload_heap, D3D12_HEAP_FLAG_NONE, &upload_desc,
            D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&upload));
        if (FAILED(hr) || !upload)
            return false;

        void* mapped = nullptr;
        hr = upload->Map(0u, nullptr, &mapped);
        if (FAILED(hr) || mapped == nullptr)
            return false;
        hr = converter->CopyPixels(nullptr, footprint.Footprint.RowPitch,
                                   copy_buffer_bytes,
                                   static_cast<BYTE*>(mapped));
        upload->Unmap(0u, nullptr);
        if (FAILED(hr))
            return false;

        D3D12_TEXTURE_COPY_LOCATION dst{};
        dst.pResource = resource.Get();
        dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        dst.SubresourceIndex = 0u;
        D3D12_TEXTURE_COPY_LOCATION src{};
        src.pResource = upload.Get();
        src.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        src.PlacedFootprint = footprint;
        D3D12_RESOURCE_BARRIER barrier{};
        barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barrier.Transition.pResource = resource.Get();
        barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
        barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        if (FAILED(ensure_frame_command_list_open()))
            return false;

        D3D12_CPU_DESCRIPTOR_HANDLE cpu{};
        D3D12_GPU_DESCRIPTOR_HANDLE gpu{};
        ImGui_ImplDX12_InitInfo info{};
        info.UserData = this;
        alloc_srv_descriptor(&info, &cpu, &gpu);
        if (cpu.ptr == 0u)
            return false;

        D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
        srv.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        srv.Texture2D.MipLevels = 1u;
        device_->CreateShaderResourceView(resource.Get(), &srv, cpu);

        CachedTexture cached{};
        cached.resource = resource;
        cached.upload = upload;
        cached.upload_fence = next_fence_value_.load(std::memory_order_acquire) + 1u;
        cached.cpu = cpu;
        cached.gpu = gpu;
        cached.width = static_cast<int>(width);
        cached.height = static_cast<int>(height);
        found = images_.emplace(key, std::move(cached)).first;

        // Record the upload before ImGui draws the image on this very list.
        // No second queue or CPU wait is needed inside Present.
        command_list_->CopyTextureRegion(&dst, 0u, 0u, 0u, &src, nullptr);
        command_list_->ResourceBarrier(1u, &barrier);
        frame_recorded_upload_ = true;
    }

    float draw_h = h;
    if (draw_h <= 0.0f && found->second.width > 0 && found->second.height > 0) {
        draw_h = w * (static_cast<float>(found->second.height) /
                      static_cast<float>(found->second.width));
    }
    if (!(draw_h > 0.0f) || !std::isfinite(draw_h))
        return false;

    ImDrawList* draw_list = ImGui::GetForegroundDrawList();
    if (draw_list == nullptr)
        return false;
    draw_list->AddImage(static_cast<ImTextureID>(found->second.gpu.ptr),
                        ImVec2(x, y), ImVec2(x + w, y + draw_h),
                        ImVec2(0.0f, 0.0f), ImVec2(1.0f, 1.0f),
                        ImGui::ColorConvertFloat4ToU32(ImVec4(r, g, b, a)));
    return true;
#endif
}

bool Dx12ImGuiOverlay::draw_image_texture(const std::string& relative_path,
                                          float x, float y, float w, float h,
                                          float r, float g, float b, float a)
{
#if !(defined(VISE_HAS_IMGUI_OVERLAY) && VISE_HAS_IMGUI_OVERLAY)
    (void)relative_path; (void)x; (void)y; (void)w; (void)h;
    (void)r; (void)g; (void)b; (void)a;
    return false;
#else
    if (!srv_heap_ || !device_ || ImGui::GetCurrentContext() == nullptr)
        return false;
    if (!are_finite_floats({x, y, w, h, r, g, b, a}))
        return false;

    std::vector<std::filesystem::path> asset_roots_copy;
    {
        std::lock_guard<std::mutex> lock(config_mutex_);
        asset_roots_copy = asset_roots_;
    }

    std::filesystem::path target;
    if (!resolve_overlay_asset_path(asset_roots_copy, relative_path, target))
        return false;
    return draw_image_resolved(target, x, y, w, h, r, g, b, a);
#endif
}

bool Dx12ImGuiOverlay::draw_image_file(const std::filesystem::path& abs_path,
                                       float x, float y, float w, float h,
                                       float r, float g, float b, float a)
{
#if !(defined(VISE_HAS_IMGUI_OVERLAY) && VISE_HAS_IMGUI_OVERLAY)
    (void)abs_path; (void)x; (void)y; (void)w; (void)h;
    (void)r; (void)g; (void)b; (void)a;
    return false;
#else
    if (abs_path.empty() || !abs_path.is_absolute())
        return false;
    std::error_code ec;
    std::filesystem::path target = std::filesystem::weakly_canonical(abs_path, ec);
    if (ec || target.empty())
        target = abs_path.lexically_normal();
    ec.clear();
    if (!std::filesystem::is_regular_file(target, ec) || ec)
        return false;
    return draw_image_resolved(target, x, y, w, h, r, g, b, a);
#endif
}

uint32_t Dx12ImGuiOverlay::load_font(const std::string& relative_path, float size_px,
                                     float rasterizer_density)
{
#if !(defined(VISE_HAS_IMGUI_OVERLAY) && VISE_HAS_IMGUI_OVERLAY)
    (void)relative_path;
    (void)size_px;
    (void)rasterizer_density;
    return 0u;
#else
    const float rounded = normalize_font_size_px(size_px);
    if (rounded == 0.0f)
        return 0u;
    // >1 rasterises the glyphs at that multiple of size_px without changing
    // layout metrics: crisp text when the draw data is later scaled up.
    float density = rasterizer_density;
    if (!std::isfinite(density) || density < 0.5f)
        density = 1.0f;
    if (density > 4.0f)
        density = 4.0f;

    std::vector<std::filesystem::path> asset_roots_copy;
    {
        std::lock_guard<std::mutex> lock(config_mutex_);
        asset_roots_copy = asset_roots_;
    }
    std::filesystem::path target;
    if (!resolve_overlay_asset_path(asset_roots_copy, relative_path, target) ||
        !has_allowed_extension(target, {".ttf", ".otf"}))
        return 0u;
    std::error_code ec;
    const auto file_size = std::filesystem::file_size(target, ec);
    if (ec || !validate_font_file_size(static_cast<uint64_t>(file_size)))
        return 0u;

    const std::u8string key_u8 = target.u8string();
    const std::string key(reinterpret_cast<const char*>(key_u8.data()), key_u8.size());

    std::lock_guard<std::mutex> lock(font_mutex_);
    for (const FontEntry& entry : fonts_) {
        if (entry.canonical_utf8 == key && std::fabs(entry.size_px - rounded) < 0.01f &&
            std::fabs(entry.rasterizer_density - density) < 0.01f)
            return entry.handle;
    }
    if (fonts_.size() >= max_custom_fonts)
        return 0u;
    FontEntry entry{};
    entry.handle = static_cast<uint32_t>(fonts_.size() + 1u);
    entry.canonical_utf8 = key;
    entry.size_px = rounded;
    entry.rasterizer_density = density;
    fonts_.push_back(std::move(entry));
    fonts_dirty_ = true;
    return fonts_.back().handle;
#endif
}

ImFont* Dx12ImGuiOverlay::custom_font(uint32_t font_id)
{
    return reinterpret_cast<ImFont*>(find_custom_font(font_id));
}

void* Dx12ImGuiOverlay::find_custom_font(uint32_t font_id)
{
    if (font_id == 0u)
        return nullptr;
    std::lock_guard<std::mutex> lock(font_mutex_);
    for (const FontEntry& entry : fonts_) {
        if (entry.handle == font_id)
            return entry.font_ptr;
    }
    return nullptr;
}

void Dx12ImGuiOverlay::request_font_rebuild() noexcept
{
    std::lock_guard<std::mutex> lock(font_mutex_);
    fonts_dirty_ = true;
}

int Dx12ImGuiOverlay::push_font(uint32_t font_id)
{
#if !(defined(VISE_HAS_IMGUI_OVERLAY) && VISE_HAS_IMGUI_OVERLAY)
    (void)font_id;
    return 0;
#else
    if (!imgui_in_frame_ || ImGui::GetCurrentContext() == nullptr)
        return 0;
    ImFont* font = static_cast<ImFont*>(find_custom_font(font_id));
    if (font == nullptr)
        return 0;
    ImGui::PushFont(font);
    ++font_push_depth_;
    return 1;
#endif
}

void Dx12ImGuiOverlay::pop_font()
{
#if defined(VISE_HAS_IMGUI_OVERLAY) && VISE_HAS_IMGUI_OVERLAY
    if (!imgui_in_frame_ || ImGui::GetCurrentContext() == nullptr || font_push_depth_ <= 0)
        return;
    ImGui::PopFont();
    --font_push_depth_;
#endif
}

void Dx12ImGuiOverlay::measure_text(const char* text, uint32_t font_id,
                                    float* out_w, float* out_h)
{
    if (out_w != nullptr)
        *out_w = 0.0f;
    if (out_h != nullptr)
        *out_h = 0.0f;
#if !(defined(VISE_HAS_IMGUI_OVERLAY) && VISE_HAS_IMGUI_OVERLAY)
    (void)text;
    (void)font_id;
#else
    if (!imgui_in_frame_ || text == nullptr || ImGui::GetCurrentContext() == nullptr)
        return;
    ImVec2 size{};
    if (font_id != 0u) {
        ImFont* font = static_cast<ImFont*>(find_custom_font(font_id));
        if (font == nullptr)
            return;
        size = font->CalcTextSizeA(font->FontSize, FLT_MAX, 0.0f, text);
    } else {
        size = ImGui::CalcTextSize(text);
    }
    if (out_w != nullptr)
        *out_w = size.x;
    if (out_h != nullptr)
        *out_h = size.y;
#endif
}

void Dx12ImGuiOverlay::draw_text_ex(float x, float y, const char* text,
                                    float r, float g, float b, float a, uint32_t font_id)
{
#if !(defined(VISE_HAS_IMGUI_OVERLAY) && VISE_HAS_IMGUI_OVERLAY)
    (void)x; (void)y; (void)text; (void)r; (void)g; (void)b; (void)a; (void)font_id;
#else
    if (!imgui_in_frame_ || text == nullptr || ImGui::GetCurrentContext() == nullptr ||
        !are_finite_floats({x, y, r, g, b, a}))
        return;
    ImDrawList* draw_list = ImGui::GetForegroundDrawList();
    if (draw_list == nullptr)
        return;
    const ImU32 color = ImGui::ColorConvertFloat4ToU32(ImVec4(r, g, b, a));
    if (font_id != 0u) {
        ImFont* font = static_cast<ImFont*>(find_custom_font(font_id));
        if (font != nullptr) {
            draw_list->AddText(font, font->FontSize, ImVec2(x, y), color, text);
            return;
        }
    }
    draw_list->AddText(ImVec2(x, y), color, text);
#endif
}

uint32_t Dx12ImGuiOverlay::create_canvas(uint32_t width, uint32_t height)
{
    if (!validate_live_canvas_dimensions(width, height))
        return 0u;
    std::lock_guard<std::mutex> lock(canvas_mutex_);
    const auto live = std::count_if(canvases_.begin(), canvases_.end(),
                                    [](const LiveCanvas& c) {
                                        return !c.compat_layer && !c.static_atlas;
                                    });
    if (static_cast<std::size_t>(live) >= kMaxLiveCanvases)
        return 0u;
    const uint32_t id = next_canvas_id_locked();
    LiveCanvas canvas{};
    canvas.id = id;
    canvas.width = width;
    canvas.height = height;
    canvas.staging.assign(static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4u, 0u);
    canvas.dirty = true;
    canvases_.push_back(std::move(canvas));
    return id;
}

uint32_t Dx12ImGuiOverlay::next_canvas_id_locked() noexcept
{
    for (;;) {
        const uint32_t id = next_canvas_id_++;
        if (id == 0u)
            continue;
        const bool in_use = std::any_of(canvases_.begin(), canvases_.end(),
                                        [id](const LiveCanvas& c) { return c.id == id; });
        if (!in_use)
            return id;
    }
}

bool Dx12ImGuiOverlay::set_compat_layer(const uint8_t* rgba, uint32_t width, uint32_t height,
                                        uint32_t stride_bytes)
{
    if (rgba == nullptr || !validate_compat_layer_dimensions(width, height))
        return false;
    const std::size_t tight_row = static_cast<std::size_t>(width) * 4u;
    const std::size_t stride = stride_bytes == 0u ? tight_row : static_cast<std::size_t>(stride_bytes);
    if (stride < tight_row)
        return false;
    std::lock_guard<std::mutex> producer(compat_layer_mutex_);
    try {
        // Copied outside the canvas lock, which the render thread takes every frame.
        compat_layer_spare_.resize(tight_row * height);
    } catch (...) {
        return false;
    }
    if (stride == tight_row) {
        std::memcpy(compat_layer_spare_.data(), rgba, tight_row * height);
    } else {
        for (uint32_t row = 0u; row < height; ++row) {
            std::memcpy(compat_layer_spare_.data() + static_cast<std::size_t>(row) * tight_row,
                        rgba + static_cast<std::size_t>(row) * stride, tight_row);
        }
    }
    std::lock_guard<std::mutex> lock(canvas_mutex_);
    const uint32_t current = compat_layer_id_.load(std::memory_order_acquire);
    auto it = std::find_if(canvases_.begin(), canvases_.end(),
                           [current](const LiveCanvas& c) { return current != 0u && c.id == current; });
    if (it != canvases_.end() && it->width == width && it->height == height) {
        it->staging.swap(compat_layer_spare_);
        it->dirty = true;
        return true;
    }
    try {
        // Replacing a layer reuses its slot. Only grow the vector on first insertion.
        if (it == canvases_.end()) {
            canvases_.reserve(canvases_.size() + 1u);
            it = canvases_.end();
        } else if (it->gpu_ready) {
            retired_canvases_.reserve(retired_canvases_.size() + 1u);
        }
    } catch (...) {
        return false;
    }
    if (it != canvases_.end())
        retire_canvas_locked(it);
    LiveCanvas canvas{};
    canvas.id = next_canvas_id_locked();
    canvas.width = width;
    canvas.height = height;
    canvas.compat_layer = true;
    canvas.staging.swap(compat_layer_spare_);
    canvas.dirty = true;
    canvases_.push_back(std::move(canvas));
    compat_layer_id_.store(canvases_.back().id, std::memory_order_release);
    return true;
}

bool Dx12ImGuiOverlay::draw_compat_layer(float x, float y, float w, float h)
{
    const uint32_t id = compat_layer_id_.load(std::memory_order_acquire);
    return id != 0u && draw_canvas(id, x, y, w, h, 1.0f, 1.0f, 1.0f, 1.0f);
}

bool Dx12ImGuiOverlay::upload_game_atlas(const uint8_t* rgba, uint32_t width, uint32_t height)
{
    if (rgba == nullptr || !validate_static_atlas_dimensions(width, height))
        return false;
    const std::size_t bytes = static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4u;
    std::lock_guard<std::mutex> lock(canvas_mutex_);
    const auto found = std::find_if(canvases_.begin(), canvases_.end(),
                                    [](const LiveCanvas& c) { return c.static_atlas; });
    const bool have = found != canvases_.end();
    if (have && found->width == width && found->height == height &&
        (found->gpu_ready || !found->staging.empty())) {
        return true;
    }
    std::vector<uint8_t> copy;
    try {
        copy.assign(rgba, rgba + bytes);
        if (!have || (found->gpu_ready && (found->width != width || found->height != height)))
            canvases_.reserve(canvases_.size() + 1u);
    } catch (...) {
        return false;
    }
    // reserve() invalidates iterators, so search again before inserting.
    auto it = std::find_if(canvases_.begin(), canvases_.end(),
                           [](const LiveCanvas& c) { return c.static_atlas; });
    if (it != canvases_.end() && it->gpu_ready && (it->width != width || it->height != height)) {
        retire_canvas_locked(it);
        it = canvases_.end();
    }
    if (it == canvases_.end()) {
        LiveCanvas canvas{};
        canvas.id = next_canvas_id_locked();
        canvas.static_atlas = true;
        canvas.width = width;
        canvas.height = height;
        canvas.staging.swap(copy);
        canvas.dirty = true;
        canvases_.push_back(std::move(canvas));
    } else {
        it->width = width;
        it->height = height;
        it->staging.swap(copy);
        it->dirty = true;
        it->gpu_failed = false;
    }
    game_atlas_stores_.fetch_add(1u, std::memory_order_relaxed);
    return true;
}

bool Dx12ImGuiOverlay::draw_game_atlas(float x, float y, float w, float h,
                                       float u0, float v0, float u1, float v1,
                                       float r, float g, float b, float a)
{
#if !(defined(VISE_HAS_IMGUI_OVERLAY) && VISE_HAS_IMGUI_OVERLAY)
    (void)x; (void)y; (void)w; (void)h;
    (void)u0; (void)v0; (void)u1; (void)v1;
    (void)r; (void)g; (void)b; (void)a;
    return false;
#else
    if (!imgui_in_frame_ || ImGui::GetCurrentContext() == nullptr ||
        !are_finite_floats({x, y, w, h, u0, v0, u1, v1, r, g, b, a}) ||
        w <= 0.0f || h <= 0.0f || u0 == u1 || v0 == v1 ||
        u0 < 0.0f || u0 > 1.0f || u1 < 0.0f || u1 > 1.0f ||
        v0 < 0.0f || v0 > 1.0f || v1 < 0.0f || v1 > 1.0f) {
        return false;
    }
    D3D12_GPU_DESCRIPTOR_HANDLE srv_gpu{};
    {
        std::lock_guard<std::mutex> lock(canvas_mutex_);
        auto it = std::find_if(canvases_.begin(), canvases_.end(),
                               [](const LiveCanvas& c) { return c.static_atlas; });
        if (it == canvases_.end() || !ensure_canvas_gpu_locked(*it))
            return false;
        srv_gpu = it->srv_gpu;
        if (srv_gpu.ptr == 0u)
            return false;
    }
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    if (dl == nullptr)
        return false;
    const ImU32 tint = ImGui::ColorConvertFloat4ToU32(ImVec4(r, g, b, a));
    dl->AddImage(static_cast<ImTextureID>(srv_gpu.ptr),
                 ImVec2(x, y), ImVec2(x + w, y + h),
                 ImVec2(u0, v0), ImVec2(u1, v1), tint);
    return true;
#endif
}

uint32_t Dx12ImGuiOverlay::game_atlas_stores() const noexcept
{
    return game_atlas_stores_.load(std::memory_order_relaxed);
}

bool Dx12ImGuiOverlay::update_canvas(uint32_t canvas_id, const uint8_t* rgba,
                                     std::size_t byte_len, uint32_t stride_bytes)
{
    if (canvas_id == 0u || rgba == nullptr)
        return false;
    std::lock_guard<std::mutex> lock(canvas_mutex_);
    for (LiveCanvas& canvas : canvases_) {
        if (canvas.id != canvas_id)
            continue;
        if (canvas.compat_layer)
            return false;
        uint32_t eff_stride = 0u;
        if (!validate_live_canvas_update(canvas.width, canvas.height, byte_len,
                                         stride_bytes, eff_stride)) {
            return false;
        }
        const std::size_t tight_row = static_cast<std::size_t>(canvas.width) * 4u;
        if (eff_stride == tight_row) {
            std::memcpy(canvas.staging.data(), rgba, tight_row * canvas.height);
        } else {
            for (uint32_t row = 0u; row < canvas.height; ++row) {
                std::memcpy(canvas.staging.data() + static_cast<std::size_t>(row) * tight_row,
                            rgba + static_cast<std::size_t>(row) * eff_stride,
                            tight_row);
            }
        }
        canvas.dirty = true;
        return true;
    }
    return false;
}

bool Dx12ImGuiOverlay::ensure_canvas_gpu_locked(LiveCanvas& canvas) noexcept
{
#if !(defined(VISE_HAS_IMGUI_OVERLAY) && VISE_HAS_IMGUI_OVERLAY)
    (void)canvas;
    return false;
#else
    if (canvas.gpu_ready)
        return true;
    if (canvas.gpu_failed || !device_ || !srv_heap_)
        return false;

    bool has_slot = false;
    for (uint32_t i = 0u; i < srv_heap_capacity; ++i) {
        if (!srv_used_mask_.test(i)) {
            has_slot = true;
            break;
        }
    }
    if (!has_slot)
        return false;

    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = canvas.width;
    desc.Height = canvas.height;
    desc.DepthOrArraySize = 1u;
    desc.MipLevels = 1u;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1u;
    desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;

    D3D12_HEAP_PROPERTIES default_heap{};
    default_heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    default_heap.CreationNodeMask = 1u;
    default_heap.VisibleNodeMask = 1u;

    ComPtr<ID3D12Resource> texture;
    HRESULT hr = device_->CreateCommittedResource(
        &default_heap, D3D12_HEAP_FLAG_NONE, &desc,
        D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&texture));
    if (FAILED(hr) || !texture) {
        canvas.gpu_failed = true;
        return false;
    }

    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
    UINT num_rows = 0u;
    UINT64 row_size = 0u;
    UINT64 total_size = 0u;
    device_->GetCopyableFootprints(&desc, 0u, 1u, 0u, &footprint,
                                   &num_rows, &row_size, &total_size);
    uint32_t copy_bytes = 0u;
    if (num_rows < canvas.height ||
        !validate_image_copy_footprint(canvas.width, canvas.height,
                                       footprint.Footprint.RowPitch, row_size,
                                       total_size, footprint.Offset, copy_bytes,
                                       canvas.compat_layer ? kMaxCompatLayerDim : kMaxOverlayImageDim,
                                       canvas.compat_layer ? kMaxCompatLayerPixels : kMaxOverlayImagePixels)) {
        canvas.gpu_failed = true;
        return false;
    }

    D3D12_RESOURCE_DESC upload_desc{};
    upload_desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    upload_desc.Width = total_size;
    upload_desc.Height = 1u;
    upload_desc.DepthOrArraySize = 1u;
    upload_desc.MipLevels = 1u;
    upload_desc.Format = DXGI_FORMAT_UNKNOWN;
    upload_desc.SampleDesc.Count = 1u;
    upload_desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

    D3D12_HEAP_PROPERTIES upload_heap{};
    upload_heap.Type = D3D12_HEAP_TYPE_UPLOAD;
    upload_heap.CreationNodeMask = 1u;
    upload_heap.VisibleNodeMask = 1u;

    std::array<ComPtr<ID3D12Resource>, max_buffers> uploads{};
    std::array<uint8_t*, max_buffers> mapped{};
    const D3D12_RANGE read_none{0u, 0u};
    for (uint32_t i = 0u; i < max_buffers; ++i) {
        hr = device_->CreateCommittedResource(
            &upload_heap, D3D12_HEAP_FLAG_NONE, &upload_desc,
            D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&uploads[i]));
        if (FAILED(hr) || !uploads[i]) {
            for (uint32_t j = 0u; j < i; ++j) {
                if (mapped[j] != nullptr)
                    uploads[j]->Unmap(0u, nullptr);
            }
            canvas.gpu_failed = true;
            return false;
        }
        void* ptr = nullptr;
        hr = uploads[i]->Map(0u, &read_none, &ptr);
        if (FAILED(hr) || ptr == nullptr) {
            for (uint32_t j = 0u; j < i; ++j) {
                if (mapped[j] != nullptr)
                    uploads[j]->Unmap(0u, nullptr);
            }
            canvas.gpu_failed = true;
            return false;
        }
        mapped[i] = static_cast<uint8_t*>(ptr);
    }

    D3D12_CPU_DESCRIPTOR_HANDLE cpu{};
    D3D12_GPU_DESCRIPTOR_HANDLE gpu{};
    ImGui_ImplDX12_InitInfo info{};
    info.UserData = this;
    alloc_srv_descriptor(&info, &cpu, &gpu);
    if (cpu.ptr == 0u) {
        for (uint32_t i = 0u; i < max_buffers; ++i) {
            if (mapped[i] != nullptr)
                uploads[i]->Unmap(0u, nullptr);
        }
        return false;
    }

    D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
    srv.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srv.Texture2D.MipLevels = 1u;
    device_->CreateShaderResourceView(texture.Get(), &srv, cpu);

    canvas.texture = std::move(texture);
    canvas.upload_buffers = std::move(uploads);
    canvas.upload_mapped = mapped;
    canvas.footprint = footprint;
    canvas.srv_cpu = cpu;
    canvas.srv_gpu = gpu;
    canvas.gpu_ready = true;
    canvas.resource_is_psr = false;
    canvas.dirty = true;
    return true;
#endif
}

bool Dx12ImGuiOverlay::draw_canvas(uint32_t canvas_id, float x, float y, float w, float h,
                                   float r, float g, float b, float a)
{
#if !(defined(VISE_HAS_IMGUI_OVERLAY) && VISE_HAS_IMGUI_OVERLAY)
    (void)canvas_id; (void)x; (void)y; (void)w; (void)h;
    (void)r; (void)g; (void)b; (void)a;
    return false;
#else
    if (!imgui_in_frame_ || canvas_id == 0u || ImGui::GetCurrentContext() == nullptr ||
        !are_finite_floats({x, y, w, h, r, g, b, a}) || w <= 0.0f || h <= 0.0f) {
        return false;
    }
    D3D12_GPU_DESCRIPTOR_HANDLE srv_gpu{};
    {
        std::lock_guard<std::mutex> lock(canvas_mutex_);
        bool found = false;
        for (LiveCanvas& canvas : canvases_) {
            if (canvas.id != canvas_id)
                continue;
            found = ensure_canvas_gpu_locked(canvas);
            if (found)
                srv_gpu = canvas.srv_gpu;
            break;
        }
        if (!found || srv_gpu.ptr == 0u)
            return false;
    }

    ImDrawList* dl = ImGui::GetForegroundDrawList();
    if (dl == nullptr)
        return false;
    const ImU32 tint = ImGui::ColorConvertFloat4ToU32(ImVec4(r, g, b, a));
    dl->AddImage(static_cast<ImTextureID>(srv_gpu.ptr),
                 ImVec2(x, y), ImVec2(x + w, y + h),
                 ImVec2(0.0f, 0.0f), ImVec2(1.0f, 1.0f), tint);
    return true;
#endif
}

void Dx12ImGuiOverlay::destroy_canvas(uint32_t canvas_id)
{
    if (canvas_id == 0u)
        return;
    std::lock_guard<std::mutex> lock(canvas_mutex_);
    for (auto it = canvases_.begin(); it != canvases_.end(); ++it) {
        if (it->id != canvas_id || it->compat_layer || it->static_atlas)
            continue;
        if (it->gpu_ready)
            retired_canvases_.reserve(retired_canvases_.size() + 1u);
        retire_canvas_locked(it);
        return;
    }
}

void Dx12ImGuiOverlay::retire_canvas_locked(std::vector<LiveCanvas>::iterator it)
{
    if (it->gpu_ready) {
        RetiredCanvas retired{};
        retired.width = it->width;
        retired.height = it->height;
        retired.footprint = it->footprint;
        retired.resource_is_psr = it->resource_is_psr;
        if (it->dirty || !it->resource_is_psr) {
            retired.staging = std::move(it->staging);
            retired.needs_flush = true;
        }
        retired.texture = std::move(it->texture);
        retired.upload_buffers = std::move(it->upload_buffers);
        retired.upload_mapped = it->upload_mapped;
        retired.srv_cpu = it->srv_cpu;
        retired.srv_gpu = it->srv_gpu;
        retired.retire_fence = next_fence_value_.load(std::memory_order_acquire) + 1u;
        retired_canvases_.push_back(std::move(retired));
    }
    canvases_.erase(it);
}

bool Dx12ImGuiOverlay::flush_live_canvases(uint32_t frame_slot) noexcept
{
#if !(defined(VISE_HAS_IMGUI_OVERLAY) && VISE_HAS_IMGUI_OVERLAY)
    (void)frame_slot;
    return false;
#else
    if (!command_list_ || frame_slot >= max_buffers)
        return false;

    bool recorded_commands = false;
    const UINT64 completed = fence_ ? fence_->GetCompletedValue() : 0u;
    std::lock_guard<std::mutex> lock(canvas_mutex_);

    if (!retired_canvases_.empty()) {
        // Flush any canvas that was drawn and destroyed in the same frame so its queued
        // draw receives uploaded pixels and transitions COPY_DEST -> PIXEL_SHADER_RESOURCE.
        for (RetiredCanvas& retired : retired_canvases_) {
            if (!retired.needs_flush || !retired.texture ||
                !retired.upload_buffers[frame_slot] ||
                retired.upload_mapped[frame_slot] == nullptr) {
                continue;
            }
            const std::size_t tight_row = static_cast<std::size_t>(retired.width) * 4u;
            const std::size_t dst_pitch =
                static_cast<std::size_t>(retired.footprint.Footprint.RowPitch);
            if (!retired.staging.empty() &&
                retired.staging.size() >= tight_row * static_cast<std::size_t>(retired.height)) {
                if (FAILED(ensure_frame_command_list_open()))
                    return recorded_commands;
                uint8_t* dst_ptr = retired.upload_mapped[frame_slot] +
                                   static_cast<std::size_t>(retired.footprint.Offset);
                for (uint32_t row = 0u; row < retired.height; ++row) {
                    std::memcpy(dst_ptr + static_cast<std::size_t>(row) * dst_pitch,
                                retired.staging.data() + static_cast<std::size_t>(row) * tight_row,
                                tight_row);
                }
                if (retired.resource_is_psr) {
                    D3D12_RESOURCE_BARRIER to_copy{};
                    to_copy.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                    to_copy.Transition.pResource = retired.texture.Get();
                    to_copy.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                    to_copy.Transition.StateBefore = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
                    to_copy.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_DEST;
                    command_list_->ResourceBarrier(1u, &to_copy);
                }
                D3D12_TEXTURE_COPY_LOCATION dst_loc{};
                dst_loc.pResource = retired.texture.Get();
                dst_loc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
                dst_loc.SubresourceIndex = 0u;

                D3D12_TEXTURE_COPY_LOCATION src_loc{};
                src_loc.pResource = retired.upload_buffers[frame_slot].Get();
                src_loc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
                src_loc.PlacedFootprint = retired.footprint;

                command_list_->CopyTextureRegion(&dst_loc, 0u, 0u, 0u, &src_loc, nullptr);
                retired.resource_is_psr = false;
                recorded_commands = true;
            }
            if (!retired.resource_is_psr) {
                if (FAILED(ensure_frame_command_list_open()))
                    return recorded_commands;
                D3D12_RESOURCE_BARRIER to_psr{};
                to_psr.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                to_psr.Transition.pResource = retired.texture.Get();
                to_psr.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                to_psr.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
                to_psr.Transition.StateAfter = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
                command_list_->ResourceBarrier(1u, &to_psr);
                retired.resource_is_psr = true;
                recorded_commands = true;
            }
            retired.staging.clear();
            retired.needs_flush = false;
            retired.retire_fence = next_fence_value_.load(std::memory_order_acquire) + 1u;
        }
    }

    if (!retired_canvases_.empty() &&
        completed != (std::numeric_limits<UINT64>::max)()) {
        ImGui_ImplDX12_InitInfo info{};
        info.UserData = this;
        auto it = retired_canvases_.begin();
        while (it != retired_canvases_.end()) {
            if (completed >= it->retire_fence) {
                for (uint32_t i = 0u; i < max_buffers; ++i) {
                    if (it->upload_buffers[i] && it->upload_mapped[i] != nullptr) {
                        it->upload_buffers[i]->Unmap(0u, nullptr);
                        it->upload_mapped[i] = nullptr;
                    }
                }
                if (it->srv_cpu.ptr != 0u)
                    free_srv_descriptor(&info, it->srv_cpu, it->srv_gpu);
                it = retired_canvases_.erase(it);
            } else {
                ++it;
            }
        }
    }

    for (LiveCanvas& canvas : canvases_) {
        if (!canvas.gpu_ready || !canvas.dirty || !canvas.texture ||
            !canvas.upload_buffers[frame_slot] || canvas.upload_mapped[frame_slot] == nullptr) {
            continue;
        }
        if (FAILED(ensure_frame_command_list_open()))
            return recorded_commands;

        const std::size_t tight_row = static_cast<std::size_t>(canvas.width) * 4u;
        const std::size_t dst_pitch = static_cast<std::size_t>(canvas.footprint.Footprint.RowPitch);
        uint8_t* dst_ptr = canvas.upload_mapped[frame_slot] + static_cast<std::size_t>(canvas.footprint.Offset);
        for (uint32_t row = 0u; row < canvas.height; ++row) {
            std::memcpy(dst_ptr + static_cast<std::size_t>(row) * dst_pitch,
                        canvas.staging.data() + static_cast<std::size_t>(row) * tight_row,
                        tight_row);
        }

        if (canvas.resource_is_psr) {
            D3D12_RESOURCE_BARRIER to_copy{};
            to_copy.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            to_copy.Transition.pResource = canvas.texture.Get();
            to_copy.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
            to_copy.Transition.StateBefore = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
            to_copy.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_DEST;
            command_list_->ResourceBarrier(1u, &to_copy);
        }

        D3D12_TEXTURE_COPY_LOCATION dst_loc{};
        dst_loc.pResource = canvas.texture.Get();
        dst_loc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        dst_loc.SubresourceIndex = 0u;

        D3D12_TEXTURE_COPY_LOCATION src_loc{};
        src_loc.pResource = canvas.upload_buffers[frame_slot].Get();
        src_loc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        src_loc.PlacedFootprint = canvas.footprint;

        command_list_->CopyTextureRegion(&dst_loc, 0u, 0u, 0u, &src_loc, nullptr);

        D3D12_RESOURCE_BARRIER to_psr{};
        to_psr.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        to_psr.Transition.pResource = canvas.texture.Get();
        to_psr.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        to_psr.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
        to_psr.Transition.StateAfter = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        command_list_->ResourceBarrier(1u, &to_psr);

        canvas.resource_is_psr = true;
        canvas.dirty = false;
        recorded_commands = true;
        if (canvas.static_atlas)
            std::vector<uint8_t>().swap(canvas.staging);
    }
    return recorded_commands;
#endif
}

void Dx12ImGuiOverlay::release_canvas_gpu_resources() noexcept
{
    std::lock_guard<std::mutex> lock(canvas_mutex_);
    for (LiveCanvas& canvas : canvases_) {
        for (uint32_t i = 0u; i < max_buffers; ++i) {
            if (canvas.upload_buffers[i] && canvas.upload_mapped[i] != nullptr) {
                canvas.upload_buffers[i]->Unmap(0u, nullptr);
                canvas.upload_mapped[i] = nullptr;
            }
            canvas.upload_buffers[i].Reset();
        }
        canvas.texture.Reset();
        canvas.srv_cpu.ptr = 0u;
        canvas.srv_gpu.ptr = 0u;
        canvas.gpu_ready = false;
        canvas.resource_is_psr = false;
        canvas.gpu_failed = false;
        canvas.dirty = true;
    }
    for (RetiredCanvas& retired : retired_canvases_) {
        for (uint32_t i = 0u; i < max_buffers; ++i) {
            if (retired.upload_buffers[i] && retired.upload_mapped[i] != nullptr) {
                retired.upload_buffers[i]->Unmap(0u, nullptr);
                retired.upload_mapped[i] = nullptr;
            }
            retired.upload_buffers[i].Reset();
        }
        retired.texture.Reset();
    }
    retired_canvases_.clear();
}

void Dx12ImGuiOverlay::get_viewport_size(float* out_w, float* out_h) const noexcept
{
    float w = 0.0f;
    float h = 0.0f;
#if defined(VISE_HAS_IMGUI_OVERLAY) && VISE_HAS_IMGUI_OVERLAY
    if (imgui_in_frame_ && ImGui::GetCurrentContext() != nullptr) {
        const ImGuiIO& io = ImGui::GetIO();
        w = io.DisplaySize.x;
        h = io.DisplaySize.y;
    } else
#endif
    {
        const float dw = display_width_.load(std::memory_order_relaxed);
        const float dh = display_height_.load(std::memory_order_relaxed);
        if (dw > 0.0f && dh > 0.0f) {
            w = dw;
            h = dh;
        } else {
            w = static_cast<float>(width_.load(std::memory_order_relaxed));
            h = static_cast<float>(height_.load(std::memory_order_relaxed));
        }
    }
    if (out_w != nullptr)
        *out_w = w;
    if (out_h != nullptr)
        *out_h = h;
}

void Dx12ImGuiOverlay::push_clip_rect(float x, float y, float w, float h) noexcept
{
#if !(defined(VISE_HAS_IMGUI_OVERLAY) && VISE_HAS_IMGUI_OVERLAY)
    (void)x; (void)y; (void)w; (void)h;
#else
    if (!imgui_in_frame_ || ImGui::GetCurrentContext() == nullptr)
        return;
    if (!are_finite_floats({x, y, w, h}) || w < 0.0f || h < 0.0f || clip_push_depth_ >= 32) {
        try {
            clip_push_stack_.push_back(0u);
        } catch (...) {
        }
        return;
    }
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    if (dl == nullptr) {
        try {
            clip_push_stack_.push_back(0u);
        } catch (...) {
        }
        return;
    }
    try {
        clip_push_stack_.push_back(1u);
    } catch (...) {
        return;
    }
    dl->PushClipRect(ImVec2(x, y), ImVec2(x + w, y + h), true);
    ++clip_push_depth_;
#endif
}

void Dx12ImGuiOverlay::pop_clip_rect() noexcept
{
#if defined(VISE_HAS_IMGUI_OVERLAY) && VISE_HAS_IMGUI_OVERLAY
    if (!imgui_in_frame_ || ImGui::GetCurrentContext() == nullptr)
        return;
    if (clip_push_stack_.empty())
        return;
    const uint8_t accepted = clip_push_stack_.back();
    clip_push_stack_.pop_back();
    if (accepted == 0u || clip_push_depth_ <= 0)
        return;
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    if (dl == nullptr)
        return;
    dl->PopClipRect();
    --clip_push_depth_;
#endif
}

void Dx12ImGuiOverlay::restore_clip_depth(ClipDepth saved) noexcept
{
#if !(defined(VISE_HAS_IMGUI_OVERLAY) && VISE_HAS_IMGUI_OVERLAY)
    (void)saved;
#else
    if (!imgui_in_frame_ || ImGui::GetCurrentContext() == nullptr) {
        clip_push_stack_.clear();
        clip_push_depth_ = 0;
        return;
    }
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    while (clip_push_stack_.size() > saved.stack_depth) {
        const uint8_t accepted = clip_push_stack_.back();
        clip_push_stack_.pop_back();
        if (accepted != 0u && clip_push_depth_ > 0) {
            if (dl != nullptr)
                dl->PopClipRect();
            --clip_push_depth_;
        }
    }
#endif
}

void Dx12ImGuiOverlay::draw_rect_outline(float x, float y, float w, float h,
                                         float r, float g, float b, float a,
                                         float rounding, float thickness) noexcept
{
#if !(defined(VISE_HAS_IMGUI_OVERLAY) && VISE_HAS_IMGUI_OVERLAY)
    (void)x; (void)y; (void)w; (void)h; (void)r; (void)g; (void)b; (void)a;
    (void)rounding; (void)thickness;
#else
    if (!imgui_in_frame_ || ImGui::GetCurrentContext() == nullptr ||
        !are_finite_floats({x, y, w, h, r, g, b, a, rounding, thickness}) ||
        w <= 0.0f || h <= 0.0f) {
        return;
    }
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    if (dl == nullptr)
        return;
    const ImU32 color = ImGui::ColorConvertFloat4ToU32(ImVec4(r, g, b, a));
    dl->AddRect(ImVec2(x, y), ImVec2(x + w, y + h), color,
                rounding < 0.0f ? 0.0f : rounding, 0,
                thickness <= 0.0f ? 1.0f : thickness);
#endif
}

#if defined(VISE_HAS_IMGUI_OVERLAY) && VISE_HAS_IMGUI_OVERLAY
namespace {

void* read_windows_font(const wchar_t* file_name, int& out_len)
{
    out_len = 0;
    wchar_t win_dir[MAX_PATH]{};
    const UINT n = GetWindowsDirectoryW(win_dir, MAX_PATH);
    if (n == 0u || n >= MAX_PATH)
        return nullptr;
    const std::filesystem::path path = std::filesystem::path(win_dir) / L"Fonts" / file_name;
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec) || ec)
        return nullptr;
    std::ifstream file(path, std::ios::binary);
    if (!file)
        return nullptr;
    file.seekg(0, std::ios::end);
    const std::streamoff len = file.tellg();
    file.seekg(0, std::ios::beg);
    if (len <= 0 || static_cast<uint64_t>(len) > kMaxFontFileBytes)
        return nullptr;
    void* owned = IM_ALLOC(static_cast<std::size_t>(len));
    if (owned == nullptr)
        return nullptr;
    file.read(static_cast<char*>(owned), len);
    if (!file) {
        IM_FREE(owned);
        return nullptr;
    }
    out_len = static_cast<int>(len);
    return owned;
}

void add_draw_text_sizes(ImGuiIO& io, void* data, int len, bool atlas_owns_data,
                         std::size_t weight, float ui_scale)
{
    static constexpr ImWchar kDrawTextRanges[] = {
        0x0020, 0x017F, // Basic Latin + Latin Supplement + Latin Extended-A
        0x2000, 0x206F, // General Punctuation
        0,
    };
    for (std::size_t i = 0u; i < std::size(kDrawTextSizesPx); ++i) {
        ImFontConfig sized{};
        sized.FontDataOwnedByAtlas = atlas_owns_data && i == 0u;
        sized.RasterizerDensity = scaled_font_density(1.0f, ui_scale);
        g_draw_text_fonts[weight][i] =
            io.Fonts->AddFontFromMemoryTTF(data, len, kDrawTextSizesPx[i], &sized, kDrawTextRanges);
    }
}

void add_crisp_default_font(ImGuiIO& io, float ui_scale)
{
    static constexpr ImWchar kDefaultRanges[] = {
        0x0020, 0x024F, // Basic Latin + Latin Supplement + Latin Extended-A/B
        0x0400, 0x04FF, // Cyrillic
        0x1E00, 0x1EFF, // Latin Extended Additional (Vietnamese)
        0x2000, 0x206F, // General Punctuation
        0,
    };
    static constexpr const wchar_t* kWeightFiles[kTextWeightCount] = {
        L"segoeui.ttf", L"seguisb.ttf", L"segoeuib.ttf"};
    for (auto& weight : g_draw_text_fonts) {
        for (ImFont*& baked : weight)
            baked = nullptr;
    }
    int len = 0;
    void* regular = read_windows_font(kWeightFiles[0], len);
    if (regular == nullptr) {
        io.Fonts->AddFontDefault();
        return;
    }
    ImFontConfig cfg{};
    cfg.RasterizerDensity = scaled_font_density(2.0f, ui_scale);
    if (io.Fonts->AddFontFromMemoryTTF(regular, len, 16.0f, &cfg, kDefaultRanges) == nullptr) {
        io.Fonts->AddFontDefault();
        return;
    }
    add_draw_text_sizes(io, regular, len, false, 0u, ui_scale);
    const uint32_t wanted = g_text_weights_wanted.load();
    for (std::size_t weight = 1u; weight < kTextWeightCount; ++weight) {
        if ((wanted & (1u << weight)) == 0u)
            continue;
        int weight_len = 0;
        if (void* data = read_windows_font(kWeightFiles[weight], weight_len))
            add_draw_text_sizes(io, data, weight_len, true, weight, ui_scale);
    }
}

} // namespace
#endif

void Dx12ImGuiOverlay::rebuild_custom_fonts()
{
#if defined(VISE_HAS_IMGUI_OVERLAY) && VISE_HAS_IMGUI_OVERLAY
    {
        std::lock_guard<std::mutex> lock(font_mutex_);
        if (!fonts_dirty_ || imgui_ctx_ == nullptr || !imgui_dx12_init_)
            return;
    }

    if (fence_ && fence_->GetCompletedValue() < next_fence_value_.load(std::memory_order_acquire))
        return;
    ImGui::SetCurrentContext(imgui_ctx_);
    // Dear ImGui 1.91.6 calls SrvDescriptorFreeFn on the font SRV inside
    // InvalidateDeviceObjects() but reuses the same handle without reallocating
    // in CreateDeviceObjects(). Keep the slot marked occupied across the rebuild
    // so subsequent textures/canvases never overwrite the font atlas SRV.
    keep_font_srv_slot_ = true;
    ImGui_ImplDX12_InvalidateDeviceObjects();
    keep_font_srv_slot_ = false;

    ImGuiIO& io = ImGui::GetIO();
    io.Fonts->Clear();
    add_crisp_default_font(io, font_ui_scale_);

    {
        std::lock_guard<std::mutex> lock(font_mutex_);
        for (FontEntry& entry : fonts_) {
            entry.font_ptr = nullptr;
            entry.loaded = false;
            std::ifstream file(std::filesystem::path(
                                   std::u8string(reinterpret_cast<const char8_t*>(
                                                     entry.canonical_utf8.data()),
                                                 entry.canonical_utf8.size())),
                               std::ios::binary);
            if (!file) {
                entry.failed = true;
                continue;
            }
            file.seekg(0, std::ios::end);
            const std::streamoff length = file.tellg();
            file.seekg(0, std::ios::beg);
            if (length <= 0 || static_cast<uint64_t>(length) > kMaxFontFileBytes) {
                entry.failed = true;
                continue;
            }
            const int font_bytes = static_cast<int>(length);
            void* owned = IM_ALLOC(static_cast<std::size_t>(font_bytes));
            if (owned == nullptr) {
                entry.failed = true;
                continue;
            }
            file.read(static_cast<char*>(owned), length);
            if (!file ||
                !inspect_sfnt_font_header(std::span<const uint8_t>(
                    static_cast<const uint8_t*>(owned), static_cast<std::size_t>(font_bytes)))) {
                IM_FREE(owned);
                entry.failed = true;
                continue;
            }
            ImFontConfig font_config{};
            font_config.RasterizerDensity = scaled_font_density(entry.rasterizer_density, font_ui_scale_);
            ImFont* font =
                io.Fonts->AddFontFromMemoryTTF(owned, font_bytes, entry.size_px, &font_config);
            if (font == nullptr) {
                entry.failed = true;
                continue;
            }
            entry.font_ptr = font;
            entry.loaded = true;
            entry.failed = false;
        }
        io.Fonts->Build();
        for (FontEntry& entry : fonts_) {
            if (entry.font_ptr != nullptr && !static_cast<ImFont*>(entry.font_ptr)->IsLoaded()) {
                entry.font_ptr = nullptr;
                entry.loaded = false;
                entry.failed = true;
            }
        }
        ImGui_ImplDX12_CreateDeviceObjects();
        fonts_dirty_ = false;
    }
#endif
}

bool Dx12ImGuiOverlay::matches_swap_chain(IDXGISwapChain* swap_chain) const noexcept
{
    if (swap_chain == nullptr)
        return false;
    IDXGISwapChain* bound = nullptr;
    if (swap_chain_ != nullptr)
        bound = swap_chain_.Get();
    else if (target_swap_chain_ != nullptr)
        bound = target_swap_chain_;
    else
        return true;
    if (bound == swap_chain)
        return true;

    ComPtr<IUnknown> bound_unknown;
    ComPtr<IUnknown> incoming_unknown;
    if (FAILED(bound->QueryInterface(IID_PPV_ARGS(&bound_unknown))) ||
        FAILED(swap_chain->QueryInterface(IID_PPV_ARGS(&incoming_unknown))))
        return false;
    return same_swap_chain_identity(bound, swap_chain, bound_unknown.Get(), incoming_unknown.Get());
}

void Dx12ImGuiOverlay::alloc_srv_descriptor(ImGui_ImplDX12_InitInfo* info,
                                            D3D12_CPU_DESCRIPTOR_HANDLE* out_cpu,
                                            D3D12_GPU_DESCRIPTOR_HANDLE* out_gpu)
{
    if (out_cpu != nullptr)
        out_cpu->ptr = 0u;
    if (out_gpu != nullptr)
        out_gpu->ptr = 0u;

#if defined(VISE_HAS_IMGUI_OVERLAY) && VISE_HAS_IMGUI_OVERLAY
    if (info == nullptr || info->UserData == nullptr)
        return;

    auto* self = static_cast<Dx12ImGuiOverlay*>(info->UserData);
    if (!self->srv_heap_)
        return;

    for (uint32_t i = 0u; i < srv_heap_capacity; ++i) {
        if (!self->srv_used_mask_.test(i)) {
            self->srv_used_mask_.set(i);
            if (out_cpu != nullptr) {
                D3D12_CPU_DESCRIPTOR_HANDLE cpu =
                    self->srv_heap_->GetCPUDescriptorHandleForHeapStart();
                cpu.ptr += static_cast<SIZE_T>(i) *
                           static_cast<SIZE_T>(self->srv_descriptor_size_);
                *out_cpu = cpu;
            }
            if (out_gpu != nullptr) {
                D3D12_GPU_DESCRIPTOR_HANDLE gpu =
                    self->srv_heap_->GetGPUDescriptorHandleForHeapStart();
                gpu.ptr += static_cast<UINT64>(i) *
                           static_cast<UINT64>(self->srv_descriptor_size_);
                *out_gpu = gpu;
            }
            return;
        }
    }
#else
    (void)info;
#endif
}

void Dx12ImGuiOverlay::free_srv_descriptor(ImGui_ImplDX12_InitInfo* info,
                                           D3D12_CPU_DESCRIPTOR_HANDLE cpu,
                                           D3D12_GPU_DESCRIPTOR_HANDLE gpu)
{
    (void)gpu;
#if defined(VISE_HAS_IMGUI_OVERLAY) && VISE_HAS_IMGUI_OVERLAY
    if (info == nullptr || info->UserData == nullptr || cpu.ptr == 0u)
        return;

    auto* self = static_cast<Dx12ImGuiOverlay*>(info->UserData);
    if (self->keep_font_srv_slot_)
        return;
    if (!self->srv_heap_ || self->srv_descriptor_size_ == 0u)
        return;

    const SIZE_T base = self->srv_heap_->GetCPUDescriptorHandleForHeapStart().ptr;
    if (cpu.ptr < base)
        return;

    const SIZE_T offset = cpu.ptr - base;
    const SIZE_T index = offset / static_cast<SIZE_T>(self->srv_descriptor_size_);
    if (index < srv_heap_capacity)
        self->srv_used_mask_.reset(index);
#else
    (void)info;
    (void)cpu;
#endif
}

HRESULT Dx12ImGuiOverlay::wait_for_fence_value(UINT64 target_value) noexcept
{
    if (!fence_ || !fence_event_)
        return E_UNEXPECTED;
    if (target_value == 0u)
        return S_OK;

    const UINT64 completed = fence_->GetCompletedValue();
    if (completed == (std::numeric_limits<UINT64>::max)())
        return device_ ? device_->GetDeviceRemovedReason() : DXGI_ERROR_DEVICE_REMOVED;

    if (completed < target_value) {
        const HRESULT hr = fence_->SetEventOnCompletion(target_value, fence_event_);
        if (FAILED(hr))
            return hr;
        const DWORD wait_result = WaitForSingleObject(fence_event_, kOverlayGpuWaitTimeoutMs);
        if (wait_result == WAIT_TIMEOUT) {
            note_overlay_log_once(
                gpu_wait_timeout_noted_,
                "VISE: DX12 overlay GPU fence wait timed out; continuing without stalling Present/ResizeBuffers");
            return DXGI_ERROR_WAS_STILL_DRAWING;
        }
        if (wait_result != WAIT_OBJECT_0)
            return last_win32_hr();
    }

    return S_OK;
}

HRESULT Dx12ImGuiOverlay::wait_for_gpu() noexcept
{
    if (device_) {
        const HRESULT reason = device_->GetDeviceRemovedReason();
        if (is_dxgi_device_lost(reason))
            return reason;
    }
    const UINT64 latest = next_fence_value_.load(std::memory_order_acquire);
    if (!command_queue_ || !fence_ || !fence_event_ || latest == 0u)
        return S_OK;

    // Every submitted overlay command list already signaled `latest` on
    // command_queue_. When the GPU has already reached `latest`, return
    // immediately without injecting a new Signal onto a paused or resizing
    // frame-gen proxy queue.
    const UINT64 completed = fence_->GetCompletedValue();
    if (completed == (std::numeric_limits<UINT64>::max)())
        return device_ ? device_->GetDeviceRemovedReason() : DXGI_ERROR_DEVICE_REMOVED;
    if (completed >= latest)
        return S_OK;

    return wait_for_fence_value(latest);
}

HRESULT Dx12ImGuiOverlay::create_render_targets(uint32_t new_buffer_count) noexcept
{
    if (!swap_chain_ || !device_ || new_buffer_count == 0u || new_buffer_count > max_buffers)
        return E_INVALIDARG;

    if (!rtv_heap_ || new_buffer_count != buffer_count_) {
        rtv_heap_.Reset();
        D3D12_DESCRIPTOR_HEAP_DESC heap_desc{};
        heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
        heap_desc.NumDescriptors = new_buffer_count;
        heap_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
        heap_desc.NodeMask = 0u;
        const HRESULT hr = device_->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&rtv_heap_));
        if (FAILED(hr))
            return hr;
    }

    D3D12_CPU_DESCRIPTOR_HANDLE rtv_handle = rtv_heap_->GetCPUDescriptorHandleForHeapStart();
    for (uint32_t i = 0u; i < new_buffer_count; ++i) {
        buffers_[i].render_target.Reset();
        const HRESULT buf_hr = swap_chain_->GetBuffer(i, IID_PPV_ARGS(&buffers_[i].render_target));
        if (FAILED(buf_hr)) {
            for (auto& slot : buffers_)
                slot.render_target.Reset();
            return buf_hr;
        }

        const D3D12_RESOURCE_DESC res_desc = buffers_[i].render_target->GetDesc();
        const DXGI_FORMAT view_fmt = normalize_rtv_format(res_desc.Format);
        if (view_fmt != res_desc.Format && view_fmt != DXGI_FORMAT_UNKNOWN) {
            D3D12_RENDER_TARGET_VIEW_DESC rtv_desc{};
            rtv_desc.Format = view_fmt;
            rtv_desc.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
            device_->CreateRenderTargetView(buffers_[i].render_target.Get(), &rtv_desc, rtv_handle);
        } else {
            device_->CreateRenderTargetView(buffers_[i].render_target.Get(), nullptr, rtv_handle);
        }
        buffers_[i].rtv_handle = rtv_handle;
        rtv_handle.ptr += static_cast<SIZE_T>(rtv_descriptor_size_);
    }

    for (uint32_t i = new_buffer_count; i < max_buffers; ++i) {
        buffers_[i].render_target.Reset();
        buffers_[i].rtv_handle.ptr = 0u;
    }

    buffer_count_ = new_buffer_count;
    return S_OK;
}

void Dx12ImGuiOverlay::retarget_output_window(HWND hwnd) noexcept
{
    const bool have_current = hwnd_ != nullptr;
    const bool current_is_window = have_current && IsWindow(hwnd_);
    const bool same = have_current && hwnd_ == hwnd;
    if (!should_retarget_output_window(have_current, current_is_window, same))
        return;

    unhook_wndproc();
    if (hwnd != nullptr && IsWindow(hwnd))
        hook_wndproc(hwnd);
}

bool Dx12ImGuiOverlay::accept_backbuffer_extent(uint32_t width, uint32_t height) noexcept
{
    const Dx12ClientSize size = classify_overlay_client_size(
        static_cast<int64_t>(width), static_cast<int64_t>(height));
    if (size.kind == Dx12ClientSizeKind::usable)
        return true;
    if (size.kind == Dx12ClientSizeKind::bogus) {
        note_cycle_once(
            extent_rejected_noted_,
            "VISE: DX12 overlay ignored a bogus swapchain or client extent\n");
    }
    return false;
}

void Dx12ImGuiOverlay::handle_device_lost(HRESULT hr) noexcept
{
    if (classify_dx12_device_loss(hr, device_lost_.load(std::memory_order_acquire), false) !=
        Dx12DeviceLossAction::teardown_once)
        return;

    note_cycle_once(
        device_lost_noted_,
        "VISE: DX12 overlay device removed; tearing down until a new device appears\n");
    lost_device_ = device_;
    device_lost_.store(true, std::memory_order_release);
    shutdown_renderer();
}

void Dx12ImGuiOverlay::hook_wndproc(HWND hwnd) noexcept
{
    if (hwnd == nullptr || !IsWindow(hwnd))
        return;

    SrwExclusiveLock lock(g_wndproc_lock);
    if (wndproc_hooked_.load(std::memory_order_acquire))
        return;

    SetLastError(0u);
    const LONG_PTR prev = SetWindowLongPtrW(
        hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&detour_wndproc));
    if (prev == 0 && GetLastError() != 0u)
        return;

    hwnd_ = hwnd;
    original_wndproc_ = reinterpret_cast<WNDPROC>(prev);
    g_orig_wndproc = original_wndproc_;
    g_wndproc_overlay = this;
    wndproc_hooked_.store(true, std::memory_order_release);
}

void Dx12ImGuiOverlay::unhook_wndproc() noexcept
{
    {
        SrwExclusiveLock lock(g_wndproc_lock);
        if (wndproc_hooked_.load(std::memory_order_acquire)) {
            if (hwnd_ != nullptr && original_wndproc_ != nullptr && IsWindow(hwnd_)) {
                const LONG_PTR current = GetWindowLongPtrW(hwnd_, GWLP_WNDPROC);
                if (current == reinterpret_cast<LONG_PTR>(&detour_wndproc)) {
                    (void)SetWindowLongPtrW(
                        hwnd_, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(original_wndproc_));
                }
            }

            // New calls skip this overlay; g_orig_wndproc stays until the drain
            // so calls already inside still forward to the game's WndProc.
            if (g_wndproc_overlay == this)
                g_wndproc_overlay = nullptr;
            wndproc_hooked_.store(false, std::memory_order_release);
        }
    }

    // Wait out calls still inside the detour, even if WM_NCDESTROY unhooked
    // first. From inside the detour the wait would count this call itself.
    if (g_wndproc_depth == 0u) {
        const ULONGLONG deadline = GetTickCount64() + 500u;
        while (g_wndproc_inflight.load(std::memory_order_acquire) != 0u && GetTickCount64() < deadline)
            Sleep(1);
    }

    SrwExclusiveLock lock(g_wndproc_lock);
    if (wndproc_hooked_.load(std::memory_order_acquire))
        return; // hooked again meanwhile
    if (g_wndproc_overlay == nullptr)
        g_orig_wndproc = nullptr;
    original_wndproc_ = nullptr;
    hwnd_ = nullptr;
}

HRESULT Dx12ImGuiOverlay::initialize_renderer(IDXGISwapChain3* swap_chain,
                                              ID3D12CommandQueue* command_queue) noexcept
{
#if !(defined(VISE_HAS_IMGUI_OVERLAY) && VISE_HAS_IMGUI_OVERLAY)
    (void)swap_chain;
    (void)command_queue;
    return E_NOTIMPL;
#else
    if (swap_chain == nullptr || command_queue == nullptr)
        return E_INVALIDARG;

    ComPtr<ID3D12Device> sc_device;
    HRESULT hr = swap_chain->GetDevice(IID_PPV_ARGS(&sc_device));
    if (FAILED(hr))
        return hr;

    ComPtr<ID3D12Device> queue_device;
    hr = command_queue->GetDevice(IID_PPV_ARGS(&queue_device));
    if (FAILED(hr))
        return hr;

    if (sc_device.Get() != queue_device.Get())
        return E_INVALIDARG;

    DXGI_SWAP_CHAIN_DESC sc_desc{};
    hr = swap_chain->GetDesc(&sc_desc);
    if (FAILED(hr))
        return hr;

    DXGI_SWAP_CHAIN_DESC1 desc1{};
    hr = swap_chain->GetDesc1(&desc1);
    if (FAILED(hr))
        return hr;
    if (!accept_backbuffer_extent(desc1.Width, desc1.Height))
        return E_INVALIDARG;

    const uint32_t resolved_count =
        resolve_swapchain_buffer_count(desc1.BufferCount, 0u, max_buffers);
    if (resolved_count == 0u)
        return E_INVALIDARG;

    swap_chain_ = swap_chain;
    command_queue_ = command_queue;
    device_ = sc_device;
    rtv_descriptor_size_ =
        device_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    srv_descriptor_size_ =
        device_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    srv_used_mask_.reset();

    D3D12_DESCRIPTOR_HEAP_DESC srv_desc{};
    srv_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    srv_desc.NumDescriptors = srv_heap_capacity;
    srv_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    srv_desc.NodeMask = 0u;
    hr = device_->CreateDescriptorHeap(&srv_desc, IID_PPV_ARGS(&srv_heap_));
    if (FAILED(hr)) {
        shutdown_renderer();
        return hr;
    }

    for (uint32_t i = 0u; i < frame_ring_size; ++i) {
        hr = device_->CreateCommandAllocator(
            D3D12_COMMAND_LIST_TYPE_DIRECT,
            IID_PPV_ARGS(&frame_allocators_[i]));
        if (FAILED(hr)) {
            shutdown_renderer();
            return hr;
        }
    }

    hr = create_render_targets(resolved_count);
    if (FAILED(hr)) {
        shutdown_renderer();
        return hr;
    }

    for (uint32_t i = 0u; i < frame_ring_size; ++i) {
        hr = device_->CreateCommandList(
            0u,
            D3D12_COMMAND_LIST_TYPE_DIRECT,
            frame_allocators_[i].Get(),
            nullptr,
            IID_PPV_ARGS(&frame_command_lists_[i]));
        if (FAILED(hr)) {
            shutdown_renderer();
            return hr;
        }
        hr = frame_command_lists_[i]->Close();
        if (FAILED(hr)) {
            shutdown_renderer();
            return hr;
        }
    }
    command_list_ = frame_command_lists_[0];

    hr = device_->CreateFence(0u, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence_));
    if (FAILED(hr)) {
        shutdown_renderer();
        return hr;
    }

    fence_event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (fence_event_ == nullptr) {
        hr = last_win32_hr();
        shutdown_renderer();
        return hr;
    }

    {
        CriticalSectionGuard imgui_guard(imgui_lock_);
        IMGUI_CHECKVERSION();
        imgui_ctx_ = ImGui::CreateContext();
        if (imgui_ctx_ == nullptr) {
            shutdown_renderer();
            return E_OUTOFMEMORY;
        }
        ImGui::SetCurrentContext(imgui_ctx_);

        ImGuiIO& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.LogFilename = nullptr;
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
        // The overlay never needs the OS pointer: it draws its own when a menu is
        // open, and the game owns the cursor otherwise. Without this the backend
        // answers WM_SETCURSOR and the runner's hidden pointer reappears.
        io.ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;
        apply_vise_dark_theme();
        add_crisp_default_font(io, font_ui_scale_);

        if (!ImGui_ImplWin32_Init(sc_desc.OutputWindow)) {
            shutdown_renderer();
            return E_FAIL;
        }
        imgui_win32_init_ = true;

        const DXGI_FORMAT normalized_fmt = normalize_rtv_format(desc1.Format);
        ImGui_ImplDX12_InitInfo init_info{};
        init_info.Device = device_.Get();
        init_info.CommandQueue = command_queue_.Get();
        init_info.NumFramesInFlight = static_cast<int>(frame_ring_size);
        init_info.RTVFormat = normalized_fmt;
        init_info.DSVFormat = DXGI_FORMAT_UNKNOWN;
        init_info.UserData = this;
        init_info.SrvDescriptorHeap = srv_heap_.Get();
        init_info.SrvDescriptorAllocFn = &Dx12ImGuiOverlay::alloc_srv_descriptor;
        init_info.SrvDescriptorFreeFn = &Dx12ImGuiOverlay::free_srv_descriptor;

        if (!ImGui_ImplDX12_Init(&init_info)) {
            shutdown_renderer();
            return E_FAIL;
        }
        imgui_dx12_init_ = true;
    }

    rtv_format_ = normalize_rtv_format(desc1.Format);
    imgui_frames_in_flight_ = frame_ring_size;
    imgui_frame_fences_.fill(0u);
    imgui_render_index_ = 0u;
    next_fence_value_.store(0u, std::memory_order_release);
    buffers_need_recreate_ = false;

    width_.store(desc1.Width, std::memory_order_relaxed);
    height_.store(desc1.Height, std::memory_order_relaxed);
    reported_buffer_count_.store(resolved_count, std::memory_order_relaxed);
    {
        std::lock_guard<std::mutex> slock(screenshot_mutex_);
        screenshot_shutting_down_ = false;
    }
    renderer_ready_.store(true, std::memory_order_release);

    hook_wndproc(sc_desc.OutputWindow);
    return S_OK;
#endif
}

HRESULT Dx12ImGuiOverlay::recreate_render_targets() noexcept
{
#if !(defined(VISE_HAS_IMGUI_OVERLAY) && VISE_HAS_IMGUI_OVERLAY)
    return E_NOTIMPL;
#else
    if (!swap_chain_ || !device_)
        return E_UNEXPECTED;

    DXGI_SWAP_CHAIN_DESC1 desc1{};
    HRESULT hr = swap_chain_->GetDesc1(&desc1);
    if (FAILED(hr))
        return hr;

    const uint32_t resolved_count =
        resolve_swapchain_buffer_count(desc1.BufferCount, buffer_count_, max_buffers);
    if (resolved_count == 0u)
        return E_INVALIDARG;

    hr = create_render_targets(resolved_count);
    if (FAILED(hr))
        return hr;

    const DXGI_FORMAT normalized_fmt = normalize_rtv_format(desc1.Format);
    if (normalized_fmt != rtv_format_) {
        CriticalSectionGuard imgui_guard(imgui_lock_);
        ImGui::SetCurrentContext(imgui_ctx_);
        if (imgui_dx12_init_) {
            ImGui_ImplDX12_Shutdown();
            imgui_dx12_init_ = false;
        }

        ImGui_ImplDX12_InitInfo init_info{};
        init_info.Device = device_.Get();
        init_info.CommandQueue = command_queue_.Get();
        init_info.NumFramesInFlight = static_cast<int>(frame_ring_size);
        init_info.RTVFormat = normalized_fmt;
        init_info.DSVFormat = DXGI_FORMAT_UNKNOWN;
        init_info.UserData = this;
        init_info.SrvDescriptorHeap = srv_heap_.Get();
        init_info.SrvDescriptorAllocFn = &Dx12ImGuiOverlay::alloc_srv_descriptor;
        init_info.SrvDescriptorFreeFn = &Dx12ImGuiOverlay::free_srv_descriptor;

        if (!ImGui_ImplDX12_Init(&init_info))
            return E_FAIL;

        imgui_dx12_init_ = true;
        rtv_format_ = normalized_fmt;
        imgui_frames_in_flight_ = frame_ring_size;
        imgui_render_index_ = 0u;
    }

    imgui_frame_fences_.fill(0u);
    width_.store(desc1.Width, std::memory_order_relaxed);
    height_.store(desc1.Height, std::memory_order_relaxed);
    reported_buffer_count_.store(resolved_count, std::memory_order_relaxed);
    buffers_need_recreate_ = false;
    return S_OK;
#endif
}

void Dx12ImGuiOverlay::draw_overlay_ui() noexcept
{
#if defined(VISE_HAS_IMGUI_OVERLAY) && VISE_HAS_IMGUI_OVERLAY
    Dx12OverlayStatus status_snapshot{};
    StatusProvider provider;
    RenderCallback c_callback = nullptr;
    void* c_callback_user = nullptr;
    RenderFn cpp_render_fn;
    RenderFn hud_render_fn;
    vise::offline::Core* core = nullptr;
    vise::offline::Core::UiTabObserver core_observer = nullptr;
    void* core_observer_ctx = nullptr;

    {
        std::lock_guard<std::mutex> lock(config_mutex_);
        status_snapshot = status_;
        provider = status_provider_;
        c_callback = render_callback_;
        c_callback_user = render_callback_user_;
        cpp_render_fn = render_fn_;
        hud_render_fn = hud_fn_;
        core = core_;
        core_observer = core_observer_;
        core_observer_ctx = core_observer_ctx_;
    }

    g_bridge_style_color_depth = 0;

    if (hud_render_fn) {
        try {
            hud_render_fn();
        } catch (...) {
        }
        while (font_push_depth_ > 0) {
            ImGui::PopFont();
            --font_push_depth_;
        }
        if (g_bridge_style_color_depth > 0) {
            ImGui::PopStyleColor(g_bridge_style_color_depth);
            g_bridge_style_color_depth = 0;
        }
    }

    if (!visible_.load(std::memory_order_acquire))
        return;

    if (!use_default_window_.load(std::memory_order_relaxed)) {
        if (c_callback != nullptr) {
            try {
                c_callback(c_callback_user);
            } catch (...) {
            }
        }
        if (cpp_render_fn) {
            try {
                cpp_render_fn();
            } catch (...) {
            }
        }
        while (font_push_depth_ > 0) {
            ImGui::PopFont();
            --font_push_depth_;
        }
        if (g_bridge_style_color_depth > 0) {
            ImGui::PopStyleColor(g_bridge_style_color_depth);
            g_bridge_style_color_depth = 0;
        }
        return;
    }

    if (provider) {
        try {
            status_snapshot = provider();
        } catch (...) {
        }
    }

    ImGui::SetNextWindowPos(ImVec2(24.0f, 24.0f), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(560.0f, 340.0f), ImGuiCond_FirstUseEver);

    const bool insert_enabled = (primary_toggle_vk_.load(std::memory_order_relaxed) != 0u);
    const bool f2_enabled = (secondary_toggle_vk_.load(std::memory_order_relaxed) != 0u);
    const char* toggle_text =
        (insert_enabled && f2_enabled) ? "INSERT / F2"
        : insert_enabled               ? "INSERT"
        : f2_enabled                   ? "F2"
                                       : "Off";
    bool open = true;
    const ImGuiWindowFlags window_flags = ImGuiWindowFlags_NoCollapse;
    const bool show_status = status_visible_.load(std::memory_order_acquire);
    if (show_status && ImGui::Begin("VISE Overlay", &open, window_flags)) {
        // Status bar summary.
        ImGui::TextColored(
            ImVec4(0.45f, 0.74f, 1.00f, 1.00f),
            "VISE %s",
            status_snapshot.vise_version.empty() ? "0.1.0" : status_snapshot.vise_version.c_str());
        ImGui::SameLine();
        ImGui::TextDisabled("|");
        ImGui::SameLine();
        ImGui::Text("Build: %s",
                    status_snapshot.matched_build.empty() ? "unmatched"
                                                          : status_snapshot.matched_build.c_str());
        ImGui::SameLine();
        ImGui::TextDisabled("|");
        ImGui::SameLine();
        ImGui::Text("Ticks: %llu", static_cast<unsigned long long>(status_snapshot.tick_count));
        ImGui::SameLine();
        ImGui::TextDisabled("|");
        ImGui::SameLine();
        ImGui::Text("Plugins: %u", status_snapshot.active_plugins);
        ImGui::SameLine();
        ImGui::TextDisabled("|");
        ImGui::SameLine();
        ImGui::Text("Natives: %u", status_snapshot.verified_natives);

        ImGui::TextDisabled(
            "Backbuffer: %ux%u (%u buffers) | Overlay Frames: %llu | Toggle: %s",
            width_.load(std::memory_order_relaxed),
            height_.load(std::memory_order_relaxed),
            reported_buffer_count_.load(std::memory_order_relaxed),
            static_cast<unsigned long long>(frames_rendered_.load(std::memory_order_relaxed)),
            toggle_text);

        if (ui_scale_ > 1.001f) {
            const ImGuiIO& io = ImGui::GetIO();
            ImGui::TextDisabled("UI: %ux%u layout, scaled x%.2f onto the backbuffer",
                                static_cast<unsigned>(io.DisplaySize.x),
                                static_cast<unsigned>(io.DisplaySize.y),
                                static_cast<double>(ui_scale_));
        }

        ImGui::Separator();

        if (core != nullptr) {
            if (ImGui::CollapsingHeader("Registered UI Tabs", ImGuiTreeNodeFlags_DefaultOpen)) {
                CoreTabRenderState tab_state{core_observer, core_observer_ctx, 0u};
                (void)core->dispatch_ui(&observe_core_tab_for_imgui, &tab_state);
                if (tab_state.tab_count == 0u)
                    ImGui::TextDisabled("No registered plugin UI tabs.");
            }
        }

    }
    if (show_status) {
        ImGui::End();
    }

    // Plugin UI is independent of the status window.
    if (c_callback != nullptr) {
        try {
            c_callback(c_callback_user);
        } catch (...) {
        }
    }
    if (cpp_render_fn) {
        try {
            cpp_render_fn();
        } catch (...) {
        }
    }
    while (font_push_depth_ > 0) {
        ImGui::PopFont();
        --font_push_depth_;
    }
    if (g_bridge_style_color_depth > 0) {
        ImGui::PopStyleColor(g_bridge_style_color_depth);
        g_bridge_style_color_depth = 0;
    }

    if (show_status && !open)
        status_visible_.store(false, std::memory_order_release);
#endif
}

namespace {

#if defined(VISE_HAS_IMGUI_OVERLAY) && VISE_HAS_IMGUI_OVERLAY
// Kept in lockstep with overlay_hdr.cpp (sRGB, Rec.709 to Rec.2020, ST.2084).
constexpr char kHdrCompositeHlsl[] = R"hlsl(
cbuffer Params : register(b0) {
    float paper_white;
    uint mode;
    float pad0;
    float pad1;
};
Texture2D ui_tex : register(t0);
Texture2D dst_tex : register(t1);

struct VsOut {
    float4 pos : SV_Position;
};

VsOut vs_main(uint id : SV_VertexID) {
    float2 uv = float2((id << 1) & 2, id & 2);
    VsOut o;
    o.pos = float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
    return o;
}

float3 srgb_to_linear(float3 c) {
    c = max(c, 0.0);
    float3 lo = c / 12.92;
    float3 hi = pow((c + 0.055) / 1.055, 2.4);
    return lerp(lo, hi, step(0.04045, c));
}

float3 rec709_to_rec2020(float3 c) {
    return float3(
        dot(c, float3(0.6274039149, 0.3292830384, 0.0433130468)),
        dot(c, float3(0.0690972894, 0.9195403951, 0.0113623155)),
        dot(c, float3(0.0163914389, 0.0880133078, 0.8955952534)));
}

float pq_oetf(float L) {
    L = max(L, 0.0);
    float Lm = pow(L, 0.1593017578125);
    return pow((0.8359375 + 18.8515625 * Lm) / (1.0 + 18.6875 * Lm), 78.84375);
}

float pq_eotf(float N) {
    N = saturate(N);
    float Np = pow(N, 1.0 / 78.84375);
    float num = max(Np - 0.8359375, 0.0);
    float den = 18.8515625 - 18.6875 * Np;
    return pow(num / max(den, 1.0e-6), 1.0 / 0.1593017578125);
}

float4 ps_main(VsOut i) : SV_Target {
    int2 pix = int2(i.pos.xy);
    float4 ui = ui_tex.Load(int3(pix, 0));
    float4 dst = dst_tex.Load(int3(pix, 0));
    float a = saturate(ui.a);
    float3 straight = (a > 1.0e-4) ? max(ui.rgb / a, 0.0) : float3(0.0, 0.0, 0.0);
    float3 lin709 = srgb_to_linear(straight);
    if (mode == 0u) {
        float scale = paper_white / 80.0;
        float3 src = lin709 * scale;
        float3 outc = src * a + dst.rgb * (1.0 - a);
        return float4(outc, dst.a);
    }
    float scale = paper_white / 10000.0;
    float3 src = rec709_to_rec2020(lin709) * scale;
    float3 dst_lin = float3(pq_eotf(dst.r), pq_eotf(dst.g), pq_eotf(dst.b));
    float3 out_lin = src * a + dst_lin * (1.0 - a);
    return float4(pq_oetf(out_lin.r), pq_oetf(out_lin.g), pq_oetf(out_lin.b), dst.a);
}
)hlsl";
#endif

} // namespace

void Dx12ImGuiOverlay::note_swapchain_color_space(int32_t color_space) noexcept
{
    swapchain_color_space_.store(color_space, std::memory_order_relaxed);
}

int32_t Dx12ImGuiOverlay::query_output_color_space() noexcept
{
    if (output_color_space_valid_)
        return output_color_space_;
    if (!swap_chain_)
        return kOverlayColorSpaceUnknown;

    Microsoft::WRL::ComPtr<IDXGIOutput> output;
    if (FAILED(swap_chain_->GetContainingOutput(&output)) || output == nullptr)
        return kOverlayColorSpaceUnknown;

    Microsoft::WRL::ComPtr<IDXGIOutput6> output6;
    if (FAILED(output.As(&output6)) || output6 == nullptr)
        return kOverlayColorSpaceUnknown;

    DXGI_OUTPUT_DESC1 desc{};
    if (FAILED(output6->GetDesc1(&desc)))
        return kOverlayColorSpaceUnknown;

    output_color_space_ = static_cast<int32_t>(desc.ColorSpace);
    output_color_space_valid_ = true;
    return output_color_space_;
}

void Dx12ImGuiOverlay::read_hdr_env() noexcept
{
    if (hdr_env_read_)
        return;
    hdr_env_read_ = true;

    char flag[64]{};
    char nits[64]{};
    const DWORD flag_len = GetEnvironmentVariableA("VISE_OVERLAY_HDR", flag, static_cast<DWORD>(sizeof(flag)));
    const DWORD nits_len = GetEnvironmentVariableA("VISE_OVERLAY_HDR_NITS", nits, static_cast<DWORD>(sizeof(nits)));
    const char* flag_text = (flag_len > 0u && flag_len < sizeof(flag)) ? flag : nullptr;
    const char* nits_text = (nits_len > 0u && nits_len < sizeof(nits)) ? nits : nullptr;
    const OverlayHdrSettings settings = overlay_hdr_settings_from_env(flag_text, nits_text);
    hdr_env_off_ = !settings.enabled;
    hdr_paper_nits_ = settings.paper_white_nits;
}

void Dx12ImGuiOverlay::log_hdr_state(uint32_t format, int hdr_mode) noexcept
{
    const int32_t swap_cs = swapchain_color_space_.load(std::memory_order_relaxed);
    const int32_t output_cs = output_color_space_valid_ ? output_color_space_
                                                        : kOverlayColorSpaceUnknown;
    if (hdr_log_state_valid_ &&
        hdr_log_format_ == format &&
        hdr_log_mode_ == hdr_mode &&
        hdr_log_swap_cs_ == swap_cs &&
        hdr_log_output_cs_ == output_cs &&
        hdr_log_paper_nits_ == hdr_paper_nits_) {
        return;
    }

    try {
        char format_label[64]{};
        overlay_dxgi_format_label(format, format_label, sizeof(format_label));
        const char* mode_name =
            overlay_hdr_mode_name(static_cast<OverlayHdrMode>(hdr_mode));
        char line[320]{};
        const int wrote = std::snprintf(
            line,
            sizeof(line),
            "[info] DX12 overlay swapchain format=%s (%u) hdr=%s paper_white_nits=%.1f "
            "swapchain_colorspace=%d output_colorspace=%d",
            format_label,
            format,
            mode_name,
            static_cast<double>(hdr_paper_nits_),
            static_cast<int>(swap_cs),
            static_cast<int>(output_cs));
        if (wrote <= 0)
            return;
        hdr_log_state_valid_ = true;
        hdr_log_format_ = format;
        hdr_log_mode_ = hdr_mode;
        hdr_log_swap_cs_ = swap_cs;
        hdr_log_output_cs_ = output_cs;
        hdr_log_paper_nits_ = hdr_paper_nits_;
        append_vise_log_line(std::string_view(line, static_cast<std::size_t>(wrote)));
        OutputDebugStringA(line);
        OutputDebugStringA("\n");
    } catch (...) {
    }
}

void Dx12ImGuiOverlay::release_hdr_resources() noexcept
{
    hdr_ui_target_.Reset();
    hdr_dst_copy_.Reset();
    hdr_rtv_heap_.Reset();
    hdr_srv_heap_.Reset();
    hdr_pso_.Reset();
    hdr_root_.Reset();
    hdr_ui_rtv_.ptr = 0u;
    hdr_ui_srv_.ptr = 0u;
    hdr_dst_srv_.ptr = 0u;
    hdr_target_width_ = 0u;
    hdr_target_height_ = 0u;
    hdr_dst_format_ = DXGI_FORMAT_UNKNOWN;
    hdr_pso_format_ = DXGI_FORMAT_UNKNOWN;
}

HRESULT Dx12ImGuiOverlay::bind_imgui_dx12(DXGI_FORMAT rtv_format) noexcept
{
#if !(defined(VISE_HAS_IMGUI_OVERLAY) && VISE_HAS_IMGUI_OVERLAY)
    (void)rtv_format;
    return E_NOTIMPL;
#else
    if (imgui_dx12_init_) {
        ImGui_ImplDX12_Shutdown();
        imgui_dx12_init_ = false;
    }

    ImGui_ImplDX12_InitInfo init_info{};
    init_info.Device = device_.Get();
    init_info.CommandQueue = command_queue_.Get();
    init_info.NumFramesInFlight = static_cast<int>(frame_ring_size);
    init_info.RTVFormat = rtv_format;
    init_info.DSVFormat = DXGI_FORMAT_UNKNOWN;
    init_info.UserData = this;
    init_info.SrvDescriptorHeap = srv_heap_.Get();
    init_info.SrvDescriptorAllocFn = &Dx12ImGuiOverlay::alloc_srv_descriptor;
    init_info.SrvDescriptorFreeFn = &Dx12ImGuiOverlay::free_srv_descriptor;
    if (!ImGui_ImplDX12_Init(&init_info))
        return E_FAIL;

    imgui_dx12_init_ = true;
    imgui_rtv_format_ = rtv_format;
    return S_OK;
#endif
}

HRESULT Dx12ImGuiOverlay::ensure_hdr_pipeline(DXGI_FORMAT rtv_format) noexcept
{
#if !(defined(VISE_HAS_IMGUI_OVERLAY) && VISE_HAS_IMGUI_OVERLAY)
    (void)rtv_format;
    return E_NOTIMPL;
#else
    if (hdr_pipeline_failed_)
        return E_FAIL;
    if (hdr_root_ && hdr_pso_ && hdr_pso_format_ == rtv_format)
        return S_OK;
    if (!device_)
        return E_UNEXPECTED;

    hdr_pso_.Reset();

    if (!hdr_root_) {
        D3D12_DESCRIPTOR_RANGE ranges[2]{};
        ranges[0].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        ranges[0].NumDescriptors = 1u;
        ranges[0].BaseShaderRegister = 0u;
        ranges[0].RegisterSpace = 0u;
        ranges[0].OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;
        ranges[1] = ranges[0];
        ranges[1].BaseShaderRegister = 1u;

        D3D12_ROOT_PARAMETER params[3]{};
        params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        params[0].Constants.ShaderRegister = 0u;
        params[0].Constants.RegisterSpace = 0u;
        params[0].Constants.Num32BitValues = 4u;
        params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[1].DescriptorTable.NumDescriptorRanges = 1u;
        params[1].DescriptorTable.pDescriptorRanges = &ranges[0];
        params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[2].DescriptorTable.NumDescriptorRanges = 1u;
        params[2].DescriptorTable.pDescriptorRanges = &ranges[1];
        params[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

        D3D12_ROOT_SIGNATURE_DESC root_desc{};
        root_desc.NumParameters = 3u;
        root_desc.pParameters = params;
        root_desc.Flags = D3D12_ROOT_SIGNATURE_FLAG_NONE;

        Microsoft::WRL::ComPtr<ID3DBlob> serialized;
        Microsoft::WRL::ComPtr<ID3DBlob> error;
        HRESULT hr = D3D12SerializeRootSignature(
            &root_desc, D3D_ROOT_SIGNATURE_VERSION_1, &serialized, &error);
        if (FAILED(hr)) {
            hdr_pipeline_failed_ = true;
            return hr;
        }
        hr = device_->CreateRootSignature(
            0u, serialized->GetBufferPointer(), serialized->GetBufferSize(),
            IID_PPV_ARGS(&hdr_root_));
        if (FAILED(hr)) {
            hdr_pipeline_failed_ = true;
            return hr;
        }
    }

    Microsoft::WRL::ComPtr<ID3DBlob> vs;
    Microsoft::WRL::ComPtr<ID3DBlob> ps;
    Microsoft::WRL::ComPtr<ID3DBlob> error;
    const UINT compile_flags = D3DCOMPILE_OPTIMIZATION_LEVEL3 | D3DCOMPILE_WARNINGS_ARE_ERRORS;
    HRESULT hr = D3DCompile(
        kHdrCompositeHlsl, sizeof(kHdrCompositeHlsl) - 1u, "vise_overlay_hdr.hlsl",
        nullptr, nullptr, "vs_main", "vs_5_0", compile_flags, 0u, &vs, &error);
    if (FAILED(hr)) {
        hdr_pipeline_failed_ = true;
        return hr;
    }
    hr = D3DCompile(
        kHdrCompositeHlsl, sizeof(kHdrCompositeHlsl) - 1u, "vise_overlay_hdr.hlsl",
        nullptr, nullptr, "ps_main", "ps_5_0", compile_flags, 0u, &ps, &error);
    if (FAILED(hr)) {
        hdr_pipeline_failed_ = true;
        return hr;
    }

    D3D12_GRAPHICS_PIPELINE_STATE_DESC pso_desc{};
    pso_desc.pRootSignature = hdr_root_.Get();
    pso_desc.VS.pShaderBytecode = vs->GetBufferPointer();
    pso_desc.VS.BytecodeLength = vs->GetBufferSize();
    pso_desc.PS.pShaderBytecode = ps->GetBufferPointer();
    pso_desc.PS.BytecodeLength = ps->GetBufferSize();
    pso_desc.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    pso_desc.SampleMask = UINT_MAX;
    pso_desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    pso_desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    pso_desc.RasterizerState.DepthClipEnable = TRUE;
    pso_desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    pso_desc.NumRenderTargets = 1u;
    pso_desc.RTVFormats[0] = rtv_format;
    pso_desc.SampleDesc.Count = 1u;
    hr = device_->CreateGraphicsPipelineState(&pso_desc, IID_PPV_ARGS(&hdr_pso_));
    if (FAILED(hr)) {
        hdr_pipeline_failed_ = true;
        return hr;
    }
    hdr_pso_format_ = rtv_format;
    return S_OK;
#endif
}

HRESULT Dx12ImGuiOverlay::ensure_hdr_targets(uint32_t width,
                                             uint32_t height,
                                             DXGI_FORMAT dst_format) noexcept
{
    if (!device_ || width == 0u || height == 0u)
        return E_INVALIDARG;
    if (hdr_ui_target_ && hdr_dst_copy_ && hdr_srv_heap_ && hdr_rtv_heap_ &&
        hdr_target_width_ == width && hdr_target_height_ == height &&
        hdr_dst_format_ == dst_format) {
        return S_OK;
    }

    hdr_ui_target_.Reset();
    hdr_dst_copy_.Reset();
    hdr_target_width_ = 0u;
    hdr_target_height_ = 0u;
    hdr_dst_format_ = DXGI_FORMAT_UNKNOWN;

    if (!hdr_rtv_heap_) {
        D3D12_DESCRIPTOR_HEAP_DESC heap{};
        heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
        heap.NumDescriptors = 1u;
        const HRESULT hr = device_->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&hdr_rtv_heap_));
        if (FAILED(hr))
            return hr;
        hdr_ui_rtv_ = hdr_rtv_heap_->GetCPUDescriptorHandleForHeapStart();
    }
    if (!hdr_srv_heap_) {
        D3D12_DESCRIPTOR_HEAP_DESC heap{};
        heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        heap.NumDescriptors = 2u;
        heap.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        const HRESULT hr = device_->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&hdr_srv_heap_));
        if (FAILED(hr))
            return hr;
        const UINT increment =
            device_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        hdr_ui_srv_ = hdr_srv_heap_->GetGPUDescriptorHandleForHeapStart();
        hdr_dst_srv_ = hdr_ui_srv_;
        hdr_dst_srv_.ptr += increment;
    }

    D3D12_HEAP_PROPERTIES heap_props{};
    heap_props.Type = D3D12_HEAP_TYPE_DEFAULT;

    D3D12_RESOURCE_DESC ui_desc{};
    ui_desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    ui_desc.Width = width;
    ui_desc.Height = height;
    ui_desc.DepthOrArraySize = 1u;
    ui_desc.MipLevels = 1u;
    ui_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    ui_desc.SampleDesc.Count = 1u;
    ui_desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    D3D12_CLEAR_VALUE clear{};
    clear.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    HRESULT hr = device_->CreateCommittedResource(
        &heap_props, D3D12_HEAP_FLAG_NONE, &ui_desc, D3D12_RESOURCE_STATE_RENDER_TARGET,
        &clear, IID_PPV_ARGS(&hdr_ui_target_));
    if (FAILED(hr))
        return hr;

    D3D12_RESOURCE_DESC copy_desc = ui_desc;
    copy_desc.Format = dst_format;
    copy_desc.Flags = D3D12_RESOURCE_FLAG_NONE;
    hr = device_->CreateCommittedResource(
        &heap_props, D3D12_HEAP_FLAG_NONE, &copy_desc, D3D12_RESOURCE_STATE_COPY_DEST,
        nullptr, IID_PPV_ARGS(&hdr_dst_copy_));
    if (FAILED(hr))
        return hr;

    D3D12_RENDER_TARGET_VIEW_DESC rtv{};
    rtv.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    rtv.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
    device_->CreateRenderTargetView(hdr_ui_target_.Get(), &rtv, hdr_ui_rtv_);

    const UINT srv_increment =
        device_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    D3D12_CPU_DESCRIPTOR_HANDLE ui_cpu = hdr_srv_heap_->GetCPUDescriptorHandleForHeapStart();
    D3D12_CPU_DESCRIPTOR_HANDLE dst_cpu = ui_cpu;
    dst_cpu.ptr += srv_increment;

    D3D12_SHADER_RESOURCE_VIEW_DESC ui_srv{};
    ui_srv.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    ui_srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    ui_srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    ui_srv.Texture2D.MipLevels = 1u;
    device_->CreateShaderResourceView(hdr_ui_target_.Get(), &ui_srv, ui_cpu);

    D3D12_SHADER_RESOURCE_VIEW_DESC dst_srv = ui_srv;
    dst_srv.Format = normalize_rtv_format(dst_format);
    device_->CreateShaderResourceView(hdr_dst_copy_.Get(), &dst_srv, dst_cpu);

    hdr_target_width_ = width;
    hdr_target_height_ = height;
    hdr_dst_format_ = dst_format;
    return S_OK;
}

bool Dx12ImGuiOverlay::should_render_frame() const noexcept
{
    if (visible_.load(std::memory_order_acquire))
        return true;
    if (!has_hud_fn_.load(std::memory_order_acquire))
        return false;
    const HudActiveFn pred = hud_active_fn_.load(std::memory_order_acquire);
    if (pred == nullptr)
        return true;
    void* const user = hud_active_user_.load(std::memory_order_acquire);
    return pred(user);
}

HRESULT Dx12ImGuiOverlay::ensure_frame_command_list_open() noexcept
{
    if (command_list_open_)
        return S_OK;
    if (active_frame_allocator_ == nullptr || !command_list_)
        return E_UNEXPECTED;
    HRESULT hr = active_frame_allocator_->Reset();
    if (FAILED(hr))
        return hr;
    hr = command_list_->Reset(active_frame_allocator_, nullptr);
    if (FAILED(hr))
        return hr;
    command_list_open_ = true;
    return S_OK;
}

HRESULT Dx12ImGuiOverlay::render_imgui_frame() noexcept
{
#if !(defined(VISE_HAS_IMGUI_OVERLAY) && VISE_HAS_IMGUI_OVERLAY)
    return E_NOTIMPL;
#else
    if (!renderer_ready_.load(std::memory_order_acquire) || buffers_need_recreate_)
        return E_UNEXPECTED;

    if (device_) {
        const HRESULT reason = device_->GetDeviceRemovedReason();
        if (is_dxgi_device_lost(reason))
            return reason;
    }

    if (hwnd_ == nullptr || !IsWindow(hwnd_))
        return S_FALSE;

    RECT client{};
    if (!GetClientRect(hwnd_, &client))
        return S_FALSE;
    const Dx12ClientSize client_size = classify_overlay_client_size(
        static_cast<int64_t>(client.right) - static_cast<int64_t>(client.left),
        static_cast<int64_t>(client.bottom) - static_cast<int64_t>(client.top));
    if (client_size.kind != Dx12ClientSizeKind::usable) {
        if (client_size.kind == Dx12ClientSizeKind::bogus) {
            note_cycle_once(
                extent_rejected_noted_,
                "VISE: DX12 overlay ignored a bogus swapchain or client extent\n");
        }
        return S_FALSE;
    }

    // Self-heal if a wrapper or HDR add-on (e.g. ReShade 6.8+ / RenoDX) resized
    // or altered the swapchain format/backbuffers without passing through our
    // hooked ResizeBuffers slot. A minimized chain reports 0x0; leave the
    // released targets until the extent is usable again.
    DXGI_SWAP_CHAIN_DESC1 live_desc{};
    if (SUCCEEDED(swap_chain_->GetDesc1(&live_desc))) {
        if (!accept_backbuffer_extent(live_desc.Width, live_desc.Height))
            return S_FALSE;
        const uint32_t live_count =
            resolve_swapchain_buffer_count(live_desc.BufferCount, buffer_count_, max_buffers);
        const DXGI_FORMAT live_fmt = normalize_rtv_format(live_desc.Format);
        if (live_count == 0u)
            return E_INVALIDARG;
        if (live_desc.Width != width_.load(std::memory_order_relaxed) ||
            live_desc.Height != height_.load(std::memory_order_relaxed) ||
            live_count != buffer_count_ ||
            live_fmt != rtv_format_) {
            if (fence_ && fence_->GetCompletedValue() < next_fence_value_.load(std::memory_order_acquire))
                return S_FALSE;
            const HRESULT re_hr = recreate_render_targets();
            if (FAILED(re_hr))
                return re_hr;
        }
    }

    const UINT back_buffer_index = swap_chain_->GetCurrentBackBufferIndex();
    if (back_buffer_index >= buffer_count_)
        return E_UNEXPECTED;

    {
        ComPtr<ID3D12Resource> live_rt;
        if (SUCCEEDED(swap_chain_->GetBuffer(back_buffer_index, IID_PPV_ARGS(&live_rt))) &&
            live_rt.Get() != buffers_[back_buffer_index].render_target.Get()) {
            if (fence_ && fence_->GetCompletedValue() < next_fence_value_.load(std::memory_order_acquire))
                return S_FALSE;
            const HRESULT re_hr = recreate_render_targets();
            if (FAILED(re_hr))
                return re_hr;
            if (back_buffer_index >= buffer_count_)
                return E_UNEXPECTED;
        }
    }

    FrameSlot& slot = buffers_[back_buffer_index];
    if (!slot.render_target)
        return E_UNEXPECTED;

    const uint32_t imgui_slot =
        (imgui_frames_in_flight_ > 0u)
            ? static_cast<uint32_t>(imgui_render_index_ % imgui_frames_in_flight_)
            : 0u;
    ID3D12CommandAllocator* allocator = frame_allocators_[imgui_slot].Get();
    ID3D12GraphicsCommandList* slot_cmd = frame_command_lists_[imgui_slot].Get();
    if (allocator == nullptr || slot_cmd == nullptr)
        return E_UNEXPECTED;

    // Never make Present wait for work queued behind a game's loading fence.
    // Decoupled 8-slot allocator/command-list/ImGui ring prevents frame-drop
    // flickering when frame generation (e.g. AMD FSR FG / MFG) queues deeper
    // than swapchain BufferCount.
    const auto completed = fence_->GetCompletedValue();
    if (completed == (std::numeric_limits<UINT64>::max)())
        return DXGI_ERROR_DEVICE_REMOVED;
    if (!overlay_command_list_is_reusable(completed, imgui_frame_fences_[imgui_slot])) {
        note_overlay_log_once(
            list_busy_noted_,
            "VISE: skipped an overlay draw because the previous command list is still "
            "on the GPU (Present/Present1 or a frame-gen present overlapped)");
        return S_FALSE;
    }

    ID3D12Resource* back_buffer = slot.render_target.Get();

    read_hdr_env();
    if (!output_color_space_valid_)
        (void)query_output_color_space();
    const DXGI_FORMAT back_desc_format = back_buffer->GetDesc().Format;
    const OverlayHdrMode hdr_mode = classify_overlay_hdr(
        static_cast<uint32_t>(back_desc_format),
        swapchain_color_space_.load(std::memory_order_relaxed),
        output_color_space_valid_ ? output_color_space_ : kOverlayColorSpaceUnknown,
        hdr_env_off_);
    log_hdr_state(static_cast<uint32_t>(back_desc_format), static_cast<int>(hdr_mode));
    const bool hdr = hdr_mode != OverlayHdrMode::sdr;
    const DXGI_FORMAT imgui_format =
        hdr ? DXGI_FORMAT_R8G8B8A8_UNORM : rtv_format_;

    // Backend rebinding (RTV format change) tears down shared ImGui DX12
    // resources, and custom font rebuilds require all prior overlay draws to
    // have drained before recreating the font atlas. Skip submitting new work
    // until the latest submitted fence completes so both transitions are safe
    // and cannot be starved by back-to-back per-slot submissions.
    bool fonts_pending = false;
    {
        std::lock_guard<std::mutex> lock(font_mutex_);
        fonts_pending = fonts_dirty_;
    }
    const bool requires_gpu_drain = (imgui_format != imgui_rtv_format_) || fonts_pending;
    const UINT64 latest_submitted = next_fence_value_.load(std::memory_order_acquire);
    const UINT64 required_fence = overlay_required_fence_for_frame(
        imgui_frame_fences_[imgui_slot],
        latest_submitted,
        requires_gpu_drain);
    if (!overlay_command_list_is_reusable(completed, required_fence))
        return S_FALSE;

    for (auto& item : images_) {
        if (item.second.upload && completed >= item.second.upload_fence)
            item.second.upload.Reset();
    }

    // Defer allocator->Reset() and command_list_->Reset() until an upload,
    // canvas flush, or ImGui draw list actually emits GPU commands so idle
    // frames avoid unnecessary command-list resets and closes.
    command_list_ = frame_command_lists_[imgui_slot];
    active_frame_allocator_ = allocator;
    command_list_open_ = false;
    struct FrameCommandListGuard {
        Dx12ImGuiOverlay* self;
        ~FrameCommandListGuard() noexcept
        {
            if (self->command_list_open_ && self->command_list_)
                (void)self->command_list_->Close();
            self->command_list_open_ = false;
            self->active_frame_allocator_ = nullptr;
        }
    } frame_cmd_guard{this};

    bool has_gpu_work = false;
    {
        CriticalSectionGuard imgui_guard(imgui_lock_);
        ImGui::SetCurrentContext(imgui_ctx_);
        if (imgui_format != imgui_rtv_format_) {
            const HRESULT fmt_hr = bind_imgui_dx12(imgui_format);
            if (FAILED(fmt_hr))
                return fmt_hr;
        }
        rebuild_custom_fonts();

        ImGui_ImplDX12_NewFrame();
        ImGui_ImplWin32_NewFrame();

        ImGuiIO& io = ImGui::GetIO();
        // The status window needs the pointer to be usable when enabled; plugin
        // menus that do not use the mouse leave cursor_visible_ off. When
        // use_default_window_ is false, no status window is drawn, so never
        // force a stuck software cursor just because status_visible_ defaults true.
        const bool showing_status =
            use_default_window_.load(std::memory_order_relaxed) &&
            status_visible_.load(std::memory_order_acquire);
        io.MouseDrawCursor = visible_.load(std::memory_order_acquire) &&
                             (showing_status ||
                              cursor_visible_.load(std::memory_order_acquire));
        const uint32_t target_w = width_.load(std::memory_order_relaxed);
        const uint32_t target_h = height_.load(std::memory_order_relaxed);

        // ImGui_ImplWin32_NewFrame leaves io.DisplaySize at the window's client
        // size and feeds the mouse in that space. When the swap chain is larger
        // (larp runs the title at 3840x2160 and presents it to a 1080p window),
        // keep that smaller design space for layout and input, then scale the
        // draw data up onto the real surface below. Overriding DisplaySize with
        // the surface here instead put every window, the HUD and the cursor in
        // the top-left quarter.
        // Keep the font rasterization scale independent of the framebuffer
        // transform. A stretched client window must map both axes exactly.
        const Dx12OverlayScaleTransform scale_xform =
            compute_overlay_scale_transform(target_w, target_h,
                                            io.DisplaySize.x, io.DisplaySize.y);
        const float ui_scale_x = scale_xform.scale_x;
        const float ui_scale_y = scale_xform.scale_y;
        const float ui_scale = scale_xform.font_scale;
        ui_scale_ = ui_scale;
        g_text_pixel_scale = ui_scale;
        if (std::fabs(ui_scale - font_ui_scale_) > 0.01f) {
            std::lock_guard<std::mutex> lock(font_mutex_);
            font_ui_scale_ = ui_scale;
            fonts_dirty_ = true;
        }
        if (io.DisplaySize.x > 0.0f && io.DisplaySize.y > 0.0f) {
            display_width_.store(io.DisplaySize.x, std::memory_order_relaxed);
            display_height_.store(io.DisplaySize.y, std::memory_order_relaxed);
        }

        ImGui::NewFrame();
        imgui_in_frame_ = true;
        frame_recorded_upload_ = false;
        font_push_depth_ = 0;
        clip_push_depth_ = 0;
        clip_push_stack_.clear();
        draw_overlay_ui();
        if (ImDrawList* dl = ImGui::GetForegroundDrawList()) {
            while (clip_push_depth_ > 0) {
                dl->PopClipRect();
                --clip_push_depth_;
            }
        } else {
            clip_push_depth_ = 0;
        }
        clip_push_stack_.clear();
        while (font_push_depth_ > 0) {
            ImGui::PopFont();
            --font_push_depth_;
        }
        ImGui::Render();
        imgui_in_frame_ = false;

        const bool canvases_flushed = flush_live_canvases(imgui_slot);

        ImDrawData* draw_data = ImGui::GetDrawData();
        if (draw_data != nullptr && scale_xform.scale_draw_data) {
            for (int list = 0; list < draw_data->CmdListsCount; ++list) {
                ImDrawList* cmd_list = draw_data->CmdLists[list];
                for (ImDrawVert& v : cmd_list->VtxBuffer) {
                    v.pos.x *= ui_scale_x;
                    v.pos.y *= ui_scale_y;
                }
                for (ImDrawCmd& cmd : cmd_list->CmdBuffer) {
                    cmd.ClipRect.x *= ui_scale_x;
                    cmd.ClipRect.y *= ui_scale_y;
                    cmd.ClipRect.z *= ui_scale_x;
                    cmd.ClipRect.w *= ui_scale_y;
                }
            }
            draw_data->DisplaySize =
                ImVec2(static_cast<float>(target_w), static_cast<float>(target_h));
            draw_data->DisplayPos = ImVec2(0.0f, 0.0f);
            draw_data->FramebufferScale = ImVec2(1.0f, 1.0f);
        }

        const bool has_draw_work = draw_data != nullptr && draw_data->TotalVtxCount > 0;
        const bool draw_hdr = hdr && has_draw_work;
        if (draw_hdr) {
            const HRESULT pipe_hr = ensure_hdr_pipeline(rtv_format_);
            const HRESULT target_hr = SUCCEEDED(pipe_hr)
                ? ensure_hdr_targets(target_w, target_h, back_desc_format)
                : pipe_hr;
            if (FAILED(target_hr))
                return target_hr;
            const HRESULT open_hr = ensure_frame_command_list_open();
            if (FAILED(open_hr))
                return open_hr;

            D3D12_RESOURCE_BARRIER to_copy{};
            to_copy.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            to_copy.Transition.pResource = back_buffer;
            to_copy.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
            to_copy.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
            to_copy.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
            command_list_->ResourceBarrier(1u, &to_copy);
            command_list_->CopyResource(hdr_dst_copy_.Get(), back_buffer);

            D3D12_RESOURCE_BARRIER after_copy[2]{};
            after_copy[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            after_copy[0].Transition.pResource = back_buffer;
            after_copy[0].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
            after_copy[0].Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_SOURCE;
            after_copy[0].Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
            after_copy[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            after_copy[1].Transition.pResource = hdr_dst_copy_.Get();
            after_copy[1].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
            after_copy[1].Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
            after_copy[1].Transition.StateAfter = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
            command_list_->ResourceBarrier(2u, after_copy);

            const float clear_color[4] = {0.0f, 0.0f, 0.0f, 0.0f};
            command_list_->OMSetRenderTargets(1u, &hdr_ui_rtv_, FALSE, nullptr);
            command_list_->ClearRenderTargetView(hdr_ui_rtv_, clear_color, 0u, nullptr);
            ID3D12DescriptorHeap* imgui_heaps[] = {srv_heap_.Get()};
            command_list_->SetDescriptorHeaps(1u, imgui_heaps);
            ImGui_ImplDX12_RenderDrawData(draw_data, command_list_.Get());

            D3D12_RESOURCE_BARRIER ui_to_srv{};
            ui_to_srv.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            ui_to_srv.Transition.pResource = hdr_ui_target_.Get();
            ui_to_srv.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
            ui_to_srv.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
            ui_to_srv.Transition.StateAfter = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
            command_list_->ResourceBarrier(1u, &ui_to_srv);

            command_list_->OMSetRenderTargets(1u, &slot.rtv_handle, FALSE, nullptr);
            D3D12_VIEWPORT viewport{};
            viewport.Width = static_cast<float>(target_w);
            viewport.Height = static_cast<float>(target_h);
            viewport.MaxDepth = 1.0f;
            D3D12_RECT scissor{0, 0, static_cast<LONG>(target_w), static_cast<LONG>(target_h)};
            command_list_->RSSetViewports(1u, &viewport);
            command_list_->RSSetScissorRects(1u, &scissor);
            ID3D12DescriptorHeap* hdr_heaps[] = {hdr_srv_heap_.Get()};
            command_list_->SetDescriptorHeaps(1u, hdr_heaps);
            command_list_->SetGraphicsRootSignature(hdr_root_.Get());
            command_list_->SetPipelineState(hdr_pso_.Get());
            struct HdrPush {
                float paper_white;
                uint32_t mode;
                float pad0;
                float pad1;
            } push{hdr_paper_nits_, hdr_mode == OverlayHdrMode::pq ? 1u : 0u, 0.0f, 0.0f};
            command_list_->SetGraphicsRoot32BitConstants(0u, 4u, &push, 0u);
            command_list_->SetGraphicsRootDescriptorTable(1u, hdr_ui_srv_);
            command_list_->SetGraphicsRootDescriptorTable(2u, hdr_dst_srv_);
            command_list_->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            command_list_->DrawInstanced(3u, 1u, 0u, 0u);

            D3D12_RESOURCE_BARRIER restore[3]{};
            restore[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            restore[0].Transition.pResource = hdr_ui_target_.Get();
            restore[0].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
            restore[0].Transition.StateBefore = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
            restore[0].Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
            restore[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            restore[1].Transition.pResource = hdr_dst_copy_.Get();
            restore[1].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
            restore[1].Transition.StateBefore = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
            restore[1].Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_DEST;
            restore[2].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            restore[2].Transition.pResource = back_buffer;
            restore[2].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
            restore[2].Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
            restore[2].Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;
            command_list_->ResourceBarrier(3u, restore);
        } else if (!hdr && has_draw_work) {
            const HRESULT open_hr = ensure_frame_command_list_open();
            if (FAILED(open_hr))
                return open_hr;
            D3D12_RESOURCE_BARRIER to_rt{};
            to_rt.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            to_rt.Transition.pResource = back_buffer;
            to_rt.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
            to_rt.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
            to_rt.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
            command_list_->ResourceBarrier(1u, &to_rt);
            command_list_->OMSetRenderTargets(1u, &slot.rtv_handle, FALSE, nullptr);
            ID3D12DescriptorHeap* heaps[] = {srv_heap_.Get()};
            command_list_->SetDescriptorHeaps(1u, heaps);
            ImGui_ImplDX12_RenderDrawData(draw_data, command_list_.Get());

            D3D12_RESOURCE_BARRIER to_present{};
            to_present.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            to_present.Transition.pResource = back_buffer;
            to_present.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
            to_present.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
            to_present.Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;
            command_list_->ResourceBarrier(1u, &to_present);
        }

        has_gpu_work = has_draw_work || canvases_flushed || frame_recorded_upload_;
    }

    // Leave the swapchain backbuffer, allocator, command list, and queue
    // completely untouched on idle HUD frames with no draws or GPU uploads.
    if (!has_gpu_work || !command_list_open_)
        return S_OK;

    HRESULT hr = command_list_->Close();
    command_list_open_ = false;
    active_frame_allocator_ = nullptr;
    if (FAILED(hr))
        return hr;

    ID3D12CommandList* lists[] = {command_list_.Get()};
    command_queue_->ExecuteCommandLists(1u, lists);

    const UINT64 signal_value = next_fence_value_.fetch_add(1u, std::memory_order_acq_rel) + 1u;
    hr = command_queue_->Signal(fence_.Get(), signal_value);
    if (FAILED(hr))
        return hr;

    imgui_frame_fences_[imgui_slot] = signal_value;
    ++imgui_render_index_;
    frames_rendered_.fetch_add(1u, std::memory_order_relaxed);
    return S_OK;
#endif
}

void Dx12ImGuiOverlay::shutdown_renderer() noexcept
{
    ScopedInternalGuard internal_guard(g_in_overlay_internal);

    renderer_ready_.store(false, std::memory_order_release);
    abort_pending_screenshot("DX12 overlay renderer shutting down");

    if (command_queue_ && fence_ && fence_event_)
        (void)wait_for_gpu();

#if defined(VISE_HAS_IMGUI_OVERLAY) && VISE_HAS_IMGUI_OVERLAY
    {
        CriticalSectionGuard imgui_guard(imgui_lock_);
        if (imgui_ctx_ != nullptr) {
            ImGui::SetCurrentContext(imgui_ctx_);
            imgui_in_frame_ = false;
            font_push_depth_ = 0;
            {
                std::lock_guard<std::mutex> lock(font_mutex_);
                for (FontEntry& entry : fonts_) {
                    entry.font_ptr = nullptr;
                    entry.loaded = false;
                }
                if (!fonts_.empty())
                    fonts_dirty_ = true;
            }
            if (imgui_dx12_init_) {
                ImGui_ImplDX12_Shutdown();
                imgui_dx12_init_ = false;
            }
            if (imgui_win32_init_) {
                ImGui_ImplWin32_Shutdown();
                imgui_win32_init_ = false;
            }
            ImGui::DestroyContext(imgui_ctx_);
            imgui_ctx_ = nullptr;
        }
    }
#endif

    if (fence_event_ != nullptr) {
        CloseHandle(fence_event_);
        fence_event_ = nullptr;
    }

    fence_.Reset();
    command_list_.Reset();
    for (auto& list : frame_command_lists_)
        list.Reset();

    for (auto& slot : buffers_) {
        slot.render_target.Reset();
        slot.rtv_handle.ptr = 0u;
    }
    for (auto& allocator : frame_allocators_)
        allocator.Reset();

    imgui_frame_fences_.fill(0u);
    keep_font_srv_slot_ = false;
    release_screenshot_gpu_resources();
    release_canvas_gpu_resources();
    images_.clear();
    rtv_heap_.Reset();
    srv_heap_.Reset();
    device_.Reset();
    command_queue_.Reset();
    swap_chain_.Reset();

    next_fence_value_.store(0u, std::memory_order_release);
    rtv_descriptor_size_ = 0u;
    srv_descriptor_size_ = 0u;
    srv_used_mask_.reset();
    rtv_format_ = DXGI_FORMAT_UNKNOWN;
    buffer_count_ = 0u;
    imgui_frames_in_flight_ = 0u;
    imgui_render_index_ = 0u;
    buffers_need_recreate_ = false;
    last_bound_present_ms_ = 0u;
    rebind_candidate_ = nullptr;
    rebind_candidate_hits_ = 0u;
    cross_thread_queue_wait_presents_ = 0u;
}

void Dx12ImGuiOverlay::on_execute_command_lists(ID3D12CommandQueue* queue) noexcept
{
    if (queue_latched_.load(std::memory_order_acquire) || queue == nullptr)
        return;

    if (target_command_queue_ != nullptr && target_command_queue_ != queue)
        return;

    const D3D12_COMMAND_QUEUE_DESC desc = queue->GetDesc();
    const OverlayQueueSighting sighting = classify_overlay_queue_sighting(
        static_cast<int>(desc.Type), false);
    if (sighting == OverlayQueueSighting::ignore)
        return;

    g_tls_direct_queue = queue;

    const bool authoritative = present_queue_authoritative_;
    const OverlayQueueUpdate update = classify_overlay_queue_update(
        sighting, authoritative, observed_queue_.Get() == queue);
    if (update == OverlayQueueUpdate::remember_provisional)
        observed_queue_ = queue;
}

void Dx12ImGuiOverlay::note_resize_present_queue(IUnknown* const* present_queue) noexcept
{
    if (present_queue == nullptr || present_queue[0] == nullptr)
        return;

    ComPtr<ID3D12CommandQueue> queue;
    if (FAILED(present_queue[0]->QueryInterface(IID_PPV_ARGS(&queue))) || !queue)
        return;

    const OverlayQueueSighting sighting = classify_overlay_queue_sighting(
        static_cast<int>(queue->GetDesc().Type), true);
    const bool same = observed_queue_.Get() == queue.Get();
    const OverlayQueueUpdate update = classify_overlay_queue_update(
        sighting, present_queue_authoritative_, same);
    if (update != OverlayQueueUpdate::adopt_authoritative)
        return;

    present_queue_authoritative_ = true;
    observed_queue_ = queue;
    g_tls_direct_queue = queue.Get();
    queue_latched_.store(true, std::memory_order_release);
    g_execute_lists_latched.store(true, std::memory_order_release);
    if (renderer_ready_.load(std::memory_order_acquire) && command_queue_.Get() != queue.Get())
        queue_rebind_pending_.store(true, std::memory_order_release);

    note_overlay_log_once(
        queue_adopt_noted_,
        "VISE: adopted the swapchain present queue from ResizeBuffers1 "
        "(ignored a provisional direct queue)");
}

void Dx12ImGuiOverlay::on_present(IDXGISwapChain* swap_chain) noexcept
{
    ScopedInternalGuard internal_guard(g_in_overlay_internal);
    present_calls_.fetch_add(1u, std::memory_order_relaxed);

    const ULONGLONG now_ms = GetTickCount64();
    if (fps_window_start_ms_ == 0u) {
        fps_window_start_ms_ = now_ms;
        fps_window_frames_ = 0u;
    } else {
        ++fps_window_frames_;
        const ULONGLONG elapsed_ms = now_ms - fps_window_start_ms_;
        if (elapsed_ms >= 500u) {
            const double fps =
                (static_cast<double>(fps_window_frames_) * 1000.0) / static_cast<double>(elapsed_ms);
            const uint32_t clamped =
                static_cast<uint32_t>(std::clamp(fps * 100.0, 0.0, 1000000.0));
            fps_x100_.store(clamped, std::memory_order_relaxed);
            fps_window_start_ms_ = now_ms;
            fps_window_frames_ = 0u;
        }
    }

    if (!matches_swap_chain(swap_chain)) {
        // In auto-hook mode, runners or wrappers (e.g. VODKA + ReShade 6.8+) can
        // recreate the swapchain for the same output window after boot, whereas
        // frame-generation interposers (DLSS-G / FSR3 FG) present both an outer
        // proxy swapchain and an inner real swapchain targeting the same HWND on
        // different threads. Only tear down and rebind once the currently bound
        // swapchain has gone quiet (or its HWND is gone), never mid-ping-pong.
        if (target_swap_chain_ == nullptr && renderer_ready_.load(std::memory_order_acquire) &&
            hwnd_ != nullptr && swap_chain != nullptr) {
            DXGI_SWAP_CHAIN_DESC sc_desc{};
            if (SUCCEEDED(swap_chain->GetDesc(&sc_desc)) && sc_desc.OutputWindow == hwnd_) {
                if (rebind_candidate_ == swap_chain) {
                    if (rebind_candidate_hits_ < (std::numeric_limits<uint32_t>::max)())
                        ++rebind_candidate_hits_;
                } else {
                    rebind_candidate_ = swap_chain;
                    rebind_candidate_hits_ = 1u;
                }
                const bool bound_hwnd_valid = (IsWindow(hwnd_) != FALSE);
                const uint64_t quiet_ms =
                    (last_bound_present_ms_ != 0u && now_ms >= last_bound_present_ms_)
                        ? static_cast<uint64_t>(now_ms - last_bound_present_ms_)
                        : 0u;
                if (classify_swapchain_rebind(bound_hwnd_valid, quiet_ms, rebind_candidate_hits_) ==
                    SwapChainRebindAction::ignore) {
                    note_overlay_log_once(
                        dual_swapchain_noted_,
                        "VISE: ignored a concurrent secondary swapchain on the game window "
                        "(frame generation / proxy interposer)");
                    return;
                }
                rebind_candidate_ = nullptr;
                rebind_candidate_hits_ = 0u;
                unhook_wndproc();
                shutdown_renderer();
            } else {
                return;
            }
        } else {
            return;
        }
    } else if (renderer_ready_.load(std::memory_order_acquire)) {
        last_bound_present_ms_ = now_ms;
        rebind_candidate_ = nullptr;
        rebind_candidate_hits_ = 0u;
    }

    if (swap_chain != nullptr && renderer_ready_.load(std::memory_order_acquire)) {
        DXGI_SWAP_CHAIN_DESC sc_desc{};
        if (SUCCEEDED(swap_chain->GetDesc(&sc_desc)))
            retarget_output_window(sc_desc.OutputWindow);
        else if (hwnd_ != nullptr && !IsWindow(hwnd_))
            retarget_output_window(nullptr);
    }

    if (device_lost_.load(std::memory_order_acquire)) {
        ComPtr<ID3D12Device> now;
        const bool same = swap_chain == nullptr ||
                          FAILED(swap_chain->GetDevice(IID_PPV_ARGS(&now))) ||
                          now.Get() == lost_device_.Get();
        if (classify_dx12_device_loss(S_OK, true, same) != Dx12DeviceLossAction::allow_reinit)
            return;
        lost_device_.Reset();
        device_lost_.store(false, std::memory_order_release);
        device_lost_noted_.store(false, std::memory_order_release);
    }

    if (!queue_latched_.load(std::memory_order_acquire) && !present_queue_authoritative_) {
        ID3D12CommandQueue* prefer = g_tls_direct_queue;
        if (prefer != nullptr && observed_queue_.Get() != prefer)
            observed_queue_ = prefer;
        if (prefer != nullptr && renderer_ready_.load(std::memory_order_acquire) &&
            command_queue_.Get() != prefer)
            queue_rebind_pending_.store(true, std::memory_order_release);
    }

    if (queue_rebind_pending_.load(std::memory_order_acquire) &&
        renderer_ready_.load(std::memory_order_acquire)) {
        note_overlay_log_once(
            queue_adopt_noted_,
            "VISE: overlay command queue did not match the swapchain present queue; "
            "recreating the renderer so backbuffer barriers stay on the present queue");
        shutdown_renderer();
        queue_rebind_pending_.store(false, std::memory_order_release);
    }

    if (!renderer_ready_.load(std::memory_order_acquire)) {
        const OverlayInitQueueChoice queue_choice = choose_overlay_init_queue(
            present_queue_authoritative_ && observed_queue_ != nullptr,
            g_tls_direct_queue != nullptr,
            observed_queue_ != nullptr,
            cross_thread_queue_wait_presents_);
        if (queue_choice == OverlayInitQueueChoice::wait) {
            if (observed_queue_ != nullptr &&
                cross_thread_queue_wait_presents_ < (std::numeric_limits<uint32_t>::max)()) {
                ++cross_thread_queue_wait_presents_;
            }
            return;
        }

        ID3D12CommandQueue* queue =
            (queue_choice == OverlayInitQueueChoice::use_same_thread)
                ? g_tls_direct_queue
                : observed_queue_.Get();
        if (queue == nullptr)
            return;
        if (observed_queue_.Get() != queue)
            observed_queue_ = queue;

        ComPtr<IDXGISwapChain3> sc3;
        const HRESULT qi_hr = swap_chain->QueryInterface(IID_PPV_ARGS(&sc3));
        if (FAILED(qi_hr)) {
            last_hr_.store(qi_hr, std::memory_order_relaxed);
            return;
        }

        const HRESULT init_hr = initialize_renderer(sc3.Get(), queue);
        last_hr_.store(init_hr, std::memory_order_relaxed);
        if (is_dxgi_device_lost(init_hr))
            handle_device_lost(init_hr);
        if (FAILED(init_hr)) {
            if (!present_queue_authoritative_) {
                if (observed_queue_.Get() == queue)
                    observed_queue_.Reset();
                if (g_tls_direct_queue == queue)
                    g_tls_direct_queue = nullptr;
            }
            return;
        }
        cross_thread_queue_wait_presents_ = 0u;
        last_bound_present_ms_ = now_ms;
        rebind_candidate_ = nullptr;
        rebind_candidate_hits_ = 0u;
        if (!present_queue_authoritative_ && g_tls_direct_queue == command_queue_.Get()) {
            queue_latched_.store(true, std::memory_order_release);
            g_execute_lists_latched.store(true, std::memory_order_release);
        } else if (present_queue_authoritative_) {
            queue_latched_.store(true, std::memory_order_release);
            g_execute_lists_latched.store(true, std::memory_order_release);
        }
    }

    if (device_) {
        const HRESULT reason = device_->GetDeviceRemovedReason();
        if (is_dxgi_device_lost(reason)) {
            last_hr_.store(reason, std::memory_order_relaxed);
            handle_device_lost(reason);
            return;
        }
    }

    if (buffers_need_recreate_) {
        if (fence_ && fence_->GetCompletedValue() == (std::numeric_limits<UINT64>::max)()) {
            last_hr_.store(DXGI_ERROR_DEVICE_REMOVED, std::memory_order_relaxed);
            handle_device_lost(DXGI_ERROR_DEVICE_REMOVED);
            return;
        }
        if (fence_ && fence_->GetCompletedValue() < next_fence_value_.load(std::memory_order_acquire))
            return;
        DXGI_SWAP_CHAIN_DESC1 pending{};
        if (swap_chain_ && SUCCEEDED(swap_chain_->GetDesc1(&pending)) &&
            !accept_backbuffer_extent(pending.Width, pending.Height))
            return;
        const HRESULT recreate_hr = recreate_render_targets();
        last_hr_.store(recreate_hr, std::memory_order_relaxed);
        if (is_dxgi_device_lost(recreate_hr))
            handle_device_lost(recreate_hr);
        if (FAILED(recreate_hr))
            return;
    }

    if (buffers_need_recreate_)
        return;

    if (command_queue_ && observed_queue_ && command_queue_.Get() != observed_queue_.Get()) {
        note_overlay_log_once(
            queue_adopt_noted_,
            "VISE: skipped overlay draw; command queue is not the swapchain present queue");
    } else if (should_render_frame()) {
        const HRESULT render_hr = render_imgui_frame();
        last_hr_.store(render_hr, std::memory_order_relaxed);
        if (is_dxgi_device_lost(render_hr))
            handle_device_lost(render_hr);
    }

    if (screenshot_pending_.load(std::memory_order_acquire) &&
        renderer_ready_.load(std::memory_order_acquire) &&
        !buffers_need_recreate_) {
        process_pending_screenshot();
    }
}

void Dx12ImGuiOverlay::on_before_resize() noexcept
{
    ScopedInternalGuard internal_guard(g_in_overlay_internal);
    if (!renderer_ready_.load(std::memory_order_acquire))
        return;

    // Drop our back-buffer references only after the overlay queue is idle.
    // A frame-gen proxy queue is not the queue the game waits on, so a resize
    // during the loading-menu transition would otherwise destroy resources
    // still referenced by our command list and leave the swapchain black.
    (void)wait_for_gpu();
    for (auto& slot : buffers_)
        slot.render_target.Reset();
    buffers_need_recreate_ = true;
    imgui_frame_fences_.fill(0u);
}

void Dx12ImGuiOverlay::on_after_resize_succeeded() noexcept
{
    if (!renderer_ready_.load(std::memory_order_acquire))
        return;
    resize_count_.fetch_add(1u, std::memory_order_relaxed);
}

LRESULT Dx12ImGuiOverlay::handle_wndproc(HWND hwnd,
                                         UINT message,
                                         WPARAM wparam,
                                         LPARAM lparam,
                                         WNDPROC orig)
{
    if (message == WM_KEYDOWN || message == WM_SYSKEYDOWN) {
        const UINT status_key = status_toggle_vk_.load(std::memory_order_relaxed);
        if (status_key != 0u && static_cast<UINT>(wparam) == status_key) {
            // Auto-repeat keydowns (bit 30 of lparam) are consumed but do not toggle.
            if ((lparam & (static_cast<LPARAM>(1) << 30)) == 0) {
                status_visible_.store(!status_visible_.load(std::memory_order_relaxed),
                                      std::memory_order_release);
            }
            return 1;
        }
    }

    const bool mouse = message == WM_LBUTTONDOWN || message == WM_LBUTTONUP ||
                       message == WM_RBUTTONDOWN || message == WM_RBUTTONUP ||
                       message == WM_LBUTTONDBLCLK || message == WM_RBUTTONDBLCLK ||
                       message == WM_MOUSEWHEEL;
    if ((mouse || message == WM_KEYDOWN || message == WM_KEYUP ||
         message == WM_SYSKEYDOWN || message == WM_SYSKEYUP) &&
        has_key_fn_.load(std::memory_order_acquire)) {
        InputFilter filter;
        KeyFn key_cb;
        std::function<bool(uint32_t)> blocked;
        {
            std::lock_guard<std::mutex> lock(config_mutex_);
            key_cb = key_fn_;
            blocked = key_blocked_;
            filter = input_filter_;
        }
        // The HUD runs even when the overlay's ImGui windows are hidden.
        if (mouse) {
            const bool left = message == WM_LBUTTONDOWN || message == WM_LBUTTONUP ||
                              message == WM_LBUTTONDBLCLK;
            const bool pressed = message == WM_LBUTTONDOWN || message == WM_RBUTTONDOWN;
            if (filter && (message == WM_MOUSEWHEEL
                               ? filter(0, false, GET_WHEEL_DELTA_WPARAM(wparam))
                               : filter(left ? VK_LBUTTON : VK_RBUTTON, pressed, 0)))
                return 1;
        } else if (key_cb) {
            const bool down = (message == WM_KEYDOWN || message == WM_SYSKEYDOWN);
            uint32_t mods = VISE_KEY_MOD_NONE;
            if ((::GetKeyState(VK_SHIFT) & 0x8000) != 0)
                mods |= VISE_KEY_MOD_SHIFT;
            if ((::GetKeyState(VK_CONTROL) & 0x8000) != 0)
                mods |= VISE_KEY_MOD_CTRL;
            if ((::GetKeyState(VK_MENU) & 0x8000) != 0)
                mods |= VISE_KEY_MOD_ALT;
            if (down && (lparam & (static_cast<LPARAM>(1) << 30)) != 0)
                mods |= VISE_KEY_MOD_REPEAT;
            const auto vk = static_cast<uint32_t>(wparam);
            if (filter && filter(vk, down && !(mods & VISE_KEY_MOD_REPEAT), 0))
                return 1;
            key_cb(vk, down, mods);
            if (blocked && blocked(vk))
                return 1;
        }
    }

    if (swallow_keys_.load(std::memory_order_acquire)) {
        // Only the keys an open menu/console owns: arrows/WASD, Enter, Space, Tab,
        // Backspace, Escape and the page/home/end keys (plus printable keys while
        // text input is active). Toggle keys, F9/F10 and everything else still reach the game.
        switch (message) {
            case WM_CHAR:
            case WM_SYSCHAR:
            case WM_DEADCHAR:
            case WM_UNICHAR:
                return 1;
            case WM_KEYDOWN:
            case WM_KEYUP:
            case WM_SYSKEYDOWN:
            case WM_SYSKEYUP: {
                const UINT vk = static_cast<UINT>(wparam);
                if (text_input_active_.load(std::memory_order_relaxed) &&
                    ((vk >= '0' && vk <= '9') || (vk >= 'A' && vk <= 'Z') ||
                     (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) || vk == VK_SPACE ||
                     (vk >= VK_OEM_1 && vk <= VK_OEM_3) || (vk >= VK_OEM_4 && vk <= VK_OEM_7) ||
                     vk == VK_OEM_PLUS || vk == VK_OEM_COMMA || vk == VK_OEM_MINUS || vk == VK_OEM_PERIOD)) {
                    return 1;
                }
                switch (vk) {
                    case VK_UP: case VK_DOWN: case VK_LEFT: case VK_RIGHT:
                    case 'W': case 'A': case 'S': case 'D':
                    case VK_RETURN: case VK_SPACE: case VK_TAB:
                    case VK_BACK: case VK_ESCAPE:
                    case VK_PRIOR: case VK_NEXT: case VK_HOME: case VK_END:
                        return 1;
                    default:
                        break;
                }
                break;
            }
            default:
                break;
        }
    }

    if (message == WM_KEYDOWN || message == WM_SYSKEYDOWN) {
        const bool is_repeat = (lparam & (static_cast<LPARAM>(1) << 30)) != 0;
        if (!is_repeat) {
            const UINT primary = primary_toggle_vk_.load(std::memory_order_relaxed);
            const UINT secondary = secondary_toggle_vk_.load(std::memory_order_relaxed);
            const UINT vk = static_cast<UINT>(wparam);
            if ((primary != 0u && vk == primary) || (secondary != 0u && vk == secondary)) {
                toggle_visible();
                return 0;
            }
        }
    }

    if (message == WM_NCDESTROY)
        unhook_wndproc();

#if defined(VISE_HAS_IMGUI_OVERLAY) && VISE_HAS_IMGUI_OVERLAY
    if (message != WM_NCDESTROY &&
        visible_.load(std::memory_order_acquire) &&
        renderer_ready_.load(std::memory_order_acquire)) {
        LRESULT imgui_handled = 0;
        bool capture_mouse = false;
        bool capture_keyboard = false;

        // The render thread can synchronously message this window.
        if (TryEnterCriticalSection(&imgui_lock_)) {
            if (imgui_ctx_ != nullptr && imgui_win32_init_) {
                ImGui::SetCurrentContext(imgui_ctx_);
                imgui_handled = ImGui_ImplWin32_WndProcHandler(hwnd, message, wparam, lparam);
                const ImGuiIO& io = ImGui::GetIO();
                capture_mouse = io.WantCaptureMouse;
                capture_keyboard = io.WantCaptureKeyboard;
            }
            LeaveCriticalSection(&imgui_lock_);
        }

        if (imgui_handled != 0)
            return 1;
        if (capture_mouse && is_mouse_message(message))
            return 0;
        if (capture_keyboard && is_keyboard_message(message))
            return 0;
    }
#else
    (void)hwnd;
#endif

    if (orig != nullptr)
        return CallWindowProcW(orig, hwnd, message, wparam, lparam);
    return DefWindowProcW(hwnd, message, wparam, lparam);
}

LRESULT CALLBACK Dx12ImGuiOverlay::detour_wndproc(HWND hwnd,
                                                  UINT message,
                                                  WPARAM wparam,
                                                  LPARAM lparam)
{
    // Counted before the pointers are read, so uninstall sees every call that
    // can still reach this overlay.
    g_wndproc_inflight.fetch_add(1u, std::memory_order_acq_rel);
    ++g_wndproc_depth;
    struct InflightGuard {
        ~InflightGuard()
        {
            --g_wndproc_depth;
            g_wndproc_inflight.fetch_sub(1u, std::memory_order_release);
        }
    } inflight_guard;

    Dx12ImGuiOverlay* active = nullptr;
    WNDPROC orig = nullptr;
    bool matched = false;
    {
        SrwSharedLock lock(g_wndproc_lock);
        active = g_wndproc_overlay;
        orig = (active != nullptr && active->original_wndproc_ != nullptr)
                   ? active->original_wndproc_
                   : g_orig_wndproc;
        matched = (active != nullptr && active->hwnd_ == hwnd);
    }

    if (matched)
        return active->handle_wndproc(hwnd, message, wparam, lparam, orig);

    if (orig != nullptr)
        return CallWindowProcW(orig, hwnd, message, wparam, lparam);
    return DefWindowProcW(hwnd, message, wparam, lparam);
}

void WINAPI Dx12ImGuiOverlay::detour_execute_command_lists(
    ID3D12CommandQueue* queue,
    UINT num_command_lists,
    ID3D12CommandList* const* command_lists)
{
    const Dx12PresentEntry kind = classify_dx12_present_entry(
        g_execute_lists_depth, kMaxExecuteListsRecursionDepth);
    ScopedDepthGuard depth_guard(g_execute_lists_depth);
    if (kind == Dx12PresentEntry::cycle_break) {
        note_cycle_once(
            g_execute_cycle_detected,
            "VISE: DX12 ExecuteCommandLists detour recursion hit the depth limit; "
            "breaking the hook cycle\n");
        return;
    }

    // Lock-free fast-path once the present queue has been latched: zero SRW
    // locks and zero shared atomic writes on every game command-list submission.
    if (g_execute_lists_latched.load(std::memory_order_acquire)) {
        const ExecuteCommandListsFn original =
            g_orig_execute_lists.load(std::memory_order_relaxed);
        if (original != nullptr)
            original(queue, num_command_lists, command_lists);
        return;
    }

    ExecuteCommandListsFn original = nullptr;
    Dx12ImGuiOverlay* active = nullptr;
    bool tracked = false;

    {
        SrwSharedLock lock(g_overlay_hook_lock);
        original = g_orig_execute_lists.load(std::memory_order_acquire);
        if (kind == Dx12PresentEntry::outermost && !g_in_overlay_internal && g_active_overlay)
            g_active_overlay->execute_lists_calls_.fetch_add(1u, std::memory_order_relaxed);
        if (kind == Dx12PresentEntry::outermost && !g_in_overlay_internal && g_active_overlay &&
            !g_overlay_resizing.load(std::memory_order_acquire) &&
            !g_active_overlay->queue_latched_.load(std::memory_order_acquire)) {
            uint32_t expected = 0u;
            if (g_overlay_active_detours.compare_exchange_strong(
                    expected, 1u, std::memory_order_acq_rel, std::memory_order_relaxed)) {
                active = g_active_overlay;
                g_overlay_detour_tid.store(GetCurrentThreadId(), std::memory_order_release);
                tracked = true;
            }
        }
    }

    if (tracked) {
        ScopedInternalGuard internal_guard(g_in_overlay_internal);
        active->on_execute_command_lists(queue);
        leave_overlay_detour();
    }

    if (original != nullptr)
        original(queue, num_command_lists, command_lists);
}

HRESULT WINAPI Dx12ImGuiOverlay::detour_present(IDXGISwapChain* swap_chain,
                                                UINT sync_interval,
                                                UINT flags)
{
    const Dx12PresentEntry kind =
        classify_dx12_present_entry(g_present_depth, kMaxPresentRecursionDepth);
    ScopedDepthGuard depth_guard(g_present_depth);
    if (kind == Dx12PresentEntry::cycle_break) {
        note_cycle_once(
            g_present_cycle_detected,
            "VISE: DX12 Present detour recursion hit the depth limit; "
            "breaking the hook cycle\n");
        return S_OK;
    }

    if (kind != Dx12PresentEntry::outermost || g_in_overlay_internal ||
        (flags & DXGI_PRESENT_TEST) != 0u) {
        PresentFn original = g_orig_present.load(std::memory_order_acquire);
        if (original == nullptr) {
            SrwSharedLock lock(g_overlay_hook_lock);
            original = g_orig_present.load(std::memory_order_acquire);
        }
        return original != nullptr ? original(swap_chain, sync_interval, flags) : E_UNEXPECTED;
    }

    PresentFn original = nullptr;
    Dx12ImGuiOverlay* active = nullptr;
    bool tracked = false;

    {
        SrwSharedLock lock(g_overlay_hook_lock);
        original = g_orig_present.load(std::memory_order_acquire);
        if (g_active_overlay && !g_overlay_resizing.load(std::memory_order_acquire)) {
            uint32_t expected = 0u;
            if (g_overlay_active_detours.compare_exchange_strong(
                    expected, 1u, std::memory_order_acq_rel, std::memory_order_relaxed)) {
                active = g_active_overlay;
                g_overlay_detour_tid.store(GetCurrentThreadId(), std::memory_order_release);
                tracked = true;
            }
        }
    }

    if (tracked) {
        active->on_present(swap_chain);
        leave_overlay_detour();
    }

    if (original == nullptr)
        return E_UNEXPECTED;

    return original(swap_chain, sync_interval, flags);
}

HRESULT WINAPI Dx12ImGuiOverlay::detour_present1(IDXGISwapChain1* swap_chain,
                                                 UINT sync_interval,
                                                 UINT present_flags,
                                                 const DXGI_PRESENT_PARAMETERS* present_parameters)
{
    const Dx12PresentEntry kind =
        classify_dx12_present_entry(g_present_depth, kMaxPresentRecursionDepth);
    ScopedDepthGuard depth_guard(g_present_depth);
    if (kind == Dx12PresentEntry::cycle_break) {
        note_cycle_once(
            g_present_cycle_detected,
            "VISE: DX12 Present detour recursion hit the depth limit; "
            "breaking the hook cycle\n");
        return S_OK;
    }

    if (kind != Dx12PresentEntry::outermost || g_in_overlay_internal ||
        (present_flags & DXGI_PRESENT_TEST) != 0u) {
        Present1Fn original = g_orig_present1.load(std::memory_order_acquire);
        if (original == nullptr) {
            SrwSharedLock lock(g_overlay_hook_lock);
            original = g_orig_present1.load(std::memory_order_acquire);
        }
        return original != nullptr
                   ? original(swap_chain, sync_interval, present_flags, present_parameters)
                   : E_UNEXPECTED;
    }

    Present1Fn original = nullptr;
    Dx12ImGuiOverlay* active = nullptr;
    bool tracked = false;

    {
        SrwSharedLock lock(g_overlay_hook_lock);
        original = g_orig_present1.load(std::memory_order_acquire);
        if (g_active_overlay && !g_overlay_resizing.load(std::memory_order_acquire)) {
            uint32_t expected = 0u;
            if (g_overlay_active_detours.compare_exchange_strong(
                    expected, 1u, std::memory_order_acq_rel, std::memory_order_relaxed)) {
                active = g_active_overlay;
                g_overlay_detour_tid.store(GetCurrentThreadId(), std::memory_order_release);
                tracked = true;
            }
        }
    }

    if (tracked) {
        active->on_present(swap_chain);
        leave_overlay_detour();
    }

    if (original == nullptr)
        return E_UNEXPECTED;

    return original(swap_chain, sync_interval, present_flags, present_parameters);
}

HRESULT WINAPI Dx12ImGuiOverlay::detour_resize_buffers1(IDXGISwapChain3* swap_chain,
                                                        UINT buffer_count,
                                                        UINT width,
                                                        UINT height,
                                                        DXGI_FORMAT format,
                                                        UINT swap_chain_flags,
                                                        const UINT* creation_node_mask,
                                                        IUnknown* const* present_queue)
{
    const Dx12PresentEntry kind =
        classify_dx12_present_entry(g_resize_depth, kMaxResizeRecursionDepth);
    ScopedDepthGuard depth_guard(g_resize_depth);
    if (kind == Dx12PresentEntry::cycle_break) {
        note_cycle_once(
            g_resize_cycle_detected,
            "VISE: DX12 ResizeBuffers detour recursion hit the depth limit; "
            "breaking the hook cycle\n");
        return S_OK;
    }

    ResizeBuffers1Fn original = nullptr;
    Dx12ImGuiOverlay* active = nullptr;
    uint64_t generation = 0u;
    {
        SrwExclusiveLock lock(g_overlay_hook_lock);
        original = g_orig_resize_buffers1.load(std::memory_order_acquire);
        if (kind == Dx12PresentEntry::outermost && original && !g_in_overlay_internal &&
            g_active_overlay && !g_overlay_resizing.load(std::memory_order_acquire) &&
            g_active_overlay->matches_swap_chain(swap_chain)) {
            uint32_t expected = 0u;
            if (g_overlay_active_detours.compare_exchange_strong(
                    expected, 1u, std::memory_order_acq_rel, std::memory_order_relaxed)) {
                active = g_active_overlay;
                generation = g_overlay_generation;
                g_overlay_resizing.store(true, std::memory_order_release);
                g_overlay_detour_tid.store(GetCurrentThreadId(), std::memory_order_release);
            }
        }
    }
    if (!original)
        return E_UNEXPECTED;
    if (active) {
        active->note_resize_present_queue(present_queue);
        active->on_before_resize();
        leave_overlay_detour();
    }

    const HRESULT hr = original(swap_chain, buffer_count, width, height,
                                format, swap_chain_flags, creation_node_mask, present_queue);
    Dx12ImGuiOverlay* lost_overlay = nullptr;
    if (generation) {
        SrwExclusiveLock lock(g_overlay_hook_lock);
        if (generation == g_overlay_generation && g_active_overlay) {
            g_overlay_resizing.store(false, std::memory_order_release);
            if (is_dxgi_device_lost(hr))
                lost_overlay = g_active_overlay;
            else if (SUCCEEDED(hr))
                g_active_overlay->on_after_resize_succeeded();
        }
    }
    if (lost_overlay != nullptr)
        lost_overlay->handle_device_lost(hr);
    return hr;
}

HRESULT WINAPI Dx12ImGuiOverlay::detour_resize_buffers(IDXGISwapChain* swap_chain,
                                                       UINT buffer_count,
                                                       UINT width,
                                                       UINT height,
                                                       DXGI_FORMAT new_format,
                                                       UINT swap_chain_flags)
{
    const Dx12PresentEntry kind =
        classify_dx12_present_entry(g_resize_depth, kMaxResizeRecursionDepth);
    ScopedDepthGuard depth_guard(g_resize_depth);
    if (kind == Dx12PresentEntry::cycle_break) {
        note_cycle_once(
            g_resize_cycle_detected,
            "VISE: DX12 ResizeBuffers detour recursion hit the depth limit; "
            "breaking the hook cycle\n");
        return S_OK;
    }

    ResizeBuffersFn original = nullptr;
    Dx12ImGuiOverlay* active = nullptr;
    uint64_t generation = 0u;
    {
        SrwExclusiveLock lock(g_overlay_hook_lock);
        original = g_orig_resize_buffers.load(std::memory_order_acquire);
        if (kind == Dx12PresentEntry::outermost && original && !g_in_overlay_internal &&
            g_active_overlay && !g_overlay_resizing.load(std::memory_order_acquire) &&
            g_active_overlay->matches_swap_chain(swap_chain)) {
            uint32_t expected = 0u;
            if (g_overlay_active_detours.compare_exchange_strong(
                    expected, 1u, std::memory_order_acq_rel, std::memory_order_relaxed)) {
                active = g_active_overlay;
                generation = g_overlay_generation;
                g_overlay_resizing.store(true, std::memory_order_release);
                g_overlay_detour_tid.store(GetCurrentThreadId(), std::memory_order_release);
            }
        }
    }
    if (!original)
        return E_UNEXPECTED;
    if (active) {
        active->on_before_resize();
        leave_overlay_detour();
    }

    // Do not retain a detour lease across DXGI: ResizeBuffers may pump messages
    // or wait for another thread that is uninstalling the overlay.
    const HRESULT hr = original(swap_chain, buffer_count, width, height,
                                new_format, swap_chain_flags);
    Dx12ImGuiOverlay* lost_overlay = nullptr;
    if (generation) {
        SrwExclusiveLock lock(g_overlay_hook_lock);
        if (generation == g_overlay_generation && g_active_overlay) {
            g_overlay_resizing.store(false, std::memory_order_release);
            if (is_dxgi_device_lost(hr))
                lost_overlay = g_active_overlay;
            else if (SUCCEEDED(hr))
                g_active_overlay->on_after_resize_succeeded();
        }
    }
    if (lost_overlay != nullptr)
        lost_overlay->handle_device_lost(hr);
    return hr;
}

} // namespace vise::core

#endif // _WIN32
