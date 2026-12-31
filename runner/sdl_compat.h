/*
 * The runner's one SDL include boundary.
 *
 * Runner and test sources include SDL through this header only, never
 * <SDL2/...> or <SDL3/...> directly. GENESIS_SDL3 selects the backend; the
 * build sets it with genesisrecomp_target_sdl() (cmake/GenesisSDL.cmake) and
 * it defaults to 0, SDL2.
 *
 * SDL3 builds turn on SDL3's old-name aliases (SDL_oldnames.h), which cover
 * renamed identifiers only. Calls whose signatures or return values changed
 * still need their own handling.
 *
 * Two optional SDL headers are requested by defining a macro before the
 * include. Each section has its own guard, so the request works even when this
 * header was already included:
 *   GENESIS_SDL_WANT_SYSWM   <SDL_syswm.h> (SDL2 only; SDL3 uses window properties)
 *   GENESIS_SDL_WANT_OPENGL  <SDL_opengl.h>
 */
#ifndef GENESIS_SDL_COMPAT_H
#define GENESIS_SDL_COMPAT_H

#ifndef GENESIS_SDL3
#define GENESIS_SDL3 0
#endif

#if GENESIS_SDL3
#ifndef SDL_ENABLE_OLD_NAMES
#define SDL_ENABLE_OLD_NAMES
#endif
#include <SDL3/SDL.h>
#else
#include <SDL2/SDL.h>
#endif

/*
 * Return codes. Many SDL2 calls return 0 on success and a negative code on
 * failure; their SDL3 versions return bool, and a few return nothing. The old
 * names do not change that, so a check such as `SDL_Init(f) != 0` still
 * compiles under SDL3 with the opposite meaning. Wrap a checked call so its
 * check keeps the SDL2 meaning on both backends. Under SDL2 each macro is the
 * call itself.
 *   GENESIS_SDL_RC(call)       SDL3 bool: 0 on success, -1 on failure
 *   GENESIS_SDL_RC_VOID(call)  SDL3 void: always 0
 *
 * Threads, environment and init: GENESIS_SDL_THREAD_ID() is the calling
 * thread's id, GENESIS_SDL_SETENV the SDL setenv, GENESIS_SDL_INIT_TIMER the
 * timer init flag (0 in SDL3, where timers need no init), and
 * GENESIS_SDL_SET_MAIN_READY() a no-op in SDL3, whose SDL_main.h only main.c
 * includes.
 *
 * Input events: SDL3 moves the keysym fields into the key event, renames the
 * gamepad event members (its `cdevice` is now a camera event) and the touch
 * ids, and returns the keyboard state as bool. GENESIS_SDL_KEY_SYM(ev.key),
 * GENESIS_SDL_KEY_SCANCODE() and GENESIS_SDL_KEY_MOD() read a key event;
 * GENESIS_SDL_CDEVICE, _CBUTTON and _CAXIS name the gamepad event members;
 * GENESIS_SDL_TOUCH_ID and _FINGER_ID name the touch event fields; and
 * GENESIS_SDL_KEY_STATE is the element type of SDL_GetKeyboardState().
 */
#if GENESIS_SDL3
#define GENESIS_SDL_RC(call) ((call) ? 0 : -1)
#define GENESIS_SDL_RC_VOID(call) ((call), 0)
#define GENESIS_SDL_THREAD_ID SDL_GetCurrentThreadID
#define GENESIS_SDL_SETENV SDL_setenv_unsafe
#define GENESIS_SDL_INIT_TIMER 0
#define GENESIS_SDL_SET_MAIN_READY() ((void)0)
#define GENESIS_SDL_KEY_SYM(k) k.key
#define GENESIS_SDL_KEY_SCANCODE(k) k.scancode
#define GENESIS_SDL_KEY_MOD(k) k.mod
#define GENESIS_SDL_CDEVICE gdevice
#define GENESIS_SDL_CBUTTON gbutton
#define GENESIS_SDL_CAXIS gaxis
#define GENESIS_SDL_TOUCH_ID touchID
#define GENESIS_SDL_FINGER_ID fingerID
#define GENESIS_SDL_KEY_STATE bool
#else
#define GENESIS_SDL_RC(call) call
#define GENESIS_SDL_RC_VOID(call) call
#define GENESIS_SDL_THREAD_ID SDL_ThreadID
#define GENESIS_SDL_SETENV SDL_setenv
#define GENESIS_SDL_INIT_TIMER SDL_INIT_TIMER
#define GENESIS_SDL_SET_MAIN_READY SDL_SetMainReady
#define GENESIS_SDL_KEY_SYM(k) k.keysym.sym
#define GENESIS_SDL_KEY_SCANCODE(k) k.keysym.scancode
#define GENESIS_SDL_KEY_MOD(k) k.keysym.mod
#define GENESIS_SDL_CDEVICE cdevice
#define GENESIS_SDL_CBUTTON cbutton
#define GENESIS_SDL_CAXIS caxis
#define GENESIS_SDL_TOUCH_ID touchId
#define GENESIS_SDL_FINGER_ID fingerId
#define GENESIS_SDL_KEY_STATE Uint8
#endif

#endif /* GENESIS_SDL_COMPAT_H */

#if defined(GENESIS_SDL_WANT_SYSWM) && !defined(GENESIS_SDL_COMPAT_SYSWM_H)
#define GENESIS_SDL_COMPAT_SYSWM_H
#if !GENESIS_SDL3
#include <SDL2/SDL_syswm.h>
#endif
#endif

#if defined(GENESIS_SDL_WANT_OPENGL) && !defined(GENESIS_SDL_COMPAT_OPENGL_H)
#define GENESIS_SDL_COMPAT_OPENGL_H
#if GENESIS_SDL3
#include <SDL3/SDL_opengl.h>
#else
#include <SDL2/SDL_opengl.h>
#endif
#endif
