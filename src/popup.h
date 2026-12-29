/* The list of networks that opens beside the dock tile. */
#ifndef WMNM_POPUP_H
#define WMNM_POPUP_H

#include <WINGs/WINGs.h>

void popup_init(WMScreen *screen);
void popup_toggle(void);

/* Rebuilds the list if it is open and anything visible changed. */
void popup_refresh(void);

#endif
