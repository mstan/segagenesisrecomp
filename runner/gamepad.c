/*
 * gamepad.c — SDL_GameController integration for the shared runner.
 *
 * See gamepad.h for the public API. We use SDL_GameController so a single code
 * path covers XInput (Xbox pads on Windows), HID (PS / Switch Pro), and SDL's
 * controller database.
 *
 * Two controllers by default; games may opt into up to six logical players in plug
 * order. Each player's button mask is resolved through g_input_map's rebindable
 * per-player bindings (set in the launcher), plus an always-on left-analog-stick
 * -> d-pad convenience. The quicksave / quickload / turbo shortcuts live on
 * player 0's shoulder / Back buttons, but only while player 0 is a 3-button pad
 * (6-button mode hands those buttons to Y / Z / Mode).
 */

#include "gamepad.h"
#ifdef __SWITCH__
#include <recomp_platform.h>
#endif
#include "input_map.h"
#include <recomp_input.h>

#include "sdl_compat.h"
#include <stdio.h>
#include <string.h>

static SDL_GameController *s_pad[INPUT_MAX_PLAYERS];
static SDL_JoystickID s_pad_jid[INPUT_MAX_PLAYERS] = { -1, -1, -1, -1, -1, -1 };
static unsigned s_player_limit = 2;
static int s_use_assignments;

/* Local change: a pad that SDL_GameControllerOpen rejects at startup used to
 * be dropped for the whole session.  The Nintendo Switch Pro Controller hits
 * this with "Couldn't setup USB mode": SDL's HIDAPI driver has to send the
 * HID feature report that switches the pad from Bluetooth to USB protocol,
 * and that write fails when the pad has just woken up.  The pad is openable
 * a moment later, so keep the device index and retry from the main loop.
 * Without this, a generic port's controls look completely dead. */
static int s_retry_index[INPUT_MAX_PLAYERS];
static int s_retry_count = 0;
static Uint32 s_retry_tick = 0;
static int s_retry_attempts = 0;
static int s_retry_gave_up = 0;

#define GP_RETRY_INTERVAL_MS 500u
#define GP_RETRY_MAX_ATTEMPTS 12

/* Device indices. SDL2 addresses attached joysticks by index; SDL3 has only
 * instance ids (0 is invalid). Under SDL3, gp_device_count() takes a snapshot
 * of the joystick list and an index means a position in that snapshot, the
 * same order SDL2's indices follow. The SDL2 names below are SDL's own. */
#if GENESIS_SDL3
static SDL_JoystickID *s_device_ids;
static int s_device_count;

static int gp_device_count(void)
{
    SDL_free(s_device_ids);
    s_device_ids = SDL_GetJoysticks(&s_device_count);
    if (!s_device_ids) s_device_count = 0;
    return s_device_count;
}

static SDL_JoystickID gp_device_id(int index)
{
    return index >= 0 && index < s_device_count ? s_device_ids[index] : 0;
}

static int gp_device_index(SDL_JoystickID jid)
{
    for (int i = 0, n = gp_device_count(); i < n; ++i)
        if (s_device_ids[i] == jid) return i;
    return -1;
}

#define GP_DEVICE_COUNT gp_device_count
#define GP_DEVICE_ID gp_device_id
#define GP_DEVICE_IS_GAMEPAD(index) SDL_IsGamepad(gp_device_id(index))
#define GP_DEVICE_OPEN(index) SDL_OpenGamepad(gp_device_id(index))
#define GP_DEVICE_GUID(index) SDL_GetJoystickGUIDForID(gp_device_id(index))
#define GP_DEVICE_NAME(index) SDL_GetGamepadNameForID(gp_device_id(index))
#define GP_GUID_STRING SDL_GUIDToString
#define GP_JID_INVALID(jid) jid == 0
#else
#define GP_DEVICE_COUNT SDL_NumJoysticks
#define GP_DEVICE_ID SDL_JoystickGetDeviceInstanceID
#define GP_DEVICE_IS_GAMEPAD SDL_IsGameController
#define GP_DEVICE_OPEN SDL_GameControllerOpen
#define GP_DEVICE_GUID SDL_JoystickGetDeviceGUID
#define GP_DEVICE_NAME SDL_GameControllerNameForIndex
#define GP_GUID_STRING SDL_JoystickGetGUIDString
#define GP_JID_INVALID(jid) jid < 0
#endif

/* Edge-triggered shoulder latches (consumed by main loop once per press). */
static int s_pending_save = 0;
static int s_pending_load = 0;
static int s_pending_rewind;

static int note_retry_index(int joystick_index)
{
    for (int i = 0; i < s_retry_count; i++)
        if (s_retry_index[i] == joystick_index) return 0;
    if (s_retry_count < INPUT_MAX_PLAYERS) {
        s_retry_index[s_retry_count++] = joystick_index;
        return 1;
    }
    return 0;
}

static int shortcut_button(int configured,int original)
{
    if(!g_input_map.shortcuts.enabled || !(g_input_map.p[0].device&INPUT_DEV_GAMEPAD))return -1;
    if(configured==INPUT_SHORTCUT_ORIGINAL)
        return g_input_map.p[0].pad_type==PAD_6BUTTON?-1:original;
    return configured>=0&&configured<SDL_CONTROLLER_BUTTON_MAX?configured:-1;
}

static int open_pad_at(int joystick_index, unsigned slot)
{
    if (s_pad[slot] || !GP_DEVICE_IS_GAMEPAD(joystick_index)) return 0;
#ifdef __SWITCH__
    if (!rp_controller_connected(joystick_index)) return 0;
#endif
    const SDL_JoystickID jid = GP_DEVICE_ID(joystick_index);
    if (GP_JID_INVALID(jid)) return 0;
    for (int i = 0; i < INPUT_MAX_PLAYERS; ++i)
        if (s_pad[i] && s_pad_jid[i] == jid) return 0;
    SDL_GameController *c = GP_DEVICE_OPEN(joystick_index);
    if (!c) {
        fprintf(stderr, "[gamepad] SDL_GameControllerOpen(%d): %s\n",
                joystick_index, SDL_GetError());
        if (note_retry_index(joystick_index))
            fprintf(stderr, "[gamepad] Joystick %d is not usable yet; keyboard input "
                            "(arrows, Z/X/C, Return) still works. Retrying shortly.\n",
                    joystick_index);
        return 0;
    }
    if (SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(c)) != jid) {
        SDL_GameControllerClose(c);
        return 0;
    }
    s_pad[slot]     = c;
    s_pad_jid[slot] = jid;
    fprintf(stderr, "[gamepad] P%u: %s\n", slot + 1, SDL_GameControllerName(c));
    return 1;
}

static void open_pad_index(int joystick_index)
{
    for (unsigned i = 0; i < s_player_limit; ++i) {
        if (s_pad[i]) continue;
        open_pad_at(joystick_index, i);
        return;
    }
}

static int model_matches(int index, const char *guid)
{
    char text[33];
    if (!guid || !*guid || !GP_DEVICE_IS_GAMEPAD(index)) return 0;
    GP_GUID_STRING(GP_DEVICE_GUID(index), text, sizeof text);
    return !SDL_strcasecmp(text, guid);
}

static uint32_t instance_at(int index)
{
    const SDL_JoystickID instance = GP_DEVICE_ID(index);
    return GP_JID_INVALID(instance) ? 0 : (uint32_t)instance + 1u;
}

uint32_t gamepad_instance_for_order(const char *guid, unsigned order)
{
    if (!order) order = 1;
    for (int i = 0, n = GP_DEVICE_COUNT(); i < n; ++i)
        if (model_matches(i, guid) && --order == 0) return instance_at(i);
    return 0;
}

unsigned gamepad_order_for_instance(const char *guid, uint32_t instance)
{
    unsigned order = 0;
    for (int i = 0, n = GP_DEVICE_COUNT(); i < n; ++i) {
        if (!model_matches(i, guid)) continue;
        ++order;
        if (instance_at(i) == instance) return order;
    }
    return 0;
}

int gamepad_identity_rank(const GamepadIdentity *want, const GamepadIdentity *cand)
{
    if (!want || !cand) return GAMEPAD_ID_NONE;
    if (want->serial[0] && !strcmp(want->serial, cand->serial)) return GAMEPAD_ID_SERIAL;
    if (!want->guid[0] || SDL_strcasecmp(want->guid, cand->guid)) return GAMEPAD_ID_NONE;
    return want->name[0] && !strcmp(want->name, cand->name) ? GAMEPAD_ID_GUID_NAME : GAMEPAD_ID_GUID;
}

int gamepad_identity_pick(const GamepadIdentity *want, const GamepadIdentity *cand, int n)
{
    /* A serial names one pad. Otherwise the order counts every pad of the
     * model, as in gamepad_instance_for_order; the name only redirects when
     * the order-th pad carries another name and a pad with the name is
     * attached. */
    unsigned order = want && want->order ? want->order : 1;
    int ordered = -1, named = -1;
    for (int i = 0; i < n; ++i) {
        const int rank = gamepad_identity_rank(want, &cand[i]);
        if (rank == GAMEPAD_ID_SERIAL) return i;
        if (rank == GAMEPAD_ID_NONE) continue;
        if (--order == 0) ordered = i;
        if (rank == GAMEPAD_ID_GUID_NAME && named < 0) named = i;
    }
    if (ordered >= 0 && want->name[0] && named >= 0 &&
        gamepad_identity_rank(want, &cand[ordered]) != GAMEPAD_ID_GUID_NAME)
        return named;
    return ordered;
}

static void copy_text(char *dst, size_t size, const char *src)
{
    SDL_strlcpy(dst, src ? src : "", size);
}

/* SDL2 reads a serial only from an open controller. Opening is reference
 * counted, so a pad already held by a port stays open. */
static int identity_at(int index, int want_serial, GamepadIdentity *out)
{
    SDL_memset(out, 0, sizeof *out);
    if (!GP_DEVICE_IS_GAMEPAD(index)) return 0;
    GP_GUID_STRING(GP_DEVICE_GUID(index), out->guid, sizeof out->guid);
    copy_text(out->name, sizeof out->name, GP_DEVICE_NAME(index));
    if (want_serial) {
        SDL_GameController *c = GP_DEVICE_OPEN(index);
        if (c) {
            copy_text(out->serial, sizeof out->serial, SDL_GameControllerGetSerial(c));
            SDL_GameControllerClose(c);
        }
    }
    return 1;
}

/* *EXACT is set when the pick is the remembered serial. */
static uint32_t instance_for_identity(const PlayerInput *player, int *exact)
{
    enum { MAX_CANDIDATES = 16 };
    GamepadIdentity want = {0}, cand[MAX_CANDIDATES];
    int index[MAX_CANDIDATES], n = 0;
    copy_text(want.guid, sizeof want.guid, player->gamepad_guid);
    copy_text(want.name, sizeof want.name, player->gamepad_name);
    copy_text(want.serial, sizeof want.serial, player->gamepad_serial);
    want.order = player->gamepad_order;
    for (int i = 0, count = GP_DEVICE_COUNT(); i < count && n < MAX_CANDIDATES; ++i)
        if (identity_at(i, want.serial[0] != 0, &cand[n])) index[n++] = i;
    const int pick = gamepad_identity_pick(&want, cand, n);
    if (pick < 0) return 0;
    *exact = gamepad_identity_rank(&want, &cand[pick]) == GAMEPAD_ID_SERIAL;
    return instance_at(index[pick]);
}

/* The first time a port opens a pad of its remembered model, note that pad's
 * serial and name so a later launch can tell identical models apart. A pad
 * CHOSEN in this session (the title set gamepad_instance) replaces what was
 * remembered: the old serial would take the seat back at the next launch. A pad
 * the engine filled in for an absent one never does. */
static void remember_identity(PlayerInput *player, unsigned port, int chosen)
{
    SDL_GameController *c = s_pad[port];
    char guid[33];
    if (!c || (!chosen && (player->gamepad_serial[0] || player->gamepad_name[0]))) return;
    GP_GUID_STRING(SDL_JoystickGetGUID(SDL_GameControllerGetJoystick(c)), guid, sizeof guid);
    if (SDL_strcasecmp(guid, player->gamepad_guid)) return;
    copy_text(player->gamepad_name, sizeof player->gamepad_name, SDL_GameControllerName(c));
    copy_text(player->gamepad_serial, sizeof player->gamepad_serial, SDL_GameControllerGetSerial(c));
}

static int open_instance(PlayerInput *player, unsigned port, uint32_t choice, int count)
{
    for (int i = 0; choice && i < count; ++i) {
        if (instance_at(i) == choice && open_pad_at(i, port)) {
            const int chosen = player->gamepad_instance == choice && player->gamepad_filled != choice;
            player->gamepad_instance = choice;
            if (!chosen) player->gamepad_filled = choice;
            remember_identity(player, port, chosen);
            return 1;
        }
    }
    return 0;
}

static int instance_held(uint32_t instance)
{
    for (int p = 0; instance && p < INPUT_MAX_PLAYERS; ++p)
        if (s_pad[p] && (uint32_t)s_pad_jid[p] + 1u == instance) return 1;
    return 0;
}

static void open_assigned_pads(void)
{
    const int count = GP_DEVICE_COUNT();
    uint32_t choice[INPUT_MAX_PLAYERS] = {0};
    int exact[INPUT_MAX_PLAYERS] = {0};
    for (unsigned port = 0; port < s_player_limit; ++port) {
        const PlayerInput *player = &g_input_map.p[port];
        if (!(player->device & INPUT_DEV_GAMEPAD) || !player->gamepad_guid[0] || s_pad[port])
            continue;
        choice[port] = player->gamepad_instance;
        exact[port] = gamepad_order_for_instance(player->gamepad_guid, choice[port]) != 0;
        if (!exact[port])
            choice[port] = player->gamepad_serial[0] || player->gamepad_name[0]
                ? instance_for_identity(player, &exact[port])
                : gamepad_instance_for_order(player->gamepad_guid, player->gamepad_order);
    }
    /* Reserve selected physical pads before filling automatic ports: first the
     * exact ones (a live instance or a remembered serial) on every port, then
     * the name and order choices, so a fallback never takes a pad another
     * port names exactly. */
    for (int pass = 1; pass >= 0; --pass)
        for (unsigned port = 0; port < s_player_limit; ++port)
            if (choice[port] && exact[port] == pass && !s_pad[port])
                open_instance(&g_input_map.p[port], port, choice[port], count);
    for (unsigned port = 0; port < s_player_limit; ++port) {
        PlayerInput *player = &g_input_map.p[port];
        if (!(player->device & INPUT_DEV_GAMEPAD) || !player->gamepad_guid[0] ||
            !(player->gamepad_instance || instance_held(choice[port])) || s_pad[port])
            continue;
        /* A reconnected identical pad can have a new index, and a chosen pad
         * can be held by a port that named it exactly. Leave devices
         * assigned to the other ports in place and fill the vacancy. */
        for (int i = 0; i < count; ++i) {
            if (model_matches(i, player->gamepad_guid) && open_pad_at(i, port)) {
                player->gamepad_instance = player->gamepad_filled = instance_at(i);
                remember_identity(player, port, 0);
                break;
            }
        }
    }
    for (unsigned port = 0; port < s_player_limit; ++port) {
        const PlayerInput *player = &g_input_map.p[port];
        if (!(player->device & INPUT_DEV_GAMEPAD) || player->gamepad_guid[0] || s_pad[port])
            continue;
        for (int i = 0; i < count; ++i)
            if (open_pad_at(i, port)) break;
    }
}

static void close_pad_by_jid(SDL_JoystickID jid)
{
    for (int i = 0; i < INPUT_MAX_PLAYERS; i++) {
        if (s_pad[i] && s_pad_jid[i] == jid) {
            fprintf(stderr, "[gamepad] P%d removed: %s\n", i + 1,
                    SDL_GameControllerName(s_pad[i]));
            SDL_GameControllerClose(s_pad[i]);
            s_pad[i]     = NULL;
            s_pad_jid[i] = -1;
            if (i == 0) s_pending_save=s_pending_load=s_pending_rewind=0;
        }
    }
}

void gamepad_init(void)
{
    gamepad_init_players(2);
}

void gamepad_init_players(unsigned logical_players)
{
    s_use_assignments = 0;
    s_player_limit = logical_players ? logical_players : 2;
    if (s_player_limit > INPUT_MAX_PLAYERS) s_player_limit = INPUT_MAX_PLAYERS;
    s_retry_count = 0;
    s_retry_tick = 0;
    s_retry_attempts = 0;
    s_retry_gave_up = 0;
    /* Walk the already-attached joysticks so pads plugged in before the window
     * opened still work without waiting for a re-plug. */
    int n = GP_DEVICE_COUNT();
    for (int i = 0; i < n; i++) open_pad_index(i);
}

void gamepad_init_assigned_players(unsigned logical_players)
{
    s_use_assignments = 1;
    s_player_limit = logical_players ? logical_players : 2;
    if (s_player_limit > INPUT_MAX_PLAYERS) s_player_limit = INPUT_MAX_PLAYERS;
    s_retry_count = 0;
    s_retry_tick = 0;
    s_retry_attempts = 0;
    s_retry_gave_up = 0;
    open_assigned_pads();
}

/* Local change: re-try the joysticks that SDL_GameControllerOpen refused at
 * startup.  Call once per main-loop iteration; it rate-limits itself to one
 * pass every 500 ms and gives up after 12 passes so a genuinely broken pad
 * stops being polled.  A pad is matched by its joystick instance id, so a
 * shifted device list or a pad opened meanwhile is handled. */
static int pad_open_for_jid(SDL_JoystickID jid)
{
    for (int p = 0; p < INPUT_MAX_PLAYERS; p++)
        if (s_pad[p] && s_pad_jid[p] == jid) return 1;
    return 0;
}

void gamepad_retry_open(void)
{
    /* SDL on Switch reserves slots even when their pads are disconnected.
     * Recheck those slots because a reconnect may have no SDL device event. */
#ifdef __SWITCH__
    Uint32 tick = SDL_GetTicks();
    if (s_retry_tick && tick - s_retry_tick < GP_RETRY_INTERVAL_MS) return;
    s_retry_tick = tick;
    int count = SDL_NumJoysticks();
    for (int i = 0; i < count; ++i) {
        SDL_JoystickID id = SDL_JoystickGetDeviceInstanceID(i);
        if (id >= 0 && pad_open_for_jid(id) && !rp_controller_connected(i))
            close_pad_by_jid(id);
    }
    if (s_use_assignments) open_assigned_pads();
    else for (int i = 0; i < count; ++i) open_pad_index(i);
    return;
#endif
    if (s_retry_count == 0 || s_retry_gave_up) return;

    Uint32 now = SDL_GetTicks();
    if (s_retry_tick != 0 && now - s_retry_tick < GP_RETRY_INTERVAL_MS) return;
    s_retry_tick = now;

    if (++s_retry_attempts > GP_RETRY_MAX_ATTEMPTS) {
        s_retry_gave_up = 1;
        fprintf(stderr, "[gamepad] Giving up on %d joystick(s); keyboard input "
                        "is still available.\n", s_retry_count);
        return;
    }

    int kept = 0;
    for (int i = 0; i < s_retry_count; i++) {
        int idx = s_retry_index[i];
        if (idx >= GP_DEVICE_COUNT()) continue;            /* unplugged */
        SDL_JoystickID jid = GP_DEVICE_ID(idx);
        if (GP_JID_INVALID(jid) || pad_open_for_jid(jid)) continue;     /* gone / assigned meanwhile */
        if (GP_DEVICE_IS_GAMEPAD(idx)) {
            if (s_use_assignments) open_assigned_pads();
            else open_pad_index(idx);
            if (pad_open_for_jid(jid)) continue;            /* opened: drop it */
        }
        s_retry_index[kept++] = idx;
    }
    s_retry_count = kept;
}

void gamepad_shutdown(void)
{
    for (int i = 0; i < INPUT_MAX_PLAYERS; i++) {
        if (s_pad[i]) SDL_GameControllerClose(s_pad[i]);
        s_pad[i]     = NULL;
        s_pad_jid[i] = -1;
    }
    s_retry_count = 0;
    s_retry_attempts = 0;
    s_retry_gave_up = 0;
    s_pending_save = 0;
    s_pending_load = 0;
    s_pending_rewind=0;
    s_player_limit = 2;
    s_use_assignments = 0;
#if GENESIS_SDL3
    SDL_free(s_device_ids);
    s_device_ids = NULL;
    s_device_count = 0;
#endif
}

void gamepad_handle_event(const SDL_Event *ev)
{
    if (!ev) return;
    if (gamepad_cancels_quickload(ev)) s_pending_load = 0;
    switch (ev->type) {
        case SDL_CONTROLLERDEVICEADDED:
            /* cdevice.which is a joystick index here (not an instance id). */
            if (s_use_assignments) open_assigned_pads();
#if GENESIS_SDL3
            else {   /* SDL3 reports an instance id, not an index. */
                int index = gp_device_index(ev->gdevice.which);
                if (index >= 0) open_pad_index(index);
            }
#else
            else open_pad_index(ev->cdevice.which);
#endif
            break;
        case SDL_CONTROLLERDEVICEREMOVED:
            /* cdevice.which is an instance id on REMOVED. */
            close_pad_by_jid((SDL_JoystickID)ev->GENESIS_SDL_CDEVICE.which);
            break;
        case SDL_CONTROLLERBUTTONDOWN:
            /* Quicksave / quickload taps from player 1's shoulders — only when
             * P1 is a 3-button pad (6-button uses LB/RB for Y/Z). */
            if (s_pad[0] && ev->GENESIS_SDL_CBUTTON.which == s_pad_jid[0]) {
                const InputShortcuts *s=&g_input_map.shortcuts;
                if (ev->GENESIS_SDL_CBUTTON.button == shortcut_button(s->save_button,SDL_CONTROLLER_BUTTON_LEFTSHOULDER))
                    s_pending_save = 1;
                else if (ev->GENESIS_SDL_CBUTTON.button == shortcut_button(s->load_button,SDL_CONTROLLER_BUTTON_RIGHTSHOULDER) &&
                         (s->load_button!=INPUT_SHORTCUT_ORIGINAL || !SDL_GameControllerGetButton(s_pad[0], SDL_CONTROLLER_BUTTON_BACK)))
                    s_pending_load = 1;
                else if(ev->GENESIS_SDL_CBUTTON.button==shortcut_button(s->rewind_button,-1))s_pending_rewind=1;
            }
            break;
        default:
            break;
    }
}

/* Deadzone (SDL axis units) for a player's analog sticks, from the launcher. */
static int player_deadzone(int player)
{
    int pct = g_input_map.p[player].deadzone_pct;
    if (pct < 0) pct = 0; else if (pct > 100) pct = 100;
    return pct * 32767 / 100;
}

static int bind_held(SDL_GameController *c, const GamepadBind *bind, int deadzone)
{
    if (!c) return 0;
    ri_device snapshot = {0};
    uint32_t binding = 0;
    if (bind->kind == GP_BIND_BUTTON && (unsigned)bind->code < 32) {
        if (SDL_GameControllerGetButton(c, (SDL_GameControllerButton)bind->code))
            snapshot.buttons = 1u << bind->code;
        binding = RI_BUTTON(bind->code);
    } else if (bind->kind == GP_BIND_AXIS && (unsigned)bind->code < RI_MAX_AXES) {
        snapshot.axes[bind->code] = SDL_GameControllerGetAxis(c, (SDL_GameControllerAxis)bind->code);
        binding = RI_AXIS(bind->code, bind->axis_dir >= 0);
    }
    return ri_binding_held(&snapshot, binding, deadzone);
}

uint16_t gamepad_player_mask(int player)
{
    if (player < 0 || player >= INPUT_MAX_PLAYERS) return 0;
    SDL_GameController *c = s_pad[player];
    if (!c) return 0;

    const PlayerInput *pi = &g_input_map.p[player];
    const int dz = player_deadzone(player);
    uint16_t m = 0;

    for (int b = 0; b < GB_COUNT; b++) {
        /* In 3-button mode the X/Y/Z/Mode binds are inert. */
        if (pi->pad_type != PAD_6BUTTON && b >= GB_X) continue;
        if(!player && g_input_map.shortcuts.enabled && pi->pad[b].kind==GP_BIND_BUTTON &&
           (pi->pad[b].code==g_input_map.shortcuts.save_button ||
            pi->pad[b].code==g_input_map.shortcuts.load_button ||
            pi->pad[b].code==g_input_map.shortcuts.rewind_button))continue;
        if(!player && pi->pad[b].kind==GP_BIND_BUTTON &&   /* Local change */
           (pi->pad[b].code==g_input_map.shortcuts.ff_button ||
            pi->pad[b].code==g_input_map.shortcuts.menu_button ||
            pi->pad[b].code==g_input_map.shortcuts.states_button ||
            pi->pad[b].code==g_input_map.shortcuts.fs_button))continue;
        if (bind_held(c, &pi->pad[b], dz))
            m |= input_button_bit((GenesisButton)b);
    }

    /* Always-on convenience: left analog stick -> d-pad directions. */
    int lx = SDL_GameControllerGetAxis(c, SDL_CONTROLLER_AXIS_LEFTX);
    int ly = SDL_GameControllerGetAxis(c, SDL_CONTROLLER_AXIS_LEFTY);
    if (lx < -dz) m |= input_button_bit(GB_LEFT);
    if (lx >  dz) m |= input_button_bit(GB_RIGHT);
    if (ly < -dz) m |= input_button_bit(GB_UP);
    if (ly >  dz) m |= input_button_bit(GB_DOWN);

    return m;
}

int gamepad_player_connected(int player)
{
    return player >= 0 && player < INPUT_MAX_PLAYERS && s_pad[player] &&
        SDL_GameControllerGetAttached(s_pad[player]);
}

/* Local change: 1 while player 1's controller holds `button` (an SDL
 * controller button; negative = none). */
int gamepad_p1_button_held(int button)
{
    if (!s_pad[0] || button < 0 || button >= SDL_CONTROLLER_BUTTON_MAX ||
        !(g_input_map.p[0].device & INPUT_DEV_GAMEPAD)) return 0;
    return SDL_GameControllerGetButton(s_pad[0], (SDL_GameControllerButton)button);
}

int gamepad_turbo_held(void)
{
    /* Local change: player 1's FAST FORWARD button (pause menu, Controls).
     * "original" is Back/View, 3-button mode only (6-button uses it for Mode). */
    int b = g_input_map.shortcuts.ff_button;
    if (!s_pad[0] || b == INPUT_SHORTCUT_NONE) return 0;
    if (b == INPUT_SHORTCUT_ORIGINAL) {
        if (g_input_map.p[0].pad_type == PAD_6BUTTON) return 0;
        b = SDL_CONTROLLER_BUTTON_BACK;
    }
    return b >= 0 && SDL_GameControllerGetButton(s_pad[0], (SDL_GameControllerButton)b);
}

uint32_t gamepad_overlay_mask(void)
{
    SDL_GameController *c = s_pad[0];
    if (!c) return 0;
    static const struct { SDL_GameControllerButton button; uint32_t bit; } map[] = {
        { SDL_CONTROLLER_BUTTON_BACK, GP_OVERLAY_BACK },
        { SDL_CONTROLLER_BUTTON_RIGHTSTICK, GP_OVERLAY_R3 },
        { SDL_CONTROLLER_BUTTON_RIGHTSHOULDER, GP_OVERLAY_RB },
        { SDL_CONTROLLER_BUTTON_DPAD_UP, GP_OVERLAY_UP },
        { SDL_CONTROLLER_BUTTON_DPAD_DOWN, GP_OVERLAY_DOWN },
        { SDL_CONTROLLER_BUTTON_DPAD_LEFT, GP_OVERLAY_LEFT },
        { SDL_CONTROLLER_BUTTON_DPAD_RIGHT, GP_OVERLAY_RIGHT },
#ifdef __SWITCH__
        /* SDL maps by physical position. Nintendo accepts with the right button. */
        { SDL_CONTROLLER_BUTTON_B, GP_OVERLAY_A },
        { SDL_CONTROLLER_BUTTON_A, GP_OVERLAY_B },
#else
        { SDL_CONTROLLER_BUTTON_A, GP_OVERLAY_A },
        { SDL_CONTROLLER_BUTTON_B, GP_OVERLAY_B },
#endif
        { SDL_CONTROLLER_BUTTON_X, GP_OVERLAY_X }
    };
    uint32_t mask = 0;
    for (unsigned i = 0; i < sizeof map / sizeof map[0]; ++i)
        if (SDL_GameControllerGetButton(c, map[i].button)) mask |= map[i].bit;
    return mask;
}

int gamepad_consume_quicksave(void)
{
    if (!s_pending_save) return 0;
    s_pending_save = 0;
    return g_input_map.shortcuts.enabled;   /* slot 1 */
}

int gamepad_consume_quickload(void)
{
    if (!s_pending_load) return 0;
    s_pending_load = 0;
    return g_input_map.shortcuts.enabled;   /* slot 1 */
}
int gamepad_consume_rewind(void)
{int pending=s_pending_rewind;s_pending_rewind=0;return pending&&g_input_map.shortcuts.enabled;}

int gamepad_quickload_held(void)
{
    int b=shortcut_button(g_input_map.shortcuts.load_button,SDL_CONTROLLER_BUTTON_RIGHTSHOULDER);
    return gamepad_player_connected(0) && b>=0 &&
        (g_input_map.shortcuts.load_button!=INPUT_SHORTCUT_ORIGINAL ||
         !SDL_GameControllerGetButton(s_pad[0], SDL_CONTROLLER_BUTTON_BACK)) &&
        SDL_GameControllerGetButton(s_pad[0],(SDL_GameControllerButton)b);
}

int gamepad_cancels_quickload(const SDL_Event *ev)
{
    if (!ev || !s_pad[0]) return 0;
    if (ev->type == SDL_CONTROLLERDEVICEREMOVED)
        return ev->GENESIS_SDL_CDEVICE.which == s_pad_jid[0];
    if (ev->type != SDL_CONTROLLERBUTTONDOWN && ev->type != SDL_CONTROLLERBUTTONUP)
        return 0;
    return ev->GENESIS_SDL_CBUTTON.which == s_pad_jid[0] &&
        ((ev->type == SDL_CONTROLLERBUTTONUP &&
          ev->GENESIS_SDL_CBUTTON.button == shortcut_button(g_input_map.shortcuts.load_button,SDL_CONTROLLER_BUTTON_RIGHTSHOULDER)) ||
         (ev->type == SDL_CONTROLLERBUTTONDOWN &&
          g_input_map.shortcuts.load_button==INPUT_SHORTCUT_ORIGINAL && ev->GENESIS_SDL_CBUTTON.button == SDL_CONTROLLER_BUTTON_BACK));
}
