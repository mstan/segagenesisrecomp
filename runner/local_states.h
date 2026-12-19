#ifndef GENESIS_LOCAL_STATES_H
#define GENESIS_LOCAL_STATES_H

#include <stdint.h>
#include <stddef.h>

/* Local-only rewind and the visual browser for the existing nine save files.
 * All calls are on the runner thread, at guest frame boundaries. */
void genesis_local_states_configure(const char *save_dir, int enabled,
                                    int depth, int interval);
void genesis_local_states_shutdown(void);
void genesis_local_states_clear(void);
/* Published guest+presentation blobs and allocated thumbnail metadata.
 * Excludes the RB capture ring's single reusable unpublished spare. */
size_t genesis_local_states_history_bytes(void);
/* Rewind snapshots captured since start (path audit). */
uint64_t genesis_local_states_captures(void);
void genesis_local_states_note_frame(const uint32_t *pixels, int stride,
                                     int width, int height);
void genesis_local_states_slot_saved(int slot);
/* Modern saves are accepted before storage completes. Keep their requested
 * preview private until success; failed writes retain the prior slot preview. */
void genesis_local_states_save_started(const char *path);
void genesis_local_states_save_finished(const char *path,int ok);
int  genesis_local_states_open_rewind(void);
int  genesis_local_states_open_menu(void);
int  genesis_local_states_is_open(void); /* 0, 1 rewind, 2 menu */
void genesis_local_states_move(int direction); /* rewind: -1 older; menu: signed slot delta */
/* Local change: the browser opens on the pause menu's STATE SLOT (select it after open_menu), and the last slot chosen
 * in it (0 = none since select) becomes the STATE SLOT when it closes. */
void genesis_local_states_select(int slot);
int  genesis_local_states_menu_slot(void);
void genesis_local_states_cancel(void);
/* Rewind restores a snapshot; menu loads its selected slot. Returns success. */
int  genesis_local_states_accept(void);
/* Save the selected menu slot; returns acceptance. Modern requests resume
 * gameplay for capture and publish their preview only after completion. */
int  genesis_local_states_save(void);
/* ARGB overlay, 640x448. The rewind overlay has transparent pixels. */
int  genesis_local_states_overlay(const uint32_t **pixels, int *width, int *height);
int  genesis_local_states_selected_slot(void);

#endif
