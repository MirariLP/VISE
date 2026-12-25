#include <vise/compat/vicehook_v030.h>
#include <stddef.h>

_Static_assert(sizeof(VhPhoneReminder) == 16 && offsetof(VhPhoneReminder, kind) == 12, "Reminder layout");
_Static_assert(VH_SCENE_BOOL == 1 && VH_SCENE_INT == 2 && VH_SCENE_FLOAT == 3 && VH_SCENE_HASH == 4, "Scene kinds");
_Static_assert(VH_REMINDER_TEXT == 1 && VH_REMINDER_SOCIAL == 2 && VH_REMINDER_NEWS == 3, "Reminder kinds");
_Static_assert(VH_PHONE_TILE_BADGE == 1, "VH_PHONE_TILE_BADGE value");
_Static_assert(sizeof(VhPhoneThread) == 16u, "VhPhoneThread ABI layout");
_Static_assert(offsetof(VhPhoneThread, messages) == 4u, "VhPhoneThread::messages offset");
_Static_assert(offsetof(VhPhoneThread, newest) == 8u, "VhPhoneThread::newest offset");
_Static_assert(offsetof(VhPhoneThread, unread) == 12u, "VhPhoneThread::unread offset");
_Static_assert(sizeof(VhPauseRowInfo) == 20u, "VhPauseRowInfo ABI layout");
_Static_assert(offsetof(VhPauseRowInfo, inList) == 4u, "VhPauseRowInfo::inList offset");
_Static_assert(offsetof(VhPauseRowInfo, focused) == 8u, "VhPauseRowInfo::focused offset");
_Static_assert(offsetof(VhPauseRowInfo, opened) == 12u, "VhPauseRowInfo::opened offset");
_Static_assert(offsetof(VhPauseRowInfo, pageOpen) == 16u, "VhPauseRowInfo::pageOpen offset");
_Static_assert(VH_STREAM_CLIP_DICTIONARY == 67u, "VH_STREAM_CLIP_DICTIONARY ABI value");
_Static_assert(sizeof(VhAtlasPlace) == 28u, "VhAtlasPlace ABI layout");
_Static_assert(offsetof(VhAtlasPlace, originX) == 16u, "VhAtlasPlace::originX offset");
_Static_assert(offsetof(VhAtlasPlace, advance) == 24u, "VhAtlasPlace::advance offset");
_Static_assert(sizeof(VhStreamFile) == 280u, "VhStreamFile ABI layout");
_Static_assert(offsetof(VhStreamFile, hash) == 256u, "VhStreamFile::hash offset");
_Static_assert(offsetof(VhStreamFile, type) == 260u, "VhStreamFile::type offset");
_Static_assert(offsetof(VhStreamFile, key) == 264u, "VhStreamFile::key offset");
_Static_assert(offsetof(VhStreamFile, index) == 272u, "VhStreamFile::index offset");
_Static_assert(offsetof(VhStreamFile, flags) == 276u, "VhStreamFile::flags offset");

int vise_vicehook_0200_c11_check(void)
{
    return VH_STREAM_CLIP_DICTIONARY == 67u && sizeof(VhAtlasPlace) == 28u && sizeof(VhStreamFile) == 280u;
}
