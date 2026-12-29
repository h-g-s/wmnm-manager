/*
 * wmnm-manager: a Window Maker dockapp for NetworkManager.
 *
 * WINGs owns the main loop; the GLib main context used by GDBus is driven
 * from it through WINGs input handlers.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <WINGs/WINGs.h>
#include <gio/gio.h>

#include "agent.h"
#include "dock.h"
#include "nm.h"
#include "popup.h"

#ifndef VERSION
#define VERSION "unknown"
#endif

static WMHandlerID refresh_timer;

static void refresh(void *data)
{
	NetStatus status;

	refresh_timer = NULL;
	nm_get_status(&status);
	dock_update(&status);
	popup_refresh();
}

/* NetworkManager reports changes in bursts; redraw once per burst */
static void network_changed(void)
{
	if (!refresh_timer)
		refresh_timer = WMAddTimerHandler(100, refresh, NULL);
}

static void network_error(const char *message)
{
	dock_message(message);
}

static void run_glib(void)
{
	while (g_main_context_iteration(NULL, FALSE))
		;
}

static void glib_ready(int fd, int mask, void *data)
{
	run_glib();
}

/* for GLib timeouts, which have no file descriptor */
static void glib_tick(void *data)
{
	run_glib();
	WMAddTimerHandler(1000, glib_tick, NULL);
}

static void watch_glib(void)
{
	GMainContext *context = g_main_context_default();
	GPollFD fds[16];
	int n, i, priority, timeout;

	/* owning the context makes other threads wake it up */
	g_main_context_acquire(context);
	run_glib();
	g_main_context_prepare(context, &priority);
	n = g_main_context_query(context, priority, &timeout, fds, G_N_ELEMENTS(fds));
	for (i = 0; i < n && i < (int)G_N_ELEMENTS(fds); i++)
		WMAddInputHandler(fds[i].fd, WIReadMask, glib_ready, NULL);
	glib_tick(NULL);
}

static void usage(const char *program, int status)
{
	fprintf(status ? stderr : stdout,
		"Usage: %s [options]\n"
		"  -display NAME   X display to use\n"
		"  -s SIZE         tile size in pixels (default 64)\n"
		"  --no-agent      do not handle passwords (leave that to another agent)\n"
		"  -v, --version   print the version\n"
		"  -h, --help      this help\n", program);
	exit(status);
}

int main(int argc, char **argv)
{
	const char *display = NULL;
	char **original_argv;
	int original_argc = argc, size = 64, i;
	gboolean use_agent = TRUE;
	GError *error = NULL;
	WMScreen *screen;
	XEvent event;

	original_argv = g_new0(char *, argc + 1);
	memcpy(original_argv, argv, argc * sizeof(char *));

	for (i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "-display") && i + 1 < argc)
			display = argv[++i];
		else if (!strcmp(argv[i], "-s") && i + 1 < argc)
			size = atoi(argv[++i]);
		else if (!strcmp(argv[i], "--no-agent"))
			use_agent = FALSE;
		else if (!strcmp(argv[i], "-v") || !strcmp(argv[i], "--version")) {
			puts("wmnm-manager " VERSION);
			return 0;
		} else if (!strcmp(argv[i], "-h") || !strcmp(argv[i], "--help"))
			usage(argv[0], 0);
		else
			usage(argv[0], 1);
	}
	if (size < 24 || size > 256)
		usage(argv[0], 1);

	WMInitializeApplication("wmnm-manager", &argc, argv);
	screen = WMOpenScreen(display);
	if (!screen) {
		fprintf(stderr, "wmnm-manager: cannot open display\n");
		return 1;
	}

	if (!nm_init(network_changed, network_error, &error)) {
		fprintf(stderr, "wmnm-manager: cannot reach the system bus: %s\n", error->message);
		return 1;
	}
	dock_init(screen, original_argc, original_argv, size, popup_toggle);
	popup_init(screen);
	if (use_agent && !agent_init(screen, nm_bus(), &error)) {
		fprintf(stderr, "wmnm-manager: no secret agent: %s\n", error->message);
		g_clear_error(&error);
	}
	WMHookEventHandler(dock_handle_event);
	watch_glib();
	refresh(NULL);

	for (;;) {
		WMNextEvent(WMScreenDisplay(screen), &event);
		WMHandleEvent(&event);
	}
}
