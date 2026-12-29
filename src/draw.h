/* Vector drawing shared by the dock tile and the network list. */
#ifndef WMNM_DRAW_H
#define WMNM_DRAW_H

#include <cairo/cairo.h>

typedef struct {
	double r, g, b;
} Color;

/* Number of lit Wi-Fi arcs (0..3) for a signal strength in percent. */
int draw_level(int strength);
Color draw_signal_color(int strength);

/* Wi-Fi fan with its dot at (x, y) and outer radius r. */
void draw_wifi(cairo_t *cr, double x, double y, double r, int level, Color on, Color off);

void draw_lock(cairo_t *cr, double x, double y, double size, Color color);

#endif
