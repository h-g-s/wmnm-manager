#include <math.h>
#include <string.h>

#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/extensions/shape.h>
#include <cairo/cairo-xlib.h>
#include <wraster.h>

#include "dock.h"
#include "draw.h"

#define MESSAGE_MS  4000
#define SCROLL_MS   120
#define SCROLL_HOLD 12		/* ticks to rest before scrolling a long name */
#define ANIMATE_MS  300

/* layout in a 64x64 design space */
#define PANEL_X     4.0
#define PANEL_SIZE  56.0
#define TEXT_X      7
#define TEXT_W      50
#define TEXT_MAX_H  22		/* larger fonts would hide the symbol */

static WMScreen *screen;
static Display *dpy;
static Window leader, icon;
static Pixmap canvas, strip;
static cairo_surface_t *surface;
static WMFont *font, *small_font;
static WMColor *text_color, *dim_color, *alert_color;
static void (*click_cb)(void);
static int size;
static double scale;
static int text_y, text_h;	/* the caption strip, sized by the font */

static NetStatus status;
static char message[64];
static WMHandlerID message_timer, anim_timer;
static int scroll_offset, scroll_hold, frame;

static void redraw(void);

static int px(double v)
{
	return (int)lround(v * scale);
}

static void rounded_rectangle(cairo_t *cr, double x, double y, double w, double h, double r)
{
	cairo_new_sub_path(cr);
	cairo_arc(cr, x + w - r, y + r, r, -M_PI / 2, 0);
	cairo_arc(cr, x + w - r, y + h - r, r, 0, M_PI / 2);
	cairo_arc(cr, x + r, y + h - r, r, M_PI / 2, M_PI);
	cairo_arc(cr, x + r, y + r, r, M_PI, 3 * M_PI / 2);
	cairo_close_path(cr);
}

static void draw_panel(cairo_t *cr)
{
	cairo_pattern_t *p;

	p = cairo_pattern_create_linear(0, PANEL_X, 0, PANEL_X + PANEL_SIZE);
	cairo_pattern_add_color_stop_rgb(p, 0, 0.17, 0.20, 0.23);
	cairo_pattern_add_color_stop_rgb(p, 1, 0.07, 0.08, 0.10);
	cairo_set_source(cr, p);
	cairo_paint(cr);
	cairo_pattern_destroy(p);

	cairo_set_source_rgb(cr, 0.34, 0.39, 0.44);
	cairo_set_line_width(cr, 1);
	rounded_rectangle(cr, PANEL_X + 0.5, PANEL_X + 0.5, PANEL_SIZE - 1, PANEL_SIZE - 1, 6);
	cairo_stroke(cr);
}

/* a small network of three hosts, for wired connections */
static void draw_wired(cairo_t *cr, Color c)
{
	cairo_set_source_rgb(cr, c.r, c.g, c.b);
	cairo_set_line_width(cr, 2.5);
	cairo_move_to(cr, 32, 23);
	cairo_line_to(cr, 32, 30);
	cairo_move_to(cr, 21, 35);
	cairo_line_to(cr, 21, 30);
	cairo_line_to(cr, 43, 30);
	cairo_line_to(cr, 43, 35);
	cairo_stroke(cr);
	rounded_rectangle(cr, 25, 12, 14, 11, 2);
	cairo_fill(cr);
	rounded_rectangle(cr, 14, 33, 14, 9, 2);
	cairo_fill(cr);
	rounded_rectangle(cr, 36, 33, 14, 9, 2);
	cairo_fill(cr);
}

static void draw_cross(cairo_t *cr, double x, double y)
{
	cairo_set_source_rgb(cr, 0.93, 0.33, 0.30);
	cairo_set_line_width(cr, 3);
	cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
	cairo_move_to(cr, x - 4, y - 4);
	cairo_line_to(cr, x + 4, y + 4);
	cairo_move_to(cr, x + 4, y - 4);
	cairo_line_to(cr, x - 4, y + 4);
	cairo_stroke(cr);
}

static const char *caption(WMColor **color)
{
	*color = text_color;
	if (*message) {
		*color = alert_color;
		return message;
	}
	if (!status.running) {
		*color = dim_color;
		return "No NM";
	}
	if (status.connected || status.connecting)
		return status.type == NET_WIRED ? "Wired" : status.name;
	*color = dim_color;
	if (status.wifi_present && !status.wifi_enabled)
		return "Wi-Fi off";
	return "Offline";
}

/* draws the bottom line; long names scroll like a marquee */
static void draw_caption(void)
{
	WMColor *color;
	const char *text = caption(&color);
	int len = strlen(text);
	int w = px(TEXT_W), h = text_h;
	int tw = WMWidthOfString(font, text, len);
	int y = (h - (int)WMFontHeight(font)) / 2;
	GC gc = DefaultGC(dpy, DefaultScreen(dpy));

	XCopyArea(dpy, canvas, strip, gc, px(TEXT_X), text_y, w, h, 0, 0);
	if (tw <= w) {
		WMDrawString(screen, strip, color, font, (w - tw) / 2, y, text, len);
	} else {
		int period = tw + px(20);

		scroll_offset %= period;
		WMDrawString(screen, strip, color, font, -scroll_offset, y, text, len);
		WMDrawString(screen, strip, color, font, period - scroll_offset, y, text, len);
	}
	XCopyArea(dpy, strip, canvas, gc, 0, 0, w, h, px(TEXT_X), text_y);
}

static void redraw(void)
{
	const Color off = { 0.27, 0.31, 0.35 };
	const Color grey = { 0.45, 0.50, 0.55 };
	const Color cyan = { 0.35, 0.78, 0.95 };
	cairo_t *cr;
	char percent[8] = "";
	double dot, radius;

	cr = cairo_create(surface);
	cairo_scale(cr, scale, scale);
	draw_panel(cr);

	/* fit the symbol into the space above the caption */
	dot = MIN(39, text_y / scale - 3);
	radius = MIN(25, dot - 16);	/* leaves a corner for the percentage */

	if (status.connecting && status.type != NET_WIRED) {
		draw_wifi(cr, 32, dot, radius, frame % 4, cyan, off);
	} else if (status.connected && status.type == NET_WIFI) {
		draw_wifi(cr, 32, dot, radius, draw_level(status.strength),
			  draw_signal_color(status.strength), off);
		g_snprintf(percent, sizeof(percent), "%d%%", status.strength);
	} else if (status.connected || status.connecting) {
		cairo_translate(cr, 0, dot - 39);
		draw_wired(cr, status.connecting && !(frame & 1) ? off : cyan);
	} else {
		draw_wifi(cr, 32, dot, radius, 0, grey, off);
		draw_cross(cr, 46, dot - 4);
	}
	cairo_destroy(cr);
	cairo_surface_flush(surface);

	if (*percent) {
		int len = strlen(percent);

		WMDrawString(screen, canvas, dim_color, small_font,
			     px(57) - WMWidthOfString(small_font, percent, len), px(4), percent, len);
	}
	draw_caption();
	cairo_surface_mark_dirty(surface);

	XSetWindowBackgroundPixmap(dpy, icon, canvas);
	XClearWindow(dpy, icon);
	XSetWindowBackgroundPixmap(dpy, leader, canvas);
	XClearWindow(dpy, leader);
	XFlush(dpy);
}

/* runs only while something moves: connecting or a name too long to fit */
static void animate(void *data)
{
	WMColor *color;
	const char *text;
	gboolean scrolling;

	anim_timer = NULL;
	text = caption(&color);
	scrolling = WMWidthOfString(font, text, strlen(text)) > px(TEXT_W);

	if (status.connecting)
		frame++;
	if (scrolling) {
		if (scroll_hold > 0) {
			scroll_hold--;
		} else {
			scroll_offset += MAX(1, px(2));
			if (scroll_offset >= WMWidthOfString(font, text, strlen(text)) + px(20)) {
				scroll_offset = 0;
				scroll_hold = SCROLL_HOLD;
			}
		}
	}
	redraw();
	if (status.connecting || scrolling)
		anim_timer = WMAddTimerHandler(scrolling ? SCROLL_MS : ANIMATE_MS, animate, NULL);
}

static void restart_animation(void)
{
	if (anim_timer)
		WMDeleteTimerHandler(anim_timer);
	anim_timer = NULL;
	animate(NULL);
}

void dock_update(const NetStatus *st)
{
	gboolean renamed = strcmp(st->name, status.name) || st->connected != status.connected;

	if (!memcmp(st, &status, sizeof(status)))
		return;
	status = *st;
	if (status.connected)
		message[0] = '\0';
	if (renamed) {
		scroll_offset = 0;
		scroll_hold = SCROLL_HOLD;
	}
	restart_animation();
}

static void clear_message(void *data)
{
	message_timer = NULL;
	message[0] = '\0';
	restart_animation();
}

void dock_message(const char *text)
{
	g_strlcpy(message, text, sizeof(message));
	scroll_offset = 0;
	scroll_hold = SCROLL_HOLD;
	if (message_timer)
		WMDeleteTimerHandler(message_timer);
	message_timer = WMAddTimerHandler(MESSAGE_MS, clear_message, NULL);
	restart_animation();
}

void dock_geometry(int *x, int *y, int *tile_size)
{
	XWindowAttributes attr;
	Window child, win = icon;

	/* without a dock the icon window is never mapped */
	if (!XGetWindowAttributes(dpy, icon, &attr) || attr.map_state != IsViewable)
		win = leader;
	XTranslateCoordinates(dpy, win, DefaultRootWindow(dpy), 0, 0, x, y, &child);
	*tile_size = size;
}

void dock_handle_event(XEvent *event)
{
	if (event->type != ButtonPress)
		return;
	if (event->xbutton.window != icon && event->xbutton.window != leader)
		return;
	if (event->xbutton.button == Button1 || event->xbutton.button == Button3)
		click_cb();
}

/* only the rounded panel is opaque, so the dock tile shows around it */
static void apply_shape(Window win)
{
	Pixmap mask = XCreatePixmap(dpy, win, size, size, 1);
	cairo_surface_t *s;
	cairo_t *cr;

	s = cairo_xlib_surface_create_for_bitmap(dpy, mask, DefaultScreenOfDisplay(dpy), size, size);
	cr = cairo_create(s);
	cairo_set_antialias(cr, CAIRO_ANTIALIAS_NONE);
	cairo_set_operator(cr, CAIRO_OPERATOR_CLEAR);
	cairo_paint(cr);
	cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
	cairo_scale(cr, scale, scale);
	rounded_rectangle(cr, PANEL_X, PANEL_X, PANEL_SIZE, PANEL_SIZE, 6);
	cairo_set_source_rgba(cr, 1, 1, 1, 1);
	cairo_fill(cr);
	cairo_destroy(cr);
	cairo_surface_destroy(s);
	XShapeCombineMask(dpy, win, ShapeBounding, 0, 0, mask, ShapeSet);
	XFreePixmap(dpy, mask);
}

static WMColor *color(int r, int g, int b)
{
	return WMCreateRGBColor(screen, r * 257, g * 257, b * 257, False);
}

void dock_init(WMScreen *scr, int argc, char **argv, int tile_size, void (*clicked)(void))
{
	RContext *ctx = WMScreenRContext(scr);
	XClassHint class_hint = { "wmnm-manager", "DockApp" };
	XSizeHints size_hints;
	XWMHints wm_hints;
	Window root;

	screen = scr;
	dpy = WMScreenDisplay(scr);
	click_cb = clicked;
	size = tile_size;
	scale = size / 64.0;
	root = DefaultRootWindow(dpy);

	leader = XCreateSimpleWindow(dpy, root, 0, 0, size, size, 0, 0, 0);
	icon = XCreateSimpleWindow(dpy, root, 0, 0, size, size, 0, 0, 0);

	size_hints.flags = PSize | PMinSize | PMaxSize;
	size_hints.width = size_hints.min_width = size_hints.max_width = size;
	size_hints.height = size_hints.min_height = size_hints.max_height = size;
	XSetWMNormalHints(dpy, leader, &size_hints);

	wm_hints.flags = StateHint | IconWindowHint | WindowGroupHint;
	wm_hints.initial_state = WithdrawnState;
	wm_hints.icon_window = icon;
	wm_hints.window_group = leader;
	XSetWMHints(dpy, leader, &wm_hints);
	XSetClassHint(dpy, leader, &class_hint);
	XStoreName(dpy, leader, "wmnm-manager");
	/* lets Window Maker relaunch us from the dock */
	XSetCommand(dpy, leader, argv, argc);

	XSelectInput(dpy, leader, ButtonPressMask);
	XSelectInput(dpy, icon, ButtonPressMask);

	/* the user's Window Maker system font, unless it cannot fit the tile */
	font = WMDefaultSystemFont(scr);
	if ((int)WMFontHeight(font) > px(TEXT_MAX_H)) {
		WMReleaseFont(font);
		font = WMSystemFontOfSize(scr, MAX(6, px(16)));
	}
	small_font = WMSystemFontOfSize(scr, MAX(5, px(8)));
	text_h = WMFontHeight(font);
	text_y = px(PANEL_X + PANEL_SIZE - 1) - text_h;

	canvas = XCreatePixmap(dpy, root, size, size, ctx->depth);
	strip = XCreatePixmap(dpy, root, px(TEXT_W), text_h, ctx->depth);
	surface = cairo_xlib_surface_create(dpy, canvas, ctx->visual, size, size);
	text_color = color(230, 236, 242);
	dim_color = color(135, 147, 159);
	alert_color = color(255, 120, 105);

	apply_shape(leader);
	apply_shape(icon);
	redraw();
	XMapWindow(dpy, leader);
}
