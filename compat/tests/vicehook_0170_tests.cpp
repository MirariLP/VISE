#include <vise/compat/vicehook_v017.h>
#include <vise/compat/vicehook_host.hpp>
#include <vise/game_ui.hpp>
#include <vise/text_labels.hpp>
#include <vise_natives.hpp>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#define CHECK(expr) do { if (!(expr)) { std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); return 1; } } while (false)

namespace {
struct Probe {
    vise::core::NativeRegistry natives;
    std::unordered_map<uint32_t, std::string> labels;
    uint32_t action = 0;
    uint32_t colour = 0;
    int adds = 0;
    int removes = 0;
    int prompt_deletes = 0;
    int events = 0;
    void* image = nullptr;
    uint64_t image_size = 0;
    bool script_ok = false;
    bool prompt_live = false;
    std::string picture_path;
};
Probe* current = nullptr;
vise_status_t VISE_CALL set_label(void* user, vise::core::NativeCallContext& call) noexcept
{
    auto& p = *static_cast<Probe*>(user);
    p.labels[static_cast<uint32_t>(call.arg_u64(0))] = reinterpret_cast<const char*>(call.arg_u64(1));
    call.set_return_u64(1); return VISE_OK;
}
vise_status_t VISE_CALL clear_label(void* user, vise::core::NativeCallContext& call) noexcept
{
    static_cast<Probe*>(user)->labels.erase(static_cast<uint32_t>(call.arg_u64(0)));
    call.set_return_u64(1); return VISE_OK;
}
vise_status_t VISE_CALL get_label(void*, vise::core::NativeCallContext& call) noexcept
{
    const char* text = call.arg_u64(0) == 77u ? "Original" : "";
    auto* out = reinterpret_cast<char*>(call.arg_u64(1));
    std::snprintf(out, static_cast<size_t>(call.arg_u64(2)), "%s", text);
    call.set_return_i32(static_cast<int32_t>(std::strlen(text))); return VISE_OK;
}
void script()
{
    auto& p = *current;
    (void)textLabelSet(88, "owned");
    const int a = hudPrompt("Context");
    const int b = hudPromptFor("Other", 0x12345678u);
    p.script_ok = a == 101 && b == 101 && p.action == 0x12345678u && hudPromptPressed(b) && hudPromptShown(b);
    p.script_ok = p.script_ok && hudPromptFor(nullptr, 1) == 0 && hudPromptFor("x", 0) == 0 && hudPromptFor("\n", 1) == 0;
    hudPromptDelete(b);
    p.script_ok = p.script_ok && !hudPromptShown(b) && p.prompt_deletes == 1;
    const int marker = mapMarkerAdd({1, 2, 3}, VH_MARKER_WAYPOINT);
    p.script_ok = p.script_ok && marker == 17 && !mapMarkerColour(99, VH_MARKER_COLOUR_RED);
    p.script_ok = p.script_ok && mapMarkerColour(marker, VH_MARKER_COLOUR_RED) && p.colour == VH_MARKER_COLOUR_RED;
    p.script_ok = p.script_ok && mapMarkerColour(marker, VH_MARKER_COLOUR_GREEN) && p.removes == 1 && p.adds == 2;
    p.script_ok = p.script_ok && mapMarkerColour(marker, 0) && p.removes == 2;
    p.script_ok = p.script_ok && mapMarkerScale(marker, 1) && !mapMarkerScale(marker, 11) &&
        !mapMarkerScale(marker, std::numeric_limits<float>::quiet_NaN());
    p.script_ok = p.script_ok && !mapMarkerScale(99, 1) && !mapMarkerSprite(99, 1);
    p.script_ok = p.script_ok && mapMarkerColour(marker, VH_MARKER_COLOUR_RED) && p.adds == 3 && mapMarkerRemove(marker);
    const int reused = mapMarkerAdd({1, 2, 3}, VH_MARKER_WAYPOINT);
    p.script_ok = p.script_ok && reused == marker && mapMarkerColour(reused, VH_MARKER_COLOUR_RED) && p.adds == 4 && mapMarkerRemove(reused);
    for (;;) WAIT(0);
}
int VISE_CALL gameui(void* user, void* out, uint32_t size)
{
    if (size < sizeof(vise_gameui_api_v1)) return 0;
    vise_gameui_api_v1 api{};
    api.size = sizeof(api); api.available = 1; api.version = VISE_GAMEUI_API_VERSION; api.ctx = user;
    api.prompt_show_for = [](void* ctx, const char*, uint32_t action, uint32_t* id) -> vise_status_t {
        auto& p = *static_cast<Probe*>(ctx); p.action = action; p.prompt_live = true; *id = 101; return VISE_OK;
    };
    api.prompt_pressed = [](void*, uint32_t id, int32_t* pressed) -> vise_status_t { *pressed = id == 101; return VISE_OK; };
    api.prompt_shown = [](void* ctx, uint32_t id, int32_t* shown) -> vise_status_t {
        *shown = id == 101 && static_cast<Probe*>(ctx)->prompt_live; return VISE_OK;
    };
    api.prompt_hide = [](void* ctx, uint32_t id) -> vise_status_t {
        if (id != 101) return VISE_ERR_NOT_FOUND;
        auto& p = *static_cast<Probe*>(ctx); p.prompt_live = false; ++p.prompt_deletes; return VISE_OK;
    };
    api.picture_key = [](void*, const char* name) -> uint64_t { return std::strcmp(name, "custom") == 0 ? 99u : 0u; };
    api.picture_source = [](void* ctx, uint64_t key, char* path, uint32_t cap) -> vise_status_t {
        const auto& text = static_cast<Probe*>(ctx)->picture_path;
        if (key != 99 || text.empty() || text.size() >= cap) return VISE_ERR_NOT_SUPPORTED;
        std::memcpy(path, text.c_str(), text.size() + 1u); return VISE_OK;
    };
    api.texture_set_request = [](void*, uint64_t key, int32_t* loaded) -> vise_status_t {
        *loaded = 0; return key == 1u ? VISE_OK : VISE_ERR_NOT_FOUND;
    };
    std::memcpy(out, &api, sizeof(api)); return 1;
}
void event(const char*, const char* json, void* ctx)
{
    if (std::strcmp(json, "null") == 0) ++static_cast<Probe*>(ctx)->events;
}
}

int main()
{
    static_assert(sizeof(VhMarkerInfo) == 16);
    static_assert(sizeof(VhPresent) == 72);
    static_assert(VH_BLOCK_MOUSE_POINTER == 8u);
    const HMODULE module = GetModuleHandleW(L"ViceHook.dll");
    CHECK(module);
#define VH_EXPORT(symbol, since) CHECK(GetProcAddress(module, #symbol) != nullptr); CHECK(getHookFeature(#symbol) >= 0);
#include "../vicehook/exports0170.inc"
#undef VH_EXPORT
    CHECK(getHookVersion() == 0x002200u);
    char build[128]{};
    CHECK(getHookBuild(build, sizeof(build)) > 0 && std::string(build).starts_with("0.34.0 dev "));
    CHECK(getHookFeature("audioNotAnExport") == -1 && getHookFeature("hudNotAnExport") == -1);
    CHECK(getHookFeature(nullptr) == -1 && getHookFeature("") == -1);
    CHECK(!textLabelSet(1, nullptr) && !textLabelSet(1, ""));
    CHECK(!textLabelSet(1, "\xff") && !textLabelSet(1, "\xc2\x85") && !textLabelSet(1, "\n"));
    CHECK(!textLabelSet(1, std::string(512, 'x').c_str()));
    CHECK(textLabelSet(1, std::string(511, 'x').c_str()));
    CHECK(textLabelGet(1, nullptr, 0) == 511);
    char small[4] = {'a', 'b', 'c', 'd'};
    CHECK(textLabelGet(1, small, 2) == 511 && small[0] == 'x' && small[1] == 0 && small[2] == 'c');
    CHECK(textLabelGet(1, small, -1) == 511 && small[2] == 'c');
    textLabelClear(1); CHECK(textLabelGet(1, small, 1) == 0 && small[0] == 0);
    textLabelClear(999);
    for (uint32_t i = 0; i < 256; ++i) CHECK(textLabelSet(i, "cached"));
    CHECK(!textLabelSet(256, "overflow") && textLabelSet(0, "replace"));
    for (uint32_t i = 0; i < 256; ++i) textLabelClear(i);
    CHECK(textLabelSet(256, "reuse")); textLabelClear(256);
    std::thread worker([] { (void)textLabelSet(11, "thread"); }); worker.join();
    CHECK(textLabelGet(11, small, 1) == 6 && small[0] == 0); textLabelClear(11);
    CHECK(hudPromptFor("off fiber", 1) == 0 && !hudPromptPressed(0) && !hudPromptShown(0)); hudPromptDelete(0);
    CHECK(!audioMove(-1, {}) && !audioMove(0, {}) && !audioStop(-1));
    CHECK(audioPlaying(-1) == -1 && !audioState(-1, nullptr, nullptr) && !audioVolume(-1, 0.5f));
    CHECK(audioPlay(nullptr, 1, FALSE) == 0 && audioError(nullptr, 0) > 0);
    CHECK(audioPlayAt(L"missing.wav", {}, 0, 1, FALSE) == 0);
    CHECK(audioPlayAt(L"missing.wav", {}, 1, std::numeric_limits<float>::quiet_NaN(), FALSE) == 0);
    CHECK(!audioMove(1, {std::numeric_limits<float>::infinity(), 0, 0}));
    uint32_t input = 0x12345678u, output = 0;
    CHECK(memRead(&input, &output, sizeof(input)) && output == input);
    CHECK(memWrite(&output, &input, sizeof(input)));
    CHECK(!memRead(reinterpret_cast<void*>(1), &output, sizeof(output)) && output == input);
    CHECK(!memWrite(reinterpret_cast<void*>(1), &input, sizeof(input)));
    CHECK(!gameImageSet(nullptr, 0) && !gameImageSet(reinterpret_cast<void*>(1), 0x4000000));

    Probe p; current = &p;
    using vise::core::NativeCallContext;
    CHECK(p.natives.register_native(vise::core::text_label_set_native_hash, set_label, &p) == VISE_OK);
    CHECK(p.natives.register_native(vise::core::text_label_clear_native_hash, clear_label, &p) == VISE_OK);
    CHECK(p.natives.register_native(vise::core::text_label_get_native_hash, get_label, &p) == VISE_OK);
    CHECK(p.natives.register_native(vise::natives::MAP::BLIP_ADD_FOR_COORDS, [](void*, NativeCallContext& c) noexcept -> vise_status_t { c.set_return_i32(17); return VISE_OK; }, &p) == VISE_OK);
    CHECK(p.natives.register_native(vise::natives::MAP::BLIP_ADD_MODIFIER, [](void* ctx, NativeCallContext& c) noexcept -> vise_status_t {
        auto& probe = *static_cast<Probe*>(ctx); ++probe.adds; probe.colour = static_cast<uint32_t>(c.arg_u64(1)); c.set_return_u64(1); return VISE_OK;
    }, &p) == VISE_OK);
    CHECK(p.natives.register_native(vise::natives::MAP::BLIP_REMOVE_MODIFIER, [](void* ctx, NativeCallContext& c) noexcept -> vise_status_t {
        ++static_cast<Probe*>(ctx)->removes; c.set_return_u64(1); return VISE_OK;
    }, &p) == VISE_OK);
    CHECK(p.natives.register_native(vise::natives::HUD::SET_BLIP_SCALE, [](void*, NativeCallContext&) noexcept -> vise_status_t { return VISE_OK; }, nullptr) == VISE_OK);
    CHECK(p.natives.register_native(vise::natives::MAP::REMOVE_BLIP, [](void*, NativeCallContext&) noexcept -> vise_status_t { return VISE_OK; }, nullptr) == VISE_OK);
    vise::offline::Core core(nullptr, nullptr, true); core.set_native_registry(&p.natives);
    vise_vh_compat_services_v1 services{}; services.size = sizeof(services); services.ctx = &p; services.live_game = 1;
    services.get_gameui_api = gameui;
    services.set_game_image = [](void* ctx, const void* base, uint64_t size) {
        auto& probe = *static_cast<Probe*>(ctx); probe.image = const_cast<void*>(base); probe.image_size = size;
    };
    wchar_t file[32768]{}; CHECK(GetModuleFileNameW(module, file, static_cast<DWORD>(std::size(file))) > 0);
    vise::compat::ViceHookHostAttachment attachment(core);
    CHECK(attachment.attach_from_path(file, &services));
    const auto wav = std::filesystem::path(file).parent_path() / "audio0170.wav";
    std::vector<uint8_t> wave(44u + 48000u * 2u, 0);
    const auto put32 = [&](size_t at, uint32_t v) { std::memcpy(wave.data() + at, &v, sizeof(v)); };
    const auto put16 = [&](size_t at, uint16_t v) { std::memcpy(wave.data() + at, &v, sizeof(v)); };
    std::memcpy(wave.data(), "RIFF", 4); put32(4, static_cast<uint32_t>(wave.size() - 8u));
    std::memcpy(wave.data() + 8, "WAVEfmt ", 8); put32(16, 16); put16(20, 1); put16(22, 1);
    put32(24, 48000); put32(28, 96000); put16(32, 2); put16(34, 16);
    std::memcpy(wave.data() + 36, "data", 4); put32(40, static_cast<uint32_t>(wave.size() - 44u));
    { std::ofstream out(wav, std::ios::binary); out.write(reinterpret_cast<const char*>(wave.data()), static_cast<std::streamsize>(wave.size())); CHECK(out.good()); }
    const int flat = audioPlay(wav.c_str(), 0.1f, TRUE);
    if (flat > 0) {
        CHECK(audioPlaying(flat) == 1 && !audioMove(flat, {1, 2, 3}));
        CHECK(audioVolume(flat, 0) && !audioVolume(flat, -1) && !audioVolume(flat, 2));
        uint64_t samples = 0; float volume = -1;
        CHECK(audioState(flat, &samples, &volume) && volume == 0);
        const int spatial = audioPlayAt(wav.c_str(), {}, 10, 0.2f, TRUE);
        CHECK(spatial > 0 && audioMove(spatial, {4, 5, 6}) && audioPlaying(spatial) == 1);
        CHECK(audioState(spatial, nullptr, &volume) && volume == 0);
        CHECK(!audioMove(spatial, {0, 0, std::numeric_limits<float>::quiet_NaN()}));
        CHECK(audioStop(spatial) && !audioMove(spatial, {}) && audioPlaying(spatial) == -1);
        CHECK(audioStop(flat) && !audioStop(flat));
    } else {
        CHECK(audioError(nullptr, 0) > 0);
        std::puts("audio device unavailable; argument and fallback paths verified");
    }
    std::filesystem::remove(wav);

    CHECK(textLabelSet(77, "override"));
    CHECK(textLabelGet(77, build, sizeof(build)) == 8 && std::string(build) == "override");
    CHECK(core.dispatch(0.016) == VISE_OK && p.labels[77] == "override");
    textLabelClear(77); CHECK(core.dispatch(0.016) == VISE_OK && !p.labels.contains(77));
    CHECK(textLabelGet(77, build, sizeof(build)) == 8 && std::string(build) == "Original");
    CHECK(createTexture("game-picture:") == -1 && createTexture("game-picture:#bad") == -1);
    CHECK(createTexture("game-picture:#0000000000000001") == -2 && createTexture("game-picture:missing") == -1);
    // A picture loaded by the host pipeline resolves back to the same overlay texture.
    const auto bmp = std::filesystem::path(file).parent_path() / "picture0170.bmp";
    std::array<uint8_t, 58> pixels{};
    pixels[0] = 'B'; pixels[1] = 'M'; pixels[2] = 58; pixels[10] = 54; pixels[14] = 40;
    pixels[18] = 1; pixels[22] = 1; pixels[26] = 1; pixels[28] = 24; pixels[54] = 255;
    { std::ofstream out(bmp, std::ios::binary); out.write(reinterpret_cast<const char*>(pixels.data()), pixels.size()); CHECK(out.good()); }
    p.picture_path = bmp.string();
    const int texture = createTexture("game-picture:custom");
    CHECK(texture >= 0 && texture == createTexture("game-picture:#0000000000000063"));
    int w = 0, h = 0; CHECK(getImageInfo(texture, &w, &h, nullptr, nullptr) && w == 1 && h == 1);
    releaseTexture(texture); std::filesystem::remove(bmp);
    const HMODULE owner = reinterpret_cast<HMODULE>(static_cast<uintptr_t>(0x1700));
    scriptRegister(owner, script); CHECK(core.dispatch(0.016) == VISE_OK && p.script_ok);
    const int sub = eventSubscribe(owner, "test", event, &p); CHECK(sub > 0);
    CHECK(eventEmit("test", nullptr) && core.dispatch(0.016) == VISE_OK && p.events == 1);
    CHECK(!eventEmit("bad name", "{}") && !eventSubscribe(owner, "bad name", event, &p));
    CHECK(eventUnsubscribe(sub) && !eventUnsubscribe(sub));
    const int page = menuPageAdd(owner, "Page"); CHECK(page > 0);
    VhMenuItem item{}; item.size = sizeof(item); item.kind = VH_ITEM_TOGGLE; item.label = "Toggle";
    CHECK(menuItemAdd(page, &item) == 0 && menuItemSet(page, 0, 1) && !menuItemSet(page, 0, 2));
    CHECK(menuPageOpen(page) && menuTakeOpen() == page && menuTakeOpen() == 0);
    CHECK(attachment.control().before_unload != nullptr); attachment.control().before_unload(owner);
    CHECK(menuPageInfo(page, build, sizeof(build)) == -1);
    CHECK(core.dispatch(0.016) == VISE_OK && textLabelGet(88, build, sizeof(build)) == 0);

    constexpr uint64_t image_size = 64u * 1024u * 1024u;
    auto* image = static_cast<uint8_t*>(VirtualAlloc(nullptr, static_cast<SIZE_T>(image_size), MEM_RESERVE, PAGE_READWRITE));
    CHECK(image && VirtualAlloc(image, 4096, MEM_COMMIT, PAGE_READWRITE));
    CHECK(!gameImageSet(image, image_size));
    auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(image); dos->e_magic = IMAGE_DOS_SIGNATURE; dos->e_lfanew = 128;
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(image + 128); nt->Signature = IMAGE_NT_SIGNATURE;
    nt->FileHeader.Machine = IMAGE_FILE_MACHINE_AMD64; nt->FileHeader.SizeOfOptionalHeader = sizeof(IMAGE_OPTIONAL_HEADER64);
    nt->FileHeader.TimeDateStamp = 1234; nt->OptionalHeader.Magic = IMAGE_NT_OPTIONAL_HDR64_MAGIC;
    nt->OptionalHeader.SizeOfImage = static_cast<DWORD>(image_size);
    dos->e_lfanew = INT_MAX; CHECK(!gameImageSet(image, image_size)); dos->e_lfanew = 128;
    nt->Signature = 0; CHECK(!gameImageSet(image, image_size)); nt->Signature = IMAGE_NT_SIGNATURE;
    CHECK(!gameImageSet(image, image_size - 1) && !gameImageSet(image, UINT64_MAX));
    CHECK(gameImageSet(image, image_size) && !gameImageSet(image, image_size));
    size_t mapped_size = 0;
    CHECK(p.image == image && p.image_size == image_size && getGameImage(&mapped_size) == image && mapped_size == image_size);
    CHECK(getGameBase() == image && getGameVersion() == 1234);
    attachment.detach(); VirtualFree(image, 0, MEM_RELEASE);
    std::puts("ViceHook 0.17.0 exports and offline behavior: ok"); return 0;
}
