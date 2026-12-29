/* The 64x64 (scalable) Window Maker dockapp tile. */
#ifndef WMNM_DOCK_H
#define WMNM_DOCK_H

#include <WINGs/WINGs.h>

#include "nm.h"

void dock_init(WMScreen *screen, int argc, char **argv, int size, void (*clicked)(void));
void dock_update(const NetStatus *status);

/* Shows a short message on the tile for a few seconds. */
void dock_message(const char *text);

/* Position of the tile in root window coordinates. */
void dock_geometry(int *x, int *y, int *size);

void dock_handle_event(XEvent *event);

#endif
