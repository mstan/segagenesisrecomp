#pragma once
#include "frame_record.h"

/* One development-ring store shared by the Genesis and companion machines.
 * Machine adapters fill FrameRecord's common fields and their own data tail. */
extern FrameRecord genesis_frame_history[FRAME_HISTORY_CAP];
extern uint32_t genesis_frame_history_count;
FrameRecord *genesis_frame_history_begin(uint32_t frame);
const FrameRecord *genesis_frame_history_lookup(uint32_t frame);
