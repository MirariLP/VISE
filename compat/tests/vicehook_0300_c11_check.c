#include <vise/compat/vicehook_v030.h>
#include <stddef.h>

_Static_assert(VH_PLUGIN_NEEDS == 0x20564802u, "VH_PLUGIN_NEEDS ABI constant");
_Static_assert(VH_PEDAL_GAS == 0, "VH_PEDAL_GAS ABI constant");
_Static_assert(VH_PEDAL_BRAKE == 1, "VH_PEDAL_BRAKE ABI constant");

/* Strict C11 prototype verification for all 10 Wave 3 ViceHook 0.30.0 exports.
 * _Generic controlling expressions are unevaluated, so every signature is
 * checked against sdk/compat/vicehook/main.h without emitting DLL imports. */
typedef BOOL (*vh_plate_get_fn)(Vehicle, char*, int);
typedef BOOL (*vh_plate_set_fn)(Vehicle, const char*);
typedef void (*vh_draw_game_text_fn)(const char*, const char*, float, float, float, float, int);
typedef int  (*vh_plugin_needs_fn)(int, char*, int);
typedef BOOL (*vh_support_bundle_fn)(char*, int);
typedef BOOL (*vh_paint_nearest_fn)(int, uint32_t, uint32_t*, uint32_t*, float*);
typedef BOOL (*vh_vehicle_paint_nearest_fn)(Vehicle, int, uint32_t, uint32_t*, uint32_t*, float*);
typedef int  (*vh_camera_view_mode_fn)(void);
typedef BOOL (*vh_camera_view_mode_set_fn)(int);
typedef BOOL (*vh_vehicle_pedal_fn)(Ped, int, float, int);

_Static_assert(_Generic((&vehiclePlateGet), vh_plate_get_fn: 1, default: 0),
               "vehiclePlateGet C11 signature mismatch");
_Static_assert(_Generic((&vehiclePlateSet), vh_plate_set_fn: 1, default: 0),
               "vehiclePlateSet C11 signature mismatch");
_Static_assert(_Generic((&drawGameText), vh_draw_game_text_fn: 1, default: 0),
               "drawGameText C11 signature mismatch");
_Static_assert(_Generic((&getPluginNeeds), vh_plugin_needs_fn: 1, default: 0),
               "getPluginNeeds C11 signature mismatch");
_Static_assert(_Generic((&supportBundle), vh_support_bundle_fn: 1, default: 0),
               "supportBundle C11 signature mismatch");
_Static_assert(_Generic((&paintNearest), vh_paint_nearest_fn: 1, default: 0),
               "paintNearest C11 signature mismatch");
_Static_assert(_Generic((&vehiclePaintNearest), vh_vehicle_paint_nearest_fn: 1, default: 0),
               "vehiclePaintNearest C11 signature mismatch");
_Static_assert(_Generic((&cameraViewMode), vh_camera_view_mode_fn: 1, default: 0),
               "cameraViewMode C11 signature mismatch");
_Static_assert(_Generic((&cameraViewModeSet), vh_camera_view_mode_set_fn: 1, default: 0),
               "cameraViewModeSet C11 signature mismatch");
_Static_assert(_Generic((&vehiclePedal), vh_vehicle_pedal_fn: 1, default: 0),
               "vehiclePedal C11 signature mismatch");

int vise_vicehook_0300_c11_check(void)
{
    return VH_PLUGIN_NEEDS == 0x20564802u && VH_PEDAL_GAS == 0 && VH_PEDAL_BRAKE == 1;
}
