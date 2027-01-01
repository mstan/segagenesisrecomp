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
