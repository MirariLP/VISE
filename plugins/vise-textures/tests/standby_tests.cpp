#include "runtime.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>

#include <atomic>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace {
std::atomic<int> factory_calls{0};
HRESULT factory(const GUID*, void**)
{
    ++factory_calls;
    return E_FAIL;
}
}

int main(int argc, char** argv)
{
    namespace fs = std::filesystem;
    if (argc != 2)
        return 1;
    const fs::path root = fs::path(argv[1]) / std::to_string(GetCurrentProcessId());
    const fs::path runner = root / "runner";
    const fs::path textures = runner / "mods" / "textures";
    fs::create_directories(textures);
    fs::create_directories(root / "game" / "data" / "ttdb");

    // Only the import page is committed. A stray game-image scan faults, while
    // a stray DS worker can be observed through the factory and import slot.
    constexpr std::size_t image_size = 0x0B06D000u;
    constexpr std::size_t import_rva = 0x6793FB8u;
    auto* image = static_cast<unsigned char*>(VirtualAlloc(nullptr, image_size, MEM_RESERVE, PAGE_NOACCESS));
    if (!image || !VirtualAlloc(image + (import_rva & ~std::size_t{4095}), 4096u, MEM_COMMIT, PAGE_READWRITE))
        return 1;
    auto** slot = reinterpret_cast<void**>(image + import_rva);
    *slot = reinterpret_cast<void*>(&factory);
    const vise_textures::TargetImage target{true, reinterpret_cast<std::uintptr_t>(image),
                                          image_size, 0x6AF783D4u, "1.0.2.1"};
    int failures = 0;
    wchar_t copied[128]{};
    for (const auto* path : {LR"(D:/pack/data\ttdb/props.ttpf)", LR"(D:\pack\data\ttdb\props.ttpf)"}) {
        if (!vise_textures::copy_pool_path(copied, 128, path) ||
            std::wstring(copied) != LR"(D:\pack\data\ttdb\props.ttpf)")
            ++failures;
    }
    for (const auto* name : {L"VISE_GAME_DIR", L"LARP_GAME_DIR", L"VICTORY_GAME_EXE"})
        SetEnvironmentVariableW(name, nullptr);
    SetEnvironmentVariableW(L"APPDATA", root.c_str());
    SetEnvironmentVariableW(L"LOCALAPPDATA", (root / "Local").c_str());
    for (int scenario = 0; scenario < 11; ++scenario) {
        if (scenario == 1) {
            std::ofstream invalid(textures / "broken.dgtex", std::ios::binary);
            invalid << "invalid texture";
        } else if (scenario == 2) {
            fs::remove(textures / "broken.dgtex");
            fs::remove(textures);
        }
        fs::path active_runner = runner;
        if (scenario >= 3) {
            active_runner = root / "Local" / "VODKA";
            if (scenario == 4) active_runner = root / "renamed";
            if (scenario == 5) active_runner = root / "Hustler" / "bin";
            if (scenario == 6) active_runner = root / "VictoryBogdy" / "versions" / "v3";
            if (scenario == 7) active_runner = root / "LMB" / "bin";
            fs::create_directories(active_runner / "mods" / "textures");
            std::ofstream(active_runner / "mods" / "textures" / "broken.dgtex") << "invalid";
            const auto roaming = root / "app.skuza.vodka" / "launcher-config.json";
            const auto local = root / "Local" / "VODKA" / "launcher-config.json";
            fs::create_directories(roaming.parent_path());
            fs::remove(roaming);
            fs::remove(local);
            if (scenario == 3)
                std::ofstream(roaming) << R"({"game_dir":")" << (root / "game").generic_string() << R"("})";
            if (scenario == 4 || scenario == 8)
                std::ofstream(local) << R"({"gamePath":")" << (root / (scenario == 4 ? "game" : "missing-title")).generic_string() << R"("})";
            if (scenario == 5)
                std::ofstream(active_runner.parent_path() / "game-dir.txt") << '"' << (root / "game").generic_string() << '"';
            if (scenario == 6)
                SetEnvironmentVariableW(L"VICTORY_GAME_EXE", (root / "game" / "game_scarlett_master.exe").c_str());
            if (scenario == 7) {
                SetEnvironmentVariableW(L"VICTORY_GAME_EXE", nullptr);
                fs::create_directories(active_runner.parent_path() / "GTA6" / "data" / "ttdb");
            }
        }
        if (scenario == 9)
            SetEnvironmentVariableW(L"VISE_GAME_DIR", (root / "game").c_str());
        if (scenario == 10) {
            SetEnvironmentVariableW(L"VISE_GAME_DIR", nullptr);
            const auto darner = root / "Local" / "Darner";
            fs::create_directories(darner);
            std::ofstream(darner / "game-dir.txt") << (root / "game").generic_string();
        }
        vise_textures::start(active_runner, target);
        vise_textures::tick();
        Sleep(30);
        vise_textures::stop();
        vise_textures::stop();
        std::vector<std::string> logs;
        vise_textures::drain_logs(logs);
        const bool expect_game = scenario == 1 || (scenario >= 3 && scenario != 8);
        bool standby = false;
        bool game_data = false;
        for (const auto& line : logs) {
            if (scenario == 8)
                standby = standby || (line.find("missing-title") != std::string::npos &&
                                      line.find("standby") != std::string::npos);
            else
                standby = standby || line.find(expect_game ? "no texture files" : "standby: no .dgtex") != std::string::npos;
            game_data = game_data || line.find("game folder:") != std::string::npos;
        }
        if (!standby || game_data != expect_game || factory_calls != 0 ||
            *slot != reinterpret_cast<void*>(&factory))
            ++failures;
    }
    // An early start after a stop() is a VISE restart in the running game: it does nothing.
    vise_textures::start(runner, target, true);
    std::vector<std::string> restart_logs;
    vise_textures::drain_logs(restart_logs);
    if (!restart_logs.empty() || *slot != reinterpret_cast<void*>(&factory))
        ++failures;

    // Native-mode builds (HUSTLER2: Darner Native, LarpSandwich_Native, CoinTosser, Fidelity-Hustler)
    // grow SizeOfImage past stock 0x0B06D000 while keeping 1.0.2.1 RVAs and TimeDateStamp.
    // Also verify mods/textures/.disabled/*.dgtex is skipped.
    {
        const fs::path native_runner = root / "CoinTosser" / "bin";
        fs::create_directories(native_runner / "mods" / "textures" / ".disabled");
        std::ofstream(native_runner / "mods" / "textures" / ".disabled" / "off.dgtex") << "invalid";
        std::ofstream(native_runner.parent_path() / "game-dir.txt") << (root / "game").generic_string();
        const vise_textures::TargetImage native_target{
            true, reinterpret_cast<std::uintptr_t>(image),
            image_size + 0x374000u, 0x6AF783D4u, "1.0.2.1"};

        // Only a disabled texture exists -> standby without touching game folder.
        vise_textures::start(native_runner, native_target);
        vise_textures::stop();
        std::vector<std::string> disabled_logs;
        vise_textures::drain_logs(disabled_logs);
        bool saw_no_dgtex = false;
        for (const auto& line : disabled_logs) {
            if (line.find("standby: no .dgtex") != std::string::npos)
                saw_no_dgtex = true;
        }
        if (!saw_no_dgtex) {
            std::fprintf(stderr, "native disabled check failed (%zu logs):\n", disabled_logs.size());
            for (const auto& l : disabled_logs) std::fprintf(stderr, "  %s\n", l.c_str());
            ++failures;
        }

        // Active texture with native-mode extended SizeOfImage must NOT be rejected by image_size.
        std::ofstream(native_runner / "mods" / "textures" / "active.dgtex") << "invalid";
        vise_textures::start(native_runner, native_target);
        vise_textures::stop();
        std::vector<std::string> native_logs;
        vise_textures::drain_logs(native_logs);
        bool saw_game_folder = false;
        bool saw_build_reject = false;
        for (const auto& line : native_logs) {
            if (line.find("game folder:") != std::string::npos)
                saw_game_folder = true;
            if (line.find("only known for GTA VI 1.0.2.1") != std::string::npos)
                saw_build_reject = true;
        }
        if (!saw_game_folder || saw_build_reject) {
            std::fprintf(stderr, "native extended check failed (game=%d reject=%d, %zu logs):\n",
                         saw_game_folder, saw_build_reject, native_logs.size());
            for (const auto& l : native_logs) std::fprintf(stderr, "  %s\n", l.c_str());
            ++failures;
        }
    }

    // One-folder package texture discovery: active packages/<id>/textures/**/*.dgtex
    // works even with no mods/textures/ folder, while packages/.disabled/, dot dirs,
    // and symlinked files/dirs stay in standby.
    {
        const fs::path pkg_runner = root / "PkgRunner" / "bin";
        fs::create_directories(pkg_runner / "packages" / ".disabled" / "off_pkg" / "textures");
        std::ofstream(pkg_runner.parent_path() / "game-dir.txt") << (root / "game").generic_string();
        std::ofstream(pkg_runner / "packages" / ".disabled" / "off_pkg" / "vise.mod.json")
            << R"({"schema":"vise.mod.v1","id":"off_pkg"})";
        std::ofstream(pkg_runner / "packages" / ".disabled" / "off_pkg" / "textures" / "off.dgtex")
            << "invalid";

        // Disabled package only -> standby without touching game folder.
        vise_textures::start(pkg_runner, target);
        vise_textures::stop();
        std::vector<std::string> logs;
        vise_textures::drain_logs(logs);
        bool saw_standby = false;
        bool saw_game = false;
        for (const auto& l : logs) {
            if (l.find("standby: no .dgtex") != std::string::npos) saw_standby = true;
            if (l.find("game folder:") != std::string::npos) saw_game = true;
        }
        if (!saw_standby || saw_game || factory_calls != 0) {
            std::fprintf(stderr, "disabled package texture standby check failed\n");
            ++failures;
        }

        // Active package with only .disabled/ and .hidden/ subfolders under textures/ -> still standby.
        const fs::path pkg_active = pkg_runner / "packages" / "skin_pack";
        fs::create_directories(pkg_active / "textures" / ".disabled");
        fs::create_directories(pkg_active / "textures" / ".hidden");
        std::ofstream(pkg_active / "vise.mod.json") << R"({"schema":"vise.mod.v1","id":"skin_pack"})";
        std::ofstream(pkg_active / "textures" / ".disabled" / "off.dgtex") << "invalid";
        std::ofstream(pkg_active / "textures" / ".hidden" / "dot.dgtex") << "invalid";

        // Attempt symlinked .dgtex escaping outside the package (if host permits symlinks).
        const fs::path outside_tex = root / "outside_escape.dgtex";
        std::ofstream(outside_tex) << "invalid";
        std::error_code sym_ec;
        fs::create_symlink(outside_tex, pkg_active / "textures" / "linked.dgtex", sym_ec);

        logs.clear();
        vise_textures::start(pkg_runner, target);
        vise_textures::stop();
        vise_textures::drain_logs(logs);
        saw_standby = false;
        saw_game = false;
        for (const auto& l : logs) {
            if (l.find("standby: no .dgtex") != std::string::npos) saw_standby = true;
            if (l.find("game folder:") != std::string::npos) saw_game = true;
        }
        if (!saw_standby || saw_game || factory_calls != 0) {
            std::fprintf(stderr, "dot-dir/symlink package texture standby check failed\n");
            ++failures;
        }

        // Real regular .dgtex inside active package (still no mods/textures/ dir) -> leaves standby
        // and tags display_name as "skin_pack/jacket.dgtex".
        fs::create_directories(pkg_active / "textures" / "nested");
        std::ofstream(pkg_active / "textures" / "nested" / "jacket.dgtex") << "invalid";
        logs.clear();
        vise_textures::start(pkg_runner, target);
        vise_textures::stop();
        vise_textures::drain_logs(logs);
        saw_game = false;
        bool saw_pkg_label = false;
        bool saw_pkg_count = false;
        for (const auto& l : logs) {
            if (l.find("game folder:") != std::string::npos) saw_game = true;
            if (l.find("skin_pack/jacket.dgtex") != std::string::npos) saw_pkg_label = true;
            if (l.find("1 package .dgtex") != std::string::npos) saw_pkg_count = true;
        }
        if (!saw_game || !saw_pkg_label || !saw_pkg_count || factory_calls != 0) {
            std::fprintf(stderr, "active package texture check failed (game=%d label=%d count=%d):\n",
                         saw_game, saw_pkg_label, saw_pkg_count);
            for (const auto& l : logs) std::fprintf(stderr, "  %s\n", l.c_str());
            ++failures;
        }
    }

    VirtualFree(image, 0, MEM_RELEASE);
    fs::remove_all(root);
    if (failures != 0)
        std::fprintf(stderr, "texture standby: %d failures\n", failures);
    return failures == 0 ? 0 : 1;
}
