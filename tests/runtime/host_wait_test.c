#include "host_wait.h"
#define SDL_MAIN_HANDLED
#include "../../runner/sdl_compat.h"
#include <stdio.h>

int main(void)
{
    GENESIS_SDL_SET_MAIN_READY();
    if (GENESIS_SDL_RC(SDL_Init(GENESIS_SDL_INIT_TIMER)) != 0) return 1;
    uint64_t frequency = SDL_GetPerformanceFrequency();
    if (!frequency) return 1;
    for (int i=0;i<32;++i) {
        uint64_t start = SDL_GetPerformanceCounter();
        uint64_t target = start + frequency/1000;
        genesis_host_wait_until(target,frequency);
        uint64_t end = SDL_GetPerformanceCounter();
        if (end < target || end-start > frequency*2) return 1;
        start = SDL_GetPerformanceCounter();
        target = start + frequency/1000;
        genesis_host_park_until(target,frequency);
        end = SDL_GetPerformanceCounter();
        if (end < target || end-start > frequency*2) return 1;
    }
    genesis_host_wait_until(SDL_GetPerformanceCounter(),frequency);
    genesis_host_wait_until(SDL_GetPerformanceCounter()+1,0);
    genesis_host_park_until(SDL_GetPerformanceCounter(),frequency);
    genesis_host_park_until(SDL_GetPerformanceCounter()+1,0);
    printf("host wait: deadlines honored, native=%d\n",genesis_host_wait_native_active());
    genesis_host_wait_shutdown();
    genesis_host_wait_shutdown();
    if(genesis_host_wait_native_active())return 1;
    SDL_Quit();
    return 0;
}
