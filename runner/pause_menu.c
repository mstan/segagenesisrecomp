/* pause_menu.c - Local change: the in-game ESC menu.
 *
 * Laid out as the C:\agent ports' family menu (C:\agent\RUNNER_MENUS.md): a first page (Resume; Save state, Load
 * state, Slot; the pages; Reset game, Quit game) and one page per subject, each drawn as a 576-wide box in the
 * 640x448 panel, sized to the page and centred: an 8-pixel orange bar, the heading in scale-2 gold capitals, rows of
 * scale-2 capitals 22 pixels apart, the chosen row filled and ringed in gold, values right-aligned (gold when set,
 * grey when off or at their first choice), a three-line description and the key hint at the foot. Written for this
 * runner in its own code and font (overlay_draw.c); the family's constants are its colours and sizes.
 * See pause_menu.h for the split between this module (items, navigation, drawing) and main.c (settings). */
#include "pause_menu.h"

#include <stdio.h>
#include <string.h>

#include "overlay_draw.h"
#include "cheats.h"

#define PANEL_W 640
#define PANEL_H 448

enum {
    K_HEADER,   /* unused (kept out of the pages) */
    K_BOOL, K_CHOICE, K_INT, K_ACTION, K_BIND,
    K_PAGE,     /* opens the page `id` */
    K_BACK,     /* back to the parent page */
    K_DIVIDER,  /* a line between groups (first page) */
    K_CHEAT_LIST /* expands to one row per cheat */
};
enum { F_STUB = 1, F_CONFIRM = 2, F_CHEAT = 4 /* desc built at draw time */ };

typedef struct MenuRow {
    int kind;
    int id;                  /* PauseMenuId, or a page for K_PAGE */
    const char *label;
    const char *desc;
    int min, max, step;
    const char *const *choices;
    const char *suffix;
    int flags;
    const char *confirm;     /* F_CONFIRM: text after the first press */
} MenuRow;

enum { PG_MAIN, PG_DISPLAY, PG_GRAPHICS, PG_AUDIO, PG_STATES, PG_CHEATS, PG_CONTROLS, PG_BUTTONS, PG_RAPID,
       PG_HOTKEYS, PG_COUNT };

static const char *const s_fullscreen[] = {"WINDOW", "BORDERLESS", "EXCLUSIVE"};
static const char *const s_view[]       = {"NATIVE", "16:9 FIXED", "ADAPTIVE"};
static const char *const s_res[]        = {"NATIVE", "2X", "4X", "8X", "16X", "32X", "64X"};
static const char *const s_pacing[]     = {"VRR", "VSYNC", "TIMER"};   /* Local change */
static const char *const s_corner[]     = {"TOP LEFT", "TOP RIGHT", "BOTTOM LEFT", "BOTTOM RIGHT"};
static const char *const s_player[]     = {"PLAYER 1", "PLAYER 2"};
static const char *const s_device[]     = {"NOTHING", "KEYBOARD", "CONTROLLER", "BOTH"};
static const char *const s_padtype[]    = {"3-BUTTON", "6-BUTTON"};
#define BIND_DESC "ENTER/A: PRESS A KEY OR CONTROLLER BUTTON TO BIND. DEL CLEARS. ESC CANCELS."
#define BIND_DESC6 "6-BUTTON PADS ONLY. " BIND_DESC
#define RAPID_DESC "REPEATS THE BUTTON WHILE IT IS HELD. SET PRESSES PER SECOND IN SETTINGS.INI (RAPID FIRE SECTION)."
#define RAPID_DESC6 "6-BUTTON PADS ONLY. " RAPID_DESC
#define HOTKEY_DESC " FOR EVERY PLAYER; THE CONTROLLER BUTTON IS PLAYER 1'S. " BIND_DESC

#define END {-1}
static const MenuRow s_page_main[] = {
    {K_ACTION, PM_RESUME, "RESUME", "BACK TO THE GAME."},
    {K_DIVIDER},
    {K_ACTION, PM_SAVE_STATE, "SAVE STATE", "SAVES THE GAME IN THE SLOT BELOW."},
    {K_ACTION, PM_LOAD_STATE, "LOAD STATE", "LOADS THE SLOT BELOW."},
    {K_INT, PM_STATE_SLOT, "SLOT", "THE SLOT SAVE STATE AND LOAD STATE USE, AND THEIR KEYS AND CONTROLLER BUTTONS. "
        "SHIFT+F1..F9 SAVES; F1..F9 LOADS.", 1, 9, 1},
    {K_DIVIDER},
    {K_PAGE, PG_DISPLAY, "DISPLAY", "THE WINDOW, THE PICTURE'S SHAPE AND THE MENUS."},
    {K_PAGE, PG_GRAPHICS, "GRAPHICS", "SCALING, FILTERING, FRAME PACING AND THE PERFORMANCE OVERLAY."},
    {K_PAGE, PG_AUDIO, "AUDIO", "SOUND ON OR OFF, AND HOW LOUD."},
    {K_PAGE, PG_STATES, "STATES", "THE SAVE STATE BROWSER AND REWIND."},
    {K_PAGE, PG_CHEATS, "CHEATS", "THE GAME'S CHEATS, FROM ITS CHEAT FILE."},
    {K_PAGE, PG_CONTROLS, "CONTROLS", "KEYS, CONTROLLERS, RAPID FIRE AND HOTKEYS."},
    {K_DIVIDER},
    {K_ACTION, PM_RESET, "RESET GAME", "RESETS THE MACHINE. PRESS TWICE.", 0, 0, 0, NULL, NULL, F_CONFIRM,
        "PRESS AGAIN TO RESET"},
    {K_ACTION, PM_QUIT, "QUIT GAME", "CLOSES THE GAME. PRESS TWICE.", 0, 0, 0, NULL, NULL, F_CONFIRM,
        "PRESS AGAIN TO QUIT"},
    END
};
static const MenuRow s_page_display[] = {
    {K_CHOICE, PM_FULLSCREEN, "FULLSCREEN", "IN A WINDOW, A BORDERLESS WINDOW OVER THE WHOLE SCREEN, OR THE SCREEN'S "
        "OWN MODE.", 0, 2, 1, s_fullscreen},
    {K_INT, PM_WINDOW_SCALE, "WINDOW SIZE", "THE WINDOW'S SIZE, IN TIMES THE GAME'S PICTURE.", 1, 8, 1, NULL, "X"},
    {K_CHOICE, PM_VIEW_MODE, "VIEW MODE", "NATIVE, FIXED WIDESCREEN, OR THE WINDOW'S OWN SHAPE. WIDESCREEN NEEDS A "
        "WIDESCREEN-CAPABLE GAME.", 0, 2, 1, s_view},
    {K_INT, PM_MENU_DIM, "GAME DIMMING", "HOW DARK THE GAME IS BEHIND THE MENU.", 0, 100, 10, NULL, "%"},
    {K_INT, PM_MENU_OPACITY, "MENU OPACITY", "HOW MUCH OF THE GAME SHOWS THROUGH THE MENU.", 30, 100, 5, NULL, "%"},
    {K_INT, PM_MOUSE_HIDE, "HIDE THE MOUSE AFTER", "IN FULLSCREEN, THE POINTER GOES AFTER THIS LONG WITHOUT MOVING.",
        1, 10, 1, NULL, " S"},
    {K_BACK},
    END
};
static const MenuRow s_page_graphics[] = {
    {K_BOOL, PM_INTEGER_SCALE, "WHOLE-NUMBER SCALE", "THE PICTURE ONLY AT WHOLE MULTIPLES OF ITS SIZE (SHARP, WITH "
        "BORDERS).", 0, 1, 1},
    {K_BOOL, PM_LINEAR_FILTER, "SMOOTH PICTURE", "THE PICTURE FILTERED WHEN SCALED, RATHER THAN SHARP PIXELS.", 0, 1, 1},
    {K_CHOICE, PM_RESOLUTION_SCALE, "RESOLUTION SCALE", "THE INTERNAL RENDERING RESOLUTION. APPLIES NEXT LAUNCH.",
        0, 6, 1, s_res},
    {K_CHOICE, PM_FRAME_PACING, "FRAME PACING", "VRR: THE GAME'S OWN RATE, VSYNC ON (G-SYNC/FREESYNC). VSYNC: LOCKED TO "
        "THE DISPLAY (60/120/240 HZ). TIMER: THE GAME'S RATE, VSYNC OFF.", 0, 2, 1, s_pacing},
    {K_BOOL, PM_PERF_OVERLAY, "PERFORMANCE OVERLAY", "FRAME TIMES AND SPEED IN A CORNER (F10).", 0, 1, 1},
    {K_CHOICE, PM_PERF_POSITION, "OVERLAY CORNER", "WHERE THE PERFORMANCE OVERLAY GOES.", 0, 3, 1, s_corner},
    {K_BACK},
    END
};
static const MenuRow s_page_audio[] = {
    {K_BOOL, PM_AUDIO_ENABLED, "SOUND", "THE GAME'S SOUND ON OR OFF.", 0, 1, 1},
    {K_INT, PM_VOLUME, "VOLUME", "HOW LOUD THE GAME IS.", 0, 100, 5, NULL, "%"},
    {K_BACK},
    END
};
static const MenuRow s_page_states[] = {
    {K_ACTION, PM_STATES_MENU, "SAVE STATE BROWSER", "THE NINE SLOTS WITH THEIR PICTURES (F7)."},
    {K_ACTION, PM_REWIND, "REWIND", "BACK TO A MOMENT OF THE LAST MINUTES OF PLAY (F8)."},
    {K_BACK},
    END
};
static const MenuRow s_page_cheats[] = {
    {K_BOOL, PM_CHEATS_ENABLED, "CHEATS ON", "ALL THE CHEATS BELOW AT ONCE, EACH KEEPING ITS OWN SWITCH.", 0, 1, 1},
    {K_ACTION, PM_CHEAT_RELOAD, "RELOAD CHEAT FILE", "READS THE CHEAT FILE AGAIN AFTER EDITING IT. SWITCHES ARE SAVED TO "
        "THE FILE WHEN THIS MENU CLOSES."},
    {K_CHEAT_LIST},
    {K_BACK},
    END
};
static const MenuRow s_page_controls[] = {
    {K_CHOICE, PM_CTRL_PLAYER, "PLAYER", "WHOSE CONTROLS THE ROWS BELOW ARE.", 0, 1, 1, s_player},
    {K_CHOICE, PM_CTRL_DEVICE, "PLAYS WITH", "WHAT THIS PLAYER PLAYS WITH. BOTH: KEYBOARD AND CONTROLLER.", 0, 3, 1,
        s_device},
    {K_CHOICE, PM_CTRL_PAD_TYPE, "PAD TYPE", "THE GENESIS PAD THIS PLAYER PLUGS IN. SOME GAMES MISBEHAVE WITH 6-BUTTON.",
        0, 1, 1, s_padtype},
    {K_INT, PM_CTRL_DEADZONE, "STICK DEAD ZONE", "HOW FAR A STICK MOVES BEFORE IT COUNTS.", 0, 90, 5, NULL, "%"},
    {K_PAGE, PG_BUTTONS, "BUTTONS", "THIS PLAYER'S KEY AND CONTROLLER INPUT FOR EACH CONTROL."},
    {K_PAGE, PG_RAPID, "RAPID FIRE", "BUTTONS THAT PRESS AGAIN AND AGAIN WHILE HELD."},
    {K_PAGE, PG_HOTKEYS, "HOTKEYS", "THE RUNNER'S OWN KEYS AND BUTTONS."},
    {K_ACTION, PM_CTRL_RESET, "DEFAULTS FOR THIS PLAYER", "THIS PLAYER'S KEYS AND CONTROLLER AS THEY FIRST WERE. PRESS "
        "TWICE.", 0, 0, 0, NULL, NULL, F_CONFIRM, "PRESS AGAIN TO RESET THIS PLAYER'S CONTROLS"},
    {K_BACK},
    END
};
static const MenuRow s_page_buttons[] = {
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
    {K_BIND, PM_BIND_FIRST + 11, "MODE",  BIND_DESC6},
    {K_BACK},
    END
};
static const MenuRow s_page_rapid[] = {
    {K_BOOL, PM_RAPID_FIRST + 0, "A", RAPID_DESC,  0, 1, 1},
    {K_BOOL, PM_RAPID_FIRST + 1, "B", RAPID_DESC,  0, 1, 1},
    {K_BOOL, PM_RAPID_FIRST + 2, "C", RAPID_DESC,  0, 1, 1},
    {K_BOOL, PM_RAPID_FIRST + 3, "X", RAPID_DESC6, 0, 1, 1},
    {K_BOOL, PM_RAPID_FIRST + 4, "Y", RAPID_DESC6, 0, 1, 1},
    {K_BOOL, PM_RAPID_FIRST + 5, "Z", RAPID_DESC6, 0, 1, 1},
    {K_BACK},
    END
};
static const MenuRow s_page_hotkeys[] = {
    {K_BIND, PM_HOTKEY_MENU, "MENU", "OPENS THIS MENU. DELETE CLEARS THE CONTROLLER BUTTON; THE KEY THEN GOES BACK TO "
        "ESC. " BIND_DESC},
    {K_BIND, PM_HOTKEY_SAVE, "SAVE", "SAVES TO THE SLOT ON THE FIRST PAGE." HOTKEY_DESC},
    {K_BIND, PM_HOTKEY_LOAD, "LOAD (HOLD)", "HOLD TO LOAD THE SLOT ON THE FIRST PAGE." HOTKEY_DESC},
    {K_BIND, PM_HOTKEY_FF, "FAST FORWARD", "HOLD TO RUN THE GAME FASTER, WITHOUT SOUND." HOTKEY_DESC},
    {K_BIND, PM_HOTKEY_FULLSCREEN, "FULLSCREEN", "SWITCHES BETWEEN WINDOW AND FULLSCREEN. ALT+ENTER ALSO DOES."
        HOTKEY_DESC},
    {K_BIND, PM_HOTKEY_STATES, "BROWSER", "THE SAVE STATE BROWSER." HOTKEY_DESC},
    {K_BIND, PM_HOTKEY_REWIND, "REWIND", "REWIND." HOTKEY_DESC},
    {K_BACK},
    END
};

typedef struct Page { const char *title; const MenuRow *rows; int parent; } Page;
static const Page s_pages[PG_COUNT] = {
    [PG_MAIN]     = {NULL, s_page_main, -1},
    [PG_DISPLAY]  = {"DISPLAY", s_page_display, PG_MAIN},
    [PG_GRAPHICS] = {"GRAPHICS", s_page_graphics, PG_MAIN},
    [PG_AUDIO]    = {"AUDIO", s_page_audio, PG_MAIN},
    [PG_STATES]   = {"STATES", s_page_states, PG_MAIN},
    [PG_CHEATS]   = {"CHEATS", s_page_cheats, PG_MAIN},
    [PG_CONTROLS] = {"CONTROLS", s_page_controls, PG_MAIN},
    [PG_BUTTONS]  = {"BUTTONS", s_page_buttons, PG_CONTROLS},
    [PG_RAPID]    = {"RAPID FIRE", s_page_rapid, PG_CONTROLS},
    [PG_HOTKEYS]  = {"HOTKEYS", s_page_hotkeys, PG_CONTROLS},
};

#define MAX_ROWS 300
/* The live list: the page's rows with K_CHEAT_LIST replaced by one row per entry of the cheat file (or a single
 * "no cheats" row). */
static int s_open, s_page, s_selected, s_scroll, s_confirm_id = -1, s_capture_id = -1;
static MenuRow s_rows[MAX_ROWS];
static int s_row_count;
#define ROW_COUNT s_row_count

static int expand(const MenuRow *src, MenuRow *dst, int cap)
{
    int n = 0;
    for (const MenuRow *r = src; r->kind != -1 && n < cap; ++r) {
        if (r->kind != K_CHEAT_LIST) { dst[n++] = *r; continue; }
        int c = genesis_cheats_count();
        if (c > 256) c = 256;
        if (!c && n < cap) {
            MenuRow none = {K_ACTION, PM_CHEAT_NONE, "NO CHEATS IN FILE", NULL, 0, 0, 0, NULL, NULL, F_CHEAT};
            dst[n++] = none;
        }
        for (int i = 0; i < c && n < cap; ++i) {
            MenuRow row = {K_BOOL, PM_CHEAT_FIRST + i, genesis_cheats_name(i), NULL, 0, 1, 1, NULL, NULL, F_CHEAT};
            dst[n++] = row;
        }
    }
    return n;
}

static void build_rows(void) { s_row_count = expand(s_pages[s_page].rows, s_rows, MAX_ROWS); }

static int selectable(int r) { return r >= 0 && r < ROW_COUNT && s_rows[r].kind != K_DIVIDER && s_rows[r].kind != K_HEADER; }

static void select_first(void)
{
    s_selected = 0;
    while (s_selected < ROW_COUNT - 1 && !selectable(s_selected)) ++s_selected;
    s_scroll = 0;
}

void pause_menu_rebuild(void)
{
    int id = selectable(s_selected) ? s_rows[s_selected].id : PM_RESUME, kind = selectable(s_selected) ? s_rows[s_selected].kind : K_ACTION;
    build_rows();
    select_first();
    for (int r = 0; r < s_row_count; ++r) if (s_rows[r].id == id && s_rows[r].kind == kind) s_selected = r;
}

/* The family's colours, ARGB (RUNNER_MENUS.md section 6; the save state browser's too) */
#define C_PANEL   0xFF101A31u   /* navy */
#define C_BAR     0xFFB66937u   /* the orange strip along the top */
#define C_GOLD    0xFFF6C66Bu   /* heading, a set value, the chosen row */
#define C_TEXT    0xFFF2F1EAu   /* white */
#define C_DIM     0xFF6F7C96u   /* off, a first choice, a row that cannot be used now */
#define C_RULE    0xFF556481u   /* the lines between groups */
#define C_SEL_BG  0xFF3E5A88u   /* the chosen row */
#define C_HINT    0xFF7483A0u   /* the key hint */

/* The box: 576 wide (90 % of the panel), its height the page's; centred */
#define BOX_W      576
#define BOX_X      ((PANEL_W - BOX_W) / 2)
#define BAR_H      8
#define HEAD_Y     13           /* the heading's capitals, from the box's top */
#define ROWS_Y     34           /* the first row, from the box's top */
#define ROW_H      22           /* a row: capitals 14 high, 4 above */
#define DIVIDER_H  9            /* a group line: 3 below the row above (the page's first: 10 and 4) */
#define DESC_GAP   8            /* the description's first line below the last row */
#define DESC_LINE  10
#define DESC_LINES 3
#define HINT_GAP   4            /* the hint below the description */
#define FOOT_H     17           /* from the hint's top to the box's foot */
#define TEXT_X     (BOX_X + 8)
#define VALUE_R    (BOX_X + BOX_W - 8)   /* values' right edge */
#define SEL_X      (BOX_X + 4)
#define SEL_W      (BOX_W - 8)
#define MAX_SHOWN  15           /* rows (and group lines) in view at once (a long cheat list scrolls) */
#define HINT_TEXT  "UP/DOWN: CHOOSE   LEFT/RIGHT OR ENTER OR A: CHANGE   ESC OR B: %s"

static PauseMenuResult s_result;
static char s_title[48], s_status[96];
static uint32_t s_panel[PANEL_W * PANEL_H];
/* where the rows in view were drawn (the mouse uses it): row index, top */
static int s_shown_row[MAX_SHOWN + 4], s_shown_y[MAX_SHOWN + 4], s_shown_n;

static void open_page(int page, int select_id)
{
    s_page = page;
    s_confirm_id = -1;
    s_status[0] = 0;
    build_rows();
    select_first();
    if (select_id >= 0)
        for (int r = 0; r < ROW_COUNT; ++r)
            if (s_rows[r].kind == K_PAGE && s_rows[r].id == select_id) s_selected = r;
}

void pause_menu_open(const char *title)
{
    s_open = 1;
    s_result = PM_RESULT_NONE;
    s_capture_id = -1;
    snprintf(s_title, sizeof s_title, "%s", title && title[0] ? title : "GENESIS RECOMP");
    for (char *p = s_title; *p; ++p) if (*p >= 'a' && *p <= 'z') *p = (char)(*p - 32);
    open_page(PG_MAIN, -1);   /* on Resume */
}

int pause_menu_is_open(void) { return s_open; }

int pause_menu_capture_id(void) { return s_open ? s_capture_id : -1; }

void pause_menu_capture_end(PauseMenuCapture outcome)
{
    s_capture_id = -1;
    snprintf(s_status, sizeof s_status, "%s",
             outcome == PM_CAPTURE_BOUND ? "SET" : outcome == PM_CAPTURE_CLEARED ? "CLEARED" : "AS IT WAS");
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

static void back(void)
{
    const int parent = s_pages[s_page].parent;
    if (parent < 0) { close_with(PM_RESULT_RESUME); return; }
    open_page(parent, s_page);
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
        const int off = (v - row->min) % step;   /* (a value between the steps, from settings.ini: to the next) */
        if (row->kind == K_INT && off) v = dir > 0 ? v - off : v - off + step;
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
        snprintf(s_status, sizeof s_status, "EDIT THE FILE, THEN RELOAD CHEAT FILE");
        return;
    }
    if (r == 2) close_with(PM_RESULT_RESUME);
    else if (r == 1) snprintf(s_status, sizeof s_status, "DONE");
    else if (row->flags & F_STUB) snprintf(s_status, sizeof s_status, "NOT IMPLEMENTED YET (STUB)");
    else snprintf(s_status, sizeof s_status, "FAILED - SEE CONSOLE LOG");
}

static void keep_in_view(void)
{
    if (s_selected < s_scroll) s_scroll = s_selected;
    if (s_selected >= s_scroll + MAX_SHOWN) s_scroll = s_selected - MAX_SHOWN + 1;
    if (s_scroll > ROW_COUNT - MAX_SHOWN) s_scroll = ROW_COUNT - MAX_SHOWN;
    if (s_scroll < 0) s_scroll = 0;
}

void pause_menu_input(PauseMenuInput in)
{
    if (!s_open || s_capture_id >= 0) return;
    const MenuRow *row = &s_rows[s_selected];
    const int value_row = row->kind == K_BOOL || row->kind == K_CHOICE || row->kind == K_INT;
    int available = (row->kind == K_PAGE || row->kind == K_BACK) ? 1 : pause_menu_host_available((PauseMenuId)row->id);
    if (in != PM_IN_ACCEPT) { s_confirm_id = -1; s_status[0] = 0; }
    switch (in) {
    case PM_IN_BACK:  back(); return;
    case PM_IN_UP:    move_selection(-1); break;
    case PM_IN_DOWN:  move_selection(1); break;
    case PM_IN_PREV_SECTION:
    case PM_IN_NEXT_SECTION:   /* (Page Up / Page Down) a screenful */
        for (int n = 0; n < MAX_SHOWN / 2; ++n) {
            int was = s_selected;
            move_selection(in == PM_IN_PREV_SECTION ? -1 : 1);
            if ((in == PM_IN_PREV_SECTION) != (s_selected < was)) { s_selected = was; break; }
        }
        break;
    case PM_IN_LEFT:
    case PM_IN_RIGHT:
        if (row->kind == K_PAGE && in == PM_IN_RIGHT) { open_page(row->id, -1); return; }
        if (row->kind == K_BACK && in == PM_IN_LEFT) { back(); return; }
        if (!value_row) break;
        if (!available) { snprintf(s_status, sizeof s_status, "NOT AVAILABLE RIGHT NOW"); break; }
        change_value(row, in == PM_IN_LEFT ? -1 : 1, row->kind == K_CHOICE);
        break;
    case PM_IN_ACCEPT:
        if (row->kind == K_PAGE) { open_page(row->id, -1); return; }
        if (row->kind == K_BACK) { back(); return; }
        if (!available) { snprintf(s_status, sizeof s_status, "NOT AVAILABLE RIGHT NOW"); break; }
        if (row->kind == K_BIND) {
            s_confirm_id = -1;
            s_capture_id = row->id;
            snprintf(s_status, sizeof s_status, "PRESS A KEY OR CONTROLLER BUTTON FOR %s. ESC: AS IT WAS, DELETE: NONE",
                     row->label);
        } else if (row->kind == K_ACTION) run_action(row);
        else { s_confirm_id = -1; change_value(row, 1, 1); }
        break;
    }
    keep_in_view();
}

/* Local change: the mouse, as the sibling runners' menus take it. Hovering a row chooses it, a left click does what
 * Enter does there, a right click is Esc and the wheel is Up/Down. A press away from the rows does nothing. */
static int row_at(int x, int y)
{
    if (x < SEL_X || x >= SEL_X + SEL_W) return -1;
    for (int i = 0; i < s_shown_n; ++i)
        if (y >= s_shown_y[i] && y < s_shown_y[i] + ROW_H && selectable(s_shown_row[i])) return s_shown_row[i];
    return -1;
}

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
    const int scroll = s_scroll, page = s_page;   /* (the click acts where it is: the list stays put) */
    pause_menu_input(PM_IN_ACCEPT);
    if (s_open && s_page == page) s_scroll = scroll;
}

/* ---- drawing ------------------------------------------------------------- */

static void fill(int x, int y, int w, int h, uint32_t c) { gen_ovl_fill_rect(s_panel, PANEL_W, PANEL_H, x, y, w, h, c); }
static void text(int x, int y, const char *s, uint32_t c, int scale)
{
    gen_ovl_draw_text(s_panel, PANEL_W, PANEL_H, x, y, s, c, scale);
}
static void text_right(int right, int y, const char *s, uint32_t c, int scale)
{
    text(right - (int)strlen(s) * 8 * scale, y, s, c, scale);
}

/* Word-wrap at scale 1 into at most `lines` lines; returns the lines drawn (draw 0: only count them). */
static int text_wrapped(int x, int y, int width, const char *s, uint32_t c, int lines, int draw)
{
    int cols = width / 8, n_lines = 0;
    char buf[128];
    while (*s && n_lines < lines) {
        int n = (int)strlen(s);
        if (n > cols) {
            n = cols;
            while (n > 0 && s[n] != ' ') --n;
            if (n == 0) n = cols;
        }
        if (n >= (int)sizeof buf) n = (int)sizeof buf - 1;
        memcpy(buf, s, (size_t)n);
        buf[n] = 0;
        if (draw) text(x, y, buf, c, 1);
        s += n;
        while (*s == ' ') ++s;
        y += DESC_LINE;
        ++n_lines;
    }
    return n_lines;
}

/* A value as shown, and whether it reads as set (gold) or off / first choice (grey) */
static int format_value(const MenuRow *row, char *out, size_t cap)
{
    out[0] = 0;
    if ((row->flags & F_CHEAT) && row->kind == K_BOOL && !genesis_cheats_valid(row->id - PM_CHEAT_FIRST)) {
        snprintf(out, cap, "BAD CODE");
        return 0;
    }
    if (row->kind == K_BIND) {
        if (row->id == s_capture_id) { snprintf(out, cap, "..."); return 1; }
        pause_menu_host_bind_label((PauseMenuId)row->id, out, (int)cap);
        for (char *p = out; *p; ++p) if (*p >= 'a' && *p <= 'z') *p = (char)(*p - 32);
        return out[0] && strcmp(out, "NONE") != 0;
    }
    if (row->kind != K_BOOL && row->kind != K_CHOICE && row->kind != K_INT) return 0;
    int v = pause_menu_host_get((PauseMenuId)row->id);
    const char *stub = (row->flags & F_STUB) ? " (STUB)" : "";
    if (row->kind == K_BOOL) snprintf(out, cap, "%s%s", v ? "ON" : "OFF", stub);
    else if (row->kind == K_CHOICE)
        snprintf(out, cap, "%s%s", (v >= row->min && v <= row->max) ? row->choices[v] : "?", stub);
    else snprintf(out, cap, "%d%s%s", v, row->suffix ? row->suffix : "", stub);
    return row->kind == K_INT ? v != row->min : v != 0;
}

/* How many of a page's settings are on (or past their first choice), for its row on the page above */
static int page_on_count(int page)
{
    static MenuRow rows[MAX_ROWS];
    const int n = expand(s_pages[page].rows, rows, MAX_ROWS);
    int on = 0;
    char v[64];
    for (int i = 0; i < n; ++i)
        if ((rows[i].kind == K_BOOL || rows[i].kind == K_CHOICE || rows[i].kind == K_INT) && format_value(&rows[i], v, sizeof v))
            ++on;
    return on;
}

static const char *describe(const MenuRow *sel, char *desc, size_t cap)
{
    if (sel->flags & F_CHEAT) {
        const char *path = genesis_cheats_path(), *base = path;
        for (const char *p = path; *p; ++p) if (*p == '/' || *p == '\\') base = p + 1;
        if (sel->id == PM_CHEAT_NONE)
            snprintf(desc, cap, "ADD CHEATS TO CHEATS/%s (RETROARCH .CHT FORMAT), THEN RELOAD CHEAT FILE.", base);
        else {
            int i = sel->id - PM_CHEAT_FIRST;
            snprintf(desc, cap, "%sCODE: %s", genesis_cheats_valid(i) ? "" : "UNUSABLE - SEE CONSOLE LOG. ",
                     genesis_cheats_code(i));
        }
        for (char *p = desc; *p; ++p) if (*p >= 'a' && *p <= 'z') *p = (char)(*p - 32);
        return desc;
    }
    if (sel->kind == K_BACK) return "BACK TO THE PAGE ABOVE.";
    return sel->desc ? sel->desc : "";
}

const uint32_t *pause_menu_render(int *width, int *height)
{
    memset(s_panel, 0, sizeof s_panel);   /* (transparent: the dimmed game shows around the box) */
    keep_in_view();
    const int first = s_scroll, last = ROW_COUNT < s_scroll + MAX_SHOWN ? ROW_COUNT : s_scroll + MAX_SHOWN;

    /* the page's height: rows, group lines, the description and the hint */
    char desc_buf[256];
    const MenuRow *sel = &s_rows[s_selected];
    const char *desc = describe(sel, desc_buf, sizeof desc_buf);
    int desc_lines = text_wrapped(0, 0, BOX_W - 16, desc, 0, 5, 0);
    if (s_status[0]) desc_lines = 1 + text_wrapped(0, 0, BOX_W - 16, desc, 0, 4, 0);
    if (desc_lines < DESC_LINES) desc_lines = DESC_LINES;
    int body = 0;
    for (int r = first, d = 0; r < last; ++r) body += s_rows[r].kind == K_DIVIDER ? DIVIDER_H + !d++ : ROW_H;
    const int box_h = ROWS_Y + body + DESC_GAP + desc_lines * DESC_LINE + HINT_GAP + FOOT_H;
    const int y0 = (PANEL_H - box_h) / 2;

    fill(BOX_X, y0, BOX_W, box_h, C_PANEL);
    fill(BOX_X, y0, BOX_W, BAR_H, C_BAR);
    text(TEXT_X, y0 + HEAD_Y, s_page == PG_MAIN ? s_title : s_pages[s_page].title, C_GOLD, 2);
    if (first > 0 || last < ROW_COUNT)   /* a long page (cheats) scrolls */
        text_right(VALUE_R, y0 + HEAD_Y + 4, first > 0 && last < ROW_COUNT ? "MORE ABOVE AND BELOW"
                   : first > 0 ? "MORE ABOVE" : "MORE BELOW", C_DIM, 1);

    int y = y0 + ROWS_Y;
    s_shown_n = 0;
    int dividers = 0;
    for (int r = first; r < last; ++r) {
        const MenuRow *row = &s_rows[r];
        if (row->kind == K_DIVIDER) {
            const int first_line = !dividers++;
            fill(TEXT_X, y + 3 + first_line, BOX_W - 16, 1, C_RULE);
            y += DIVIDER_H + first_line;
            continue;
        }
        s_shown_row[s_shown_n] = r;
        s_shown_y[s_shown_n++] = y;
        const int chosen = r == s_selected;
        const int avail = (row->kind == K_PAGE || row->kind == K_BACK) ? 1 : pause_menu_host_available((PauseMenuId)row->id);
        if (chosen) {
            fill(SEL_X, y, SEL_W, ROW_H, C_SEL_BG);
            gen_ovl_stroke_rect(s_panel, PANEL_W, PANEL_H, SEL_X, y, SEL_W, ROW_H, C_GOLD);
        }
        char value[64], label[64];
        int set = 0;
        if (row->kind == K_PAGE) {
            const int on = page_on_count(row->id);
            text_right(VALUE_R, y + 4, ">", on ? C_GOLD : C_DIM, 2);
            if (on) {
                snprintf(value, sizeof value, "%d ON", on);
                text_right(VALUE_R - 32, y + 4, value, C_GOLD, 2);
            }
            value[0] = 0;
        } else set = format_value(row, value, sizeof value);
        {   /* long names: cut to the room left of the value */
            int room = (BOX_W - 16) / 16 - (int)strlen(value) - 1;
            if (room < 4) room = 4;
            snprintf(label, sizeof label, "%s", row->kind == K_BACK ? "BACK" : row->label);
            if ((int)strlen(label) > room) { label[room - 2] = '.'; label[room - 1] = '.'; label[room] = 0; }
        }
        const uint32_t c = !avail ? C_DIM : chosen ? C_GOLD : C_TEXT;
        text(TEXT_X, y + 4, label, c, 2);
        if (value[0])
            text_right(VALUE_R, y + 4, value, !avail || (row->flags & F_STUB) ? C_DIM
                       : row->id == PM_STATE_SLOT ? C_TEXT : set ? C_GOLD : C_DIM, 2);
        y += ROW_H;
    }

    y += DESC_GAP;
    if (s_status[0]) {
        text(TEXT_X, y, s_status, C_GOLD, 1);
        text_wrapped(TEXT_X, y + DESC_LINE, BOX_W - 16, desc, C_TEXT, desc_lines - 1, 1);
    } else text_wrapped(TEXT_X, y, BOX_W - 16, desc, C_TEXT, desc_lines, 1);
    y += desc_lines * DESC_LINE + HINT_GAP;
    char hint[96];
    snprintf(hint, sizeof hint, HINT_TEXT, s_page == PG_MAIN ? "CLOSE" : "BACK");
    text(TEXT_X, y, hint, C_HINT, 1);

    /* Display > Menu opacity: the whole box (letters too) over the dimmed game, as the family's menus blend it */
    int opacity = pause_menu_host_get(PM_MENU_OPACITY);
    if (opacity < 0) opacity = 0;
    if (opacity > 100) opacity = 100;
    const uint32_t alpha = (uint32_t)(opacity * 255 / 100) << 24;
    for (int yy = y0; yy < y0 + box_h && yy < PANEL_H; ++yy)
        for (int x = BOX_X; x < BOX_X + BOX_W; ++x) {
            uint32_t *p = &s_panel[(size_t)yy * PANEL_W + x];
            *p = (*p & 0x00FFFFFFu) | alpha;
        }

    *width = PANEL_W;
    *height = PANEL_H;
    return s_panel;
}
