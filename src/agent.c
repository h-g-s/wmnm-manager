#include <string.h>

#include "agent.h"
#include "dialog.h"
#include "keyring.h"
#include "nm.h"

#define AGENT_PATH    "/org/freedesktop/NetworkManager/SecretAgent"
#define AGENT_ID      "org.wmnm.manager"
#define AGENT_ERROR   "org.freedesktop.NetworkManager.SecretAgent."

enum { GET_ALLOW_INTERACTION = 0x1, GET_REQUEST_NEW = 0x2 };
enum { SECRET_AGENT_OWNED = 0x1, SECRET_NOT_SAVED = 0x2 };

static const char introspection[] =
	"<node>"
	" <interface name='org.freedesktop.NetworkManager.SecretAgent'>"
	"  <method name='GetSecrets'>"
	"   <arg type='a{sa{sv}}' direction='in'/><arg type='o' direction='in'/>"
	"   <arg type='s' direction='in'/><arg type='as' direction='in'/>"
	"   <arg type='u' direction='in'/><arg type='a{sa{sv}}' direction='out'/>"
	"  </method>"
	"  <method name='CancelGetSecrets'>"
	"   <arg type='o' direction='in'/><arg type='s' direction='in'/>"
	"  </method>"
	"  <method name='SaveSecrets'>"
	"   <arg type='a{sa{sv}}' direction='in'/><arg type='o' direction='in'/>"
	"  </method>"
	"  <method name='DeleteSecrets'>"
	"   <arg type='a{sa{sv}}' direction='in'/><arg type='o' direction='in'/>"
	"  </method>"
	" </interface>"
	"</node>";

/* a password dialog waiting for the user */
typedef struct {
	GDBusMethodInvocation *invocation;
	Dialog *dialog;
	char *path, *setting, *key, *uuid, *id;
	guint32 flags;		/* NMSettingSecretFlags */
} Request;

static WMScreen *screen;
static GDBusConnection *bus;
static GList *requests;

static char *lookup_string(GVariant *settings, const char *setting, const char *key)
{
	GVariant *group;
	char *value = NULL;

	group = g_variant_lookup_value(settings, setting, G_VARIANT_TYPE("a{sv}"));
	if (group) {
		g_variant_lookup(group, key, "s", &value);
		g_variant_unref(group);
	}
	return value;
}

static guint32 lookup_flags(GVariant *settings, const char *setting, const char *key)
{
	GVariant *group;
	guint32 flags = 0;
	char *name;

	/* wep-key0..3 share one flags property */
	name = g_str_has_prefix(key, "wep-key") ? g_strdup("wep-key-flags")
						: g_strconcat(key, "-flags", NULL);
	group = g_variant_lookup_value(settings, setting, G_VARIANT_TYPE("a{sv}"));
	if (group) {
		g_variant_lookup(group, name, "u", &flags);
		g_variant_unref(group);
	}
	g_free(name);
	return flags;
}

/* The one secret we know how to ask for in a given setting, or NULL. */
static char *secret_key(GVariant *settings, const char *setting)
{
	char *key_mgmt, *result = NULL;

	if (!strcmp(setting, "802-11-wireless-security")) {
		key_mgmt = lookup_string(settings, setting, "key-mgmt");
		if (!g_strcmp0(key_mgmt, "wpa-psk") || !g_strcmp0(key_mgmt, "sae")) {
			result = g_strdup("psk");
		} else if (!g_strcmp0(key_mgmt, "none")) {
			GVariant *group = g_variant_lookup_value(settings, setting,
								 G_VARIANT_TYPE("a{sv}"));
			guint32 index = 0;

			g_variant_lookup(group, "wep-tx-keyidx", "u", &index);
			g_variant_unref(group);
			result = g_strdup_printf("wep-key%u", MIN(index, 3));
		} else if (!g_strcmp0(key_mgmt, "ieee8021x")) {
			char *auth = lookup_string(settings, setting, "auth-alg");

			if (!g_strcmp0(auth, "leap"))
				result = g_strdup("leap-password");
			g_free(auth);
		}
		g_free(key_mgmt);
	} else if (!strcmp(setting, "802-1x")) {
		/* password based EAP only; certificates need the editor */
		GVariant *group = g_variant_lookup_value(settings, setting, G_VARIANT_TYPE("a{sv}"));

		if (group) {
			const char **eap = NULL;

			if (g_variant_lookup(group, "eap", "^a&s", &eap) && !g_strv_contains(eap, "tls"))
				result = g_strdup("password");
			g_free(eap);
			g_variant_unref(group);
		}
	}
	return result;
}

static GVariant *reply_with(const char *setting, const char *key, const char *secret)
{
	GVariantBuilder all, group;

	g_variant_builder_init(&group, G_VARIANT_TYPE("a{sv}"));
	g_variant_builder_add(&group, "{sv}", key, g_variant_new_string(secret));
	g_variant_builder_init(&all, G_VARIANT_TYPE("a{sa{sv}}"));
	g_variant_builder_add(&all, "{sa{sv}}", setting, &group);
	return g_variant_new("(a{sa{sv}})", &all);
}

static void fail(GDBusMethodInvocation *invocation, const char *name, const char *message)
{
	char *full = g_strconcat(AGENT_ERROR, name, NULL);

	g_dbus_method_invocation_return_dbus_error(invocation, full, message);
	g_free(full);
}

static void store(const char *uuid, const char *id, const char *setting, const char *key,
		  const char *secret)
{
	char *label = g_strdup_printf("Network secret for %s/%s/%s", id, setting, key);

	if (!keyring_store(uuid, setting, key, label, secret))
		g_warning("could not save the password for %s in the keyring", id);
	g_free(label);
}

static void request_free(Request *r)
{
	requests = g_list_remove(requests, r);
	g_free(r->path);
	g_free(r->setting);
	g_free(r->key);
	g_free(r->uuid);
	g_free(r->id);
	g_free(r);
}

static void dialog_done(const char *password, void *data)
{
	Request *r = data;

	if (password) {
		if ((r->flags & SECRET_AGENT_OWNED) && !(r->flags & SECRET_NOT_SAVED))
			store(r->uuid, r->id, r->setting, r->key, password);
		g_dbus_method_invocation_return_value(r->invocation,
						      reply_with(r->setting, r->key, password));
	} else {
		fail(r->invocation, "UserCanceled", "Cancelled by the user");
		/* don't leave behind a profile that never had a password */
		if (nm_is_new_connection(r->path))
			nm_delete_connection(r->path);
	}
	request_free(r);
}

static void cancel(const char *path, const char *setting)
{
	GList *l = requests;

	while (l) {
		Request *r = l->data;

		l = l->next;
		if (!strcmp(r->path, path) && !strcmp(r->setting, setting)) {
			dialog_close(r->dialog);
			fail(r->invocation, "AgentCanceled", "Request cancelled");
			request_free(r);
		}
	}
}

static void get_secrets(GVariant *params, GDBusMethodInvocation *invocation)
{
	GVariant *settings;
	const char *path, *setting;
	char *uuid, *id, *key;
	guint32 flags, secret_flags;

	g_variant_get(params, "(@a{sa{sv}}&o&s^a&su)", &settings, &path, &setting, NULL, &flags);
	uuid = lookup_string(settings, "connection", "uuid");
	id = lookup_string(settings, "connection", "id");
	key = secret_key(settings, setting);

	if (!uuid || !id || !key) {
		fail(invocation, "NoSecrets", "Unsupported secret type");
		goto out;
	}
	cancel(path, setting);	/* a newer request replaces an older one */
	secret_flags = lookup_flags(settings, setting, key);

	if (!(flags & GET_REQUEST_NEW)) {
		char *secret = keyring_lookup(uuid, setting, key);

		if (secret) {
			g_dbus_method_invocation_return_value(invocation,
							      reply_with(setting, key, secret));
			keyring_free_secret(secret);
			goto out;
		}
	}

	if (flags & (GET_ALLOW_INTERACTION | GET_REQUEST_NEW)) {
		Request *r = g_new0(Request, 1);

		r->invocation = invocation;
		r->path = g_strdup(path);
		r->setting = g_strdup(setting);
		r->key = g_strdup(key);
		r->uuid = g_strdup(uuid);
		r->id = g_strdup(id);
		r->flags = secret_flags;
		requests = g_list_prepend(requests, r);
		r->dialog = dialog_new(screen, id, (flags & GET_REQUEST_NEW) != 0, dialog_done, r);
	} else {
		fail(invocation, "NoSecrets", "No stored password");
	}
out:
	g_variant_unref(settings);
	g_free(uuid);
	g_free(id);
	g_free(key);
}

static void save_secrets(GVariant *settings)
{
	static const struct {
		const char *setting, *key;
	} known[] = {
		{ "802-11-wireless-security", "psk" },
		{ "802-11-wireless-security", "wep-key0" },
		{ "802-11-wireless-security", "wep-key1" },
		{ "802-11-wireless-security", "wep-key2" },
		{ "802-11-wireless-security", "wep-key3" },
		{ "802-11-wireless-security", "leap-password" },
		{ "802-1x", "password" },
	};
	char *uuid = lookup_string(settings, "connection", "uuid");
	char *id = lookup_string(settings, "connection", "id");
	gsize i;

	for (i = 0; uuid && id && i < G_N_ELEMENTS(known); i++) {
		char *secret = lookup_string(settings, known[i].setting, known[i].key);
		guint32 flags = lookup_flags(settings, known[i].setting, known[i].key);

		if (secret && *secret && (flags & SECRET_AGENT_OWNED) && !(flags & SECRET_NOT_SAVED))
			store(uuid, id, known[i].setting, known[i].key, secret);
		keyring_free_secret(secret);
	}
	g_free(uuid);
	g_free(id);
}

/* Only NetworkManager itself may talk to the agent. */
static gboolean from_network_manager(const char *sender)
{
	GVariant *ret;
	const char *owner;
	gboolean same;

	ret = g_dbus_connection_call_sync(bus, "org.freedesktop.DBus", "/org/freedesktop/DBus",
					  "org.freedesktop.DBus", "GetNameOwner",
					  g_variant_new("(s)", NM_BUS_NAME), G_VARIANT_TYPE("(s)"),
					  G_DBUS_CALL_FLAGS_NONE, 2000, NULL, NULL);
	if (!ret)
		return FALSE;
	g_variant_get(ret, "(&s)", &owner);
	same = !g_strcmp0(owner, sender);
	g_variant_unref(ret);
	return same;
}

static void method_call(GDBusConnection *connection, const char *sender, const char *path,
			const char *iface, const char *method, GVariant *params,
			GDBusMethodInvocation *invocation, gpointer data)
{
	GVariant *settings;
	const char *conn, *setting;

	if (!from_network_manager(sender)) {
		fail(invocation, "PermissionDenied", "Not NetworkManager");
		return;
	}
	if (!strcmp(method, "GetSecrets")) {
		get_secrets(params, invocation);
		return;
	}
	if (!strcmp(method, "CancelGetSecrets")) {
		g_variant_get(params, "(&o&s)", &conn, &setting);
		cancel(conn, setting);
	} else {
		g_variant_get(params, "(@a{sa{sv}}&o)", &settings, &conn);
		if (!strcmp(method, "SaveSecrets")) {
			save_secrets(settings);
		} else {
			char *uuid = lookup_string(settings, "connection", "uuid");

			if (uuid)
				keyring_delete(uuid);
			g_free(uuid);
		}
		g_variant_unref(settings);
	}
	g_dbus_method_invocation_return_value(invocation, NULL);
}

static void registered(GObject *source, GAsyncResult *result, gpointer data)
{
	GError *error = NULL;
	GVariant *ret = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), result, &error);

	if (ret) {
		g_variant_unref(ret);
	} else {
		g_warning("cannot register secret agent: %s", error->message);
		g_error_free(error);
	}
}

/* (Re)register whenever NetworkManager appears on the bus. */
static void nm_appeared(GDBusConnection *connection, const char *name, const char *owner,
			gpointer data)
{
	g_dbus_connection_call(connection, NM_BUS_NAME, "/org/freedesktop/NetworkManager/AgentManager",
			       NM_BUS_NAME ".AgentManager", "Register",
			       g_variant_new("(s)", AGENT_ID), NULL, G_DBUS_CALL_FLAGS_NONE,
			       -1, NULL, registered, NULL);
}

gboolean agent_init(WMScreen *scr, GDBusConnection *system_bus, GError **error)
{
	static const GDBusInterfaceVTable vtable = { method_call, NULL, NULL, { 0 } };
	GDBusNodeInfo *node;
	guint id;

	screen = scr;
	bus = system_bus;
	node = g_dbus_node_info_new_for_xml(introspection, error);
	if (!node)
		return FALSE;
	id = g_dbus_connection_register_object(bus, AGENT_PATH, node->interfaces[0], &vtable,
					       NULL, NULL, error);
	g_dbus_node_info_unref(node);
	if (!id)
		return FALSE;
	g_bus_watch_name_on_connection(bus, NM_BUS_NAME, G_BUS_NAME_WATCHER_FLAGS_NONE,
				       nm_appeared, NULL, NULL, NULL);
	return TRUE;
}
