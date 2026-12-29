#include <string.h>

#include "nm.h"

#define NM_PATH     "/org/freedesktop/NetworkManager"
#define IF_NM       NM_BUS_NAME
#define IF_DEVICE   NM_BUS_NAME ".Device"
#define IF_WIRELESS NM_BUS_NAME ".Device.Wireless"
#define IF_AP       NM_BUS_NAME ".AccessPoint"
#define IF_ACTIVE   NM_BUS_NAME ".Connection.Active"
#define IF_CONN     NM_BUS_NAME ".Settings.Connection"

enum { DEVICE_ETHERNET = 1, DEVICE_WIFI = 2 };
enum { STATE_UNAVAILABLE = 20, STATE_PREPARE = 40, STATE_ACTIVATED = 100, STATE_FAILED = 120 };
enum { ACTIVE_ACTIVATING = 1, ACTIVE_ACTIVATED = 2 };
enum { AP_FLAG_PRIVACY = 0x1 };
enum { SEC_PSK = 0x100, SEC_8021X = 0x200, SEC_SAE = 0x400, SEC_OWE = 0x800,
       SEC_OWE_TM = 0x1000, SEC_EAP_SUITE_B = 0x2000 };

static GDBusObjectManager *manager;
static GDBusConnection *bus;
static GHashTable *settings_cache;	/* path -> GVariant a{sa{sv}} */
static GHashTable *new_connections;	/* paths of profiles we created */
static void (*changed_cb)(void);
static void (*error_cb)(const char *);

/* ---- cached D-Bus properties ---------------------------------------- */

static GDBusProxy *proxy(const char *path, const char *iface)
{
	GDBusInterface *i;

	if (!path || !strcmp(path, "/"))
		return NULL;
	i = g_dbus_object_manager_get_interface(manager, path, iface);
	return i ? G_DBUS_PROXY(i) : NULL;
}

static GVariant *prop(const char *path, const char *iface, const char *name)
{
	GDBusProxy *p = proxy(path, iface);
	GVariant *v;

	if (!p)
		return NULL;
	v = g_dbus_proxy_get_cached_property(p, name);
	g_object_unref(p);
	return v;
}

static guint32 prop_u(const char *path, const char *iface, const char *name)
{
	GVariant *v = prop(path, iface, name);
	guint32 r = 0;

	if (v) {
		if (g_variant_is_of_type(v, G_VARIANT_TYPE_BYTE))
			r = g_variant_get_byte(v);
		else if (g_variant_is_of_type(v, G_VARIANT_TYPE_BOOLEAN))
			r = g_variant_get_boolean(v);
		else if (g_variant_is_of_type(v, G_VARIANT_TYPE_UINT32))
			r = g_variant_get_uint32(v);
		g_variant_unref(v);
	}
	return r;
}

/* Works for both strings and object paths; returns "" if unset. */
static char *prop_s(const char *path, const char *iface, const char *name)
{
	GVariant *v = prop(path, iface, name);
	char *r;

	if (!v)
		return g_strdup("");
	r = g_variant_dup_string(v, NULL);
	g_variant_unref(v);
	return r;
}

static char **prop_paths(const char *path, const char *iface, const char *name)
{
	GVariant *v = prop(path, iface, name);
	char **r;

	if (!v)
		return g_new0(char *, 1);
	r = g_variant_dup_objv(v, NULL);
	g_variant_unref(v);
	return r;
}

static GBytes *prop_bytes(const char *path, const char *iface, const char *name)
{
	GVariant *v = prop(path, iface, name);
	GBytes *r;

	if (!v)
		return NULL;
	r = g_variant_get_data_as_bytes(v);
	g_variant_unref(v);
	return r;
}

static char *ssid_to_utf8(GBytes *ssid)
{
	gsize len;
	const char *data = g_bytes_get_data(ssid, &len);

	return g_utf8_make_valid(data, len);
}

/* ---- saved connections ---------------------------------------------- */

static GVariant *get_settings(const char *path)
{
	GVariant *s, *ret;

	s = g_hash_table_lookup(settings_cache, path);
	if (s)
		return s;
	ret = g_dbus_connection_call_sync(bus, NM_BUS_NAME, path, IF_CONN, "GetSettings", NULL,
					  G_VARIANT_TYPE("(a{sa{sv}})"), G_DBUS_CALL_FLAGS_NONE,
					  2000, NULL, NULL);
	if (!ret)
		return NULL;
	s = g_variant_get_child_value(ret, 0);
	g_variant_unref(ret);
	g_hash_table_insert(settings_cache, g_strdup(path), s);
	return s;
}

static GVariant *setting_value(GVariant *settings, const char *setting, const char *key)
{
	GVariant *group, *v;

	group = g_variant_lookup_value(settings, setting, G_VARIANT_TYPE("a{sv}"));
	if (!group)
		return NULL;
	v = g_variant_lookup_value(group, key, NULL);
	g_variant_unref(group);
	return v;
}

static gboolean setting_equals(GVariant *settings, const char *setting, const char *key,
			       const char *value, gboolean if_unset)
{
	GVariant *v = setting_value(settings, setting, key);
	gboolean r;

	if (!v)
		return if_unset;
	r = !strcmp(g_variant_get_string(v, NULL), value);
	g_variant_unref(v);
	return r;
}

/* Most recently used saved profile for an SSID that fits the interface. */
static char *find_wifi_connection(GBytes *ssid, const char *iface)
{
	GList *objects, *l;
	char *best = NULL;
	guint64 best_time = 0;

	objects = g_dbus_object_manager_get_objects(manager);
	for (l = objects; l; l = l->next) {
		const char *path = g_dbus_object_get_object_path(l->data);
		GDBusInterface *i = g_dbus_object_get_interface(l->data, IF_CONN);
		GVariant *s, *v;
		GBytes *other;
		gboolean match;
		guint64 stamp = 0;

		if (!i)
			continue;
		g_object_unref(i);
		s = get_settings(path);
		if (!s || !setting_equals(s, "connection", "type", "802-11-wireless", FALSE)
		    || !setting_equals(s, "connection", "interface-name", iface, TRUE)
		    || setting_equals(s, "802-11-wireless", "mode", "ap", FALSE))
			continue;
		v = setting_value(s, "802-11-wireless", "ssid");
		if (!v)
			continue;
		other = g_variant_get_data_as_bytes(v);
		match = g_bytes_equal(ssid, other);
		g_bytes_unref(other);
		g_variant_unref(v);
		if (!match)
			continue;
		v = setting_value(s, "connection", "timestamp");
		if (v) {
			stamp = g_variant_get_uint64(v);
			g_variant_unref(v);
		}
		if (!best || stamp > best_time) {
			g_free(best);
			best = g_strdup(path);
			best_time = stamp;
		}
	}
	g_list_free_full(objects, g_object_unref);
	return best;
}

/* ---- status ---------------------------------------------------------- */

static void fill_from_active(NetStatus *st, const char *active)
{
	char *type = prop_s(active, IF_ACTIVE, "Type");
	char *id = prop_s(active, IF_ACTIVE, "Id");
	char **devices = prop_paths(active, IF_ACTIVE, "Devices");
	guint32 state = prop_u(active, IF_ACTIVE, "State");

	st->connected = state == ACTIVE_ACTIVATED;
	st->connecting = state == ACTIVE_ACTIVATING;
	g_strlcpy(st->name, id, sizeof(st->name));

	if (!strcmp(type, "802-3-ethernet"))
		st->type = NET_WIRED;
	else if (!strcmp(type, "802-11-wireless"))
		st->type = NET_WIFI;
	else
		st->type = NET_OTHER;

	if (devices[0]) {
		char *iface = prop_s(devices[0], IF_DEVICE, "Interface");

		g_strlcpy(st->iface, iface, sizeof(st->iface));
		g_free(iface);
		if (st->type == NET_WIFI) {
			char *ap = prop_s(devices[0], IF_WIRELESS, "ActiveAccessPoint");
			GBytes *ssid = prop_bytes(ap, IF_AP, "Ssid");

			st->strength = prop_u(ap, IF_AP, "Strength");
			if (ssid) {
				char *name = ssid_to_utf8(ssid);

				g_strlcpy(st->name, name, sizeof(st->name));
				g_free(name);
				g_bytes_unref(ssid);
			}
			g_free(ap);
		}
	}
	g_strfreev(devices);
	g_free(type);
	g_free(id);
}

static gboolean is_network_type(const char *active)
{
	char *type = prop_s(active, IF_ACTIVE, "Type");
	gboolean r = !strcmp(type, "802-3-ethernet") || !strcmp(type, "802-11-wireless");

	g_free(type);
	return r;
}

/* Only devices NetworkManager manages; this skips veth pairs and the like. */
static gboolean usable_device(const char *path)
{
	return prop_u(path, IF_DEVICE, "Managed")
	    && prop_u(path, IF_DEVICE, "State") >= STATE_UNAVAILABLE;
}

void nm_get_status(NetStatus *st)
{
	char *owner, *primary, *activating;
	char **devices, **actives;
	int i;

	memset(st, 0, sizeof(*st));
	owner = g_dbus_object_manager_client_get_name_owner(G_DBUS_OBJECT_MANAGER_CLIENT(manager));
	st->running = owner != NULL;
	g_free(owner);
	if (!st->running)
		return;

	st->wifi_enabled = prop_u(NM_PATH, IF_NM, "WirelessEnabled")
	    && prop_u(NM_PATH, IF_NM, "WirelessHardwareEnabled");
	devices = prop_paths(NM_PATH, IF_NM, "Devices");
	for (i = 0; devices[i]; i++)
		if (prop_u(devices[i], IF_DEVICE, "DeviceType") == DEVICE_WIFI && usable_device(devices[i]))
			st->wifi_present = TRUE;
	g_strfreev(devices);

	/* a connection being set up is what the user cares about right now */
	activating = prop_s(NM_PATH, IF_NM, "ActivatingConnection");
	primary = prop_s(NM_PATH, IF_NM, "PrimaryConnection");
	if (is_network_type(activating)) {
		fill_from_active(st, activating);
	} else if (is_network_type(primary)) {
		fill_from_active(st, primary);
	} else {
		/* e.g. a LAN without a default route, or a VPN as primary */
		actives = prop_paths(NM_PATH, IF_NM, "ActiveConnections");
		for (i = 0; actives[i]; i++) {
			char **devs;
			gboolean managed;

			if (!is_network_type(actives[i]))
				continue;
			devs = prop_paths(actives[i], IF_ACTIVE, "Devices");
			managed = devs[0] && usable_device(devs[0]);
			g_strfreev(devs);
			if (managed) {
				fill_from_active(st, actives[i]);
				break;
			}
		}
		g_strfreev(actives);
	}
	g_free(activating);
	g_free(primary);
}

/* ---- list of networks ------------------------------------------------ */

static void entry_free(gpointer data)
{
	NetEntry *e = data;

	g_free(e->label);
	g_free(e->device);
	g_free(e->ap);
	g_free(e->connection);
	if (e->ssid)
		g_bytes_unref(e->ssid);
	g_free(e);
}

static int compare_entries(gconstpointer a, gconstpointer b)
{
	const NetEntry *x = *(NetEntry *const *)a, *y = *(NetEntry *const *)b;

	if (x->kind != y->kind)
		return x->kind - y->kind;
	if (x->strength != y->strength)
		return y->strength - x->strength;
	return g_utf8_collate(x->label, y->label);
}

static void add_wifi(GPtrArray *list, const char *device, const char *iface)
{
	char **aps = prop_paths(device, IF_WIRELESS, "AccessPoints");
	char *active = prop_s(device, IF_WIRELESS, "ActiveAccessPoint");
	guint first = list->len, j;
	int i;

	for (i = 0; aps[i]; i++) {
		GBytes *ssid = prop_bytes(aps[i], IF_AP, "Ssid");
		NetEntry *e = NULL;
		gsize len = 0;
		const char *data;
		guint32 sec;
		int strength;
		gboolean is_active;

		if (!ssid)
			continue;
		data = g_bytes_get_data(ssid, &len);
		if (len == 0 || data[0] == '\0') {	/* hidden network */
			g_bytes_unref(ssid);
			continue;
		}
		strength = prop_u(aps[i], IF_AP, "Strength");
		is_active = !strcmp(aps[i], active);

		/* one row per SSID, showing the strongest (or connected) AP */
		for (j = first; j < list->len; j++) {
			NetEntry *other = g_ptr_array_index(list, j);

			if (g_bytes_equal(other->ssid, ssid)) {
				e = other;
				break;
			}
		}
		if (e && (e->active || (!is_active && strength <= e->strength))) {
			g_bytes_unref(ssid);
			continue;
		}
		if (!e) {
			e = g_new0(NetEntry, 1);
			e->kind = ENTRY_WIFI;
			e->ssid = g_bytes_ref(ssid);
			e->label = ssid_to_utf8(ssid);
			e->device = g_strdup(device);
			g_ptr_array_add(list, e);
		}
		g_bytes_unref(ssid);

		g_free(e->ap);
		e->ap = g_strdup(aps[i]);
		e->strength = strength;
		e->active = is_active;
		e->ap_flags = prop_u(aps[i], IF_AP, "Flags");
		e->wpa_flags = prop_u(aps[i], IF_AP, "WpaFlags");
		e->rsn_flags = prop_u(aps[i], IF_AP, "RsnFlags");
		sec = e->wpa_flags | e->rsn_flags;
		e->enterprise = (sec & (SEC_8021X | SEC_EAP_SUITE_B)) && !(sec & (SEC_PSK | SEC_SAE));
		e->secure = (sec & (SEC_PSK | SEC_SAE | SEC_8021X | SEC_EAP_SUITE_B))
		    || ((e->ap_flags & AP_FLAG_PRIVACY) && !(sec & (SEC_OWE | SEC_OWE_TM)));
	}
	for (j = first; j < list->len; j++) {
		NetEntry *e = g_ptr_array_index(list, j);

		e->connection = find_wifi_connection(e->ssid, iface);
	}
	g_free(active);
	g_strfreev(aps);
}

GPtrArray *nm_list_entries(void)
{
	GPtrArray *list = g_ptr_array_new_with_free_func(entry_free);
	char **devices = prop_paths(NM_PATH, IF_NM, "Devices");
	int i;

	for (i = 0; devices[i]; i++) {
		guint32 type = prop_u(devices[i], IF_DEVICE, "DeviceType");
		guint32 state = prop_u(devices[i], IF_DEVICE, "State");
		char *iface;

		if (!usable_device(devices[i]) || state <= STATE_UNAVAILABLE)
			continue;
		iface = prop_s(devices[i], IF_DEVICE, "Interface");
		if (type == DEVICE_ETHERNET) {
			NetEntry *e = g_new0(NetEntry, 1);

			e->kind = ENTRY_WIRED;
			e->label = g_strdup_printf("Wired (%s)", iface);
			e->device = g_strdup(devices[i]);
			e->active = state == STATE_ACTIVATED;
			g_ptr_array_add(list, e);
		} else if (type == DEVICE_WIFI && prop_u(NM_PATH, IF_NM, "WirelessEnabled")) {
			add_wifi(list, devices[i], iface);
		}
		g_free(iface);
	}
	g_strfreev(devices);
	g_ptr_array_sort(list, compare_entries);
	return list;
}

/* ---- actions --------------------------------------------------------- */

static void report(const char *what, GError *error)
{
	g_dbus_error_strip_remote_error(error);
	g_warning("%s: %s", what, error->message);
	if (error_cb)
		error_cb(what);
	g_error_free(error);
}

static void call_done(GObject *source, GAsyncResult *result, gpointer what)
{
	GError *error = NULL;
	GVariant *ret = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), result, &error);

	if (ret)
		g_variant_unref(ret);
	else
		report(what, error);
}

static void add_done(GObject *source, GAsyncResult *result, gpointer what)
{
	GError *error = NULL;
	GVariant *ret = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), result, &error);
	const char *path;

	if (!ret) {
		report(what, error);
		return;
	}
	g_variant_get(ret, "(&o&o)", &path, NULL);
	g_hash_table_add(new_connections, g_strdup(path));
	g_variant_unref(ret);
}

static void nm_call(const char *path, const char *iface, const char *method, GVariant *args,
		    GAsyncReadyCallback done, const char *what)
{
	g_dbus_connection_call(bus, NM_BUS_NAME, path, iface, method, args, NULL,
			       G_DBUS_CALL_FLAGS_ALLOW_INTERACTIVE_AUTHORIZATION,
			       60000, NULL, done, (gpointer)what);
}

/* Settings for a new Wi-Fi profile.  Passwords are "agent owned": they stay
 * in the keyring and NetworkManager asks our secret agent for them. */
static GVariant *new_wifi_settings(const NetEntry *e)
{
	GVariantBuilder all, conn, sec;
	guint32 flags = e->wpa_flags | e->rsn_flags;
	const char *key_mgmt = NULL, *flag_name = NULL;
	char *permission;
	const char *permissions[2];

	if (flags & SEC_PSK) {
		key_mgmt = "wpa-psk";
		flag_name = "psk-flags";
	} else if (flags & SEC_SAE) {
		key_mgmt = "sae";
		flag_name = "psk-flags";
	} else if (flags & (SEC_OWE | SEC_OWE_TM)) {
		key_mgmt = "owe";
	} else if (e->ap_flags & AP_FLAG_PRIVACY) {
		key_mgmt = "none";	/* WEP */
		flag_name = "wep-key-flags";
	}

	g_variant_builder_init(&all, G_VARIANT_TYPE("a{sa{sv}}"));

	permission = g_strdup_printf("user:%s:", g_get_user_name());
	permissions[0] = permission;
	permissions[1] = NULL;
	g_variant_builder_init(&conn, G_VARIANT_TYPE("a{sv}"));
	g_variant_builder_add(&conn, "{sv}", "id", g_variant_new_string(e->label));
	g_variant_builder_add(&conn, "{sv}", "permissions", g_variant_new_strv(permissions, -1));
	g_variant_builder_add(&all, "{sa{sv}}", "connection", &conn);
	g_free(permission);

	if (key_mgmt) {
		g_variant_builder_init(&sec, G_VARIANT_TYPE("a{sv}"));
		g_variant_builder_add(&sec, "{sv}", "key-mgmt", g_variant_new_string(key_mgmt));
		if (flag_name)
			g_variant_builder_add(&sec, "{sv}", flag_name, g_variant_new_uint32(1));
		g_variant_builder_add(&all, "{sa{sv}}", "802-11-wireless-security", &sec);
	}
	return g_variant_builder_end(&all);
}

void nm_connect(const NetEntry *e)
{
	const char *conn = e->connection ? e->connection : "/";

	if (e->kind == ENTRY_WIRED) {
		/* "/" lets NetworkManager pick or create the wired profile */
		GVariant *ret;
		char **available = prop_paths(e->device, IF_DEVICE, "AvailableConnections");

		if (available[0]) {
			nm_call(NM_PATH, IF_NM, "ActivateConnection",
				g_variant_new("(ooo)", "/", e->device, "/"), call_done, "Connect failed");
		} else {
			ret = g_variant_new("(@a{sa{sv}}oo)",
					    g_variant_new_array(G_VARIANT_TYPE("{sa{sv}}"), NULL, 0),
					    e->device, "/");
			nm_call(NM_PATH, IF_NM, "AddAndActivateConnection", ret, call_done,
				"Connect failed");
		}
		g_strfreev(available);
		return;
	}

	if (e->connection) {
		nm_call(NM_PATH, IF_NM, "ActivateConnection",
			g_variant_new("(ooo)", conn, e->device, e->ap), call_done, "Connect failed");
	} else if (e->enterprise) {
		if (error_cb)
			error_cb("802.1X: set up first");
		g_warning("%s uses 802.1X; create the profile with nm-connection-editor or nmcli",
			  e->label);
	} else {
		nm_call(NM_PATH, IF_NM, "AddAndActivateConnection",
			g_variant_new("(@a{sa{sv}}oo)", new_wifi_settings(e), e->device, e->ap),
			add_done, "Connect failed");
	}
}

void nm_delete_connection(const char *path)
{
	g_hash_table_remove(new_connections, path);
	nm_call(path, IF_CONN, "Delete", NULL, call_done, "Delete failed");
}

gboolean nm_is_new_connection(const char *path)
{
	return g_hash_table_contains(new_connections, path);
}

void nm_request_scan(void)
{
	char **devices = prop_paths(NM_PATH, IF_NM, "Devices");
	int i;

	for (i = 0; devices[i]; i++) {
		GVariantBuilder options;

		if (prop_u(devices[i], IF_DEVICE, "DeviceType") != DEVICE_WIFI)
			continue;
		g_variant_builder_init(&options, G_VARIANT_TYPE("a{sv}"));
		/* NetworkManager rate-limits scans; failures are harmless */
		g_dbus_connection_call(bus, NM_BUS_NAME, devices[i], IF_WIRELESS, "RequestScan",
				       g_variant_new("(a{sv})", &options), NULL,
				       G_DBUS_CALL_FLAGS_NONE, -1, NULL, NULL, NULL);
	}
	g_strfreev(devices);
}

void nm_set_wifi_enabled(gboolean enabled)
{
	nm_call(NM_PATH, "org.freedesktop.DBus.Properties", "Set",
		g_variant_new("(ssv)", IF_NM, "WirelessEnabled", g_variant_new_boolean(enabled)),
		call_done, "Wi-Fi switch failed");
}

/* ---- change notification --------------------------------------------- */

static void notify(void)
{
	if (changed_cb)
		changed_cb();
}

static void object_changed(GDBusObjectManager *m, GDBusObject *object, gpointer data)
{
	const char *path = g_dbus_object_get_object_path(object);

	g_hash_table_remove(settings_cache, path);
	notify();
}

static void object_removed(GDBusObjectManager *m, GDBusObject *object, gpointer data)
{
	g_hash_table_remove(new_connections, g_dbus_object_get_object_path(object));
	object_changed(m, object, data);
}

static void properties_changed(GDBusObjectManagerClient *m, GDBusObjectProxy *object,
			       GDBusProxy *p, GVariant *changed, const char *const *invalidated,
			       gpointer data)
{
	const char *path = g_dbus_proxy_get_object_path(p);
	guint32 state;

	if (!strcmp(g_dbus_proxy_get_interface_name(p), IF_DEVICE)
	    && g_variant_lookup(changed, "State", "u", &state) && state == STATE_FAILED) {
		if (error_cb)
			error_cb("Connect failed");
	}
	/* a new profile that reached "activated" is worth keeping */
	if (!strcmp(g_dbus_proxy_get_interface_name(p), IF_ACTIVE)
	    && g_variant_lookup(changed, "State", "u", &state) && state == ACTIVE_ACTIVATED) {
		char *conn = prop_s(path, IF_ACTIVE, "Connection");

		g_hash_table_remove(new_connections, conn);
		g_free(conn);
	}
	notify();
}

static void signal_received(GDBusObjectManagerClient *m, GDBusObjectProxy *object,
			    GDBusProxy *p, const char *sender, const char *signal,
			    GVariant *args, gpointer data)
{
	if (!strcmp(g_dbus_proxy_get_interface_name(p), IF_CONN) && !strcmp(signal, "Updated")) {
		g_hash_table_remove(settings_cache, g_dbus_proxy_get_object_path(p));
		notify();
	}
}

static void owner_changed(GObject *object, GParamSpec *spec, gpointer data)
{
	g_hash_table_remove_all(settings_cache);
	g_hash_table_remove_all(new_connections);
	notify();
}

GDBusConnection *nm_bus(void)
{
	return bus;
}

gboolean nm_init(void (*changed)(void), void (*error)(const char *), GError **gerror)
{
	bus = g_bus_get_sync(G_BUS_TYPE_SYSTEM, NULL, gerror);
	if (!bus)
		return FALSE;
	settings_cache = g_hash_table_new_full(g_str_hash, g_str_equal, g_free,
					       (GDestroyNotify)g_variant_unref);
	new_connections = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);

	manager = g_dbus_object_manager_client_new_sync(bus, G_DBUS_OBJECT_MANAGER_CLIENT_FLAGS_NONE,
							NM_BUS_NAME, "/org/freedesktop",
							NULL, NULL, NULL, NULL, gerror);
	if (!manager)
		return FALSE;

	changed_cb = changed;
	error_cb = error;
	g_signal_connect(manager, "object-added", G_CALLBACK(object_changed), NULL);
	g_signal_connect(manager, "object-removed", G_CALLBACK(object_removed), NULL);
	g_signal_connect(manager, "interface-proxy-properties-changed",
			 G_CALLBACK(properties_changed), NULL);
	g_signal_connect(manager, "interface-proxy-signal", G_CALLBACK(signal_received), NULL);
	g_signal_connect(manager, "notify::name-owner", G_CALLBACK(owner_changed), NULL);
	return TRUE;
}
