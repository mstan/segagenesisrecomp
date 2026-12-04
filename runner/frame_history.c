#include "frame_history.h"
#include <string.h>

FrameRecord genesis_frame_history[FRAME_HISTORY_CAP];
uint32_t genesis_frame_history_count;
FrameRecord *genesis_frame_history_begin(uint32_t frame)
{
    FrameRecord *record = &genesis_frame_history[frame % FRAME_HISTORY_CAP];
    memset(record, 0, sizeof *record);
    record->frame = frame;
    record->verify_pass = -1;
    genesis_frame_history_count = frame + 1;
    return record;
}
const FrameRecord *genesis_frame_history_lookup(uint32_t frame)
{
    uint32_t count = genesis_frame_history_count;
    uint32_t oldest = count > FRAME_HISTORY_CAP ? count - FRAME_HISTORY_CAP : 0;
    if (!count || frame < oldest || frame >= count) return NULL;
    const FrameRecord *record = &genesis_frame_history[frame % FRAME_HISTORY_CAP];
    return record->frame == frame ? record : NULL;
}
