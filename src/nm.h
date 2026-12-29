/* NetworkManager state and actions over D-Bus. */
#ifndef WMNM_NM_H
#define WMNM_NM_H

#include <gio/gio.h>

#define NM_BUS_NAME "org.freedesktop.NetworkManager"

typedef enum {
	NET_NONE,
	NET_WIRED,
	NET_WIFI,
	NET_OTHER
} NetType;

typedef struct {
	gboolean running;
	gboolean wifi_present;
	gboolean wifi_enabled;
	gboolean connected;
	gboolean connecting;
	NetType type;
	int strength;		/* 0..100, Wi-Fi only */
	char name[128];		/* SSID or connection name */
	char iface[32];
} NetStatus;

typedef enum {
	ENTRY_WIRED,
	ENTRY_WIFI
} EntryKind;

typedef struct {
	EntryKind kind;
	char *label;
	GBytes *ssid;
	int strength;
	gboolean secure;
	gboolean enterprise;
	gboolean active;
	char *device;		/* object paths */
	char *ap;
	char *connection;	/* saved profile, or NULL */
	guint32 ap_flags, wpa_flags, rsn_flags;
} NetEntry;

/* changed() is called whenever anything on the NetworkManager side changes,
 * error() when a requested action fails. */
gboolean nm_init(void (*changed)(void), void (*error)(const char *message), GError **gerror);
GDBusConnection *nm_bus(void);

void nm_get_status(NetStatus *status);

/* Wired entries first, then Wi-Fi networks from strongest to weakest. */
GPtrArray *nm_list_entries(void);

void nm_connect(const NetEntry *entry);
void nm_delete_connection(const char *path);
void nm_request_scan(void);
void nm_set_wifi_enabled(gboolean enabled);

/* TRUE if the profile was created by nm_connect() and has never worked. */
gboolean nm_is_new_connection(const char *path);

#endif
