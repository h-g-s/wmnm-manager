/* Password dialog. */
#ifndef WMNM_DIALOG_H
#define WMNM_DIALOG_H

#include <WINGs/WINGs.h>

typedef struct Dialog Dialog;

/* password is NULL if the user cancelled; the dialog is gone on return. */
typedef void DialogDone(const char *password, void *data);

Dialog *dialog_new(WMScreen *screen, const char *network, int retry, DialogDone *done, void *data);

/* Closes the dialog without calling done(). */
void dialog_close(Dialog *dialog);

#endif
