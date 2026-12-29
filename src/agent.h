/* The NetworkManager secret agent: supplies Wi-Fi passwords on request. */
#ifndef WMNM_AGENT_H
#define WMNM_AGENT_H

#include <WINGs/WINGs.h>
#include <gio/gio.h>

gboolean agent_init(WMScreen *screen, GDBusConnection *system_bus, GError **error);

#endif
