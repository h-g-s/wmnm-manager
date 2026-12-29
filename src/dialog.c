#include <string.h>

#include <X11/Xlib.h>
#include <X11/keysym.h>
#include <glib.h>

#include "dialog.h"

struct Dialog {
	WMWindow *window;
	WMLabel *title, *error;
	WMTextField *field;
	WMButton *show, *cancel, *ok;
	WMTextFieldDelegate delegate;
	DialogDone *done;
	void *data;
	Bool finished;
};

static void destroy_later(void *data)
{
	Dialog *d = data;

	WMDestroyWidget(d->window);
	g_free(d);
}

void dialog_close(Dialog *d)
{
	char empty[] = "";

	if (d->finished)
		return;
	d->finished = True;
	WMSetTextFieldText(d->field, empty);
	WMUnmapWidget(d->window);
	/* we may be inside one of this window's own callbacks */
	WMAddTimerHandler(0, destroy_later, d);
}

static void finish(Dialog *d, Bool accept)
{
	char *password = NULL;
	DialogDone *done = d->done;
	void *data = d->data;

	if (d->finished)
		return;
	if (accept) {
		password = WMGetTextFieldText(d->field);
		if (!password || !*password) {
			wfree(password);
			return;
		}
	}
	dialog_close(d);
	done(password, data);
	if (password) {
		explicit_bzero(password, strlen(password));
		wfree(password);
	}
}

static void on_ok(WMWidget *widget, void *data)
{
	finish(data, True);
}

static void on_cancel(WMWidget *widget, void *data)
{
	finish(data, False);
}

static void on_show(WMWidget *widget, void *data)
{
	Dialog *d = data;

	WMSetTextFieldSecure(d->field, !WMGetButtonSelected(d->show));
	/* WINGs only repaints the field on exposure */
	XClearArea(WMScreenDisplay(WMWidgetScreen(d->field)), WMWidgetXID(d->field), 0, 0, 0, 0, True);
}

static void end_editing(WMTextFieldDelegate *self, WMNotification *notification)
{
	if ((long)WMGetNotificationClientData(notification) == WMReturnTextMovement)
		finish(self->data, True);
}

static void key_pressed(XEvent *event, void *data)
{
	if (XLookupKeysym(&event->xkey, 0) == XK_Escape)
		finish(data, False);
}

Dialog *dialog_new(WMScreen *scr, const char *network, int retry, DialogDone *done, void *data)
{
	Dialog *d = g_new0(Dialog, 1);
	WMFont *bold;
	WMColor *red;
	char *text;
	int screen_w, screen_h;
	WMFont *font;
	int text_height, width, height, title_h, field_y, field_h;
	int show_y, show_h, button_y, button_w, button_h;

	/* lay out around the configured system fonts */
	font = WMDefaultSystemFont(scr);
	bold = WMDefaultBoldSystemFont(scr);
	text_height = MAX(WMFontHeight(font), WMFontHeight(bold));
	width = MAX(340, 18 * text_height);
	title_h = 2 * text_height + 4;
	field_y = 10 + title_h + 6;
	field_h = MAX(22, text_height + 6);
	show_y = field_y + field_h + 8;
	show_h = MAX(20, text_height + 2);
	button_y = show_y + show_h + 12;
	button_w = MAX(88, WMWidthOfString(font, "Connect", 7) + 32);
	button_h = MAX(26, text_height + 8);
	height = button_y + button_h + 10;
	WMReleaseFont(font);

	d->done = done;
	d->data = data;

	d->window = WMCreateWindow(scr, "wmnmPassword");
	WMSetWindowTitle(d->window, "Network password");
	WMResizeWidget(d->window, width, height);
	screen_w = WidthOfScreen(DefaultScreenOfDisplay(WMScreenDisplay(scr)));
	screen_h = HeightOfScreen(DefaultScreenOfDisplay(WMScreenDisplay(scr)));
	WMSetWindowInitialPosition(d->window, (screen_w - width) / 2, (screen_h - height) / 3);
	WMSetWindowMinSize(d->window, width, height);
	WMSetWindowMaxSize(d->window, width, height);
	WMSetWindowCloseAction(d->window, on_cancel, d);

	d->title = WMCreateLabel(d->window);
	WMMoveWidget(d->title, 12, 10);
	WMResizeWidget(d->title, width - 24, title_h);
	WMSetLabelWraps(d->title, True);
	WMSetLabelFont(d->title, bold);
	text = g_strdup_printf("Password for “%s”", network);
	WMSetLabelText(d->title, text);
	g_free(text);
	WMReleaseFont(bold);

	d->field = WMCreateTextField(d->window);
	WMMoveWidget(d->field, 12, field_y);
	WMResizeWidget(d->field, width - 24, field_h);
	WMSetTextFieldSecure(d->field, True);
	d->delegate.data = d;
	d->delegate.didEndEditing = end_editing;
	WMSetTextFieldDelegate(d->field, &d->delegate);
	WMCreateEventHandler(WMWidgetView(d->field), KeyPressMask, key_pressed, d);

	d->show = WMCreateSwitchButton(d->window);
	WMMoveWidget(d->show, 12, show_y);
	WMResizeWidget(d->show, width / 2 - 12, show_h);
	WMSetButtonText(d->show, "Show password");
	WMSetButtonAction(d->show, on_show, d);

	d->error = WMCreateLabel(d->window);
	WMMoveWidget(d->error, width / 2, show_y);
	WMResizeWidget(d->error, width / 2 - 12, show_h);
	WMSetLabelTextAlignment(d->error, WARight);
	red = WMCreateRGBColor(scr, 0x9999, 0, 0, False);
	WMSetLabelTextColor(d->error, red);
	WMReleaseColor(red);
	if (retry)
		WMSetLabelText(d->error, "Please try again");

	d->cancel = WMCreateCommandButton(d->window);
	WMMoveWidget(d->cancel, width - 2 * button_w - 20, button_y);
	WMResizeWidget(d->cancel, button_w, button_h);
	WMSetButtonText(d->cancel, "Cancel");
	WMSetButtonAction(d->cancel, on_cancel, d);

	d->ok = WMCreateCommandButton(d->window);
	WMMoveWidget(d->ok, width - button_w - 12, button_y);
	WMResizeWidget(d->ok, button_w, button_h);
	WMSetButtonText(d->ok, "Connect");
	WMSetButtonAction(d->ok, on_ok, d);

	WMRealizeWidget(d->window);
	WMMapSubwidgets(d->window);
	WMMapWidget(d->window);
	WMSetFocusToWidget(d->field);
	return d;
}
