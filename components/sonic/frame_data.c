#include "sonic/frame_data.h"
#include <stddef.h>

#define FIELD(name,query,member,type,views) \
    {name,query,(uint16_t)offsetof(SonicFrameData,member),type,views}
#define DETAIL GAME_FRAME_DETAIL
#define HISTORY GAME_FRAME_HISTORY
#define RANGE GAME_FRAME_RANGE
const GameFrameField sonic_frame_fields[SONIC_FRAME_FIELD_COUNT] = {
    FIELD("version",NULL,version,GAME_FRAME_U32,DETAIL),
    FIELD("game_mode","game_mode",game_mode,GAME_FRAME_U8,DETAIL|HISTORY|RANGE),
    FIELD("vblank_flag",NULL,vblank_flag,GAME_FRAME_U8,DETAIL),
    FIELD("joy_held",NULL,joy_held,GAME_FRAME_U8,DETAIL|HISTORY),
    FIELD("joy_press",NULL,joy_press,GAME_FRAME_U8,DETAIL|HISTORY),
    FIELD("scroll_x","scroll_x",scroll_x,GAME_FRAME_U16,DETAIL|RANGE),
    FIELD("x","sonic.x",sonic_x,GAME_FRAME_U16,DETAIL|HISTORY),
    FIELD("y","sonic.y",sonic_y,GAME_FRAME_U16,DETAIL|HISTORY),
    FIELD("xvel","sonic.xvel",sonic_xvel,GAME_FRAME_S16,DETAIL|HISTORY),
    FIELD("yvel","sonic.yvel",sonic_yvel,GAME_FRAME_S16,DETAIL|HISTORY|RANGE),
    FIELD("inertia",NULL,sonic_inertia,GAME_FRAME_S16,DETAIL|HISTORY),
    FIELD("routine","sonic.routine",sonic_routine,GAME_FRAME_U8,DETAIL|HISTORY|RANGE),
    FIELD("status",NULL,sonic_status,GAME_FRAME_U8,DETAIL|HISTORY),
    FIELD("angle",NULL,sonic_angle,GAME_FRAME_U8,DETAIL|HISTORY),
    FIELD("obj_id",NULL,sonic_obj_id,GAME_FRAME_U8,DETAIL),
    FIELD("internal_frame","internal_frame",internal_frame_ctr,GAME_FRAME_U32,DETAIL),
    FIELD("joy",NULL,joy_held,GAME_FRAME_U8,RANGE)
};
#undef RANGE
#undef HISTORY
#undef DETAIL
#undef FIELD
