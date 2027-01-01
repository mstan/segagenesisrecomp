/* Renderer choice rule; see render_adapter.h. */
#include "render_adapter.h"

#include <ctype.h>
#include <string.h>

static int contains_nocase(const char *haystack, const char *needle)
{
    size_t n = strlen(needle);
    for (; *haystack; ++haystack) {
        size_t i = 0;
        while (i < n && haystack[i] &&
               tolower((unsigned char)haystack[i]) == tolower((unsigned char)needle[i]))
            ++i;
        if (i == n) return 1;
    }
    return 0;
}

int genesis_render_adapter_is_software(const GenesisRenderAdapter *adapter)
{
    if (!adapter) return 0;
    if (adapter->flags & GENESIS_ADAPTER_FLAG_SOFTWARE) return 1;
    if (adapter->vendor_id == GENESIS_ADAPTER_WARP_VENDOR &&
        adapter->device_id == GENESIS_ADAPTER_WARP_DEVICE) return 1;
    return contains_nocase(adapter->description, "basic render driver");
}

int genesis_render_explicit(const char *env_driver, const char *setting)
{
    if (env_driver && *env_driver) return 1;
    return setting && *setting && strcmp(setting, "auto") != 0;
}

const char *genesis_render_auto_choice(int explicit_choice, const char *created,
                                       const GenesisRenderAdapter *adapter)
{
    if (explicit_choice || !created || strcmp(created, "direct3d11") != 0) return NULL;
    return genesis_render_adapter_is_software(adapter) ? "software" : NULL;
}
