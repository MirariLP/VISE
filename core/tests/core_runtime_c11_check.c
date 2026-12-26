#include <vise/core_runtime.h>

int vise_core_runtime_c11_header_check(void)
{
    vise_core_status_info_t info;
    vise_external_hud_cmd_v1_t cmd;
    vise_external_hud_poll_v1_t poll;
    info.size = VISE_CORE_STATUS_INFO_V1_SIZE;
    info.state = VISE_CORE_STOPPED;
    cmd.kind = VISE_EXT_HUD_CMD_RECT;
    poll.size = (uint32_t)sizeof(poll);
    poll.flags = VISE_EXT_HUD_POLL_CAPTURE;
    return (info.size == 24u && info.state == 0 &&
            cmd.kind == VISE_EXT_HUD_CMD_RECT &&
            poll.size == (uint32_t)sizeof(vise_external_hud_poll_v1_t)) ? 1 : 0;
}
