/* Game-owned descriptions of the optional frame-record tail. */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>

typedef enum GameFrameValueType {
    GAME_FRAME_U8, GAME_FRAME_S8, GAME_FRAME_U16, GAME_FRAME_S16,
    GAME_FRAME_U32, GAME_FRAME_S32
} GameFrameValueType;

enum {
    GAME_FRAME_DETAIL = 1,
    GAME_FRAME_HISTORY = 2,
    GAME_FRAME_RANGE = 4
};

typedef struct GameFrameField {
    const char *name;             /* JSON member in the selected views */
    const char *query;            /* optional get_timeseries alias */
    uint16_t offset;              /* native scalar in game_data[256] */
    uint8_t type;                 /* GameFrameValueType */
    uint8_t views;
} GameFrameField;

static inline int game_frame_read(const GameFrameField *field,
                                  const uint8_t data[256], int64_t *value)
{
    if (!field || !data || !value) return 0;
    size_t size;
    switch (field->type) {
    case GAME_FRAME_U8: case GAME_FRAME_S8: size = 1; break;
    case GAME_FRAME_U16: case GAME_FRAME_S16: size = 2; break;
    case GAME_FRAME_U32: case GAME_FRAME_S32: size = 4; break;
    default: return 0;
    }
    if ((size_t)field->offset + size > 256) return 0;
    switch (field->type) {
    case GAME_FRAME_U8: { uint8_t v; memcpy(&v,data+field->offset,1); *value=v; break; }
    case GAME_FRAME_S8: { int8_t v; memcpy(&v,data+field->offset,1); *value=v; break; }
    case GAME_FRAME_U16: { uint16_t v; memcpy(&v,data+field->offset,2); *value=v; break; }
    case GAME_FRAME_S16: { int16_t v; memcpy(&v,data+field->offset,2); *value=v; break; }
    case GAME_FRAME_U32: { uint32_t v; memcpy(&v,data+field->offset,4); *value=v; break; }
    case GAME_FRAME_S32: { int32_t v; memcpy(&v,data+field->offset,4); *value=v; break; }
    default: return 0;
    }
    return 1;
}
