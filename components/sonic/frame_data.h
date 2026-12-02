/* Shared diagnostic frame format for opted-in Sonic-family adapters.
 * Each title fills these fields from its own game state. This component
 * describes host records only; it has no guest addresses or game hooks. */
#pragma once
#include <stdint.h>
#include "game_frame_data.h"

#define SONIC_FRAME_DATA_VERSION 2

typedef struct SonicFrameData {
    uint32_t version;
    uint8_t game_mode;
    uint8_t vblank_flag;
    uint8_t joy_held;
    uint8_t joy_press;
    uint16_t scroll_x;
    uint16_t sonic_x;
    uint16_t sonic_y;
    int16_t sonic_xvel;
    int16_t sonic_yvel;
    int16_t sonic_inertia;
    uint8_t sonic_routine;
    uint8_t sonic_status;
    uint8_t sonic_angle;
    uint8_t sonic_obj_id;
    uint8_t _pad;
    uint32_t internal_frame_ctr;
} SonicFrameData;

#if defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
_Static_assert(sizeof(SonicFrameData) <= 256,
               "SonicFrameData must fit in FrameRecord.game_data[256]");
#endif

enum { SONIC_FRAME_FIELD_COUNT = 17 };
extern const GameFrameField sonic_frame_fields[SONIC_FRAME_FIELD_COUNT];
