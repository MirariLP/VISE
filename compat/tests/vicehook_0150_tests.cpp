// ViceHook 0.15.0 on the compat bridge: custom fonts, GIF info, and frame playback.

#include <vicehook/main.h>
#include <vise/compat/vicehook_host.hpp>
#include <vise/compat/vicehook_v015.h>
#include <vise/offline_core.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

namespace {

#define CHECK(expr)                                                                                 \
    do {                                                                                            \
        if (!(expr)) {                                                                              \
            std::fprintf(stderr, "vicehook_0150 %s:%d: %s\n", __FILE__, __LINE__, #expr);           \
            return 1;                                                                               \
        }                                                                                           \
    } while (false)

constexpr uint32_t kW = 64u;
constexpr uint32_t kH = 32u;

struct RemoveFile {
    std::filesystem::path path;
    ~RemoveFile()
    {
        if (path.empty())
            return;
        std::error_code ec;
        std::filesystem::remove(path, ec);
    }
};

struct Layer {
    std::mutex mutex;
    std::condition_variable changed;
    std::vector<uint8_t> rgba;
    uint32_t w = 0u;
    uint32_t h = 0u;
    unsigned pictures = 0;
    bool refuse = false;
};

struct Fixture {
    vise::offline::Core core{nullptr, nullptr, true};
    vise::compat::ViceHookHostAttachment attachment{core};
    Layer layer;

    int hud()
    {
        vise_draw_api_v1 draw{};
        draw.size = sizeof(draw);
        draw.ctx = this;
        draw.viewport_width = static_cast<float>(kW);
        draw.viewport_height = static_cast<float>(kH);
        return core.dispatch_hud(&draw) == VISE_OK ? 0 : 1;
    }

    bool frame(const std::function<void()>& draw_calls)
    {
        unsigned before = 0;
        {
            std::lock_guard lock(layer.mutex);
            before = layer.pictures;
        }
        draw_calls();
        if (core.dispatch(0.016) != VISE_OK)
            return false;
        std::unique_lock lock(layer.mutex);
        return layer.changed.wait_for(lock, std::chrono::seconds(5), [&] { return layer.pictures > before; });
    }
};

bool close_to(std::array<uint8_t, 4> px, int r, int g, int b, int a, int tolerance = 8)
{
    const int want[4] = {r, g, b, a};
    for (int i = 0; i < 4; ++i) {
        const int d = static_cast<int>(px[static_cast<std::size_t>(i)]) - want[i];
        if (d < -tolerance || d > tolerance)
            return false;
    }
    return true;
}

// 1x1 GIF89a. Global colors are red then green. Netscape loop 0 (forever).
// Frame 0 delay is 1 cs, clamped to 100 ms. Frame 1 delay is 5 cs = 50 ms.
// Total duration is 150 ms. LZW 44 01 is pixel 0; 4C 01 is pixel 1.
constexpr uint8_t kGif[] = {
    'G', 'I', 'F', '8', '9', 'a', 1, 0, 1, 0, 0xF0, 0, 0, 255, 0, 0, 0, 255, 0,
    0x21, 0xFF, 0x0B, 'N', 'E', 'T', 'S', 'C', 'A', 'P', 'E', '2', '.', '0', 3, 1, 0, 0, 0,
    0x21, 0xF9, 4, 0x04, 1, 0, 0, 0, 0x2C, 0, 0, 0, 0, 1, 0, 1, 0, 0, 2, 2, 0x44, 0x01, 0,
    0x21, 0xF9, 4, 0x04, 5, 0, 0, 0, 0x2C, 0, 0, 0, 0, 1, 0, 1, 0, 0, 2, 2, 0x4C, 0x01, 0, 0x3B};

bool write_bytes(const std::filesystem::path& path, const uint8_t* data, std::size_t n)
{
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(n));
    return static_cast<bool>(out);
}

bool write_bmp_2x3(const std::filesystem::path& path)
{
    std::array<uint8_t, 78> bmp{};
    auto put32 = [&](std::size_t at, uint32_t v) {
        for (int i = 0; i < 4; ++i)
            bmp[at + static_cast<std::size_t>(i)] = static_cast<uint8_t>(v >> (8 * i));
    };
    bmp[0] = 'B';
    bmp[1] = 'M';
    put32(2, 78u);
    put32(10, 54u);
    put32(14, 40u);
    put32(18, 2u);
    put32(22, 3u);
    bmp[26] = 1;
    bmp[28] = 24;
    put32(34, 24u);
    for (int row = 0; row < 3; ++row) {
        const std::size_t at = 54u + static_cast<std::size_t>(row) * 8u;
        bmp[at + 2] = 255;
        bmp[at + 5] = 255;
    }
    return write_bytes(path, bmp.data(), bmp.size());
}

bool note_font(std::vector<int>& ids, int id)
{
    if (id < 64)
        return false;
    if (std::find(ids.begin(), ids.end(), id) != ids.end())
        return true;
    ids.push_back(id);
    return true;
}

} // namespace

int test_vicehook_0150()
{
    const HMODULE dll = GetModuleHandleW(L"ViceHook.dll");
    wchar_t file[MAX_PATH]{};
    CHECK(dll && GetModuleFileNameW(dll, file, MAX_PATH) > 0);
    const std::filesystem::path dll_dir = std::filesystem::path(file).parent_path();

    CHECK(getHookVersion() == 0x002200u);
    CHECK(getHookFeature("createFont") == 1);
    CHECK(getHookFeature("getTextWidthFont") == 1);
    CHECK(getHookFeature("getImageInfo") == 1);
    CHECK(getHookFeature("drawImageFrame") == 1);
    CHECK(getHookFeature("audioPlay") == 1);
    CHECK(getHookFeature("textLabelSet") == 1);
    static_assert(VH_BLOCK_MOUSE == 4u);
    static_assert(VH_BLOCK_MOUSE_POINTER == 8u);

    const auto bad_path = dll_dir / L"vh_0150_bad.ttf";
    const auto gif_path = dll_dir / L"vh_0150_anim.gif";
    const auto bmp_path = dll_dir / L"vh_0150_still.bmp";
    RemoveFile bad_guard{bad_path};
    RemoveFile gif_guard{gif_path};
    RemoveFile bmp_guard{bmp_path};
    const char bad_bytes[] = "not a font";
    CHECK(write_bytes(bad_path, reinterpret_cast<const uint8_t*>(bad_bytes), sizeof(bad_bytes) - 1));
    CHECK(write_bytes(gif_path, kGif, sizeof(kGif)));
    CHECK(write_bmp_2x3(bmp_path));

    CHECK(createFont(nullptr, 400, FALSE) == -1);
    CHECK(createFont("", 400, FALSE) == -1);
    CHECK(createFont("C:\\no\\such\\vh_0150.ttf", 400, FALSE) == -1);
    CHECK(createFont("NopeNoFontFamilyZZZ", 400, FALSE) == -1);
    CHECK(createFont("Segoe UI", 1000, FALSE) == -1);
    CHECK(createFont("Segoe UI", -1, FALSE) == -1);
    CHECK(createFont("vh_0150_bad.ttf", 400, FALSE) == -1);

    std::vector<int> ids;
    const int regular = createFont("Segoe UI", 400, FALSE);
    CHECK(note_font(ids, regular));
    CHECK(createFont("Segoe UI", 0, FALSE) == regular);
    CHECK(createFont("segoe ui", 400, FALSE) == regular);
    const int italic = createFont("Segoe UI", 400, TRUE);
    CHECK(note_font(ids, italic));
    CHECK(italic != regular);

    const char* file_font = nullptr;
    for (const char* candidate : {"C:\\Windows\\Fonts\\arial.ttf", "C:\\Windows\\Fonts\\segoeui.ttf"}) {
        std::error_code ec;
        if (std::filesystem::is_regular_file(candidate, ec) && !ec) {
            file_font = candidate;
            break;
        }
    }
    CHECK(file_font != nullptr);
    const int file_id = createFont(file_font, 400, FALSE);
    CHECK(note_font(ids, file_id));
    CHECK(file_id != regular);
    CHECK(createFont(file_font, 400, FALSE) == file_id);

    {
        vise::offline::Core core{nullptr, nullptr, true};
        vise::compat::ViceHookHostAttachment attachment(core);
        vise_vh_compat_services_v1 services{};
        services.size = sizeof(services);
        CHECK(attachment.attach_from_path(file, &services));

        // Before any tick: bit 8 folds into the mouse block and is not stored.
        blockGameInput(VH_BLOCK_MOUSE_POINTER);
        vise_vh_compat_stats_v1 stats{};
        stats.size = sizeof(stats);
        CHECK(attachment.query_stats(stats));
        CHECK((stats.input_block_flags & VH_BLOCK_MOUSE) != 0u);
        CHECK((stats.input_block_flags & VH_BLOCK_MOUSE_POINTER) == 0u);

        vise_draw_api_v1 draw{};
        draw.size = sizeof(draw);
        draw.viewport_width = 1920.0f;
        draw.viewport_height = 1080.0f;
        CHECK(core.dispatch_hud(&draw) == VISE_OK);

        const float builtin = getTextWidth("Hello", 0.03f);
        CHECK(builtin > 0.0f);
        CHECK(getTextWidthFont("Hello", 0.03f, 0) == builtin);
        CHECK(getTextWidthFont("Hello", 0.03f, 1) > 0.0f);
        CHECK(getTextWidthFont("Hello", 0.03f, regular) > 0.0f);
        CHECK(getTextWidthFont("Hello", 0.03f, file_id) > 0.0f);
        CHECK(getTextWidthFont("Hello", 0.03f, 99999) == builtin);
    }

    for (int weight = 1; weight <= 999 && ids.size() < 64u; ++weight) {
        const int id = createFont("Segoe UI", weight, FALSE);
        CHECK(note_font(ids, id));
    }
    CHECK(ids.size() == 64u);
    CHECK(createFont("Segoe UI", 2, TRUE) == -1);
    CHECK(createFont("Segoe UI", 400, FALSE) == regular);

    const int gif = createTexture("vh_0150_anim.gif");
    const int still = createTexture("vh_0150_still.bmp");
    const int bad_tex = createTexture("vh_0150_bad.ttf");
    CHECK(gif > 0 && still > 0 && bad_tex > 0);
    uint32_t pixels[6]{};
    for (uint32_t& pixel : pixels)
        pixel = 0xFFFF0000u;
    const int memory = createTextureFromPixels(pixels, 2, 3);
    CHECK(memory > 0);

    int w = 0;
    int h = 0;
    int frames = 0;
    int duration = 0;
    CHECK(getImageInfo(gif, &w, &h, &frames, &duration) == TRUE);
    CHECK(w == 1 && h == 1 && frames == 2 && duration == 150);
    CHECK(getImageInfo(gif, nullptr, nullptr, nullptr, nullptr) == TRUE);
    CHECK(getImageInfo(still, &w, &h, &frames, &duration) == TRUE);
    CHECK(w == 2 && h == 3 && frames == 1 && duration == 0);
    CHECK(getImageInfo(memory, &w, &h, &frames, &duration) == TRUE);
    CHECK(w == 2 && h == 3 && frames == 1 && duration == 0);
    CHECK(getImageInfo(bad_tex, &w, &h, &frames, &duration) == FALSE);
    CHECK(getImageInfo(0, &w, &h, &frames, &duration) == FALSE);
    CHECK(getImageInfo(-1, &w, &h, &frames, &duration) == FALSE);
    CHECK(getImageInfo(99999, &w, &h, &frames, &duration) == FALSE);

    Fixture fx;
    vise_vh_compat_services_v1 services{};
    services.size = sizeof(services);
    services.ctx = &fx.layer;
    services.layer_update = [](void* ctx, const uint8_t* rgba, uint32_t width, uint32_t height, uint32_t stride) -> int {
        auto& layer = *static_cast<Layer*>(ctx);
        std::lock_guard lock(layer.mutex);
        ++layer.pictures;
        if (!layer.refuse) {
            layer.w = width;
            layer.h = height;
            layer.rgba.assign(rgba, rgba + static_cast<std::size_t>(stride) * height);
        }
        layer.changed.notify_all();
        return layer.refuse ? 0 : 1;
    };
    services.layer_draw = [](void*, float, float, float, float) -> int { return 1; };
    CHECK(fx.attachment.attach_from_path(file, &services));
    CHECK(fx.core.dispatch(0.016) == VISE_OK);
    CHECK(fx.hud() == 0);

    auto at = [&](uint32_t x, uint32_t y) {
        std::lock_guard lock(fx.layer.mutex);
        const std::size_t i = (static_cast<std::size_t>(y) * fx.layer.w + x) * 4u;
        return std::array<uint8_t, 4>{fx.layer.rgba[i], fx.layer.rgba[i + 1], fx.layer.rgba[i + 2], fx.layer.rgba[i + 3]};
    };

    CHECK(fx.frame([&] { drawImageFrame(gif, 0, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f); }));
    CHECK(close_to(at(32, 16), 255, 0, 0, 255));
    CHECK(fx.frame([&] { drawImageFrame(gif, 1, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f); }));
    CHECK(close_to(at(32, 16), 0, 255, 0, 255));
    CHECK(fx.frame([&] { drawImageFrame(gif, 2, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f); }));
    CHECK(close_to(at(32, 16), 255, 0, 0, 255));
    CHECK(fx.frame([&] { drawImageFrame(gif, 3, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f); }));
    CHECK(close_to(at(32, 16), 0, 255, 0, 255));
    CHECK(fx.frame([&] {
        drawRect(0.0f, 0.0f, 1.0f, 1.0f, 0x0000FFFFu);
        drawImageFrame(gif, -1, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f);
    }));
    CHECK(close_to(at(32, 16), 0, 0, 255, 255));

    CHECK(fx.frame([&] { drawImage(gif, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f); }));
    CHECK(close_to(at(32, 16), 255, 0, 0, 255));
    bool green = false;
    for (int i = 0; i < 20 && !green; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(40));
        const float mark = 0.01f * static_cast<float>(i);
        CHECK(fx.frame([&] {
            drawImage(gif, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f);
            drawRect(mark, 0.0f, 0.02f, 0.05f, 0x000000FFu);
        }));
        green = close_to(at(32, 16), 0, 255, 0, 255);
    }
    CHECK(green);

    releaseTexture(gif);
    CHECK(getImageInfo(gif, &w, &h, &frames, &duration) == TRUE);
    CHECK(w == 1 && h == 1 && frames == 2 && duration == 150);
    releaseTexture(still);
    releaseTexture(bad_tex);
    releaseTexture(memory);
    return 0;
}
