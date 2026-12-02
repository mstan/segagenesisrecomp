#ifndef GENESIS_ANDROID_HOST_H
#define GENESIS_ANDROID_HOST_H
#include <stddef.h>
#if defined(__ANDROID__)
int genesis_android_import(const char *const *args, size_t count, char *error, size_t capacity);
#endif
/* Android's touch pad belongs to gameplay; native launcher/menu touch stays free. */
void genesis_android_set_gameplay(int available);
#if defined(__ANDROID__) && RECOMP_LAUNCHER
void genesis_android_register_document_picker(void);
#endif
/* Map only SDL's requested fullscreen mode. Android uses the Activity surface;
 * desktop callers retain the exact requested window/borderless/exclusive mode. */
unsigned genesis_android_fullscreen_flags(unsigned requested);
#endif
