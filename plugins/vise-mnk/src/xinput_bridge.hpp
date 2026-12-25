#pragma once

#include "mnk_mapper.hpp"

#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <Windows.h>
#endif

#include <atomic>
#include <cstdint>
#include <mutex>

namespace vise_mnk {

// XINPUT_STATE as the proxy's vise_xinput_get_raw_state fills it in.
struct RawPadState {
    std::uint32_t packet = 0u;
    VirtualGamepad pad{};
};

static_assert(sizeof(RawPadState) == 16u, "RawPadState must match XINPUT_STATE");

// Thread-safe dynamic bridge to VISE's xinput1_4.dll proxy exports.
class XInputVirtualBridge {
public:
#ifdef _WIN32
    using SetVirtualPadFn = void(__cdecl*)(const VirtualGamepad* pad, std::int32_t enabled);
    using HasPhysicalPadFn = std::int32_t(__cdecl*)(std::uint32_t user_index);
    using GetSuppressMaskFn = std::uint32_t(__cdecl*)(void);
    using SetVirtualPadModeFn = std::int32_t(__cdecl*)(std::uint32_t mode);
    using GetRawStateFn = DWORD(WINAPI*)(DWORD user_index, void* state);
#else
    using SetVirtualPadFn = void (*)(const VirtualGamepad* pad, std::int32_t enabled);
    using HasPhysicalPadFn = std::int32_t (*)(std::uint32_t user_index);
    using GetSuppressMaskFn = std::uint32_t (*)(void);
    using SetVirtualPadModeFn = std::int32_t (*)(std::uint32_t mode);
    using GetRawStateFn = std::uint32_t (*)(std::uint32_t user_index, void* state);
#endif

    ~XInputVirtualBridge() noexcept {
        detach();
    }

    bool attach() noexcept {
#ifdef _WIN32
        std::lock_guard lock(mutex_);
        HMODULE mod = GetModuleHandleW(L"xinput1_4.dll");
        if (mod == nullptr) {
            clear_locked();
            return false;
        }
        if (attached_.load(std::memory_order_acquire) && xinput_module_ == mod && set_virtual_pad_ != nullptr) {
            return true;
        }
        auto set_fn = reinterpret_cast<SetVirtualPadFn>(
            GetProcAddress(mod, "vise_xinput_set_virtual_pad"));
        if (set_fn == nullptr) {
            clear_locked();
            return false;
        }
        xinput_module_ = mod;
        set_virtual_pad_ = set_fn;
        has_physical_pad_ = reinterpret_cast<HasPhysicalPadFn>(
            GetProcAddress(mod, "vise_xinput_has_physical_pad"));
        get_suppress_mask_ = reinterpret_cast<GetSuppressMaskFn>(
            GetProcAddress(mod, "vise_xinput_get_suppress_mask"));
        get_compat_suppress_mask_ = reinterpret_cast<GetSuppressMaskFn>(
            GetProcAddress(mod, "vise_xinput_get_compat_suppress_mask"));
        set_virtual_pad_mode_ = reinterpret_cast<SetVirtualPadModeFn>(
            GetProcAddress(mod, "vise_xinput_set_virtual_pad_mode"));
        get_raw_state_ = reinterpret_cast<GetRawStateFn>(
            GetProcAddress(mod, "vise_xinput_get_raw_state"));
        if (merge_wanted_) {
            (void)apply_merge_mode_locked();
        }
        attached_.store(true, std::memory_order_release);
        return true;
#else
        return false;
#endif
    }

    [[nodiscard]] bool available() const noexcept {
        return attached_.load(std::memory_order_acquire);
    }

    void set_virtual_pad(const VirtualGamepad* pad, bool enabled) const noexcept {
        std::lock_guard lock(mutex_);
        if (!is_module_alive_locked()) {
            attached_.store(false, std::memory_order_release);
            return;
        }
        if (set_virtual_pad_ != nullptr) {
            set_virtual_pad_(pad, enabled ? 1 : 0);
        }
    }

    [[nodiscard]] bool has_physical_pad(std::uint32_t user_index = 0u) const noexcept {
        std::lock_guard lock(mutex_);
        if (!is_module_alive_locked()) {
            attached_.store(false, std::memory_order_release);
            return false;
        }
        if (has_physical_pad_ == nullptr) {
            return false;
        }
        return has_physical_pad_(user_index) != 0;
    }

    [[nodiscard]] std::uint32_t suppress_mask() const noexcept {
        std::lock_guard lock(mutex_);
        if (!is_module_alive_locked()) {
            attached_.store(false, std::memory_order_release);
            return 0u;
        }
        if (get_suppress_mask_ == nullptr) {
            return 0u;
        }
        return get_suppress_mask_();
    }

    [[nodiscard]] std::uint32_t compat_suppress_mask() const noexcept {
        std::lock_guard lock(mutex_);
        if (!is_module_alive_locked()) {
            attached_.store(false, std::memory_order_release);
            return 0u;
        }
        if (get_compat_suppress_mask_ == nullptr) {
            return 0u;
        }
        return get_compat_suppress_mask_();
    }

    // Merge mode (true): while a real pad is on slot 0, the proxy adds the virtual
    // pad to it (buttons ORed, the stronger of each trigger, sticks added and
    // clamped) instead of ignoring the virtual pad. Fallback mode (false, the
    // proxy's default) uses the virtual pad only while slot 0 is empty.
    // Remembered until detach() and applied again on attach(); returns true when
    // the attached proxy took it, false when no proxy is attached or it predates
    // the mode.
    bool set_virtual_pad_merge(bool merge) noexcept {
        std::lock_guard lock(mutex_);
        merge_wanted_ = merge;
        return apply_merge_mode_locked();
    }

    // The real pad on a slot, read past the proxy's virtual pad and suppress mask.
    // Returns false when that slot has no real pad or no proxy is attached.
    [[nodiscard]] bool get_raw_state(std::uint32_t user_index, RawPadState& out) const noexcept {
        std::lock_guard lock(mutex_);
        if (!is_module_alive_locked()) {
            attached_.store(false, std::memory_order_release);
            return false;
        }
        if (get_raw_state_ == nullptr) {
            return false;
        }
        RawPadState state{};
        if (get_raw_state_(user_index, &state) != 0u) { // ERROR_SUCCESS
            return false;
        }
        out = state;
        return true;
    }

    void detach() noexcept {
        std::lock_guard lock(mutex_);
        if (is_module_alive_locked()) {
            if (set_virtual_pad_ != nullptr) {
                set_virtual_pad_(nullptr, 0);
            }
            if (merge_wanted_ && set_virtual_pad_mode_ != nullptr) {
                (void)set_virtual_pad_mode_(0u);
            }
        }
        merge_wanted_ = false;
        clear_locked();
    }

private:
    [[nodiscard]] bool is_module_alive_locked() const noexcept {
#ifdef _WIN32
        return xinput_module_ != nullptr && GetModuleHandleW(L"xinput1_4.dll") == xinput_module_;
#else
        return false;
#endif
    }

    bool apply_merge_mode_locked() noexcept {
        if (!is_module_alive_locked() || set_virtual_pad_mode_ == nullptr) {
            return false;
        }
        return set_virtual_pad_mode_(merge_wanted_ ? 1u : 0u) != 0;
    }

    void clear_locked() noexcept {
#ifdef _WIN32
        xinput_module_ = nullptr;
#endif
        set_virtual_pad_ = nullptr;
        has_physical_pad_ = nullptr;
        get_suppress_mask_ = nullptr;
        get_compat_suppress_mask_ = nullptr;
        set_virtual_pad_mode_ = nullptr;
        get_raw_state_ = nullptr;
        attached_.store(false, std::memory_order_release);
    }

    mutable std::mutex mutex_{};
    mutable std::atomic<bool> attached_{false};
#ifdef _WIN32
    HMODULE xinput_module_ = nullptr;
#endif
    SetVirtualPadFn set_virtual_pad_ = nullptr;
    HasPhysicalPadFn has_physical_pad_ = nullptr;
    GetSuppressMaskFn get_suppress_mask_ = nullptr;
    GetSuppressMaskFn get_compat_suppress_mask_ = nullptr;
    SetVirtualPadModeFn set_virtual_pad_mode_ = nullptr;
    GetRawStateFn get_raw_state_ = nullptr;
    bool merge_wanted_ = false;
};

} // namespace vise_mnk
