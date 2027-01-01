#define SDL_MAIN_HANDLED 1
#include "../../runner/sdl_compat.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
/* Virtual pads: SDL2 returns a device index (>= 0), SDL3 an instance id
 * (0 on failure). */
#if GENESIS_SDL3
static int attach_virtual_pad(void)
{
    SDL_VirtualJoystickDesc desc;
    SDL_INIT_INTERFACE(&desc);
    desc.type = SDL_JOYSTICK_TYPE_GAMEPAD; desc.naxes = 6; desc.nbuttons = 15;
    const SDL_JoystickID id = SDL_AttachVirtualJoystick(&desc);
    return id ? (int)id : -1;
}
#define ATTACH_VIRTUAL_PAD() attach_virtual_pad()
#define DEVICE_GUID_STRING(pad, text, size) SDL_GUIDToString(SDL_GetJoystickGUIDForID(pad), text, size)
/* SDL3 returns bool here; keep the SDL2 0-on-success checks below. */
#undef SDL_JoystickSetVirtualButton
#define SDL_JoystickSetVirtualButton(joystick, button, value) \
    GENESIS_SDL_RC(SDL_SetJoystickVirtualButton(joystick, button, value))
#undef SDL_GameControllerGetSerial   /* an old name; test_serial below */
#else
#define ATTACH_VIRTUAL_PAD() SDL_JoystickAttachVirtual(SDL_JOYSTICK_TYPE_GAMECONTROLLER, 6, 15, 0)
#define DEVICE_GUID_STRING(pad, text, size) SDL_JoystickGetGUIDString(SDL_JoystickGetDeviceGUID(pad), text, size)
#endif
/* Virtual pads report no serial. Give each one a serial by instance id, so
 * two identical models differ only by serial, as two physical pads do. */
static SDL_JoystickID serial_jid[2];
static const char *serial_text[2];
static const char *test_serial(SDL_GameController *c)
{
    const SDL_JoystickID jid = SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(c));
    for (int i = 0; i < 2; ++i)
        if (serial_text[i] && serial_jid[i] == jid) return serial_text[i];
    return NULL;
}
#define SDL_GameControllerGetSerial test_serial
#include "gamepad.c"
#undef SDL_GameControllerGetSerial
#include "app_config.h"

#define CHECK(c) do{if(!(c)){fprintf(stderr,"line %d: %s (%s)\n",__LINE__,#c,SDL_GetError());exit(1);}}while(0)

static GamepadIdentity id(const char *guid, const char *name, const char *serial, unsigned order)
{
    GamepadIdentity out = {0};
    SDL_strlcpy(out.guid, guid, sizeof out.guid);
    SDL_strlcpy(out.name, name, sizeof out.name);
    SDL_strlcpy(out.serial, serial, sizeof out.serial);
    out.order = order;
    return out;
}

static void rank_and_pick(void)
{
    const char *g1 = "030000005e040000e002000000007801", *g2 = "030000004c050000e60c000000006801";
    const GamepadIdentity want = id(g1, "Pad", "S2", 0);
    GamepadIdentity c = {0};
    CHECK(gamepad_identity_rank(&want, &c) == GAMEPAD_ID_NONE);
    c = id(g1, "Other", "", 0);
    CHECK(gamepad_identity_rank(&want, &c) == GAMEPAD_ID_GUID);
    c = id("030000005E040000E002000000007801", "Pad", "", 0);
    CHECK(gamepad_identity_rank(&want, &c) == GAMEPAD_ID_GUID_NAME);
    /* A serial names the pad even on another bus (another GUID). */
    c = id(g2, "Other", "S2", 0);
    CHECK(gamepad_identity_rank(&want, &c) == GAMEPAD_ID_SERIAL);
    c = id(g2, "Pad", "S9", 0);
    CHECK(gamepad_identity_rank(&want, &c) == GAMEPAD_ID_NONE);

    const GamepadIdentity pads[] = { id(g1, "Pad", "S1", 0), id(g1, "Pad", "S2", 0), id(g1, "Pad", "S3", 0) };
    CHECK(gamepad_identity_pick(&want, pads, 3) == 1);
    /* The serial wins whatever order was remembered. */
    GamepadIdentity w = id(g1, "Pad", "S3", 1);
    CHECK(gamepad_identity_pick(&w, pads, 3) == 2);
    w.order = 2;
    CHECK(gamepad_identity_pick(&w, pads, 3) == 2);
    /* Serial absent: GUID + name, the order-th of the tier, none when fewer. */
    w = id(g1, "Pad", "S9", 2);
    CHECK(gamepad_identity_pick(&w, pads, 3) == 1);
    w.order = 4;
    CHECK(gamepad_identity_pick(&w, pads, 3) == -1);
    w = id(g1, "", "", 0);
    CHECK(gamepad_identity_pick(&w, pads, 3) == 0);
    w = id(g2, "Pad", "", 1);
    CHECK(gamepad_identity_pick(&w, pads, 3) == -1);
    CHECK(gamepad_identity_pick(&w, pads, 0) == -1);

    /* The order counts every pad of the model, also when names differ. */
    const GamepadIdentity mixed[] = { id(g1, "Pad X", "", 0), id(g1, "Pad Y", "", 0), id(g1, "Pad Y", "", 0) };
    w = id(g1, "Pad Y", "", 2);
    CHECK(gamepad_identity_pick(&w, mixed, 2) == 1);
    CHECK(gamepad_identity_pick(&w, mixed, 3) == 1);
    /* The order-th pad has another name: the named pad. */
    w = id(g1, "Pad X", "", 2);
    CHECK(gamepad_identity_pick(&w, mixed, 3) == 0);
    /* No pad has the name: the order-th pad, as without a name. */
    w = id(g1, "Pad Z", "", 3);
    CHECK(gamepad_identity_pick(&w, mixed, 3) == 2);
}

/* Which physical pad drives P1: press A on one pad and read P1's mask. */
static int port_follows(int port, SDL_Joystick *pad)
{
    SDL_Event e;
    CHECK(!SDL_JoystickSetVirtualButton(pad, SDL_CONTROLLER_BUTTON_A, 1));
    SDL_JoystickUpdate(); while (SDL_PollEvent(&e)) gamepad_handle_event(&e);
    const int held = gamepad_player_mask(port) != 0;
    CHECK(!SDL_JoystickSetVirtualButton(pad, SDL_CONTROLLER_BUTTON_A, 0));
    SDL_JoystickUpdate(); while (SDL_PollEvent(&e)) gamepad_handle_event(&e);
    return held;
}
static int p1_follows(SDL_Joystick *pad) { return port_follows(0, pad); }

int main(int argc, char **argv)
{
    CHECK(argc == 2);
    const char *path = argv[1];
    rank_and_pick();

    GENESIS_SDL_SET_MAIN_READY();
    SDL_SetHint(SDL_HINT_GAMECONTROLLER_IGNORE_DEVICES_EXCEPT, "0x0000/0x0000");
    CHECK(!GENESIS_SDL_RC(SDL_Init(SDL_INIT_GAMECONTROLLER | SDL_INIT_EVENTS)));
    /* Two pads of one model; A was plugged first. */
    int da = ATTACH_VIRTUAL_PAD();
    int db = ATTACH_VIRTUAL_PAD();
    CHECK(da >= 0 && db >= 0);
    SDL_Joystick *a = SDL_JoystickOpen(da), *b = SDL_JoystickOpen(db);
    CHECK(a && b);
    serial_jid[0] = SDL_JoystickInstanceID(a); serial_text[0] = "SERIAL-A";
    serial_jid[1] = SDL_JoystickInstanceID(b); serial_text[1] = "SERIAL-B";
    char guid[33];
    DEVICE_GUID_STRING(da, guid, sizeof guid);
    char guid_b[33];
    DEVICE_GUID_STRING(db, guid_b, sizeof guid_b);
    CHECK(!strcmp(guid, guid_b));
    /* The lookup reads what an open pad reports: model, name and serial. */
    int listed = 0;
    for (int i = 0, n = GP_DEVICE_COUNT(); i < n; ++i) {
        GamepadIdentity seen;
        if (!identity_at(i, 1, &seen)) continue;
        CHECK(!strcmp(seen.guid, guid) && !strcmp(seen.name, SDL_JoystickName(a)));
        CHECK(!strcmp(seen.serial, listed++ ? "SERIAL-B" : "SERIAL-A"));
    }
    CHECK(listed == 2);

    /* A first assignment remembers the opened pad's serial and name. */
    input_map_init_defaults();
    PlayerInput *p1 = &g_input_map.p[0];
    p1->device = INPUT_DEV_GAMEPAD; g_input_map.p[1].device = INPUT_DEV_NONE;
    SDL_strlcpy(p1->gamepad_guid, guid, sizeof p1->gamepad_guid);
    p1->gamepad_order = 1;
    gamepad_init_assigned_players(2);
    CHECK(p1_follows(a) && !p1_follows(b));
    CHECK(!strcmp(p1->gamepad_serial, "SERIAL-A"));
    CHECK(!strcmp(p1->gamepad_name, SDL_JoystickName(a)));
    gamepad_shutdown();

    /* The serial and name survive a settings save and load. */
    SDL_strlcpy(p1->gamepad_serial, "SERIAL-B", sizeof p1->gamepad_serial);
    CHECK(app_config_save(path));
    p1->gamepad_serial[0] = p1->gamepad_name[0] = 0;
    CHECK(app_config_load(path));
    CHECK(!strcmp(p1->gamepad_serial, "SERIAL-B") && !strcmp(p1->gamepad_name, SDL_JoystickName(a)));
    CHECK(!strcmp(p1->gamepad_guid, guid) && p1->gamepad_order == 1);

    /* P1 remembers pad B (order 1 was A's place): B is P1, not the first plugged. */
    p1->gamepad_instance = 0;
    gamepad_init_assigned_players(2);
    CHECK(p1_follows(b) && !p1_follows(a));
    gamepad_shutdown();

    /* The remembered pad is absent: the model and order choose, as before. */
    SDL_strlcpy(p1->gamepad_serial, "SERIAL-C", sizeof p1->gamepad_serial);
    p1->gamepad_instance = 0;
    gamepad_init_assigned_players(2);
    CHECK(p1_follows(a) && !p1_follows(b));
    gamepad_shutdown();

    /* No serial or name remembered: unchanged model/order choice, and no
     * identity keys written. */
    p1->gamepad_serial[0] = p1->gamepad_name[0] = 0;
    p1->gamepad_order = 2; p1->gamepad_instance = 0;
    CHECK(app_config_save(path));
    FILE *f = fopen(path, "rb"); CHECK(f);
    char line[512]; int identity_keys = 0;
    while (fgets(line, sizeof line, f))
        identity_keys += !strncmp(line, "gamepad_serial", 14) || !strncmp(line, "gamepad_name", 12);
    fclose(f);
    CHECK(identity_keys == 0);
    serial_text[0] = serial_text[1] = NULL;   /* pads without a serial */
    gamepad_init_assigned_players(2);
    CHECK(p1_follows(b) && !p1_follows(a));
    CHECK(p1->gamepad_serial[0] == 0 && !strcmp(p1->gamepad_name, SDL_JoystickName(b)));
    gamepad_shutdown();

    /* P2's remembered serial is A's; P1's pad is absent, so its order-1
     * fallback is also A. P2 keeps A and P1 takes the free pad B, by
     * identity and by plain model/order. */
    serial_text[0] = "SERIAL-A"; serial_text[1] = "SERIAL-B";
    PlayerInput *p2 = &g_input_map.p[1];
    *p2 = *p1;
    SDL_strlcpy(p2->gamepad_serial, "SERIAL-A", sizeof p2->gamepad_serial);
    p2->gamepad_order = 2; p2->gamepad_instance = 0;
    for (int by_identity = 1; by_identity >= 0; --by_identity) {
        SDL_strlcpy(p1->gamepad_serial, by_identity ? "SERIAL-C" : "", sizeof p1->gamepad_serial);
        SDL_strlcpy(p1->gamepad_name, by_identity ? SDL_JoystickName(a) : "", sizeof p1->gamepad_name);
        p1->gamepad_order = 1; p1->gamepad_instance = 0; p2->gamepad_instance = 0;
        gamepad_init_assigned_players(2);
        CHECK(port_follows(1, a) && !port_follows(1, b));
        CHECK(port_follows(0, b) && !port_follows(0, a));
        gamepad_shutdown();
    }

    /* A title gives the seat of a remembered A to B in the session: B's serial
     * replaces A's, and B keeps the seat at the next launch. */
    g_input_map.p[1].device = INPUT_DEV_NONE;
    SDL_strlcpy(p1->gamepad_serial, "SERIAL-A", sizeof p1->gamepad_serial);
    SDL_strlcpy(p1->gamepad_name, SDL_JoystickName(a), sizeof p1->gamepad_name);
    p1->gamepad_order = 1; p1->gamepad_instance = p1->gamepad_filled = 0;
    gamepad_init_assigned_players(2);
    CHECK(p1_follows(a) && !p1_follows(b));
    gamepad_shutdown();
    p1->gamepad_instance = (uint32_t)SDL_JoystickInstanceID(b) + 1u;
    p1->gamepad_order = gamepad_order_for_instance(p1->gamepad_guid, p1->gamepad_instance);
    gamepad_init_assigned_players(2);
    CHECK(p1_follows(b) && !strcmp(p1->gamepad_serial, "SERIAL-B"));
    CHECK(app_config_save(path) && app_config_load(path));
    gamepad_shutdown();
    p1->gamepad_instance = p1->gamepad_filled = 0;   /* a new launch */
    gamepad_init_assigned_players(2);
    CHECK(p1_follows(b) && !p1_follows(a));
    gamepad_shutdown();

    /* A stand-in for an absent pad never replaces it, also when the pads are
     * opened again while it is still plugged in. */
    SDL_strlcpy(p1->gamepad_serial, "SERIAL-C", sizeof p1->gamepad_serial);
    p1->gamepad_order = 1; p1->gamepad_instance = p1->gamepad_filled = 0;
    for (int i = 0; i < 2; ++i) {
        gamepad_init_assigned_players(2);
        CHECK(p1_follows(a) && !strcmp(p1->gamepad_serial, "SERIAL-C"));
        gamepad_shutdown();
    }

    SDL_JoystickClose(a); SDL_JoystickClose(b);
    SDL_Quit(); remove(path);
    puts("pad_identity: rank/pick tiers, remembered serial picks between identical pads, settings round-trip, model/order fallback, serial reserved before fallbacks OK");
    return 0;
}
