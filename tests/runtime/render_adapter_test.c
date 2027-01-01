#include "render_adapter.h"
#include <stdio.h>
#include <string.h>
#define CHECK(c) do{if(!(c)){fprintf(stderr,"line %d: %s\n",__LINE__,#c);return 1;}}while(0)

static GenesisRenderAdapter adapter(unsigned vendor, unsigned device, unsigned flags, const char *desc)
{
    GenesisRenderAdapter a;
    memset(&a, 0, sizeof a);
    a.vendor_id = vendor; a.device_id = device; a.flags = flags;
    snprintf(a.description, sizeof a.description, "%s", desc);
    return a;
}

int main(void)
{
    /* WARP as DXGI reports it on a VM with a display-only GPU. */
    GenesisRenderAdapter warp = adapter(0x1414, 0x008C, 0x2, "Microsoft Basic Render Driver");
    /* Each signal alone is enough: the software flag, the id pair, the name. */
    GenesisRenderAdapter flag_only = adapter(0x1AB8, 0x0010, 0x2, "Software adapter");
    GenesisRenderAdapter ids_only = adapter(0x1414, 0x008C, 0x0, "");
    GenesisRenderAdapter name_only = adapter(0, 0, 0x0, "microsoft basic RENDER driver");
    /* Hardware and other Microsoft adapters stay accelerated. */
    GenesisRenderAdapter nvidia = adapter(0x10DE, 0x2684, 0x0, "NVIDIA GeForce RTX 4090");
    GenesisRenderAdapter intel = adapter(0x8086, 0x46A6, 0x0, "Intel(R) Iris(R) Xe Graphics");
    GenesisRenderAdapter remote = adapter(0x1414, 0x008D, 0x0, "Microsoft Remote Display Adapter");
    GenesisRenderAdapter remote_flag = adapter(0x1414, 0x008D, 0x1, "Microsoft Remote Display Adapter");

    CHECK(genesis_render_adapter_is_software(&warp));
    CHECK(genesis_render_adapter_is_software(&flag_only));
    CHECK(genesis_render_adapter_is_software(&ids_only));
    CHECK(genesis_render_adapter_is_software(&name_only));
    CHECK(!genesis_render_adapter_is_software(&nvidia));
    CHECK(!genesis_render_adapter_is_software(&intel));
    CHECK(!genesis_render_adapter_is_software(&remote));
    CHECK(!genesis_render_adapter_is_software(&remote_flag)); /* DXGI_ADAPTER_FLAG_REMOTE is not software. */
    CHECK(!genesis_render_adapter_is_software(NULL));

    /* Automatic choice: only direct3d11 on a software adapter switches. */
    CHECK(genesis_render_auto_choice(0, "direct3d11", &warp) &&
          !strcmp(genesis_render_auto_choice(0, "direct3d11", &warp), "software"));
    CHECK(genesis_render_auto_choice(0, "direct3d11", &name_only) != NULL);
    CHECK(genesis_render_auto_choice(0, "direct3d11", &nvidia) == NULL);
    CHECK(genesis_render_auto_choice(0, "direct3d11", NULL) == NULL);
    CHECK(genesis_render_auto_choice(0, "opengl", &warp) == NULL);
    CHECK(genesis_render_auto_choice(0, "software", &warp) == NULL);
    CHECK(genesis_render_auto_choice(0, NULL, &warp) == NULL);
    /* An explicit choice wins. */
    CHECK(genesis_render_auto_choice(1, "direct3d11", &warp) == NULL);

    /* What counts as explicit: SDL_RENDER_DRIVER, or a settings value. */
    CHECK(!genesis_render_explicit(NULL, NULL));
    CHECK(!genesis_render_explicit("", "auto"));
    CHECK(!genesis_render_explicit(NULL, ""));
    CHECK(genesis_render_explicit("software", NULL));
    CHECK(genesis_render_explicit("direct3d11", "auto"));
    CHECK(genesis_render_explicit(NULL, "direct3d11"));
    CHECK(genesis_render_explicit(NULL, "software"));

    /* settings.ini values. */
    CHECK(genesis_render_setting_valid("auto"));
    CHECK(genesis_render_setting_valid("direct3d11"));
    CHECK(genesis_render_setting_valid("opengles2"));
    CHECK(!genesis_render_setting_valid(""));
    CHECK(!genesis_render_setting_valid(NULL));
    CHECK(!genesis_render_setting_valid("Direct3D11"));
    CHECK(!genesis_render_setting_valid("software,opengl"));
    CHECK(genesis_render_setting_valid("abcdefghijklmnopqrstuvwxyz01234"));    /* 31 chars fit */
    CHECK(!genesis_render_setting_valid("abcdefghijklmnopqrstuvwxyz012345"));  /* 32 do not */

    puts("render_adapter: ok");
    return 0;
}
