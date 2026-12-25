#include "fidevice_hook.hpp"
#include "xml_patch_store.hpp"
#include "../../scarlett_image.hpp"

#if defined(_WIN32) && (defined(_M_X64) || defined(__x86_64__))
#  define VISE_VFS_WIN64 1
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <Windows.h>
#  include "hook_memory.hpp"
#else
#  define VISE_VFS_WIN64 0
#endif

#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <mutex>
#include <string_view>
#include <thread>
#include <vector>

namespace vise_vfs {

const char* hook_result_name(HookInstallResult r) noexcept {
    switch (r) {
        case HookInstallResult::Installed:           return "installed";
        case HookInstallResult::AlreadyInstalled:    return "already_installed";
        case HookInstallResult::GameImageNotFound:   return "game_image_not_found";
        case HookInstallResult::LocalDeviceNotReady: return "local_device_not_ready";
        case HookInstallResult::PrologueMismatch:    return "prologue_mismatch";
        case HookInstallResult::ProtectFailed:       return "protect_failed";
        case HookInstallResult::PatchBusy:           return "patch_busy";
        case HookInstallResult::UnsupportedPlatform: return "unsupported_platform";
        default:                                     return "unknown";
    }
}

namespace {

void set_detail(std::string* out, const char* message) noexcept {
    if (out != nullptr && message != nullptr) {
        try {
            *out = message;
        } catch (...) {
        }
    }
}

#if VISE_VFS_WIN64

constexpr uintptr_t kRvaGetDeviceThunk    = 0x00968480u; // 16-byte jmp thunk + int3 pad
constexpr uintptr_t kRvaGetDeviceBody     = 0x00968490u; // real GetDevice body
constexpr uintptr_t kRvaLocalDeviceInst   = 0x078F5EB0u; // rage::fiDeviceLocal::sm_Instance
constexpr uintptr_t kRvaLocalDeviceVtable = 0x062FDAE0u; // rage::fiDeviceLocal vtable (81 slots)

// Exact 16 bytes at 0x00968480: `jmp +0x0B` (to 0x00968490) followed by 11 x `int3`.
constexpr std::array<uint8_t, 16u> kExpectedGetDeviceThunk = {
    0xE9u, 0x0Bu, 0x00u, 0x00u, 0x00u,
    0xCCu, 0xCCu, 0xCCu, 0xCCu, 0xCCu, 0xCCu, 0xCCu, 0xCCu, 0xCCu, 0xCCu, 0xCCu
};

using GetDeviceFn = FiDeviceObject* (*)(const char* filename, uint8_t read_only);

namespace hook_memory = vise::core::hook_memory;
constexpr std::size_t kDeviceJumpSize = 5u;

constexpr uint32_t kHookClosedBit = 0x80000000u;
constexpr uint32_t kHookCountMask = 0x7FFFFFFFu;

struct HookState {
    // Protects cold install()/uninstall() transitions only; get_device_detour()
    // uses lock-free atomic admission via `state` (kHookClosedBit + in_flight).
    std::mutex lifecycle_mutex{};
    std::atomic<uint32_t> state{kHookClosedBit};
    uint8_t* patch_addr = nullptr;
    std::atomic<GetDeviceFn> original_body{nullptr};
    std::array<uint8_t, kDeviceJumpSize> jump{};
    FiDeviceHook* owner = nullptr;
    std::atomic<VfsIndex*> index{nullptr};
    std::atomic<XmlPatchStore*> patch_store{nullptr};
    LooseFileDevice loose_device{};
};

thread_local bool g_in_stock_read = false;

// Separate from HookState::admission. The detour loads `enabled` once and, only
// when it is true, invokes the observer outside the admission lock.
std::atomic<bool> g_meta_log_enabled{false};
std::atomic<FiDeviceHook::MetaPathObserveFn> g_meta_observe{nullptr};
std::atomic<void*> g_meta_observe_user{nullptr};

void note_meta_path(const char* filename) noexcept {
    if (filename == nullptr ||
        !g_meta_log_enabled.load(std::memory_order_relaxed)) {
        return;
    }
    const FiDeviceHook::MetaPathObserveFn fn =
        g_meta_observe.load(std::memory_order_acquire);
    void* const user = g_meta_observe_user.load(std::memory_order_acquire);
    if (fn == nullptr) {
        return;
    }
    try {
        fn(filename, user);
    } catch (...) {
    }
}

struct StockReadGuard {
    explicit StockReadGuard() noexcept { g_in_stock_read = true; }
    ~StockReadGuard() noexcept { g_in_stock_read = false; }
    StockReadGuard(const StockReadGuard&) = delete;
    StockReadGuard& operator=(const StockReadGuard&) = delete;
};

constexpr uint64_t kInvalidHandle = ~uint64_t{0};

using OpenFn = uint64_t (*)(FiDeviceObject*, const char*, uint8_t);
using SizeFn = uint32_t (*)(FiDeviceObject*, uint64_t);
using Size64Fn = uint64_t (*)(FiDeviceObject*, uint64_t);
using ReadFn = int32_t (*)(FiDeviceObject*, uint64_t, uint64_t, void*, int32_t);
using CloseFn = int32_t (*)(FiDeviceObject*, uint64_t);

bool read_loose_base(const std::string& utf8_path, std::string& out) {
    out.clear();
    const std::filesystem::path path(std::u8string_view(
        reinterpret_cast<const char8_t*>(utf8_path.data()), utf8_path.size()));
    std::error_code ec;
    if (std::filesystem::is_symlink(path, ec) && !ec) {
        return false;
    }
    ec.clear();
    const auto fsize = std::filesystem::file_size(path, ec);
    if (ec || fsize > kMaxXmlBytes) {
        return false;
    }
    std::ifstream in(path, std::ios::binary);
    if (!in.is_open()) {
        return false;
    }
    out.assign(static_cast<std::size_t>(fsize), '\0');
    if (fsize > 0u) {
        in.read(out.data(), static_cast<std::streamsize>(fsize));
        if (in.gcount() != static_cast<std::streamsize>(fsize)) {
            out.clear();
            return false;
        }
    }
    return true;
}

bool read_stock_base(GetDeviceFn original, const char* filename, std::string& out) {
    out.clear();
    if (original == nullptr || filename == nullptr) {
        return false;
    }
    StockReadGuard guard;
    FiDeviceObject* dev = original(filename, 1u);
    if (dev == nullptr || dev->vtable == nullptr) {
        return false;
    }
    const auto open = reinterpret_cast<OpenFn>(dev->vtable[fi_slot::kOpen]);
    const auto size64 = reinterpret_cast<Size64Fn>(dev->vtable[fi_slot::kSize64]);
    const auto size32 = reinterpret_cast<SizeFn>(dev->vtable[fi_slot::kSize]);
    const auto read = reinterpret_cast<ReadFn>(dev->vtable[fi_slot::kRead]);
    const auto close = reinterpret_cast<CloseFn>(dev->vtable[fi_slot::kClose]);
    if (open == nullptr || read == nullptr) {
        return false;
    }
    const uint64_t handle = open(dev, filename, 1u);
    struct Closer {
        FiDeviceObject* device;
        CloseFn fn;
        uint64_t handle;
        ~Closer() {
            if (handle != kInvalidHandle && fn != nullptr && device != nullptr) {
                (void)fn(device, handle);
            }
        }
    } closer{dev, close, handle};
    if (handle == kInvalidHandle || size64 == nullptr) {
        return false;
    }
    uint64_t nbytes = size64(dev, handle);
    if (nbytes == 0u || nbytes > kMaxXmlBytes) {
        const uint32_t narrow = size32 != nullptr ? size32(dev, handle) : 0u;
        if (narrow == 0u || static_cast<uint64_t>(narrow) > kMaxXmlBytes) {
            return false;
        }
        nbytes = narrow;
    }
    out.resize(static_cast<std::size_t>(nbytes));
    uint64_t off = 0u;
    while (off < nbytes) {
        const uint64_t remain = nbytes - off;
        const int32_t want = static_cast<int32_t>(remain > (1ull << 20) ? (1ull << 20) : remain);
        const int32_t got = read(dev, handle, off, out.data() + static_cast<std::size_t>(off), want);
        if (got < 0) {
            out.clear();
            return false;
        }
        if (got == 0) {
            break;
        }
        off += static_cast<uint32_t>(got);
    }
    out.resize(static_cast<std::size_t>(off));
    return !out.empty();
}

bool materialize_target(VfsIndex* index, XmlPatchStore* patches, GetDeviceFn original, const char* filename) {
    if (index == nullptr || patches == nullptr || filename == nullptr) {
        return false;
    }
    const std::shared_ptr<std::mutex> gate = patches->materialize_mutex(filename);
    std::lock_guard gate_lock(*gate);
    if (patches->action_for(filename) != PatchTargetAction::Materialize) {
        return index->has_override(filename, false);
    }
    std::string base;
    const char* label = "stock";
    std::string loose_path;
    if (index->loose_override_path(filename, loose_path)) {
        label = "loose";
        if (!read_loose_base(loose_path, base)) {
            patches->note_give_up(filename, "[vise-vfs] xml patch skipped: loose base unreadable");
            return false;
        }
    } else if (!read_stock_base(original, filename, base)) {
        patches->note_give_up(filename, "[vise-vfs] xml patch skipped: stock base unreadable");
        return false;
    }
    const PatchPublishResult published = patches->publish_merged(
        patches->mods_root(), *index, filename, base, label);
    return published.status == PatchPublishStatus::Published;
}

HookState g_hook{};

bool is_readable_region(uintptr_t addr, size_t bytes) noexcept {
    if (addr == 0u || bytes == 0u || addr > std::numeric_limits<uintptr_t>::max() - bytes) {
        return false;
    }
    MEMORY_BASIC_INFORMATION mbi{};
    if (!VirtualQuery(reinterpret_cast<const void*>(addr), &mbi, sizeof(mbi))) {
        return false;
    }
    if (mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) != 0u) {
        return false;
    }
    const uintptr_t region_end = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
    return (addr + bytes) <= region_end;
}

bool safe_read_bytes(uintptr_t addr, void* dst, size_t len) noexcept {
    if (!is_readable_region(addr, len)) {
        return false;
    }
#if defined(_MSC_VER)
    __try {
        std::memcpy(dst, reinterpret_cast<const void*>(addr), len);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
#else
    std::memcpy(dst, reinterpret_cast<const void*>(addr), len);
    return true;
#endif
}

FiDeviceObject* get_device_detour(const char* filename, uint8_t read_only) {
    if (g_in_stock_read) {
        const GetDeviceFn original = g_hook.original_body.load(std::memory_order_acquire);
        return original != nullptr ? original(filename, read_only) : nullptr;
    }

    if (filename != nullptr &&
        (g_hook.state.load(std::memory_order_relaxed) & kHookClosedBit) == 0u) {
        const uint32_t prev = g_hook.state.fetch_add(1u, std::memory_order_acquire);
        if ((prev & kHookClosedBit) == 0u) {
            struct InFlightGuard {
                ~InFlightGuard() noexcept {
                    g_hook.state.fetch_sub(1u, std::memory_order_release);
                }
            } guard;

            VfsIndex* const index = g_hook.index.load(std::memory_order_acquire);
            XmlPatchStore* const patches = g_hook.patch_store.load(std::memory_order_acquire);
            const GetDeviceFn original = g_hook.original_body.load(std::memory_order_acquire);
            if (index != nullptr) {
                note_meta_path(filename);
                try {
                    if (index->enabled()) {
                        const PatchTargetAction action =
                            patches != nullptr ? patches->action_for(filename) : PatchTargetAction::None;
                        if (action == PatchTargetAction::Materialize &&
                            materialize_target(index, patches, original, filename) &&
                            index->has_override(filename, true)) {
                            return g_hook.loose_device.as_device();
                        }
                        if (index->has_active_overrides() && index->has_override(filename, true)) {
                            return g_hook.loose_device.as_device();
                        }
                    }
                } catch (...) {
                    // Fall through to the native device resolver.
                }
            }
            return original != nullptr ? original(filename, read_only) : nullptr;
        }
        g_hook.state.fetch_sub(1u, std::memory_order_release);
    }

    const GetDeviceFn original = g_hook.original_body.load(std::memory_order_acquire);
    return original != nullptr ? original(filename, read_only) : nullptr;
}

#endif // VISE_VFS_WIN64

} // namespace

FiDeviceHook::~FiDeviceHook() noexcept {
    (void)uninstall();
}

HookInstallResult FiDeviceHook::install(uintptr_t base,
                                        VfsIndex* index,
                                        RedirectLogFn log_fn,
                                        void* log_user,
                                        std::string* out_detail) noexcept {
#if !VISE_VFS_WIN64
    (void)base;
    (void)index;
    (void)log_fn;
    (void)log_user;
    set_detail(out_detail, "Win64 host required for live RAGE9 fiDevice hook");
    return HookInstallResult::UnsupportedPlatform;
#else
    if ((g_hook.state.load(std::memory_order_acquire) & kHookClosedBit) == 0u) {
        return HookInstallResult::AlreadyInstalled;
    }
    if (index == nullptr) {
        return HookInstallResult::LocalDeviceNotReady;
    }

    if (base == 0u) {
        set_detail(out_detail, "GTA VI 1.0.2.1 (game_scarlett_master.exe) image not mapped yet");
        return HookInstallResult::GameImageNotFound;
    }

    // Verify fiDeviceLocal::sm_Instance has completed static initialization
    const uintptr_t local_inst_addr = base + kRvaLocalDeviceInst;
    const uintptr_t expected_vt = base + kRvaLocalDeviceVtable;
    uintptr_t observed_vt = 0u;
    if (!safe_read_bytes(local_inst_addr, &observed_vt, sizeof(observed_vt)) ||
        observed_vt != expected_vt) {
        set_detail(out_detail, "fiDeviceLocal::sm_Instance vtable not initialized yet");
        return HookInstallResult::LocalDeviceNotReady;
    }

    // Verify all 81 vtable slots of fiDeviceLocal are readable
    std::array<void*, kFiDeviceVtableSlotCount> vt_probe{};
    if (!safe_read_bytes(expected_vt, vt_probe.data(), sizeof(vt_probe))) {
        set_detail(out_detail, "fiDeviceLocal vtable unreadable");
        return HookInstallResult::LocalDeviceNotReady;
    }

    // Verify exact 16-byte GetDevice thunk prologue before patching
    const uintptr_t thunk_addr = base + kRvaGetDeviceThunk;
    std::array<uint8_t, 16u> observed_thunk{};
    if (!vise::scarlett::executable_code_at(thunk_addr) ||
        !safe_read_bytes(thunk_addr, observed_thunk.data(), observed_thunk.size()) ||
        observed_thunk != kExpectedGetDeviceThunk) {
        set_detail(out_detail, "fiDevice::GetDevice thunk prologue mismatch at RVA 0x00968480");
        return HookInstallResult::PrologueMismatch;
    }

    std::lock_guard lock(g_hook.lifecycle_mutex);
    const uint32_t cur_state = g_hook.state.load(std::memory_order_acquire);
    if ((cur_state & kHookClosedBit) == 0u) {
        return HookInstallResult::AlreadyInstalled;
    }
    if (g_hook.owner != nullptr || (cur_state & kHookCountMask) != 0u) {
        return HookInstallResult::PatchBusy;
    }

    hook_memory::ExecutableBlock relay(thunk_addr);
    int32_t displacement = 0;
    if (relay.data() == nullptr ||
        !hook_memory::rel32(thunk_addr + kDeviceJumpSize,
                            reinterpret_cast<uintptr_t>(relay.data()), displacement)) {
        set_detail(out_detail, "could not allocate a near GetDevice relay");
        return HookInstallResult::ProtectFailed;
    }
    const auto detour = reinterpret_cast<uintptr_t>(&get_device_detour);
    hook_memory::write_abs_jmp64(relay.data(), detour);
    HMODULE module = nullptr;
    if (!relay.make_executable() ||
        !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                            reinterpret_cast<LPCWSTR>(detour), &module)) {
        set_detail(out_detail, "could not prepare the GetDevice detour");
        return HookInstallResult::ProtectFailed;
    }

    auto* const local_dev = reinterpret_cast<FiDeviceObject*>(local_inst_addr);
    if (!g_hook.loose_device.bind(local_dev, index, log_fn, log_user)) {
        set_detail(out_detail, "failed to bind LooseFileDevice to fiDeviceLocal");
        return HookInstallResult::LocalDeviceNotReady;
    }

    g_hook.original_body.store(reinterpret_cast<GetDeviceFn>(base + kRvaGetDeviceBody),
                               std::memory_order_release);
    std::array<uint8_t, kDeviceJumpSize> jump{0xE9u};
    std::memcpy(jump.data() + 1u, &displacement, sizeof(displacement));
    auto* const target = reinterpret_cast<uint8_t*>(thunk_addr);
    const auto patch = hook_memory::patch_code(target, kExpectedGetDeviceThunk, 0u, jump);
    if (!patch.committed) {
        g_hook.original_body.store(nullptr, std::memory_order_release);
        (void)g_hook.loose_device.unbind();
        set_detail(out_detail, patch.error);
        return patch.differs_at == hook_memory::no_difference
                   ? HookInstallResult::PatchBusy
                   : HookInstallResult::PrologueMismatch;
    }

    // A caller can still be in the relay after entry restoration.
    relay.retain();
    g_hook.patch_addr = target;
    g_hook.jump = jump;
    g_hook.index.store(index, std::memory_order_release);
    g_hook.owner = this;
    g_hook.state.fetch_and(~kHookClosedBit, std::memory_order_acq_rel);
    set_detail(out_detail, patch.error != nullptr ? patch.error :
               "hooked rage::fiDevice::GetDevice (RVA 0x00968480 -> body 0x00968490)");
    return HookInstallResult::Installed;
#endif
}

bool FiDeviceHook::uninstall() noexcept {
#if VISE_VFS_WIN64
    std::lock_guard lock(g_hook.lifecycle_mutex);
    if (g_hook.owner != this) {
        return true;
    }
    g_hook.patch_store.store(nullptr, std::memory_order_release);
    g_hook.state.fetch_or(kHookClosedBit, std::memory_order_acq_rel);
    const auto result = hook_memory::patch_code(
        g_hook.patch_addr, g_hook.jump, 0u,
        std::span(kExpectedGetDeviceThunk).first<kDeviceJumpSize>());
    const bool restored = result.committed;

    for (int i = 0;
         i < 100 && (g_hook.state.load(std::memory_order_acquire) & kHookCountMask) != 0u;
         ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    const bool wrapper_drained = g_hook.loose_device.unbind();
    if (restored) {
        g_hook.patch_addr = nullptr;
        g_hook.index.store(nullptr, std::memory_order_release);
        g_hook.owner = nullptr;
    }
    return restored && wrapper_drained &&
           (g_hook.state.load(std::memory_order_acquire) & kHookCountMask) == 0u;
#else
    return true;
#endif
}

void FiDeviceHook::set_meta_path_observer(bool enabled, MetaPathObserveFn fn, void* user) noexcept {
#if VISE_VFS_WIN64
    if (!enabled || fn == nullptr) {
        g_meta_log_enabled.store(false, std::memory_order_release);
        g_meta_observe.store(nullptr, std::memory_order_release);
        g_meta_observe_user.store(nullptr, std::memory_order_release);
        return;
    }
    g_meta_observe_user.store(user, std::memory_order_release);
    g_meta_observe.store(fn, std::memory_order_release);
    g_meta_log_enabled.store(true, std::memory_order_release);
#else
    (void)enabled;
    (void)fn;
    (void)user;
#endif
}

void FiDeviceHook::set_patch_store(XmlPatchStore* store) noexcept {
#if VISE_VFS_WIN64
    g_hook.patch_store.store(store, std::memory_order_release);
#else
    (void)store;
#endif
}

bool FiDeviceHook::installed() const noexcept {
#if VISE_VFS_WIN64
    return (g_hook.state.load(std::memory_order_acquire) & kHookClosedBit) == 0u;
#else
    return false;
#endif
}

} // namespace vise_vfs
