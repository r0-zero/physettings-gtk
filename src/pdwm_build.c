/*
 * pdwm_build — rebuilds libdwm-conf.so in a temporary folder. See pdwm_build.h.
 */
#include "pdwm_build.h"

#include <adwaita.h>
#include <errno.h>
#include <glib/gstdio.h>
#include <string.h>

#include "window.h"

#define SYS_DIR "/etc/xdg/pdwm"

/* builds libdwm-conf.so in $2 from the files in $1, like pdwmc -b does in place. A file the
 * page already put in $2 is used as it is. pdwmc copies dwm.h and dwm-conf.c from
 * /etc/xdg/pdwm on every run, so those come from there first; the user's other files come
 * from $1. */
static const char build_script[] =
	"set -e\n"
	"dir=$1 tmp=$2 sys=" SYS_DIR "\n"
	"for f in dwm.h dwm-conf.c colors.h appearance buttons rules keys; do\n"
	"	[ -f \"$tmp/$f\" ] && continue\n"
	"	case $f in dwm.h|dwm-conf.c) order=\"$sys $dir\" ;; *) order=\"$dir $sys\" ;; esac\n"
	"	found=\n"
	"	for d in $order; do\n"
	"		if [ -f \"$d/$f\" ]; then cp \"$d/$f\" \"$tmp/$f\"; found=1; break; fi\n"
	"	done\n"
	"	[ -n \"$found\" ] || { echo \"$f is in neither $dir nor $sys\" >&2; exit 2; }\n"
	"done\n"
	"cd \"$tmp\"\n"
	"cc -c dwm-conf.c -fPIC -o dwm-conf.o\n"
	"cc -shared dwm-conf.o -o libdwm-conf.so\n";

/* files the build leaves in the temporary folder; those from FIRST_INSTALLED on are
 * installed */
static const char *const tmp_files[] = { "keys", "rules", "colors.h", "appearance", "buttons",
					 "dwm.h", "dwm-conf.c", "dwm-conf.o", "libdwm-conf.so" };
#define FIRST_INSTALLED 5

struct pdwm_build {
	char *tmp;
	pdwm_build_done_fn done;
	gpointer data;
};

void
pdwm_build_free(struct pdwm_build *b)
{
	size_t i;

	if (!b)
		return;
	for (i = 0; i < G_N_ELEMENTS(tmp_files); i++) {
		g_autofree char *p = g_build_filename(b->tmp, tmp_files[i], NULL);

		g_unlink(p);
	}
	g_rmdir(b->tmp);
	g_free(b->tmp);
	g_free(b);
}

static void
on_build_done(GObject *src, GAsyncResult *res, gpointer data)
{
	struct pdwm_build *b = data;
	g_autofree char *out = NULL;
	g_autoptr(GError) err = NULL;
	gboolean ok;

	ok = g_subprocess_communicate_utf8_finish(G_SUBPROCESS(src), res, &out, NULL, &err);
	if (g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
		pdwm_build_free(b);
		return; /* the page is gone */
	}
	if (!ok) {
		b->done(b, FALSE, err->message, b->data);
		return;
	}
	g_strstrip(out);
	b->done(b, g_subprocess_get_successful(G_SUBPROCESS(src)), *out ? out : "(no output)",
		b->data);
}

struct pdwm_build *
pdwm_build_start(const char *dir, const char *name, const char *text, GCancellable *cancel,
		 pdwm_build_done_fn done, gpointer data, GError **err)
{
	g_autofree char *cc = g_find_program_in_path("cc"), *path = NULL;
	g_autoptr(GSubprocess) p = NULL;
	struct pdwm_build *b;

	if (!cc) {
		g_set_error_literal(err, G_IO_ERROR, G_IO_ERROR_NOT_FOUND,
				    "There is no C compiler (cc), which pdwm needs to build its "
				    "settings");
		return NULL;
	}
	b = g_new0(struct pdwm_build, 1);
	b->done = done;
	b->data = data;
	b->tmp = g_dir_make_tmp("physettings-pdwm-XXXXXX", err);
	if (!b->tmp) {
		g_free(b);
		return NULL;
	}
	path = g_build_filename(b->tmp, name, NULL);
	if (!g_file_set_contents(path, text, -1, err)) {
		pdwm_build_free(b);
		return NULL;
	}
	p = g_subprocess_new(G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_MERGE, err,
			     "/bin/sh", "-c", build_script, "sh", dir, b->tmp, NULL);
	if (!p) {
		pdwm_build_free(b);
		return NULL;
	}
	g_subprocess_communicate_utf8_async(p, NULL, cancel, on_build_done, b);
	return b;
}

/* copies src over dst through a temporary file, so pdwm never sees half a library */
static gboolean
install_file(const char *src, const char *dst, GError **err)
{
	g_autofree char *tmp = g_strdup_printf("%s.physettings-tmp", dst);
	g_autoptr(GFile) fs = g_file_new_for_path(src), ft = g_file_new_for_path(tmp);

	if (!g_file_copy(fs, ft, G_FILE_COPY_OVERWRITE, NULL, NULL, NULL, err))
		return FALSE;
	if (g_rename(tmp, dst) != 0) {
		int e = errno;

		g_unlink(tmp);
		g_set_error(err, G_IO_ERROR, g_io_error_from_errno(e), "%s: %s", dst,
			    g_strerror(e));
		return FALSE;
	}
	return TRUE;
}

gboolean
pdwm_build_install(struct pdwm_build *b, const char *dir, GError **err)
{
	size_t i;

	for (i = FIRST_INSTALLED; i < G_N_ELEMENTS(tmp_files); i++) {
		g_autofree char *src = g_build_filename(b->tmp, tmp_files[i], NULL);
		g_autofree char *dst = g_build_filename(dir, tmp_files[i], NULL);

		if (!install_file(src, dst, err))
			return FALSE;
	}
	return TRUE;
}

void
pdwm_show_build_error(GtkWidget *parent, const char *kept, const char *output)
{
	g_autofree char *body = g_strdup_printf("Nothing was saved and pdwm keeps its current "
						"%s. The compiler said:",
						kept);
	AdwDialog *d = adw_alert_dialog_new("pdwm's settings didn't build", body);
	GtkWidget *scroll = gtk_scrolled_window_new(), *label = gtk_label_new(output);

	/* selectable for copying, but not focusable, so it does not open fully selected */
	gtk_label_set_selectable(GTK_LABEL(label), TRUE);
	gtk_widget_set_focusable(label, FALSE);
	gtk_label_set_xalign(GTK_LABEL(label), 0);
	gtk_label_set_yalign(GTK_LABEL(label), 0);
	gtk_widget_add_css_class(label, "monospace");
	gtk_widget_add_css_class(label, "build-output");
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_AUTOMATIC,
				       GTK_POLICY_AUTOMATIC);
	gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), label);
	gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(scroll), 160);
	gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(scroll), 320);
	gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(scroll), TRUE);
	adw_alert_dialog_set_extra_child(ADW_ALERT_DIALOG(d), scroll);
	adw_alert_dialog_add_response(ADW_ALERT_DIALOG(d), "close", "_Close");
	adw_dialog_set_content_width(d, 640);
	adw_dialog_present(d, parent);
}

struct sync {
	GtkWidget *root;
	char *what;
};

static void
on_pdwmc_done(GObject *src, GAsyncResult *res, gpointer data)
{
	struct sync *s = data;

	if (!g_subprocess_wait_check_finish(G_SUBPROCESS(src), res, NULL)) {
		g_autofree char *msg = g_strdup_printf(
			"pdwm has the new %s, but pdwmc couldn't read them. Its own editor shows "
			"the old ones until pdwmc -w works",
			s->what);

		ps_toast(s->root, msg);
	}
	g_object_unref(s->root);
	g_free(s->what);
	g_free(s);
}

void
pdwm_sync_pdwmc(GtkWidget *root, const char *what)
{
	g_autofree char *bin = g_find_program_in_path("pdwmc");
	g_autoptr(GSubprocess) p = NULL;
	struct sync *s;

	if (!bin)
		return;
	p = g_subprocess_new(G_SUBPROCESS_FLAGS_STDOUT_SILENCE | G_SUBPROCESS_FLAGS_STDERR_SILENCE,
			     NULL, bin, "-w", NULL);
	if (!p)
		return;
	s = g_new0(struct sync, 1);
	s->root = g_object_ref(root);
	s->what = g_strdup(what);
	g_subprocess_wait_check_async(p, NULL, on_pdwmc_done, s);
}

/* what pOS-powermenu restart does: pdwm re-runs itself on SIGHUP and loads the library
 * again; windows stay open */
void
pdwm_restart(GtkWidget *root, const char *saved)
{
	g_autofree char *menu = g_find_program_in_path("pOS-powermenu");
	g_autofree char *done = g_strdup_printf("%s, pdwm restarted", saved);
	g_autoptr(GError) err = NULL;
	const char *menu_argv[] = { "pOS-powermenu", "restart", NULL };
	const char *hup_argv[] = { "pkill", "-HUP", "-x", "pdwm", NULL };
	gint status = 0;

	if (menu) {
		if (g_spawn_async(NULL, (char **)menu_argv, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL,
				  NULL, &err)) {
			ps_toast(root, done);
			return;
		}
		g_clear_error(&err);
	}
	if (g_spawn_sync(NULL, (char **)hup_argv, NULL,
			 G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL |
				 G_SPAWN_STDERR_TO_DEV_NULL,
			 NULL, NULL, NULL, NULL, &status, NULL) &&
	    g_spawn_check_wait_status(status, NULL)) {
		ps_toast(root, done);
	} else {
		g_autofree char *msg = g_strdup_printf("%s. pdwm isn't running, it loads them "
						       "when it starts",
						       saved);

		ps_toast(root, msg);
	}
}
