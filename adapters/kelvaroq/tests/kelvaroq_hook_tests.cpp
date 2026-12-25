// Verifies the Kelvaroq / Coroq script-hook contract: export names,
// invalid-info rejection, one-shot idempotency across entry points,
// image-hint forwarding, log entry recording, and passing the hook folder
// to VISE Core.
#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

namespace {

struct KelvaroqTitleInfo {
    unsigned int struct_size;
    unsigned int version;
    void* image_base;
    unsigned long long image_size;
    const wchar_t* exe_path;
};

static_assert(sizeof(KelvaroqTitleInfo) == 32, "TitleInfo ABI must be 32 bytes");

using TitleMappedFn = std::int32_t(__cdecl*)(const KelvaroqTitleInfo*);

int fail(const char* message)
{
    std::fprintf(stderr, "FAIL: %s (error=%lu)\n", message, GetLastError());
    return 1;
}

bool copy_dll(const std::filesystem::path& from, const std::filesystem::path& to)
{
    std::error_code ec;
    std::filesystem::copy_file(from, to, std::filesystem::copy_options::overwrite_existing, ec);
    return !ec;
}

std::string read_text_file(const std::filesystem::path& path)
{
    std::ifstream in(path, std::ios::binary);
    if (!in)
        return {};
    std::ostringstream out;
    out << in.rdbuf();
    return out.str();
}

} // namespace

int wmain(int argc, wchar_t** argv)
{
    if (argc != 3 && argc != 4) {
        std::fprintf(stderr,
                     "usage: kelvaroq_hook_tests <hook.dll> <fake_core.dll> "
                     "[kelvaroq_on_title_mapped|coroq_on_title_mapped]\n");
        return 2;
    }

    std::string primary_name = "kelvaroq_on_title_mapped";
    std::string secondary_name = "coroq_on_title_mapped";
    std::wstring run_tag = L"kelvaroq";
    if (argc == 4) {
        const std::wstring arg = argv[3];
        if (arg == L"kelvaroq_on_title_mapped") {
            primary_name = "kelvaroq_on_title_mapped";
            secondary_name = "coroq_on_title_mapped";
            run_tag = L"kelvaroq";
        } else if (arg == L"coroq_on_title_mapped") {
            primary_name = "coroq_on_title_mapped";
            secondary_name = "kelvaroq_on_title_mapped";
            run_tag = L"coroq";
        } else {
            std::fwprintf(stderr, L"FAIL: unknown entry point '%ls'\n", arg.c_str());
            return 2;
        }
    }

    const std::filesystem::path source_hook = std::filesystem::absolute(argv[1]);
    const std::filesystem::path source_core = std::filesystem::absolute(argv[2]);
    const auto temp = source_core.parent_path() /
                      (L"run-" + run_tag + L"-" + std::to_wstring(GetCurrentProcessId()));
    std::error_code ec;
    std::filesystem::create_directories(temp, ec);
    if (ec)
        return fail("create isolated test run directory");

    const auto hook = temp / source_hook.filename();
    const auto core = temp / L"vise_core.dll";
    const auto mark = temp / L"fake_bootstrap_called.txt";
    const auto log_path = temp / L"vise-kelvaroq.log";
    std::filesystem::remove(mark, ec);
    std::filesystem::remove(log_path, ec);
    if (!copy_dll(source_hook, hook))
        return fail("copy hook into isolated run dir");
    if (!copy_dll(source_core, core))
        return fail("copy fake core into isolated run dir");

    HMODULE module = LoadLibraryW(hook.c_str());
    if (module == nullptr)
        return fail("LoadLibraryW(hook)");

    const auto kelvaroq_cb = reinterpret_cast<TitleMappedFn>(
        reinterpret_cast<void*>(GetProcAddress(module, "kelvaroq_on_title_mapped")));
    if (kelvaroq_cb == nullptr)
        return fail("missing kelvaroq_on_title_mapped export");

    const auto coroq_cb = reinterpret_cast<TitleMappedFn>(
        reinterpret_cast<void*>(GetProcAddress(module, "coroq_on_title_mapped")));
    if (coroq_cb == nullptr)
        return fail("missing coroq_on_title_mapped export");

    const TitleMappedFn primary =
        (primary_name == "coroq_on_title_mapped") ? coroq_cb : kelvaroq_cb;
    const TitleMappedFn secondary =
        (secondary_name == "coroq_on_title_mapped") ? coroq_cb : kelvaroq_cb;

    KelvaroqTitleInfo info{};
    info.struct_size = 32;
    info.version = 1;
    info.image_base = reinterpret_cast<void*>(static_cast<std::uintptr_t>(0x140000000ull));
    info.image_size = 0x1000;
    info.exe_path = L"C:\\game\\game_scarlett_master.exe";

    if (primary(nullptr) == 0)
        return fail("null info must be refused");

    info.struct_size = 4;
    if (primary(&info) == 0)
        return fail("short info (4 bytes) must be refused");

    info.struct_size = 31;
    if (primary(&info) == 0)
        return fail("short info (31 bytes) must be refused");

    info.struct_size = sizeof(info);
    info.version = 0;
    if (primary(&info) == 0 || std::filesystem::exists(mark))
        return fail("version 0 info must be refused before bootstrap");

    info.version = 2;
    if (primary(&info) == 0 || std::filesystem::exists(mark))
        return fail("unsupported info version must be refused before bootstrap");

    info.version = 1;
    if (primary(&info) != 0)
        return fail("valid title info must be accepted");

    std::ifstream in(mark, std::ios::binary);
    if (!in)
        return fail("fake core bootstrap was not called");
    std::wstring root;
    wchar_t buffer[1024]{};
    in.read(reinterpret_cast<char*>(buffer), sizeof(buffer) - sizeof(wchar_t));
    root.assign(buffer, static_cast<std::size_t>(in.gcount()) / sizeof(wchar_t));
    std::wstring expected = temp.wstring();
    if (!root.empty() && (root.back() == L'\\' || root.back() == L'/'))
        root.pop_back();
    while (!expected.empty() && (expected.back() == L'\\' || expected.back() == L'/'))
        expected.pop_back();
    if (_wcsicmp(root.c_str(), expected.c_str()) != 0) {
        std::fwprintf(stderr, L"FAIL: bootstrap root mismatch: got '%ls' expected '%ls'\n",
                      root.c_str(), expected.c_str());
        return 1;
    }

    const std::string log_text = read_text_file(log_path);
    if (log_text.find("entry=" + primary_name) == std::string::npos)
        return fail("vise-kelvaroq.log missing invoking entry point name");
    if (log_text.find("base=0x140000000") == std::string::npos)
        return fail("vise-kelvaroq.log missing mapped image base");
    if (log_text.find("vise_core bootstrap started") == std::string::npos)
        return fail("vise-kelvaroq.log missing bootstrap started line");

    // Callback must be one-shot: repeated calls (including larger forward-compat
    // struct_size or invoking the sibling export) must be harmless no-ops.
    in.close();
    if (!std::filesystem::remove(mark) || primary(&info) != 0 || std::filesystem::exists(mark))
        return fail("second primary callback must be a no-op");

    info.struct_size = 40;
    if (primary(&info) != 0 || std::filesystem::exists(mark))
        return fail("forward-compatible larger struct_size must be accepted on repeat");
    info.struct_size = sizeof(info);

    if (secondary(&info) != 0 || std::filesystem::exists(mark))
        return fail("cross-export callback after bootstrap must be a no-op");

    // Invalid calls must still be refused even after bootstrap completed.
    if (primary(nullptr) == 0 || secondary(nullptr) == 0)
        return fail("null info must stay refused after bootstrap");
    info.version = 2;
    if (primary(&info) == 0 || secondary(&info) == 0)
        return fail("bad version must stay refused after bootstrap");

    FreeLibrary(module);
    std::printf("%s hook adapter: ok\n", primary_name.c_str());
    return 0;
}
