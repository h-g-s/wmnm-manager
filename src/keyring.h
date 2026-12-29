/* Minimal Secret Service (gnome-keyring) client for NetworkManager secrets. */
#ifndef WMNM_KEYRING_H
#define WMNM_KEYRING_H

#include <gio/gio.h>

/* Returns a newly allocated secret, or NULL if none is stored. */
char *keyring_lookup(const char *uuid, const char *setting, const char *key);

gboolean keyring_store(const char *uuid, const char *setting, const char *key,
		       const char *label, const char *secret);

/* Removes every secret belonging to a connection. */
void keyring_delete(const char *uuid);

void keyring_free_secret(char *secret);

#endif
