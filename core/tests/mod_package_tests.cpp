#include <vise/mod_package.hpp>
#include <vise/overlay_asset_validation.hpp>
#include <vise/offline_core.hpp>
#include <vise/offline_plugin_manager.hpp>

#include "mod_package_test_config.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace {

namespace mp = vise::mod_package;
using vise::offline::Core;
using vise::offline::PluginManager;

int g_failures = 0;

void check(bool condition, const char* expression, const char* test, int line)
{
    if (!condition) {
        std::fprintf(stderr, "FAIL %s:%d [%s]: %s\n", test, line, expression, __func__);
        ++g_failures;
    }
}

#define CHECK(expr) check((expr), #expr, __func__, __LINE__)

std::string utf8(const std::filesystem::path& path)
{
    const auto text = path.u8string();
    return std::string(reinterpret_cast<const char*>(text.data()), text.size());
}

class ScopedTempDir {
public:
    ScopedTempDir() = default;

    ~ScopedTempDir()
    {
        if (!path_.empty()) {
            std::error_code ec;
            std::filesystem::remove_all(path_, ec);
        }
    }

    ScopedTempDir(const ScopedTempDir&) = delete;
    ScopedTempDir& operator=(const ScopedTempDir&) = delete;

    bool create(std::string_view prefix)
    {
        std::error_code ec;
        const auto base = std::filesystem::temp_directory_path(ec);
        if (ec)
            return false;
        const auto stamp = static_cast<unsigned long long>(
            std::chrono::steady_clock::now().time_since_epoch().count());
        for (unsigned attempt = 0; attempt < 128; ++attempt) {
            const auto candidate = base / (std::string(prefix) + "-" + std::to_string(stamp) +
                                           "-" + std::to_string(attempt));
            if (std::filesystem::create_directory(candidate, ec) && !ec) {
                path_ = candidate;
                return true;
            }
            ec.clear();
        }
        return false;
    }

    const std::filesystem::path& path() const noexcept { return path_; }

private:
    std::filesystem::path path_;
};

bool write_file(const std::filesystem::path& path, std::string_view contents)
{
    std::error_code ec;
    if (!path.parent_path().empty())
        std::filesystem::create_directories(path.parent_path(), ec);
    std::ofstream output(path, std::ios::binary);
    if (!output)
        return false;
    output.write(contents.data(), static_cast<std::streamsize>(contents.size()));
    return static_cast<bool>(output);
}

std::string plugin_json(std::string_view id, std::string_view entry,
                        const std::vector<std::string>& plugins, int load_order = 0,
                        std::string_view name = {})
{
    std::string json = "{\"schema\":\"vise.mod.v1\",\"id\":\"";
    json += id;
    json += "\",\"name\":\"";
    json += name.empty() ? id : name;
    json += "\",\"version\":\"1.2.3\",\"entry\":\"";
    json += entry;
    json += "\",\"plugins\":[";
    for (std::size_t i = 0; i < plugins.size(); ++i) {
        if (i != 0u)
            json += ',';
        json += '"';
        json += plugins[i];
        json += '"';
    }
    json += "],\"load_order\":";
    json += std::to_string(load_order);
    json += '}';
    return json;
}

bool make_package(const std::filesystem::path& root, std::string_view id, std::string_view entry,
                  const std::vector<std::string>& plugins, int load_order = 0)
{
    if (!write_file(root / mp::manifest_filename,
                    plugin_json(id, entry, plugins, load_order))) {
        return false;
    }
    if (!write_file(root / entry, "-- fixture\n"))
        return false;
    for (const auto& plugin : plugins) {
        if (!write_file(root / plugin, "not a real plugin"))
            return false;
    }
    return true;
}

void test_parse_valid_manifest()
{
    const auto json = R"json({
      "schema": "vise.mod.v1",
      "id": "vise_trailer",
      "name": "Trailer Hoes",
      "version": "0.4.4",
      "entry": "scripts/main.luau",
      "plugins": ["plugins/vise-trailer-cash.asi", "plugins/audio.so"],
      "load_order": -3
    })json";
    const auto result = mp::parse_manifest(json);
    CHECK(result.valid);
    CHECK(result.issue == mp::ManifestIssue::none);
    CHECK(result.manifest.schema == "vise.mod.v1");
    CHECK(result.manifest.id == "vise_trailer");
    CHECK(result.manifest.name == "Trailer Hoes");
    CHECK(result.manifest.version == "0.4.4");
    CHECK(result.manifest.entry == "scripts/main.luau");
    CHECK(result.manifest.plugins.size() == 2u);
    CHECK(result.manifest.plugins[0] == "plugins/vise-trailer-cash.asi");
    CHECK(result.manifest.plugins[1] == "plugins/audio.so");
    CHECK(result.manifest.load_order == -3);
}

void test_parse_defaults_and_unknown_fields()
{
    const auto result = mp::parse_manifest(
        R"({"schema":"vise.mod.v1","id":"pkg_1","entry":"main.luau","future_field":{"x":1}})");
    CHECK(result.valid);
    CHECK(result.manifest.name == "pkg_1");
    CHECK(result.manifest.version.empty());
    CHECK(result.manifest.plugins.empty());
    CHECK(result.manifest.load_order == 0);
}

void test_parse_errors()
{
    struct Case {
        std::string_view json;
        mp::ManifestIssue issue;
    };
    const Case cases[] = {
        {"{", mp::ManifestIssue::malformed_json},
        {"[]", mp::ManifestIssue::malformed_json},
        {R"({"schema":"vise.mod.v1","id":"x","entry":"main.luau"} trailing)",
         mp::ManifestIssue::malformed_json},
        {R"({"schema":"vise.mod.v1","schema":"vise.mod.v1","id":"x","entry":"main.luau"})",
         mp::ManifestIssue::malformed_json},
        {R"({"entry":"main.luau","id":"x"})", mp::ManifestIssue::missing_schema},
        {R"({"schema":"vise.mod.v2","id":"x","entry":"main.luau"})",
         mp::ManifestIssue::unsupported_schema},
        {R"({"schema":"vise.mod.v1","entry":"main.luau"})", mp::ManifestIssue::missing_id},
        {R"({"schema":"vise.mod.v1","id":"x","entry":""})", mp::ManifestIssue::invalid_entry},
        {R"({"schema":"vise.mod.v1","id":1,"entry":"main.luau"})",
         mp::ManifestIssue::invalid_field_type},
        {R"({"schema":"vise.mod.v1","id":"x","name":1,"entry":"main.luau"})",
         mp::ManifestIssue::invalid_field_type},
        {R"({"schema":"vise.mod.v1","id":"x","version":1,"entry":"main.luau"})",
         mp::ManifestIssue::invalid_field_type},
        {R"({"schema":"vise.mod.v1","id":"x","entry":1})",
         mp::ManifestIssue::invalid_field_type},
        {R"({"schema":"vise.mod.v1","id":"x","entry":"main.luau","plugins":"a.asi"})",
         mp::ManifestIssue::invalid_field_type},
        {R"({"schema":"vise.mod.v1","id":"x","entry":"main.luau","plugins":[1]})",
         mp::ManifestIssue::invalid_plugin},
        {R"({"schema":"vise.mod.v1","id":"x","entry":"main.luau","load_order":1.5})",
         mp::ManifestIssue::invalid_load_order},
        {R"({"schema":"vise.mod.v1","id":"x","entry":"main.luau","load_order":"1"})",
         mp::ManifestIssue::invalid_load_order},
        {R"({"schema":"vise.mod.v1","id":"x","entry":"main.luau","load_order":2000000})",
         mp::ManifestIssue::invalid_load_order},
    };
    for (const auto& item : cases) {
        const auto result = mp::parse_manifest(item.json);
        if (result.valid || result.issue != item.issue) {
            std::fprintf(stderr, "manifest case failed: expected %s, got %s (%s)\n",
                         mp::manifest_issue_name(item.issue),
                         mp::manifest_issue_name(result.issue), result.detail.c_str());
            ++g_failures;
        }
    }
}

void test_id_rules()
{
    const char* valid[] = {"a", "A1", "vise_trailer", "a.b-c_d", "com0", "x.y"};
    for (const char* id : valid)
        CHECK(mp::valid_package_id(id));

    const char* invalid[] = {"", "-a", ".a", "a b", "a/b", "a\\b", "lib", "LIB", "examples",
                             ".data", ".disabled", "con", "CON", "con.txt", "nul", "com1",
                             "LPT9", "a.", "x..", "a..b", "vise.trailer."};
    for (const char* id : invalid) {
        std::string reason;
        if (mp::valid_package_id(id, &reason)) {
            std::fprintf(stderr, "id '%s' should have been rejected\n", id);
            ++g_failures;
        }
    }

    const std::string id_64(64u, 'a');
    CHECK(mp::valid_package_id(id_64));
    const std::string id_65(65u, 'a');
    CHECK(!mp::valid_package_id(id_65));
}

void test_entry_and_plugin_paths()
{
    const char* entry_valid[] = {"main.luau", "scripts/main.luau", "a/b/c.luau"};
    for (const char* entry : entry_valid)
        CHECK(mp::valid_entry_path(entry));

    const char* entry_invalid[] = {"/abs/main.luau", "../main.luau", "scripts/../main.luau",
                                   "scripts\\main.luau", "scripts/main.txt", "scripts//main.luau",
                                   "C:/scripts/main.luau", "scripts/main.luau/", ".luau",
                                   "scripts/./main.luau", ""};
    for (const char* entry : entry_invalid) {
        std::string reason;
        if (mp::valid_entry_path(entry, &reason)) {
            std::fprintf(stderr, "entry '%s' should have been rejected\n", entry);
            ++g_failures;
        }
    }

    const char* plugin_invalid[] = {"plugins/a.dll", "../a.asi", "/a.asi", "plugins/../a.asi",
                                    "plugins/a", ""};
    for (const char* plugin : plugin_invalid) {
        std::string reason;
        if (mp::valid_relative_file(plugin, ".asi", &reason) ||
            mp::valid_relative_file(plugin, ".so", &reason)) {
            std::fprintf(stderr, "plugin '%s' should have been rejected\n", plugin);
            ++g_failures;
        }
    }
    CHECK(mp::valid_relative_file("plugins/a.asi", ".asi"));
    CHECK(mp::valid_relative_file("plugins/a.so", ".so"));

    // Manifest strings become paths. Invalid UTF-8 must be rejected before a
    // Windows path constructor can throw on it.
    const std::string invalid_byte = std::string("scripts/") + static_cast<char>(0xFF) + ".luau";
    CHECK(!mp::valid_entry_path(invalid_byte));
    CHECK(!mp::valid_relative_file(invalid_byte, ".luau"));
    const std::string truncated = std::string("scripts/") + static_cast<char>(0xE2) + ".luau";
    CHECK(!mp::valid_entry_path(truncated));
    CHECK(mp::valid_entry_path("scripts/h\xC3\xA9llo.luau"));

    const std::string bad_entry_json =
        std::string(R"({"schema":"vise.mod.v1","id":"pkg","entry":"scripts/)") +
        static_cast<char>(0xFF) + R"(.luau"})";
    const auto bad_entry = mp::parse_manifest(bad_entry_json);
    CHECK(!bad_entry.valid);
    CHECK(bad_entry.issue == mp::ManifestIssue::invalid_entry);

    const std::string bad_plugin_json =
        std::string(R"({"schema":"vise.mod.v1","id":"pkg","entry":"main.luau","plugins":["plugins/)") +
        static_cast<char>(0x80) + R"(.asi"]})";
    const auto bad_plugin = mp::parse_manifest(bad_plugin_json);
    CHECK(!bad_plugin.valid);
    CHECK(bad_plugin.issue == mp::ManifestIssue::invalid_plugin);
}

void test_packages_root_for_scripts()
{
    const std::filesystem::path runner("/runner");
    CHECK(mp::packages_root_for_scripts(runner, "scripts") == runner / "packages");
    CHECK(mp::packages_root_for_scripts(runner, "custom/scripts") ==
          runner / "custom" / "packages");
    CHECK(mp::packages_root_for_scripts(runner, "custom/scripts/") ==
          runner / "custom" / "packages");
    CHECK(mp::packages_root_for_scripts(runner, "./scripts") == runner / "packages");
    // The Luau adapter passes the already-absolute scripts directory.
    CHECK(mp::packages_root_for_scripts({}, "/runner/custom/scripts") ==
          std::filesystem::path("/runner/custom/packages"));
}

void test_bridge_rejection_in_manifest()
{
    const char* bridges[] = {"vise-menu.asi", "vise-luau.asi", "vise-vfs.asi", "vise-mnk.asi",
                             "libvise-menu.so", "libvise-luau.so", "libvise-vfs.so",
                             "libvise-mnk.so"};
    for (const char* bridge : bridges) {
        CHECK(mp::is_bridge_plugin_name(bridge));
        const auto json = plugin_json("pkg", "main.luau",
                                      {std::string("plugins/") + bridge});
        const auto result = mp::parse_manifest(json);
        CHECK(!result.valid);
        CHECK(result.issue == mp::ManifestIssue::invalid_plugin);
    }
    CHECK(!mp::is_bridge_plugin_name("vise-other.asi"));
    CHECK(!mp::is_bridge_plugin_name("vise-menu.so"));
    CHECK(!mp::is_bridge_plugin_name("nested/vise-menu.asi.dll"));

    const auto duplicate = mp::parse_manifest(
        R"({"schema":"vise.mod.v1","id":"pkg","entry":"main.luau","plugins":["plugins/a.asi","plugins/a.asi"]})");
    CHECK(!duplicate.valid);
    CHECK(duplicate.issue == mp::ManifestIssue::invalid_plugin);
}

void test_discovery()
{
    ScopedTempDir temp;
    CHECK(temp.create("vise-mod-package-scan"));
    const auto packages = temp.path() / "packages";

    CHECK(make_package(packages / "vise_alpha", "vise_alpha", "scripts/main.luau",
                       {"plugins/alpha.asi"}, 2));
    CHECK(make_package(packages / "vise_beta", "vise_beta", "main.luau", {}, -1));
    CHECK(make_package(packages / ".disabled" / "vise_gamma", "vise_gamma", "main.luau",
                       {"plugins/gamma.asi"}, 0));
    CHECK(make_package(packages / ".disabled" / "vise_alpha", "vise_alpha", "main.luau", {},
                       0));

    CHECK(write_file(packages / "bad id" / mp::manifest_filename,
                     plugin_json("bad id", "main.luau", {})));
    CHECK(write_file(packages / "bad id" / "main.luau", "-- fixture\n"));

    CHECK(write_file(packages / "vise_escape" / mp::manifest_filename,
                     plugin_json("vise_escape", "../escape.luau", {})));

    CHECK(write_file(packages / "vise_missing_plugin" / mp::manifest_filename,
                     plugin_json("vise_missing_plugin", "main.luau", {"plugins/none.asi"})));
    CHECK(write_file(packages / "vise_missing_plugin" / "main.luau", "-- fixture\n"));

#ifndef _WIN32
    std::error_code link_ec;
    std::filesystem::create_directory_symlink(packages / "vise_alpha",
                                              packages / "vise_link", link_ec);
    const bool made_link = !link_ec;
#endif

    const auto scan = mp::scan_packages(packages);
    CHECK(scan.active.size() == 3u);
    if (scan.active.size() == 3u) {
        CHECK(scan.active[0].id == "vise_beta");
        CHECK(scan.active[0].manifest.load_order == -1);
        CHECK(scan.active[1].id == "vise_missing_plugin");
        CHECK(scan.active[2].id == "vise_alpha");
    }
    CHECK(scan.disabled.size() == 1u);
    if (scan.disabled.size() == 1u) {
        CHECK(scan.disabled[0].id == "vise_gamma");
        CHECK(scan.disabled[0].disabled);
    }
    CHECK(scan.invalid.size() == 3u);
    bool saw_stale = false;
    for (const auto& entry : scan.invalid) {
        if (entry.id == "vise_alpha" && entry.disabled)
            saw_stale = entry.error.find("shadowed") != std::string::npos;
    }
    CHECK(saw_stale);
    CHECK(scan.root_error.empty());
#ifndef _WIN32
    CHECK(made_link);
    if (made_link)
        CHECK(scan.skipped_links.size() == 1u);
#endif

    // A declared native that is absent keeps the package valid; native loading
    // logs one warning and skips it.
    const auto active_plugins = mp::package_plugin_load_list(scan);
    CHECK(active_plugins.size() == 2u);
    if (active_plugins.size() == 2u) {
        CHECK(active_plugins[0].package_id == "vise_missing_plugin");
        CHECK(active_plugins[0].relative_path == "plugins/none.asi");
        CHECK(active_plugins[1].package_id == "vise_alpha");
        CHECK(active_plugins[1].relative_path == "plugins/alpha.asi");
    }

    // An empty or missing packages root is not an error.
    const auto missing = mp::scan_packages(temp.path() / "absent");
    CHECK(missing.active.empty());
    CHECK(missing.disabled.empty());
    CHECK(missing.invalid.empty());
}

void test_entry_symlink_escape()
{
#ifndef _WIN32
    ScopedTempDir temp;
    CHECK(temp.create("vise-mod-package-escape"));
    const auto packages = temp.path() / "packages";
    const auto root = packages / "vise_symlink";
    CHECK(write_file(root / mp::manifest_filename,
                     plugin_json("vise_symlink", "scripts/main.luau", {})));

    const auto outside = temp.path() / "outside";
    CHECK(write_file(outside / "main.luau", "-- outside\n"));
    std::error_code ec;
    std::filesystem::create_directories(root, ec);
    std::filesystem::create_directory_symlink(outside, root / "scripts", ec);
    CHECK(!ec);

    const auto result = mp::load_package_manifest(root);
    CHECK(!result.valid);
    CHECK(result.issue == mp::ManifestIssue::invalid_entry);
#endif
}

void test_packages_root_link_rejected()
{
#ifndef _WIN32
    ScopedTempDir temp;
    CHECK(temp.create("vise-mod-package-rootlink"));
    const auto outside = temp.path() / "elsewhere";
    CHECK(make_package(outside / "vise_hidden", "vise_hidden", "main.luau", {}, 0));
    const auto packages = temp.path() / "packages";
    std::error_code ec;
    std::filesystem::create_directory_symlink(outside, packages, ec);
    CHECK(!ec);

    const auto scan = mp::scan_packages(packages);
    CHECK(scan.active.empty());
    CHECK(scan.disabled.empty());
    CHECK(scan.invalid.empty());
    CHECK(scan.skipped_links.empty());
    CHECK(!scan.root_error.empty());
    CHECK(scan.root_error.find("not followed") != std::string::npos);
#endif
}

void test_manifest_bom_and_trailing_root_separator()
{
    ScopedTempDir temp;
    CHECK(temp.create("vise-mod-package-bom"));
    const auto packages = temp.path() / "packages";
    const auto root = packages / "vise_bom";

    std::string json = "\xEF\xBB\xBF";
    json += plugin_json("vise_bom", "main.luau", {});
    CHECK(write_file(root / mp::manifest_filename, json));
    CHECK(write_file(root / "main.luau", "-- fixture\n"));

    const auto loaded = mp::load_package_manifest(root);
    CHECK(loaded.valid);
    CHECK(loaded.manifest.id == "vise_bom");

    // The documented `packages/<id>/` form must not turn into id_mismatch.
    const auto with_separator = std::filesystem::path(utf8(root) + "/");
    CHECK(with_separator.filename().empty());
    const auto trailing = mp::load_package_manifest(with_separator);
    CHECK(trailing.valid);
    CHECK(trailing.manifest.id == "vise_bom");
}

void test_package_caps_are_shared()
{
    ScopedTempDir temp;
    CHECK(temp.create("vise-mod-package-caps"));
    const auto packages = temp.path() / "packages";
    const auto root = packages / "vise_big";
    CHECK(make_package(root, "vise_big", "main.luau", {}));
    for (int i = 0; i < 258; ++i) {
        CHECK(write_file(root / "assets" / ("f" + std::to_string(i) + ".bin"), "x"));
    }

    const auto loaded = mp::load_package_manifest(root);
    CHECK(!loaded.valid);
    CHECK(loaded.issue == mp::ManifestIssue::package_too_large);
    CHECK(loaded.detail.find("256") != std::string::npos);

    const auto scan = mp::scan_packages(packages);
    CHECK(scan.active.empty());
    CHECK(scan.invalid.size() == 1u);
    if (scan.invalid.size() == 1u) {
        CHECK(scan.invalid[0].id == "vise_big");
        CHECK(scan.invalid[0].error.find("256") != std::string::npos);
    }
}

void test_declared_plugin_escape_rejected()
{
#ifndef _WIN32
    ScopedTempDir temp;
    CHECK(temp.create("vise-mod-package-plugin-escape"));
    const auto packages = temp.path() / "packages";
    const auto root = packages / "vise_plugin_escape";
    CHECK(write_file(root / mp::manifest_filename,
                     plugin_json("vise_plugin_escape", "main.luau", {"plugins/evil.asi"})));
    CHECK(write_file(root / "main.luau", "-- fixture\n"));
    const auto outside = temp.path() / "outside";
    CHECK(write_file(outside / "evil.asi", "not a real plugin"));
    std::error_code ec;
    std::filesystem::create_directory_symlink(outside, root / "plugins", ec);
    CHECK(!ec);

    const auto loaded = mp::load_package_manifest(root);
    CHECK(!loaded.valid);
    CHECK(loaded.issue == mp::ManifestIssue::invalid_plugin);
#endif
}

void test_plugin_ordering()
{
    ScopedTempDir temp;
    CHECK(temp.create("vise-mod-package-order"));
    const auto packages = temp.path() / "packages";

    CHECK(make_package(packages / "aa", "aa", "main.luau",
                       {"plugins/z.so", "plugins/a.so"}, 0));
    CHECK(make_package(packages / "zz", "zz", "main.luau", {"plugins/zz.so"}, 5));
    CHECK(make_package(packages / "bb", "bb", "main.luau", {"plugins/bb.so"}, 5));

    const auto scan = mp::scan_packages(packages);
    CHECK(scan.active.size() == 3u);
    const auto list = mp::package_plugin_load_list(scan);
    CHECK(list.size() == 4u);
    if (list.size() == 4u) {
        CHECK(list[0].package_id == "aa" && list[0].relative_path == "plugins/a.so");
        CHECK(list[1].package_id == "aa" && list[1].relative_path == "plugins/z.so");
        CHECK(list[2].package_id == "bb" && list[2].relative_path == "plugins/bb.so");
        CHECK(list[3].package_id == "zz" && list[3].relative_path == "plugins/zz.so");
        CHECK(list[0].load_order == 0 && list[3].load_order == 5);
    }

    const auto declared = mp::declared_package_plugins(scan);
    CHECK(declared.size() == 4u);
    if (declared.size() == 4u) {
        CHECK(declared[0].filename == "a.so");
        CHECK(declared[0].package_id == "aa");
    }
}

void test_package_asset_paths()
{
    ScopedTempDir temp;
    CHECK(temp.create("vise-package-assets"));
    const auto packages = temp.path() / "packages";
    const auto assets = packages / "vise_trailer" / "assets";
    const auto scripts = packages / "vise_trailer" / "scripts";
    CHECK(write_file(assets / "icon.png", "png"));
    CHECK(write_file(scripts / "main.luau", "--"));
    CHECK(write_file(temp.path() / "outside.png", "png"));
    CHECK(write_file(packages / "vise_trailer" / "root.png", "png"));

    std::filesystem::path target;
    const auto icon = assets / "icon.png";
    CHECK(vise::core::resolve_contained_package_asset_path(
        packages, utf8(icon), target));
    CHECK(target == std::filesystem::weakly_canonical(icon));

    target.clear();
    CHECK(vise::core::resolve_contained_package_asset_path(
        packages, "vise_trailer/assets/icon.png", target));
    CHECK(!target.empty());

    CHECK(!vise::core::resolve_contained_package_asset_path(
        packages, utf8(scripts / "main.luau"), target));
    CHECK(!vise::core::resolve_contained_package_asset_path(
        packages, "vise_trailer/assets/../scripts/main.luau", target));
    CHECK(!vise::core::resolve_contained_package_asset_path(
        packages, utf8(packages / "vise_trailer" / "root.png"), target));
    CHECK(!vise::core::resolve_contained_package_asset_path(
        packages, utf8(temp.path() / "outside.png"), target));
    CHECK(!vise::core::resolve_contained_package_asset_path(
        packages, "vise_trailer/assets/missing.png", target));

#ifndef _WIN32
    std::error_code link_ec;
    std::filesystem::create_symlink(temp.path() / "outside.png", assets / "link.png",
                                    link_ec);
    CHECK(!link_ec);
    CHECK(!vise::core::resolve_contained_package_asset_path(
        packages, utf8(assets / "link.png"), target));
#endif

    const auto flat_root = temp.path() / "flat";
    CHECK(write_file(flat_root / "flat.png", "png"));
    std::vector<std::filesystem::path> roots{flat_root, packages};
    CHECK(vise::core::resolve_overlay_asset_path(roots, "flat.png", target));
    CHECK(vise::core::resolve_overlay_asset_path(roots, utf8(icon), target));
    CHECK(!vise::core::resolve_overlay_asset_path(roots, utf8(scripts / "main.luau"),
                                                  target));
}

void test_manager_flat_exclusion_and_package_load()
{
    ScopedTempDir temp;
    CHECK(temp.create("vise-mod-package-manager"));
    const auto runner = temp.path() / "runner";
    const auto plugins = runner / "plugins";
    const auto packages = runner / "packages";

    CHECK(write_file(plugins / "01-flat.asi", ""));
    CHECK(write_file(plugins / "dup.asi", ""));
    std::error_code ec;
    CHECK(std::filesystem::copy_file(std::filesystem::path(module_fixture), plugins / "01-flat.asi",
                                     std::filesystem::copy_options::overwrite_existing, ec) &&
          !ec);
    CHECK(std::filesystem::copy_file(std::filesystem::path(module_fixture), plugins / "dup.asi",
                                     std::filesystem::copy_options::overwrite_existing, ec) &&
          !ec);

    const auto package_root = packages / "pkg_a";
    CHECK(make_package(package_root, "pkg_a", "scripts/main.luau",
                       {"plugins/dup.asi", "plugins/10-package.asi"}, 1));
    CHECK(write_file(package_root / "plugins" / "dup.asi", ""));
    CHECK(write_file(package_root / "plugins" / "10-package.asi", ""));
    CHECK(std::filesystem::copy_file(std::filesystem::path(module_fixture), package_root / "plugins" / "dup.asi",
                                     std::filesystem::copy_options::overwrite_existing, ec) &&
          !ec);
    CHECK(std::filesystem::copy_file(std::filesystem::path(module_fixture),
                                     package_root / "plugins" / "10-package.asi",
                                     std::filesystem::copy_options::overwrite_existing, ec) &&
          !ec);

    const auto scan = mp::scan_packages(packages);
    CHECK(scan.active.size() == 1u);

    std::vector<PluginManager::ExcludedPlugin> exclusions;
    for (const auto& declared : mp::declared_package_plugins(scan)) {
        const auto found = std::find_if(
            exclusions.begin(), exclusions.end(),
            [&declared](const PluginManager::ExcludedPlugin& item) {
                return mp::same_plugin_filename(item.filename, declared.filename);
            });
        if (found == exclusions.end())
            exclusions.push_back({declared.filename, "package " + declared.package_id});
    }
    CHECK(exclusions.size() == 2u);

    auto log_sink = [](void*, vise_log_level_t, vise_str_view_t) noexcept {};
    {
        Core core(log_sink, nullptr);
        PluginManager manager(core);

        const auto flat_report = manager.load_directory(plugins, exclusions);
        CHECK(flat_report.loaded == 1u);
        CHECK(flat_report.failures.empty());
        CHECK(flat_report.excluded.size() == 1u);
        if (flat_report.excluded.size() == 1u)
            CHECK(flat_report.excluded[0].filename == "dup.asi");

        const auto mods = runner / "mods";
        CHECK(write_file(mods / "01-flat.asi", "duplicate"));
        CHECK(write_file(mods / "dup.asi", "package-owned"));
        CHECK(write_file(mods / "shvi_core.dll", "foreign"));
        CHECK(std::filesystem::copy_file(std::filesystem::path(module_fixture), mods / "secondary.asi", ec));
        const auto extra = manager.load_runner_mods(mods, exclusions);
        CHECK(extra.loaded == 1u);
        CHECK(extra.failures.empty());
        CHECK(extra.excluded.size() == 1u);

        const auto package_report = manager.load_package_plugins(scan, runner);
        CHECK(package_report.loaded == 2u);
        CHECK(package_report.failures.empty());
        CHECK(package_report.plain.empty());
        CHECK(package_report.rejected.empty());

        const std::vector<std::string> expected{"01-flat.asi", "secondary.asi", "10-package.asi", "dup.asi"};
        CHECK(manager.loaded_names() == expected);
        CHECK(manager.counts().loaded == 4u);
        // Only the flat plugins are reloadable; package natives are restart-scoped.
        CHECK(manager.counts().reloadable == 2u);
        const auto refused = manager.reload_plugin(package_root / "plugins" / "10-package.asi");
        CHECK(refused.status == VISE_ERR_NOT_SUPPORTED);
        CHECK(refused.message.find("restart-scoped") != std::string::npos);
        CHECK(!std::filesystem::exists(package_root / "plugins" / ".vise-hot"));
        CHECK(manager.loaded_names() == expected);
    }
}

void test_manager_watch_keeps_exclusions()
{
    ScopedTempDir temp;
    CHECK(temp.create("vise-mod-package-watch-exclusion"));
    const auto runner = temp.path() / "runner";
    const auto plugins = runner / "plugins";
    std::error_code ec;
    std::filesystem::create_directories(plugins, ec);
    CHECK(!ec);
    for (const char* name : {"dup.asi", "solo.asi"}) {
        CHECK(std::filesystem::copy_file(std::filesystem::path(module_fixture), plugins / name,
                                         std::filesystem::copy_options::overwrite_existing, ec) &&
              !ec);
    }

    auto log_sink = [](void*, vise_log_level_t, vise_str_view_t) noexcept {};
    Core core(log_sink, nullptr);
    PluginManager manager(core, {.watch = true, .extension = u8".asi"});
    const std::vector<PluginManager::ExcludedPlugin> exclusions{
        {"dup.asi", "package 'dup' provides this plugin"}};
    const auto report = manager.load_directory(plugins, exclusions);
    CHECK(report.loaded == 1u);
    CHECK(report.excluded.size() == 1u);

    // The watcher must keep honoring the startup exclusion set, not admit the
    // flat copy after the settle window.
    const auto start = PluginManager::Clock::now();
    manager.poll(start);
    manager.poll(start + std::chrono::milliseconds(500));
    manager.poll(start + std::chrono::milliseconds(1000));
    const std::vector<std::string> expected{"solo.asi"};
    CHECK(manager.loaded_names() == expected);
}

void test_manager_skips_missing_declared_plugin()
{
    ScopedTempDir temp;
    CHECK(temp.create("vise-mod-package-optional-plugin"));
    const auto runner = temp.path() / "runner";
    const auto packages = runner / "packages";
    const auto root = packages / "vise_optional";

    CHECK(write_file(root / mp::manifest_filename,
                     plugin_json("vise_optional", "main.luau",
                                 {"plugins/present.asi", "plugins/absent.asi"})));
    CHECK(write_file(root / "main.luau", "-- fixture\n"));
    CHECK(write_file(root / "plugins" / "present.asi", ""));
    std::error_code ec;
    CHECK(std::filesystem::copy_file(std::filesystem::path(module_fixture),
                                     root / "plugins" / "present.asi",
                                     std::filesystem::copy_options::overwrite_existing, ec) &&
          !ec);

    const auto scan = mp::scan_packages(packages);
    CHECK(scan.active.size() == 1u);
    CHECK(scan.invalid.empty());

    auto log_sink = [](void*, vise_log_level_t, vise_str_view_t) noexcept {};
    Core core(log_sink, nullptr);
    PluginManager manager(core);
    const auto report = manager.load_package_plugins(scan, runner);
    CHECK(report.loaded == 1u);
    CHECK(report.failures.empty());
    CHECK(report.rejected.size() == 1u);
    if (report.rejected.size() == 1u) {
        CHECK(report.rejected[0].status == VISE_ERR_NOT_FOUND);
        CHECK(report.rejected[0].message.find("absent.asi") != std::string::npos);
        CHECK(report.rejected[0].message.find("missing") != std::string::npos);
    }
    CHECK(manager.loaded_count() == 1u);
}

void test_manager_dedupes_package_plugins_and_never_shadows()
{
    ScopedTempDir temp;
    CHECK(temp.create("vise-mod-package-duplicates"));
    const auto runner = temp.path() / "runner";
    const auto packages = runner / "packages";
    std::error_code ec;
    std::filesystem::create_directories(runner / "plugins", ec);

    const auto make_duplicate = [&](const char* id, int load_order) {
        const auto root = packages / id;
        if (!write_file(root / mp::manifest_filename,
                        plugin_json(id, "main.luau", {"plugins/dup.asi"}, load_order))) {
            return false;
        }
        if (!write_file(root / "main.luau", "-- fixture\n"))
            return false;
        if (!write_file(root / "plugins" / "dup.asi", ""))
            return false;
        std::error_code copy_ec;
        return std::filesystem::copy_file(std::filesystem::path(module_fixture),
                                          root / "plugins" / "dup.asi",
                                          std::filesystem::copy_options::overwrite_existing,
                                          copy_ec) &&
               !copy_ec;
    };
    CHECK(make_duplicate("aa_dup", 0));
    CHECK(make_duplicate("bb_dup", 1));

    const auto scan = mp::scan_packages(packages);
    CHECK(scan.active.size() == 2u);

    auto log_sink = [](void*, vise_log_level_t, vise_str_view_t) noexcept {};
    Core core(log_sink, nullptr);
    // watch/shadow enabled: package natives still must not create .vise-hot
    // inside a package directory.
    PluginManager manager(core, {.watch = true, .extension = u8".asi"});
    const auto report = manager.load_package_plugins(scan, runner);
    CHECK(report.loaded == 1u);
    CHECK(report.failures.empty());
    CHECK(report.rejected.size() == 1u);
    if (report.rejected.size() == 1u) {
        CHECK(report.rejected[0].message.find("already declared by package") != std::string::npos);
        CHECK(report.rejected[0].message.find("bb_dup") != std::string::npos);
    }
    CHECK(manager.loaded_count() == 1u);
    CHECK(!std::filesystem::exists(packages / "aa_dup" / "plugins" / ".vise-hot"));
    CHECK(!std::filesystem::exists(packages / "bb_dup" / "plugins" / ".vise-hot"));
}

void test_optional_entry_and_package_kinds()
{
    // Omitted entry is valid in vise.mod.v1 (asset-only or native-plugin-only packages).
    const auto omitted = mp::parse_manifest(R"({"schema":"vise.mod.v1","id":"asset_only"})");
    CHECK(omitted.valid);
    CHECK(omitted.issue == mp::ManifestIssue::none);
    CHECK(omitted.manifest.id == "asset_only");
    CHECK(omitted.manifest.name == "asset_only");
    CHECK(omitted.manifest.entry.empty());

    // Explicit empty string or non-string entry must still fail.
    const auto empty_entry =
        mp::parse_manifest(R"({"schema":"vise.mod.v1","id":"asset_only","entry":""})");
    CHECK(!empty_entry.valid);
    CHECK(empty_entry.issue == mp::ManifestIssue::invalid_entry);

    const auto null_entry =
        mp::parse_manifest(R"({"schema":"vise.mod.v1","id":"asset_only","entry":null})");
    CHECK(!null_entry.valid);
    CHECK(null_entry.issue == mp::ManifestIssue::invalid_field_type);

    // Keep ManifestIssue::missing_entry enum value intact for callers.
    CHECK(std::string_view(mp::manifest_issue_name(mp::ManifestIssue::missing_entry)) ==
          "missing_entry");

    ScopedTempDir temp;
    CHECK(temp.create("vise-mod-package-kinds"));
    const auto packages = temp.path() / "packages";

    // Asset-only package (no entry, no plugins, only stream/textures/patches/overrides).
    const auto asset_root = packages / "asset_pack";
    CHECK(write_file(asset_root / mp::manifest_filename,
                     R"({"schema":"vise.mod.v1","id":"asset_pack","name":"Asset Pack"})"));
    CHECK(write_file(asset_root / "stream" / "addon" / "prop.zdr", "zdr"));
    CHECK(write_file(asset_root / "textures" / "skin.dgtex", "dgtex"));
    CHECK(write_file(asset_root / "patches" / "tune.vpatch.json", "{}"));
    CHECK(write_file(asset_root / "overrides" / "common" / "data" / "a.meta", "<A/>"));

    // Plugin-only package (no entry, declared native plugin).
    const auto plugin_root = packages / "plugin_pack";
    CHECK(write_file(plugin_root / mp::manifest_filename,
                     R"({"schema":"vise.mod.v1","id":"plugin_pack","plugins":["plugins/p.asi"]})"));
    CHECK(write_file(plugin_root / "plugins" / "p.asi", "native"));

    // Hybrid package (entry + plugins + game-asset dirs).
    const auto hybrid_root = packages / "hybrid_pack";
    CHECK(make_package(hybrid_root, "hybrid_pack", "scripts/main.luau", {"plugins/h.asi"}, 1));
    CHECK(write_file(hybrid_root / "stream" / "car.zft", "zft"));

    const auto scan = mp::scan_packages(packages);
    CHECK(scan.active.size() == 3u);
    CHECK(scan.invalid.empty());

    const auto find_active = [&](std::string_view id) -> const mp::PackageEntry* {
        for (const auto& entry : scan.active) {
            if (entry.id == id)
                return &entry;
        }
        return nullptr;
    };

    const auto* asset_entry = find_active("asset_pack");
    const auto* plugin_entry = find_active("plugin_pack");
    const auto* hybrid_entry = find_active("hybrid_pack");
    CHECK(asset_entry != nullptr && asset_entry->manifest.entry.empty());
    CHECK(plugin_entry != nullptr && plugin_entry->manifest.entry.empty());
    CHECK(hybrid_entry != nullptr && hybrid_entry->manifest.entry == "scripts/main.luau");

    if (asset_entry != nullptr) {
        CHECK(!mp::package_subdir_if_valid(*asset_entry, "stream").empty());
        CHECK(!mp::package_subdir_if_valid(*asset_entry, "textures").empty());
        CHECK(!mp::package_subdir_if_valid(*asset_entry, "patches").empty());
        CHECK(!mp::package_subdir_if_valid(*asset_entry, "overrides").empty());
        CHECK(mp::package_subdir_if_valid(*asset_entry, "missing").empty());
        CHECK(mp::package_subdir_if_valid(*asset_entry, "../asset_pack").empty());
        CHECK(mp::package_subdir_if_valid(*asset_entry, ".disabled").empty());

        mp::PackageEntry disabled_copy = *asset_entry;
        disabled_copy.disabled = true;
        CHECK(mp::package_subdir_if_valid(disabled_copy, "stream").empty());
    }

    const auto active_plugins = mp::package_plugin_load_list(scan);
    CHECK(active_plugins.size() == 2u);
}

void test_two_tier_asset_caps()
{
    CHECK(mp::is_asset_subsystem_dir("stream"));
    CHECK(mp::is_asset_subsystem_dir("STREAM"));
    CHECK(mp::is_asset_subsystem_dir("textures"));
    CHECK(mp::is_asset_subsystem_dir("Patches"));
    CHECK(mp::is_asset_subsystem_dir("overrides"));
    CHECK(!mp::is_asset_subsystem_dir("assets"));
    CHECK(!mp::is_asset_subsystem_dir("scripts"));
    CHECK(!mp::is_asset_subsystem_dir("bulk"));

    ScopedTempDir temp;
    CHECK(temp.create("vise-mod-package-asset-caps"));
    const auto packages = temp.path() / "packages";
    const auto root = packages / "vise_models";
    CHECK(make_package(root, "vise_models", "scripts/main.luau", {}));

    // 300 files across asset subsystem dirs exceed core max_package_files (256)
    // but fit well within max_package_asset_files (4096).
    for (int i = 0; i < 150; ++i) {
        CHECK(write_file(root / "stream" / "addon" / ("m" + std::to_string(i) + ".zdr"), "z"));
    }
    for (int i = 0; i < 150; ++i) {
        CHECK(write_file(root / "textures" / ("t" + std::to_string(i) + ".dgtex"), "t"));
    }

    const auto loaded = mp::load_package_manifest(root);
    CHECK(loaded.valid);

    // include_asset_dirs=false omits stream/textures/patches/overrides from watched dir stamps.
    std::string reason;
    std::vector<std::pair<std::filesystem::path, std::filesystem::file_time_type>> all_dirs;
    std::vector<std::pair<std::filesystem::path, std::filesystem::file_time_type>> core_dirs;
    CHECK(mp::package_within_caps(root, reason, &all_dirs, true));
    CHECK(mp::package_within_caps(root, reason, &core_dirs, false));

    const auto has_dir_named = [](const auto& dirs, std::string_view name) {
        for (const auto& [dir, mtime] : dirs) {
            (void)mtime;
            if (utf8(dir.filename()) == name)
                return true;
        }
        return false;
    };
    CHECK(has_dir_named(all_dirs, "stream"));
    CHECK(has_dir_named(all_dirs, "addon"));
    CHECK(has_dir_named(all_dirs, "textures"));
    CHECK(has_dir_named(all_dirs, "scripts"));
    CHECK(!has_dir_named(core_dirs, "stream"));
    CHECK(!has_dir_named(core_dirs, "addon"));
    CHECK(!has_dir_named(core_dirs, "textures"));
    CHECK(has_dir_named(core_dirs, "scripts"));

    // Core payload still fails at >256 files even with asset dirs present.
    for (int i = 0; i < 258; ++i) {
        CHECK(write_file(root / "assets" / ("a" + std::to_string(i) + ".bin"), "x"));
    }
    const auto core_over = mp::load_package_manifest(root);
    CHECK(!core_over.valid);
    CHECK(core_over.issue == mp::ManifestIssue::package_too_large);
    CHECK(core_over.detail.find("256") != std::string::npos);
}

void test_manager_rejects_nested_bridge()
{
    ScopedTempDir temp;
    CHECK(temp.create("vise-mod-package-bridge"));

    mp::PackageScan scan;
    mp::PackageEntry entry{};
    entry.id = "pkg_bridge";
    entry.root = temp.path() / "packages" / "pkg_bridge";
    entry.valid = true;
    entry.manifest.id = entry.id;
    entry.manifest.plugins.push_back("plugins/vise-menu.asi");
    scan.active.push_back(entry);

    auto log_sink = [](void*, vise_log_level_t, vise_str_view_t) noexcept {};
    Core core(log_sink, nullptr);
    PluginManager manager(core);
    const auto report = manager.load_package_plugins(scan, temp.path());
    CHECK(report.loaded == 0u);
    CHECK(report.rejected.size() == 1u);
    if (report.rejected.size() == 1u) {
        CHECK(report.rejected[0].message.find("bridge") != std::string::npos);
        CHECK(report.rejected[0].message.find("pkg_bridge") != std::string::npos);
    }
    CHECK(manager.loaded_count() == 0u);
}

} // namespace

int main()
{
    test_parse_valid_manifest();
    test_parse_defaults_and_unknown_fields();
    test_parse_errors();
    test_id_rules();
    test_entry_and_plugin_paths();
    test_packages_root_for_scripts();
    test_bridge_rejection_in_manifest();
    test_discovery();
    test_entry_symlink_escape();
    test_packages_root_link_rejected();
    test_manifest_bom_and_trailing_root_separator();
    test_package_caps_are_shared();
    test_optional_entry_and_package_kinds();
    test_two_tier_asset_caps();
    test_declared_plugin_escape_rejected();
    test_plugin_ordering();
    test_package_asset_paths();
    test_manager_flat_exclusion_and_package_load();
    test_manager_watch_keeps_exclusions();
    test_manager_skips_missing_declared_plugin();
    test_manager_dedupes_package_plugins_and_never_shadows();
    test_manager_rejects_nested_bridge();

    if (g_failures != 0) {
        std::fprintf(stderr, "%d mod package check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("mod package tests passed\n");
    return 0;
}
