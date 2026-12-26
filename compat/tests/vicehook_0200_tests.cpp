#include <vise/compat/vicehook_v020.h>
#include <vise/compat/vicehook_host.hpp>
#include <vise/cash.hpp>
#include <vise/clothing_inventory.hpp>
#include <vise/game_ui.hpp>
#include <vise/timecycle_vars.hpp>
#include <vise_natives.hpp>

#include "../vicehook/src/vicehook_raster.hpp"

#include <array>
#include <atomic>
#include <chrono>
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

#define CHECK(expr)                                                               \
    do {                                                                          \
        if (!(expr)) {                                                            \
            std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr);       \
            return 1;                                                             \
        }                                                                         \
    } while (false)

namespace {

uint32_t f32_bits(float v) noexcept
{
    uint32_t b = 0u;
    std::memcpy(&b, &v, sizeof(b));
    return b;
}

float bits_f32(uint32_t b) noexcept
{
    float v = 0.0f;
    std::memcpy(&v, &b, sizeof(v));
    return v;
}

struct PoseRecord {
    uint64_t ped = 0u;
    uint64_t owner = 0u;
    uint32_t bone = 0u;
    uint32_t flags = 0u;
    float qx = 0.0f, qy = 0.0f, qz = 0.0f, qw = 1.0f;
};

struct Probe020 {
    vise::core::NativeRegistry natives;
    std::unordered_map<uint32_t, float> tc_vars;
    std::vector<PoseRecord> pose_overrides;
    int pose_clear_ped_calls = 0;
    int pose_clear_owner_calls = 0;
    std::unordered_map<uint64_t, uint64_t> picture_binds;
    std::unordered_map<uint64_t, bool> loaded_dicts;
    std::vector<uint64_t> released_dicts;
    int64_t wallet = 1000;
    int64_t stash = 500;
    int64_t bank = 2500;
    int64_t last_bank_credit = 0;
    bool script_ok = false;
    vise_anim_pose_api_v1 pose_api{};
};

Probe020* g_probe = nullptr;

int VISE_CALL mock_gameui(void* user, void* out, uint32_t size)
{
    if (size < sizeof(vise_gameui_api_v1))
        return 0;
    vise_gameui_api_v1 api{};
    api.size = sizeof(api);
    api.version = VISE_GAMEUI_API_VERSION;
    api.available = 1;
    api.ctx = user;
    api.picture_key = [](void*, const char* name) -> uint64_t {
        if (!name || !*name)
            return 0u;
        uint64_t h = 14695981039346656037ull;
        for (const unsigned char* p = reinterpret_cast<const unsigned char*>(name); *p; ++p)
            h = (h ^ *p) * 1099511628211ull;
        return h ? h : 1u;
    };
    api.texture_set_request = [](void* ctx, uint64_t key, int32_t* loaded) -> vise_status_t {
        auto& p = *static_cast<Probe020*>(ctx);
        const auto it = p.loaded_dicts.find(key);
        if (it == p.loaded_dicts.end())
            return VISE_ERR_NOT_FOUND;
        *loaded = it->second ? 1 : 0;
        return VISE_OK;
    };
    api.texture_set_release = [](void* ctx, uint64_t key) -> vise_status_t {
        static_cast<Probe020*>(ctx)->released_dicts.push_back(key);
        return VISE_OK;
    };
    api.picture_bind = [](void* ctx, uint64_t asset_key, uint64_t pic_key) -> vise_status_t {
        auto& p = *static_cast<Probe020*>(ctx);
        if (pic_key == 0u) {
            p.picture_binds.erase(asset_key);
            return VISE_OK;
        }
        p.picture_binds[asset_key] = pic_key;
        return VISE_OK;
    };
    std::memcpy(out, &api, sizeof(api));
    return 1;
}

const vise_anim_pose_api_v1* VISE_CALL mock_anim_pose(void* user)
{
    return &static_cast<Probe020*>(user)->pose_api;
}

void write_test_bmp(const std::filesystem::path& path, int w, int h,
                    const std::vector<uint32_t>& rgba)
{
    const int row_bytes = (w * 3 + 3) & ~3;
    const uint32_t img_size = static_cast<uint32_t>(row_bytes * h);
    const uint32_t file_size = 54u + img_size;
    std::vector<uint8_t> buf(file_size, 0u);
    buf[0] = 'B';
    buf[1] = 'M';
    std::memcpy(buf.data() + 2, &file_size, 4);
    const uint32_t off = 54u;
    std::memcpy(buf.data() + 10, &off, 4);
    const uint32_t hdr = 40u;
    std::memcpy(buf.data() + 14, &hdr, 4);
    std::memcpy(buf.data() + 18, &w, 4);
    const int neg_h = -h; // top-down
    std::memcpy(buf.data() + 22, &neg_h, 4);
    const uint16_t planes = 1u;
    const uint16_t bpp = 24u;
    std::memcpy(buf.data() + 26, &planes, 2);
    std::memcpy(buf.data() + 28, &bpp, 2);
    for (int y = 0; y < h; ++y) {
        uint8_t* row = buf.data() + 54u + static_cast<size_t>(y) * static_cast<size_t>(row_bytes);
        for (int x = 0; x < w; ++x) {
            const uint32_t px = rgba[static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)];
            row[x * 3 + 0] = static_cast<uint8_t>((px >> 8u) & 0xFFu);  // B
            row[x * 3 + 1] = static_cast<uint8_t>((px >> 16u) & 0xFFu); // G
            row[x * 3 + 2] = static_cast<uint8_t>((px >> 24u) & 0xFFu); // R
        }
    }
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(buf.data()), static_cast<std::streamsize>(buf.size()));
}

void script_020()
{
    auto& p = *g_probe;
    bool ok = true;

    // 1. Timecycle variable overrides
    float tc_val = -1.0f;
    ok = ok && !timecycleVarGet(0u, &tc_val);
    ok = ok && !timecycleVarGet(0x1111u, nullptr);
    ok = ok && !timecycleVarGet(0x9999u, &tc_val); // missing var returns NaN -> FALSE
    ok = ok && timecycleVarGet(0x1111u, &tc_val) && std::fabs(tc_val - 0.75f) < 1e-5f;
    ok = ok && !timecycleVarSet(0u, 1.0f);
    ok = ok && !timecycleVarSet(0x1111u, std::numeric_limits<float>::quiet_NaN());
    ok = ok && timecycleVarSet(0x1111u, 2.5f) && timecycleVarSet(0x2222u, 0.25f);
    ok = ok && timecycleVarGet(0x1111u, &tc_val) && std::fabs(tc_val - 2.5f) < 1e-5f;
    timecycleVarClear(0x1111u);
    ok = ok && !p.tc_vars.contains(0x1111u) && p.tc_vars.contains(0x2222u);
    timecycleVarClear(0u);
    ok = ok && p.tc_vars.empty();
    // Leave one set to test plugin unload cleanup
    ok = ok && timecycleVarSet(0x3333u, 1.25f);

    // 2. Ped bone rotations
    const Ped ped{0x1001u, 0u};
    const Ped bad_ped{0u, 0u};
    ok = ok && !pedBoneRotationSet(bad_ped, 21030, 10.0f, 0.0f, 0.0f);
    ok = ok && !pedBoneRotationSet(ped, 0, 10.0f, 0.0f, 0.0f);
    ok = ok && !pedBoneRotationSet(ped, 21030, std::numeric_limits<float>::infinity(), 0.0f, 0.0f);
    ok = ok && !pedBoneRotationSet(ped, 99999, 10.0f, 0.0f, 0.0f); // unknown bone index < 0
    ok = ok && pedBoneRotationSet(ped, 21030, 90.0f, 0.0f, 0.0f);
    ok = ok && p.pose_overrides.size() == 1u && p.pose_overrides[0].bone == 42u &&
         (p.pose_overrides[0].flags & (VISE_ANIM_POSE_WRITE_ROTATION | VISE_ANIM_POSE_ADDITIVE)) ==
             (VISE_ANIM_POSE_WRITE_ROTATION | VISE_ANIM_POSE_ADDITIVE) &&
         std::fabs(p.pose_overrides[0].qx - 0.70710678f) < 1e-4f &&
         std::fabs(p.pose_overrides[0].qw - 0.70710678f) < 1e-4f;
    ok = ok && pedBoneRotationSet(ped, 21031, 0.0f, 45.0f, 0.0f);
    ok = ok && p.pose_overrides.size() == 2u;
    // Clear single bone -> clears ped and re-applies remaining bone
    pedBoneRotationClear(ped, 21030);
    ok = ok && p.pose_clear_ped_calls == 1 && p.pose_overrides.size() == 1u && p.pose_overrides[0].bone == 43u;
    // Clear all bones on ped
    pedBoneRotationClear(ped, 0);
    ok = ok && p.pose_clear_ped_calls == 2 && p.pose_overrides.empty();
    // Leave one bone active to verify unload cleanup
    ok = ok && pedBoneRotationSet(ped, 21030, 15.0f, 0.0f, 0.0f);

    // 3. Inventory itemCount (inventory native + wardrobe fallback)
    ok = ok && itemCount(bad_ped, 0x10u) == -1 && itemCount(ped, 0u) == -1;
    ok = ok && itemCount(ped, 0xAAA1u) == 5;
    ok = ok && itemCount(ped, 0xBBB2u) == 1; // wardrobe fallback
    ok = ok && itemCount(ped, 0xCCC3u) == 0;

    // 4. Money (wallet, stash, BuckMe checking 0.19.0)
    ok = ok && moneyGet(VH_MONEY_WALLET) == 1000;
    ok = ok && moneyGet(VH_MONEY_STASH) == 500;
    ok = ok && moneyGet(VH_MONEY_CHECKING) == 2500;
    ok = ok && moneyGet(VH_MONEY_SAVINGS) == -1;
    ok = ok && moneyAdd(VH_MONEY_WALLET, 250) && moneyGet(VH_MONEY_WALLET) == 1250;
    ok = ok && moneyAdd(VH_MONEY_STASH, 100) && moneyGet(VH_MONEY_STASH) == 600;
    ok = ok && !moneyAdd(VH_MONEY_STASH, -10);
    ok = ok && moneyAdd(VH_MONEY_CHECKING, 5000) && p.last_bank_credit == 5000 && moneyGet(VH_MONEY_CHECKING) == 7500;
    ok = ok && !moneyAdd(VH_MONEY_CHECKING, 16777217) && !moneyAdd(VH_MONEY_CHECKING, -50);
    ok = ok && !moneyAdd(VH_MONEY_SAVINGS, 100);

    // 5. Picture dictionary load + UI picture swap/restore
    ok = ok && pictureDictionaryLoad(nullptr) == -1 && pictureDictionaryLoad("") == -1;
    ok = ok && pictureDictionaryLoad("missing_dict") == -1;
    ok = ok && pictureDictionaryLoad("loading_dict") == 0;
    ok = ok && pictureDictionaryLoad("ready_dict") == 1;
    ok = ok && !uiPictureSwap(0u, "ready_dict", "icon_a");
    ok = ok && uiPictureSwap(0x55AAu, "ready_dict", "icon_a") && p.picture_binds.contains(0x55AAu);
    ok = ok && uiPictureSwap(0x66BBu, "ready_dict", "icon_b") && p.picture_binds.contains(0x66BBu);
    uiPictureRestore(0x55AAu);
    ok = ok && !p.picture_binds.contains(0x55AAu) && p.picture_binds.contains(0x66BBu);
    uiPictureRestore(0u);
    ok = ok && p.picture_binds.empty();
    // Leave one swap active for unload cleanup
    ok = ok && uiPictureSwap(0x77CCu, "ready_dict", "icon_c");

    // 6. Safe fallbacks on script thread
    ok = ok && mapSpriteAdd("ready_dict", "icon_a") == 0u;
    ok = ok && !mapSpriteSwap(123u, "ready_dict", "icon_a");
    mapSpriteRestore(0u);
    ok = ok && itemAwardGrant(0x1234u) == 0u;
    ok = ok && !shopItemAdd(1u, 2u, 3u) && !shopItemRemove(1u, 2u, 3u) && shopItems(1u, nullptr, 0) == -1;
    ok = ok && scriptList(nullptr, nullptr, 0) == -1 && scriptStatics(1u, 0u) == nullptr;
    ok = ok && !scriptFunctionCall(1u, 0u, nullptr, 0, nullptr, 0);
    ok = ok && !scriptNativeAs(1u, 1u, nullptr, 0, nullptr, 0);
    double fv = 42.0;
    ok = ok && !gameFieldGet(ped, "vehicle.top_speed_modifier", &fv) && fv == 0.0;
    ok = ok && !gameFieldSet(ped, "vehicle.top_speed_modifier", 1.5);

    p.script_ok = ok;
    for (;;)
        WAIT(0);
}

// Simulate a foreground game without changing the desktop's active window.
std::atomic<HWND> test_foreground{};

HWND WINAPI foreground_window()
{
    return test_foreground.load();
}

int test_overlay_handoff()
{
    using namespace std::chrono_literals;
    WNDCLASSW wc{};
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpfnWndProc = DefWindowProcW;
    wc.lpszClassName = L"sgaWindowClass";
    CHECK(RegisterClassW(&wc));
    const HWND game = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, wc.lpszClassName,
                                      L"", WS_POPUP, -16000, -16000, 1707, 1067,
                                      nullptr, nullptr, wc.hInstance, nullptr);
    CHECK(game);
    ShowWindow(game, SW_SHOWNOACTIVATE);
    test_foreground.store(game);
    auto wait_for = [](auto ready) {
        const auto end = std::chrono::steady_clock::now() + 5s;
        while (std::chrono::steady_clock::now() < end) {
            MSG message{};
            while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE))
                DispatchMessageW(&message);
            if (ready())
                return true;
            std::this_thread::sleep_for(5ms);
        }
        return false;
    };
    vise::compat::ViceHookRaster raster;
    std::atomic_bool uploaded{};
    CHECK(raster.start([](void* ctx, const uint8_t* rgba, uint32_t w, uint32_t h) -> int {
        static_cast<std::atomic_bool*>(ctx)->store(w == 64u && h == 32u && rgba[0] == 255u && rgba[3] == 255u);
        return 1;
    }, &uploaded, &foreground_window));
    vise::compat::ViceHookRaster::Command rect{};
    rect.rgba = 0xFF0000FFu;
    rect.w = rect.h = 1.0f;
    raster.submit({rect});
    CHECK(wait_for([&] { return raster.window_owner() == game; }));
    HWND overlay = nullptr;
    do {
        overlay = FindWindowExW(nullptr, overlay, L"ViceHookOverlay", nullptr);
    } while (overlay && GetWindow(overlay, GW_OWNER) != game);
    CHECK(overlay && IsWindowVisible(overlay));
    const auto styles = GetWindowLongPtrW(overlay, GWL_EXSTYLE);
    CHECK((styles & WS_EX_TRANSPARENT) && (styles & WS_EX_NOACTIVATE));
    CHECK(!uploaded.load() && !raster.showing());
    RECT bounds{};
    CHECK(GetWindowRect(overlay, &bounds));
    CHECK(bounds.right - bounds.left == 1707 && bounds.bottom - bounds.top == 1067);
    test_foreground.store(nullptr);
    CHECK(wait_for([&] { return !raster.window_owner() && !IsWindow(overlay); }));
    test_foreground.store(game);
    CHECK(wait_for([&] { return raster.window_owner() == game; }));
    raster.set_viewport(64u, 32u);
    CHECK(wait_for([&] { return uploaded.load() && raster.showing() && !raster.window_owner(); }));
    raster.stop();
    test_foreground.store(nullptr);
    DestroyWindow(game);
    UnregisterClassW(wc.lpszClassName, wc.hInstance);
    return 0;
}

} // namespace

int main()
{
    CHECK(test_overlay_handoff() == 0);
    static_assert(sizeof(VhAtlasPlace) == 28u);
    static_assert(sizeof(VhStreamFile) == 280u);
    static_assert(VH_STREAM_CLIP_DICTIONARY == 67u);

    const HMODULE module = GetModuleHandleW(L"ViceHook.dll");
    CHECK(module != nullptr);

    // Verify all 196 upstream exports exist by name and are recognized by getHookFeature.
    int export_count = 0;
#define VH_EXPORT(symbol, since)                                   \
    CHECK(GetProcAddress(module, #symbol) != nullptr);             \
    CHECK(getHookFeature(#symbol) >= 0);                           \
    ++export_count;
#include "../vicehook/exports0200.inc"
#undef VH_EXPORT
    CHECK(export_count == 196);

    // Verify ordinals 158..201 resolve cleanly and match names.
    constexpr const char* kExports020[] = {
        "drawImagePart", "gameAtlas", "gameAtlasError", "gameAtlasFont", "gameAtlasGlyph",
        "gameAtlasIcon", "gameAtlasIconName", "gameAtlasAt", "gameAtlasAtError",
        "gameAtlasAtGlyph", "gameAtlasAtIcon", "gameAtlasSdf", "gameAtlasSdfError",
        "gameAtlasSdfGlyph", "drawImagePartSdf", "pedBoneRotationSet", "pedBoneRotationClear",
        "pictureDictionaryLoad", "mapSpriteAdd", "mapSpriteSwap", "mapSpriteRestore",
        "uiPictureSwap", "uiPictureRestore", "itemCount", "itemAwardGrant", "shopItemAdd",
        "shopItemRemove", "shopItems", "streamFiles", "timecycleVarGet", "timecycleVarSet",
        "timecycleVarClear", "scriptList", "scriptStatics", "scriptFunctionCall",
        "scriptNativeAs", "gameFn", "gameFieldInfo", "gameFieldGet", "gameFieldSet",
        "inputClaim", "inputRelease", "inputConflicts", "inputClaimsText",
    };
    static_assert(std::size(kExports020) == 44u);
    for (size_t i = 0; i < std::size(kExports020); ++i) {
        const auto by_name = GetProcAddress(module, kExports020[i]);
        const auto by_ord = GetProcAddress(module, MAKEINTRESOURCEA(158u + i));
        CHECK(by_name != nullptr && by_name == by_ord);
    }

    CHECK(getHookVersion() == 0x002200u);
    char buf[512]{};
    CHECK(getHookBuild(buf, sizeof(buf)) > 0 && std::string(buf).starts_with("0.34.0 dev "));

    // Feature probes before host attach
    CHECK(getHookFeature("drawImagePart") == 1);
    CHECK(getHookFeature("drawImagePartSdf") == 1);
    CHECK(getHookFeature("inputClaim") == 1);
    CHECK(getHookFeature("inputRelease") == 1);
    CHECK(getHookFeature("inputConflicts") == 1);
    CHECK(getHookFeature("inputClaimsText") == 1);
    CHECK(getHookFeature("gameAtlas") == 0);
    CHECK(getHookFeature("gameAtlasAt") == 0);
    CHECK(getHookFeature("gameAtlasSdf") == 0);
    CHECK(getHookFeature("streamFiles") == 0);
    CHECK(getHookFeature("gameFn") == 0);
    CHECK(getHookFeature("scriptList") == 0);
    CHECK(getHookFeature("pedBoneRotationSet") == 0);
    CHECK(getHookFeature("timecycleVarGet") == 0);
    CHECK(getHookFeature("itemCount") == 0);

    // Offline atlas / stream / reflection safe fallbacks
    int tex = 7, aw = 7, ah = 7;
    float em = 7.0f, spread = 7.0f, asc = 7.0f, desc = 7.0f;
    VhAtlasPlace place{1, 2, 3, 4, 5.0f, 6.0f, 7.0f};
    CHECK(gameAtlas(&tex, &aw, &ah, &em) == -1 && tex == -1 && aw == 0 && ah == 0 && em == 0.0f);
    CHECK(gameAtlasError(buf, sizeof(buf)) > 0 && std::strlen(buf) > 0);
    CHECK(!gameAtlasFont(0, buf, sizeof(buf), &asc, &desc) && buf[0] == '\0' && asc == 0.0f && desc == 0.0f);
    CHECK(!gameAtlasGlyph("pricedown", 'A', &place) && place.w == 0 && place.advance == 0.0f);
    CHECK(!gameAtlasIcon("Main_Button_1", &place) && !gameAtlasIconName(0, buf, sizeof(buf)));
    CHECK(gameAtlasAt(nullptr, 64.0f, &tex, &aw, &ah) == -1 && tex == -1);
    CHECK(gameAtlasAtError(nullptr, 4.0f, buf, sizeof(buf)) > 0 && std::string(buf).find("range") != std::string::npos);
    CHECK(gameAtlasAtError(nullptr, 64.0f, buf, sizeof(buf)) > 0);
    CHECK(!gameAtlasAtGlyph(nullptr, 64.0f, "pricedown", 'A', &place) && !gameAtlasAtIcon(64.0f, "btn", &place));
    CHECK(gameAtlasSdf(nullptr, &tex, &aw, &ah, &em, &spread) == -1 && spread == 0.0f);
    CHECK(gameAtlasSdfError(nullptr, buf, sizeof(buf)) > 0);
    CHECK(!gameAtlasSdfGlyph(nullptr, "pricedown", 'A', &place));
    CHECK(streamFiles(0u, nullptr, 0) == -1);
    CHECK(gameFn("world.pool.vehicles") == nullptr);
    CHECK(gameFieldInfo("vehicle.top_speed_modifier", buf, sizeof(buf)) == -1 && buf[0] == '\0');

    // Input claims & conflict registry (any thread, before host attach)
    const HMODULE modA = reinterpret_cast<HMODULE>(static_cast<uintptr_t>(0x2001));
    const HMODULE modB = reinterpret_cast<HMODULE>(static_cast<uintptr_t>(0x2002));
    const int bad_dup[2] = {'K', 'K'};
    const int bad_norm_dup[2] = {VK_LSHIFT, VK_RSHIFT};
    const int combo_a[2] = {VK_LSHIFT, 'K'};
    const int combo_b[2] = {'K', VK_RSHIFT}; // same canonical combo after normalization + sort
    const int reload_key[1] = {VK_SCROLL};
    const int insert_key[1] = {VK_INSERT};
    CHECK(inputClaim(modA, "ModA", nullptr, 1, "Bad") == 0);
    CHECK(inputClaim(modA, "ModA", combo_a, 0, "Bad") == 0);
    CHECK(inputClaim(modA, "ModA", combo_a, 4, "Bad") == 0);
    CHECK(inputClaim(modA, "ModA", bad_dup, 2, "Dup") == 0);
    CHECK(inputClaim(modA, "ModA", bad_norm_dup, 2, "NormDup") == 0);
    CHECK(inputClaim(modA, "ModA", combo_a, 2, nullptr) == 0);
    CHECK(inputClaim(modA, "ModA", combo_a, 2, "") == 0);
    const int claim1 = inputClaim(modA, "ModA", combo_a, 2, "Boost");
    CHECK(claim1 > 0);
    CHECK(inputConflicts(claim1, buf, sizeof(buf)) == 0 && buf[0] == '\0');
    const int claim2 = inputClaim(modB, "ModB", combo_b, 2, "Turbo");
    CHECK(claim2 > 0 && claim2 != claim1);
    CHECK(inputConflicts(claim1, buf, sizeof(buf)) == 1 && std::string(buf).find("ModB") != std::string::npos);
    CHECK(inputConflicts(claim2, buf, sizeof(buf)) == 1 && std::string(buf).find("ModA") != std::string::npos);
    const int claim3 = inputClaim(modA, "ModA", reload_key, 1, "Reload conflict");
    CHECK(claim3 > 0);
    CHECK(inputConflicts(claim3, buf, sizeof(buf)) == 1 && std::string(buf).find("ViceHook") != std::string::npos);
    const int claim_insert = inputClaim(modA, "ModA", insert_key, 1, "Menu toggle");
    CHECK(claim_insert > 0);
    CHECK(inputConflicts(claim_insert, buf, sizeof(buf)) == 0 && buf[0] == '\0');
    inputRelease(claim_insert);
    CHECK(inputClaimsText(buf, sizeof(buf)) > 0);
    const std::string claims_dump(buf);
    CHECK(claims_dump.find("ModA - Boost") != std::string::npos);
    CHECK(claims_dump.find("ModB - Turbo") != std::string::npos);
    CHECK(claims_dump.find("\n--\n") != std::string::npos);
    CHECK(claims_dump.find("ViceHook - Console") == std::string::npos);
    inputRelease(claim2);
    CHECK(inputConflicts(claim2, buf, sizeof(buf)) == -1);
    CHECK(inputConflicts(claim1, buf, sizeof(buf)) == 0);

    // Direct2D paint_once verification for drawImagePart & drawImagePartSdf
    wchar_t dll_path[32768]{};
    CHECK(GetModuleFileNameW(module, dll_path, static_cast<DWORD>(std::size(dll_path))) > 0);
    const auto dir = std::filesystem::path(dll_path).parent_path();
    const auto atlas_bmp = dir / "test_part_0200.bmp";
    const auto sdf_bmp = dir / "test_sdf_0200.bmp";
    // 4x2 atlas: left 2x2 is pure red, right 2x2 is pure blue
    write_test_bmp(atlas_bmp, 4, 2, {
        0xFF0000FFu, 0xFF0000FFu, 0x0000FFFFu, 0x0000FFFFu,
        0xFF0000FFu, 0xFF0000FFu, 0x0000FFFFu, 0x0000FFFFu,
    });
    // 4x4 SDF: center 2x2 inside (value 255), outer border outside (value 0)
    write_test_bmp(sdf_bmp, 4, 4, {
        0x000000FFu, 0x000000FFu, 0x000000FFu, 0x000000FFu,
        0x000000FFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0x000000FFu,
        0x000000FFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0x000000FFu,
        0x000000FFu, 0x000000FFu, 0x000000FFu, 0x000000FFu,
    });
    {
        using Cmd = vise::compat::CompatOverlayState::DrawCommand;
        using Kind = vise::compat::CompatOverlayState::CommandKind;
        std::vector<Cmd> cmds;
        Cmd part{};
        part.kind = Kind::image_part;
        part.text = atlas_bmp.string();
        part.src_x = 2.0f; part.src_y = 0.0f; part.src_w = 2.0f; part.src_h = 2.0f; // right blue half
        part.x = 0.0f; part.y = 0.0f; part.w = 0.5f; part.h = 0.5f;
        part.rgba = 0xFFFFFFFFu;
        cmds.push_back(part);

        Cmd sdf{};
        sdf.kind = Kind::image_part_sdf;
        sdf.text = sdf_bmp.string();
        sdf.src_x = 0.0f; sdf.src_y = 0.0f; sdf.src_w = 4.0f; sdf.src_h = 4.0f;
        sdf.x = 0.5f; sdf.y = 0.0f; sdf.w = 0.5f; sdf.h = 1.0f;
        sdf.rgba = 0x00FF00FFu; // opaque green
        sdf.sdf_spread = 2.0f;
        cmds.push_back(sdf);

        std::vector<uint8_t> rgba;
        CHECK(vise::compat::ViceHookRaster::paint_once(cmds, 32u, 32u, rgba));
        CHECK(rgba.size() == 32u * 32u * 4u);
        // Sample (4, 4): should be blue from right half of atlas_bmp
        const size_t p_blue = (4u * 32u + 4u) * 4u;
        CHECK(rgba[p_blue + 0] < 10u && rgba[p_blue + 1] < 10u && rgba[p_blue + 2] > 240u && rgba[p_blue + 3] > 240u);
        // Sample center of SDF quad (24, 16): should be bright green
        const size_t p_sdf_in = (16u * 32u + 24u) * 4u;
        CHECK(rgba[p_sdf_in + 1] > 200u && rgba[p_sdf_in + 3] > 200u);
        // Sample corner of SDF quad (16, 0): should be transparent
        const size_t p_sdf_out = (0u * 32u + 16u) * 4u;
        CHECK(rgba[p_sdf_out + 3] < 32u);
    }
    // Also exercise exported drawImagePart / drawImagePartSdf against live texture table
    const int atlas_tex = createTexture(atlas_bmp.string().c_str());
    CHECK(atlas_tex > 0);
    drawImagePart(atlas_tex, 2.0f, 0.0f, 2.0f, 2.0f, 0.1f, 0.1f, 0.2f, 0.0f, 1.0f);
    drawImagePartSdf(atlas_tex, 0.0f, 0.0f, 2.0f, 2.0f, 0.3f, 0.1f, 0.2f, 0.2f, 0xFFFFFFFFu, 4.0f);
    releaseTexture(atlas_tex);
    std::filesystem::remove(atlas_bmp);
    std::filesystem::remove(sdf_bmp);

    // Live-wired host session testing all script-thread 0.18-0.20 exports
    Probe020 p;
    g_probe = &p;
    p.tc_vars[0x1111u] = 0.75f;
    p.pose_api.size = sizeof(p.pose_api);
    p.pose_api.ctx = &p;
    p.pose_api.set_override = [](void* ctx, uint64_t ped, uint64_t owner,
                                 const vise_anim_pose_override_v1* ov) noexcept -> vise_status_t {
        auto& pr = *static_cast<Probe020*>(ctx);
        for (auto& e : pr.pose_overrides) {
            if (e.ped == ped && e.bone == ov->bone) {
                e.owner = owner; e.flags = ov->flags;
                e.qx = ov->rot_x; e.qy = ov->rot_y; e.qz = ov->rot_z; e.qw = ov->rot_w;
                return VISE_OK;
            }
        }
        pr.pose_overrides.push_back({ped, owner, ov->bone, ov->flags, ov->rot_x, ov->rot_y, ov->rot_z, ov->rot_w});
        return VISE_OK;
    };
    p.pose_api.clear_ped = [](void* ctx, uint64_t ped) noexcept -> vise_status_t {
        auto& pr = *static_cast<Probe020*>(ctx);
        ++pr.pose_clear_ped_calls;
        std::erase_if(pr.pose_overrides, [ped](const PoseRecord& r) { return r.ped == ped; });
        return VISE_OK;
    };
    p.pose_api.clear_owner = [](void* ctx, uint64_t owner) noexcept -> vise_status_t {
        auto& pr = *static_cast<Probe020*>(ctx);
        ++pr.pose_clear_owner_calls;
        std::erase_if(pr.pose_overrides, [owner](const PoseRecord& r) { return r.owner == owner; });
        return VISE_OK;
    };
    p.pose_api.is_hook_active = [](void*) noexcept -> int32_t { return 1; };

    // Populate mock texture dictionaries
    const auto hash_name = [](const char* name) -> uint64_t {
        uint64_t h = 14695981039346656037ull;
        for (const unsigned char* s = reinterpret_cast<const unsigned char*>(name); *s; ++s)
            h = (h ^ *s) * 1099511628211ull;
        return h ? h : 1u;
    };
    p.loaded_dicts[hash_name("loading_dict")] = false;
    p.loaded_dicts[hash_name("ready_dict")] = true;

    using vise::core::NativeCallContext;
    CHECK(p.natives.register_native(
              vise::core::timecycle_var_get_native_hash,
              [](void* ctx, NativeCallContext& c) noexcept -> vise_status_t {
                  auto& pr = *static_cast<Probe020*>(ctx);
                  const auto it = pr.tc_vars.find(static_cast<uint32_t>(c.arg_u64(0)));
                  const float v = it == pr.tc_vars.end() ? std::numeric_limits<float>::quiet_NaN() : it->second;
                  c.set_return_u64(f32_bits(v));
                  return VISE_OK;
              },
              &p) == VISE_OK);
    CHECK(p.natives.register_native(
              vise::core::timecycle_var_set_native_hash,
              [](void* ctx, NativeCallContext& c) noexcept -> vise_status_t {
                  auto& pr = *static_cast<Probe020*>(ctx);
                  pr.tc_vars[static_cast<uint32_t>(c.arg_u64(0))] = bits_f32(static_cast<uint32_t>(c.arg_u64(1)));
                  c.set_return_u64(1u);
                  return VISE_OK;
              },
              &p) == VISE_OK);
    CHECK(p.natives.register_native(
              vise::core::timecycle_var_clear_native_hash,
              [](void* ctx, NativeCallContext& c) noexcept -> vise_status_t {
                  auto& pr = *static_cast<Probe020*>(ctx);
                  c.set_return_u64(pr.tc_vars.erase(static_cast<uint32_t>(c.arg_u64(0))) ? 1u : 0u);
                  return VISE_OK;
              },
              &p) == VISE_OK);
    CHECK(p.natives.register_native(
              vise::natives::PED::GET_PED_BONE_INDEX,
              [](void*, NativeCallContext& c) noexcept -> vise_status_t {
                  const int tag = static_cast<int>(c.arg_u64(2));
                  int idx = -1;
                  if (tag == 21030) idx = 42;
                  else if (tag == 21031) idx = 43;
                  c.set_return_i32(idx);
                  return VISE_OK;
              },
              &p) == VISE_OK);
    CHECK(p.natives.register_native(
              vise::natives::INVENTORY::_INVENTORY_GET_INVENTORY_ID_FROM_PED,
              [](void*, NativeCallContext& c) noexcept -> vise_status_t {
                  c.set_return_i32(c.arg_u64(0) == 0x1001u ? 7 : 0);
                  return VISE_OK;
              },
              &p) == VISE_OK);
    CHECK(p.natives.register_native(
              vise::natives::INVENTORY::_INVENTORY_GET_ITEM_QUANTITY_WITH_ITEMID,
              [](void*, NativeCallContext& c) noexcept -> vise_status_t {
                  const uint32_t item = static_cast<uint32_t>(c.arg_u64(1));
                  c.set_return_u64(item == 0xAAA1u ? 5u : 0u);
                  return VISE_OK;
              },
              &p) == VISE_OK);
    CHECK(p.natives.register_native(
              vise::core::wardrobe_has_item_native_hash,
              [](void*, NativeCallContext& c) noexcept -> vise_status_t {
                  c.set_return_u64(static_cast<uint32_t>(c.arg_u64(2)) == 0xBBB2u ? 1u : 0u);
                  return VISE_OK;
              },
              &p) == VISE_OK);
    CHECK(p.natives.register_native(
              vise::core::cash_native_hash,
              [](void* ctx, NativeCallContext& c) noexcept -> vise_status_t {
                  auto& pr = *static_cast<Probe020*>(ctx);
                  const uint32_t bucket = static_cast<uint32_t>(c.arg_u64(0));
                  const int64_t delta = static_cast<int64_t>(c.arg_u64(1));
                  int64_t* target = bucket == 0x96F2DE61u ? &pr.wallet
                                  : bucket == 0xA1768710u ? &pr.stash : nullptr;
                  if (!target) {
                      c.set_return_u64(static_cast<uint64_t>(-1));
                      return VISE_OK;
                  }
                  *target += delta;
                  c.set_return_u64(static_cast<uint64_t>(*target));
                  return VISE_OK;
              },
              &p) == VISE_OK);
    CHECK(p.natives.register_native(
              vise::core::bank_balance_native_hash,
              [](void* ctx, NativeCallContext& c) noexcept -> vise_status_t {
                  c.set_return_u64(static_cast<uint64_t>(static_cast<Probe020*>(ctx)->bank));
                  return VISE_OK;
              },
              &p) == VISE_OK);
    CHECK(p.natives.register_native(
              vise::core::bank_credit_native_hash,
              [](void* ctx, NativeCallContext& c) noexcept -> vise_status_t {
                  auto& pr = *static_cast<Probe020*>(ctx);
                  const int64_t amt = static_cast<int64_t>(c.arg_u64(0));
                  pr.last_bank_credit = amt;
                  pr.bank += amt;
                  c.set_return_u64(static_cast<uint64_t>(amt));
                  return VISE_OK;
              },
              &p) == VISE_OK);

    vise::offline::Core core(nullptr, nullptr, true);
    core.set_native_registry(&p.natives);
    vise_vh_compat_services_v1 services{};
    services.size = sizeof(services);
    services.live_game = 1;
    services.ctx = &p;
    services.get_gameui_api = mock_gameui;
    services.get_anim_pose_api = mock_anim_pose;

    vise::compat::ViceHookHostAttachment attachment(core);
    CHECK(attachment.attach_from_path(dll_path, &services));

    // Verify dynamic feature probes now report 1
    CHECK(getHookFeature("timecycleVarGet") == 1);
    CHECK(getHookFeature("timecycleVarSet") == 1);
    CHECK(getHookFeature("timecycleVarClear") == 1);
    CHECK(getHookFeature("pedBoneRotationSet") == 1);
    CHECK(getHookFeature("pedBoneRotationClear") == 1);
    CHECK(getHookFeature("itemCount") == 1);
    CHECK(getHookFeature("pictureDictionaryLoad") == 1);
    CHECK(getHookFeature("uiPictureSwap") == 1);
    CHECK(getHookFeature("uiPictureRestore") == 1);
    CHECK(getHookFeature("moneyGet") == 1);
    CHECK(getHookFeature("moneyAdd") == 1);

    scriptRegister(modA, script_020);
    CHECK(core.dispatch(0.016) == VISE_OK);
    CHECK(p.script_ok);

    // Unload modA -> verifies cleanup of timecycle overrides, bone overrides, held dicts, UI swaps, and input claims
    CHECK(attachment.control().before_unload != nullptr);
    attachment.control().before_unload(modA);
    CHECK(p.pose_clear_owner_calls == 1 && p.pose_overrides.empty());
    CHECK(p.picture_binds.empty());
    CHECK(!p.released_dicts.empty());
    CHECK(inputConflicts(claim1, buf, sizeof(buf)) == -1);
    CHECK(inputConflicts(claim3, buf, sizeof(buf)) == -1);

    attachment.detach();
    std::puts("ViceHook 0.20.0 exports and offline behavior: ok");
    return 0;
}
