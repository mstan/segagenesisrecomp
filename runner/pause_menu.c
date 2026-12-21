/* pause_menu.c - Local change: the in-game ESC menu.
 *
 * Mirrors the section layout of the Super Dodge Ball recomp's runtime menu
 * (recomp-ui "standard" menu: Display, Graphics, Audio, System, plus the
 * Cheats section) but is drawn in software with the runner's bitmap font, so
 * it needs neither ImGui nor recomp-ui. See pause_menu.h for the split
 * between this module (items, navigation, drawing) and main.c (settings). */
#include "pause_menu.h"

#include <stdio.h>
#include <string.h>

#include "overlay_draw.h"
#include "cheats.h"

#define PANEL_W 640
#define PANEL_H 448

enum { K_HEADER, K_BOOL, K_CHOICE, K_INT, K_ACTION, K_BIND, K_CHEAT_LIST /* expands at open */ };
enum { F_STUB = 1, F_CONFIRM = 2, F_CHEAT = 4 /* desc built at draw time */ };

typedef struct MenuRow {
    int kind;
    int id;                  /* PauseMenuId, or -1 for a header */
    const char *label;
    const char *desc;
    int min, max, step;
    const char *const *choices;
    const char *suffix;
    int flags;
    const char *confirm;     /* F_CONFIRM: text after the first press */
} MenuRow;

static const char *const s_fullscreen[] = {"WINDOWED", "BORDERLESS", "EXCLUSIVE"};
static const char *const s_view[]       = {"NATIVE", "16:9 FIXED", "ADAPTIVE"};
static const char *const s_res[]        = {"NATIVE", "2X", "4X", "8X", "16X", "32X", "64X"};
static const char *const s_pacing[]     = {"VRR", "VSYNC", "TIMER"};   /* Local change */
static const char *const s_corner[]     = {"TOP LEFT", "TOP RIGHT", "BOTTOM LEFT", "BOTTOM RIGHT"};
static const char *const s_player[]     = {"PLAYER 1", "PLAYER 2"};
static const char *const s_device[]     = {"NONE", "KEYBOARD", "CONTROLLER", "BOTH"};
static const char *const s_padtype[]    = {"3-BUTTON", "6-BUTTON"};
#define BIND_DESC "ENTER/A: PRESS A KEY OR CONTROLLER BUTTON TO BIND. DEL CLEARS. ESC CANCELS."
#define BIND_DESC6 "6-BUTTON PADS ONLY. " BIND_DESC
#define RAPID_DESC "REPEATS THE BUTTON WHILE IT IS HELD. SET PRESSES PER SECOND IN SETTINGS.INI (RAPID FIRE SECTION)."
#define RAPID_DESC6 "6-BUTTON PADS ONLY. " RAPID_DESC

static const MenuRow s_static_rows[] = {
    {K_HEADER, -1, "DISPLAY"},
    {K_CHOICE, PM_FULLSCREEN, "FULLSCREEN", "CHOOSE WINDOWED OR FULLSCREEN OUTPUT.", 0, 2, 1, s_fullscreen},
    {K_INT, PM_WINDOW_SCALE, "WINDOW SCALE", "RESIZE THE WINDOW IN NATIVE-SIZE STEPS.", 1, 8, 1, NULL, "X"},
    {K_CHOICE, PM_VIEW_MODE, "VIEW MODE", "NATIVE, FIXED WIDESCREEN, OR LIVE WINDOW ASPECT. WIDESCREEN NEEDS A WIDESCREEN-CAPABLE GAME.", 0, 2, 1, s_view},
    {K_INT, PM_MENU_DIM, "GAME DIMMING", "HOW DARK THE GAME GETS BEHIND A MENU.", 0, 100, 10, NULL, "%"},
    {K_INT, PM_MENU_OPACITY, "MENU OPACITY", "HOW SOLID THE MENUS' BACKGROUNDS ARE.", 30, 100, 10, NULL, "%"},
    {K_INT, PM_MOUSE_HIDE, "MOUSE HIDE", "SECONDS WITHOUT MOUSE USE BEFORE THE CURSOR HIDES IN FULLSCREEN.", 1, 10, 1, NULL, "S"},

    {K_HEADER, -1, "GRAPHICS"},
    {K_BOOL, PM_INTEGER_SCALE, "INTEGER SCALING", "SNAP OUTPUT TO WHOLE NATIVE-PIXEL MULTIPLES.", 0, 1, 1},
    {K_BOOL, PM_LINEAR_FILTER, "LINEAR FILTER", "SMOOTH THE FINAL GAME IMAGE.", 0, 1, 1},
    {K_CHOICE, PM_RESOLUTION_SCALE, "RESOLUTION SCALE", "SET THE INTERNAL RENDERING RESOLUTION. APPLIES NEXT LAUNCH.", 0, 6, 1, s_res},
    {K_CHOICE, PM_FRAME_PACING, "FRAME PACING", "VRR: GAME'S OWN RATE, VSYNC ON (G-SYNC/FREESYNC). VSYNC: LOCK TO THE DISPLAY REFRESH (60/120/240 HZ). TIMER: VSYNC OFF, MAY TEAR.", 0, 2, 1, s_pacing},
    {K_BOOL, PM_PERF_OVERLAY, "PERFORMANCE OVERLAY", "FRAME RATE, FRAME TIMES, 1% AND 0.1% LOWS, HITCHES AND SOUND BUFFER (F10).", 0, 1, 1},
    {K_CHOICE, PM_PERF_POSITION, "OVERLAY POSITION", "THE CORNER THE PERFORMANCE OVERLAY IS IN.", 0, 3, 1, s_corner},

    {K_HEADER, -1, "AUDIO"},
    {K_BOOL, PM_AUDIO_ENABLED, "AUDIO", "ENABLE OR MUTE GAME AUDIO OUTPUT.", 0, 1, 1},
    {K_INT, PM_VOLUME, "VOLUME", "SET THE IN-GAME MIXER VOLUME.", 0, 100, 5, NULL, "%"},

    {K_HEADER, -1, "CONTROLS"},
    {K_CHOICE, PM_CTRL_PLAYER, "PLAYER", "WHICH PLAYER THE SETTINGS BELOW EDIT.", 0, 1, 1, s_player},
    {K_CHOICE, PM_CTRL_DEVICE, "INPUT DEVICE", "WHAT CONTROLS THIS PLAYER. BOTH COMBINES KEYBOARD AND CONTROLLER.", 0, 3, 1, s_device},
    {K_CHOICE, PM_CTRL_PAD_TYPE, "PAD TYPE", "THE GENESIS PAD THIS PLAYER PLUGS IN. SOME GAMES MISBEHAVE WITH 6-BUTTON.", 0, 1, 1, s_padtype},
    {K_INT, PM_CTRL_DEADZONE, "STICK DEADZONE", "HOW FAR A STICK MUST MOVE BEFORE IT COUNTS AS A PRESS.", 0, 90, 5, NULL, "%"},
    {K_BIND, PM_BIND_FIRST + 0,  "UP",    BIND_DESC},
    {K_BIND, PM_BIND_FIRST + 1,  "DOWN",  BIND_DESC},
    {K_BIND, PM_BIND_FIRST + 2,  "LEFT",  BIND_DESC},
    {K_BIND, PM_BIND_FIRST + 3,  "RIGHT", BIND_DESC},
    {K_BIND, PM_BIND_FIRST + 4,  "A",     BIND_DESC},
    {K_BIND, PM_BIND_FIRST + 5,  "B",     BIND_DESC},
    {K_BIND, PM_BIND_FIRST + 6,  "C",     BIND_DESC},
    {K_BIND, PM_BIND_FIRST + 7,  "START", BIND_DESC},
    {K_BIND, PM_BIND_FIRST + 8,  "X",     BIND_DESC6},
    {K_BIND, PM_BIND_FIRST + 9,  "Y",     BIND_DESC6},
    {K_BIND, PM_BIND_FIRST + 10, "Z",     BIND_DESC6},
    {K_BOOL, PM_RAPID_FIRST + 0, "RAPID FIRE A", RAPID_DESC,  0, 1, 1},
    {K_BOOL, PM_RAPID_FIRST + 1, "RAPID FIRE B", RAPID_DESC,  0, 1, 1},
    {K_BOOL, PM_RAPID_FIRST + 2, "RAPID FIRE C", RAPID_DESC,  0, 1, 1},
    {K_BOOL, PM_RAPID_FIRST + 3, "RAPID FIRE X", RAPID_DESC6, 0, 1, 1},
    {K_BOOL, PM_RAPID_FIRST + 4, "RAPID FIRE Y", RAPID_DESC6, 0, 1, 1},
    {K_BOOL, PM_RAPID_FIRST + 5, "RAPID FIRE Z", RAPID_DESC6, 0, 1, 1},
    {K_BIND, PM_BIND_FIRST + 11, "MODE",  BIND_DESC6},
    {K_BIND, PM_HOTKEY_MENU, "OPEN MENU", "OPENS THIS MENU. DELETE CLEARS THE CONTROLLER BUTTON; THE KEY THEN GOES BACK TO ESC. " BIND_DESC},
    {K_BIND, PM_HOTKEY_SAVE, "SAVE STATE", "SAVES TO THE STATE SLOT (SYSTEM). FOR EVERY PLAYER; THE CONTROLLER BUTTON IS PLAYER 1'S. " BIND_DESC},
    {K_BIND, PM_HOTKEY_LOAD, "LOAD STATE", "HOLD TO LOAD THE STATE SLOT (SYSTEM). FOR EVERY PLAYER; THE CONTROLLER BUTTON IS PLAYER 1'S. " BIND_DESC},
    {K_BIND, PM_HOTKEY_STATES, "STATE BROWSER", "OPENS SAVE STATES... (SYSTEM). FOR EVERY PLAYER; THE CONTROLLER BUTTON IS PLAYER 1'S. " BIND_DESC},
    {K_BIND, PM_HOTKEY_REWIND, "REWIND", "OPENS REWIND... (SYSTEM). FOR EVERY PLAYER; THE CONTROLLER BUTTON IS PLAYER 1'S. " BIND_DESC},
    {K_BIND, PM_HOTKEY_FULLSCREEN, "FULLSCREEN", "SWITCHES BETWEEN WINDOW AND FULLSCREEN. ALT+ENTER ALSO DOES. FOR EVERY PLAYER; THE CONTROLLER BUTTON IS PLAYER 1'S. " BIND_DESC},
    {K_BIND, PM_HOTKEY_FF, "FAST FORWARD", "HOLD TO RUN THE GAME FASTER, WITHOUT SOUND. FOR EVERY PLAYER; THE CONTROLLER BUTTON IS PLAYER 1'S. " BIND_DESC},
    {K_ACTION, PM_CTRL_RESET, "RESET CONTROLS", "RESTORE THIS PLAYER'S DEFAULT BINDINGS. PRESS TWICE.", 0, 0, 0, NULL, NULL, F_CONFIRM, "PRESS AGAIN TO RESET CONTROLS"},

    {K_HEADER, -1, "SYSTEM"},
    {K_ACTION, PM_RESUME, "RESUME GAME", "CLOSE SETTINGS AND RETURN TO THE GAME."},
    {K_INT, PM_STATE_SLOT, "STATE SLOT", "THE SLOT SAVE STATE AND LOAD STATE USE, AND THEIR KEYS AND CONTROLLER BUTTONS; SAVE STATES... OPENS ON IT AND SETS IT. KEPT IN SETTINGS.INI. SHIFT+F1..F9 SAVES; F1..F9 LOADS.", 1, 9, 1},
    {K_ACTION, PM_SAVE_STATE, "SAVE STATE", "SAVE THE CURRENT STATE."},
    {K_ACTION, PM_LOAD_STATE, "LOAD STATE", "LOAD THE CURRENT STATE SLOT."},
    {K_ACTION, PM_STATES_MENU, "SAVE STATES...", "BROWSE ALL NINE SLOTS WITH PICTURES (F7)."},
    {K_ACTION, PM_REWIND, "REWIND...", "CHOOSE AN EARLIER MOMENT AND RESUME THERE (F8)."},
    {K_ACTION, PM_RESET, "RESET GAME", "RESET THE EMULATED MACHINE. PRESS TWICE.", 0, 0, 0, NULL, NULL, F_CONFIRM, "PRESS AGAIN TO RESET"},
    {K_ACTION, PM_QUIT, "QUIT GAME", "CLOSE THE GAME. PRESS TWICE.", 0, 0, 0, NULL, NULL, F_CONFIRM, "PRESS AGAIN TO QUIT"},

    {K_HEADER, -1, "ASSIST TOOLS / CHEATS"},
    {K_BOOL, PM_CHEATS_ENABLED, "ENABLE CHEATS", "MASTER SWITCH. OFF DISABLES EVERY CHEAT BELOW WITHOUT CHANGING ITS OWN ON/OFF.", 0, 1, 1},
    {K_ACTION, PM_CHEAT_RELOAD, "RELOAD CHEATS", "RE-READ THE CHEAT FILE AFTER EDITING IT. SWITCHES ARE SAVED TO THE FILE WHEN THIS MENU CLOSES."},
    {K_CHEAT_LIST, -1, ""},
};
#define STATIC_ROW_COUNT ((int)(sizeof s_static_rows / sizeof s_static_rows[0]))
#define MAX_ROWS (STATIC_ROW_COUNT + 260)

/* The live list: the static rows with K_CHEAT_LIST replaced by one row per
 * entry of the cheat file (or a single "no cheats" row). */
static int s_open, s_selected, s_scroll, s_confirm_id = -1, s_capture_id = -1;
static MenuRow s_rows[MAX_ROWS];
static int s_row_count;
#define ROW_COUNT s_row_count

static void build_rows(void)
{
    s_row_count = 0;
    for (int r = 0; r < STATIC_ROW_COUNT; ++r) {
        if (s_static_rows[r].kind != K_CHEAT_LIST) { s_rows[s_row_count++] = s_static_rows[r]; continue; }
        int n = genesis_cheats_count();
        if (n > 256) n = 256;
        if (!n) {
            MenuRow none = {K_ACTION, PM_CHEAT_NONE, "NO CHEATS IN FILE", NULL, 0, 0, 0, NULL, NULL, F_CHEAT};
            s_rows[s_row_count++] = none;
        }
        for (int i = 0; i < n; ++i) {
            MenuRow c = {K_BOOL, PM_CHEAT_FIRST + i, genesis_cheats_name(i), NULL, 0, 1, 1, NULL, NULL, F_CHEAT};
            s_rows[s_row_count++] = c;
        }
    }
}

void pause_menu_rebuild(void)
{
    int id = (s_selected >= 0 && s_selected < s_row_count) ? s_rows[s_selected].id : PM_RESUME;
    build_rows();
    s_selected = 0;
    for (int r = 0; r < s_row_count; ++r) if (s_rows[r].id == id) s_selected = r;
    if (s_rows[s_selected].kind == K_HEADER && s_selected + 1 < s_row_count) ++s_selected;
}

/* Colours, ARGB. The panel background alpha comes from menu opacity. */
/* The save state browser's colours (local_states.c), so the two look alike */
#define C_TEXT    0xFFF2F1EAu   /* white */
#define C_DIM     0xFF6F7C96u   /* a button that cannot be pressed */
#define C_HEADER  0xFFF6C66Bu   /* gold */
#define C_ACCENT  0xFFF6C66Bu   /* gold */
#define C_SEL_BG  0xFF3E5A88u   /* a button pointed at */
#define C_RULE    0xFF556481u   /* a cell's outline */
#define C_BAR     0xFFB66937u   /* the orange strip along the top */
#define C_HINT    0xFF7483A0u
#define C_PANEL   0x101A31u     /* navy (the alpha is the menu's opacity) */

#define LIST_Y     52
#define ROW_H      18
#define LIST_ROWS  18

static PauseMenuResult s_result;
static char s_title[48], s_status[64];
static uint32_t s_panel[PANEL_W * PANEL_H];

static int selectable(int r) { return r >= 0 && r < ROW_COUNT && s_rows[r].kind != K_HEADER; }

void pause_menu_open(const char *title)
{
    s_open = 1;
    s_result = PM_RESULT_NONE;
    s_confirm_id = -1;
    s_capture_id = -1;
    s_status[0] = 0;
    snprintf(s_title, sizeof s_title, "%s", title && title[0] ? title : "GENESIS RECOMP");
    build_rows();
    /* Start on Resume, like the reference menu's System > Resume game. */
    for (int r = 0; r < ROW_COUNT; ++r)
        if (s_rows[r].id == PM_RESUME) s_selected = r;
    s_scroll = s_selected - LIST_ROWS / 2;
}

int pause_menu_is_open(void) { return s_open; }

int pause_menu_capture_id(void) { return s_open ? s_capture_id : -1; }

void pause_menu_capture_end(PauseMenuCapture outcome)
{
    s_capture_id = -1;
    snprintf(s_status, sizeof s_status, "%s",
             outcome == PM_CAPTURE_BOUND ? "BOUND" :
             outcome == PM_CAPTURE_CLEARED ? "CLEARED" : "CANCELLED");
}

/* Jump to the first item of the previous / next section. */
static void jump_section(int dir)
{
    int r = s_selected;
    while (r > 0 && s_rows[r].kind != K_HEADER) --r;          /* own header */
    if (dir < 0) {
        if (r == 0) return;
        do --r; while (r > 0 && s_rows[r].kind != K_HEADER);   /* previous header */
    } else {
        do ++r; while (r < ROW_COUNT && s_rows[r].kind != K_HEADER);
        if (r >= ROW_COUNT) return;
    }
    s_selected = r + 1;
    s_scroll = r;
}

PauseMenuResult pause_menu_take_result(void)
{
    PauseMenuResult r = s_result;
    s_result = PM_RESULT_NONE;
    return r;
}

static void close_with(PauseMenuResult r)
{
    s_open = 0;
    s_result = r;
    pause_menu_host_save();
}

static void move_selection(int dir)
{
    int r = s_selected;
    for (int n = 0; n < ROW_COUNT; ++n) {
        r = (r + dir + ROW_COUNT) % ROW_COUNT;
        if (selectable(r)) { s_selected = r; break; }
    }
}

static void change_value(const MenuRow *row, int dir, int wrap)
{
    int v = pause_menu_host_get((PauseMenuId)row->id);
    int step = row->step ? row->step : 1;
    if (row->kind == K_BOOL) v = !v;
    else {
        v += dir * step;
        if (v > row->max) v = wrap ? row->min : row->max;
        if (v < row->min) v = wrap ? row->max : row->min;
    }
    if (!pause_menu_host_set((PauseMenuId)row->id, v))
        snprintf(s_status, sizeof s_status, "NOT AVAILABLE RIGHT NOW");
    else if (row->flags & F_STUB)
        snprintf(s_status, sizeof s_status, "SAVED (STUB - NO EFFECT YET)");
}

static void run_action(const MenuRow *row)
{
    if (row->flags & F_CONFIRM) {
        if (s_confirm_id != row->id) {
            s_confirm_id = row->id;
            snprintf(s_status, sizeof s_status, "%s", row->confirm);
            return;
        }
        s_confirm_id = -1;
    }
    switch (row->id) {
    case PM_RESUME:      close_with(PM_RESULT_RESUME); return;
    case PM_QUIT:        close_with(PM_RESULT_QUIT); return;
    case PM_REWIND:      close_with(PM_RESULT_OPEN_REWIND); return;
    case PM_STATES_MENU: close_with(PM_RESULT_OPEN_STATES); return;
    default: break;
    }
    int id = row->id;
    int r = pause_menu_host_action((PauseMenuId)id);
    if (id == PM_CHEAT_RELOAD) {
        pause_menu_rebuild();
        if (r) snprintf(s_status, sizeof s_status, "RELOADED: %d CHEAT%s", genesis_cheats_count(),
                        genesis_cheats_count() == 1 ? "" : "S");
        else snprintf(s_status, sizeof s_status, "COULD NOT READ THE CHEAT FILE");
        return;
    }
    if (id == PM_CHEAT_NONE) {
        snprintf(s_status, sizeof s_status, "EDIT THE FILE, THEN RELOAD CHEATS");
        return;
    }
    if (r == 2) close_with(PM_RESULT_RESUME);
    else if (r == 1) snprintf(s_status, sizeof s_status, "DONE");
    else if (row->flags & F_STUB) snprintf(s_status, sizeof s_status, "NOT IMPLEMENTED YET (STUB)");
    else snprintf(s_status, sizeof s_status, "FAILED - SEE CONSOLE LOG");
}

void pause_menu_input(PauseMenuInput in)
{
    if (!s_open || s_capture_id >= 0) return;
    const MenuRow *row = &s_rows[s_selected];
    int available = pause_menu_host_available((PauseMenuId)row->id);
    if (in != PM_IN_ACCEPT) { s_confirm_id = -1; s_status[0] = 0; }
    switch (in) {
    case PM_IN_BACK:  close_with(PM_RESULT_RESUME); return;
    case PM_IN_UP:    move_selection(-1); break;
    case PM_IN_PREV_SECTION: jump_section(-1); return;
    case PM_IN_NEXT_SECTION: jump_section(1); return;
    case PM_IN_DOWN:  move_selection(1); break;
    case PM_IN_LEFT:
    case PM_IN_RIGHT:
        if (row->kind == K_ACTION || row->kind == K_BIND) break;
        if (!available) { snprintf(s_status, sizeof s_status, "NOT AVAILABLE RIGHT NOW"); break; }
        change_value(row, in == PM_IN_LEFT ? -1 : 1, row->kind == K_CHOICE);
        break;
    case PM_IN_ACCEPT:
        if (!available) { snprintf(s_status, sizeof s_status, "NOT AVAILABLE RIGHT NOW"); break; }
        if (row->kind == K_BIND) {
            s_confirm_id = -1;
            s_capture_id = row->id;
            snprintf(s_status, sizeof s_status, "PRESS A KEY OR CONTROLLER BUTTON FOR %s...", row->label);
        } else if (row->kind == K_ACTION) run_action(row);
        else { s_confirm_id = -1; change_value(row, 1, 1); }
        break;
    }
    if (s_selected < s_scroll + 1) s_scroll = s_selected - 1;
    if (s_selected > s_scroll + LIST_ROWS - 2) s_scroll = s_selected - LIST_ROWS + 2;
    /* Keep a section header in view when it sits just above the window. */
    if (s_scroll > 0 && s_rows[s_scroll - 1].kind == K_HEADER &&
        s_selected <= s_scroll + LIST_ROWS - 3)
        --s_scroll;
}

/* Local change: the mouse, as the sibling runners' menus take it. Hovering a row chooses it, a left click does what
 * Enter does there (on a value's "<" or ">", what Left or Right does), a right click is Esc and the wheel is Up/Down.
 * A press away from the rows does nothing. The list does not scroll under a resting pointer. */
static int row_at(int x, int y)
{
    if (x < 16 || x >= PANEL_W - 16 || y < LIST_Y) return -1;
    int i = (y - LIST_Y) / ROW_H;
    if (i >= LIST_ROWS || y - LIST_Y - i * ROW_H >= ROW_H - 1) return -1;
    int r = s_scroll + i;
    return selectable(r) ? r : -1;
}

static void format_value(const MenuRow *row, char *out, size_t cap);

void pause_menu_mouse(PauseMenuMouse what, int x, int y)
{
    if (!s_open || s_capture_id >= 0) return;
    switch (what) {
    case PM_MOUSE_BACK:       pause_menu_input(PM_IN_BACK); return;
    case PM_MOUSE_WHEEL_UP:   pause_menu_input(PM_IN_UP); return;
    case PM_MOUSE_WHEEL_DOWN: pause_menu_input(PM_IN_DOWN); return;
    default: break;
    }
    int r = row_at(x, y);
    if (r < 0) return;
    if (r != s_selected) { s_selected = r; s_confirm_id = -1; s_status[0] = 0; }
    if (what != PM_MOUSE_CLICK) return;
    const MenuRow *row = &s_rows[r];
    const int scroll = s_scroll;   /* (the click acts where it is: the list stays put) */
    PauseMenuInput in = PM_IN_ACCEPT;
    if (row->kind == K_CHOICE || row->kind == K_INT) {
        /* the value is drawn right-aligned at PANEL_W - 32, 16 px a character: "< VALUE >" */
        char value[64];
        format_value(row, value, sizeof value);
        int right = PANEL_W - 32, left = right - (int)strlen(value) * 16;
        const char *gt = strchr(value, '>');
        if (value[0] == '<' && x >= left && x < left + 16) in = PM_IN_LEFT;
        else if (gt && x >= left + (int)(gt - value) * 16 && x < left + (int)(gt - value) * 16 + 16) in = PM_IN_RIGHT;
    }
    pause_menu_input(in);
    if (s_open) s_scroll = scroll;
}

/* ---- drawing ------------------------------------------------------------- */

static void text(int x, int y, const char *s, uint32_t c, int scale)
{
    gen_ovl_draw_text(s_panel, PANEL_W, PANEL_H, x, y, s, c, scale);
}

static void text_right(int right, int y, const char *s, uint32_t c, int scale)
{
    text(right - (int)strlen(s) * 8 * scale, y, s, c, scale);
}

/* Word-wrap at scale 1 (8 px glyphs) into at most `lines` lines. */
static void text_wrapped(int x, int y, int width, const char *s, uint32_t c, int lines)
{
    int cols = width / 8;
    char buf[128];
    while (*s && lines-- > 0) {
        int n = (int)strlen(s);
        if (n > cols) {
            n = cols;
            while (n > 0 && s[n] != ' ') --n;
            if (n == 0) n = cols;
        }
        if (n >= (int)sizeof buf) n = (int)sizeof buf - 1;
        memcpy(buf, s, (size_t)n);
        buf[n] = 0;
        text(x, y, buf, c, 1);
        s += n;
        while (*s == ' ') ++s;
        y += 11;
    }
}

static void format_value(const MenuRow *row, char *out, size_t cap)
{
    out[0] = 0;
    if ((row->flags & F_CHEAT) && row->kind == K_BOOL &&
        !genesis_cheats_valid(row->id - PM_CHEAT_FIRST)) {
        snprintf(out, cap, "BAD CODE");
        return;
    }
    if (row->kind == K_BIND) {
        if (row->id == s_capture_id) snprintf(out, cap, "...");
        else pause_menu_host_bind_label((PauseMenuId)row->id, out, (int)cap);
        return;
    }
    if (row->kind == K_ACTION || row->kind == K_HEADER) {
        if (row->flags & F_STUB) snprintf(out, cap, "(STUB)");
        return;
    }
    int v = pause_menu_host_get((PauseMenuId)row->id);
    const char *stub = (row->flags & F_STUB) ? " (STUB)" : "";
    if (row->kind == K_BOOL)
        snprintf(out, cap, "%s%s", v ? "ON" : "OFF", stub);
    else if (row->kind == K_CHOICE)
        snprintf(out, cap, "< %s >%s", (v >= row->min && v <= row->max) ? row->choices[v] : "?", stub);
    else
        snprintf(out, cap, "< %d%s >%s", v, row->suffix ? row->suffix : "", stub);
}

const uint32_t *pause_menu_render(int *width, int *height)
{
    int opacity = pause_menu_host_get(PM_MENU_OPACITY);
    if (opacity < 0) opacity = 0;
    if (opacity > 100) opacity = 100;
    uint32_t bg = ((uint32_t)(opacity * 255 / 100) << 24) | C_PANEL;
    for (int i = 0; i < PANEL_W * PANEL_H; ++i) s_panel[i] = bg;

    gen_ovl_fill_rect(s_panel, PANEL_W, PANEL_H, 0, 0, PANEL_W, 6, C_BAR);
    text(24, 14, s_title, C_ACCENT, 2);
    text_right(PANEL_W - 24, 18, "ESC MENU", C_HINT, 1);
    gen_ovl_fill_rect(s_panel, PANEL_W, PANEL_H, 16, 40, PANEL_W - 32, 1, C_RULE);

    if (s_scroll > ROW_COUNT - LIST_ROWS) s_scroll = ROW_COUNT - LIST_ROWS;
    if (s_scroll < 0) s_scroll = 0;
    for (int i = 0; i < LIST_ROWS && s_scroll + i < ROW_COUNT; ++i) {
        int r = s_scroll + i;
        const MenuRow *row = &s_rows[r];
        int y = LIST_Y + i * ROW_H;
        if (row->kind == K_HEADER) {
            text(24, y + 5, row->label, C_HEADER, 1);
            gen_ovl_fill_rect(s_panel, PANEL_W, PANEL_H, 24 + (int)strlen(row->label) * 8 + 8,
                              y + 8, PANEL_W - 48 - (int)strlen(row->label) * 8 - 8, 1, C_RULE);
            continue;
        }
        int sel = r == s_selected;
        int avail = pause_menu_host_available((PauseMenuId)row->id);
        uint32_t c = !avail ? C_DIM : sel ? C_ACCENT : C_TEXT;
        if (sel) {
            gen_ovl_fill_rect(s_panel, PANEL_W, PANEL_H, 16, y, PANEL_W - 32, ROW_H - 1, C_SEL_BG);
            gen_ovl_stroke_rect(s_panel, PANEL_W, PANEL_H, 16, y, PANEL_W - 32, ROW_H - 1, C_ACCENT);
        }
        char value[64], label[64];
        format_value(row, value, sizeof value);
        {   /* long cheat names: cut to the space left of the value */
            int room = (PANEL_W - 64) / 16 - (int)strlen(value) - 1;
            if (room < 4) room = 4;
            snprintf(label, sizeof label, "%s", row->label);
            if ((int)strlen(label) > room) { label[room - 2] = '.'; label[room - 1] = '.'; label[room] = 0; }
        }
        text(32, y + 1, label, c, 2);
        text_right(PANEL_W - 32, y + 1, value, (row->flags & F_STUB) ? C_DIM : c, 2);
    }
    /* Scroll hints */
    if (s_scroll > 0) text_right(PANEL_W - 16, LIST_Y - 10, "-", C_DIM, 1);
    if (s_scroll + LIST_ROWS < ROW_COUNT) text_right(PANEL_W - 16, LIST_Y + LIST_ROWS * ROW_H, "+", C_DIM, 1);

    int foot = LIST_Y + LIST_ROWS * ROW_H + 6;
    gen_ovl_fill_rect(s_panel, PANEL_W, PANEL_H, 16, foot, PANEL_W - 32, 1, C_RULE);
    {
        const MenuRow *sel = &s_rows[s_selected];
        char desc[200];
        if (sel->flags & F_CHEAT) {
            const char *path = genesis_cheats_path(), *base = path;
            for (const char *p = path; *p; ++p) if (*p == '/' || *p == '\\') base = p + 1;
            if (sel->id == PM_CHEAT_NONE)
                snprintf(desc, sizeof desc, "ADD CHEATS TO CHEATS/%s (RETROARCH .CHT FORMAT), THEN RELOAD CHEATS.", base);
            else {
                int i = sel->id - PM_CHEAT_FIRST;
                snprintf(desc, sizeof desc, "%sCODE: %s", genesis_cheats_valid(i) ? "" :
                         "UNUSABLE - SEE CONSOLE LOG. ", genesis_cheats_code(i));
            }
        } else snprintf(desc, sizeof desc, "%s", sel->desc ? sel->desc : "");
        text_wrapped(24, foot + 8, PANEL_W - 48, desc, C_TEXT, 2);
    }
    if (s_status[0]) text(24, foot + 32, s_status, C_ACCENT, 1);
    text(24, PANEL_H - 14, "UP/DN SELECT  LT/RT CHANGE  PGUP/PGDN SECTION  ENTER/A OK  ESC/B RESUME", C_HINT, 1);

    *width = PANEL_W;
    *height = PANEL_H;
    return s_panel;
}
