#include "attach_retry.hpp"
#include "phase2_probe.hpp"
#include "provider_session.hpp"
#include "readable_regions.hpp"
#include "runtime_shutdown.hpp"
#include "stream_index.hpp"
#include "streaming_pools.hpp"
#include "vfs_config.hpp"
#include "vfs_device_wrapper.hpp"
#include "vfs_index.hpp"
#include "xml_patch_store.hpp"

#include <vise/mod_package.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <future>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <type_traits>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace {

int g_passes = 0;
int g_failures = 0;

void check(bool cond, const char* msg) {
    if (cond) {
        ++g_passes;
    } else {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        ++g_failures;
    }
}

void test_provider_session() {
    vise_vfs::ProviderSession session;
    std::atomic<int> winners{0};
    std::vector<std::thread> publishers;
    for (int i = 0; i < 8; ++i) {
        publishers.emplace_back([&] {
            if (session.begin_publication()) {
                winners.fetch_add(1);
            }
        });
    }
    for (auto& publisher : publishers) {
        publisher.join();
    }
    check(winners.load() == 1, "only one publisher can start");
    check(!session.acquire(), "prefix setup still pending");
    session.finish_publication(true);
    auto attributes = session.acquire();
    std::weak_ptr<const vise_vfs::ProviderSession::LeaseToken> observer = attributes;
    auto selected = session.acquire();
    check(static_cast<bool>(selected), "select after publication");
    std::thread shutdown([&] { session.stop_acquisitions(); });
    shutdown.join();
    check(!session.acquire(), "reject new users during shutdown");
    check(!session.adapter_drained(), "selected provider before Open still held");
    auto stream = selected;
    selected.reset();
    check(!session.adapter_drained(), "open stream holds provider");
    std::thread close([lease = std::move(stream)]() mutable { lease.reset(); });
    close.join();
    check(!session.wait_for_adapter_drain(std::chrono::milliseconds(1)),
          "attributes still in use after stream closure");
    auto waiter = std::async(std::launch::async, [&] {
        return session.wait_for_adapter_drain(std::chrono::seconds(2));
    });
    attributes.reset();
    check(waiter.get() && session.adapter_drained(), "last attribute reader released");
    check(observer.expired(), "drain prevents reacquisition through a weak lease");
    check(!session.begin_publication(), "no reactivation after shutdown");

    vise_vfs::ProviderSession interrupted;
    check(interrupted.begin_publication(), "start interrupted publication");
    interrupted.stop_acquisitions();
    check(!interrupted.adapter_drained(), "shutdown waits for publication");
    interrupted.finish_publication(true);
    check(interrupted.adapter_drained() && !interrupted.acquire(), "stop wins over publish");

    vise_vfs::ProviderSession failed;
    check(failed.begin_publication(), "start failed publication");
    failed.finish_publication(false);
    check(!failed.acquire() && failed.adapter_drained(), "failed provider stays unavailable");
}

void test_path_normalization() {
    std::string key;

    check(vise_vfs::normalize_vfs_path("common:/data/handling.meta", key) &&
              key == "common:/data/handling.meta",
          "basic common:/ path");

    check(vise_vfs::normalize_vfs_path("COMMON:\\DATA\\Levels\\Americas\\dlclist.xml", key) &&
              key == "common:/data/levels/americas/dlclist.xml",
          "case-insensitive backslash normalization");

    check(vise_vfs::normalize_vfs_path("platform:///data//ui/./loose/map.xml", key) &&
              key == "platform:/data/ui/loose/map.xml",
          "repeated slash and dot segment normalization");

    check(vise_vfs::normalize_vfs_path("g:\\common.rpf", key) &&
              key == "g:/common.rpf",
          "game drive g:/ normalization");

    check(vise_vfs::normalize_vfs_path("dlc_custom_01:/x64/vehicles.rpf", key) &&
              key == "dlc_custom_01:/x64/vehicles.rpf",
          "custom dlc mount normalization");

    // Traversal & malformed rejections
    check(!vise_vfs::normalize_vfs_path("common:/data/../secret.xml", key),
          "reject .. traversal");
    check(!vise_vfs::normalize_vfs_path("common:/..", key),
          "reject root .. traversal");
    check(!vise_vfs::normalize_vfs_path("common:/", key),
          "reject empty subpath");
    check(!vise_vfs::normalize_vfs_path("no_colon/path.xml", key),
          "reject path without mount colon");
    check(!vise_vfs::normalize_vfs_path(":/leading_colon.xml", key),
          "reject empty mount name");
    check(!vise_vfs::normalize_vfs_path("bad mount:/file.xml", key),
          "reject whitespace in mount name");
    check(!vise_vfs::normalize_vfs_path("common:/data/bad:colon.xml", key),
          "reject secondary colon in subpath");
    check(!vise_vfs::normalize_vfs_path(std::string_view("common:/data/a\0b.xml", 19), key),
          "reject embedded NUL byte");
}

void test_config_parser() {
    const vise_vfs::VfsConfig defaults{};
    check(defaults.enabled, "default cfg.enabled == true");
    check(defaults.enable_stream_overrides, "default cfg.enable_stream_overrides == true");
    check(defaults.mods_dir == "mods", "default cfg.mods_dir == mods");
    check(defaults.stream_dir == "mods/stream", "default cfg.stream_dir == mods/stream");
    check(defaults.enable_package_assets, "default cfg.enable_package_assets == true");
    check(defaults.packages_dir == "packages", "default cfg.packages_dir == packages");

    const char* sample = R"(
# VISE VFS config
[vfs]
enabled = true
enable_stream_overrides = false
mods_dir = "custom_mods"
stream_dir = 'custom_mods/stream_assets'
log_redirects = yes ; verbose
log_first_hits = false
allow_rpf_overrides = 0
max_files = 1024
)";
    const auto cfg = vise_vfs::parse_config_text(sample);
    check(cfg.enabled, "cfg.enabled == true");
    check(!cfg.enable_stream_overrides, "cfg.enable_stream_overrides == false");
    check(cfg.mods_dir == "custom_mods", "cfg.mods_dir parsed with quotes stripped");
    check(cfg.stream_dir == "custom_mods/stream_assets", "cfg.stream_dir parsed with quotes stripped");
    check(cfg.log_redirects, "cfg.log_redirects == true");
    check(!cfg.log_first_hits, "cfg.log_first_hits == false");
    check(!cfg.allow_rpf_overrides, "cfg.allow_rpf_overrides == false");
    check(cfg.max_files == 1024u, "cfg.max_files == 1024");
    check(cfg.enable_xml_patches, "xml patches default on when omitted");
    check(cfg.log_patch_conflicts, "patch conflict log default on when omitted");
    check(!defaults.log_meta_paths, "default cfg.log_meta_paths == false");
    check(!cfg.log_meta_paths, "log_meta_paths stays off when omitted");

    const auto toggled = vise_vfs::parse_config_text(
        "[vfs]\nenable_xml_patches = off\nlog_patch_conflicts = 0\nlog_meta_paths = true\n"
        "enable_package_assets = false\npackages_dir = \"custom/packages\"\n");
    check(!toggled.enable_xml_patches, "enable_xml_patches parses off");
    check(!toggled.log_patch_conflicts, "log_patch_conflicts parses 0");
    check(toggled.log_meta_paths, "log_meta_paths parses true");
    check(!toggled.enable_package_assets, "enable_package_assets parses false");
    check(toggled.packages_dir == "custom/packages", "packages_dir parses with quotes stripped");

    const auto meta_off = vise_vfs::parse_config_text("[other]\nlog_meta_paths = true\n[vfs]\nlog_meta_paths = false\n");
    check(!meta_off.log_meta_paths, "log_meta_paths parses false and ignores other sections");
}

void test_meta_trace_path_filter() {
    check(vise_vfs::is_meta_trace_path("common:/data/handling.meta"), "keep .meta");
    check(vise_vfs::is_meta_trace_path("COMMON:\\DATA\\Levels\\dlclist.xml"), "keep .xml");
    check(vise_vfs::is_meta_trace_path("platform:/data/events.ymt"), "keep .ymt");
    check(vise_vfs::is_meta_trace_path("update:/content/clip.zmt"), "keep .zmt");
    check(vise_vfs::is_meta_trace_path("common:/x64/vehicles.pso"), "keep .pso");
    check(vise_vfs::is_meta_trace_path("common:/data/gameconfig.dat"), "keep .dat");
    check(vise_vfs::is_meta_trace_path("common:/tune/handling.json"), "keep .json under tune");
    check(vise_vfs::is_meta_trace_path("common:/shaders/postfx.rbf"), "keep .rbf");
    check(vise_vfs::is_meta_trace_path("common:/pack/table.bin"), "keep .bin");
    check(vise_vfs::is_meta_trace_path("common:/x64/data/textures/veh.ytd"), "keep texture under /data/");
    check(vise_vfs::is_meta_trace_path("update:\\TUNE\\car\\audio.awc"), "keep audio under /tune/");
    check(!vise_vfs::is_meta_trace_path("common:/textures/veh_mesh.ytd"), "skip loose texture");
    check(!vise_vfs::is_meta_trace_path("common:/audio/sfx/engine.awc"), "skip loose audio");
    check(!vise_vfs::is_meta_trace_path("common:/textures/veh.dds"), "skip dds");
    check(!vise_vfs::is_meta_trace_path("common:/database/not_a_segment.ytd"), "skip database prefix");
    check(!vise_vfs::is_meta_trace_path(""), "skip empty");
}

void test_directory_scan_and_hot_rescan() {
    const auto tmp = std::filesystem::temp_directory_path() / "vise_vfs_unit_mods_test";
    std::error_code ec;
    std::filesystem::remove_all(tmp, ec);

    std::filesystem::create_directories(tmp / "common" / "data" / "levels" / "americas", ec);
    std::filesystem::create_directories(tmp / "platform" / "data", ec);
    std::filesystem::create_directories(tmp / "g", ec);

    {
        std::ofstream(tmp / "README.txt") << "ignored root file\n";
        std::ofstream(tmp / "common" / "data" / "handling.meta") << "<CHandlingDataMgr/>";
        std::ofstream(tmp / "common" / "data" / "levels" / "americas" / "dlclist.xml") << "<SMandatoryPacksData/>";
        std::ofstream(tmp / "platform" / "data" / "events.ymt") << "ymt";
        std::ofstream(tmp / "g" / "common.rpf") << "rpf9";
    }

    vise_vfs::VfsIndex index;
    auto stats = index.scan(tmp, 1024u, true);
    check(stats.root_exists, "scan found root");
    check(stats.file_count == 4u, "scan indexed 4 loose overrides (ignoring root README.txt)");
    check(stats.mount_count == 3u, "scan discovered 3 mounts (common, g, platform)");

    std::string resolved;
    check(index.has_override("COMMON:\\DATA\\HANDLING.META"), "has_override matches case-insensitively");
    check(index.resolve("common:/data/handling.meta", resolved) &&
              resolved.find("handling.meta") != std::string::npos,
          "resolve returns local disk path");
    check(!index.has_override("common:/data/unmodded_stock.meta"),
          "non-overridden path returns false");
    check(index.has_override("g:/common.rpf"), "g:/ rpf override indexed when enabled");

    // Toggle off -> lookups return false without losing index
    index.set_enabled(false);
    check(!index.has_override("common:/data/handling.meta"), "disabled VFS returns false");
    index.set_enabled(true);
    check(index.has_override("common:/data/handling.meta"), "re-enabled VFS returns true");

    // Disable RPF overrides + hot-rescan
    stats = index.scan(tmp, 1024u, false);
    check(stats.file_count == 3u && stats.skipped_rpf_files == 1u,
          "hot-rescan skips .rpf when allow_rpf_overrides=false");
    check(!index.has_override("g:/common.rpf"), "rpf override removed after rescan");

    // Counters check
    const auto cnt = index.counters();
    check(cnt.lookups_total >= 4u && cnt.redirect_hits >= 3u,
          "lookup and hit counters incremented");

    std::filesystem::remove_all(tmp, ec);
}

// Mock fiDeviceLocal backend for testing all 81 slots + path rewriting
struct MockLocalRecorder {
    std::string last_open_path;
    std::string last_bulk_path;
    std::string last_attr_path;
    std::string last_size_path;
    std::string last_rename_from;
    std::string last_rename_to;
    std::string last_log_vfs;
    std::string last_log_local;
    uint64_t handle_read_calls = 0u;
    uint64_t fix_rel_calls = 0u;
    int redirect_log_calls = 0;
};

MockLocalRecorder g_mock{};

uint64_t mock_open_ex(vise_vfs::FiDeviceObject*, const char* path, uint8_t, uint32_t, uint32_t) {
    g_mock.last_open_path = path ? path : "";
    return 0x1234u;
}

uint64_t mock_open_bulk(vise_vfs::FiDeviceObject*, const char* path, uint64_t* out_ptr) {
    g_mock.last_bulk_path = path ? path : "";
    if (out_ptr != nullptr) {
        *out_ptr = 0u;
    }
    return 0x5678u;
}

int32_t mock_read(vise_vfs::FiDeviceObject*, uint64_t handle, void*, int32_t count) {
    ++g_mock.handle_read_calls;
    return (handle == 0x1234u) ? count : -1;
}

uint8_t mock_rename(vise_vfs::FiDeviceObject*, const char* from, const char* to) {
    g_mock.last_rename_from = from ? from : "";
    g_mock.last_rename_to = to ? to : "";
    return 1u;
}

uint64_t mock_get_file_size(vise_vfs::FiDeviceObject*, const char* path) {
    g_mock.last_size_path = path ? path : "";
    return 4096u;
}

uint32_t mock_get_attributes(vise_vfs::FiDeviceObject*, const char* path) {
    g_mock.last_attr_path = path ? path : "";
    return 0x20u; // FILE_ATTRIBUTE_ARCHIVE
}

const char* mock_fix_relative_name(vise_vfs::FiDeviceObject*, char* dest, int32_t dest_size, const char* src) {
    ++g_mock.fix_rel_calls;
    if (dest != nullptr && dest_size > 0 && src != nullptr) {
        std::snprintf(dest, static_cast<std::size_t>(dest_size), "NATIVE:%s", src);
    }
    return dest;
}

const char* mock_debug_name(vise_vfs::FiDeviceObject*) {
    return "Local";
}

uint64_t mock_stub_slot(vise_vfs::FiDeviceObject*) {
    return 0u;
}

void mock_redirect_log(const char* vfs, const char* local, void*) {
    g_mock.last_log_vfs = vfs ? vfs : "";
    g_mock.last_log_local = local ? local : "";
    ++g_mock.redirect_log_calls;
}

void test_loose_device_vtable_routing() {
    g_mock = {};

    std::array<void*, vise_vfs::kFiDeviceVtableSlotCount> local_vt{};
    local_vt.fill(reinterpret_cast<void*>(&mock_stub_slot));
    local_vt[vise_vfs::fi_slot::kOpenEx]        = reinterpret_cast<void*>(&mock_open_ex);
    local_vt[vise_vfs::fi_slot::kOpenBulk]      = reinterpret_cast<void*>(&mock_open_bulk);
    local_vt[vise_vfs::fi_slot::kRead]          = reinterpret_cast<void*>(&mock_read);
    local_vt[vise_vfs::fi_slot::kRename]        = reinterpret_cast<void*>(&mock_rename);
    local_vt[vise_vfs::fi_slot::kGetFileSize]   = reinterpret_cast<void*>(&mock_get_file_size);
    local_vt[vise_vfs::fi_slot::kFixRelativeName] = reinterpret_cast<void*>(&mock_fix_relative_name);
    local_vt[vise_vfs::fi_slot::kGetAttributes]   = reinterpret_cast<void*>(&mock_get_attributes);
    local_vt[vise_vfs::fi_slot::kGetDebugName]    = reinterpret_cast<void*>(&mock_debug_name);

    vise_vfs::FiDeviceObject mock_local{local_vt.data()};

    vise_vfs::VfsIndex index;
    check(index.insert_override("common:/data/handling.meta", "F:/mods/common/data/handling.meta"),
          "insert synthetic override 1");
    check(index.insert_override("common:/data/handling.bak", "F:/mods/common/data/handling.bak"),
          "insert synthetic override 2");

    vise_vfs::LooseFileDevice loose;
    check(loose.bind(&mock_local, &index, &mock_redirect_log, nullptr),
          "LooseFileDevice::bind succeeded");

    auto* dev = loose.as_device();
    check(dev != nullptr && dev->vtable != nullptr, "wrapped device has valid vtable");

    // Debug name returns "ViseVfs"
    using DebugNameFn = const char* (*)(vise_vfs::FiDeviceObject*);
    auto get_name = reinterpret_cast<DebugNameFn>(dev->vtable[vise_vfs::fi_slot::kGetDebugName]);
    check(std::strcmp(get_name(dev), "ViseVfs") == 0, "GetDebugName returns ViseVfs");

    // GetAttributes rewrites path
    using GetAttrFn = uint32_t (*)(vise_vfs::FiDeviceObject*, const char*);
    auto get_attr = reinterpret_cast<GetAttrFn>(dev->vtable[vise_vfs::fi_slot::kGetAttributes]);
    check(get_attr(dev, "COMMON:\\data\\handling.meta") == 0x20u &&
              g_mock.last_attr_path == "F:/mods/common/data/handling.meta",
          "GetAttributes rewrote VFS path to local override");

    // OpenEx rewrites path + invokes redirect logger
    using OpenExFn = uint64_t (*)(vise_vfs::FiDeviceObject*, const char*, uint8_t, uint32_t, uint32_t);
    auto open_ex = reinterpret_cast<OpenExFn>(dev->vtable[vise_vfs::fi_slot::kOpenEx]);
    const uint64_t handle = open_ex(dev, "common:/data/handling.meta", 1u, 3u, 0x80u);
    check(handle == 0x1234u &&
              g_mock.last_open_path == "F:/mods/common/data/handling.meta" &&
              g_mock.redirect_log_calls == 1 &&
              g_mock.last_log_vfs == "common:/data/handling.meta",
          "OpenEx rewrote path and fired redirect log callback");

    // Handle-based Read inherits mock_read directly!
    using ReadFn = int32_t (*)(vise_vfs::FiDeviceObject*, uint64_t, void*, int32_t);
    auto read_fn = reinterpret_cast<ReadFn>(dev->vtable[vise_vfs::fi_slot::kRead]);
    check(dev->vtable[vise_vfs::fi_slot::kRead] == local_vt[vise_vfs::fi_slot::kRead] &&
              read_fn(dev, handle, nullptr, 512) == 512 &&
              g_mock.handle_read_calls == 1u,
          "Read slot inherited verbatim from fiDeviceLocal");

    // OpenBulk rewrites path
    using OpenBulkFn = uint64_t (*)(vise_vfs::FiDeviceObject*, const char*, uint64_t*);
    auto open_bulk = reinterpret_cast<OpenBulkFn>(dev->vtable[vise_vfs::fi_slot::kOpenBulk]);
    uint64_t ptr = 99u;
    check(open_bulk(dev, "common:/data/handling.meta", &ptr) == 0x5678u &&
              ptr == 0u &&
              g_mock.last_bulk_path == "F:/mods/common/data/handling.meta",
          "OpenBulk rewrote path cleanly");

    // Rename rewrites both source and destination paths
    using RenameFn = uint8_t (*)(vise_vfs::FiDeviceObject*, const char*, const char*);
    auto rename_fn = reinterpret_cast<RenameFn>(dev->vtable[vise_vfs::fi_slot::kRename]);
    check(rename_fn(dev, "common:/data/handling.meta", "common:/data/handling.bak") == 1u &&
              g_mock.last_rename_from == "F:/mods/common/data/handling.meta" &&
              g_mock.last_rename_to == "F:/mods/common/data/handling.bak",
          "Rename rewrote both paths");

    // FixRelativeName copies resolved local path into caller buffer
    using FixRelFn = const char* (*)(vise_vfs::FiDeviceObject*, char*, int32_t, const char*);
    auto fix_rel = reinterpret_cast<FixRelFn>(dev->vtable[vise_vfs::fi_slot::kFixRelativeName]);
    char dest[128]{};
    const char* fixed = fix_rel(dev, dest, static_cast<int32_t>(sizeof(dest)), "common:/data/handling.meta");
    check(fixed == dest && std::strcmp(dest, "F:/mods/common/data/handling.meta") == 0 &&
              g_mock.fix_rel_calls == 0u,
          "FixRelativeName wrote resolved local path directly for overridden file");
    const char* passthrough = fix_rel(dev, dest, static_cast<int32_t>(sizeof(dest)), "common:/data/unmodded.meta");
    check(passthrough == dest && std::strcmp(dest, "NATIVE:common:/data/unmodded.meta") == 0 &&
              g_mock.fix_rel_calls == 1u,
          "FixRelativeName delegates non-overridden path to native fiDeviceLocal");

    // GetFileSize rewrites path and passes through non-overridden path unchanged
    using GetSizeFn = uint64_t (*)(vise_vfs::FiDeviceObject*, const char*);
    auto get_size = reinterpret_cast<GetSizeFn>(dev->vtable[vise_vfs::fi_slot::kGetFileSize]);
    check(get_size(dev, "common:/data/handling.meta") == 4096u &&
              g_mock.last_size_path == "F:/mods/common/data/handling.meta",
          "GetFileSize rewrote overridden path");
    check(get_size(dev, "F:/raw/local.bin") == 4096u &&
              g_mock.last_size_path == "F:/raw/local.bin",
          "GetFileSize passed non-overridden local path through untouched");

    check(index.counters().device_calls_rewritten >= 6u,
          "device rewrite counter tracked all path rewrites");

    loose.unbind();
}

void test_stream_index_scan_and_lookup() {
    // Early addon/ parent directory matcher checks
    check(vise_vfs::is_early_addon_path("Z:\\g\\mods/stream\\fpv_models\\Addon\\fpv_whoop_c.zdr") &&
              vise_vfs::is_early_addon_path("mods/stream/x/addon/a.zdr") &&
              vise_vfs::is_early_addon_path("ADDON/prop_test.zdr") &&
              !vise_vfs::is_early_addon_path("C:\\addon\\mods\\stream\\fpv_models\\am_shop_fixings.ztyp") &&
              !vise_vfs::is_early_addon_path("mods/stream/myaddon/a.zdr") &&
              !vise_vfs::is_early_addon_path("mods/stream/addon_extra/a.zdr") &&
              !vise_vfs::is_early_addon_path("mods/stream/addon/") &&
              !vise_vfs::is_early_addon_path("addon.zdr") &&
              !vise_vfs::is_early_addon_path("\\a.zdr") &&
              !vise_vfs::is_early_addon_path(""),
          "is_early_addon_path matches only an immediate addon parent directory");

    // Path parser & ignored file checks
    std::string stem;
    std::string ext;
    check(vise_vfs::parse_stream_relative_path(std::filesystem::path("vehicles") / "Banshee.ZFT", stem, ext) &&
              stem == "banshee" && ext == "zft",
          "parse_stream_relative_path lowercases stem and ext without dot");
    check(vise_vfs::parse_stream_relative_path(std::filesystem::path("props.hi.ZDR"), stem, ext) &&
              stem == "props.hi" && ext == "zdr",
          "parse_stream_relative_path handles multi-dot stems");
    uint64_t number = 0u;
    check(vise_vfs::parse_entry_number_stem("0xeee9f6b752ffb582", number) && number == 0xeee9f6b752ffb582ull,
          "parse_entry_number_stem reads 0x and 16 hex digits");
    check(!vise_vfs::parse_entry_number_stem("eee9f6b752ffb582", number) &&
              !vise_vfs::parse_entry_number_stem("0xeee9f6b752ffb58", number) &&
              !vise_vfs::parse_entry_number_stem("0xeee9f6b752ffb5829", number) &&
              !vise_vfs::parse_entry_number_stem("0xeee9f6b752ffb58g", number) &&
              !vise_vfs::parse_entry_number_stem("0x0000000000000000", number) &&
              !vise_vfs::parse_entry_number_stem("banshee", number) && number == 0u,
          "parse_entry_number_stem leaves other names alone");
    check(!vise_vfs::parse_stream_relative_path(std::filesystem::path("..") / "escape.zft", stem, ext),
          "parse_stream_relative_path rejects .. traversal");
    check(!vise_vfs::parse_stream_relative_path(std::filesystem::path("vehicles") / ".." / "bad.zft", stem, ext),
          "parse_stream_relative_path rejects nested .. traversal");
    check(!vise_vfs::parse_stream_relative_path(std::filesystem::path(".hidden"), stem, ext),
          "parse_stream_relative_path rejects empty stem");
    check(!vise_vfs::parse_stream_relative_path(std::filesystem::path("README"), stem, ext),
          "parse_stream_relative_path rejects extensionless file");
    check(vise_vfs::is_ignored_stream_file("README", "txt"), "ignores README.txt");
    check(vise_vfs::is_ignored_stream_file("notes", ".MD"), "ignores .md");
    check(vise_vfs::is_ignored_stream_file("settings", "ini"), "ignores .ini");
    check(vise_vfs::is_ignored_stream_file("README", ""), "ignores extensionless README");
    check(!vise_vfs::is_ignored_stream_file("banshee", "zft"), "does not ignore .zft");

    // Recursive scan of a temporary mods/stream/ directory
    const auto tmp = std::filesystem::temp_directory_path() / "vise_vfs_unit_stream_test";
    const auto external_target = std::filesystem::temp_directory_path() / "vise_vfs_unit_stream_ext.zft";
    std::error_code ec;
    std::filesystem::remove_all(tmp, ec);
    std::filesystem::remove(external_target, ec);

    std::filesystem::create_directories(tmp / "vehicles", ec);
    std::filesystem::create_directories(tmp / "weapons" / "rifles", ec);

    {
        std::ofstream(tmp / "README.txt") << "Layer 2 stream folder readme\n";
        std::ofstream(tmp / "README") << "extensionless readme\n";
        std::ofstream(tmp / "vehicles" / "notes.md") << "# ignored markdown\n";
        std::ofstream(tmp / "vehicles" / "overrides.ini") << "[ignored]\n";
        std::ofstream(tmp / "vehicles" / "Banshee.ZFT") << "RSC8_BANSHEE";
        std::ofstream(tmp / "vehicles" / "banshee.ztd") << "RSC8_BANSHEE_TEX";
        std::ofstream(tmp / "weapons" / "rifles" / "w_ar_carbine.zdr") << "RSC8_CARBINE";
        std::ofstream(external_target) << "EXTERNAL_SYMLINK_TARGET";
    }

    // Attempt symlink creation (may be unprivileged on Windows; verify if supported)
    std::error_code sym_ec;
    std::filesystem::create_symlink(external_target, tmp / "vehicles" / "linked_car.zft", sym_ec);
    const bool symlink_created = !sym_ec;

    vise_vfs::StreamIndex index;
    const auto stats = index.scan(tmp, 1024u);
    check(stats.root_exists, "stream scan found root");
    check(stats.file_count == 3u, "stream scan indexed 3 streaming assets (ignoring README/md/ini)");
    check(stats.skipped_ignored == 4u, "stream scan counted 4 ignored files");
    if (symlink_created) {
        check(stats.skipped_symlinks == 1u, "stream scan rejected symlink for safety");
    }

    // Reject traversal, ignored extensions, and overlong paths in add_entry
    check(!index.add_entry("C:/mods/stream/../escape.zft", "escape", "zft"),
          "StreamIndex::add_entry rejects .. traversal");
    check(!index.add_entry("C:/mods/stream/README.txt", "README", "txt"),
          "StreamIndex::add_entry rejects ignored README.txt");
    check(!index.add_entry(std::string(vise_vfs::kStreamMaxPathBytes + 5u, 'a'), "long", "zft"),
          "StreamIndex::add_entry rejects overlong path");

    // Bind entries and verify O(1) lookup by (typeId, hash32) and (typeId, hash64)
    const auto entries = index.snapshot_entries();
    check(entries.size() == 3u, "snapshot_entries returned 3 entries");

    std::size_t idx_zft = entries.size();
    std::size_t idx_ztd = entries.size();
    std::size_t idx_zdr = entries.size();
    for (std::size_t i = 0u; i < entries.size(); ++i) {
        if (entries[i].stem == "banshee" && entries[i].ext == "zft") {
            idx_zft = i;
        } else if (entries[i].stem == "banshee" && entries[i].ext == "ztd") {
            idx_ztd = i;
        } else if (entries[i].stem == "w_ar_carbine" && entries[i].ext == "zdr") {
            idx_zdr = i;
        }
    }
    check(idx_zft < entries.size() && idx_ztd < entries.size() && idx_zdr < entries.size(),
          "parsed lowercase stems and extensions for all 3 scanned stream files");

    check(index.bind_entry(idx_zft, 10u, 7u, 0x11223344u, 0xAAAABBBBCCCCDDDDULL, true),
          "bind_entry succeeded for banshee.zft");
    check(index.bind_entry(idx_ztd, 11u, 8u, 0x55667788u, 0ULL, true),
          "bind_entry succeeded for banshee.ztd (hash32-only)");
    check(index.bind_entry(idx_zdr, 12u, 9u, 0u, 0x123456789ABCDEF0ULL, false),
          "bind_entry succeeded for w_ar_carbine.zdr (hash64-only)");
    check(index.has_bound_entries(), "has_bound_entries is true after binding");

    uint16_t raw_idx = vise_vfs::kInvalidRawEntryIndex;
    std::size_t entry_idx = 999u;
    check(index.lookup_by_hash32(7u, 0x11223344u, &raw_idx, &entry_idx) &&
              raw_idx == 10u && entry_idx == idx_zft,
          "lookup_by_hash32 matches (typeId=7, hash32)");
    check(!index.lookup_by_hash32(8u, 0x11223344u, &raw_idx, &entry_idx),
          "lookup_by_hash32 rejects mismatched typeId");

    check(index.lookup_by_hash64(7u, 0xAAAABBBBCCCCDDDDULL, &raw_idx, &entry_idx) &&
              raw_idx == 10u && entry_idx == idx_zft,
          "lookup_by_hash64 matches (typeId=7, hash64)");
    check(index.lookup_by_hash64(9u, 0x123456789ABCDEF0ULL, &raw_idx, &entry_idx) &&
              raw_idx == 12u && entry_idx == idx_zdr,
          "lookup_by_hash64 matches hash64-only entry");

    // Combined lookup_override: prefers hash64, falls back to hash32
    std::string matched_path;
    check(index.lookup_override(8u, 0x55667788u, 0xDEADBEEFCAFEBABEULL, &raw_idx, &entry_idx, &matched_path) &&
              raw_idx == 11u && entry_idx == idx_ztd && matched_path.find("banshee.ztd") != std::string::npos,
          "lookup_override falls back to hash32 when hash64 misses");

    // Disabled index suppresses all lookups cleanly
    index.set_enabled(false);
    check(!index.lookup_by_hash32(7u, 0x11223344u), "disabled StreamIndex suppresses lookup_by_hash32");
    check(!index.lookup_by_hash64(7u, 0xAAAABBBBCCCCDDDDULL), "disabled StreamIndex suppresses lookup_by_hash64");
    check(!index.lookup_override(7u, 0x11223344u, 0xAAAABBBBCCCCDDDDULL), "disabled StreamIndex suppresses lookup_override");
    index.set_enabled(true);

    std::filesystem::remove_all(tmp, ec);
    std::filesystem::remove(external_target, ec);
}

class MockStreamBackend final : public vise_vfs::IStreamBackend {
public:
    struct RawBindSpec {
        uint16_t raw_idx = vise_vfs::kInvalidRawEntryIndex;
        vise_vfs::StreamAssetMeta meta{};
    };

    struct ExistingSlotSpec {
        bool module_ready = true;
        uint32_t local_idx = vise_vfs::kInvalidLocalSlot;
        uint32_t str_index = vise_vfs::kInvalidStrIndex;
        bool loaded = false;
    };

    struct ReplaceCall {
        uint32_t str_index = 0u;
        uint32_t raw_handle = 0u;
        bool is_resource = false;
    };

    std::unordered_map<std::string, RawBindSpec> raw_files{};
    std::unordered_map<uint32_t, vise_vfs::StreamAssetMeta> rpf_assets{};
    std::unordered_map<uint64_t, ExistingSlotSpec> existing_slots{};
    std::map<std::pair<uint32_t, uint64_t>, ExistingSlotSpec> existing_slots_64{};

    std::vector<uint32_t> registered_handles{};
    std::vector<uint32_t> map_types_requests{};
    std::size_t registrations_at_request = 0u;
    vise_vfs::MapTypesRequestResult map_types_result = vise_vfs::MapTypesRequestResult::Requested;
    std::vector<uint64_t> slot_lookups{};
    std::vector<ReplaceCall> replace_calls{};
    uint32_t next_str_index = 5000u;
    bool fail_next_register = false;

    static uint64_t slot_key(uint32_t type_id, uint32_t hash32) noexcept {
        return (static_cast<uint64_t>(type_id) << 32u) | static_cast<uint64_t>(hash32);
    }

    uint16_t bind_raw_file(const char* local_utf8_path,
                           vise_vfs::StreamAssetMeta& out_meta) override {
        const auto it = raw_files.find(local_utf8_path ? local_utf8_path : "");
        if (it == raw_files.end()) {
            out_meta = {};
            return vise_vfs::kInvalidRawEntryIndex;
        }
        out_meta = it->second.meta;
        return it->second.raw_idx;
    }

    bool query_collection_asset(uint32_t handle,
                                vise_vfs::StreamAssetMeta& out_meta) override {
        const auto it = rpf_assets.find(handle);
        if (it == rpf_assets.end()) {
            out_meta = {};
            return false;
        }
        out_meta = it->second;
        return true;
    }

    bool call_register_streaming_file(uint32_t handle,
                                      uint32_t& out_str_index) override {
        registered_handles.push_back(handle);
        if (fail_next_register) {
            fail_next_register = false;
            out_str_index = vise_vfs::kInvalidStrIndex;
            return false;
        }
        out_str_index = next_str_index++;
        return true;
    }

    bool find_existing_slot(uint32_t file_type_id,
                            uint32_t hash32,
                            uint64_t hash64,
                            uint32_t& out_local_idx,
                            uint32_t& out_str_index) override {
        if (hash32 == 0u && hash64 != 0u) {
            const auto it64 = existing_slots_64.find({file_type_id, hash64});
            if (it64 == existing_slots_64.end()) {
                out_local_idx = vise_vfs::kInvalidLocalSlot;
                out_str_index = vise_vfs::kInvalidStrIndex;
                return true;
            }
            if (!it64->second.module_ready) {
                return false;
            }
            out_local_idx = it64->second.local_idx;
            out_str_index = it64->second.str_index;
            return true;
        }
        const auto key = slot_key(file_type_id, hash32);
        slot_lookups.push_back(key);
        const auto it = existing_slots.find(key);
        if (it == existing_slots.end()) {
            out_local_idx = vise_vfs::kInvalidLocalSlot;
            out_str_index = vise_vfs::kInvalidStrIndex;
            return true; // module ready, slot miss -> brand-new add-on
        }
        if (!it->second.module_ready) {
            return false; // module not initialized yet -> keep BoundToRaw
        }
        out_local_idx = it->second.local_idx;
        out_str_index = it->second.str_index;
        return true;
    }

    vise_vfs::MapTypesRequestResult request_map_types(uint32_t str_index) override {
        map_types_requests.push_back(str_index);
        registrations_at_request = registered_handles.size();
        return map_types_result;
    }

    bool is_loaded(uint32_t str_index) override {
        for (const auto& [k, spec] : existing_slots) {
            (void)k;
            if (spec.str_index == str_index) {
                return spec.loaded;
            }
        }
        for (const auto& [k, spec] : existing_slots_64) {
            (void)k;
            if (spec.str_index == str_index) {
                return spec.loaded;
            }
        }
        return false;
    }

    void replace_object_handle(uint32_t str_index,
                               uint32_t raw_handle,
                               bool is_resource) override {
        replace_calls.push_back(ReplaceCall{str_index, raw_handle, is_resource});
    }
};

void mock_stream_log_collector(vise_vfs::StreamEventKind kind,
                               const char* /*asset_path*/,
                               const char* /*detail*/,
                               void* user) {
    auto* events = static_cast<std::vector<vise_vfs::StreamEventKind>*>(user);
    if (events != nullptr) {
        events->push_back(kind);
    }
}

void test_stream_router_scenarios() {
    vise_vfs::StreamIndex index;
    MockStreamBackend backend;
    std::vector<vise_vfs::StreamEventKind> events;

    // 5 synthetic entries covering every Layer 2 outcome:
    //   0: boot-time RPF mount intercept
    //   1: brand-new add-on registration (FindSlotFromHashKey miss)
    //   2: safe late replacement (existing slot && !IsLoaded)
    //   3: safe SkippedLoaded (existing slot && IsLoaded)
    //   4: unknown file failing RawStreamer::GetEntryIndex
    std::size_t idx_mount = 0u;
    std::size_t idx_addon = 0u;
    std::size_t idx_late = 0u;
    std::size_t idx_loaded = 0u;
    std::size_t idx_bad = 0u;

    check(index.add_entry("F:/mods/stream/mount_car.zft", "mount_car", "zft", 2048u, &idx_mount),
          "add mount_car.zft");
    check(index.add_entry("F:/mods/stream/addon_car.zft", "addon_car", "zft", 4096u, &idx_addon),
          "add addon_car.zft");
    check(index.add_entry("F:/mods/stream/late_tex.ztd", "late_tex", "ztd", 1024u, &idx_late),
          "add late_tex.ztd");
    check(index.add_entry("F:/mods/stream/resident_ped.zdd", "resident_ped", "zdd", 8192u, &idx_loaded),
          "add resident_ped.zdd");
    check(index.add_entry("F:/mods/stream/unknown.foo", "unknown", "foo", 64u, &idx_bad),
          "add unknown.foo");

    backend.raw_files["F:/mods/stream/mount_car.zft"]    = {101u, {7u, 0x1001u, 0xA001ULL, true}};
    backend.raw_files["F:/mods/stream/addon_car.zft"]    = {102u, {7u, 0x2002u, 0xA002ULL, true}};
    backend.raw_files["F:/mods/stream/late_tex.ztd"]     = {103u, {8u, 0x3003u, 0xA003ULL, true}};
    backend.raw_files["F:/mods/stream/resident_ped.zdd"] = {104u, {9u, 0x4004u, 0xA004ULL, false}};
    // unknown.foo intentionally omitted from raw_files -> returns kInvalidRawEntryIndex

    // RPF handles (collectionId != 0)
    constexpr uint32_t kRpfMountCarHandle = (3u << 16u) | 42u;
    constexpr uint32_t kRpfUnmoddedHandle = (3u << 16u) | 99u;
    backend.rpf_assets[kRpfMountCarHandle] = {7u, 0x1001u, 0xA001ULL, true};
    backend.rpf_assets[kRpfUnmoddedHandle] = {7u, 0x9999u, 0xF999ULL, true};

    // Existing slot setup for sync_pending():
    // - addon_car initially module_ready=false to test retry, then flipped to true (miss -> RegisterAddon)
    backend.existing_slots[MockStreamBackend::slot_key(7u, 0x2002u)] = {
        false, vise_vfs::kInvalidLocalSlot, vise_vfs::kInvalidStrIndex, false};
    // - late_tex exists in module 8, str_index=777, NOT loaded -> ReplaceLate
    backend.existing_slots[MockStreamBackend::slot_key(8u, 0x3003u)] = {true, 55u, 777u, false};
    // - resident_ped exists in module 9, str_index=888, ALREADY loaded -> SkipLoaded
    backend.existing_slots[MockStreamBackend::slot_key(9u, 0x4004u)] = {true, 66u, 888u, true};

    vise_vfs::StreamRouter router(&index, &backend, &mock_stream_log_collector, &events);

    // Step 1: bind_pending()
    std::size_t bind_failures = 0u;
    const std::size_t bound = router.bind_pending(&bind_failures);
    check(bound == 4u && bind_failures == 1u,
          "bind_pending bound 4 valid entries and recorded 1 failure");

    vise_vfs::StreamEntry e{};
    check(index.get_entry(idx_bad, e) && e.state == vise_vfs::StreamEntryState::Failed,
          "unknown.foo marked Failed on bind failure");

    // Step 2: (a) Boot-time RPF handle swap to RawStreamer collection 0
    uint32_t mount_str_idx = vise_vfs::kInvalidStrIndex;
    check(router.on_register_streaming_file(kRpfMountCarHandle, mount_str_idx) &&
              mount_str_idx == 5000u &&
              backend.registered_handles.size() == 1u &&
              backend.registered_handles.back() == 101u,
          "(a) boot-time mount intercept swapped RPF handle to RawStreamer collection 0 (rawIdx=101)");
    check(index.get_entry(idx_mount, e) &&
              e.state == vise_vfs::StreamEntryState::InterceptedAtMount &&
              e.str_index == 5000u,
          "mount_car.zft transitioned to InterceptedAtMount with assigned str_index");

    // Non-overridden RPF handle passes through unchanged
    uint32_t unmodded_str_idx = vise_vfs::kInvalidStrIndex;
    check(router.on_register_streaming_file(kRpfUnmoddedHandle, unmodded_str_idx) &&
              backend.registered_handles.back() == kRpfUnmoddedHandle,
          "non-overridden RPF handle passed through untouched");

    // Collection-0 handle passes through untouched
    uint32_t raw_pass_str_idx = vise_vfs::kInvalidStrIndex;
    check(router.on_register_streaming_file(250u, raw_pass_str_idx) &&
              backend.registered_handles.back() == 250u,
          "collection 0 RawStreamer handle passed through untouched");

    // Step 3: First sync_pending() -> late_tex replaced, resident_ped skipped, addon_car deferred (module not ready)
    const auto sync1 = router.sync_pending();
    check(sync1.addons_registered == 0u &&
              sync1.late_replacements == 1u &&
              sync1.skipped_loaded == 1u &&
              sync1.failures == 0u &&
              sync1.not_ready == 1u,
          "first sync_pending executed 1 late replacement, 1 SkippedLoaded, deferred 1 not-ready addon");

    // Verify (c) Safe late replacement
    check(backend.replace_calls.size() == 1u &&
              backend.replace_calls[0].str_index == 777u &&
              backend.replace_calls[0].raw_handle == 103u &&
              backend.replace_calls[0].is_resource,
          "(c) late replacement called replace_object_handle with rawIdx=103 and is_resource=true");
    check(index.get_entry(idx_late, e) &&
              e.state == vise_vfs::StreamEntryState::ReplacedLate &&
              e.str_index == 777u,
          "late_tex.ztd marked ReplacedLate");

    // Verify (d) Safe SkippedLoaded (never mutated!)
    check(index.get_entry(idx_loaded, e) &&
              e.state == vise_vfs::StreamEntryState::SkippedLoaded &&
              e.str_index == 888u,
          "(d) resident_ped.zdd marked SkippedLoaded without mutating loaded slot");
    check(backend.replace_calls.size() == 1u,
          "replace_object_handle NOT called for already-loaded asset");

    // addon_car should still be BoundToRaw waiting for module init
    check(index.get_entry(idx_addon, e) && e.state == vise_vfs::StreamEntryState::BoundToRaw,
          "addon_car.zft remained BoundToRaw while module was not ready");

    // Step 4: Module becomes ready -> second sync_pending() registers brand-new add-on
    backend.existing_slots.erase(MockStreamBackend::slot_key(7u, 0x2002u));
    const auto sync2 = router.sync_pending();
    check(sync2.addons_registered == 1u &&
              sync2.late_replacements == 0u &&
              sync2.skipped_loaded == 0u &&
              sync2.failures == 0u &&
              sync2.not_ready == 0u,
          "(b) second sync_pending registered brand-new add-on when FindSlotFromHashKey missed");
    check(backend.registered_handles.back() == 102u,
          "add-on registration invoked original RegisterStreamingFile with rawIdx=102");
    check(index.get_entry(idx_addon, e) &&
              e.state == vise_vfs::StreamEntryState::RegisteredAddon &&
              e.str_index != vise_vfs::kInvalidStrIndex,
          "addon_car.zft transitioned to RegisteredAddon with assigned str_index");

    // Verify counters & state counts
    const auto cnt = index.counters();
    check(cnt.register_calls_seen == 3u &&
              cnt.mount_intercepts == 1u &&
              cnt.addons_registered == 1u &&
              cnt.late_replacements == 1u &&
              cnt.skipped_loaded == 1u &&
              cnt.bind_failures == 1u,
          "StreamCounters accurately tracked all Layer 2 events");

    const auto sc = index.state_counts();
    check(sc.total == 5u &&
              sc.pending == 0u &&
              sc.bound_to_raw == 0u &&
              sc.intercepted_at_mount == 1u &&
              sc.registered_addon == 1u &&
              sc.replaced_late == 1u &&
              sc.skipped_loaded == 1u &&
              sc.failed == 1u &&
              sc.active_bound() == 4u,
          "StreamStateCounts reflects final states of all 5 entries");
    check(events.size() >= 8u, "StreamLogFn received lifecycle events");
}

void test_numbered_stream_overrides() {
    using namespace vise_vfs;
    constexpr uint64_t number = 0xeee9f6b752ffb582ULL;
    constexpr uint32_t stock_handle = 0x00030010u;
    constexpr uint16_t raw = 42u;
    for (const auto type : {kDrawableType, kMapDataFileTypeId, kStaticBoundsFileTypeId}) {
        StreamAssetMeta stock{type, 123u, number, true, 0x2Fu};
        StreamAssetMeta loose{type, 456u, 789u, true, 0x2Fu};
        check(!matches_map_override(stock, loose), "ordinary names require matching live hashes");
        loose.hash64 = number;
        check(matches_map_override(stock, loose), "matching hash64 and RSC8 version accepted");
        ++loose.resource_version;
        check(!matches_map_override(stock, loose), "mismatched resource version rejected");
        stock.resource_version = loose.resource_version = 0x100u;
        check(!matches_map_override(stock, loose), "unknown versions rejected even when equal");
    }

    // A file named after an asset's number keeps the number for post-mount sync, is
    // never picked while an archive mounts, and never displaces a named override at mount.
    {
        StreamIndex numbered;
        std::size_t by_number = 0u;
        std::size_t by_name = 0u;
        check(numbered.add_entry("F:/mods/stream/0xeee9f6b752ffb582.zmt", "0xeee9f6b752ffb582", "zmt", 512u, &by_number) &&
                  numbered.bind_entry(by_number, 3u, 7u, 0u, number, true),
              "bind a file named after an asset's number");
        check(!numbered.lookup_override(7u, 0u, number) && !numbered.lookup_by_hash64(7u, number),
              "numbered file is not picked at mount");
        check(numbered.snapshot_entries()[by_number].hash64 == number &&
                  numbered.snapshot_entries()[by_number].state == StreamEntryState::BoundToRaw,
              "numbered file waits for the sync with its number");
        uint16_t raw_out = kInvalidRawEntryIndex;
        check(numbered.add_entry("F:/mods/stream/tile.zmt", "tile", "zmt", 512u, &by_name) &&
                  numbered.bind_entry(by_name, 4u, 7u, 0u, number, true) &&
                  numbered.bind_entry(by_number, 3u, 7u, 0u, number, true) &&
                  numbered.lookup_override(7u, 0u, number, &raw_out) && raw_out == 4u,
              "numbered file does not displace a named one at mount");
    }

    for (const bool drawable : {true, false}) {
        const auto type = drawable ? kDrawableType : 0x50u;
        const auto ext = drawable ? "zdr" : "zmt";
        const auto path = std::string("F:/mods/stream/0xeee9f6b752ffb582.") + ext;
        StreamIndex index;
        check(index.add_entry(path, "0xeee9f6b752ffb582", ext), "index numbered stream");
        index.set_enabled(true);
        MockStreamBackend backend;
        const StreamAssetMeta loose{type, 456u, 789u, true, 0x2Fu};
        backend.raw_files[path] = {raw, loose};
        backend.rpf_assets[raw] = loose;
        backend.rpf_assets[stock_handle] = {type, 123u, number, true, 0x2Fu};
        StreamRouter router(&index, &backend);
        check(router.sync_pending(true).addons_registered == 0u && backend.registered_handles.empty(),
              "number waits for stock mount");
        check(!index.lookup_override(type, loose.hash32, loose.hash64) &&
                  !index.lookup_override(type, 0u, number),
              "numbered file stays out of mount lookup");
        uint32_t slot = kInvalidStrIndex;
        check(router.on_register_streaming_file(stock_handle, slot) &&
                  backend.registered_handles.back() == stock_handle,
              "stock asset mounts under its real key before numbered replacement");
        backend.existing_slots_64[{type, number}] = {true, 17u, slot, false};
        const auto sync = router.sync_pending();
        check(sync.late_replacements == 1u &&
                  backend.replace_calls.size() == 1u &&
                  backend.replace_calls.front().str_index == slot &&
                  backend.replace_calls.front().raw_handle == raw &&
                  index.snapshot_entries().front().state == StreamEntryState::ReplacedLate,
              "numbered drawable or layout replaces mounted stock slot during sync");
    }
}

void test_missing_entry_number() {
    using namespace vise_vfs;
    StreamIndex index;
    MockStreamBackend backend;
    StreamRouter router(&index, &backend);
    constexpr auto path = "F:/mods/stream/addon/0x0000000000000001.zmt";
    check(index.add_entry(path, "0x0000000000000001", "zmt"), "index missing number");
    index.set_enabled(true);
    backend.raw_files[path] = {42u, {0x50u, 456u, 789u, true, 0x2Fu}};
    check(router.sync_pending(true).failures == 0u &&
              index.snapshot_entries().front().state == StreamEntryState::BoundToRaw,
          "early miss leaves numbered file bound for mount");
    check(router.sync_pending().failures == 1u && backend.registered_handles.empty() &&
              index.snapshot_entries().front().state == StreamEntryState::Failed,
          "missing archive number never registers an addon");
}

void test_map_and_static_bounds_overrides() {
    using namespace vise_vfs;
    for (const uint32_t type_id : {kMapDataFileTypeId, kStaticBoundsFileTypeId}) {
        std::error_code ec;
        const auto tmp = std::filesystem::temp_directory_path() /
                         ("vise_vfs_map_override_" + std::to_string(type_id));
        std::filesystem::create_directories(tmp / "addon", ec);
        const auto file = tmp / "addon" / (type_id == kMapDataFileTypeId ? "tile.zmap" : "tile.zbn");
        {
            constexpr uint32_t version = 0x2Fu;
            constexpr uint32_t sys_size = 0x20u;
            std::vector<uint8_t> bytes(16u + sys_size, 0u);
            const uint32_t magic = kRsc8Magic;
            const uint32_t sys_flags = sys_size | ((version >> 4) & 0xFu);
            const uint32_t gfx_flags = version & 0xFu;
            const uint64_t name_hash = 0xF7FE3C8F0050D615ULL;
            std::memcpy(bytes.data(), &magic, 4u);
            std::memcpy(bytes.data() + 4u, &version, 4u);
            std::memcpy(bytes.data() + 8u, &sys_flags, 4u);
            std::memcpy(bytes.data() + 12u, &gfx_flags, 4u);
            std::memcpy(bytes.data() + 16u + 0x10u, &name_hash, 8u);
            std::ofstream(file, std::ios::binary).write(
                reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        }

        StreamIndex index;
        index.scan(tmp);
        index.set_enabled(true);
        const auto entries = index.snapshot_entries();
        check(entries.size() == 1u, "map override file is discovered under mods/stream");
        if (entries.size() != 1u) {
            std::filesystem::remove_all(tmp, ec);
            continue;
        }

        constexpr uint16_t loose_handle = 42u;
        constexpr uint32_t stock_handle = 0x00030010u;
        const StreamAssetMeta stock{type_id, 0x615B233Du, 0xF7FE3C8F0050D615ULL, true, 0x2Fu};
        MockStreamBackend backend;
        backend.raw_files[entries.front().local_utf8_path] = {loose_handle, stock};
        backend.rpf_assets[stock_handle] = stock;
        StreamRouter router(&index, &backend);

        router.register_addons_at_next_mount();
        uint32_t str_index = kInvalidStrIndex;
        check(router.on_register_streaming_file(stock_handle, str_index) &&
                  backend.registered_handles == std::vector<uint32_t>{stock_handle},
              "unknown loose descriptor leaves the stock mount in place without addon registration");

        const auto rejected_loose = [&](StreamAssetMeta loose) {
            backend.rpf_assets[loose_handle] = loose;
            return router.on_register_streaming_file(stock_handle, str_index) &&
                   backend.registered_handles.back() == stock_handle;
        };
        auto loose = stock;
        loose.hash64 ^= 1u;
        check(rejected_loose(loose), "map override rejects a match on just the 32-bit hash");
        loose = stock;
        loose.is_resource = false;
        check(rejected_loose(loose), "map override rejects non-RSC8 loose data");
        loose = stock;
        ++loose.resource_version;
        check(rejected_loose(loose), "map override keeps stock when the resource version differs");
        loose = stock;
        loose.file_type_id = kMapTypesFileTypeId;
        check(rejected_loose(loose), "map override keeps stock when the loose type differs");

        backend.existing_slots[MockStreamBackend::slot_key(type_id, stock.hash32)] =
            {true, 2u, 664u, false};
        check(router.sync_pending().late_replacements == 0u &&
                  backend.slot_lookups.empty() && backend.replace_calls.empty(),
              "map and static-bounds slots are never rebound by a late rescan");

        loose = stock;
        loose.hash32 = 0u;
        backend.rpf_assets[loose_handle] = loose;
        check(router.on_register_streaming_file(stock_handle, str_index) &&
                  backend.registered_handles.back() == loose_handle &&
                  index.snapshot_entries().front().state == StreamEntryState::InterceptedAtMount,
              "map override uses hash64 and matching RSC8 versions without requiring hash32");

        backend.fail_next_register = true;
        check(!router.on_register_streaming_file(stock_handle, str_index) &&
                  index.snapshot_entries().front().state == StreamEntryState::Failed &&
                  index.counters().mount_intercepts == 1u,
              "failed registration does not report a successful map override");
        const auto numbered = file.parent_path() / ("0xf7fe3c8f0050d615" + file.extension().string());
        std::filesystem::rename(file, numbered, ec);
        StreamIndex numbered_index;
        numbered_index.scan(tmp);
        numbered_index.set_enabled(true);
        const auto scanned = numbered_index.snapshot_entries();
        check(!ec && scanned.size() == 1u, "numbered map or bounds file discovered");
        if (!ec && scanned.size() == 1u) {
            StreamRouter numbered_router(&numbered_index, &backend);
            loose = stock;
            loose.hash64 ^= 1u;
            backend.raw_files[scanned.front().local_utf8_path] = {loose_handle, loose};
            backend.rpf_assets[loose_handle] = loose;
            std::size_t bind_failures = 0u;
            check(numbered_router.bind_pending(&bind_failures) == 0u &&
                      bind_failures == 1u &&
                      numbered_index.snapshot_entries().front().state == StreamEntryState::Failed,
                  "numbered map or bounds fails bind because maps and bounds are replaced by name only");
            check(numbered_router.on_register_streaming_file(stock_handle, str_index) &&
                      backend.registered_handles.back() == stock_handle,
                  "rejected numbered map or bounds leaves stock mount untouched");
        }
        std::filesystem::remove_all(tmp, ec);
    }
}

void test_addon_map_types_requests() {
    using vise_vfs::MapTypesRequestResult;
    using vise_vfs::StreamEntryState;
    constexpr auto type_id = vise_vfs::kMapTypesFileTypeId;
    constexpr auto root = "F:/mods/stream/addon/a_types.ztyp";
    constexpr auto drawable = "F:/mods/stream/addon/b_prop.zdr";
    constexpr auto stock = "F:/mods/stream/addon/c_stock.ztyp";
    constexpr auto rejected = "F:/mods/stream/addon/d_rejected.ztyp";
    constexpr auto failed = "F:/mods/stream/addon/e_failed.ztyp";

    vise_vfs::StreamIndex index;
    MockStreamBackend backend;
    std::vector<vise_vfs::StreamEventKind> events;
    vise_vfs::StreamRouter router(&index, &backend, &mock_stream_log_collector, &events);
    check(index.add_entry(root, "a_types", "ztyp"), "map types add-on indexed");
    check(index.add_entry(drawable, "b_prop", "zdr"), "companion drawable indexed");
    check(index.add_entry(stock, "c_stock", "ztyp"), "stock type override indexed");
    backend.raw_files[root] = {100u, {type_id, 0x100u, 0x100u, true}};
    backend.raw_files[drawable] = {101u, {2u, 0x101u, 0x101u, true}};
    backend.raw_files[stock] = {102u, {type_id, 0x102u, 0x102u, true}};
    backend.existing_slots[MockStreamBackend::slot_key(type_id, 0x102u)] = {true, 2u, 1234u, false};

    const auto early = router.sync_pending(true);
    check(early.addons_registered == 2u && backend.map_types_requests.empty(),
          "mount thread registers add-ons without requesting a permanent reference");
    check(index.state_counts().pending_map_types == 1u,
          "early map types registration schedules a title-thread request");
    backend.map_types_result = MapTypesRequestResult::NotReady;
    const auto first_tick = router.sync_pending();
    check(first_tick.not_ready == 1u && first_tick.late_replacements == 1u &&
              backend.map_types_requests == std::vector<uint32_t>{5000u},
          "title tick requests only the add-on MapTypes slot and retries if the manager is unready");
    check(index.state_counts().pending_map_types == 1u && backend.registrations_at_request == 2u,
          "companion drawable is already registered and unready request stays pending");

    backend.map_types_result = MapTypesRequestResult::Requested;
    (void)router.sync_pending();
    (void)router.sync_pending();
    check(backend.map_types_requests == std::vector<uint32_t>{5000u, 5000u} &&
              index.state_counts().pending_map_types == 0u && index.state_counts().registered_addon == 2u,
          "successful permanent request is recorded once");
    check(std::count(events.begin(), events.end(), vise_vfs::StreamEventKind::RequestedMapTypes) == 1,
          "successful request emits its own event");

    check(index.add_entry(rejected, "d_rejected", "ztyp"), "rejected map types indexed");
    backend.raw_files[rejected] = {103u, {type_id, 0x103u, 0x103u, true}};
    backend.next_str_index = vise_vfs::kGameInvalidStrIndex;
    const auto invalid = router.sync_pending();
    check(invalid.failures == 1u && invalid.addons_registered == 0u &&
              backend.map_types_requests.size() == 2u,
          "native invalid streaming index never becomes a map types request");

    check(index.add_entry(failed, "e_failed", "ztyp"), "failed map types indexed");
    backend.raw_files[failed] = {104u, {type_id, 0x104u, 0x104u, true}};
    backend.next_str_index = 6000u;
    backend.map_types_result = MapTypesRequestResult::Failed;
    const auto failure = router.sync_pending();
    (void)router.sync_pending();
    vise_vfs::StreamEntry entry{};
    check(failure.failures == 1u && failure.addons_registered == 1u &&
              backend.map_types_requests == std::vector<uint32_t>{5000u, 5000u, 6000u} &&
              index.get_entry(4u, entry) && entry.state == StreamEntryState::Failed,
          "title-thread registration requests immediately and does not retry failed native mutations");
}

void test_rescan_keeps_pending_map_types_request() {
    const auto root = std::filesystem::temp_directory_path() / "vise_vfs_unit_map_types_rescan";
    const auto file = root / "addon" / "custom.ztyp";
    std::filesystem::create_directories(file.parent_path());
    std::ofstream(file) << "RSC8";

    vise_vfs::StreamIndex index;
    check(index.scan(root, 8u).file_count == 1u, "rescan: one map type file indexed");
    check(index.bind_entry(0u, 32u, vise_vfs::kMapTypesFileTypeId, 17u, 17u, true),
          "rescan: type file bound to raw streamer");
    index.mark_entry_state(0u, vise_vfs::StreamEntryState::RegisteredAddon, 5000u);

    check(index.scan(root, 8u).file_count == 1u && index.state_counts().pending_map_types == 1u,
          "rescan: an unchanged type file retains its pending request");
    MockStreamBackend backend;
    vise_vfs::StreamRouter router(&index, &backend);
    (void)router.sync_pending();
    check(backend.map_types_requests == std::vector<uint32_t>{5000u} && backend.registered_handles.empty(),
          "rescan: the title thread requests the retained native slot");
    std::filesystem::remove(file);
    std::filesystem::remove(file.parent_path());
    std::filesystem::remove(root);
}

void test_early_addon_registration_and_not_ready_retry() {
    vise_vfs::StreamIndex index;
    MockStreamBackend backend;
    std::vector<vise_vfs::StreamEventKind> events;

    std::size_t idx_addon_ready = 0u;
    std::size_t idx_addon_delayed = 0u;
    std::size_t idx_addon_stock_slot = 0u;
    std::size_t idx_non_addon_new = 0u;
    std::size_t idx_non_addon_replace = 0u;

    check(index.add_entry("F:/mods/stream/fpv_models/Addon/fpv_whoop_c.zdr",
                          "fpv_whoop_c", "zdr", 2048u, &idx_addon_ready),
          "early_addon: add fpv_whoop_c.zdr under Addon/");
    check(index.add_entry("F:/mods/stream/fpv_models/addon/fpv_types.ztyp",
                          "fpv_types", "ztyp", 1024u, &idx_addon_delayed),
          "early_addon: add fpv_types.ztyp under addon/");
    check(index.add_entry("F:/mods/stream/fpv_models/addon/stock_collision.zdr",
                          "stock_collision", "zdr", 1024u, &idx_addon_stock_slot),
          "early_addon: add stock_collision.zdr under addon/");
    check(index.add_entry("F:/mods/stream/fpv_models/non_addon_new.zdr",
                          "non_addon_new", "zdr", 1024u, &idx_non_addon_new),
          "early_addon: add non_addon_new.zdr outside addon/");
    check(index.add_entry("F:/mods/stream/fpv_models/am_shop_fixings.ztyp",
                          "am_shop_fixings", "ztyp", 512u, &idx_non_addon_replace),
          "early_addon: add am_shop_fixings.ztyp outside addon/");

    backend.raw_files["F:/mods/stream/fpv_models/Addon/fpv_whoop_c.zdr"]     = {201u, {7u,  0x7001u, 0xB001ULL, true}};
    backend.raw_files["F:/mods/stream/fpv_models/addon/fpv_types.ztyp"]      = {202u, {12u, 0x7002u, 0xB002ULL, true}};
    backend.raw_files["F:/mods/stream/fpv_models/addon/stock_collision.zdr"] = {203u, {7u,  0x7003u, 0xB003ULL, true}};
    backend.raw_files["F:/mods/stream/fpv_models/non_addon_new.zdr"]         = {204u, {7u,  0x7004u, 0xB004ULL, true}};
    backend.raw_files["F:/mods/stream/fpv_models/am_shop_fixings.ztyp"]      = {205u, {12u, 0x7005u, 0xB005ULL, true}};

    // Module 12 for fpv_types.ztyp starts uninitialized (not ready); module 7 is ready.
    backend.existing_slots[MockStreamBackend::slot_key(12u, 0x7002u)] = {
        false, vise_vfs::kInvalidLocalSlot, vise_vfs::kInvalidStrIndex, false};
    // stock_collision.zdr lives inside addon/, but matches an existing unloaded stock slot -> must be skipped by early_addons_only!
    backend.existing_slots[MockStreamBackend::slot_key(7u, 0x7003u)] = {true, 19u, 910u, false};
    // am_shop_fixings.ztyp is a stock type file mounted from an RPF archive.
    constexpr uint32_t kRpfStockZtypHandle = (2u << 16u) | 15u;
    constexpr uint32_t kRpfOtherHandle1    = (2u << 16u) | 16u;
    constexpr uint32_t kRpfOtherHandle2    = (2u << 16u) | 17u;
    backend.rpf_assets[kRpfStockZtypHandle] = {12u, 0x7005u, 0xB005ULL, true};
    backend.rpf_assets[kRpfOtherHandle1]    = {7u,  0x9901u, 0xF901ULL, true};
    backend.rpf_assets[kRpfOtherHandle2]    = {7u,  0x9902u, 0xF902ULL, true};

    vise_vfs::StreamRouter router(&index, &backend, &mock_stream_log_collector, &events);
    check(router.bind_pending() == 5u, "early_addon: pre-bound all 5 stream entries");

    router.register_addons_at_next_mount();
    check(router.early_addons_armed(), "early_addon: armed before first mount call");

    // 1st mount call: registers ready addon (fpv_whoop_c.zdr, rawIdx=201) BEFORE stock archive entry,
    // skips non-addon entries and stock-slot-colliding addon entry, sees fpv_types.ztyp not_ready=1, and re-arms!
    uint32_t out_idx = vise_vfs::kInvalidStrIndex;
    check(router.on_register_streaming_file(kRpfOtherHandle1, out_idx),
          "early_addon: 1st mount call succeeded");
    check(router.early_addons_armed(),
          "early_addon: re-armed automatically because module 12 reported not_ready > 0");
    check(backend.registered_handles.size() == 2u &&
              backend.registered_handles[0] == 201u &&
              backend.registered_handles[1] == kRpfOtherHandle1,
          "early_addon: ready addon rawIdx=201 registered ahead of first RPF handle");
    check(backend.replace_calls.empty(),
          "early_addon: early_addons_only never mutates existing stock slots");

    vise_vfs::StreamEntry e{};
    check(index.get_entry(idx_addon_ready, e) &&
              e.state == vise_vfs::StreamEntryState::RegisteredAddon,
          "early_addon: fpv_whoop_c.zdr transitioned to RegisteredAddon");
    check(index.get_entry(idx_addon_delayed, e) &&
              e.state == vise_vfs::StreamEntryState::BoundToRaw,
          "early_addon: not-ready fpv_types.ztyp stayed BoundToRaw for retry");
    check(index.get_entry(idx_addon_stock_slot, e) &&
              e.state == vise_vfs::StreamEntryState::BoundToRaw,
          "early_addon: stock-colliding addon/ file left BoundToRaw for tick sync");
    check(index.get_entry(idx_non_addon_new, e) &&
              e.state == vise_vfs::StreamEntryState::BoundToRaw,
          "early_addon: non-addon new asset left BoundToRaw for tick sync");

    // The next mount retries only the entry with an unavailable module.
    backend.slot_lookups.clear();
    check(router.on_register_streaming_file(kRpfOtherHandle2, out_idx),
          "early_addon: 2nd mount call succeeded while module 12 still not ready");
    check(router.early_addons_armed(),
          "early_addon: remains armed while module 12 is still not ready");
    check(backend.registered_handles.size() == 3u &&
              backend.registered_handles[2] == kRpfOtherHandle2,
          "early_addon: already-registered addon was not registered twice");
    check(backend.slot_lookups.size() == 1u &&
              backend.slot_lookups.front() == MockStreamBackend::slot_key(12u, 0x7002u),
          "early_addon: later mount queried only the unresolved addon");

    // Module 12 becomes ready! Next mount call registers fpv_types.ztyp (rawIdx=202) AND intercepts stock am_shop_fixings.ztyp (rawIdx=205), then disarms!
    backend.existing_slots.erase(MockStreamBackend::slot_key(12u, 0x7002u));
    check(router.on_register_streaming_file(kRpfStockZtypHandle, out_idx),
          "early_addon: 3rd mount call succeeded once module 12 initialized");
    check(!router.early_addons_armed(),
          "early_addon: disarmed cleanly once all early addon/ modules were ready");
    check(backend.registered_handles.size() == 5u &&
              backend.registered_handles[3] == 202u &&
              backend.registered_handles[4] == 205u,
          "early_addon: delayed addon rawIdx=202 registered before stock ztyp mount intercept rawIdx=205");
    check(index.get_entry(idx_addon_delayed, e) &&
              e.state == vise_vfs::StreamEntryState::RegisteredAddon,
          "early_addon: fpv_types.ztyp transitioned to RegisteredAddon on retry");
    check(index.get_entry(idx_non_addon_replace, e) &&
              e.state == vise_vfs::StreamEntryState::InterceptedAtMount,
          "early_addon: stock ztyp outside addon/ intercepted at mount normally");

    // Later main-thread tick sync (early_addons_only=false) reconciles remaining non-addon & stock-colliding entries
    const auto tick_sync = router.sync_pending(false);
    check(tick_sync.addons_registered == 1u &&
              tick_sync.late_replacements == 1u &&
              tick_sync.not_ready == 0u &&
              tick_sync.failures == 0u,
          "early_addon: later full sync_pending registered non-addon new asset and late-replaced stock-colliding addon/ file");
    check(index.get_entry(idx_addon_stock_slot, e) &&
              e.state == vise_vfs::StreamEntryState::ReplacedLate,
          "early_addon: stock_collision.zdr replaced safely on full tick sync");
    check(index.get_entry(idx_non_addon_new, e) &&
              e.state == vise_vfs::StreamEntryState::RegisteredAddon,
          "early_addon: non_addon_new.zdr registered on full tick sync");
}

void test_layer1_excludes_stream_and_layer2_rsc8_safety() {
    const auto tmp = std::filesystem::temp_directory_path() / "vise_vfs_layer_isolation_test";
    std::error_code ec;
    std::filesystem::remove_all(tmp, ec);

    // Populate both Layer 1 mounts and nested Layer 2 mods/stream/ subfolders
    std::filesystem::create_directories(tmp / "common" / "data", ec);
    std::filesystem::create_directories(tmp / "platform" / "levels", ec);
    std::filesystem::create_directories(tmp / "stream" / "vehicles" / "super", ec);
    std::filesystem::create_directories(tmp / "stream" / "weapons" / "rifles" / "hd", ec);

    auto write_rsc8 = [](const std::filesystem::path& p, const char* tag) {
        std::ofstream out(p, std::ios::binary);
        const std::array<uint8_t, 16u> hdr = {
            0x52u, 0x53u, 0x43u, 0x38u, // "RSC8" (kRsc8Magic)
            0x01u, 0x00u, 0x00u, 0x00u,
            0x00u, 0x10u, 0x00u, 0x00u,
            0x00u, 0x00u, 0x00u, 0x00u,
        };
        out.write(reinterpret_cast<const char*>(hdr.data()), static_cast<std::streamsize>(hdr.size()));
        out << tag;
    };

    {
        std::ofstream(tmp / "common" / "data" / "handling.meta") << "<CHandlingDataMgr/>";
        std::ofstream(tmp / "platform" / "levels" / "zone.ymap") << "<CMapData/>";
        // Valid RSC8 assets inside mods/stream/ (top-level + deeply nested subfolders)
        write_rsc8(tmp / "stream" / "top_prop.zdr", "TOP_PROP");
        write_rsc8(tmp / "stream" / "vehicles" / "super" / "tempesta.zft", "TEMPESTA_FRAG");
        write_rsc8(tmp / "stream" / "weapons" / "rifles" / "hd" / "duke556.ztd", "DUKE_TEX");
        // Ignored documentation & config files inside mods/stream/
        std::ofstream(tmp / "stream" / "README.txt") << "docs\n";
        std::ofstream(tmp / "stream" / "vehicles" / "super" / "install.md") << "# install\n";
        std::ofstream(tmp / "stream" / "weapons" / "rifles" / "hd" / "pack.ini") << "[pack]\n";
    }

    // Layer 1 VfsIndex MUST strictly exclude mods/stream/* (including all nested subfolders!)
    vise_vfs::VfsIndex l1;
    const auto l1_stats = l1.scan(tmp, 1024u, true);
    check(l1_stats.root_exists, "Layer 1 scan found mods root");
    check(l1_stats.file_count == 2u, "Layer 1 indexed only the 2 non-stream loose overrides");
    check(l1_stats.mount_count == 2u, "Layer 1 discovered only common & platform mounts (never stream)");
    for (const auto& m : l1_stats.mounts) {
        check(m != "stream", "Layer 1 mount list never includes stream");
    }
    check(l1.has_override("common:/data/handling.meta"), "Layer 1 indexed common:/data/handling.meta");
    check(l1.has_override("platform:/levels/zone.ymap"), "Layer 1 indexed platform:/levels/zone.ymap");
    check(!l1.has_override("stream:/top_prop.zdr"), "Layer 1 excluded mods/stream/top_prop.zdr");
    check(!l1.has_override("stream:/vehicles/super/tempesta.zft"),
          "Layer 1 excluded nested mods/stream/vehicles/super/tempesta.zft");
    check(!l1.has_override("stream:/weapons/rifles/hd/duke556.ztd"),
          "Layer 1 excluded deeply nested mods/stream/weapons/rifles/hd/duke556.ztd");

    // Also verify case-insensitive STREAM directory exclusion in Layer 1
    const auto tmp_upper = std::filesystem::temp_directory_path() / "vise_vfs_layer1_upper_stream";
    std::filesystem::remove_all(tmp_upper, ec);
    std::filesystem::create_directories(tmp_upper / "STREAM" / "nested", ec);
    write_rsc8(tmp_upper / "STREAM" / "nested" / "upper_car.zft", "UPPER");
    vise_vfs::VfsIndex l1_upper;
    const auto upper_stats = l1_upper.scan(tmp_upper, 1024u, true);
    check(upper_stats.file_count == 0u && upper_stats.mount_count == 0u,
          "Layer 1 excludes uppercase mods/STREAM/* recursively");
    std::filesystem::remove_all(tmp_upper, ec);

    // Layer 2 StreamIndex accepts all 3 valid RSC8 assets and ignores .txt/.md/.ini
    vise_vfs::StreamIndex l2;
    const auto l2_stats = l2.scan(tmp / "stream", 1024u);
    check(l2_stats.root_exists, "Layer 2 scan found mods/stream root");
    check(l2_stats.file_count == 3u, "Layer 2 indexed all 3 valid RSC8 assets");
    check(l2_stats.skipped_ignored == 3u, "Layer 2 ignored .txt, .md, and .ini files");

    const auto entries = l2.snapshot_entries();
    check(entries.size() == 3u, "Layer 2 snapshot holds 3 RSC8 assets");
    for (const auto& e : entries) {
        std::ifstream in(std::filesystem::path(e.local_utf8_path), std::ios::binary);
        uint32_t magic = 0u;
        in.read(reinterpret_cast<char*>(&magic), sizeof(magic));
        check(magic == vise_vfs::kRsc8Magic, "scanned Layer 2 asset has valid RSC8 magic");
    }

    // Layer 2 rejects .. traversal (forward & backslash) and >250B paths cleanly
    std::string stem;
    std::string ext;
    check(!vise_vfs::parse_stream_relative_path(std::filesystem::path("a") / ".." / "b.zft", stem, ext),
          "parse_stream_relative_path rejects nested .. traversal");
    check(!l2.add_entry("F:/mods/stream/sub/../evil.zft", "evil", "zft"),
          "StreamIndex::add_entry rejects forward-slash .. traversal");
    check(!l2.add_entry("F:\\mods\\stream\\sub\\..\\evil.zft", "evil", "zft"),
          "StreamIndex::add_entry rejects backslash .. traversal");
    check(!l2.add_entry("F:/mods/stream/notes.txt", "notes", "txt"),
          "StreamIndex::add_entry rejects .txt");
    check(!l2.add_entry("F:/mods/stream/readme.md", "readme", "md"),
          "StreamIndex::add_entry rejects .md");
    check(!l2.add_entry("F:/mods/stream/config.ini", "config", "ini"),
          "StreamIndex::add_entry rejects .ini");

    const std::string exact_250 = std::string("F:/") + std::string(vise_vfs::kStreamMaxPathBytes - 7u, 'a') + ".zft";
    const std::string over_251  = std::string("F:/") + std::string(vise_vfs::kStreamMaxPathBytes - 6u, 'a') + ".zft";
    check(exact_250.size() == vise_vfs::kStreamMaxPathBytes, "exact_250 path length == 250B");
    check(over_251.size() == vise_vfs::kStreamMaxPathBytes + 1u, "over_251 path length == 251B");
    check(l2.add_entry(exact_250, "exact250", "zft", 64u),
          "StreamIndex::add_entry accepts 250-byte path");
    check(!l2.add_entry(over_251, "over251", "zft", 64u),
          "StreamIndex::add_entry rejects 251-byte path (>250B cap)");

    // Menu live status formatting checks (Layer 1 & Layer 2 crisp <= 80 char labels)
    {
        vise_vfs::VfsCounters cnt{};
        cnt.redirect_hits = 17u;
        const std::string s1_active = vise_vfs::format_layer1_menu_status(l1_stats, cnt, true, false, true);
        check(s1_active.size() <= 80u &&
                  s1_active.find("active") != std::string::npos &&
                  s1_active.find("2 files") != std::string::npos &&
                  s1_active.find("2 mounts") != std::string::npos &&
                  s1_active.find("17 hits") != std::string::npos,
              "Layer 1 active menu status formats hook, files, mounts, and hits crisply");

        const std::string s1_off = vise_vfs::format_layer1_menu_status(l1_stats, cnt, false, false, false);
        check(s1_off.size() <= 80u &&
                  s1_off.find("OFF") != std::string::npos &&
                  s1_off.find("deferred") != std::string::npos,
              "Layer 1 disabled/deferred menu status formats crisply");

        vise_vfs::StreamStateCounts sc{};
        sc.total = 3u;
        sc.bound_to_raw = 1u;
        sc.intercepted_at_mount = 1u;
        sc.failed = 1u;
        const std::string s2_active = vise_vfs::format_layer2_menu_status(l2_stats, sc, true, false, true);
        check(s2_active.size() <= 80u &&
                  s2_active.find("active") != std::string::npos &&
                  s2_active.find("2 bound") != std::string::npos &&
                  s2_active.find("1 failed") != std::string::npos,
              "Layer 2 active menu status formats hook, bound, and failed counts crisply");

        const std::string s2_fail = vise_vfs::format_layer2_menu_status(l2_stats, sc, false, true, true);
        check(s2_fail.size() <= 80u && s2_fail.find("failed") != std::string::npos,
              "Layer 2 failed hook menu status formats crisply");
    }

    std::filesystem::remove_all(tmp, ec);
}


void test_security_and_reliability_hardening() {
    // 1. Mount traversal rejection ('.' and '..') & UTF-8 multibyte preservation
    std::string key;
    check(!vise_vfs::normalize_vfs_path("..:/secret.xml", key), "reject '..' mount name");
    check(!vise_vfs::normalize_vfs_path(".:/file.xml", key), "reject '.' mount name");
    check(vise_vfs::normalize_vfs_path("COMMON:/Data/caf\xC3\xA9/MOD.xml", key) &&
              key == "common:/data/caf\xC3\xA9/mod.xml",
          "preserve UTF-8 multibyte sequences while ASCII-lowercasing");

    // 2. VfsIndex::insert_override validates local_utf8_path
    vise_vfs::VfsIndex vfs_idx;
    check(!vfs_idx.insert_override("common:/data/a.meta", "F:/mods/../escape.meta"),
          "insert_override rejects '..' traversal in local path");
    check(!vfs_idx.insert_override("common:/data/a.meta", std::string("F:/mods/bad\npath.meta")),
          "insert_override rejects control chars in local path");

    // 3. Config parser: UTF-8 BOM, [vfs] section scoping, quoted #/; preservation, whitespace rejection
    const std::string bom_cfg =
        std::string("\xEF\xBB\xBF") +
        "[other]\n"
        "enabled = false\n"
        "max_files = 16\n"
        "[VFS]\n"
        "enabled = true\n"
        "mods_dir = \"mods #1;v2\" # inline comment\n"
        "stream_dir = '   '\n"
        "max_files = 2048\n";
    const auto cfg = vise_vfs::parse_config_text(bom_cfg);
    check(cfg.enabled, "config respects [VFS] section and ignores [other]");
    check(cfg.mods_dir == "mods #1;v2", "config preserves # and ; inside quoted value");
    check(cfg.stream_dir == "mods/stream", "config rejects whitespace-only quoted stream_dir");
    check(cfg.max_files == 2048u, "config parses max_files inside [VFS] after BOM");

    // 4. StreamIndex: reject zero-hash bind, erase stale keys on rebind, and failed mount intercept
    vise_vfs::StreamIndex sidx;
    std::size_t e0 = 0u;
    check(sidx.add_entry("F:/mods/stream/car.zft", "car", "zft", 512u, &e0), "add car.zft");
    check(!sidx.bind_entry(e0, 1u, 7u, 0u, 0ULL, true), "bind_entry rejects all-zero hashes");
    check(!sidx.has_bound_entries(), "bound_count stays 0 after rejected bind");

    check(sidx.bind_entry(e0, 1u, 7u, 0x1111u, 0xAAAAULL, true), "bind_entry initial hashes");
    check(sidx.bind_entry(e0, 2u, 7u, 0x2222u, 0xBBBBULL, true), "rebind entry to new hashes");
    check(!sidx.lookup_by_hash32(7u, 0x1111u), "rebind erased stale hash32 key");
    check(!sidx.lookup_by_hash64(7u, 0xAAAAULL), "rebind erased stale hash64 key");
    uint16_t raw_out = vise_vfs::kInvalidRawEntryIndex;
    check(sidx.lookup_by_hash32(7u, 0x2222u, &raw_out) && raw_out == 2u, "rebind indexed new hash32");

    MockStreamBackend fail_backend;
    constexpr uint32_t kRpfHandle = (4u << 16u) | 7u;
    fail_backend.rpf_assets[kRpfHandle] = {7u, 0x2222u, 0xBBBBULL, true};
    fail_backend.fail_next_register = true;
    vise_vfs::StreamRouter fail_router(&sidx, &fail_backend);
    uint32_t failed_str_idx = 0u;
    check(!fail_router.on_register_streaming_file(kRpfHandle, failed_str_idx),
          "on_register_streaming_file propagates backend failure");
    vise_vfs::StreamEntry se{};
    check(sidx.get_entry(e0, se) && se.state == vise_vfs::StreamEntryState::Failed,
          "failed mount intercept marks entry Failed instead of InterceptedAtMount");
    check(sidx.counters().mount_intercepts == 0u,
          "failed mount intercept does not increment mount_intercepts");

}

struct StressMockState {
    std::atomic<uint64_t> open_ex_calls{0u};
    std::atomic<uint64_t> open_bulk_calls{0u};
    std::atomic<uint64_t> size_calls{0u};
    std::atomic<uint64_t> attr_calls{0u};
    std::atomic<uint64_t> rename_calls{0u};
    std::atomic<uint64_t> log_calls{0u};
    std::atomic<uint64_t> bad_path_seen{0u};

    std::mutex gate_mutex;
    std::condition_variable gate_cv;
    bool gate_enabled = false;
    bool gate_entered = false;
    bool gate_release = false;

    void reset_gate(bool enabled) {
        std::lock_guard<std::mutex> lock(gate_mutex);
        gate_enabled = enabled;
        gate_entered = false;
        gate_release = false;
    }

    void release_gate() {
        {
            std::lock_guard<std::mutex> lock(gate_mutex);
            gate_release = true;
        }
        gate_cv.notify_all();
    }
};

StressMockState g_stress{};

uint64_t stress_open_ex(vise_vfs::FiDeviceObject*, const char* path, uint8_t, uint32_t, uint32_t) {
    if (path == nullptr || std::strcmp(path, "F:/mods/common/data/handling.meta") != 0) {
        g_stress.bad_path_seen.fetch_add(1u, std::memory_order_relaxed);
    }
    g_stress.open_ex_calls.fetch_add(1u, std::memory_order_relaxed);
    return 0x1234u;
}

uint64_t stress_open_bulk(vise_vfs::FiDeviceObject*, const char* path, uint64_t* out_ptr) {
    if (path == nullptr || std::strcmp(path, "F:/mods/common/data/handling.meta") != 0) {
        g_stress.bad_path_seen.fetch_add(1u, std::memory_order_relaxed);
    }
    if (out_ptr != nullptr) {
        *out_ptr = 0u;
    }
    g_stress.open_bulk_calls.fetch_add(1u, std::memory_order_relaxed);
    return 0x5678u;
}

uint64_t stress_get_file_size(vise_vfs::FiDeviceObject*, const char* path) {
    {
        std::unique_lock<std::mutex> lock(g_stress.gate_mutex);
        if (g_stress.gate_enabled) {
            g_stress.gate_entered = true;
            g_stress.gate_cv.notify_all();
            g_stress.gate_cv.wait(lock, []() { return g_stress.gate_release; });
        }
    }
    if (path == nullptr ||
        (std::strcmp(path, "F:/mods/common/data/handling.meta") != 0 &&
         std::strcmp(path, "F:/raw/local.bin") != 0)) {
        g_stress.bad_path_seen.fetch_add(1u, std::memory_order_relaxed);
    }
    g_stress.size_calls.fetch_add(1u, std::memory_order_relaxed);
    return 4096u;
}

uint64_t stress_get_file_size_alt(vise_vfs::FiDeviceObject*, const char*) {
    return 9999u;
}

uint32_t stress_get_attributes(vise_vfs::FiDeviceObject*, const char* path) {
    if (path == nullptr || std::strcmp(path, "F:/mods/common/data/handling.meta") != 0) {
        g_stress.bad_path_seen.fetch_add(1u, std::memory_order_relaxed);
    }
    g_stress.attr_calls.fetch_add(1u, std::memory_order_relaxed);
    return 0x20u;
}

uint8_t stress_rename(vise_vfs::FiDeviceObject*, const char* from, const char* to) {
    if (from == nullptr || to == nullptr ||
        std::strcmp(from, "F:/mods/common/data/handling.meta") != 0 ||
        std::strcmp(to, "F:/mods/common/data/handling.bak") != 0) {
        g_stress.bad_path_seen.fetch_add(1u, std::memory_order_relaxed);
    }
    g_stress.rename_calls.fetch_add(1u, std::memory_order_relaxed);
    return 1u;
}

const char* stress_fix_relative_name(vise_vfs::FiDeviceObject*,
                                     char* dest,
                                     int32_t dest_size,
                                     const char* src) {
    if (dest != nullptr && dest_size > 0) {
        std::snprintf(dest, static_cast<std::size_t>(dest_size), "NATIVE:%s",
                      src ? src : "");
    }
    return dest;
}

void stress_redirect_log(const char* vfs, const char* local, void* user) {
    if (vfs == nullptr || local == nullptr || user != &g_stress) {
        g_stress.bad_path_seen.fetch_add(1u, std::memory_order_relaxed);
    }
    g_stress.log_calls.fetch_add(1u, std::memory_order_relaxed);
}

struct LogPairState {
    int tag_a = 1;
    int tag_b = 2;
    std::atomic<uint64_t> a_hits{0u};
    std::atomic<uint64_t> b_hits{0u};
    std::atomic<uint64_t> mismatches{0u};
};

LogPairState g_log_pair{};

void log_cb_a(const char*, const char*, void* user) {
    if (user != &g_log_pair.tag_a) {
        g_log_pair.mismatches.fetch_add(1u, std::memory_order_relaxed);
    }
    g_log_pair.a_hits.fetch_add(1u, std::memory_order_relaxed);
}

void log_cb_b(const char*, const char*, void* user) {
    if (user != &g_log_pair.tag_b) {
        g_log_pair.mismatches.fetch_add(1u, std::memory_order_relaxed);
    }
    g_log_pair.b_hits.fetch_add(1u, std::memory_order_relaxed);
}

template <typename Pred>
bool wait_until_bounded(Pred&& pred, std::chrono::milliseconds timeout) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (!pred()) {
        if (std::chrono::steady_clock::now() >= deadline) {
            return false;
        }
        std::this_thread::yield();
    }
    return true;
}

void test_loose_device_concurrent_bind_unbind() {
    g_stress.open_ex_calls.store(0u, std::memory_order_relaxed);
    g_stress.open_bulk_calls.store(0u, std::memory_order_relaxed);
    g_stress.size_calls.store(0u, std::memory_order_relaxed);
    g_stress.attr_calls.store(0u, std::memory_order_relaxed);
    g_stress.rename_calls.store(0u, std::memory_order_relaxed);
    g_stress.log_calls.store(0u, std::memory_order_relaxed);
    g_stress.bad_path_seen.store(0u, std::memory_order_relaxed);
    g_stress.reset_gate(false);

    std::array<void*, vise_vfs::kFiDeviceVtableSlotCount> local_vt{};
    local_vt.fill(reinterpret_cast<void*>(&mock_stub_slot));
    local_vt[vise_vfs::fi_slot::kOpenEx]          = reinterpret_cast<void*>(&stress_open_ex);
    local_vt[vise_vfs::fi_slot::kOpenBulk]        = reinterpret_cast<void*>(&stress_open_bulk);
    local_vt[vise_vfs::fi_slot::kGetFileSize]     = reinterpret_cast<void*>(&stress_get_file_size);
    local_vt[vise_vfs::fi_slot::kFixRelativeName] = reinterpret_cast<void*>(&stress_fix_relative_name);
    local_vt[vise_vfs::fi_slot::kGetAttributes]   = reinterpret_cast<void*>(&stress_get_attributes);
    local_vt[vise_vfs::fi_slot::kRename]          = reinterpret_cast<void*>(&stress_rename);

    std::array<void*, vise_vfs::kFiDeviceVtableSlotCount> alt_vt = local_vt;
    alt_vt[vise_vfs::fi_slot::kGetFileSize] = reinterpret_cast<void*>(&stress_get_file_size_alt);

    vise_vfs::FiDeviceObject mock_local{local_vt.data()};
    vise_vfs::FiDeviceObject mock_local_alt{alt_vt.data()};
    vise_vfs::VfsIndex index;
    check(index.insert_override("common:/data/handling.meta", "F:/mods/common/data/handling.meta"),
          "stress: insert override 1");
    check(index.insert_override("common:/data/handling.bak", "F:/mods/common/data/handling.bak"),
          "stress: insert override 2");

    vise_vfs::LooseFileDevice loose;
    check(loose.as_device()->vtable != nullptr,
          "stress: vtable is non-null even before initial bind");
    check(loose.bind(&mock_local, &index, &stress_redirect_log, &g_stress),
          "stress: initial bind succeeded");
    check(loose.is_bound(), "stress: is_bound() true after bind");

    auto* dev = loose.as_device();
    using OpenExFn = uint64_t (*)(vise_vfs::FiDeviceObject*, const char*, uint8_t, uint32_t, uint32_t);
    using OpenBulkFn = uint64_t (*)(vise_vfs::FiDeviceObject*, const char*, uint64_t*);
    using GetSizeFn = uint64_t (*)(vise_vfs::FiDeviceObject*, const char*);
    using GetAttrFn = uint32_t (*)(vise_vfs::FiDeviceObject*, const char*);
    using RenameFn = uint8_t (*)(vise_vfs::FiDeviceObject*, const char*, const char*);
    using FixRelFn = const char* (*)(vise_vfs::FiDeviceObject*, char*, int32_t, const char*);

    auto open_ex = reinterpret_cast<OpenExFn>(dev->vtable[vise_vfs::fi_slot::kOpenEx]);
    auto get_size = reinterpret_cast<GetSizeFn>(dev->vtable[vise_vfs::fi_slot::kGetFileSize]);

    constexpr auto kBoundedTimeout = std::chrono::milliseconds(2000);

    // Part 1: Deterministic unbind() drain checkpoint (zero sleep_for timing)
    {
        g_stress.reset_gate(true);
        std::atomic<uint64_t> gated_result{0u};
        std::atomic<bool> slot_exited{false};
        std::thread t_slot([&]() {
            gated_result.store(get_size(dev, "common:/data/handling.meta"), std::memory_order_release);
            slot_exited.store(true, std::memory_order_release);
            g_stress.gate_cv.notify_all();
        });

        bool entered = false;
        {
            std::unique_lock<std::mutex> lock(g_stress.gate_mutex);
            g_stress.gate_cv.wait_for(lock, kBoundedTimeout, [&]() {
                return g_stress.gate_entered || slot_exited.load(std::memory_order_acquire);
            });
            entered = g_stress.gate_entered;
        }
        if (!entered) {
            g_stress.release_gate();
            t_slot.join();
            check(false, slot_exited.load(std::memory_order_acquire)
                             ? "stress: slot thread exited early before entering mock backend"
                             : "stress: timed out waiting for slot thread to enter mock backend");
            return;
        }

        check(loose.in_flight_count() == 1u, "stress: in_flight_count == 1 while slot is active");

        std::atomic<bool> unbind_done{false};
        std::atomic<bool> unbind_drained{false};
        std::thread t_unbind([&]() {
            unbind_drained.store(loose.unbind(kBoundedTimeout), std::memory_order_release);
            unbind_done.store(true, std::memory_order_release);
        });

        // Deterministic checkpoint: wait until unbind() observes the in-flight call and enters drain.
        const bool reached_checkpoint = wait_until_bounded(
            [&]() {
                return loose.is_draining() || unbind_done.load(std::memory_order_acquire);
            },
            kBoundedTimeout);
        check(reached_checkpoint, "stress: unbind reached drain checkpoint within bounded deadline");
        check(loose.is_draining(), "stress: unbind is actively draining while slot is gated");
        check(!loose.is_bound(), "stress: unbind marks unbound immediately while draining");
        check(!unbind_done.load(std::memory_order_acquire),
              "stress: unbind does not return before in-flight SlotGuard exits");

        // A concurrent unbind(0ms) timing out must not clear is_draining() while t_unbind waits.
        check(!loose.unbind(std::chrono::milliseconds(0)),
              "stress: concurrent unbind(0ms) times out while slot is gated");
        check(loose.is_draining(),
              "stress: is_draining() remains true after concurrent unbind(0ms) timeout");

        g_stress.release_gate();
        t_slot.join();
        t_unbind.join();
        g_stress.reset_gate(false);

        check(gated_result.load(std::memory_order_acquire) == 4096u,
              "stress: in-flight slot completed with valid result during unbind drain");
        check(unbind_done.load(std::memory_order_acquire) &&
                  unbind_drained.load(std::memory_order_acquire),
              "stress: unbind completed with clean drain");
        check(!loose.is_draining(), "stress: is_draining() is false after all waiters exit");
        check(loose.in_flight_count() == 0u, "stress: in_flight_count == 0 after unbind");
        check(dev->vtable != nullptr, "stress: device_.vtable stays non-null after unbind");
        check(get_size(dev, "common:/data/handling.meta") == 0u,
              "stress: slot returns safe fallback after unbind");
    }

    // Part 2: Drain timeout keeps in-flight accounting airtight and prevents orig_vtable overwrite
    {
        check(loose.bind(&mock_local, &index, &stress_redirect_log, &g_stress),
              "timeout: bind succeeded");
        g_stress.reset_gate(true);
        std::atomic<uint64_t> gated_result{0u};
        std::atomic<bool> slot_exited{false};
        std::thread t_slot([&]() {
            gated_result.store(get_size(dev, "common:/data/handling.meta"), std::memory_order_release);
            slot_exited.store(true, std::memory_order_release);
            g_stress.gate_cv.notify_all();
        });

        bool entered = false;
        {
            std::unique_lock<std::mutex> lock(g_stress.gate_mutex);
            g_stress.gate_cv.wait_for(lock, kBoundedTimeout, [&]() {
                return g_stress.gate_entered || slot_exited.load(std::memory_order_acquire);
            });
            entered = g_stress.gate_entered;
        }
        if (!entered) {
            g_stress.release_gate();
            t_slot.join();
            g_stress.reset_gate(false);
            check(false, slot_exited.load(std::memory_order_acquire)
                             ? "timeout: slot thread exited early before entering mock backend"
                             : "timeout: timed out waiting for slot thread to enter mock backend");
            return;
        }

        // Run unbind(15ms) on a worker thread with an independent test deadline so a
        // regression where unbind() blocks indefinitely fails cleanly instead of hanging.
        std::atomic<bool> unbind_finished{false};
        std::atomic<bool> unbind_drained{true};
        std::thread t_unbind([&]() {
            unbind_drained.store(loose.unbind(std::chrono::milliseconds(15)),
                                 std::memory_order_release);
            unbind_finished.store(true, std::memory_order_release);
        });

        const bool unbind_returned_in_time = wait_until_bounded(
            [&]() { return unbind_finished.load(std::memory_order_acquire); },
            kBoundedTimeout);
        check(unbind_returned_in_time,
              "timeout: unbind(15ms) returned within independent test deadline");
        if (!unbind_returned_in_time) {
            g_stress.release_gate();
            t_slot.join();
            t_unbind.join();
            g_stress.reset_gate(false);
            return;
        }
        t_unbind.join();

        check(!unbind_drained.load(std::memory_order_acquire),
              "timeout: unbind reports false when drain times out");
        check(!loose.is_bound(), "timeout: is_bound() is false after timed-out unbind");
        check(loose.in_flight_count() == 1u,
              "timeout: in_flight_count stays 1 after timed-out unbind");
        check(dev->vtable != nullptr,
              "timeout: device_.vtable remains non-null after timed-out unbind");

        // Subsequent bind() MUST fail while the timed-out call is still in flight,
        // preventing orig_vtable overwrite underneath the active call.
        check(!loose.bind(&mock_local_alt, &index, nullptr, nullptr),
              "timeout: bind refuses to replace binding while timed-out call is still in flight");

        g_stress.release_gate();
        t_slot.join();
        g_stress.reset_gate(false);

        check(gated_result.load(std::memory_order_acquire) == 4096u,
              "timeout: active call completed using original vtable");
        check(loose.in_flight_count() == 0u,
              "timeout: in_flight_count returns to 0 after gated call exits");
        check(loose.bind(&mock_local_alt, &index, nullptr, nullptr),
              "timeout: bind succeeds once timed-out call has drained");
        check(get_size(dev, "common:/data/handling.meta") == 9999u,
              "timeout: rebound device dispatches to new vtable");
        check(loose.unbind(kBoundedTimeout), "timeout: clean unbind after rebind");
    }

    // Part 3: Atomic (log_fn, log_user) snapshot under concurrent set_log_callback()
    {
        g_log_pair.a_hits.store(0u, std::memory_order_relaxed);
        g_log_pair.b_hits.store(0u, std::memory_order_relaxed);
        g_log_pair.mismatches.store(0u, std::memory_order_relaxed);

        check(loose.bind(&mock_local, &index, &log_cb_a, &g_log_pair.tag_a),
              "log_pair: bind succeeded");

        std::atomic<bool> stop_log{false};
        std::vector<std::thread> log_workers;
        log_workers.reserve(2u);
        for (int i = 0; i < 2; ++i) {
            log_workers.emplace_back([&]() {
                while (!stop_log.load(std::memory_order_acquire)) {
                    (void)open_ex(dev, "common:/data/handling.meta", 1u, 3u, 0x80u);
                }
            });
        }

        check(wait_until_bounded(
                  [&]() { return g_log_pair.a_hits.load(std::memory_order_acquire) > 0u; },
                  kBoundedTimeout),
              "log_pair: observed callback A before toggling");

        loose.set_log_callback(&log_cb_b, &g_log_pair.tag_b);
        check(wait_until_bounded(
                  [&]() { return g_log_pair.b_hits.load(std::memory_order_acquire) > 0u; },
                  kBoundedTimeout),
              "log_pair: observed callback B after toggling");

        for (int i = 0; i < 200; ++i) {
            if (i % 3 == 0) {
                loose.set_log_callback(&log_cb_a, &g_log_pair.tag_a);
            } else if (i % 3 == 1) {
                loose.set_log_callback(&log_cb_b, &g_log_pair.tag_b);
            } else {
                loose.set_log_callback(nullptr, nullptr);
            }
            std::this_thread::yield();
        }

        stop_log.store(true, std::memory_order_release);
        for (auto& t : log_workers) {
            t.join();
        }
        check(loose.unbind(kBoundedTimeout), "log_pair: clean unbind");
        check(g_log_pair.mismatches.load(std::memory_order_acquire) == 0u,
              "log_pair: zero torn (log_fn, log_user) pairs observed");
    }

    // Part 4: Receiver identity check and UAF-window stress with bounded entry handshake
    {
        // Stale call through device A (or nullptr) must never dispatch against newly bound device B.
        vise_vfs::LooseFileDevice dev_a;
        vise_vfs::LooseFileDevice dev_b;
        check(dev_a.bind(&mock_local, &index, nullptr, nullptr), "receiver: dev_a bind succeeded");
        check(dev_a.unbind(kBoundedTimeout), "receiver: dev_a unbind succeeded");
        check(dev_b.bind(&mock_local_alt, &index, nullptr, nullptr), "receiver: dev_b bind succeeded");
        check(get_size(dev_a.as_device(), "common:/data/handling.meta") == 0u,
              "receiver: stale dev_a receiver rejected when dev_b is bound");
        check(get_size(nullptr, "common:/data/handling.meta") == 0u,
              "receiver: null receiver rejected when dev_b is bound");
        check(get_size(dev_b.as_device(), "common:/data/handling.meta") == 9999u,
              "receiver: active dev_b receiver dispatches normally");
        check(dev_b.unbind(kBoundedTimeout), "receiver: dev_b unbind succeeded");

        std::atomic<bool> stop_uaf{false};
        std::atomic<vise_vfs::FiDeviceObject*> active_target{nullptr};
        std::atomic<uint64_t> bound_entries{0u};
        std::atomic<uint64_t> uaf_bad{0u};
        std::thread uaf_worker([&]() {
            while (!stop_uaf.load(std::memory_order_acquire)) {
                auto* target = active_target.load(std::memory_order_acquire);
                if (target == nullptr) {
                    std::this_thread::yield();
                    continue;
                }
                const uint64_t sz = get_size(target, "common:/data/handling.meta");
                if (sz == 4096u) {
                    bound_entries.fetch_add(1u, std::memory_order_release);
                } else if (sz != 0u) {
                    uaf_bad.fetch_add(1u, std::memory_order_relaxed);
                }
            }
        });

        uint64_t entered_cycles = 0u;
        for (int i = 0; i < 64; ++i) {
            vise_vfs::LooseFileDevice ephemeral;
            check(ephemeral.bind(&mock_local, &index, nullptr, nullptr),
                  "uaf: ephemeral bind succeeded");
            const uint64_t before = bound_entries.load(std::memory_order_acquire);
            active_target.store(ephemeral.as_device(), std::memory_order_release);
            const bool worker_entered = wait_until_bounded(
                [&]() { return bound_entries.load(std::memory_order_acquire) > before; },
                kBoundedTimeout);
            check(worker_entered,
                  "uaf: worker entered bound ephemeral wrapper before unbind/destroy");
            if (worker_entered) {
                ++entered_cycles;
            }
            check(ephemeral.unbind(kBoundedTimeout), "uaf: ephemeral unbind drained cleanly");
        }
        active_target.store(nullptr, std::memory_order_release);

        stop_uaf.store(true, std::memory_order_release);
        uaf_worker.join();
        check(entered_cycles == 64u,
              "uaf: worker deterministically entered every ephemeral wrapper");
        check(uaf_bad.load(std::memory_order_acquire) == 0u,
              "uaf: zero invalid results across wrapper destruction cycles");
    }

    // Part 5: Concurrent multi-threaded slot calls via live vtable with strict per-slot phases
    {
        enum class StressPhase : uint8_t {
            StableBound = 0u,
            Transitioning = 1u,
            StableUnbound = 2u,
            Churn = 3u
        };

        std::atomic<bool> stop{false};
        std::atomic<uint8_t> phase{static_cast<uint8_t>(StressPhase::StableBound)};
        std::atomic<uint64_t> bound_hits{0u};
        std::atomic<uint64_t> unbound_fallbacks{0u};
        std::atomic<uint64_t> bad_returns{0u};
        std::atomic<uint64_t> null_vtable_seen{0u};
        std::atomic<uint64_t> phase_violations{0u};
        std::array<std::atomic<uint64_t>, 6u> slot_bound_hits{};
        std::array<std::atomic<uint64_t>, 6u> slot_unbound_hits{};
        for (std::size_t i = 0u; i < 6u; ++i) {
            slot_bound_hits[i].store(0u, std::memory_order_relaxed);
            slot_unbound_hits[i].store(0u, std::memory_order_relaxed);
        }

        check(loose.bind(&mock_local, &index, &stress_redirect_log, &g_stress),
              "stress: initial bind for phase 1");

        constexpr int kWorkerCount = 4;
        std::vector<std::thread> workers;
        workers.reserve(kWorkerCount);
        for (int w = 0; w < kWorkerCount; ++w) {
            workers.emplace_back([&, w]() {
                uint64_t iter = 0u;
                while (!stop.load(std::memory_order_acquire)) {
                    const auto phase_before = phase.load(std::memory_order_seq_cst);
                    void** vt = vise_vfs::atomic_detail::atomic_load(dev->vtable, std::memory_order_acquire);
                    if (vt == nullptr) {
                        null_vtable_seen.fetch_add(1u, std::memory_order_relaxed);
                        ++iter;
                        continue;
                    }

                    const std::size_t slot_case =
                        static_cast<std::size_t>((iter + static_cast<uint64_t>(w)) % 6u);
                    bool saw_bound = false;
                    bool saw_unbound = false;

                    switch (slot_case) {
                        case 0u: {
                            auto fn = reinterpret_cast<OpenExFn>(vt[vise_vfs::fi_slot::kOpenEx]);
                            if (fn == nullptr) {
                                bad_returns.fetch_add(1u, std::memory_order_relaxed);
                                break;
                            }
                            const uint64_t h = fn(dev, "common:/data/handling.meta", 1u, 3u, 0x80u);
                            if (h == 0x1234u) {
                                saw_bound = true;
                            } else if (h == ~uint64_t{0u}) {
                                saw_unbound = true;
                            } else {
                                bad_returns.fetch_add(1u, std::memory_order_relaxed);
                            }
                            break;
                        }
                        case 1u: {
                            auto fn = reinterpret_cast<OpenBulkFn>(vt[vise_vfs::fi_slot::kOpenBulk]);
                            if (fn == nullptr) {
                                bad_returns.fetch_add(1u, std::memory_order_relaxed);
                                break;
                            }
                            uint64_t out = 77u;
                            const uint64_t h = fn(dev, "common:/data/handling.meta", &out);
                            if (h == 0x5678u && out == 0u) {
                                saw_bound = true;
                            } else if (h == ~uint64_t{0u}) {
                                saw_unbound = true;
                            } else {
                                bad_returns.fetch_add(1u, std::memory_order_relaxed);
                            }
                            break;
                        }
                        case 2u: {
                            auto fn = reinterpret_cast<GetSizeFn>(vt[vise_vfs::fi_slot::kGetFileSize]);
                            if (fn == nullptr) {
                                bad_returns.fetch_add(1u, std::memory_order_relaxed);
                                break;
                            }
                            const uint64_t sz = fn(dev, (iter & 1u) ? "common:/data/handling.meta" : "F:/raw/local.bin");
                            if (sz == 4096u) {
                                saw_bound = true;
                            } else if (sz == 0u) {
                                saw_unbound = true;
                            } else {
                                bad_returns.fetch_add(1u, std::memory_order_relaxed);
                            }
                            break;
                        }
                        case 3u: {
                            auto fn = reinterpret_cast<GetAttrFn>(vt[vise_vfs::fi_slot::kGetAttributes]);
                            if (fn == nullptr) {
                                bad_returns.fetch_add(1u, std::memory_order_relaxed);
                                break;
                            }
                            const uint32_t attr = fn(dev, "COMMON:\\DATA\\handling.meta");
                            if (attr == 0x20u) {
                                saw_bound = true;
                            } else if (attr == 0xFFFFFFFFu) {
                                saw_unbound = true;
                            } else {
                                bad_returns.fetch_add(1u, std::memory_order_relaxed);
                            }
                            break;
                        }
                        case 4u: {
                            auto fn = reinterpret_cast<RenameFn>(vt[vise_vfs::fi_slot::kRename]);
                            if (fn == nullptr) {
                                bad_returns.fetch_add(1u, std::memory_order_relaxed);
                                break;
                            }
                            const uint8_t ok = fn(dev, "common:/data/handling.meta", "common:/data/handling.bak");
                            if (ok == 1u) {
                                saw_bound = true;
                            } else if (ok == 0u) {
                                saw_unbound = true;
                            } else {
                                bad_returns.fetch_add(1u, std::memory_order_relaxed);
                            }
                            break;
                        }
                        default: {
                            auto fn = reinterpret_cast<FixRelFn>(vt[vise_vfs::fi_slot::kFixRelativeName]);
                            if (fn == nullptr) {
                                bad_returns.fetch_add(1u, std::memory_order_relaxed);
                                break;
                            }
                            char buf[128]{};
                            const char* res = fn(dev, buf, static_cast<int32_t>(sizeof(buf)), "common:/data/handling.meta");
                            if (res != buf) {
                                bad_returns.fetch_add(1u, std::memory_order_relaxed);
                            } else if (std::strcmp(buf, "F:/mods/common/data/handling.meta") == 0) {
                                saw_bound = true;
                            } else if (buf[0] == '\0') {
                                saw_unbound = true;
                            } else {
                                bad_returns.fetch_add(1u, std::memory_order_relaxed);
                            }
                            break;
                        }
                    }

                    const auto phase_after = phase.load(std::memory_order_seq_cst);
                    if (saw_bound) {
                        bound_hits.fetch_add(1u, std::memory_order_relaxed);
                        slot_bound_hits[slot_case].fetch_add(1u, std::memory_order_release);
                        if (phase_before == static_cast<uint8_t>(StressPhase::StableUnbound) &&
                            phase_after == static_cast<uint8_t>(StressPhase::StableUnbound)) {
                            phase_violations.fetch_add(1u, std::memory_order_relaxed);
                        }
                    } else if (saw_unbound) {
                        unbound_fallbacks.fetch_add(1u, std::memory_order_relaxed);
                        slot_unbound_hits[slot_case].fetch_add(1u, std::memory_order_release);
                        if (phase_before == static_cast<uint8_t>(StressPhase::StableBound) &&
                            phase_after == static_cast<uint8_t>(StressPhase::StableBound)) {
                            phase_violations.fetch_add(1u, std::memory_order_relaxed);
                        }
                    }
                    ++iter;
                }
            });
        }

        // Deterministic phase 1 (held stable bound): every slot must strictly observe bound execution.
        const bool all_slots_bound = wait_until_bounded(
            [&]() {
                for (std::size_t i = 0u; i < 6u; ++i) {
                    if (slot_bound_hits[i].load(std::memory_order_acquire) == 0u) {
                        return false;
                    }
                }
                return true;
            },
            kBoundedTimeout);
        check(all_slots_bound,
              "stress: all 6 slots observed bound execution deterministically in stable bound phase");

        // Transition to phase 2 (held stable unbound): every slot must strictly observe unbound fallback.
        phase.store(static_cast<uint8_t>(StressPhase::Transitioning), std::memory_order_seq_cst);
        check(loose.unbind(kBoundedTimeout), "stress: phase 2 unbind drained cleanly");
        phase.store(static_cast<uint8_t>(StressPhase::StableUnbound), std::memory_order_seq_cst);

        const bool all_slots_unbound = wait_until_bounded(
            [&]() {
                for (std::size_t i = 0u; i < 6u; ++i) {
                    if (slot_unbound_hits[i].load(std::memory_order_acquire) == 0u) {
                        return false;
                    }
                }
                return true;
            },
            kBoundedTimeout);
        check(all_slots_unbound,
              "stress: all 6 slots observed unbound fallback deterministically in stable unbound phase");

        // Active churn phase: either bound or unbound result is valid while toggling rapidly.
        phase.store(static_cast<uint8_t>(StressPhase::Churn), std::memory_order_seq_cst);
        for (int cycle = 0; cycle < 120; ++cycle) {
            check(loose.bind(&mock_local, &index, (cycle % 2 == 0) ? &stress_redirect_log : nullptr, &g_stress),
                  "stress: bind succeeded in cycle");
            if (cycle % 3 == 0) {
                loose.set_log_callback(&stress_redirect_log, &g_stress);
            }
            if (cycle % 5 == 0) {
                // Exercise direct rebind (while already bound) without nulling device_.vtable.
                check(loose.bind(&mock_local, &index, &stress_redirect_log, &g_stress),
                      "stress: direct rebind succeeded in cycle");
            }
            std::this_thread::yield();
            check(loose.unbind(kBoundedTimeout), "stress: cycle unbind drained cleanly");
            std::this_thread::yield();
        }

        stop.store(true, std::memory_order_release);
        for (auto& t : workers) {
            t.join();
        }
        check(loose.unbind(kBoundedTimeout), "stress: final unbind drained cleanly");

        check(null_vtable_seen.load(std::memory_order_acquire) == 0u,
              "stress: device_.vtable was never null during concurrent bind/rebind/unbind");
        check(phase_violations.load(std::memory_order_acquire) == 0u,
              "stress: zero per-slot phase expectation violations during stable setup phases");
        check(bad_returns.load(std::memory_order_acquire) == 0u,
              "stress: zero invalid slot return values under concurrent bind/unbind");
        check(g_stress.bad_path_seen.load(std::memory_order_acquire) == 0u,
              "stress: zero corrupted paths or callbacks under concurrent bind/unbind");
        check(bound_hits.load(std::memory_order_acquire) > 0u,
              "stress: workers observed bound slot executions");
        check(unbound_fallbacks.load(std::memory_order_acquire) > 0u,
              "stress: workers observed safe unbound fallbacks");
        check(loose.in_flight_count() == 0u && !loose.is_bound(),
              "stress: final state is cleanly unbound with zero in-flight slots");
    }
}
void test_libcxx_atomic_and_edge_hardening() {
    // 1. ABI & trivially-copyable guarantees + atomic_detail load/store/CAS
    static_assert(std::is_trivially_copyable_v<vise_vfs::FiDeviceObject>,
                  "FiDeviceObject must remain trivially copyable for RAGE9 ABI");
    static_assert(sizeof(vise_vfs::FiDeviceObject) == sizeof(void**),
                  "FiDeviceObject layout must match a single vtable pointer");

    void* slot_a = reinterpret_cast<void*>(&mock_stub_slot);
    void* slot_b = reinterpret_cast<void*>(&mock_get_file_size);
    void** ptr_a = &slot_a;
    void** ptr_b = &slot_b;
    void** target = nullptr;

    vise_vfs::atomic_detail::atomic_store(target, ptr_a, std::memory_order_release);
    check(vise_vfs::atomic_detail::atomic_load(target, std::memory_order_acquire) == ptr_a,
          "atomic_detail store/load round-trips pointer");

    void** expected_wrong = nullptr;
    check(!vise_vfs::atomic_detail::atomic_compare_exchange_strong(
              target, expected_wrong, ptr_b,
              std::memory_order_acq_rel, std::memory_order_acquire) &&
              expected_wrong == ptr_a &&
              vise_vfs::atomic_detail::atomic_load(target, std::memory_order_acquire) == ptr_a,
          "atomic_detail CAS failure updates expected without mutating target");

    void** expected_ok = ptr_a;
    check(vise_vfs::atomic_detail::atomic_compare_exchange_strong(
              target, expected_ok, ptr_b,
              std::memory_order_acq_rel, std::memory_order_acquire) &&
              vise_vfs::atomic_detail::atomic_load(target, std::memory_order_acquire) == ptr_b,
          "atomic_detail CAS success swaps target cleanly");

    // 2. LooseFileDevice: reject self-bind, reject second concurrent owner, overflow-safe unbind timeout
    {
        std::array<void*, vise_vfs::kFiDeviceVtableSlotCount> local_vt{};
        local_vt.fill(reinterpret_cast<void*>(&mock_stub_slot));
        local_vt[vise_vfs::fi_slot::kGetFileSize] = reinterpret_cast<void*>(&mock_get_file_size);
        vise_vfs::FiDeviceObject mock_local{local_vt.data()};

        vise_vfs::VfsIndex idx;
        check(idx.insert_override("common:/data/test.meta", "F:/mods/common/data/test.meta"),
              "hardening: insert_override succeeded");
        check(idx.stats().mount_count == 1u &&
                  idx.stats().mounts.size() == 1u &&
                  idx.stats().mounts[0] == "common",
              "hardening: insert_override keeps mount_count and mounts consistent");

        vise_vfs::LooseFileDevice dev1;
        vise_vfs::LooseFileDevice dev2;

        // Self-binding must be rejected to prevent infinite recursion
        check(!dev1.bind(dev1.as_device(), &idx),
              "hardening: LooseFileDevice::bind rejects self-binding");

        check(dev1.bind(&mock_local, &idx), "hardening: dev1 bind succeeded");
        void** dev2_vt_before = vise_vfs::atomic_detail::atomic_load(
            dev2.as_device()->vtable, std::memory_order_acquire);
        check(!dev2.bind(&mock_local, &idx),
              "hardening: dev2 bind rejected while dev1 owns global slot registry");
        check(!dev2.is_bound() &&
                  vise_vfs::atomic_detail::atomic_load(
                      dev2.as_device()->vtable, std::memory_order_acquire) == dev2_vt_before,
              "hardening: failed dev2 bind leaves dev2 unbound and vtable untouched");
        check(dev1.is_bound(), "hardening: dev1 remains bound after rejected dev2 bind");

        // Negative and extreme max timeouts must not overflow steady_clock::time_point
        check(dev1.unbind(std::chrono::milliseconds(-50)),
              "hardening: unbind with negative timeout succeeds cleanly when idle");
        check(dev2.bind(&mock_local, &idx),
              "hardening: dev2 bind succeeds after dev1 unbinds");
        check(dev2.unbind(std::chrono::milliseconds::max()),
              "hardening: unbind with milliseconds::max() does not overflow");
    }

    // 3. vfs_config: malformed numeric suffix rejection, small max_val underflow guard, load_config_file
    {
        check(vise_vfs::detail::parse_size("999999999999abc", 42u, 16u, 524288u) == 42u,
              "hardening: parse_size rejects malformed suffix after overflow digits");
        check(vise_vfs::detail::parse_size("999999999999999999999", 42u, 16u, 524288u) == 524288u,
              "hardening: parse_size saturates pure-digit overflow to max_val");
        check(vise_vfs::detail::parse_size("9", 3u, 1u, 5u) == 5u,
              "hardening: parse_size handles digit > max_val without unsigned underflow");
        check(vise_vfs::detail::parse_size("9x", 3u, 1u, 5u) == 3u,
              "hardening: parse_size returns fallback for '9x' when max_val < 9");

        const auto cfg_tmp = std::filesystem::temp_directory_path() / "vise_vfs_cfg_hardening.ini";
        std::error_code ec;
        std::filesystem::remove(cfg_tmp, ec);
        {
            std::ofstream out(cfg_tmp, std::ios::binary);
            out << "[vfs]\nmax_files = 999999999999invalid\nmods_dir = \"custom_dir\"\n";
        }
        bool found = false;
        const auto loaded = vise_vfs::load_config_file(cfg_tmp, &found);
        check(found && loaded.max_files == 65536u && loaded.mods_dir == "custom_dir",
              "hardening: load_config_file reads valid config and keeps default on malformed max_files");
        std::filesystem::remove(cfg_tmp, ec);
    }

    // 4. vfs_index: is_path_within_root trailing slash & empty root, case-insensitive is_rpf_extension,
    //    empty-index resolve fast path, and deterministic case-collision scan accounting
    {
        const auto tmp = std::filesystem::temp_directory_path() / "vise_vfs_edge_scan_test";
        std::error_code ec;
        std::filesystem::remove_all(tmp, ec);
        std::filesystem::create_directories(tmp / "common" / "data", ec);
        {
            std::ofstream(tmp / "common" / "data" / "Alpha.meta") << "12345";
            std::ofstream(tmp / "common" / "data" / "alpha.meta") << "1234567890";
        }

        const std::filesystem::path canon_tmp = std::filesystem::weakly_canonical(tmp, ec);
        const std::filesystem::path trailing_slash_root = canon_tmp / "";
        check(!vise_vfs::vfs_detail::is_path_within_root(canon_tmp / "common", std::filesystem::path{}),
              "hardening: is_path_within_root rejects empty root");
        check(vise_vfs::vfs_detail::is_path_within_root(canon_tmp / "common", trailing_slash_root),
              "hardening: is_path_within_root accepts canonical root with trailing separator");
        check(!vise_vfs::stream_detail::is_path_within_root(canon_tmp / "common", std::filesystem::path{}),
              "hardening: stream is_path_within_root rejects empty root");
        check(vise_vfs::stream_detail::is_path_within_root(canon_tmp / "common", trailing_slash_root),
              "hardening: stream is_path_within_root accepts canonical root with trailing separator");

        check(vise_vfs::is_rpf_extension("g:/COMMON.RPF") &&
                  vise_vfs::is_rpf_extension("g:/common.rpf") &&
                  !vise_vfs::is_rpf_extension("g:/common.meta"),
              "hardening: is_rpf_extension matches case-insensitively");

        vise_vfs::VfsIndex empty_idx;
        std::string resolved;
        check(!empty_idx.resolve("common:/data/anything.meta", resolved),
              "hardening: resolve returns false cleanly on empty index");

        vise_vfs::VfsIndex scan_idx;
        const auto st = scan_idx.scan(tmp, 1024u, true);
        check(st.file_count == 1u,
              "hardening: case-colliding files deduplicate to 1 canonical VFS key");
        // On case-sensitive FS, "Alpha.meta" (5 bytes) sorts before "alpha.meta" (10 bytes);
        // on case-insensitive FS, the second write overwrote the single file (10 bytes).
        const bool is_case_sensitive =
            std::filesystem::exists(tmp / "common" / "data" / "Alpha.meta", ec) &&
            std::filesystem::exists(tmp / "common" / "data" / "alpha.meta", ec) &&
            !std::filesystem::equivalent(tmp / "common" / "data" / "Alpha.meta",
                                         tmp / "common" / "data" / "alpha.meta", ec);
        if (is_case_sensitive) {
            check(st.total_bytes == 5u &&
                      st.skipped_case_collisions == 1u &&
                      !st.case_collisions.empty() &&
                      st.case_collisions.front().find("kept '") != std::string::npos &&
                      st.case_collisions.front().find("Alpha.meta") != std::string::npos &&
                      st.case_collisions.front().find("skipped '") != std::string::npos &&
                      st.case_collisions.front().find("alpha.meta") != std::string::npos &&
                      scan_idx.resolve("common:/data/alpha.meta", resolved) &&
                      resolved.find("Alpha.meta") != std::string::npos,
                  "hardening: case-collision scan picks deterministic winner and exact total_bytes");
        }
        std::filesystem::remove_all(tmp, ec);
    }

    // 5. stream_index: zero-hash bind_pending marks Failed, invalid str_index fail-safe, stem/ext slash rejection
    {
        vise_vfs::StreamIndex sidx;
        check(!sidx.add_entry("F:/mods/stream/a.zft", "dir/car", "zft"),
              "hardening: StreamIndex::add_entry rejects slash in stem");
        check(!sidx.add_entry("F:/mods/stream/a.zft", "car", "zft.bak"),
              "hardening: StreamIndex::add_entry rejects extra dot in ext");

        std::size_t idx_zero = 0u;
        check(sidx.add_entry("F:/mods/stream/zerohash.zft", "zerohash", "zft", 128u, &idx_zero),
              "hardening: add zerohash.zft");
        MockStreamBackend backend;
        backend.raw_files["F:/mods/stream/zerohash.zft"] = {55u, {7u, 0u, 0ULL, true}};

        std::vector<vise_vfs::StreamEventKind> events;
        vise_vfs::StreamRouter router(&sidx, &backend, &mock_stream_log_collector, &events);
        std::size_t failures = 0u;
        const std::size_t bound = router.bind_pending(&failures);
        vise_vfs::StreamEntry e{};
        check(bound == 0u && failures == 1u &&
                  sidx.get_entry(idx_zero, e) &&
                  e.state == vise_vfs::StreamEntryState::Failed &&
                  sidx.counters().bind_failures == 1u,
              "hardening: bind_pending marks zero-hash asset Failed instead of leaving Pending");

        // plan_stream_sync must fail safe (None) if local_idx is valid but str_index is invalid
        const auto invalid_plan = vise_vfs::plan_stream_sync(42u, vise_vfs::kInvalidStrIndex, false);
        check(invalid_plan.action == vise_vfs::StreamSyncAction::None,
              "hardening: plan_stream_sync returns None when str_index is kInvalidStrIndex");
    }
}

// A slot call still in flight after unbind() holds BindingState::index, a raw pointer into
// the plugin runtime, so shutdown must leak the runtime instead of freeing it under the call.
void test_shutdown_runtime_leaks_on_drain_timeout() {
    struct FakeRuntime {
        explicit FakeRuntime(std::atomic<int>& d) : destroyed(d) {}
        ~FakeRuntime() { destroyed.fetch_add(1, std::memory_order_relaxed); }
        vise_vfs::VfsIndex index;
        std::atomic<int>& destroyed;
    };
    std::atomic<int> destroyed{0};

    std::array<void*, vise_vfs::kFiDeviceVtableSlotCount> local_vt{};
    local_vt.fill(reinterpret_cast<void*>(&mock_stub_slot));
    local_vt[vise_vfs::fi_slot::kGetFileSize] = reinterpret_cast<void*>(&stress_get_file_size);
    vise_vfs::FiDeviceObject mock_local{local_vt.data()};

    auto rt = std::make_unique<FakeRuntime>(destroyed);
    check(rt->index.insert_override("common:/data/handling.meta", "F:/mods/common/data/handling.meta"),
          "shutdown: insert override");
    vise_vfs::LooseFileDevice loose;
    check(loose.bind(&mock_local, &rt->index), "shutdown: wrapper bound to runtime index");

    using GetSizeFn = uint64_t (*)(vise_vfs::FiDeviceObject*, const char*);
    auto* dev = loose.as_device();
    auto get_size = reinterpret_cast<GetSizeFn>(dev->vtable[vise_vfs::fi_slot::kGetFileSize]);

    g_stress.reset_gate(true);
    std::thread t_slot([&]() { (void)get_size(dev, "common:/data/handling.meta"); });
    bool entered = false;
    {
        std::unique_lock<std::mutex> lock(g_stress.gate_mutex);
        entered = g_stress.gate_cv.wait_for(lock, std::chrono::milliseconds(2000),
                                            []() { return g_stress.gate_entered; });
    }
    if (!entered) {
        g_stress.release_gate();
        t_slot.join();
        g_stress.reset_gate(false);
        check(false, "shutdown: timed out waiting for slot call to enter mock backend");
        return;
    }

    FakeRuntime* const leaked = rt.get();
    bool unbind_drained = true;
    const bool freed = vise_vfs::shutdown_runtime(std::move(rt), [&](FakeRuntime&) {
        unbind_drained = loose.unbind(std::chrono::milliseconds(1));
        return unbind_drained;
    });
    check(!unbind_drained, "shutdown: unbind(1ms) reports !drained while a slot call is in flight");
    check(!freed, "shutdown: shutdown_runtime reports runtime not freed on drain timeout");
    check(destroyed.load() == 0, "shutdown: runtime leaked, not destroyed, on drain timeout");

    g_stress.release_gate();
    t_slot.join();
    g_stress.reset_gate(false);
    check(loose.unbind(std::chrono::milliseconds(2000)), "shutdown: wrapper drains once call exits");
    delete leaked;  // reclaim what the plugin intentionally leaks

    check(vise_vfs::shutdown_runtime(std::make_unique<FakeRuntime>(destroyed),
                                     [](FakeRuntime&) { return true; }) &&
              destroyed.load() == 2,
          "shutdown: runtime freed once every hook drained");

    FakeRuntime* thrown = nullptr;
    check(!vise_vfs::shutdown_runtime(std::make_unique<FakeRuntime>(destroyed),
                                      [&](FakeRuntime& r) -> bool {
                                          thrown = &r;
                                          throw 1;
                                      }) &&
              destroyed.load() == 2,
          "shutdown: runtime leaked when hook teardown throws");
    delete thrown;
}

// The stream detour reads a few words from the same game structures for every
// file the game registers. Asking the OS about each read costs milliseconds in
// a block of a gigabyte, so a region found readable is asked about again only
// after kRecheckMs, after forget(), or for a read that leaves it.
void test_readable_regions_cache() {
    using vise_vfs::ReadableRegions;
    using vise_vfs::RegionAnswer;
    int queries = 0;
    const auto query = [&queries](uintptr_t addr) noexcept {
        ++queries;
        if (addr >= 0x10000u && addr < 0x50000u)
            return RegionAnswer{true, 0x10000u, 0x50000u};
        if (addr >= 0x60000u && addr < 0x70000u)
            return RegionAnswer{false, 0x60000u, 0x70000u};
        return RegionAnswer{};
    };

    ReadableRegions regions;
    check(regions.check(0x10010u, 8u, 0u, query) && queries == 1,
          "readable regions: first read in a region asks the OS");
    check(regions.check(0x40000u, 8u, 10u, query) && regions.check(0x4FFF8u, 8u, 20u, query) &&
              queries == 1,
          "readable regions: later reads in the same region do not ask again");
    check(!regions.check(0x4FFFCu, 8u, 30u, query) && queries == 2,
          "readable regions: a read that leaves the region asks again and is refused");
    check(!regions.check(0x60010u, 8u, 40u, query) && !regions.check(0x60010u, 8u, 50u, query) &&
              queries == 4,
          "readable regions: an unreadable region is never remembered");
    check(!regions.check(0x90000u, 8u, 60u, query) && queries == 5,
          "readable regions: an unmapped address is refused");
    check(regions.check(0x10010u, 8u, ReadableRegions::kRecheckMs + 1u, query) && queries == 6,
          "readable regions: a remembered region is asked about again after kRecheckMs");
    regions.forget();
    check(regions.check(0x10010u, 8u, ReadableRegions::kRecheckMs + 2u, query) && queries == 7,
          "readable regions: forget() drops every remembered region");
    check(!regions.check(0u, 8u, 0u, query) && !regions.check(0x10010u, 0u, 0u, query) &&
              !regions.check(std::numeric_limits<uintptr_t>::max() - 3u, 8u, 0u, query) &&
              queries == 7,
          "readable regions: null, empty and wrapping reads are refused without asking");

    // More regions than it keeps: the oldest is asked about again, the newest is not.
    int wide_queries = 0;
    const auto wide = [&wide_queries](uintptr_t addr) noexcept {
        ++wide_queries;
        const uintptr_t base = addr & ~uintptr_t{0xFFFFu};
        return RegionAnswer{true, base, base + 0x10000u};
    };
    ReadableRegions many;
    for (std::size_t i = 0; i <= ReadableRegions::kCapacity; ++i)
        (void)many.check(0x100000u + i * 0x10000u, 8u, 0u, wide);
    const int filled = wide_queries;
    check(many.check(0x100000u + ReadableRegions::kCapacity * 0x10000u, 8u, 0u, wide) &&
              wide_queries == filled,
          "readable regions: the newest region stays remembered when full");
    check(many.check(0x100000u, 8u, 0u, wide) && wide_queries == filled + 1,
          "readable regions: the oldest region is dropped when full");
}

void put_u32(std::vector<uint8_t>& bytes, std::size_t off, uint32_t value) {
    std::memcpy(bytes.data() + off, &value, sizeof(value));
}

void put_u64(std::vector<uint8_t>& bytes, std::size_t off, uint64_t value) {
    std::memcpy(bytes.data() + off, &value, sizeof(value));
}

void put_u16(std::vector<uint8_t>& bytes, std::size_t off, uint16_t value) {
    std::memcpy(bytes.data() + off, &value, sizeof(value));
}

void put_ptr(std::vector<uint8_t>& image, std::size_t off, std::size_t target) {
    put_u64(image, off, vise_vfs::kClipVirtualBase + static_cast<uint64_t>(target));
}

std::vector<uint8_t> make_minimal_zcd() {
    std::vector<uint8_t> image(0x3A0u, 0u);
    put_ptr(image, 0x08u, 0x380u); // pgBasePageMap placeholder (0x20 bytes at 0x380)
    image[0x388u] = 1u;            // 1 virtual page, 0 physical pages
    put_ptr(image, 0x38u, 0x330u);
    put_u32(image, 0x40u, 0x000C000Bu);
    put_u32(image, 0x44u, 1u);
    put_ptr(image, 0x48u, 0x268u);
    put_u32(image, 0x50u, 1u);
    put_u32(image, 0x58u, 1u);
    put_u32(image, 0x5Cu, 0x01000000u);
    put_u32(image, 0x68u, 0xA7AEB06Au);
    put_u32(image, 0x6Cu, 2u);
    put_ptr(image, 0x70u, 0x278u);
    put_u16(image, 0x78u, 1u);
    put_u16(image, 0x7Au, 1u);
    put_u32(image, 0x90u, 1u);
    put_u32(image, 0x94u, 0x01000000u);

    put_u32(image, 0xC0u, 1u);
    put_ptr(image, 0xC8u, 0x000u);
    put_u32(image, 0xD0u, 2u);
    put_ptr(image, 0xD8u, 0x34Au);
    put_u16(image, 0xE0u, 15u);
    put_u16(image, 0xE2u, 16u);
    put_u32(image, 0xE4u, 1u);
    put_u32(image, 0x108u, 0x71C21326u);
    put_u32(image, 0x10Cu, 0xA7AEB06Au);
    put_ptr(image, 0x118u, 0x288u);
    put_u16(image, 0x120u, 1u);
    put_u16(image, 0x122u, 1u);
    const float duration = 1.f / 30.f;
    std::memcpy(image.data() + 0x128u, &duration, sizeof(duration));

    put_u32(image, 0x238u, 0x71C21326u);
    put_u32(image, 0x23Cu, 0xA7AEB06Au);
    put_ptr(image, 0x240u, 0x0B0u);
    put_ptr(image, 0x268u, 0x238u);

    const char* dict = "custom@bone";
    const char* clip = "pack:/idle.clip";
    std::memcpy(image.data() + 0x330u, dict, 12u);
    std::memcpy(image.data() + 0x34Au, clip, 16u);

    std::vector<uint8_t> file(16u + image.size(), 0u);
    put_u32(file, 0u, vise_vfs::kRsc8Magic);
    put_u32(file, 4u, 0x00001F41u);
    put_u32(file, 8u, static_cast<uint32_t>(image.size()) | 0x4u);
    put_u32(file, 12u, 0x1u);
    std::memcpy(file.data() + 16u, image.data(), image.size());
    return file;
}

void test_animation_preflight_and_catalog() {
    using namespace vise_vfs;
    check(is_animation_stream_type(kClipDictFileTypeId) &&
              is_animation_stream_type(kNetworkDefFileTypeId) &&
              is_animation_stream_type(kFrameFilterFileTypeId) &&
              is_animation_stream_type(kMotionMatcherFileTypeId) &&
              !is_animation_stream_type(kMapTypesFileTypeId),
          "animation stream type ids are exactly 0x40, 0x43, 0x56, and 0x66");
    check(std::strcmp(animation_stream_kind_name(kClipDictFileTypeId), "clip_dict") == 0 &&
              std::strcmp(animation_stream_kind_name(kNetworkDefFileTypeId), "network_def") == 0 &&
              std::strcmp(animation_stream_kind_name(kFrameFilterFileTypeId), "frame_filter") == 0 &&
              std::strcmp(animation_stream_kind_name(kMotionMatcherFileTypeId), "motion_matcher") == 0 &&
              animation_stream_kind_name(1u) == nullptr,
          "animation stream kind names match the four stores");
    check(kMoveMagic == 0x45566F4Du && kMoveVersion19 == 19u, "MoVE magic and version 19");

    const auto root = std::filesystem::temp_directory_path() / "vise_vfs_unit_anim_stream";
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
    std::filesystem::create_directories(root, ec);
    const auto zcd_path = root / "custom@bone.zcd";
    const auto bad_nibble_path = root / "bad_nibble.zcd";
    const auto short_path = root / "short.zcd";
    const auto cycle_path = root / "cycle.zcd";
    const auto rsc_mrf_path = root / "wrapped.mrf";
    const auto ver18_path = root / "old.mrf";
    const auto ver20_path = root / "new.mrf";
    const auto good_mrf_path = root / "wave.mrf";

    const auto zcd = make_minimal_zcd();
    {
        std::ofstream(zcd_path, std::ios::binary).write(
            reinterpret_cast<const char*>(zcd.data()), static_cast<std::streamsize>(zcd.size()));
        auto nibble = zcd;
        put_u32(nibble, 8u, 0x380u);
        put_u32(nibble, 12u, 0u);
        std::ofstream(bad_nibble_path, std::ios::binary).write(
            reinterpret_cast<const char*>(nibble.data()), static_cast<std::streamsize>(nibble.size()));
        std::ofstream(short_path, std::ios::binary).write(
            reinterpret_cast<const char*>(zcd.data()), 40);
        auto cyc = zcd;
        const uint64_t self = kClipVirtualBase + 0x238u;
        std::memcpy(cyc.data() + 16u + 0x248u, &self, sizeof(self));
        std::ofstream(cycle_path, std::ios::binary).write(
            reinterpret_cast<const char*>(cyc.data()), static_cast<std::streamsize>(cyc.size()));

        std::vector<uint8_t> wrapped(64u, 0u);
        put_u32(wrapped, 0u, kRsc8Magic);
        put_u32(wrapped, 4u, kMoveMagic);
        std::ofstream(rsc_mrf_path, std::ios::binary).write(
            reinterpret_cast<const char*>(wrapped.data()), static_cast<std::streamsize>(wrapped.size()));
        auto write_mrf = [](const std::filesystem::path& path, uint32_t version) {
            std::vector<uint8_t> bytes(0x3Au, 0u);
            const uint32_t magic = kMoveMagic;
            std::memcpy(bytes.data(), &magic, 4u);
            std::memcpy(bytes.data() + 4u, &version, 4u);
            const uint32_t name_hash = 0x11u;
            std::memcpy(bytes.data() + 0x14u, &name_hash, 4u);
            const int32_t size_a = 12;
            std::memcpy(bytes.data() + 0x18u, &size_a, sizeof(size_a));
            std::ofstream(path, std::ios::binary).write(
                reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        };
        write_mrf(ver18_path, 18u);
        write_mrf(ver20_path, 20u);
        write_mrf(good_mrf_path, 19u);
    }

    const auto u8 = [](const std::filesystem::path& path) {
        const auto bytes = path.u8string();
        return std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    };
    const auto good = validate_animation_loose_file(u8(zcd_path), "zcd");
    check(good.ok && good.sys_size == 0x3A0u && good.gfx_size == 0u,
          "valid zcd passes RSC8 magic, version byte 65, and nibble version 65");
    const auto nibble = validate_animation_loose_file(u8(bad_nibble_path), "zcd");
    check(!nibble.ok && nibble.reason != nullptr && std::strstr(nibble.reason, "nibble") != nullptr,
          "zcd with version word 0x1F41 and zero size nibbles is rejected");
    const auto truncated = validate_animation_loose_file(u8(short_path), "zcd");
    check(!truncated.ok && truncated.reason != nullptr && std::strstr(truncated.reason, "truncated") != nullptr,
          "truncated zcd is rejected");
    const auto wrapped = validate_animation_loose_file(u8(rsc_mrf_path), "mrf");
    check(!wrapped.ok && wrapped.reason != nullptr && std::strstr(wrapped.reason, "RSC8") != nullptr,
          "RSC8-wrapped mrf is rejected");
    const auto old_mrf = validate_animation_loose_file(u8(ver18_path), "mrf");
    const auto new_mrf = validate_animation_loose_file(u8(ver20_path), "mrf");
    const auto move = validate_animation_loose_file(u8(good_mrf_path), "mrf");
    check(!old_mrf.ok && !new_mrf.ok && old_mrf.reason != nullptr &&
              std::strstr(old_mrf.reason, "version") != nullptr &&
              move.ok && move.move_name_hash == 0x11u,
          "mrf versions 18 and 20 are rejected and version 19 keeps the name hash");

    std::vector<uint8_t> sys;
    const char* load_reason = nullptr;
    check(load_zcd_system_image(u8(zcd_path), sys, load_reason) && sys.size() == 0x3A0u,
          "zcd system image loads behind the 16-byte RSC8 header");
    const auto parsed = parse_zcd_system_image(sys.data(), sys.size(), "fallback", 0u);
    auto missing_map = sys;
    std::memset(missing_map.data() + 0x08u, 0, 8u);
    const auto rejected_map = parse_zcd_system_image(missing_map.data(), missing_map.size(), "fallback", 0u);
    check(!rejected_map.ok && rejected_map.reason != nullptr &&
              std::strstr(rejected_map.reason, "pgBasePageMap") != nullptr,
          "zcd with null pgBasePageMap (+0x08) is rejected before ClipStore load");
    check(parsed.ok && parsed.dict_name == "custom@bone" && parsed.dict_hash == 0xA7AEB06Au &&
              parsed.clips.size() == 1u && parsed.clips[0].name == "idle" &&
              parsed.clips[0].hash32 == 0x71C21326u && parsed.clips[0].duration > 0.f,
          "minimal zcd extracts custom@bone and clip idle");

    std::vector<uint8_t> cyc_sys(sys);
    const uint64_t self = kClipVirtualBase + 0x238u;
    std::memcpy(cyc_sys.data() + 0x248u, &self, sizeof(self));
    const auto cyclic = parse_zcd_system_image(cyc_sys.data(), cyc_sys.size(), "cycle", 1u);
    check(!cyclic.ok && cyclic.reason != nullptr && std::strstr(cyclic.reason, "cyclic") != nullptr &&
              cyclic.clips.empty(),
          "cyclic zcd bucket list is rejected");
    auto empty_pages = sys;
    empty_pages[0x388u] = 0u;
    const auto no_pages = parse_zcd_system_image(empty_pages.data(), empty_pages.size(), "fallback", 0u);
    check(!no_pages.ok && no_pages.reason != nullptr && std::strstr(no_pages.reason, "virtual pages") != nullptr,
          "zcd pgBasePageMap with zero virtual pages is rejected");
    auto huge_buckets = sys;
    const uint32_t too_many = static_cast<uint32_t>(kMaxClipBuckets) + 1u;
    std::memcpy(huge_buckets.data() + 0x50u, &too_many, sizeof(too_many));
    const auto implausible = parse_zcd_system_image(huge_buckets.data(), huge_buckets.size(), "fallback", 0u);
    check(!implausible.ok && implausible.reason != nullptr &&
              std::strstr(implausible.reason, "plausible") != nullptr,
          "zcd bucket count above 4096 is rejected");

    AnimStreamCatalog catalog;
    StreamEntry entry{};
    entry.local_utf8_path = u8(zcd_path);
    entry.stem = "custom@bone";
    entry.ext = "zcd";
    entry.file_type_id = kClipDictFileTypeId;
    entry.hash32 = 0u;
    entry.str_index = 12345u;
    const uint64_t before = catalog.generation();
    catalog.record(entry.file_type_id, entry.ext, entry.stem, entry.hash32, entry.str_index, true,
                   entry.local_utf8_path);
    check(catalog.generation() == before + 1u, "catalog generation increases when an asset is recorded");
    const std::string json = catalog.snapshot_json();
    check(json.front() == '[' && json.back() == ']' &&
              json.find("\"kind\":\"clip_dict\"") != std::string::npos &&
              json.find("\"name\":\"custom@bone\"") != std::string::npos &&
              json.find("\"hash32\":2813243498") != std::string::npos &&
              json.find("\"str_index\":12345") != std::string::npos &&
              json.find("\"addon\":true") != std::string::npos &&
              json.find("\"name\":\"idle\"") != std::string::npos &&
              json.find("\"hash32\":1908544294") != std::string::npos,
          "catalog JSON contains the clip dictionary and idle clip");

    char tiny[8]{};
    const std::size_t need = catalog.copy_snapshot_json(tiny, sizeof(tiny));
    check(need == json.size() && tiny[sizeof(tiny) - 1u] == '\0' &&
              std::strncmp(tiny, json.c_str(), sizeof(tiny) - 1u) == 0,
          "copy_snapshot_json reports the full length and writes a truncated NUL-terminated prefix");
    std::vector<char> full(need + 1u, '\x1');
    const std::size_t again = catalog.copy_snapshot_json(full.data(), full.size());
    check(again == need && std::string(full.data()) == json,
          "copy_snapshot_json round-trips the catalog JSON");
    check(catalog.copy_snapshot_json(nullptr, 0u) == need, "NULL snapshot buffer only reports the length");
    const auto paired = catalog.published_snapshot();
    check(paired && paired->generation == catalog.generation() && paired->json == json,
          "published catalog generation and JSON are one snapshot");
    {
        std::atomic<int> bad_snaps{0};
        std::atomic<bool> run{true};
        std::thread writer([&]() {
            for (int i = 0; i < 80 && run.load(); ++i) {
                catalog.record(kNetworkDefFileTypeId, "mrf", "wave", static_cast<uint32_t>(i + 1),
                               9u, false, u8(good_mrf_path));
            }
        });
        std::thread reader([&]() {
            for (int i = 0; i < 80; ++i) {
                const uint64_t before_gen = catalog.generation();
                const auto mid = catalog.published_snapshot();
                const uint64_t after_gen = catalog.generation();
                char buf[32];
                const std::size_t n = catalog.copy_snapshot_json(buf, sizeof(buf));
                const bool torn = before_gen == after_gen &&
                                  (!mid || mid->generation != before_gen || mid->json.empty() ||
                                   mid->json.front() != '[' || mid->json.back() != ']');
                if (torn || n == 0u || buf[sizeof(buf) - 1u] != '\0') {
                    bad_snaps.fetch_add(1);
                }
            }
        });
        writer.join();
        run.store(false);
        reader.join();
        check(bad_snaps.load() == 0, "catalog ABI snapshot stays a complete JSON array under concurrent record");
    }

    AnimCatalogEntry escaped{};
    escaped.file_type_id = kNetworkDefFileTypeId;
    escaped.name = "a\"b\n";
    escaped.hash32 = 1u;
    escaped.str_index = 2u;
    escaped.addon = false;
    escaped.path = "C:\\mods\\a\"b";
    AnimClipRecord bad_duration{};
    bad_duration.name = "nan";
    bad_duration.hash32 = 3u;
    bad_duration.duration = std::numeric_limits<float>::infinity();
    escaped.clips.push_back(bad_duration);
    std::string escaped_json;
    append_catalog_entry_json(escaped_json, escaped);
    check(escaped_json.find("C:\\\\mods\\\\a\\\"b") != std::string::npos &&
              escaped_json.find("a\\\"b\\n") != std::string::npos &&
              escaped_json.find("\"duration\":0") != std::string::npos,
          "JSON escapes slashes, quotes, and control characters and rejects non-finite durations");

    StreamIndex index;
    MockStreamBackend backend;
    std::vector<StreamEventKind> events;
    std::size_t bad_idx = 0u;
    check(index.add_entry(u8(bad_nibble_path), "bad_nibble", "zcd", 0u, &bad_idx),
          "bad nibble zcd can be indexed");
    backend.raw_files[u8(bad_nibble_path)] = {9u, {kClipDictFileTypeId, 1u, 1u, true}};
    StreamRouter router(&index, &backend, &mock_stream_log_collector, &events);
    std::size_t failures = 0u;
    check(router.bind_pending(&failures) == 0u && failures == 1u, "bind_pending refuses the bad zcd before RawStreamer");
    StreamEntry failed{};
    check(index.get_entry(bad_idx, failed) && failed.state == StreamEntryState::Failed &&
              !events.empty() && events.front() == StreamEventKind::BindFailed,
          "bad zcd is marked Failed and emits BindFailed");
    std::size_t cycle_idx = 0u;
    check(index.add_entry(u8(cycle_path), "cycle", "zcd", 0u, &cycle_idx), "cyclic zcd can be indexed");
    backend.raw_files[u8(cycle_path)] = {10u, {kClipDictFileTypeId, 2u, 2u, true}};
    events.clear();
    failures = 0u;
    check(router.bind_pending(&failures) == 0u && failures == 1u, "bind_pending refuses a cyclic zcd before RawStreamer");
    StreamEntry cycle_entry{};
    check(index.get_entry(cycle_idx, cycle_entry) && cycle_entry.state == StreamEntryState::Failed &&
              !events.empty() && events.front() == StreamEventKind::BindFailed,
          "cyclic zcd is marked Failed and emits BindFailed");
    std::size_t good_idx = 0u;
    check(index.add_entry(u8(zcd_path), "custom@bone", "zcd", 0u, &good_idx), "valid zcd can be indexed");
    backend.raw_files[u8(zcd_path)] = {11u, {kClipDictFileTypeId, 3u, 3u, true}};
    failures = 0u;
    check(router.bind_pending(&failures) == 1u && failures == 0u, "bind_pending accepts a zcd with a real clip table");
    StreamEntry good_entry{};
    check(index.get_entry(good_idx, good_entry) && good_entry.state == StreamEntryState::BoundToRaw,
          "valid zcd is bound after the clip-table guardrail");

    std::vector<uint8_t> zfd(32u, 0u);
    put_u32(zfd, 0u, kRsc8Magic);
    put_u32(zfd, 4u, 6u);
    put_u32(zfd, 8u, 0x10u);
    put_u32(zfd, 12u, 6u);
    const auto zfd_path = root / "filter.zfd";
    std::ofstream(zfd_path, std::ios::binary).write(
        reinterpret_cast<const char*>(zfd.data()), static_cast<std::streamsize>(zfd.size()));
    check(validate_animation_loose_file(u8(zfd_path), "zfd").ok, "zfd RSC8 version 6 passes preflight");

    std::vector<uint8_t> zmmd(32u, 0u);
    put_u32(zmmd, 0u, kRsc8Magic);
    put_u32(zmmd, 4u, 36u);
    put_u32(zmmd, 8u, 0x12u);
    put_u32(zmmd, 12u, 4u);
    const auto zmmd_path = root / "match.zmmd";
    std::ofstream(zmmd_path, std::ios::binary).write(
        reinterpret_cast<const char*>(zmmd.data()), static_cast<std::streamsize>(zmmd.size()));
    check(validate_animation_loose_file(u8(zmmd_path), "zmmd").ok, "zmmd RSC8 version 36 passes preflight");

    StreamScanStats stats{};
    stats.file_count = 4u;
    StreamStateCounts counts{};
    counts.total = 4u;
    counts.bound_to_raw = 2u;
    const std::string menu = format_layer2_menu_status(stats, counts, true, false, true, 2u, 1u);
    check(menu.size() <= 80u && menu.find("cd 2") != std::string::npos && menu.find("mv 1") != std::string::npos,
          "layer 2 menu status keeps the animation counts inside 80 characters");

    std::filesystem::remove_all(root, ec);
}

void append_u8(std::vector<uint8_t>& bytes, uint8_t value) {
    bytes.push_back(value);
}

void append_u16(std::vector<uint8_t>& bytes, uint16_t value) {
    const std::size_t off = bytes.size();
    bytes.resize(off + sizeof(value));
    put_u16(bytes, off, value);
}

void append_u32(std::vector<uint8_t>& bytes, uint32_t value) {
    const std::size_t off = bytes.size();
    bytes.resize(off + sizeof(value));
    put_u32(bytes, off, value);
}

// 2-state static_pose -> wave_test machine, request "wave", graph name vise_anim_smoke.
std::vector<uint8_t> make_wave_mrf() {
    constexpr uint32_t kRequest = 0x84c5269eu;
    constexpr uint32_t kStatic = 0x4ad75a97u;
    constexpr uint32_t kWaveTest = 0x15697dcfu;
    constexpr uint32_t kMachine = 0x1997df3cu;
    constexpr uint32_t kGraph = 0x374f036au;
    constexpr uint32_t kChildren = 2u;

    const uint32_t transition_words[] = {kWaveTest, 0x8Cu, 0x00100001u, 0x84u, 3u, kRequest};
    std::vector<uint8_t> payload(88u + sizeof(transition_words), 0u);
    put_u32(payload, 8u, kChildren << 16u);
    put_u32(payload, 28u, 0x34u + kChildren * 8u);
    put_u32(payload, 60u, 0x3F800000u);
    put_u32(payload, 72u, 1u);
    put_u32(payload, 76u, 4u + kChildren * 8u);
    put_u32(payload, 80u, kStatic);
    put_u32(payload, 84u, 0x1Cu);
    std::memcpy(payload.data() + 88u, transition_words, sizeof(transition_words));
    put_u32(payload, 0u, static_cast<uint32_t>(payload.size()));

    std::vector<uint8_t> nodes;
    append_u16(nodes, 1u);
    append_u16(nodes, 0u);
    append_u32(nodes, kMachine);
    nodes.insert(nodes.end(), payload.begin(), payload.end());

    const auto append_state = [&](uint32_t name) {
        std::vector<uint8_t> body;
        append_u32(body, 0u);
        append_u32(body, 1u << 16u);
        append_u32(body, 0u);
        append_u32(body, 0u);
        append_u32(body, 0u);
        append_u32(body, 0u);
        append_u32(body, 0x0Cu);
        append_u32(body, 8u);
        append_u32(body, 1u);
        append_u32(body, 0x1Cu);
        append_u32(body, 0x01000001u);
        append_u32(body, 0u);
        append_u32(body, name);
        append_u32(body, 0u);
        append_u32(body, 0u);
        append_u32(body, 0u);
        const uint32_t size = 4u + static_cast<uint32_t>(body.size());
        append_u16(nodes, 0x16u);
        append_u16(nodes, 0u);
        append_u32(nodes, name);
        append_u32(nodes, size);
        nodes.insert(nodes.end(), body.begin(), body.end());
    };
    append_state(kStatic);
    append_state(kWaveTest);

    const int32_t size_a = static_cast<int32_t>(12 + 4 + nodes.size());
    const int32_t size_b = 0;
    std::vector<uint8_t> file(0x20u, 0u);
    put_u32(file, 0u, vise_vfs::kMoveMagic);
    put_u32(file, 4u, vise_vfs::kMoveVersion19);
    put_u32(file, 0x14u, kGraph);
    std::memcpy(file.data() + 0x18u, &size_a, sizeof(size_a));
    std::memcpy(file.data() + 0x1Cu, &size_b, sizeof(size_b));
    append_u32(file, 1u);
    append_u32(file, kRequest);
    append_u32(file, 0u);
    append_u32(file, 0u);
    append_u32(file, 1u);
    append_u32(file, kRequest);
    append_u8(file, 7u);
    append_u8(file, 0u);
    append_u8(file, 0u);
    append_u32(file, 0u);
    append_u32(file, 0u);
    file.insert(file.end(), nodes.begin(), nodes.end());
    return file;
}

std::vector<uint8_t> make_typed_signal_mrf(uint8_t sig_type) {
    const int32_t size_a = 12;
    const int32_t size_b = 0;
    std::vector<uint8_t> file(0x20u, 0u);
    put_u32(file, 0u, vise_vfs::kMoveMagic);
    put_u32(file, 4u, vise_vfs::kMoveVersion19);
    put_u32(file, 0x14u, 0x55u);
    std::memcpy(file.data() + 0x18u, &size_a, sizeof(size_a));
    std::memcpy(file.data() + 0x1Cu, &size_b, sizeof(size_b));
    append_u32(file, 0u);
    append_u32(file, 0u);
    append_u32(file, 0u);
    append_u32(file, 1u);
    append_u32(file, 0xA1B2C3D4u);
    append_u8(file, sig_type);
    append_u8(file, 0u);
    append_u8(file, 0u);
    append_u32(file, 0u);
    append_u32(file, 0u);
    return file;
}

void test_mrf_network_catalog() {
    using namespace vise_vfs;
    const auto wave = make_wave_mrf();
    const auto parsed = parse_move_network(wave.data(), wave.size());
    check(parsed.ok && parsed.reason == nullptr && parsed.name_hash == 0x374f036au &&
              parsed.signals.size() == 1u && parsed.signals[0].hash == 0x84c5269eu &&
              parsed.signals[0].type == 7u && parsed.has_state_machine && parsed.state_count == 2u,
          "MoVE v19 wave graph exposes the request hash and two states");
    check(std::strcmp(move_signal_kind_name(7u), "request") == 0 &&
              std::strcmp(move_signal_kind_name(0u), "bool") == 0 &&
              move_signal_kind_name(9u) == nullptr,
          "signal kinds cover bool, float, int, hash, and request");

    auto truncated = wave;
    truncated.resize(20u);
    const auto short_net = parse_move_network(truncated.data(), truncated.size());
    check(!short_net.ok && short_net.reason != nullptr && std::strstr(short_net.reason, "truncated") != nullptr,
          "truncated MoVE header is rejected");

    auto bad_magic = wave;
    bad_magic[0] = static_cast<uint8_t>('X');
    const auto magic = parse_move_network(bad_magic.data(), bad_magic.size());
    check(!magic.ok && magic.reason != nullptr && std::strstr(magic.reason, "magic") != nullptr,
          "MoVE magic mismatch is rejected");

    auto wrapped = wave;
    put_u32(wrapped, 0u, kRsc8Magic);
    const auto rsc = parse_move_network(wrapped.data(), wrapped.size());
    check(!rsc.ok && rsc.reason != nullptr && std::strstr(rsc.reason, "RSC8") != nullptr,
          "RSC8 bytes are not parsed as a MoVE signal table");

    auto old_ver = wave;
    put_u32(old_ver, 4u, 18u);
    const auto ver = parse_move_network(old_ver.data(), old_ver.size());
    check(!ver.ok && ver.reason != nullptr && std::strstr(ver.reason, "version") != nullptr,
          "MoVE version 18 is rejected");

    auto leftover = wave;
    leftover.push_back(0u);
    const auto extra = parse_move_network(leftover.data(), leftover.size());
    check(!extra.ok && extra.reason != nullptr && std::strstr(extra.reason, "leftover") != nullptr,
          "bytes after a closed MoVE network are rejected");

    std::vector<uint8_t> huge_count(0x28u, 0u);
    put_u32(huge_count, 0u, kMoveMagic);
    put_u32(huge_count, 4u, kMoveVersion19);
    const int32_t size_a = 12;
    std::memcpy(huge_count.data() + 0x18u, &size_a, sizeof(size_a));
    put_u32(huge_count, 0x20u, 0xFFFFFFFFu);
    const auto implausible = parse_move_network(huge_count.data(), huge_count.size());
    check(!implausible.ok && implausible.signals.empty(),
          "an implausible countA does not allocate or crash");

    auto cut_sig = make_typed_signal_mrf(9u);
    check(cut_sig.size() > 6u, "typed signal fixture is larger than a header");
    cut_sig.resize(cut_sig.size() - 6u);
    const auto cut = parse_move_network(cut_sig.data(), cut_sig.size());
    check(!cut.ok && cut.reason != nullptr && std::strstr(cut.reason, "truncated") != nullptr,
          "a signal record cut mid-word is rejected");

    const auto typed = make_typed_signal_mrf(9u);
    const auto type9 = parse_move_network(typed.data(), typed.size());
    check(type9.ok && type9.signals.size() == 1u && type9.signals[0].hash == 0xA1B2C3D4u &&
              type9.signals[0].type == 9u && !type9.has_state_machine,
          "an unknown signal type parses and does not invent a state machine");

    const auto root = std::filesystem::temp_directory_path() / "vise_vfs_unit_mrf_catalog";
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
    std::filesystem::create_directories(root, ec);
    const auto wave_path = root / "vise_anim_smoke.mrf";
    const auto empty_path = root / "empty.mrf";
    const auto bad_path = root / "cut.mrf";
    {
        std::ofstream(wave_path, std::ios::binary).write(
            reinterpret_cast<const char*>(wave.data()), static_cast<std::streamsize>(wave.size()));
        std::vector<uint8_t> empty(0x3Au, 0u);
        put_u32(empty, 0u, kMoveMagic);
        put_u32(empty, 4u, kMoveVersion19);
        put_u32(empty, 0x14u, 0x11u);
        const int32_t empty_size_a = 12;
        std::memcpy(empty.data() + 0x18u, &empty_size_a, sizeof(empty_size_a));
        std::ofstream(empty_path, std::ios::binary).write(
            reinterpret_cast<const char*>(empty.data()), static_cast<std::streamsize>(empty.size()));
        std::ofstream(bad_path, std::ios::binary).write(
            reinterpret_cast<const char*>(truncated.data()), static_cast<std::streamsize>(truncated.size()));
    }
    const auto u8 = [](const std::filesystem::path& path) {
        const auto bytes = path.u8string();
        return std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    };
    const auto on_disk = validate_animation_loose_file(u8(wave_path), "mrf");
    const auto empty_ok = validate_animation_loose_file(u8(empty_path), "mrf");
    const auto bad_file = validate_animation_loose_file(u8(bad_path), "mrf");
    check(on_disk.ok && on_disk.move_name_hash == 0x374f036au && empty_ok.ok && empty_ok.move_name_hash == 0x11u &&
              !bad_file.ok && bad_file.reason != nullptr,
          "loose-file preflight accepts a closed MoVE v19 graph and rejects a truncated one");

    AnimStreamCatalog catalog;
    catalog.record(kNetworkDefFileTypeId, "mrf", "vise_anim_smoke", 0u, 77u, true, u8(wave_path));
    catalog.record(kNetworkDefFileTypeId, "mrf", "empty", 0u, 78u, false, u8(empty_path));
    const std::string json = catalog.snapshot_json();
    check(json.find("\"kind\":\"network_def\"") != std::string::npos &&
              json.find("\"name\":\"vise_anim_smoke\"") != std::string::npos &&
              json.find("\"name_hash\":" + std::to_string(0x374f036au)) != std::string::npos &&
              json.find("\"signal_count\":1") != std::string::npos &&
              json.find("\"hash\":" + std::to_string(0x84c5269eu)) != std::string::npos &&
              json.find("\"kind\":\"request\"") != std::string::npos &&
              json.find("\"state_count\":2") != std::string::npos &&
              json.find("\"version\":19") != std::string::npos &&
              json.find("\"hash32\":" + std::to_string(0x374f036au)) != std::string::npos,
          "catalog JSON publishes the network version, name hash, request signal, and state count");

    bool saw_empty = false;
    for (const auto& entry : catalog.entries()) {
        if (entry.path != u8(empty_path)) {
            continue;
        }
        const std::string one = catalog.entry_json(entry);
        saw_empty = one.find("\"signal_count\":0") != std::string::npos &&
                    one.find("\"signals\":[]") != std::string::npos &&
                    one.find("state_count") == std::string::npos &&
                    one.find("\"version\":19") != std::string::npos &&
                    one.find("\"name_hash\":17") != std::string::npos;
    }
    check(saw_empty, "a graph with no StateMachine omits state_count, keeps version 19, and still lists zero signals");

    AnimStreamCatalog typed_catalog;
    const auto type_path = root / "typed.mrf";
    std::ofstream(type_path, std::ios::binary).write(
        reinterpret_cast<const char*>(typed.data()), static_cast<std::streamsize>(typed.size()));
    typed_catalog.record(kNetworkDefFileTypeId, "mrf", "typed", 9u, 3u, true, u8(type_path));
    const std::string type_json = typed_catalog.snapshot_json();
    check(type_json.find("\"kind\":\"type_9\"") != std::string::npos &&
              type_json.find("\"hash\":" + std::to_string(0xA1B2C3D4u)) != std::string::npos,
          "unknown signal types are exported as type_N");

    check(should_emit_animgraph_registered(StreamEventKind::RegisteredAddon, kNetworkDefFileTypeId, "mrf") &&
              should_emit_animgraph_registered(StreamEventKind::InterceptedAtMount, kInvalidFileTypeId, "mrf") &&
              !should_emit_animgraph_registered(StreamEventKind::ReplacedLate, kNetworkDefFileTypeId, "mrf") &&
              !should_emit_animgraph_registered(StreamEventKind::RegisteredAddon, kClipDictFileTypeId, "zcd") &&
              std::strcmp(kAnimGraphRegisteredEvent, "vise.vfs.animgraph_registered") == 0,
          "animgraph_registered fires only when a .mrf is registered or intercepted at mount");

    StreamIndex index;
    MockStreamBackend backend;
    std::vector<StreamEventKind> events;
    std::size_t bad_idx = 0u;
    check(index.add_entry(u8(bad_path), "cut", "mrf", 0u, &bad_idx), "truncated mrf can be indexed");
    backend.raw_files[u8(bad_path)] = {20u, {kNetworkDefFileTypeId, 1u, 1u, false}};
    StreamRouter router(&index, &backend, &mock_stream_log_collector, &events);
    std::size_t failures = 0u;
    check(router.bind_pending(&failures) == 0u && failures == 1u,
          "bind_pending refuses a truncated mrf before RawStreamer");
    StreamEntry failed{};
    check(index.get_entry(bad_idx, failed) && failed.state == StreamEntryState::Failed &&
              !events.empty() && events.front() == StreamEventKind::BindFailed,
          "truncated mrf is marked Failed and emits BindFailed");

    std::filesystem::remove_all(root, ec);
}

void test_stream_path_and_map_guardrails() {
    using namespace vise_vfs;
    const auto root = std::filesystem::temp_directory_path() / "vise_vfs_unit_stream_guard";
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
    std::filesystem::create_directories(root / "packA", ec);
    std::filesystem::create_directories(root / "packB", ec);
    {
        std::ofstream(root / "packA" / "foo.zcd", std::ios::binary) << "a";
        std::ofstream(root / "packB" / "Foo.ZCD", std::ios::binary) << "bb";
        const std::filesystem::path unicode_name =
            root / std::filesystem::path(std::u8string(u8"caf\u00e9.zft"));
        std::ofstream(unicode_name, std::ios::binary) << "utf8";
    }

    StreamIndex index;
    const auto stats = index.scan(root);
    check(stats.file_count == 2u && stats.skipped_stem_collisions == 1u &&
              stats.stem_collisions.size() == 1u,
          "duplicate foo.zcd stems collapse to the first sorted path");
    bool named_winner = false;
    for (const auto& note : stats.stem_collisions) {
        if (note.find("foo.zcd kept '") != std::string::npos &&
            note.find("packA") != std::string::npos &&
            note.find("skipped '") != std::string::npos) {
            named_winner = true;
        }
    }
    check(named_winner, "stem collision warning names the pack that won and the pack that was skipped");
    const auto entries = index.snapshot_entries();
    bool saw_unicode = false;
    bool saw_foo = false;
    for (const auto& entry : entries) {
        if (entry.stem == "foo" && entry.ext == "zcd") {
            saw_foo = entry.local_utf8_path.find("packA") != std::string::npos;
        }
        if (entry.stem == "caf\xC3\xA9" && entry.ext == "zft") {
            saw_unicode = true;
        }
    }
    check(saw_foo && saw_unicode, "UTF-8 stream names are indexed and the winning stem is packA/foo.zcd");

    auto write_rsc = [](const std::filesystem::path& path, uint32_t version, uint32_t sys_size,
                        uint64_t name_hash, std::size_t physical) {
        std::vector<uint8_t> bytes(physical, 0u);
        const uint32_t magic = kRsc8Magic;
        const uint32_t sys_flags = (sys_size & 0x7FFFFFF0u) | ((version >> 4) & 0xFu);
        const uint32_t gfx_flags = version & 0xFu;
        if (bytes.size() >= 16u) {
            std::memcpy(bytes.data(), &magic, 4u);
            std::memcpy(bytes.data() + 4u, &version, 4u);
            std::memcpy(bytes.data() + 8u, &sys_flags, 4u);
            std::memcpy(bytes.data() + 12u, &gfx_flags, 4u);
        }
        if (bytes.size() >= 16u + 0x18u) {
            std::memcpy(bytes.data() + 16u + 0x10u, &name_hash, 8u);
        }
        std::ofstream(path, std::ios::binary).write(
            reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    };
    const auto good_zmap = root / "packA" / "tile.zmap";
    const auto bad_hash = root / "packA" / "zero.zmap";
    const auto short_zmap = root / "packA" / "short.zmap";
    const auto good_zbn = root / "packA" / "tile.zbn";
    const auto bad_zbn = root / "packA" / "old.zbn";
    write_rsc(good_zmap, 0x11u, 0x20u, 0x1122334455667788ULL, 16u + 0x20u);
    write_rsc(bad_hash, 0x11u, 0x20u, 0u, 16u + 0x20u);
    write_rsc(short_zmap, 0x11u, 0x100u, 0x1ULL, 40u);
    write_rsc(good_zbn, kStaticBoundsResourceVersion, 0x20u, 0x1ULL, 16u + 0x20u);
    write_rsc(bad_zbn, 0x30u, 0x20u, 0x1ULL, 16u + 0x20u);

    const auto u8 = [](const std::filesystem::path& path) {
        const auto bytes = path.u8string();
        return std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    };
    const auto zmap_ok = validate_map_loose_file(u8(good_zmap), "zmap");
    const auto zmap_hash = validate_map_loose_file(u8(bad_hash), "zmap");
    const auto zmap_short = validate_map_loose_file(u8(short_zmap), "zmap");
    const auto zbn_ok = validate_map_loose_file(u8(good_zbn), "zbn");
    const auto zbn_ver = validate_map_loose_file(u8(bad_zbn), "zbn");
    check(zmap_ok.ok && zmap_ok.name_hash64 == 0x1122334455667788ULL && zmap_ok.resource_version == 0x11u,
          "zmap with RSC8 header and nonzero name hash64 passes");
    check(!zmap_hash.ok && zmap_hash.reason != nullptr && std::strstr(zmap_hash.reason, "hash64") != nullptr,
          "zmap with a zero name hash64 is rejected");
    check(!zmap_short.ok && zmap_short.reason != nullptr && std::strstr(zmap_short.reason, "truncated") != nullptr,
          "truncated zmap is rejected");
    check(zbn_ok.ok && zbn_ok.resource_version == kStaticBoundsResourceVersion,
          "zbn RSC8 version 47 passes");
    check(!zbn_ver.ok && zbn_ver.reason != nullptr && std::strstr(zbn_ver.reason, "47") != nullptr,
          "zbn with a different RSC8 version is rejected");

    StreamIndex map_index;
    std::size_t bad_idx = 0u;
    check(map_index.add_entry(u8(bad_hash), "zero", "zmap", 64u, &bad_idx), "bad zmap can be indexed");
    MockStreamBackend backend;
    backend.raw_files[u8(bad_hash)] = {7u, {kMapDataFileTypeId, 1u, 1u, true, 0x11u}};
    std::vector<StreamEventKind> events;
    StreamRouter router(&map_index, &backend, &mock_stream_log_collector, &events);
    std::size_t failures = 0u;
    check(router.bind_pending(&failures) == 0u && failures == 1u && backend.raw_files.count(u8(bad_hash)) == 1u,
          "bind_pending skips a corrupt zmap before RawStreamer");
    StreamEntry failed{};
    check(map_index.get_entry(bad_idx, failed) && failed.state == StreamEntryState::Failed &&
              !events.empty() && events.front() == StreamEventKind::BindFailed,
          "corrupt zmap is marked Failed and logs BindFailed");

    std::filesystem::remove_all(root, ec);
}

void test_phase2_probe() {
    using namespace vise_vfs;
    struct Directory {
        std::filesystem::path file;
        int closes = 0;
        bool selected = true;
        Directory* select(std::string_view path) noexcept {
            return selected && path == "visetest:/probe.bin" ? this : nullptr;
        }
        Directory* provider() noexcept { return this; }
        bool regular(Directory*, const char*) noexcept {
            std::error_code ec;
            return std::filesystem::is_regular_file(file, ec);
        }
        std::optional<FILE*> open(Directory*, const char*) noexcept {
            FILE* handle = nullptr;
#if defined(_MSC_VER)
            if (_wfopen_s(&handle, file.c_str(), L"rb") != 0) {
                return std::nullopt;
            }
#else
            handle = std::fopen(file.c_str(), "rb");
            if (handle == nullptr) {
                return std::nullopt;
            }
#endif
            return handle;
        }
        int read(Directory*, FILE* handle, char* dst, std::size_t) noexcept {
            const auto n = std::fread(dst, 1, 3, handle);
            return std::ferror(handle) ? -1 : static_cast<int>(n);
        }
        bool close(Directory*, FILE* handle) noexcept {
            ++closes;
            return std::fclose(handle) == 0;
        }
    };
    const auto root = std::filesystem::temp_directory_path() /
                      ("vise-test-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    if (!std::filesystem::create_directory(root)) {
        check(false, "private directory");
        return;
    }
    Directory backend{root / "probe.bin", 0, true};
    const std::string bytes("VISE\0probe", 10);
    std::ofstream(backend.file, std::ios::binary).write(bytes.data(), 10);
    ProviderSession session;
    check(session.begin_publication(), "fixture publication");
    session.finish_publication(true);
    using Probe = Phase2Probe<Directory>;
    Probe probe{session, backend, bytes};
    Probe::dispatch(&probe, 1);
    check(probe.result.load() == ProbeResult::pending, "ignore other phases");
    Probe::dispatch(&probe, 2);
    Probe::dispatch(&probe, 2);
    check(probe.result.load() == ProbeResult::passed && backend.closes == 1,
          "one exact read across short chunks");
    Probe mismatch{session, backend, std::string("VISE")};
    Probe::dispatch(&mismatch, 2);
    check(mismatch.result.load() == ProbeResult::content && backend.closes == 2,
          "reject trailing data and close");
    backend.selected = false;
    Probe missing{session, backend, bytes};
    Probe::dispatch(&missing, 2);
    check(missing.result.load() == ProbeResult::selection && backend.closes == 2,
          "reject missing provider");
    session.stop_acquisitions();
    std::filesystem::remove(backend.file);
    std::filesystem::remove(root);
}

void test_streaming_pool_headroom() {
    using namespace vise_vfs;

    struct Spec {
        uint32_t type_id = 0u;
        uint32_t base_index = 0u;
        uint32_t pool_id = 0u;
        uint32_t capacity = 0u;
        uint32_t capacity_copy = 0u;
        uint32_t used = 0u;
        uint32_t stride = 0u;
        const char* name = "";
        const char* ext = "";
    };

    const auto make_header = [](const Spec& spec) {
        std::array<uint8_t, kStreamingModuleHeaderSize> raw{};
        const auto put_u32 = [&](std::size_t offset, uint32_t value) {
            raw[offset] = static_cast<uint8_t>(value & 0xFFu);
            raw[offset + 1u] = static_cast<uint8_t>((value >> 8) & 0xFFu);
            raw[offset + 2u] = static_cast<uint8_t>((value >> 16) & 0xFFu);
            raw[offset + 3u] = static_cast<uint8_t>((value >> 24) & 0xFFu);
        };
        put_u32(0x08u, spec.base_index);
        put_u32(0x0Cu, spec.pool_id);
        put_u32(0x10u, spec.capacity);
        put_u32(0x30u, spec.type_id);
        put_u32(0x40u, spec.stride);
        put_u32(0x44u, spec.capacity_copy);
        put_u32(0x48u, spec.used);
        if (spec.name != nullptr) {
            for (std::size_t i = 0u; spec.name[i] != '\0' && i < 19u; ++i) {
                raw[0x18u + i] = static_cast<uint8_t>(spec.name[i]);
            }
        }
        if (spec.ext != nullptr) {
            for (std::size_t i = 0u; spec.ext[i] != '\0' && i < 15u; ++i) {
                raw[0x70u + i] = static_cast<uint8_t>(spec.ext[i]);
            }
        }
        return raw;
    };

    const auto expect_pool = [&](const Spec& spec, const char* label) {
        const auto raw = make_header(spec);
        const auto parsed = parse_streaming_module_header(raw.data(), raw.size(), spec.type_id);
        check(parsed.has_value(), label);
        if (!parsed.has_value()) {
            return;
        }
        check(parsed->type_id == spec.type_id && parsed->base_index == spec.base_index &&
                  parsed->pool_id == spec.pool_id && parsed->capacity == spec.capacity &&
                  parsed->used == spec.used &&
                  parsed->free_slots == spec.capacity - spec.used &&
                  parsed->stride == spec.stride && parsed->name == spec.name &&
                  parsed->ext == spec.ext,
              label);
    };

    expect_pool({74u, 748275u, 19u, 7500u, 7500u, 6308u, 16u, "MapTypesStore", "ztyp"},
                "MapTypesStore ztyp header parses with 1192 free");
    expect_pool({3u, 247753u, 5u, 64600u, 64600u, 55488u, 8u, "FragmentStore", "zft"},
                "FragmentStore zft header parses with 9112 free");
    expect_pool({64u, 1165340u, 33u, 800u, 800u, 443u, 16u, "NetworkDefStore", "mrf"},
                "NetworkDefStore mrf header parses with 357 free");

    const auto reject = [&](const Spec& spec, uint32_t expected, std::size_t size, const char* label) {
        const auto raw = make_header(spec);
        check(!parse_streaming_module_header(raw.data(), size, expected).has_value(), label);
    };

    reject({0u, 1u, 1u, 12005u, 28u, 1u, 8u, "Archive", "ztyp"}, 0u, kStreamingModuleHeaderSize,
           "Archive-style +0x10 != +0x44 is rejected");
    reject({79u, 1u, 1u, 33952u, 24480u, 1u, 8u, "NavMeshes", "ztyp"}, 79u, kStreamingModuleHeaderSize,
           "NavMeshes-style +0x10 != +0x44 is rejected");
    reject({100u, 1u, 1u, 33696u, 13u, 1u, 8u, "SpatialNav", "ztyp"}, 100u, kStreamingModuleHeaderSize,
           "SpatialNav-style +0x10 != +0x44 is rejected");

    reject({74u, 748275u, 19u, 7500u, 7500u, 7501u, 16u, "MapTypesStore", "ztyp"}, 74u,
           kStreamingModuleHeaderSize, "used > capacity is rejected");
    reject({74u, 748275u, 19u, 7500u, 7500u, 6308u, 16u, "MapTypesStore", "ztyp"}, 73u,
           kStreamingModuleHeaderSize, "type_id != expected table index is rejected");

    {
        auto raw = make_header({74u, 748275u, 19u, 7500u, 7500u, 6308u, 16u, "MapTypesStore", "ztyp"});
        raw[0x70u] = 0xE9u;
        check(!parse_streaming_module_header(raw.data(), raw.size(), 74u).has_value(),
              "non-ASCII extension is rejected");
    }
    {
        auto raw = make_header({74u, 748275u, 19u, 7500u, 7500u, 6308u, 16u, "MapTypesStore", "ztyp"});
        check(!parse_streaming_module_header(raw.data(), kStreamingModuleHeaderSize - 1u, 74u).has_value(),
              "truncated module header is rejected");
        check(!parse_streaming_module_header(nullptr, kStreamingModuleHeaderSize, 74u).has_value(),
              "null module header is rejected");
        check(!parse_streaming_module_header(nullptr, 0u, 74u).has_value(),
              "null empty module header is rejected");
    }
    {
        auto raw = make_header({74u, 748275u, 19u, 7500u, 7500u, 6308u, 16u, "MapTypesStore", "ztyp"});
        raw[0x18u] = 0x90u;
        const auto parsed = parse_streaming_module_header(raw.data(), raw.size(), 74u);
        check(parsed.has_value() && parsed->name.empty() && parsed->ext == "ztyp" &&
                  parsed->free_slots == 1192u,
              "non-ASCII inline name falls back to empty and keeps the extension");
    }
    {
        Spec full = {74u, 1u, 1u, 2000000u, 2000000u, 2000000u, 4096u, "Edge", "ztyp"};
        const auto raw = make_header(full);
        const auto parsed = parse_streaming_module_header(raw.data(), raw.size(), 74u);
        check(parsed.has_value() && parsed->free_slots == 0u && parsed->stride == 4096u,
              "capacity 2000000, stride 4096, and used == capacity are accepted");
        full.stride = 0u;
        const auto zero_stride = make_header(full);
        check(!parse_streaming_module_header(zero_stride.data(), zero_stride.size(), 74u).has_value(),
              "stride 0 is rejected");
        full.stride = 4097u;
        const auto wide = make_header(full);
        check(!parse_streaming_module_header(wide.data(), wide.size(), 74u).has_value(),
              "stride above 4096 is rejected");
        full.stride = 16u;
        full.capacity = 0u;
        full.capacity_copy = 0u;
        full.used = 0u;
        const auto zero_cap = make_header(full);
        check(!parse_streaming_module_header(zero_cap.data(), zero_cap.size(), 74u).has_value(),
              "capacity 0 is rejected");
    }

    std::vector<StreamingPoolEntry> live;
    const auto push = [&](const char* ext, uint32_t capacity, uint32_t used) {
        StreamingPoolEntry entry;
        entry.ext = ext;
        entry.capacity = capacity;
        entry.used = used;
        entry.free_slots = capacity - used;
        live.push_back(std::move(entry));
    };
    push("zmt", 57000u, 47627u);
    push("zmap", 187000u, 166070u);
    push("mrf", 800u, 443u);
    push("zcd", 85000u, 62385u);
    push("ztd", 9000u, 2481u);
    push("zdd", 24000u, 19500u);
    push("zdr", 172000u, 167897u);
    push("zft", 64600u, 55488u);
    push("ztyp", 7500u, 6308u);
    push("awc", 2048u, 1500u);
    push("dat151", 512u, 460u);
    push("zfd", 13u, 11u);
    const std::string summary = format_addon_pool_headroom_summary(live);
    check(summary ==
              "ztyp=1192/7500 free, zft=9112/64600 free, zdr=4103/172000 free, "
              "zdd=4500/24000 free, ztd=6519/9000 free, zcd=22615/85000 free, mrf=357/800 free, "
              "zmap=20930/187000 free, zmt=9373/57000 free, "
              "awc=548/2048 free, dat151=52/512 free [LOW]",
          "addon headroom summary uses the fixed extension order, includes zdd/awc/dat151, and skips zfd");

    std::vector<StreamingPoolEntry> low;
    const auto push_low = [&](const char* ext, uint32_t capacity, uint32_t free_slots) {
        StreamingPoolEntry entry;
        entry.ext = ext;
        entry.capacity = capacity;
        entry.used = capacity - free_slots;
        entry.free_slots = free_slots;
        low.push_back(std::move(entry));
    };
    push_low("zft", 64600u, 65u);
    push_low("ztyp", 7500u, 64u);
    push_low("mrf", 800u, 0u);
    const std::string low_summary = format_addon_pool_headroom_summary(low);
    check(low_summary == "ztyp=64/7500 free [LOW], zft=65/64600 free, mrf=0/800 free [LOW]",
          "free_slots <= 64 tags that pool [LOW] and 65 stays untagged");
    check(format_addon_pool_headroom_summary({}).empty(), "empty pool list formats as an empty line");
    StreamingPoolEntry untracked;
    untracked.ext = "zfd";
    untracked.capacity = 13u;
    untracked.free_slots = 2u;
    check(format_addon_pool_headroom_summary({untracked}).empty(),
          "untracked extensions do not appear in the addon headroom line");
}

void test_audio_bank_stream_overrides_and_addons() {
    using namespace vise_vfs;

    // Early addon/ matcher recognises audio banks and metadata packs cleanly.
    check(is_early_addon_path("F:/mods/stream/engine_pack/addon/v10_custom.awc") &&
              is_early_addon_path("mods/stream/engine_pack/Addon/v10_custom.dat151") &&
              !is_early_addon_path("F:/mods/stream/engine_pack/adder_engine.awc"),
          "is_early_addon_path classifies addon/ .awc and .dat151 separately from stock overrides");

    std::string stem;
    std::string ext;
    check(parse_stream_relative_path(std::filesystem::path("engine_banks") / "Adder_Engine.AWC", stem, ext) &&
              stem == "adder_engine" && ext == "awc",
          "parse_stream_relative_path normalizes .awc leaf stem and ext");
    check(parse_stream_relative_path(std::filesystem::path("engine_banks") / "Adder_Engine.DAT151", stem, ext) &&
              stem == "adder_engine" && ext == "dat151",
          "parse_stream_relative_path normalizes .dat151 leaf stem and ext");

    StreamIndex index;
    MockStreamBackend backend;
    std::vector<StreamEventKind> events;

    std::size_t idx_stock_awc = 0u;
    std::size_t idx_stock_dat = 0u;
    std::size_t idx_loaded_awc = 0u;
    std::size_t idx_addon_awc = 0u;
    std::size_t idx_addon_dat = 0u;

    check(index.add_entry("F:/mods/stream/engine_banks/adder_engine.awc", "adder_engine", "awc", 65536u,
                          &idx_stock_awc),
          "add stock adder_engine.awc");
    check(index.add_entry("F:/mods/stream/engine_banks/adder_engine.dat151", "adder_engine", "dat151", 4096u,
                          &idx_stock_dat),
          "add stock adder_engine.dat151");
    check(index.add_entry("F:/mods/stream/engine_banks/resident_engine.awc", "resident_engine", "awc", 32768u,
                          &idx_loaded_awc),
          "add already-loaded resident_engine.awc");
    check(index.add_entry("F:/mods/stream/engine_banks/addon/v10_custom.awc", "v10_custom", "awc", 98304u,
                          &idx_addon_awc),
          "add addon v10_custom.awc");
    check(index.add_entry("F:/mods/stream/engine_banks/addon/v10_custom.dat151", "v10_custom", "dat151", 2048u,
                          &idx_addon_dat),
          "add addon v10_custom.dat151");

    // Synthetic type ids as returned dynamically by GetFileTypeId (+0x2C0) at runtime.
    constexpr uint32_t kAwcTypeId = 0x51u;
    constexpr uint32_t kDat151TypeId = 0x52u;

    backend.raw_files["F:/mods/stream/engine_banks/adder_engine.awc"] = {201u, {kAwcTypeId, 0xA101u, 0ULL, false}};
    backend.raw_files["F:/mods/stream/engine_banks/adder_engine.dat151"] = {
        202u, {kDat151TypeId, 0xA102u, 0ULL, false}};
    backend.raw_files["F:/mods/stream/engine_banks/resident_engine.awc"] = {
        203u, {kAwcTypeId, 0xA103u, 0ULL, false}};
    backend.raw_files["F:/mods/stream/engine_banks/addon/v10_custom.awc"] = {
        204u, {kAwcTypeId, 0xA204u, 0ULL, false}};
    backend.raw_files["F:/mods/stream/engine_banks/addon/v10_custom.dat151"] = {
        205u, {kDat151TypeId, 0xA205u, 0ULL, false}};

    // Stock RPF mount handles for adder_engine.awc and adder_engine.dat151.
    constexpr uint32_t kRpfAdderAwc = (5u << 16u) | 10u;
    constexpr uint32_t kRpfAdderDat = (5u << 16u) | 11u;
    backend.rpf_assets[kRpfAdderAwc] = {kAwcTypeId, 0xA101u, 0ULL, false};
    backend.rpf_assets[kRpfAdderDat] = {kDat151TypeId, 0xA102u, 0ULL, false};

    // resident_engine.awc is already loaded -> must skip without calling RegisterStreamingFile or ReplaceHandle.
    backend.existing_slots[MockStreamBackend::slot_key(kAwcTypeId, 0xA103u)] = {true, 77u, 9100u, true};
    // addon/ v10_custom.* intentionally absent from existing_slots -> localIdx == 0x3FFFFF (brand-new addon).

    StreamRouter router(&index, &backend, &mock_stream_log_collector, &events);
    std::size_t bind_failures = 0u;
    check(router.bind_pending(&bind_failures) == 5u && bind_failures == 0u,
          "bind_pending bound all 5 .awc/.dat151 entries cleanly");

    // Boot-time mount intercept for stock engine bank + metadata.
    uint32_t str_awc = kInvalidStrIndex;
    uint32_t str_dat = kInvalidStrIndex;
    check(router.on_register_streaming_file(kRpfAdderAwc, str_awc) &&
              backend.registered_handles.back() == 201u,
          "stock adder_engine.awc intercepted at mount and rebound to rawIdx=201");
    check(router.on_register_streaming_file(kRpfAdderDat, str_dat) &&
              backend.registered_handles.back() == 202u,
          "stock adder_engine.dat151 intercepted at mount and rebound to rawIdx=202");

    StreamEntry e{};
    check(index.get_entry(idx_stock_awc, e) && e.state == StreamEntryState::InterceptedAtMount &&
              e.str_index == str_awc,
          "adder_engine.awc transitioned to InterceptedAtMount");
    check(index.get_entry(idx_stock_dat, e) && e.state == StreamEntryState::InterceptedAtMount &&
              e.str_index == str_dat,
          "adder_engine.dat151 transitioned to InterceptedAtMount");

    // Sync pending: addon/ v10_custom.awc + .dat151 take localIdx == 0x3FFFFF path; resident_engine.awc skips.
    const std::size_t regs_before_sync = backend.registered_handles.size();
    const auto sync = router.sync_pending();
    check(sync.addons_registered == 2u && sync.skipped_loaded == 1u && sync.late_replacements == 0u &&
              sync.failures == 0u,
          "sync_pending registered 2 addon audio assets and skipped 1 already-loaded bank");
    check(backend.replace_calls.empty(),
          "already-loaded .awc did not invoke replace_object_handle");
    check(backend.registered_handles.size() == regs_before_sync + 2u,
          "already-loaded .awc did not re-invoke RegisterStreamingFile (no int3 crash)");

    check(index.get_entry(idx_loaded_awc, e) && e.state == StreamEntryState::SkippedLoaded &&
              e.str_index == 9100u,
          "resident_engine.awc marked SkippedLoaded");
    check(index.get_entry(idx_addon_awc, e) && e.state == StreamEntryState::RegisteredAddon &&
              valid_stream_index(e.str_index),
          "addon/v10_custom.awc registered via localIdx==0x3FFFFF addon path");
    check(index.get_entry(idx_addon_dat, e) && e.state == StreamEntryState::RegisteredAddon &&
              valid_stream_index(e.str_index),
          "addon/v10_custom.dat151 registered via localIdx==0x3FFFFF addon path");
}

} // namespace

#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  if defined(PSAPI_VERSION) && PSAPI_VERSION < 2
#    undef PSAPI_VERSION
#  endif
#  ifndef PSAPI_VERSION
#    define PSAPI_VERSION 2
#  endif
#  include <Windows.h>
#  include <psapi.h>
#endif

namespace {

// Same order as find_scarlett_game_base: a loader-module hit wins over any
// earlier VirtualQuery hit. Query entries are already fingerprint matches.
// An empty module list (enum failed or found nothing) falls through. A
// MEM_IMAGE hit beats an earlier non-image hit; a lone non-image hit is kept
// for loaders that never register the image.
enum class ScarlettMapKind { Image, Other };

struct ScarlettQueryHit {
    uintptr_t base = 0u;
    ScarlettMapKind kind = ScarlettMapKind::Other;
};

uintptr_t select_scarlett_base(const uintptr_t* modules, std::size_t module_count,
                               const ScarlettQueryHit* query, std::size_t query_count) noexcept {
    if (modules != nullptr) {
        for (std::size_t i = 0; i < module_count; ++i) {
            if (modules[i] != 0u) {
                return modules[i];
            }
        }
    }
    uintptr_t plain = 0u;
    if (query != nullptr) {
        for (std::size_t i = 0; i < query_count; ++i) {
            if (query[i].base == 0u) {
                continue;
            }
            if (query[i].kind == ScarlettMapKind::Image) {
                return query[i].base;
            }
            if (plain == 0u) {
                plain = query[i].base;
            }
        }
    }
    return plain;
}

std::size_t clamped_module_slots(std::size_t buf_slots, std::uint32_t need_bytes) noexcept {
    constexpr std::size_t slot_bytes = sizeof(void*);
    return std::min(buf_slots, static_cast<std::size_t>(need_bytes / slot_bytes));
}

void test_attach_retry() {
    vise_vfs::AttachRetry retry;
    constexpr uint64_t expected[] = {30, 90, 210, 450, 930, 1890, 3810};
    unsigned attempts = 0;
    unsigned give_ups = 0;
    for (uint64_t tick = 0; tick <= 100000; ++tick) {
        if (!retry.due(tick)) continue;
        check(attempts < std::size(expected) && tick == expected[attempts],
              "attach retry uses exponential tick intervals");
        ++attempts;
        if (retry.failed(tick)) {
            ++give_ups;
            check(tick == 3810, "last retry exhausts the budget");
        }
    }
    check(attempts == std::size(expected) && give_ups == 1, "attach retry stops and reports once");
    check(!retry.due(UINT64_MAX), "exhausted retry never becomes due again");

    vise_vfs::AttachRetry delayed;
    check(delayed.due(500), "a delayed hook has an independent budget");
    check(!delayed.failed(500) && !delayed.due(559) && delayed.due(560),
          "backoff starts from the actual attempt, without catch-up bursts");
}

void test_scarlett_loader_module_preference() {
    constexpr uintptr_t kDeadCopy = 0x20EDF500000ull;
    constexpr uintptr_t kLiveModule = 0x7FFC00000000ull;
    const uintptr_t modules[] = {kLiveModule};
    const ScarlettQueryHit query[] = {
        {kDeadCopy, ScarlettMapKind::Image},
        {kLiveModule, ScarlettMapKind::Image},
    };
    check(select_scarlett_base(modules, 1u, query, 2u) == kLiveModule,
          "loaded module beats VODKA's lower read-only PE copy");

    const uintptr_t with_null[] = {0u, kLiveModule};
    check(select_scarlett_base(with_null, 2u, query, 2u) == kLiveModule,
          "null module handle is skipped");

    check(select_scarlett_base(nullptr, 0u, query, 2u) == kDeadCopy,
          "enum miss falls through and keeps the first MEM_IMAGE hit");

    const ScarlettQueryHit plain_then_image[] = {
        {kDeadCopy, ScarlettMapKind::Other},
        {kLiveModule, ScarlettMapKind::Image},
    };
    check(select_scarlett_base(nullptr, 0u, plain_then_image, 2u) == kLiveModule,
          "VirtualQuery prefers MEM_IMAGE over an earlier non-image copy");

    const ScarlettQueryHit custom[] = {{0x180000000ull, ScarlettMapKind::Other}};
    check(select_scarlett_base(nullptr, 0u, custom, 1u) == 0x180000000ull,
          "non-LDR mapping is kept when nothing else matches");

    check(select_scarlett_base(nullptr, 0u, nullptr, 0u) == 0u,
          "failed enum and empty walk do not invent a base");

    constexpr std::size_t kSlot = sizeof(void*);
    check(clamped_module_slots(1024u, 0u) == 0u, "need == 0 yields no modules");
    check(clamped_module_slots(1024u, static_cast<std::uint32_t>(kSlot / 2u)) == 0u,
          "partial slot is dropped");
    check(clamped_module_slots(1024u, static_cast<std::uint32_t>(kSlot)) == 1u, "one full slot");
    check(clamped_module_slots(1024u, static_cast<std::uint32_t>(100u * kSlot + 3u)) == 100u,
          "non-multiple need truncates");
    check(clamped_module_slots(1024u, static_cast<std::uint32_t>(1024u * kSlot + (kSlot - 1u))) == 1024u,
          "byte count just past the buffer clamps");
    check(clamped_module_slots(1024u, static_cast<std::uint32_t>(2000u * kSlot)) == 1024u,
          "a list that grew past the buffer clamps to the buffer");
}

void test_xml_patch_store_and_layer1_skips() {
    check(!vise_vfs::layer1_filename_is_patch("patchday.meta"), "patchday.meta is not a patch file");
    check(!vise_vfs::layer1_filename_is_patch("my_patches_list.xml"), "patches list xml is not a patch file");
    check(vise_vfs::layer1_filename_is_patch("grip.vpatch.json"), "vpatch suffix detected");
    check(vise_vfs::layer1_filename_is_patch("GRIP.VPATCH.JSON"), "vpatch suffix is case-insensitive");
    check(vise_vfs::layer1_skip_directory("patches", 0), "top-level patches skipped");
    check(vise_vfs::layer1_skip_directory("patches", 2), "nested patches skipped");
    check(vise_vfs::layer1_skip_directory("textures", 0), "top-level textures skipped");
    check(vise_vfs::layer1_skip_directory(".disabled", 0), "top-level .disabled skipped");
    check(vise_vfs::layer1_skip_directory(".vise_cache", 0), "top-level cache skipped");
    check(!vise_vfs::layer1_skip_directory(".vise_cache", 2), "nested cache name is not a blanket skip");
    check(!vise_vfs::layer1_skip_directory("common", 0), "common mount kept");
    check(vise_vfs::XmlPatchStore::utf8_path_fits(std::string(250u, 'a')), "250-byte path fits");
    check(!vise_vfs::XmlPatchStore::utf8_path_fits(std::string(251u, 'a')), "251-byte path rejected");
    check(!vise_vfs::XmlPatchStore::base_is_text(std::string("PSIN\x01\x02", 6u)), "PSIN is binary");
    check(!vise_vfs::XmlPatchStore::base_is_text(std::string("RBF0rest", 8u)), "RBF0 is binary");
    check(!vise_vfs::XmlPatchStore::base_is_text(std::string("RSC8rest", 8u)), "RSC8 is binary");
    check(std::string(vise_vfs::XmlPatchStore::base_binary_name(std::string("\0xml", 4u))) == "NUL",
          "NUL in the first 64 bytes is binary");
    check(vise_vfs::XmlPatchStore::base_is_text("  \n<Root/>"), "whitespace then markup is text");

    const auto tmp = std::filesystem::temp_directory_path() / "vise_vfs_xml_patch_store_test";
    std::error_code ec;
    std::filesystem::remove_all(tmp, ec);
    std::filesystem::create_directories(tmp / "common" / "data", ec);
    std::filesystem::create_directories(tmp / "patches" / "zeta", ec);
    std::filesystem::create_directories(tmp / "mymod" / "patches", ec);
    std::filesystem::create_directories(tmp / "mymod" / "data", ec);
    std::filesystem::create_directories(tmp / ".vise_cache", ec);

    const char* loose_xml = "<Root><Name>loose</Name></Root>";
    const char* stock_xml = "<Root><Name>stock</Name></Root>";
    const char* early = R"({
        "schema":"vise.xml_patch.v1","mod":"alpha","priority":1,
        "target":"common:/data/handling.meta",
        "ops":[{"op":"set_text","path":"Root/Name","value":"early"}]
    })";
    const char* later = R"({
        "schema":"vise.xml_patch.v1","mod":"zebra","priority":9,
        "target":"COMMON:\\data\\handling.meta",
        "ops":[{"op":"set_text","path":"Root/Name","value":"later"}]
    })";
    const char* stock_patch = R"({
        "schema":"vise.xml_patch.v1","mod":"stockmod","priority":1,
        "target":"common:/data/vehicles.meta",
        "ops":[{"op":"set_text","path":"Root/Name","value":"from-stock"}]
    })";
    const char* broken = R"({"schema":"nope"})";
    const char* disabled = R"({
        "schema":"vise.xml_patch.v1","mod":"off","priority":0,"enabled":false,
        "target":"common:/data/handling.meta","ops":[]
    })";

    {
        std::ofstream(tmp / "common" / "data" / "handling.meta") << loose_xml;
        std::ofstream(tmp / "common" / "data" / "patchday.meta") << "<PatchDay/>";
        std::ofstream(tmp / "common" / "data" / "my_patches_list.xml") << "<List/>";
        std::ofstream(tmp / "common" / "data" / "skip.vpatch.json") << early;
        std::ofstream(tmp / "mymod" / "data" / "keep.meta") << "<Keep/>";
        std::ofstream(tmp / "mymod" / "patches" / "early.vpatch.json") << early;
        std::ofstream(tmp / "patches" / "zeta" / "later.vpatch.json") << later;
        std::ofstream(tmp / "patches" / "zeta" / "vehicles.vpatch.json") << stock_patch;
        std::ofstream(tmp / "patches" / "zeta" / "broken.vpatch.json") << broken;
        std::ofstream(tmp / "patches" / "zeta" / "off.vpatch.json") << disabled;
        std::ofstream(tmp / ".vise_cache" / "stale.meta") << "<Stale/>";
        std::ofstream big(tmp / "patches" / "zeta" / "huge.vpatch.json", std::ios::binary);
        big << std::string(vise_vfs::kMaxPatchFileBytes + 1u, 'x');
    }

    vise_vfs::VfsIndex index;
    const auto scanned = index.scan(tmp, 1024u, true);
    check(index.has_override("common:/data/handling.meta"), "loose handling stays indexed");
    check(index.has_override("common:/data/patchday.meta"), "patchday.meta is not skipped");
    check(index.has_override("common:/data/my_patches_list.xml"), "my_patches_list.xml is not skipped");
    check(index.has_override("mymod:/data/keep.meta"), "mod data file stays indexed");
    check(!index.has_override("patches:/zeta/later.vpatch.json"), "top-level patches/ is not a mount");
    check(!index.has_override("mymod:/patches/early.vpatch.json"), "nested patches/ is not a mount");
    check(!index.has_override("common:/data/skip.vpatch.json"), "loose .vpatch.json is not an override");
    check(!index.has_override(".vise_cache:/stale.meta"), "cache directory is not a mount");
    check(scanned.file_count == 4u, "layer1 keeps the four real loose files");

    std::string loose_before;
    check(index.loose_override_path("common:/data/handling.meta", loose_before), "loose base captured");
    check(loose_before.find("handling.meta") != std::string::npos, "loose base names handling.meta");

    vise_vfs::XmlPatchStore store;
    std::vector<std::string> logs;
    store.set_log([](void* user, bool, const char* line) {
        static_cast<std::vector<std::string>*>(user)->emplace_back(line);
    }, &logs);
    store.set_log_conflicts(true);
    check(!store.has_patches(), "empty store has no patches");
    const auto stats = store.scan(tmp);
    check(store.has_patches(), "scan publishes the atomic flag");
    check(stats.files_ok == 3u, "three valid patch files");
    check(stats.targets == 2u, "patches grouped onto two targets");
    check(stats.errors >= 2u, "broken and oversized files are errors");
    check(stats.skipped >= 1u, "disabled file is skipped");
    check(store.has_pending_target("common:/data/handling.meta"), "handling waits for materialization");
    check(store.action_for("common:/data/patchday.meta") == vise_vfs::PatchTargetAction::None,
          "unpatched file is not pending");

    const auto loose_pub = store.publish_merged(tmp, index, "common:/data/handling.meta", loose_xml, "loose");
    check(loose_pub.status == vise_vfs::PatchPublishStatus::Published, "loose-base merge published");
    check(loose_pub.cache_utf8.find(".vise_cache") != std::string::npos, "cache lives under .vise_cache");
    check(loose_pub.cache_utf8.size() >= 21u, "cache path includes the hash leaf");
    const auto leaf = std::filesystem::path(std::u8string_view(
        reinterpret_cast<const char8_t*>(loose_pub.cache_utf8.data()), loose_pub.cache_utf8.size())).filename().u8string();
    const std::string leaf_utf8(reinterpret_cast<const char*>(leaf.data()), leaf.size());
    check(leaf_utf8.size() == 21u && leaf_utf8.substr(16u) == ".meta", "cache leaf is 16 hex plus .meta");
    for (std::size_t i = 0u; i < 16u; ++i) {
        const char ch = leaf_utf8[i];
        check((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f'), "cache hash nibble");
    }
    check(!std::filesystem::exists(std::filesystem::path(std::u8string_view(
              reinterpret_cast<const char8_t*>(loose_pub.cache_utf8.data()), loose_pub.cache_utf8.size()))
              .concat(".tmp")),
          "temp cache file is not left behind");
    std::ifstream merged(std::filesystem::path(std::u8string_view(
        reinterpret_cast<const char8_t*>(loose_pub.cache_utf8.data()), loose_pub.cache_utf8.size())));
    std::string merged_text((std::istreambuf_iterator<char>(merged)), std::istreambuf_iterator<char>());
    check(merged_text.find(">later<") != std::string::npos, "higher priority patch wins on loose base");
    check(merged_text.find(">early<") == std::string::npos, "earlier text was replaced");
    check(loose_pub.report.conflicts.size() == 1u, "overlapping set_text is a conflict");
    check(loose_pub.diagnostic.find("conflicts=1") != std::string::npos, "conflict summary is formatted");
    check(loose_pub.diagnostic.find("base=loose") != std::string::npos, "loose base is logged");

    std::string resolved;
    check(index.resolve("common:/data/handling.meta", resolved) && resolved.find(".vise_cache") != std::string::npos,
          "live override points at the cache");
    std::string loose_after;
    check(index.loose_override_path("common:/data/handling.meta", loose_after) && loose_after == loose_before,
          "cache publish preserves the loose base path");
    check(!store.has_pending_target("common:/data/handling.meta"), "published target is no longer pending");

    const auto stock_pub = store.publish_merged(tmp, index, "common:/data/vehicles.meta", stock_xml, "stock");
    check(stock_pub.status == vise_vfs::PatchPublishStatus::Published, "stock-base merge published");
    check(stock_pub.diagnostic.find("base=stock") != std::string::npos, "stock base is logged");
    check(index.has_override("common:/data/vehicles.meta"), "stock target published into the index");
    std::string no_loose;
    check(!index.loose_override_path("common:/data/vehicles.meta", no_loose), "stock target has no loose base");
    std::ifstream stock_merged(std::filesystem::path(std::u8string_view(
        reinterpret_cast<const char8_t*>(stock_pub.cache_utf8.data()), stock_pub.cache_utf8.size())));
    std::string stock_text((std::istreambuf_iterator<char>(stock_merged)), std::istreambuf_iterator<char>());
    check(stock_text.find(">from-stock<") != std::string::npos, "stock bytes were patched");

    const char* magics[] = {"PSIN----", "RBF0----", "RSC8----"};
    for (const char* magic : magics) {
        const auto skipped = store.publish_merged(tmp, index, "common:/data/vehicles.meta", magic, "stock");
        check(skipped.status == vise_vfs::PatchPublishStatus::BinarySkip ||
                  skipped.status == vise_vfs::PatchPublishStatus::NoPatches ||
                  store.action_for("common:/data/vehicles.meta") == vise_vfs::PatchTargetAction::ForceStock,
              "repeat publish is not required");
    }
    (void)store.scan(tmp);
    for (const char* magic : magics) {
        logs.clear();
        const auto skipped = store.publish_merged(tmp, index, "common:/data/handling.meta", magic, "loose");
        check(skipped.status == vise_vfs::PatchPublishStatus::BinarySkip, "binary magic skips text patch");
        check(skipped.diagnostic.find("target is binary PSO/RBF/RSC8") != std::string::npos,
              "binary diagnostic names the skip");
        check(skipped.diagnostic.find(vise_vfs::XmlPatchStore::base_binary_name(magic)) != std::string::npos,
              "binary diagnostic names the magic");
        check(store.action_for("common:/data/handling.meta") == vise_vfs::PatchTargetAction::ForceStock,
              "binary target is not retried");
        check(!logs.empty(), "binary skip is logged");
        (void)store.scan(tmp);
    }
    std::string nul_bytes(16u, 'A');
    nul_bytes[3] = '\0';
    const auto nul_skip = store.publish_merged(tmp, index, "common:/data/handling.meta", nul_bytes, "loose");
    check(nul_skip.status == vise_vfs::PatchPublishStatus::BinarySkip, "embedded NUL skips the patch");

    std::filesystem::path long_root = std::filesystem::path("D:/Temp");
    long_root /= std::string(240u, 'x');
    (void)store.scan(tmp);
    const auto too_long = store.publish_merged(long_root, index, "common:/data/handling.meta", loose_xml, "loose");
    check(too_long.status == vise_vfs::PatchPublishStatus::Failed, "overlong cache path is not published");
    check(too_long.diagnostic.find("250 bytes") != std::string::npos, "overlong path uses the RAGE limit warning");
    check(!std::filesystem::exists(long_root), "overlong cache path is not created");

    const auto rescan = index.scan(tmp, 1024u, true);
    check(rescan.file_count == 4u, "rescan still ignores cache, patches, and vpatch files");
    std::string after_rescan;
    check(index.resolve("common:/data/handling.meta", after_rescan) &&
              after_rescan.find(".vise_cache") == std::string::npos,
          "rescan restores the loose file as the live override");
    check(index.loose_override_path("common:/data/handling.meta", after_rescan), "loose base survives rescan");

    std::filesystem::remove_all(tmp, ec);
}

void test_psin_publish_merged() {
    class Blob {
    public:
        void u8(unsigned value) { buf.push_back(static_cast<unsigned char>(value)); }
        void u16(unsigned value) {
            buf.push_back(static_cast<unsigned char>(value & 0xFFu));
            buf.push_back(static_cast<unsigned char>((value >> 8) & 0xFFu));
        }
        void u32(std::uint32_t value) {
            for (int shift = 0; shift < 32; shift += 8) {
                buf.push_back(static_cast<unsigned char>((value >> shift) & 0xFFu));
            }
        }
        void u64(std::uint64_t value) {
            for (int shift = 0; shift < 64; shift += 8) {
                buf.push_back(static_cast<unsigned char>((value >> shift) & 0xFFu));
            }
        }
        void f32(float value) {
            std::uint32_t bits = 0u;
            std::memcpy(&bits, &value, sizeof(bits));
            u32(bits);
        }
        void be32(std::uint32_t value) {
            buf.push_back(static_cast<unsigned char>((value >> 24) & 0xFFu));
            buf.push_back(static_cast<unsigned char>((value >> 16) & 0xFFu));
            buf.push_back(static_cast<unsigned char>((value >> 8) & 0xFFu));
            buf.push_back(static_cast<unsigned char>(value & 0xFFu));
        }
        void pad(std::size_t count) { buf.insert(buf.end(), count, static_cast<unsigned char>(0)); }
        std::size_t begin_chunk(char a, char b, char c, char d) {
            buf.push_back(static_cast<unsigned char>(a));
            buf.push_back(static_cast<unsigned char>(b));
            buf.push_back(static_cast<unsigned char>(c));
            buf.push_back(static_cast<unsigned char>(d));
            const std::size_t at = buf.size();
            be32(0u);
            return at;
        }
        void end_chunk(std::size_t size_at) {
            const auto length = static_cast<std::uint32_t>(buf.size() - (size_at - 4u));
            buf[size_at + 0u] = static_cast<unsigned char>((length >> 24) & 0xFFu);
            buf[size_at + 1u] = static_cast<unsigned char>((length >> 16) & 0xFFu);
            buf[size_at + 2u] = static_cast<unsigned char>((length >> 8) & 0xFFu);
            buf[size_at + 3u] = static_cast<unsigned char>(length & 0xFFu);
        }
        void seal() {
            const std::size_t size_at = begin_chunk('C', 'H', 'K', 'S');
            be32(0u);
            be32(0u);
            be32(0x7A707070u);
            const auto total = static_cast<std::uint32_t>(buf.size());
            const std::size_t length_at = size_at + 4u;
            buf[length_at + 0u] = static_cast<unsigned char>((total >> 24) & 0xFFu);
            buf[length_at + 1u] = static_cast<unsigned char>((total >> 16) & 0xFFu);
            buf[length_at + 2u] = static_cast<unsigned char>((total >> 8) & 0xFFu);
            buf[length_at + 3u] = static_cast<unsigned char>(total & 0xFFu);
            end_chunk(size_at);
            const std::string_view view(reinterpret_cast<const char*>(buf.data()), buf.size());
            const std::uint32_t sum = vise_vfs::psin::jenkins_checksum(view, size_at - 4u);
            const std::size_t sum_at = size_at + 8u;
            buf[sum_at + 0u] = static_cast<unsigned char>((sum >> 24) & 0xFFu);
            buf[sum_at + 1u] = static_cast<unsigned char>((sum >> 16) & 0xFFu);
            buf[sum_at + 2u] = static_cast<unsigned char>((sum >> 8) & 0xFFu);
            buf[sum_at + 3u] = static_cast<unsigned char>(sum & 0xFFu);
        }
        std::string str() const {
            return std::string(reinterpret_cast<const char*>(buf.data()), buf.size());
        }
        std::vector<unsigned char> buf;
    };

    constexpr std::uint32_t kRoot = 0xA0000001u;
    constexpr std::uint32_t kScale = 0xA0000010u;
    constexpr std::uint32_t kFlags = 0xA0000012u;

    Blob blob;
    const std::size_t psin = blob.begin_chunk('P', 'S', 'I', 'N');
    blob.u32(kRoot);
    blob.u32(16u);
    blob.u64(0xAAAAAAAAAAAAAAAAull);
    blob.f32(2.5f);
    blob.pad(4u);
    blob.u64(1u);
    blob.end_chunk(psin);

    const std::size_t lsch = blob.begin_chunk('L', 'S', 'C', 'H');
    blob.u32(kRoot);
    blob.u32(0u);
    blob.u8(0u);
    blob.u8(0u);
    blob.u16(0u);
    blob.pad(4u);
    blob.u64(0xAAAAAAAAAAAAAAAAull);
    blob.u32(16u);
    blob.u16(0u);
    blob.u16(2u);
    auto member = [&](std::uint32_t name, std::uint32_t offset, unsigned type) {
        blob.u32(name);
        blob.u32(offset);
        blob.u8(type);
        blob.u8(0u);
        blob.u16(0u);
        blob.u32(0u);
    };
    member(kScale, 0u, 0x21u);
    member(kFlags, 8u, 0x65u);
    blob.end_chunk(lsch);

    const std::size_t lenm = blob.begin_chunk('L', 'E', 'N', 'M');
    blob.end_chunk(lenm);
    const std::size_t lsns = blob.begin_chunk('L', 'S', 'N', 'S');
    blob.u32(0u);
    blob.u32(0u);
    blob.u32(0u);
    blob.end_chunk(lsns);
    const std::size_t lgid = blob.begin_chunk('L', 'G', 'I', 'D');
    blob.end_chunk(lgid);
    const std::size_t lrsc = blob.begin_chunk('L', 'R', 'S', 'C');
    blob.pad(0x38u);
    blob.u16(1u);
    blob.u16(0u);
    blob.u16(1u);
    blob.pad(0x50u - 0x3Eu);
    blob.end_chunk(lrsc);
    blob.seal();
    const std::string psin_bytes = blob.str();

    const auto tmp = std::filesystem::temp_directory_path() / "vise_vfs_psin_publish_test";
    std::error_code ec;
    std::filesystem::remove_all(tmp, ec);
    std::filesystem::create_directories(tmp / "patches", ec);

    const char* scale_patch = R"({
        "schema":"vise.xml_patch.v1","mod":"scale-mod","priority":1,
        "target":"common:/data/tuning.ymt",
        "ops":[{"op":"scale_attr","path":"Psin/_0xA0000001/_0xA0000010","attr":"value","factor":2}]
    })";
    const char* bit_patch = R"({
        "schema":"vise.xml_patch.v1","mod":"bit-mod","priority":2,
        "target":"common:/data/tuning.ymt",
        "ops":[{"op":"bitset_set","path":"Psin/_0xA0000001/_0xA0000012","mask":"0x10"}]
    })";
    {
        std::ofstream(tmp / "patches" / "a_scale.vpatch.json") << scale_patch;
        std::ofstream(tmp / "patches" / "b_bits.vpatch.json") << bit_patch;
    }

    vise_vfs::VfsIndex index;
    vise_vfs::XmlPatchStore store;
    const auto stats = store.scan(tmp);
    check(stats.files_ok == 2u, "psin publish sees both layered patches");
    check(stats.targets == 1u, "psin patches share one target");
    const auto published = store.publish_merged(tmp, index, "common:/data/tuning.ymt", psin_bytes, "stock");
    check(published.status == vise_vfs::PatchPublishStatus::Published, "valid PSIN publishes patched XML");
    check(published.diagnostic.find("base=stock+psin") != std::string::npos, "psin base label is logged");
    check(published.cache_utf8.find(".vise_cache") != std::string::npos, "psin cache is under .vise_cache");
    check(index.has_override("common:/data/tuning.ymt"), "psin cache is published into the index");

    const auto cache_path = std::filesystem::path(std::u8string_view(
        reinterpret_cast<const char8_t*>(published.cache_utf8.data()), published.cache_utf8.size()));
    check(cache_path.extension() == ".meta", "psin cache leaf is .meta");
    std::ifstream merged(cache_path, std::ios::binary);
    const std::string text((std::istreambuf_iterator<char>(merged)), std::istreambuf_iterator<char>());
    check(text.find("<?xml") == 0u, "cached psin meta is plain XML");
    check(text.find("value=\"5\"") != std::string::npos, "scale_attr doubled the float field");
    check(text.find(">00000011<") != std::string::npos, "bitset_set updated the RAGE hex field");
    check(text.find("value=\"2.5\"") == std::string::npos, "original float did not survive the patch");

    std::filesystem::remove_all(tmp, ec);
}

void test_xml_patch_store_skips_disabled_presets() {
    const auto tmp = std::filesystem::temp_directory_path() / "vise_vfs_preset_scan_gate";
    std::error_code ec;
    std::filesystem::remove_all(tmp, ec);
    std::filesystem::create_directories(tmp / "patches" / "on-preset", ec);
    std::filesystem::create_directories(tmp / "patches" / "off-preset", ec);
    std::filesystem::create_directories(tmp / "patches" / "loose", ec);

    const char* on_patch = R"({
        "schema":"vise.xml_patch.v1","mod":"on-preset","priority":1,
        "target":"common:/data/on.meta",
        "ops":[{"op":"set_text","path":"Root/Name","value":"on"}]
    })";
    const char* off_patch = R"({
        "schema":"vise.xml_patch.v1","mod":"off-preset","priority":1,
        "target":"common:/data/off.meta",
        "ops":[{"op":"set_text","path":"Root/Name","value":"off"}]
    })";
    const char* loose_patch = R"({
        "schema":"vise.xml_patch.v1","mod":"loose","priority":1,
        "target":"common:/data/loose.meta",
        "ops":[{"op":"set_text","path":"Root/Name","value":"loose"}]
    })";
    {
        std::ofstream(tmp / "patches" / "on-preset" / "preset.json") << R"({
            "schema":"vise.xml_preset.v1",
            "id":"on-preset",
            "title":"On Preset",
            "patches":["on.vpatch.json"]
        })";
        std::ofstream(tmp / "patches" / "on-preset" / "on.vpatch.json") << on_patch;
        std::ofstream(tmp / "patches" / "off-preset" / "preset.json") << R"({
            "schema":"vise.xml_preset.v1",
            "id":"off-preset",
            "title":"Off Preset",
            "default_enabled":false,
            "patches":["off.vpatch.json"]
        })";
        std::ofstream(tmp / "patches" / "off-preset" / "off.vpatch.json") << off_patch;
        std::ofstream(tmp / "patches" / "loose" / "handling.vpatch.json") << loose_patch;
    }

    vise_vfs::XmlPatchStore store;
    const auto stats = store.scan(tmp);
    check(stats.files_ok == 2u, "enabled preset and standalone patch load");
    check(stats.skipped >= 1u, "disabled preset patch is skipped");
    check(store.has_pending_target("common:/data/on.meta"), "enabled preset target stays pending");
    check(store.has_pending_target("common:/data/loose.meta"), "standalone vpatch stays pending");
    check(!store.has_pending_target("common:/data/off.meta"), "disabled preset target is not loaded");
    std::vector<vise_vfs::xml_patch::PatchDocument> docs;
    std::vector<std::string> raws;
    std::uint64_t generation = 0u;
    check(!store.copy_patches("common:/data/off.meta", docs, raws, generation),
          "disabled preset contributes no patch documents");
    check(store.copy_patches("common:/data/on.meta", docs, raws, generation) && docs.size() == 1u,
          "enabled preset contributes its patch");
    check(store.copy_patches("common:/data/loose.meta", docs, raws, generation) && docs.size() == 1u,
          "standalone patch contributes its document");

    std::filesystem::remove_all(tmp, ec);
}

void test_package_assets_overrides_stream_and_patches() {
    namespace fs = std::filesystem;
    namespace mp = vise::mod_package;
    const auto tmp = fs::temp_directory_path() / "vise_vfs_package_assets_test";
    std::error_code ec;
    fs::remove_all(tmp, ec);

    const auto mods_dir = tmp / "mods";       // intentionally absent for first pass
    const auto stream_dir = mods_dir / "stream";
    const auto packages_dir = tmp / "packages";

    auto write_text = [](const fs::path& p, std::string_view text) {
        std::error_code mk_ec;
        fs::create_directories(p.parent_path(), mk_ec);
        std::ofstream out(p, std::ios::binary | std::ios::trunc);
        out.write(text.data(), static_cast<std::streamsize>(text.size()));
    };

    // Package A (load_order = -1): overrides, stream (+ addon + nested .disabled), patches (+ preset + .disabled)
    const auto pkg_a = packages_dir / "pkg_a";
    write_text(pkg_a / "vise.mod.json",
               R"({"schema":"vise.mod.v1","id":"pkg_a","name":"Pkg A","load_order":-1})");
    write_text(pkg_a / "overrides" / "common" / "data" / "shared.meta", "<PkgA/>");
    write_text(pkg_a / "overrides" / "common" / "data" / "only_a.meta", "<OnlyA/>");
    write_text(pkg_a / "overrides" / "common" / "data" / ".disabled" / "skip_deep.meta", "<Skip/>");
    write_text(pkg_a / "stream" / "addon" / "prop_a.zdr", "RSC8_A");
    write_text(pkg_a / "stream" / "shared_car.zft", "CAR_A");
    write_text(pkg_a / "stream" / ".disabled" / "off_stream.zdr", "OFF");
    write_text(pkg_a / "patches" / "preset.json", R"({
        "schema":"vise.xml_preset.v1",
        "id":"pkg-a-preset",
        "title":"Pkg A Preset",
        "patches":["tuned.vpatch.json"]
    })");
    write_text(pkg_a / "patches" / "tuned.vpatch.json", R"({
        "schema":"vise.xml_patch.v1","mod":"pkg_a","priority":1,
        "target":"common:/data/pkg_target.meta",
        "ops":[{"op":"set_text","path":"Root/Val","value":"from_pkg_a"}]
    })");
    write_text(pkg_a / "patches" / ".disabled" / "ignored.vpatch.json", R"({
        "schema":"vise.xml_patch.v1","mod":"pkg_a_off","priority":99,
        "target":"common:/data/pkg_target.meta",
        "ops":[{"op":"set_text","path":"Root/Val","value":"should_not_apply"}]
    })");

    // Package B (load_order = 5): collides with Package A on shared.meta and shared_car.zft
    const auto pkg_b = packages_dir / "pkg_b";
    write_text(pkg_b / "vise.mod.json",
               R"({"schema":"vise.mod.v1","id":"pkg_b","name":"Pkg B","load_order":5})");
    write_text(pkg_b / "overrides" / "common" / "data" / "shared.meta", "<PkgB/>");
    write_text(pkg_b / "overrides" / "platform" / "data" / "only_b.meta", "<OnlyB/>");
    write_text(pkg_b / "stream" / "shared_car.zft", "CAR_B");
    write_text(pkg_b / "stream" / "only_b.zdr", "ZDR_B");
    write_text(pkg_b / "patches" / "sub" / "preset.json", R"({
        "schema":"vise.xml_preset.v1",
        "id":"pkg-b-off",
        "title":"Pkg B Off",
        "default_enabled":false,
        "patches":["off.vpatch.json"]
    })");
    write_text(pkg_b / "patches" / "sub" / "off.vpatch.json", R"({
        "schema":"vise.xml_patch.v1","mod":"pkg_b_off","priority":10,
        "target":"common:/data/off_target.meta",
        "ops":[{"op":"set_text","path":"Root/Val","value":"off"}]
    })");

    // Disabled package in packages/.disabled/ must never contribute roots.
    const auto pkg_dis = packages_dir / ".disabled" / "pkg_disabled";
    write_text(pkg_dis / "vise.mod.json",
               R"({"schema":"vise.mod.v1","id":"pkg_disabled"})");
    write_text(pkg_dis / "overrides" / "common" / "data" / "disabled.meta", "<Dis/>");
    write_text(pkg_dis / "stream" / "disabled.zdr", "DIS");

    const auto scan = mp::scan_packages(packages_dir);
    check(scan.active.size() == 2u && scan.active[0].id == "pkg_a" && scan.active[1].id == "pkg_b",
          "package scan ordered pkg_a before pkg_b");

    std::vector<fs::path> override_roots;
    std::vector<fs::path> stream_roots;
    std::vector<vise_vfs::PresetRoot> patch_roots;
    for (const auto& entry : scan.active) {
        if (auto d = mp::package_subdir_if_valid(entry, "overrides"); !d.empty())
            override_roots.push_back(std::move(d));
        if (auto d = mp::package_subdir_if_valid(entry, "stream"); !d.empty())
            stream_roots.push_back(std::move(d));
        if (auto d = mp::package_subdir_if_valid(entry, "patches"); !d.empty())
            patch_roots.push_back({"@pkg/" + entry.id + "/patches", std::move(d)});
    }

    // 1. Package-only install (mods/ does not exist yet!)
    vise_vfs::VfsIndex vfs;
    const auto vfs_stats = vfs.scan(mods_dir, 1024u, true, override_roots);
    check(vfs_stats.root_exists, "VfsIndex reports root_exists when only package overrides exist");
    check(vfs_stats.file_count == 3u, "VfsIndex found 3 unique package overrides (skipping deep .disabled)");
    check(vfs_stats.skipped_case_collisions == 1u, "package override collision counted");
    check(!vfs.has_override("common:/data/.disabled/skip_deep.meta"), "deep .disabled skipped in package overrides");
    check(!vfs.has_override("common:/data/disabled.meta"), "disabled package overrides excluded");
    std::string resolved;
    check(vfs.resolve("common:/data/shared.meta", resolved) && resolved.find("pkg_a") != std::string::npos,
          "lower load_order package (pkg_a) wins override tie over pkg_b");
    check(vfs.has_override("platform:/data/only_b.meta"), "pkg_b unique override loaded");

    vise_vfs::StreamIndex stream;
    const auto stream_stats = stream.scan(stream_dir, 1024u, stream_roots);
    check(stream_stats.root_exists, "StreamIndex reports root_exists when only package stream exists");
    check(stream_stats.file_count == 3u, "StreamIndex found 3 unique stream assets");
    check(stream_stats.skipped_stem_collisions == 1u, "package stream collision counted");
    const auto entries = stream.snapshot_entries();
    bool saw_addon = false;
    bool saw_shared_a = false;
    for (const auto& e : entries) {
        if (e.stem == "prop_a" && e.ext == "zdr") {
            saw_addon = vise_vfs::is_early_addon_path(e.local_utf8_path);
        }
        if (e.stem == "shared_car" && e.ext == "zft") {
            saw_shared_a = e.local_utf8_path.find("pkg_a") != std::string::npos;
        }
    }
    check(saw_addon, "packages/<id>/stream/addon/ preserves early addon detection");
    check(saw_shared_a, "lower load_order package (pkg_a) wins stream tie over pkg_b");

    // XmlPatchStore scans package patches even before mods/ exists, and writes cache under mods/.vise_cache/
    vise_vfs::XmlPatchStore patch_store;
    const auto patch_stats = patch_store.scan(mods_dir, patch_roots);
    check(patch_stats.files_ok == 1u, "enabled package patch loaded; disabled preset & .disabled skipped");
    check(patch_store.has_pending_target("common:/data/pkg_target.meta"), "pkg_a patch target pending");
    check(!patch_store.has_pending_target("common:/data/off_target.meta"), "pkg_b disabled preset skipped");
    std::vector<vise_vfs::xml_patch::PatchDocument> docs;
    std::vector<std::string> raws;
    std::uint64_t gen = 0u;
    check(patch_store.copy_patches("common:/data/pkg_target.meta", docs, raws, gen) && docs.size() == 1u &&
              docs[0].source_path == "@pkg/pkg_a/patches/tuned.vpatch.json",
          "package patch source_path uses @pkg/<id>/patches/... prefix");
    const auto pub = patch_store.publish_merged(
        mods_dir, vfs, "common:/data/pkg_target.meta", "<Root><Val>stock</Val></Root>", "stock");
    check(pub.status == vise_vfs::PatchPublishStatus::Published, "package patch published creating mods/.vise_cache");
    check(fs::is_directory(mods_dir / ".vise_cache"), "mods/.vise_cache created on demand");
    check(!fs::exists(pkg_a / ".vise_cache"), "no cache written inside package folder");

    // 2. Loose mods/ overrides & mods/stream/ win over packages!
    write_text(mods_dir / "common" / "data" / "shared.meta", "<LooseWin/>");
    write_text(stream_dir / "shared_car.zft", "CAR_LOOSE");

    const auto vfs_loose = vfs.scan(mods_dir, 1024u, true, override_roots);
    check(vfs_loose.skipped_case_collisions == 2u, "loose override shadowed both packages");
    check(vfs.resolve("common:/data/shared.meta", resolved) &&
              resolved.find("pkg_a") == std::string::npos &&
              resolved.find("pkg_b") == std::string::npos,
          "loose mods/ override wins over all packages");

    const auto stream_loose = stream.scan(stream_dir, 1024u, stream_roots);
    check(stream_loose.skipped_stem_collisions == 2u, "loose stream shadowed both packages");
    bool loose_won_stream = false;
    for (const auto& e : stream.snapshot_entries()) {
        if (e.stem == "shared_car" && e.ext == "zft") {
            loose_won_stream = e.local_utf8_path.find("pkg_a") == std::string::npos &&
                               e.local_utf8_path.find("pkg_b") == std::string::npos;
        }
    }
    check(loose_won_stream, "loose mods/stream/ wins over all packages");

    fs::remove_all(tmp, ec);
}

#if defined(_WIN32)
void test_current_process_module_enum() {
    constexpr std::size_t kStackModules = 1024u;
    HMODULE mods[kStackModules]{};
    DWORD need = 0;
    const BOOL ok = K32EnumProcessModules(GetCurrentProcess(), mods,
                                          static_cast<DWORD>(sizeof(mods)), &need);
    if (ok == FALSE) {
        std::fprintf(stderr, "K32EnumProcessModules GetLastError=%lu\n",
                     static_cast<unsigned long>(GetLastError()));
    }
    check(ok != FALSE && need >= sizeof(HMODULE), "current process module list is enumerable");
    const std::size_t count =
        std::min(kStackModules, static_cast<std::size_t>(need / sizeof(HMODULE)));
    check(count >= 1u && count <= kStackModules, "clamped module count stays inside the stack buffer");
    bool saw_module = false;
    for (std::size_t i = 0; i < count; ++i) {
        if (mods[i] != nullptr) {
            saw_module = true;
        }
    }
    check(saw_module, "enumerated at least one module handle");
}
#endif

} // namespace

int main() {
    test_phase2_probe();
    test_provider_session();
    test_path_normalization();
    test_config_parser();
    test_meta_trace_path_filter();
    test_xml_patch_store_and_layer1_skips();
    test_xml_patch_store_skips_disabled_presets();
    test_package_assets_overrides_stream_and_patches();
    test_psin_publish_merged();
    test_directory_scan_and_hot_rescan();
    test_loose_device_vtable_routing();
    test_loose_device_concurrent_bind_unbind();
    test_shutdown_runtime_leaks_on_drain_timeout();
    test_stream_index_scan_and_lookup();
    test_stream_router_scenarios();
    test_numbered_stream_overrides();
    test_missing_entry_number();
    test_map_and_static_bounds_overrides();
    test_addon_map_types_requests();
    test_rescan_keeps_pending_map_types_request();
    test_early_addon_registration_and_not_ready_retry();
    test_layer1_excludes_stream_and_layer2_rsc8_safety();
    test_security_and_reliability_hardening();
    test_libcxx_atomic_and_edge_hardening();
    test_readable_regions_cache();
    test_animation_preflight_and_catalog();
    test_mrf_network_catalog();
    test_stream_path_and_map_guardrails();
    test_streaming_pool_headroom();
    test_audio_bank_stream_overrides_and_addons();
    test_attach_retry();
    test_scarlett_loader_module_preference();
#if defined(_WIN32)
    test_current_process_module_enum();
#endif

    if (g_failures != 0) {
        std::fprintf(stderr, "vise_vfs_tests FAILED (%d failure(s))\n", g_failures);
        return 1;
    }
    std::printf("vise_vfs_tests PASS (%d checks)\n", g_passes);
    return 0;
}
