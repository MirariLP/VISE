#include <vise/compat/vicehook_v030.h>
#include <stddef.h>

/* Strict C11 layout and constant verification for ViceHook 0.34.0-compat additions. */
_Static_assert(sizeof(VhRayHit) == 48, "VhRayHit ABI size");
_Static_assert(offsetof(VhRayHit, pos) == 0, "VhRayHit::pos offset");
_Static_assert(offsetof(VhRayHit, normal) == 16, "VhRayHit::normal offset");
_Static_assert(offsetof(VhRayHit, entity) == 32, "VhRayHit::entity offset");

_Static_assert(sizeof(VhBonePose) == 48, "VhBonePose ABI size");
_Static_assert(offsetof(VhBonePose, tag) == 0, "VhBonePose::tag offset");
_Static_assert(offsetof(VhBonePose, flags) == 4, "VhBonePose::flags offset");
_Static_assert(offsetof(VhBonePose, rot) == 8, "VhBonePose::rot offset");
_Static_assert(offsetof(VhBonePose, pos) == 20, "VhBonePose::pos offset");
_Static_assert(offsetof(VhBonePose, scale) == 32, "VhBonePose::scale offset");
_Static_assert(offsetof(VhBonePose, result) == 44, "VhBonePose::result offset");

_Static_assert(VH_PADMASK_LT == 0x10000u, "VH_PADMASK_LT");
_Static_assert(VH_PADMASK_RT == 0x20000u, "VH_PADMASK_RT");
_Static_assert(VH_PADMASK_LEFT_STICK == 0x40000u, "VH_PADMASK_LEFT_STICK");
_Static_assert(VH_PADMASK_RIGHT_STICK == 0x80000u, "VH_PADMASK_RIGHT_STICK");

_Static_assert(VH_RAY_ALL == -1, "VH_RAY_ALL");
_Static_assert(VH_RAY_GLASS_STOPS == 4, "VH_RAY_GLASS_STOPS");
_Static_assert(VH_RAY_THROUGH_GLASS == 7, "VH_RAY_THROUGH_GLASS");

_Static_assert(VH_BONE_ROTATION == 1, "VH_BONE_ROTATION");
_Static_assert(VH_BONE_TRANSFORM == 2, "VH_BONE_TRANSFORM");
_Static_assert(VH_BONE_CLEAR == 4, "VH_BONE_CLEAR");

_Static_assert(VH_STATE_LOADING == 1u, "VH_STATE_LOADING");
_Static_assert(VH_STATE_FADED_OUT == 2u, "VH_STATE_FADED_OUT");
_Static_assert(VH_STATE_FADING == 4u, "VH_STATE_FADING");
_Static_assert(VH_STATE_MAP == 8u, "VH_STATE_MAP");
_Static_assert(VH_STATE_PAUSE_MENU == 16u, "VH_STATE_PAUSE_MENU");
_Static_assert(VH_STATE_PAUSED == 32u, "VH_STATE_PAUSED");
_Static_assert(VH_STATE_SWITCHING == 64u, "VH_STATE_SWITCHING");
_Static_assert(VH_STATE_CUTSCENE == 128u, "VH_STATE_CUTSCENE");
_Static_assert(VH_STATE_DEAD == 256u, "VH_STATE_DEAD");
_Static_assert(VH_STATE_SHOP_MENU == 512u, "VH_STATE_SHOP_MENU");
_Static_assert(VH_STATE_PHONE == 1024u, "VH_STATE_PHONE");
_Static_assert(VH_STATE_MENU == 2048u, "VH_STATE_MENU");
_Static_assert(VH_STATE_NOT_READY == 0x80000000u, "VH_STATE_NOT_READY");

_Static_assert(VH_PLUGIN_SET_ASIDE == 0x20564803u, "VH_PLUGIN_SET_ASIDE");
_Static_assert(VH_PLUGIN_HELD == 0x20564804u, "VH_PLUGIN_HELD");

_Static_assert(VH_SAVES_OFF == -1, "VH_SAVES_OFF");
_Static_assert(VH_SAVES_IDLE == 0, "VH_SAVES_IDLE");
_Static_assert(VH_SAVES_BUSY == 1, "VH_SAVES_BUSY");
_Static_assert(VH_SAVES_PENDING == 2, "VH_SAVES_PENDING");
_Static_assert(VH_SAVES_FINISHING == 3, "VH_SAVES_FINISHING");
_Static_assert(VH_SAVES_ASKING == 4, "VH_SAVES_ASKING");

/* Strict C11 prototype verification for all 32 new ViceHook 0.34.0-compat exports. */
typedef int      (*vh_capture_screen_fn)(const char*, BOOL);
typedef int      (*vh_capture_screen_state_fn)(int);
typedef float    (*vh_get_text_height_fn)(const char*, float, int);
typedef BOOL     (*vh_key_is_down_fn)(int);
typedef BOOL     (*vh_hold_gamepad_fn)(HMODULE, const char*, uint32_t);
typedef BOOL     (*vh_world_to_screen_fn)(const Vector3*, float*, float*);
typedef int      (*vh_world_get_near_fn)(int, const Vector3*, float, Entity*, int);
typedef int      (*vh_raycast_fn)(const Vector3*, const Vector3*, int, Entity, int, VhRayHit*);
typedef int      (*vh_ped_bones_set_fn)(Ped, VhBonePose*, int, int);
typedef uint32_t (*vh_game_state_fn)(uint32_t*);
typedef int      (*vh_cfg_get_int_fn)(const char*, const char*, int);
typedef float    (*vh_cfg_get_float_fn)(const char*, const char*, float);
typedef BOOL     (*vh_cfg_get_bool_fn)(const char*, const char*, BOOL);
typedef int      (*vh_cfg_get_str_fn)(const char*, const char*, const char*, char*, int);
typedef BOOL     (*vh_cfg_set_fn)(const char*, const char*, const char*);
typedef int      (*vh_cfg_version_fn)(void);
typedef BOOL     (*vh_mod_log_fn)(const char*);
typedef int      (*vh_cfg_get_str_in_fn)(const char*, const char*, const char*, const char*, char*, int);
typedef BOOL     (*vh_cfg_set_in_fn)(const char*, const char*, const char*, const char*);
typedef int      (*vh_cfg_version_in_fn)(const char*);
typedef BOOL     (*vh_mod_log_in_fn)(const char*, const char*);
typedef BOOL     (*vh_phone_app_badge_fn)(uint32_t, BOOL);
typedef int      (*vh_get_mod_aside_fn)(const char*, char*, int);
typedef int      (*vh_turn_plugin_on_fn)(const char*);
typedef BOOL     (*vh_hold_pause_save_fn)(DWORD, const char*);
typedef int      (*vh_pause_saves_refused_fn)(void);
typedef int      (*vh_saves_state_fn)(void);
typedef int      (*vh_saves_info_fn)(char*, int);
typedef int      (*vh_saves_list_fn)(char*, int);
typedef int      (*vh_saves_backup_fn)(void);
typedef int      (*vh_saves_restore_fn)(const char*);
typedef int      (*vh_saves_cancel_fn)(void);

_Static_assert(_Generic((&captureScreen), vh_capture_screen_fn: 1, default: 0), "captureScreen");
_Static_assert(_Generic((&captureScreenState), vh_capture_screen_state_fn: 1, default: 0), "captureScreenState");
_Static_assert(_Generic((&getTextHeight), vh_get_text_height_fn: 1, default: 0), "getTextHeight");
_Static_assert(_Generic((&keyIsDown), vh_key_is_down_fn: 1, default: 0), "keyIsDown");
_Static_assert(_Generic((&holdGamePad), vh_hold_gamepad_fn: 1, default: 0), "holdGamePad");
_Static_assert(_Generic((&worldToScreen), vh_world_to_screen_fn: 1, default: 0), "worldToScreen");
_Static_assert(_Generic((&worldGetNear), vh_world_get_near_fn: 1, default: 0), "worldGetNear");
_Static_assert(_Generic((&raycast), vh_raycast_fn: 1, default: 0), "raycast");
_Static_assert(_Generic((&pedBonesSet), vh_ped_bones_set_fn: 1, default: 0), "pedBonesSet");
_Static_assert(_Generic((&gameState), vh_game_state_fn: 1, default: 0), "gameState");
_Static_assert(_Generic((&configGetInt), vh_cfg_get_int_fn: 1, default: 0), "configGetInt");
_Static_assert(_Generic((&configGetFloat), vh_cfg_get_float_fn: 1, default: 0), "configGetFloat");
_Static_assert(_Generic((&configGetBool), vh_cfg_get_bool_fn: 1, default: 0), "configGetBool");
_Static_assert(_Generic((&configGetString), vh_cfg_get_str_fn: 1, default: 0), "configGetString");
_Static_assert(_Generic((&configSet), vh_cfg_set_fn: 1, default: 0), "configSet");
_Static_assert(_Generic((&configVersion), vh_cfg_version_fn: 1, default: 0), "configVersion");
_Static_assert(_Generic((&modLog), vh_mod_log_fn: 1, default: 0), "modLog");
_Static_assert(_Generic((&configGetStringIn), vh_cfg_get_str_in_fn: 1, default: 0), "configGetStringIn");
_Static_assert(_Generic((&configSetIn), vh_cfg_set_in_fn: 1, default: 0), "configSetIn");
_Static_assert(_Generic((&configVersionIn), vh_cfg_version_in_fn: 1, default: 0), "configVersionIn");
_Static_assert(_Generic((&modLogIn), vh_mod_log_in_fn: 1, default: 0), "modLogIn");
_Static_assert(_Generic((&phoneAppBadge), vh_phone_app_badge_fn: 1, default: 0), "phoneAppBadge");
_Static_assert(_Generic((&getModAside), vh_get_mod_aside_fn: 1, default: 0), "getModAside");
_Static_assert(_Generic((&turnPluginOn), vh_turn_plugin_on_fn: 1, default: 0), "turnPluginOn");
_Static_assert(_Generic((&holdPauseSave), vh_hold_pause_save_fn: 1, default: 0), "holdPauseSave");
_Static_assert(_Generic((&pauseSavesRefused), vh_pause_saves_refused_fn: 1, default: 0), "pauseSavesRefused");
_Static_assert(_Generic((&savesState), vh_saves_state_fn: 1, default: 0), "savesState");
_Static_assert(_Generic((&savesInfo), vh_saves_info_fn: 1, default: 0), "savesInfo");
_Static_assert(_Generic((&savesList), vh_saves_list_fn: 1, default: 0), "savesList");
_Static_assert(_Generic((&savesBackup), vh_saves_backup_fn: 1, default: 0), "savesBackup");
_Static_assert(_Generic((&savesRestore), vh_saves_restore_fn: 1, default: 0), "savesRestore");
_Static_assert(_Generic((&savesCancel), vh_saves_cancel_fn: 1, default: 0), "savesCancel");

int vise_vicehook_0340_c11_check(void)
{
    return sizeof(VhRayHit) == 48 && sizeof(VhBonePose) == 48 && VH_SAVES_ASKING == 4;
}
