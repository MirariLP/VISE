#include <vicehook/main.h>
#include <vise/compat/vicehook_v010.h>

#include <cstddef>
#include <cstdio>
#include <iterator>

#ifdef _WIN32

// VISE's ViceHook 0.14.2 surface is ordinals 1..82 in compat/vicehook/vicehook.def.
// Those ordinals are never renumbered. ViceHook 0.15.0 appends createFont,
// getTextWidthFont, getImageInfo, and drawImageFrame at 83..86. The
// 0.16.0 and 0.17.0 additions follow them without renumbering this list.

namespace {

int fail(const char* message)
{
    std::fprintf(stderr, "vicehook_0142_parity FAIL: %s\n", message);
    return 1;
}

#define CHECK(cond)                                      \
    do {                                                 \
        if (!(cond)) {                                   \
            return fail(#cond);                         \
        }                                                \
    } while (0)

constexpr const char* kSurface0142[] = {
    "addStoryCash",
    "blockGameInput",
    "createTexture",
    "drawImage",
    "drawRect",
    "drawText",
    "flowRun",
    "getGameBase",
    "getGameVersion",
    "getHookVersion",
    "getPadState",
    "giveWeapon",
    "keyboardHandlerRegister",
    "keyboardHandlerUnregister",
    "logLine",
    "nativeCall",
    "nativeExists",
    "nativeInit",
    "nativePush64",
    "scriptRegister",
    "scriptRegisterAdditionalThread",
    "scriptUnregister",
    "scriptWait",
    "showNotification",
    "spawnObject",
    "spawnPed",
    "spawnVehicle",
    "vise_compat_vicehook_get_stats",
    "vise_compat_vicehook_init",
    "vise_compat_vicehook_set_native_exists",
    "vise_compat_vicehook_shutdown",
    "addVehiclePart",
    "autosaveRunning",
    "blockGameKey",
    "dropHeldSaves",
    "gameInView",
    "gameStoryKnown",
    "getGameBuildName",
    "getHookBuild",
    "getHookKey",
    "getLayerName",
    "getLogPath",
    "getNativeCount",
    "getPatterns",
    "getPluginCount",
    "getPluginInfo",
    "getVehicleParts",
    "holdGameSaves",
    "pluginsReload",
    "removeVehiclePart",
    "requestPluginReload",
    "setHookKey",
    "setPerfLog",
    "vise_compat_vicehook_configure",
    "drawTextFont",
    "drawPoly",
    "drawLine",
    "beginMask",
    "endMask",
    "drawImageAdd",
    "preloadTextures",
    "releaseTexture",
    "keyToText",
    "getTextWidth",
    "unloadHandlerRegister",
    "nativeWatch",
    "phoneAppAdd",
    "phoneAppRemove",
    "phoneAppShown",
    "mapMarkerAdd",
    "mapMarkerAddForEntity",
    "mapMarkerMove",
    "mapMarkerRemove",
    "mapMarkerName",
    "getFlowState",
    "setFlowRunning",
    "getFlowActiveNodes",
    "createTextureFromPixels",
    "setTexturePixels",
    "getPadKind",
    "getMouseState",
    "getHookFeature",
};

// ViceHook 0.15.0, appended after ordinal 82. Kerosene resolves these by name.
constexpr const char* kSurface0150[] = {
    "createFont",
    "getTextWidthFont",
    "getImageInfo",
    "drawImageFrame",
};

// Later exports are present without renumbering the original ordinals.
constexpr const char* kLaterExports[] = {
    "audioPlay",
    "audioStop",
    "audioPlayAt",
    "audioMove",
    "textLabelSet",
    "textLabelClear",
    "textLabelGet",
    "hudPromptFor",
};

static_assert(std::size(kSurface0142) == 82);
static_assert(std::size(kSurface0150) == 4);
static_assert(std::size(kLaterExports) == 8);
static_assert(VH_BLOCK_MOUSE == 4u);

} // namespace

int test_vicehook_0142_parity()
{
    const HMODULE dll = GetModuleHandleW(L"ViceHook.dll");
    CHECK(dll != nullptr);

    for (std::size_t i = 0; i < std::size(kSurface0142); ++i) {
        const WORD ordinal = static_cast<WORD>(i + 1u);
        const auto by_name = GetProcAddress(dll, kSurface0142[i]);
        const auto by_ordinal = GetProcAddress(dll, MAKEINTRESOURCEA(ordinal));
        CHECK(by_name != nullptr && by_name == by_ordinal);
    }
    for (std::size_t i = 0; i < std::size(kSurface0150); ++i) {
        const WORD ordinal = static_cast<WORD>(83u + i);
        const auto by_name = GetProcAddress(dll, kSurface0150[i]);
        const auto by_ordinal = GetProcAddress(dll, MAKEINTRESOURCEA(ordinal));
        CHECK(by_name != nullptr && by_name == by_ordinal);
    }
    CHECK(GetProcAddress(dll, MAKEINTRESOURCEA(87)) != nullptr);

    for (const char* name : kLaterExports) {
        CHECK(GetProcAddress(dll, name) != nullptr);
    }

    // The current version covers all appended ABI additions.
    CHECK(getHookVersion() == 0x002200u);
#ifdef VH_BLOCK_MOUSE_POINTER
#error VH_BLOCK_MOUSE_POINTER is a ViceHook 0.15 flag and is not part of the 0.14.2 surface
#endif

    // Ready exports answer 1, including the 0.15.0 font and GIF names. The
    // HUD availability depends on the active game UI backend.
    CHECK(getHookFeature("drawTextFont") == 1);
    CHECK(getHookFeature("drawPoly") == 1);
    CHECK(getHookFeature("beginMask") == 1);
    CHECK(getHookFeature("createTextureFromPixels") == 1);
    CHECK(getHookFeature("setTexturePixels") == 1);
    CHECK(getHookFeature("getTextWidth") == 1);
    CHECK(getHookFeature("audioPlay") == 1);
    CHECK(getHookFeature("audioStop") == 1);
    CHECK(getHookFeature("audioMove") == 1);
    CHECK(getHookFeature("hudPromptFor") == 0);
    CHECK(getHookFeature("createFont") == 1);
    CHECK(getHookFeature("getTextWidthFont") == 1);
    CHECK(getHookFeature("getImageInfo") == 1);
    CHECK(getHookFeature("drawImageFrame") == 1);
    CHECK(getHookFeature("textLabelSet") == 1);
    CHECK(getHookFeature(nullptr) == -1);

    return 0;
}

#endif
