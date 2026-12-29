/*
 * Talks to org.freedesktop.secrets directly over D-Bus.  Items use the same
 * attributes as nm-applet, so both programs can read each other's passwords.
 */
#include <string.h>

#include "keyring.h"

#define SS_NAME       "org.freedesktop.secrets"
#define SS_PATH       "/org/freedesktop/secrets"
#define SS_SERVICE    "org.freedesktop.Secret.Service"
#define SS_ITEM       "org.freedesktop.Secret.Item"
#define SS_COLLECTION "org.freedesktop.Secret.Collection"
#define SS_PROMPT     "org.freedesktop.Secret.Prompt"
#define SS_DEFAULT    "/org/freedesktop/secrets/aliases/default"

#define NM_SCHEMA     "org.freedesktop.NetworkManager.Connection"
#define CALL_TIMEOUT  5000
#define PROMPT_TIMEOUT 60

static GDBusConnection *bus;
static char *session;

static GVariant *call(const char *path, const char *iface, const char *method,
		      GVariant *args, const char *reply_type)
{
	GError *error = NULL;
	GVariant *ret;

	ret = g_dbus_connection_call_sync(bus, SS_NAME, path, iface, method, args,
					  reply_type ? G_VARIANT_TYPE(reply_type) : NULL,
					  G_DBUS_CALL_FLAGS_NONE, CALL_TIMEOUT, NULL, &error);
	if (!ret) {
		g_warning("keyring: %s failed: %s", method, error->message);
		g_error_free(error);
	}
	return ret;
}

static void service_gone(GDBusConnection *c, const char *sender, const char *path,
			 const char *iface, const char *signal, GVariant *args, gpointer data)
{
	g_clear_pointer(&session, g_free);
}

static gboolean keyring_open(void)
{
	GVariant *ret, *output;

	if (!bus) {
		bus = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, NULL);
		if (!bus) {
			g_warning("keyring: no session bus");
			return FALSE;
		}
		/* a restarted daemon forgets our session */
		g_dbus_connection_signal_subscribe(bus, "org.freedesktop.DBus",
						   "org.freedesktop.DBus", "NameOwnerChanged",
						   "/org/freedesktop/DBus", SS_NAME,
						   G_DBUS_SIGNAL_FLAGS_NONE, service_gone, NULL, NULL);
	}
	if (session)
		return TRUE;

	ret = call(SS_PATH, SS_SERVICE, "OpenSession",
		   g_variant_new("(sv)", "plain", g_variant_new_string("")), "(vo)");
	if (!ret)
		return FALSE;
	g_variant_get(ret, "(@vo)", &output, &session);
	g_variant_unref(output);
	g_variant_unref(ret);
	return TRUE;
}

typedef struct {
	GMainLoop *loop;
	gboolean dismissed;
} Prompt;

static void prompt_completed(GDBusConnection *c, const char *sender, const char *path,
			     const char *iface, const char *signal, GVariant *args, gpointer data)
{
	Prompt *p = data;
	GVariant *result;

	g_variant_get(args, "(b@v)", &p->dismissed, &result);
	g_variant_unref(result);
	g_main_loop_quit(p->loop);
}

static gboolean prompt_timeout(gpointer data)
{
	Prompt *p = data;

	p->dismissed = TRUE;
	g_main_loop_quit(p->loop);
	return G_SOURCE_CONTINUE;
}

/* Runs a keyring prompt (unlock dialog) and waits for the user. */
static gboolean run_prompt(const char *path)
{
	Prompt p = { NULL, TRUE };
	GVariant *ret;
	guint sub, timer;

	if (!strcmp(path, "/"))
		return TRUE;

	p.loop = g_main_loop_new(NULL, FALSE);
	sub = g_dbus_connection_signal_subscribe(bus, SS_NAME, SS_PROMPT, "Completed", path, NULL,
						 G_DBUS_SIGNAL_FLAGS_NONE, prompt_completed, &p, NULL);
	ret = call(path, SS_PROMPT, "Prompt", g_variant_new("(s)", ""), NULL);
	if (ret) {
		g_variant_unref(ret);
		timer = g_timeout_add_seconds(PROMPT_TIMEOUT, prompt_timeout, &p);
		g_main_loop_run(p.loop);
		g_source_remove(timer);
	}
	g_dbus_connection_signal_unsubscribe(bus, sub);
	g_main_loop_unref(p.loop);
	return !p.dismissed;
}

static gboolean unlock(const char *path)
{
	GVariant *ret, *done;
	const char *prompt;
	const char *paths[] = { path, NULL };
	gboolean ok;

	ret = call(SS_PATH, SS_SERVICE, "Unlock", g_variant_new("(^ao)", paths), "(aoo)");
	if (!ret)
		return FALSE;
	g_variant_get(ret, "(@ao&o)", &done, &prompt);
	ok = run_prompt(prompt);
	g_variant_unref(done);
	g_variant_unref(ret);
	return ok;
}

static GVariant *attributes(const char *uuid, const char *setting, const char *key)
{
	GVariantBuilder b;

	g_variant_builder_init(&b, G_VARIANT_TYPE("a{ss}"));
	g_variant_builder_add(&b, "{ss}", "connection-uuid", uuid);
	if (setting)
		g_variant_builder_add(&b, "{ss}", "setting-name", setting);
	if (key)
		g_variant_builder_add(&b, "{ss}", "setting-key", key);
	return g_variant_builder_end(&b);
}

/* Returns the matching item paths, unlocked ones first. */
static GPtrArray *search(const char *uuid, const char *setting, const char *key)
{
	GPtrArray *items = g_ptr_array_new_with_free_func(g_free);
	GVariant *ret;
	char **unlocked, **locked;
	int i;

	ret = call(SS_PATH, SS_SERVICE, "SearchItems",
		   g_variant_new("(@a{ss})", attributes(uuid, setting, key)), "(aoao)");
	if (!ret)
		return items;
	g_variant_get(ret, "(^ao^ao)", &unlocked, &locked);
	for (i = 0; unlocked[i]; i++)
		g_ptr_array_add(items, g_strdup(unlocked[i]));
	for (i = 0; locked[i]; i++)
		if (unlock(locked[i]))
			g_ptr_array_add(items, g_strdup(locked[i]));
	g_strfreev(unlocked);
	g_strfreev(locked);
	g_variant_unref(ret);
	return items;
}

char *keyring_lookup(const char *uuid, const char *setting, const char *key)
{
	GPtrArray *items;
	GVariant *ret, *value;
	const guchar *data;
	char *secret = NULL;
	gsize len;

	if (!keyring_open())
		return NULL;
	items = search(uuid, setting, key);
	if (items->len) {
		ret = call(g_ptr_array_index(items, 0), SS_ITEM, "GetSecret",
			   g_variant_new("(o)", session), "((oayays))");
		if (ret) {
			g_variant_get(ret, "((o@ay@ays))", NULL, NULL, &value, NULL);
			data = g_variant_get_fixed_array(value, &len, 1);
			secret = g_strndup((const char *)data, len);
			g_variant_unref(value);
			g_variant_unref(ret);
		}
	}
	g_ptr_array_free(items, TRUE);
	return secret;
}

gboolean keyring_store(const char *uuid, const char *setting, const char *key,
		       const char *label, const char *secret)
{
	GVariantBuilder props;
	GVariant *attrs, *value, *ret;
	const char *item, *prompt;
	gboolean ok;

	if (!keyring_open() || !unlock(SS_DEFAULT))
		return FALSE;

	attrs = g_variant_ref_sink(attributes(uuid, setting, key));
	g_variant_builder_init(&props, G_VARIANT_TYPE("a{sv}"));
	g_variant_builder_add(&props, "{sv}", SS_ITEM ".Label", g_variant_new_string(label));
	{
		/* libsecret records the schema name as an extra attribute */
		GVariantBuilder full;
		GVariantIter iter;
		const char *k, *v;

		g_variant_builder_init(&full, G_VARIANT_TYPE("a{ss}"));
		g_variant_iter_init(&iter, attrs);
		while (g_variant_iter_next(&iter, "{&s&s}", &k, &v))
			g_variant_builder_add(&full, "{ss}", k, v);
		g_variant_builder_add(&full, "{ss}", "xdg:schema", NM_SCHEMA);
		g_variant_builder_add(&props, "{sv}", SS_ITEM ".Attributes",
				      g_variant_builder_end(&full));
	}
	g_variant_unref(attrs);

	value = g_variant_new("(o@ay@ays)", session,
			      g_variant_new_fixed_array(G_VARIANT_TYPE_BYTE, "", 0, 1),
			      g_variant_new_fixed_array(G_VARIANT_TYPE_BYTE, secret, strlen(secret), 1),
			      "text/plain; charset=utf8");
	ret = call(SS_DEFAULT, SS_COLLECTION, "CreateItem",
		   g_variant_new("(a{sv}@(oayays)b)", &props, value, TRUE), "(oo)");
	if (!ret)
		return FALSE;
	g_variant_get(ret, "(&o&o)", &item, &prompt);
	ok = run_prompt(prompt);
	g_variant_unref(ret);
	return ok;
}

void keyring_delete(const char *uuid)
{
	GPtrArray *items;
	GVariant *ret;
	guint i;

	if (!keyring_open())
		return;
	items = search(uuid, NULL, NULL);
	for (i = 0; i < items->len; i++) {
		ret = call(g_ptr_array_index(items, i), SS_ITEM, "Delete", NULL, "(o)");
		if (ret) {
			const char *prompt;

			g_variant_get(ret, "(&o)", &prompt);
			run_prompt(prompt);
			g_variant_unref(ret);
		}
	}
	g_ptr_array_free(items, TRUE);
}

void keyring_free_secret(char *secret)
{
	if (secret) {
		explicit_bzero(secret, strlen(secret));
		g_free(secret);
	}
}
