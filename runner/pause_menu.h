#ifndef GENESIS_PAUSE_MENU_H
#define GENESIS_PAUSE_MENU_H

#include <stdint.h>

/* Local change: the in-game ESC menu, modelled on the Super Dodge Ball recomp's
 * runtime menu (Display / Graphics / Audio / System / Cheats). It is drawn in
 * software with overlay_draw, so it works in builds without recomp-ui
 * (RECOMP_LAUNCHER=0, e.g. the drag-and-drop ports).
 *
 * The module owns the item list, navigation and drawing. The runner (main.c)
 * owns the settings: it implements the pause_menu_host_* functions below.
 * Items marked PM_STUB in pause_menu.c have no Genesis implementation yet;
 * the host keeps their value (so they persist) but nothing acts on it. */

typedef enum PauseMenuId {
    /* Display */
    PM_FULLSCREEN, PM_WINDOW_SCALE, PM_VIEW_MODE, PM_EDGE_HUD,
    PM_MENU_DIM, PM_MENU_OPACITY,
    /* Graphics */
    PM_INTEGER_SCALE, PM_LINEAR_FILTER, PM_RESOLUTION_SCALE, PM_COLOR_CORRECTION,
    /* Audio */
    PM_AUDIO_ENABLED, PM_VOLUME,
    /* System */
    PM_RESUME, PM_STATE_SLOT, PM_SAVE_STATE, PM_LOAD_STATE, PM_STATES_MENU,
    PM_REWIND, PM_PAUSE_IN_MENU, PM_RESET, PM_RETURN_TO_LAUNCHER, PM_QUIT,
    /* Cheats */
    PM_CHEATS_ENABLED, PM_CHEAT_RELOAD, PM_CHEAT_NONE,
    PM_CHEAT_FIRST,                        /* one row per .cht entry */
    PM_CHEAT_LAST = PM_CHEAT_FIRST + 255,
    /* Controls */
    PM_CTRL_PLAYER, PM_CTRL_DEVICE, PM_CTRL_PAD_TYPE, PM_CTRL_DEADZONE,
    PM_CTRL_RESET,
    PM_HOTKEY_SAVE, PM_HOTKEY_LOAD,        /* state save/load key + P1 pad button */
    PM_HOTKEY_FF,                          /* fast forward key + P1 pad button */
    PM_HOTKEY_MENU, PM_HOTKEY_STATES,      /* open this menu; save state browser */
    PM_HOTKEY_REWIND, PM_HOTKEY_FULLSCREEN,/* rewind browser; fullscreen toggle */
    PM_MOUSE_HIDE,                         /* fullscreen cursor hide delay, seconds */
    PM_BIND_FIRST,                         /* one row per Genesis button, */
    PM_BIND_LAST = PM_BIND_FIRST + 11,     /* in input_map.h GenesisButton order */
    PM_RAPID_FIRST,                        /* Local change: rapid fire on/off for */
    PM_RAPID_LAST = PM_RAPID_FIRST + 5,    /* A, B, C, X, Y, Z (this order) */
    PM_FRAME_PACING,                       /* Local change: Graphics, VRR / VSYNC / TIMER */
    PM_PERF_OVERLAY, PM_PERF_POSITION,     /* Local change: the performance overlay (F10) */
    PM_ID_COUNT
} PauseMenuId;

/* What the runner should do once the menu closes. */
typedef enum PauseMenuResult {
    PM_RESULT_NONE = 0,       /* menu still open */
    PM_RESULT_RESUME,
    PM_RESULT_QUIT,
    PM_RESULT_OPEN_REWIND,    /* hand over to the F8 rewind browser */
    PM_RESULT_OPEN_STATES     /* hand over to the F7 save-state browser */
} PauseMenuResult;

typedef enum PauseMenuInput {
    PM_IN_UP, PM_IN_DOWN, PM_IN_LEFT, PM_IN_RIGHT, PM_IN_ACCEPT, PM_IN_BACK,
    PM_IN_PREV_SECTION, PM_IN_NEXT_SECTION
} PauseMenuInput;

/* Local change: what the mouse did, for pause_menu_mouse (as the sibling runners' menus take it). */
typedef enum PauseMenuMouse {
    PM_MOUSE_MOVE,        /* over a row: that row is chosen */
    PM_MOUSE_CLICK,       /* left button: chooses the row under it and does what Enter does there */
    PM_MOUSE_BACK,        /* right button (anywhere): what Esc does */
    PM_MOUSE_WHEEL_UP,    /* the row above, as Up */
    PM_MOUSE_WHEEL_DOWN   /* the row below, as Down */
} PauseMenuMouse;

/* Outcome of a binding capture, for pause_menu_capture_end(). */
typedef enum PauseMenuCapture {
    PM_CAPTURE_CANCELLED, PM_CAPTURE_BOUND, PM_CAPTURE_CLEARED
} PauseMenuCapture;

/* ---- implemented by the runner (main.c) ---------------------------------- */
int  pause_menu_host_get(PauseMenuId id);
/* Returns 1 if the value was applied (or stored), 0 if refused. */
int  pause_menu_host_set(PauseMenuId id, int value);
/* Run an action item. Returns 0 failed, 1 done (stay open), 2 done (close). */
int  pause_menu_host_action(PauseMenuId id);
/* 0 greys an item out (e.g. save states during netplay). */
int  pause_menu_host_available(PauseMenuId id);
/* Persist settings (settings.ini) when the menu closes. */
void pause_menu_host_save(void);
/* Text for a PM_BIND_* row: the selected player's key and pad binding. */
void pause_menu_host_bind_label(PauseMenuId id, char *out, int cap);

/* ---- menu API ------------------------------------------------------------ */
void pause_menu_open(const char *title);
int  pause_menu_is_open(void);
void pause_menu_input(PauseMenuInput in);
/* Local change: the mouse at x, y in the panel's pixels (640x448, as pause_menu_render draws it; -1 off the panel). */
void pause_menu_mouse(PauseMenuMouse what, int x, int y);
/* Non-zero once the menu has closed; reading it resets it. */
PauseMenuResult pause_menu_take_result(void);
/* Rebuild the item list (after the cheat file is reloaded). */
void pause_menu_rebuild(void);
/* Binding capture: Accept on a PM_BIND_* row starts it. While it runs the
 * runner feeds raw keys / pad buttons to the binding itself (the menu is
 * SDL-free), then calls pause_menu_capture_end(). -1 when not capturing. */
int  pause_menu_capture_id(void);
void pause_menu_capture_end(PauseMenuCapture outcome);
/* ARGB8888 panel, 640x448, alpha = menu opacity. */
const uint32_t *pause_menu_render(int *width, int *height);

#endif
