#include <string.h>

#include <X11/Xlib.h>
#include <X11/keysym.h>
#include <X11/extensions/Xinerama.h>
#include <cairo/cairo-xlib.h>
#include <wraster.h>

#include "dock.h"
#include "draw.h"
#include "nm.h"
#include "popup.h"

#define MAX_ROWS    12
#define PAD         4
#define RESCAN_MS   10000

static WMScreen *screen;
static Display *dpy;
/* the list grows with the configured font */
static int width, row_height, header_height, button_height;
static WMWindow *window;
static WMFrame *frame;
static WMLabel *header, *empty;
static WMList *list;
static WMButton *rescan_button, *wifi_button;
static WMFont *font, *bold_font;
static GPtrArray *entries;
static char *signature;
static Bool visible;
static WMHandlerID scan_timer;

static void popup_close(void)
{
	if (!visible)
		return;
	visible = False;
	XUngrabPointer(dpy, CurrentTime);
	XUngrabKeyboard(dpy, CurrentTime);
	WMUnmapWidget(window);
	XFlush(dpy);
	if (scan_timer)
		WMDeleteTimerHandler(scan_timer);
	scan_timer = NULL;
}

static void draw_row(WMList *lPtr, int index, Drawable d, char *text, int state, WMRect *rect)
{
	const Color dark = { 0.12, 0.12, 0.12 }, faint = { 0.55, 0.55, 0.55 };
	RContext *ctx = WMScreenRContext(screen);
	WMColor *back, *fore;
	WMFont *f;
	NetEntry *e;
	cairo_surface_t *surface;
	cairo_t *cr;
	int w = rect->size.width, h = rect->size.height;
	int len, max_width;

	if (!entries || index >= (int)entries->len)
		return;
	e = g_ptr_array_index(entries, index);

	back = (state & WLDSSelected) ? WMWhiteColor(screen) : WMGrayColor(screen);
	XFillRectangle(dpy, d, WMColorGC(back), 0, 0, w, h);
	WMReleaseColor(back);

	surface = cairo_xlib_surface_create(dpy, d, ctx->visual, w, h);
	cr = cairo_create(surface);
	cairo_translate(cr, 0, (h - 24) / 2);	/* the icons are 24 high */
	if (e->kind == ENTRY_WIFI) {
		draw_wifi(cr, 13, 18, 15, draw_level(e->strength), dark,
			  (Color){ 0.56, 0.56, 0.56 });
		if (e->secure)
			draw_lock(cr, w - 34, 6, 12, faint);
	} else {
		cairo_set_source_rgb(cr, dark.r, dark.g, dark.b);
		cairo_rectangle(cr, 7, 6, 12, 8);
		cairo_rectangle(cr, 12, 14, 2, 3);
		cairo_rectangle(cr, 6, 17, 14, 2);
		cairo_fill(cr);
	}
	if (e->active) {	/* check mark */
		cairo_set_source_rgb(cr, 0.05, 0.40, 0.15);
		cairo_set_line_width(cr, 2.5);
		cairo_move_to(cr, w - 17, 12);
		cairo_line_to(cr, w - 13, 16);
		cairo_line_to(cr, w - 6, 7);
		cairo_stroke(cr);
	}
	cairo_destroy(cr);
	cairo_surface_destroy(surface);

	f = e->active ? bold_font : font;
	max_width = w - 28 - 38;
	len = strlen(text);
	fore = WMBlackColor(screen);
	if (WMWidthOfString(f, text, len) > max_width) {
		char *cut, *end = text + len;
		int dots = WMWidthOfString(f, "…", strlen("…"));

		while (end > text && WMWidthOfString(f, text, end - text) + dots > max_width)
			end = g_utf8_find_prev_char(text, end);
		cut = g_strdup_printf("%.*s…", (int)(end - text), text);
		WMDrawString(screen, d, fore, f, 28, (h - (int)WMFontHeight(f)) / 2, cut, strlen(cut));
		g_free(cut);
	} else {
		WMDrawString(screen, d, fore, f, 28, (h - (int)WMFontHeight(f)) / 2, text, len);
	}
	WMReleaseColor(fore);
}

/* Which side of the tile has room: the half of its monitor it is not in. */
static void place(int width, int height)
{
	int x, y, tile, mx = 0, my = 0, mw, mh, i, n = 0;
	int px, py;
	XineramaScreenInfo *info = NULL;

	dock_geometry(&x, &y, &tile);
	mw = WidthOfScreen(DefaultScreenOfDisplay(dpy));
	mh = HeightOfScreen(DefaultScreenOfDisplay(dpy));
	if (XineramaIsActive(dpy))
		info = XineramaQueryScreens(dpy, &n);
	for (i = 0; i < n; i++) {
		if (x + tile / 2 >= info[i].x_org && x + tile / 2 < info[i].x_org + info[i].width &&
		    y + tile / 2 >= info[i].y_org && y + tile / 2 < info[i].y_org + info[i].height) {
			mx = info[i].x_org;
			my = info[i].y_org;
			mw = info[i].width;
			mh = info[i].height;
			break;
		}
	}
	if (info)
		XFree(info);

	px = x + tile / 2 > mx + mw / 2 ? x - width - 2 : x + tile + 2;
	py = y;
	if (py + height > my + mh)
		py = my + mh - height;
	px = CLAMP(px, mx, MAX(mx, mx + mw - width));
	py = MAX(py, my);
	WMMoveWidget(window, px, py);
}

static char *describe(const NetStatus *st, GPtrArray *list_entries)
{
	GString *s = g_string_new(NULL);
	guint i;

	g_string_append_printf(s, "%d%d%d\n", st->running, st->wifi_present, st->wifi_enabled);
	for (i = 0; i < list_entries->len; i++) {
		NetEntry *e = g_ptr_array_index(list_entries, i);

		g_string_append_printf(s, "%s\t%d%d\t%d\n", e->label, e->active, e->secure,
				       draw_level(e->strength));
	}
	return g_string_free(s, FALSE);
}

static Bool pointer_inside(void)
{
	Window root, child;
	XWindowAttributes attr;
	int rx, ry, x, y;
	unsigned int mask;

	if (!XQueryPointer(dpy, WMWidgetXID(window), &root, &child, &rx, &ry, &x, &y, &mask))
		return False;
	XGetWindowAttributes(dpy, WMWidgetXID(window), &attr);
	return x >= 0 && y >= 0 && x < attr.width && y < attr.height;
}

/* Keeps rows where the user sees them; newcomers go to the end. */
static void keep_order(GPtrArray *fresh, const GPtrArray *old)
{
	guint i, j, next = 0;

	for (i = 0; i < old->len; i++) {
		const NetEntry *was = g_ptr_array_index(old, i);

		for (j = next; j < fresh->len; j++) {
			NetEntry *e = g_ptr_array_index(fresh, j);

			if (e->kind != was->kind || strcmp(e->label, was->label))
				continue;
			memmove(&fresh->pdata[next + 1], &fresh->pdata[next],
				(j - next) * sizeof(gpointer));
			fresh->pdata[next++] = e;
			break;
		}
	}
}

static void populate(Bool keep_position)
{
	NetStatus st;
	GPtrArray *fresh;
	char *sig;
	int rows, list_height, height, position;
	guint i;

	nm_get_status(&st);
	fresh = st.running ? nm_list_entries() : g_ptr_array_new();
	if (keep_position && entries && pointer_inside())
		keep_order(fresh, entries);
	sig = describe(&st, fresh);

	/* keep the newest object paths even if nothing visible changed */
	if (keep_position && signature && !strcmp(sig, signature)) {
		g_ptr_array_free(entries, TRUE);
		entries = fresh;
		g_free(sig);
		return;
	}
	g_free(signature);
	signature = sig;
	if (entries)
		g_ptr_array_free(entries, TRUE);
	entries = fresh;

	position = keep_position ? WMGetListPosition(list) : 0;
	WMClearList(list);
	for (i = 0; i < entries->len; i++) {
		NetEntry *e = g_ptr_array_index(entries, i);

		WMAddListItem(list, e->label);
	}

	rows = CLAMP((int)entries->len, 1, MAX_ROWS);
	list_height = rows * row_height + 6;
	height = header_height + list_height + button_height + 8 + PAD;

	WMResizeWidget(window, width, height);
	WMResizeWidget(frame, width, height);
	WMResizeWidget(list, width - 2 * PAD, list_height);
	WMMoveWidget(rescan_button, PAD, header_height + list_height + 5);
	WMMoveWidget(wifi_button, width / 2 + PAD / 2, header_height + list_height + 5);
	WMSetButtonText(wifi_button, st.wifi_enabled ? "Turn Wi-Fi off" : "Turn Wi-Fi on");
	WMSetButtonEnabled(wifi_button, st.wifi_present);
	WMSetButtonEnabled(rescan_button, st.wifi_present && st.wifi_enabled);
	WMSetListPosition(list, position);

	if (entries->len) {
		WMUnmapWidget(empty);
	} else {
		WMMoveWidget(empty, PAD + 2, header_height + 2);
		WMSetLabelText(empty, !st.running ? "NetworkManager is not running"
			       : st.wifi_present && !st.wifi_enabled ? "Wi-Fi is off"
			       : "No networks found");
		WMMapWidget(empty);
		XRaiseWindow(dpy, WMWidgetXID(empty));
	}
	place(width, height);
}

void popup_refresh(void)
{
	if (visible)
		populate(True);
}

static void scan_again(void *data)
{
	nm_request_scan();
	scan_timer = WMAddTimerHandler(RESCAN_MS, scan_again, NULL);
}

static void popup_open(void)
{
	populate(False);
	WMMapWidget(window);
	XRaiseWindow(dpy, WMWidgetXID(window));
	visible = True;
	/* clicks anywhere else close the list */
	XGrabPointer(dpy, WMWidgetXID(window), True, ButtonPressMask | ButtonReleaseMask,
		     GrabModeAsync, GrabModeAsync, None, None, CurrentTime);
	XGrabKeyboard(dpy, WMWidgetXID(window), True, GrabModeAsync, GrabModeAsync, CurrentTime);
	scan_again(NULL);
}

void popup_toggle(void)
{
	if (visible)
		popup_close();
	else
		popup_open();
}

static void selected(WMWidget *widget, void *data)
{
	int row = WMGetListSelectedItemRow(list);
	NetEntry *e;

	if (!visible || row < 0 || row >= (int)entries->len)
		return;
	e = g_ptr_array_index(entries, row);
	popup_close();
	if (!e->active)
		nm_connect(e);
}

static void on_rescan(WMWidget *widget, void *data)
{
	nm_request_scan();
}

static void on_wifi(WMWidget *widget, void *data)
{
	NetStatus st;

	nm_get_status(&st);
	popup_close();
	nm_set_wifi_enabled(!st.wifi_enabled);
}

static void window_event(XEvent *event, void *data)
{
	if (event->type == KeyPress) {
		if (XLookupKeysym(&event->xkey, 0) == XK_Escape)
			popup_close();
	} else if (event->type == ButtonPress && event->xbutton.window == WMWidgetXID(window)) {
		XWindowAttributes attr;

		XGetWindowAttributes(dpy, event->xbutton.window, &attr);
		if (event->xbutton.x < 0 || event->xbutton.y < 0 ||
		    event->xbutton.x >= attr.width || event->xbutton.y >= attr.height)
			popup_close();
	}
}

void popup_init(WMScreen *scr)
{
	XSetWindowAttributes attr;
	int text_height;

	screen = scr;
	dpy = WMScreenDisplay(scr);
	font = WMDefaultSystemFont(scr);
	bold_font = WMDefaultBoldSystemFont(scr);
	text_height = MAX(WMFontHeight(font), WMFontHeight(bold_font));
	width = MAX(260, 14 * text_height);
	row_height = MAX(24, text_height + 5);
	header_height = MAX(26, text_height + 8);
	button_height = MAX(26, text_height + 8);

	window = WMCreateWindowWithStyle(scr, "wmnmNetworks", 0);
	WMSetWindowTitle(window, "wmnmNetworks");
	WMResizeWidget(window, width, 100);

	frame = WMCreateFrame(window);
	WMSetFrameRelief(frame, WRRaised);

	header = WMCreateLabel(frame);
	WMMoveWidget(header, PAD, 4);
	WMResizeWidget(header, width - 2 * PAD, header_height - 8);
	WMSetLabelFont(header, bold_font);
	WMSetLabelText(header, "Networks");
	WMSetLabelTextAlignment(header, WACenter);

	list = WMCreateList(frame);
	WMMoveWidget(list, PAD, header_height);
	WMSetListUserDrawProc(list, draw_row);
	WMSetListUserDrawItemHeight(list, row_height);
	WMSetListAction(list, selected, NULL);

	empty = WMCreateLabel(frame);
	WMResizeWidget(empty, width - 2 * PAD - 4, row_height);
	WMSetLabelTextAlignment(empty, WACenter);

	rescan_button = WMCreateCommandButton(frame);
	WMResizeWidget(rescan_button, width / 2 - PAD - PAD / 2, button_height);
	WMSetButtonText(rescan_button, "Rescan");
	WMSetButtonAction(rescan_button, on_rescan, NULL);

	wifi_button = WMCreateCommandButton(frame);
	WMResizeWidget(wifi_button, width / 2 - PAD - PAD / 2, button_height);
	WMSetButtonAction(wifi_button, on_wifi, NULL);

	WMRealizeWidget(window);
	/* no decorations or focus handling from the window manager */
	attr.override_redirect = True;
	attr.save_under = True;
	XChangeWindowAttributes(dpy, WMWidgetXID(window), CWOverrideRedirect | CWSaveUnder, &attr);
	WMCreateEventHandler(WMWidgetView(window), ButtonPressMask | KeyPressMask, window_event, NULL);

	WMMapSubwidgets(frame);
	WMMapSubwidgets(window);
}
