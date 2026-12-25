#include "xml_preset_registry.hpp"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>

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

std::filesystem::path make_root(const char* name) {
    const std::filesystem::path root =
        std::filesystem::path("D:/Temp/vise-grok-m12-presets-fixtures") / name;
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
    std::filesystem::create_directories(root, ec);
    return root;
}

void write_file(const std::filesystem::path& path, std::string_view body) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(body.data(), static_cast<std::streamsize>(body.size()));
}

const vise_vfs::xml_presets::PresetManifest* find_preset(const vise_vfs::xml_presets::PresetRegistry& registry,
                                                         std::string_view id) {
    for (const auto& preset : registry.presets()) {
        if (preset.id == id) {
            return &preset;
        }
    }
    return nullptr;
}

void test_discovery_and_defaults() {
    const auto root = make_root("discovery");
    write_file(root / "patches" / "realistic-police" / "preset.json",
               R"({
                 "schema":"vise.xml_preset.v1",
                 "id":"realistic-police",
                 "title":"Realistic Police",
                 "description":"Fewer stars, slower backup.",
                 "group":"wanted-balance",
                 "patches":["wanted.vpatch.json"]
               })");
    write_file(root / "patches" / "realistic-police" / "wanted.vpatch.json", "{}");
    write_file(root / "patches" / "chaos-police" / "preset.json",
               R"({
                 "schema":"vise.xml_preset.v1",
                 "id":"chaos-police",
                 "title":"Chaos Police",
                 "description":"Max heat.",
                 "group":"wanted-balance",
                 "default_enabled":false,
                 "patches":["wanted.vpatch.json"]
               })");
    write_file(root / "patches" / "chaos-police" / "wanted.vpatch.json", "{}");

    vise_vfs::xml_presets::PresetRegistry registry;
    check(registry.scan(root), "scan discovery root");
    check(registry.presets().size() == 2u, "two presets discovered");
    const auto* realistic = find_preset(registry, "realistic-police");
    const auto* chaos = find_preset(registry, "chaos-police");
    check(realistic != nullptr && realistic->default_enabled && realistic->enabled, "omitted default_enabled is true");
    check(realistic != nullptr && realistic->title == "Realistic Police", "title loaded");
    check(chaos != nullptr && !chaos->default_enabled && !chaos->enabled, "default_enabled false stays off");
    check(registry.is_patch_file_enabled("patches/realistic-police/wanted.vpatch.json"), "default preset patch on");
    check(!registry.is_patch_file_enabled("patches\\chaos-police\\wanted.vpatch.json"), "disabled preset patch off");
}

void test_toggle_save_reload() {
    const auto root = make_root("roundtrip");
    write_file(root / "patches" / "quiet" / "preset.json",
               R"({
                 "schema":"vise.xml_preset.v1",
                 "id":"quiet-witnesses",
                 "title":"Quiet Witnesses",
                 "description":"Ignore ambient reports.",
                 "patches":["wanted.vpatch.json"]
               })");
    write_file(root / "patches" / "quiet" / "wanted.vpatch.json", "{}");

    vise_vfs::xml_presets::PresetRegistry registry;
    check(registry.scan(root), "scan roundtrip root");
    check(registry.toggle_preset("quiet-witnesses", false), "toggle off");
    check(!registry.is_patch_file_enabled("patches/quiet/wanted.vpatch.json"), "toggled patch disabled");
    check(registry.save_state(root), "atomic save");
    check(!std::filesystem::exists(root / ".vise_presets.json.tmp"), "tmp file removed after replace");
    check(std::filesystem::is_regular_file(root / ".vise_presets.json"), "state file exists");

    std::ifstream in(root / ".vise_presets.json", std::ios::binary);
    std::string saved((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    check(saved.find("\"schema\":\"vise.xml_preset_state.v1\"") != std::string::npos, "state schema written");
    check(saved.find("\"quiet-witnesses\":false") != std::string::npos, "override written");

    vise_vfs::xml_presets::PresetRegistry reloaded;
    check(reloaded.scan(root), "reload scan");
    const auto* preset = find_preset(reloaded, "quiet-witnesses");
    check(preset != nullptr && preset->default_enabled && !preset->enabled, "reload keeps override and default");
    check(!reloaded.is_patch_file_enabled("patches/quiet/wanted.vpatch.json"), "reloaded patch stays off");
    check(reloaded.toggle_preset("missing", true) == false, "unknown id rejected");
}

void test_radio_group() {
    const auto root = make_root("radio");
    write_file(root / "patches" / "realistic-police" / "preset.json",
               R"({
                 "schema":"vise.xml_preset.v1",
                 "id":"realistic-police",
                 "title":"Realistic Police",
                 "group":"wanted-balance",
                 "default_enabled":true,
                 "patches":["wanted.vpatch.json"]
               })");
    write_file(root / "patches" / "chaos-police" / "preset.json",
               R"({
                 "schema":"vise.xml_preset.v1",
                 "id":"chaos-police",
                 "title":"Chaos Police",
                 "group":"wanted-balance",
                 "default_enabled":true,
                 "patches":["wanted.vpatch.json"]
               })");
    write_file(root / "patches" / "realistic-police" / "wanted.vpatch.json", "{}");
    write_file(root / "patches" / "chaos-police" / "wanted.vpatch.json", "{}");

    vise_vfs::xml_presets::PresetRegistry registry;
    check(registry.scan(root), "scan radio root");
    const auto* realistic = find_preset(registry, "realistic-police");
    const auto* chaos = find_preset(registry, "chaos-police");
    check(realistic != nullptr && chaos != nullptr, "both radio presets exist");
    check(realistic != nullptr && chaos != nullptr && realistic->enabled != chaos->enabled, "defaults collapse to one");
    check(registry.toggle_preset("chaos-police", true), "enable chaos");
    realistic = find_preset(registry, "realistic-police");
    chaos = find_preset(registry, "chaos-police");
    check(chaos != nullptr && chaos->enabled, "chaos enabled");
    check(realistic != nullptr && !realistic->enabled, "realistic disabled by radio group");
    check(registry.is_patch_file_enabled("patches/chaos-police/wanted.vpatch.json"), "chaos patch on");
    check(!registry.is_patch_file_enabled("patches/realistic-police/wanted.vpatch.json"), "realistic patch off");
    check(registry.save_state(root), "save radio state");

    vise_vfs::xml_presets::PresetRegistry reloaded;
    check(reloaded.scan(root), "reload radio");
    realistic = find_preset(reloaded, "realistic-police");
    chaos = find_preset(reloaded, "chaos-police");
    check(chaos != nullptr && chaos->enabled && realistic != nullptr && !realistic->enabled, "radio exclusion survives reload");
}

void test_standalone_patch() {
    const auto root = make_root("standalone");
    write_file(root / "patches" / "quiet" / "preset.json",
               R"({
                 "schema":"vise.xml_preset.v1",
                 "id":"quiet-witnesses",
                 "title":"Quiet Witnesses",
                 "default_enabled":false,
                 "patches":["wanted.vpatch.json"]
               })");
    write_file(root / "patches" / "quiet" / "wanted.vpatch.json", "{}");
    write_file(root / "patches" / "quiet" / "extra.vpatch.json", "{}");
    write_file(root / "patches" / "loose-mod" / "handling.vpatch.json", "{}");

    vise_vfs::xml_presets::PresetRegistry registry;
    check(registry.scan(root), "scan standalone root");
    check(!registry.is_patch_file_enabled("patches/quiet/wanted.vpatch.json"), "listed patch follows preset");
    check(registry.is_patch_file_enabled("patches/quiet/extra.vpatch.json"), "unlisted sibling stays on");
    check(registry.is_patch_file_enabled("patches/loose-mod/handling.vpatch.json"), "standalone vpatch stays on");
}

void test_rejections() {
    const auto root = make_root("reject");
    write_file(root / "patches" / "bad-json" / "preset.json", "{");
    write_file(root / "patches" / "bad-schema" / "preset.json",
               R"({"schema":"vise.xml_patch.v1","id":"nope","title":"Nope","patches":["a.vpatch.json"]})");
    write_file(root / "patches" / "traversal" / "preset.json",
               R"({"schema":"vise.xml_preset.v1","id":"escape","title":"Escape","patches":["../evil.vpatch.json"]})");
    write_file(root / "patches" / "nested" / "preset.json",
               R"({"schema":"vise.xml_preset.v1","id":"nested","title":"Nested","patches":["sub/a.vpatch.json"]})");
    write_file(root / "patches" / "control" / "preset.json",
               "{\"schema\":\"vise.xml_preset.v1\",\"id\":\"control\",\"title\":\"Bad\\u0001\",\"patches\":[\"a.vpatch.json\"]}");
    std::string huge = "{\"schema\":\"vise.xml_preset.v1\",\"id\":\"huge-one\",\"title\":\"Huge\",\"description\":\"";
    huge.append(70u * 1024u, 'a');
    huge += "\",\"patches\":[\"a.vpatch.json\"]}";
    write_file(root / "patches" / "huge" / "preset.json", huge);
    write_file(root / "patches" / "ok" / "preset.json",
               R"({"schema":"vise.xml_preset.v1","id":"ok-preset","title":"Ok","patches":["a.vpatch.json"]})");
    write_file(root / ".vise_presets.json", "{");

    vise_vfs::xml_presets::PresetRegistry registry;
    check(registry.scan(root), "scan still succeeds when manifests are bad");
    check(registry.presets().size() == 1u, "only the valid preset remains");
    check(find_preset(registry, "ok-preset") != nullptr, "valid preset kept");
    check(find_preset(registry, "escape") == nullptr, "traversal manifest rejected");
    check(find_preset(registry, "nested") == nullptr, "nested patch filename rejected");
    check(find_preset(registry, "nope") == nullptr, "wrong schema rejected");
    check(find_preset(registry, "huge-one") == nullptr, "oversize manifest rejected");
    check(find_preset(registry, "ok-preset") != nullptr && find_preset(registry, "ok-preset")->enabled,
          "malformed state does not flip defaults");
    check(!registry.is_patch_file_enabled("patches/ok/../../outside.vpatch.json"), "dotdot query rejected");

    const auto link_root = make_root("symlink");
    write_file(link_root / "real.json",
               R"({"schema":"vise.xml_preset.v1","id":"linked","title":"Linked","patches":["a.vpatch.json"]})");
    std::filesystem::create_directories(link_root / "patches" / "linked");
    std::error_code ec;
    std::filesystem::create_symlink(link_root / "real.json", link_root / "patches" / "linked" / "preset.json", ec);
    if (!ec) {
        vise_vfs::xml_presets::PresetRegistry linked;
        check(linked.scan(link_root), "scan symlink root");
        check(find_preset(linked, "linked") == nullptr, "symlink preset rejected");
    } else {
        check(true, "symlink creation unavailable");
    }
}

void test_package_extra_roots_and_on_demand_state() {
    const auto base = std::filesystem::temp_directory_path() / "vise_vfs_preset_pkg_roots_test";
    std::error_code ec;
    std::filesystem::remove_all(base, ec);

    // mods_root intentionally does NOT exist yet!
    const auto mods_root = base / "mods";
    const auto pkg_a_patches = base / "packages" / "pkg_a" / "patches";
    const auto pkg_b_patches = base / "packages" / "pkg_b" / "patches";

    // Layout A: preset.json directly inside packages/pkg_a/patches/
    write_file(pkg_a_patches / "preset.json", R"({
        "schema":"vise.xml_preset.v1",
        "id":"pkg-a-direct",
        "title":"Pkg A Direct",
        "group":"handling-tier",
        "patches":["drive.vpatch.json"]
    })");
    write_file(pkg_a_patches / "drive.vpatch.json", "{}");

    // Layout B: preset.json in subdirectory inside packages/pkg_b/patches/sport/
    write_file(pkg_b_patches / "sport" / "preset.json", R"({
        "schema":"vise.xml_preset.v1",
        "id":"pkg-b-sport",
        "title":"Pkg B Sport",
        "group":"handling-tier",
        "default_enabled":false,
        "patches":["sport.vpatch.json"]
    })");
    write_file(pkg_b_patches / "sport" / "sport.vpatch.json", "{}");

    // Dot directory inside package patches must be ignored.
    write_file(pkg_b_patches / ".disabled" / "preset.json", R"({
        "schema":"vise.xml_preset.v1",
        "id":"pkg-b-hidden",
        "title":"Hidden",
        "patches":["h.vpatch.json"]
    })");

    const std::vector<vise_vfs::xml_presets::PresetRoot> extras{
        {"@pkg/pkg_a/patches", pkg_a_patches},
        {"@pkg/pkg_b/patches", pkg_b_patches},
    };

    vise_vfs::xml_presets::PresetRegistry registry;
    check(registry.scan(mods_root, extras), "scan succeeds with package extra_roots when mods_root is absent");
    check(registry.presets().size() == 2u, "two package presets discovered (.disabled skipped)");
    check(find_preset(registry, "pkg-b-hidden") == nullptr, ".disabled preset ignored");
    check(registry.is_patch_file_enabled("@pkg/pkg_a/patches/drive.vpatch.json"), "direct pkg preset enabled");
    check(!registry.is_patch_file_enabled("@pkg/pkg_b/patches/sport/sport.vpatch.json"), "nested pkg preset off by default");
    check(registry.is_patch_file_enabled("@pkg/pkg_a/patches/unlisted.vpatch.json"), "unlisted pkg patch stays enabled");

    // Toggle radio group to pkg-b-sport and save_state: creates mods_root on demand, never writes into packages/.
    check(registry.toggle_preset("pkg-b-sport", true), "toggle pkg-b-sport on");
    check(registry.is_patch_file_enabled("@pkg/pkg_b/patches/sport/sport.vpatch.json"), "pkg-b-sport now enabled");
    check(!registry.is_patch_file_enabled("@pkg/pkg_a/patches/drive.vpatch.json"), "radio group disabled pkg-a-direct");
    check(registry.save_state(mods_root), "save_state creates mods_root on demand");
    check(std::filesystem::is_regular_file(mods_root / ".vise_presets.json"), "state written under mods_root");
    check(!std::filesystem::exists(pkg_a_patches / ".vise_presets.json"), "no state written in pkg_a");
    check(!std::filesystem::exists(pkg_b_patches / ".vise_presets.json"), "no state written in pkg_b");

    // Reload from disk preserves radio selection across package roots.
    vise_vfs::xml_presets::PresetRegistry reloaded;
    check(reloaded.scan(mods_root, extras), "reload with persisted mods/.vise_presets.json");
    const auto* a = find_preset(reloaded, "pkg-a-direct");
    const auto* b = find_preset(reloaded, "pkg-b-sport");
    check(a != nullptr && !a->enabled && b != nullptr && b->enabled,
          "reloaded package presets honor persisted radio state");

    std::filesystem::remove_all(base, ec);
}

} // namespace

int main() {
    test_discovery_and_defaults();
    test_toggle_save_reload();
    test_radio_group();
    test_standalone_patch();
    test_rejections();
    test_package_extra_roots_and_on_demand_state();
    std::printf("xml_preset_tests: %d passed, %d failed\n", g_passes, g_failures);
    return g_failures == 0 ? 0 : 1;
}
