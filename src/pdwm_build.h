/*
 * pdwm_build — rebuilds pdwm's libdwm-conf.so the way pdwmc -b does, for the pages that edit
 * one of the files it is built from (keys, rules).
 *
 * The edited file is written into a temporary folder and built there with the user's other
 * files (from ~/.config/phyos/pdwm, else /etc/xdg/pdwm). Only when the compiler is happy does
 * the page save its file and call pdwm_build_install(), so a file pdwm can't build from is
 * never put in place.
 */
#ifndef PDWM_BUILD_H
#define PDWM_BUILD_H

#include <gtk/gtk.h>

struct pdwm_build;

/*
 * called when the build ends: ok is TRUE when it built, output is what the compiler said
 * (or why it could not run). Not called when cancel was cancelled; the build is freed then.
 * The callee frees b with pdwm_build_free().
 */
typedef void (*pdwm_build_done_fn)(struct pdwm_build *b, gboolean ok, const char *output,
				   gpointer data);

/*
 * starts building with name (say "rules") set to text and every other file taken from dir.
 * NULL with err set when it could not start (no cc, no temporary folder).
 */
struct pdwm_build *pdwm_build_start(const char *dir, const char *name, const char *text,
				    GCancellable *cancel, pdwm_build_done_fn done, gpointer data,
				    GError **err);

/* puts the built libdwm-conf.so, with the dwm.h, dwm-conf.c and dwm-conf.o it was built from,
 * into dir, each atomically, as pdwmc -b leaves them */
gboolean pdwm_build_install(struct pdwm_build *b, const char *dir, GError **err);

void pdwm_build_free(struct pdwm_build *b);

/* the dialog with the compiler's output; kept says what pdwm keeps ("shortcuts") */
void pdwm_show_build_error(GtkWidget *parent, const char *kept, const char *output);

/*
 * pdwmc -w, so pdwmc's own copy in ~/.cache/phyos/pdwm follows the files and a later
 * pdwmc -b does not bring the old ones back. what names them for the toast if it fails.
 */
void pdwm_sync_pdwmc(GtkWidget *root, const char *what);

/* restarts pdwm as pOS-powermenu restart does (windows stay) and toasts "SAVED, pdwm
 * restarted"; saved is "Shortcuts saved" or the like */
void pdwm_restart(GtkWidget *root, const char *saved);

#endif
