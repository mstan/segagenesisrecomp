/*
 * gamepad.h — SDL_GameController integration for the shared runner.
 *
 * On Windows, SDL_GameController routes Xbox-family pads through XInput;
 * other pads (PS / Switch Pro / generic HID) work via SDL's controller
 * database. The runner opens whichever controller appears first and uses
 * it as the P1 input source layered ON TOP of the keyboard (logical OR).
 *
 * Lifecycle:
 *   gamepad_init()           — call AFTER SDL_Init() with
 *                              SDL_INIT_GAMECONTROLLER added.
 *   gamepad_handle_event(ev) — call for every SDL_Event the runner polls.
 *                              Handles add/remove and shoulder-edge taps.
 *   gamepad_player_mask(p)        — GPAD_* bit mask of held buttons for player
 *                                   p (0..5), resolved through g_input_map's
 *                                   per-player bindings + deadzone + pad type.
 *   gamepad_turbo_held()          — 1 while Back/View is held.
 *   gamepad_consume_quicksave()   — returns slot 1..9 once per LB press,
 *                                   0 otherwise. (Currently always 1.)
 *   gamepad_consume_quickload()   — a new RB press, for the runner's hold timer.
 *   gamepad_quickload_held()      — continuous eligible RB state.
 *   gamepad_shutdown()
 *
 * The consume_* helpers are edge-triggered: each press fires the slot
 * exactly once even though the runner's event loop polls every frame.
 */
#ifndef RUNNER_GAMEPAD_H
#define RUNNER_GAMEPAD_H

#include <stdint.h>
#include "clowncommon.h"
#include "backend_decls.h"   /* own decls — native builds have no clownmdemu paths */

union SDL_Event;
typedef union SDL_Event SDL_Event;

void gamepad_init(void);
/* Explicit game capability, before polling events. Zero retains two players.
 * Call only at startup or after gamepad_shutdown(). */
void gamepad_init_players(unsigned logical_players);
/* Honor remembered controller models and duplicate-device order. Explicit
 * selections are reserved before automatic seats; keyboard-only seats do
 * not take a controller. Same startup/shutdown contract as above. */
void gamepad_init_assigned_players(unsigned logical_players);
uint32_t gamepad_instance_for_order(const char *guid, unsigned order);
unsigned gamepad_order_for_instance(const char *guid, uint32_t instance);

/* A remembered controller: model GUID string, name, serial (empty when SDL
 * reports none) and one-based order among pads of that model. A port that
 * remembers a serial or name picks its controller by gamepad_identity_pick;
 * one with only a GUID keeps the model/order choice above. */
typedef struct GamepadIdentity {
    char guid[33];
    char name[64];
    char serial[65];
    unsigned order;
} GamepadIdentity;
enum { GAMEPAD_ID_NONE, GAMEPAD_ID_GUID, GAMEPAD_ID_GUID_NAME, GAMEPAD_ID_SERIAL };
/* How well CAND matches WANT: same serial, else same GUID and name, else same
 * GUID, else none. */
int gamepad_identity_rank(const GamepadIdentity *want, const GamepadIdentity *cand);
/* Index in CAND (device order) of the best match, or -1. A serial match is
 * taken first; else the WANT->order-th (default 1) GUID match, counted over
 * all names, or -1 when there are fewer. When that pad's name differs from a
 * remembered name that another GUID match carries, the first such pad. */
int gamepad_identity_pick(const GamepadIdentity *want, const GamepadIdentity *cand, int n);
void gamepad_shutdown(void);
void gamepad_handle_event(const SDL_Event *ev);

/* Local change: re-try joysticks that SDL_GameControllerOpen refused at
 * startup (Switch Pro Controller: "Couldn't setup USB mode"). Safe to call
 * every main-loop iteration; it rate-limits itself. */
void gamepad_retry_open(void);

/* GPAD_* (genesis_bus.h) bit mask of currently-held buttons for player 0..5,
 * resolved via that player's bindings in g_input_map. Returns 0 when no
 * controller is assigned to that player. */
uint16_t gamepad_player_mask(int player);
int gamepad_player_connected(int player);

int     gamepad_turbo_held(void);
int     gamepad_p1_button_held(int button);   /* Local change */
int     gamepad_consume_quicksave(void);
int     gamepad_consume_quickload(void);
int     gamepad_consume_rewind(void);
/* Continuous physical P1 RB, only in 3-button mode and without Back/View. */
int     gamepad_quickload_held(void);
/* Read before handling the event, while the original P1 assignment is valid. */
int     gamepad_cancels_quickload(const SDL_Event *event);

/* Physical P1 buttons for the modal save/rewind overlays. */
enum {
    GP_OVERLAY_BACK = 1u << 0, GP_OVERLAY_R3 = 1u << 1,
    GP_OVERLAY_RB = 1u << 2, GP_OVERLAY_UP = 1u << 3,
    GP_OVERLAY_DOWN = 1u << 4, GP_OVERLAY_LEFT = 1u << 5,
    GP_OVERLAY_RIGHT = 1u << 6, GP_OVERLAY_A = 1u << 7,
    GP_OVERLAY_B = 1u << 8, GP_OVERLAY_X = 1u << 9
};
uint32_t gamepad_overlay_mask(void);

#endif /* RUNNER_GAMEPAD_H */
