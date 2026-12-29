#include <math.h>

#include "draw.h"

int draw_level(int strength)
{
	if (strength > 55)
		return 3;
	if (strength > 30)
		return 2;
	return strength > 5 ? 1 : 0;
}

Color draw_signal_color(int strength)
{
	if (strength > 55)
		return (Color){ 0.37, 0.88, 0.55 };
	if (strength > 30)
		return (Color){ 0.95, 0.80, 0.30 };
	return (Color){ 0.95, 0.52, 0.28 };
}

void draw_wifi(cairo_t *cr, double x, double y, double r, int level, Color on, Color off)
{
	int i;

	cairo_save(cr);
	cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
	cairo_set_line_width(cr, r * 0.17);
	for (i = 1; i <= 3; i++) {
		Color c = i <= level ? on : off;

		cairo_set_source_rgb(cr, c.r, c.g, c.b);
		cairo_new_sub_path(cr);
		cairo_arc(cr, x, y, r * (0.08 + 0.307 * i), -3 * M_PI / 4, -M_PI / 4);
		cairo_stroke(cr);
	}
	cairo_set_source_rgb(cr, on.r, on.g, on.b);
	cairo_arc(cr, x, y, r * 0.14, 0, 2 * M_PI);
	cairo_fill(cr);
	cairo_restore(cr);
}

void draw_lock(cairo_t *cr, double x, double y, double size, Color color)
{
	cairo_save(cr);
	cairo_set_source_rgb(cr, color.r, color.g, color.b);
	cairo_set_line_width(cr, size * 0.13);
	cairo_new_sub_path(cr);
	cairo_arc(cr, x + size / 2, y + size * 0.38, size * 0.23, M_PI, 2 * M_PI);
	cairo_line_to(cr, x + size * 0.73, y + size * 0.55);
	cairo_move_to(cr, x + size * 0.27, y + size * 0.55);
	cairo_line_to(cr, x + size * 0.27, y + size * 0.38);
	cairo_stroke(cr);
	cairo_rectangle(cr, x + size * 0.14, y + size * 0.48, size * 0.72, size * 0.48);
	cairo_fill(cr);
	cairo_restore(cr);
}
