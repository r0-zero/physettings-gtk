/*
 * page_sddm — the Login screen tab of the Boot page: pick the SDDM theme phyOS shows when it
 * asks who logs in. It replaces pOS-sddm-choose-theme, which overwrote /etc/sddm.conf.
 *
 * The tab lists the themes in SDDM's theme folder (/usr/share/sddm/themes, or the ThemeDir=
 * SDDM is told about), each with the Screenshot= the theme ships or else its background, plus
 * SDDM's own built-in theme. Picking one only marks it. Try it opens the marked theme in a
 * window with sddm-greeter --test-mode, without root and without logging anyone out. Apply
 * asks once more, because the change is system wide and needs root: it sets Current= in
 * [Theme] of /etc/sddm.conf in place (other lines and comments stay, the old file is kept as
 * sddm.conf.bak). /etc/sddm.conf is the last file SDDM reads, so it wins over sddm.conf.d.
 * Root comes from sudo -A with phyOS's password prompt (pOS-askpass), or pkexec when there is
 * no askpass helper, the same way the other tabs do it. SDDM reads the theme each time the
 * login screen opens, so nothing has to restart.
 *
 * The Login screen setup group says whether SDDM is the display manager at all.
 *
 * PHYSETTINGS_SDDM_ROOT, when set, is put in front of every system path the tab reads, so it
 * can be tried against a copy of /etc/sddm.conf and the theme folder.
 */
#include "page_sddm.h"

#include <adwaita.h>
#include <string.h>

#include "sddm.h"
#include "window.h"

#define PREVIEW_W 384
#define PREVIEW_H 216
#define THUMB_W 72
#define THUMB_H 40
#define OUTPUT_MAX 12000
#define ASKPASS_PHYOS "/usr/share/phyos/util-scripts/pOS-askpass"

/* the key of SDDM's built-in theme, the empty Current= */
#define BUILTIN ""

struct page {
	GtkWidget *root;
	GCancellable *cancel;

	char *conf;
	char *conf_dir;
	char *sys_conf_dir;
	char *dm_link;
	char *themes_dir;       /* where the themes are read from, with any test root */
	char *themes_sys;       /* the same folder as SDDM sees it */

	struct sddm_themes themes;
	char *current;          /* Current= in effect; BUILTIN when it is empty or unset */
	char *chosen;           /* the id picked in the list, or NULL for no change */

	GtkWidget *preview_stack;
	GtkWidget *preview[2];
	int preview_front;
	GtkWidget *preview_title;
	GtkWidget *preview_sub;
	GtkWidget *try_btn;

	GtkWidget *themes_group;
	GPtrArray *rows;
	GtkWidget *radio_lead;
	GtkWidget *empty_row;
	GtkWidget *missing_row;

	GtkWidget *dm_row;

	GtkWidget *revealer;
	GtkWidget *bar_title;
	GtkWidget *bar_sub;
	GtkWidget *bar_spinner;
	GtkWidget *revert_btn;
	GtkWidget *apply_btn;

	GFileMonitor *monitor;
	guint reload_id;
	gboolean running;
	gboolean syncing;
};

static void reload(struct page *pg);

/* --- paths and keys ------------------------------------------------------------ */

static char *
sys_path(const char *path)
{
	const char *root = g_getenv("PHYSETTINGS_SDDM_ROOT");

	if (root && *root)
		return g_build_filename(root, path, NULL);
	return g_strdup(path);
}

static const struct sddm_theme *
theme_by_id(struct page *pg, const char *id)
{
	int i = id && *id ? sddm_themes_find(&pg->themes, id) : -1;

	return i < 0 ? NULL : &pg->themes.v[i];
}

static const char *
shown_key(struct page *pg)
{
	return pg->chosen ? pg->chosen : pg->current;
}

static char *
key_label(struct page *pg, const char *key)
{
	const struct sddm_theme *t = theme_by_id(pg, key);

	if (!key || !*key)
		return g_strdup("SDDM default");
	return g_strdup(t ? t->name : key);
}

static gboolean
has_change(struct page *pg)
{
	return pg->chosen && g_strcmp0(pg->chosen, pg->current);
}

/* the greeter that draws theme t (or the built-in one when t is NULL), malloc'd, or NULL */
static char *
find_greeter(const struct sddm_theme *t)
{
	const char *first = t && !t->qt6 ? "sddm-greeter" : "sddm-greeter-qt6";
	const char *second = t && !t->qt6 ? "sddm-greeter-qt6" : "sddm-greeter";
	char *p = g_find_program_in_path(first);

	/* a theme without QtVersion=6 still loads in the Qt 6 greeter when it only uses what
	 * both have, so the other greeter is better than nothing */
	return p ? p : g_find_program_in_path(second);
}

/* --- preview --------------------------------------------------------------------- */

/* loads path into pic at exactly w x h, scaled to cover and cropped in the middle */
static void
set_image(GtkWidget *pic, const char *path, int w, int h)
{
	g_autoptr(GdkPixbuf) scaled = NULL, out = NULL;
	g_autoptr(GdkTexture) tex = NULL;
	int fw = 0, fh = 0, sw, sh;
	double s;

	gtk_picture_set_paintable(GTK_PICTURE(pic), NULL);
	if (!path || !gdk_pixbuf_get_file_info(path, &fw, &fh) || fw < 1 || fh < 1)
		return;
	s = MAX((double)w / fw, (double)h / fh);
	sw = MAX(1, (int)(fw * s + 0.5));
	sh = MAX(1, (int)(fh * s + 0.5));
	scaled = gdk_pixbuf_new_from_file_at_scale(path, sw, sh, FALSE, NULL);
	if (!scaled)
		return;
	sw = gdk_pixbuf_get_width(scaled);
	sh = gdk_pixbuf_get_height(scaled);
	if (sw > w || sh > h)
		out = gdk_pixbuf_new_subpixbuf(scaled, MAX(0, (sw - w) / 2), MAX(0, (sh - h) / 2),
					       MIN(w, sw), MIN(h, sh));
	else
		out = g_object_ref(scaled);
	G_GNUC_BEGIN_IGNORE_DEPRECATIONS
	tex = gdk_texture_new_for_pixbuf(out);
	G_GNUC_END_IGNORE_DEPRECATIONS
	gtk_picture_set_paintable(GTK_PICTURE(pic), GDK_PAINTABLE(tex));
}

static GtkWidget *
preview_new(int w, int h, gboolean big)
{
	GtkWidget *frame = gtk_overlay_new(), *pic = gtk_picture_new(), *text = gtk_label_new(NULL);
	GtkWidget *size = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);

	/* the overlay is measured by its main child only */
	gtk_widget_set_size_request(size, w, h);
	gtk_overlay_set_child(GTK_OVERLAY(frame), size);
	gtk_widget_set_overflow(frame, GTK_OVERFLOW_HIDDEN);
	gtk_widget_set_halign(frame, GTK_ALIGN_CENTER);
	gtk_widget_set_valign(frame, GTK_ALIGN_CENTER);
	gtk_widget_add_css_class(frame, big ? "ply-preview" : "ply-thumb");

	gtk_picture_set_content_fit(GTK_PICTURE(pic), GTK_CONTENT_FIT_COVER);
	gtk_picture_set_can_shrink(GTK_PICTURE(pic), TRUE);
	gtk_widget_set_can_target(pic, FALSE);
	gtk_overlay_add_overlay(GTK_OVERLAY(frame), pic);

	gtk_widget_set_halign(text, GTK_ALIGN_FILL);
	gtk_widget_set_valign(text, GTK_ALIGN_FILL);
	gtk_label_set_justify(GTK_LABEL(text), GTK_JUSTIFY_CENTER);
	gtk_widget_set_can_target(text, FALSE);
	gtk_widget_add_css_class(text, "monospace");
	gtk_widget_add_css_class(text, big ? "ply-text" : "ply-text-small");
	gtk_overlay_add_overlay(GTK_OVERLAY(frame), text);

	g_object_set_data(G_OBJECT(frame), "ps-pic", pic);
	g_object_set_data(G_OBJECT(frame), "ps-text", text);
	return frame;
}

static void
preview_show(GtkWidget *frame, const char *key, const struct sddm_theme *t, gboolean big)
{
	GtkWidget *pic = g_object_get_data(G_OBJECT(frame), "ps-pic");
	GtkWidget *text = g_object_get_data(G_OBJECT(frame), "ps-text");
	const char *img = NULL, *lines = NULL;

	if (t) {
		img = t->preview ? t->preview : t->background;
		if (!img)
			lines = big ? "No preview in this theme" : "";
	} else if (!key || !*key) {
		/* a sketch of SDDM's plain built-in login box */
		lines = big ? "phyOS\n\n[ user          ]\n[ ••••••••      ]\n\nLog in"
			    : "user\n••••";
	} else if (big) {
		lines = "Not installed";
	}
	set_image(pic, img, big ? PREVIEW_W : THUMB_W, big ? PREVIEW_H : THUMB_H);
	gtk_label_set_text(GTK_LABEL(text), lines ? lines : "");
	gtk_widget_set_visible(text, lines != NULL);
}

static void
show_big_preview(struct page *pg)
{
	const char *key = shown_key(pg);
	const struct sddm_theme *t = theme_by_id(pg, key);
	GtkWidget *back = pg->preview[!pg->preview_front];
	g_autofree char *title = key_label(pg, key), *sub = NULL, *greeter = NULL;
	const char *what;

	preview_show(back, key, t, TRUE);
	pg->preview_front = !pg->preview_front;
	gtk_stack_set_visible_child(GTK_STACK(pg->preview_stack), back);

	gtk_label_set_text(GTK_LABEL(pg->preview_title), title);
	if (*key && !t) {
		sub = g_strdup_printf("%s is set but not installed, so SDDM shows its own theme",
				      key);
	} else {
		what = !t ? "SDDM's own plain theme"
		      : t->description ? t->description
		      : t->preview ? t->dir
		      : t->background ? "The theme's background; it ships no screenshot"
				      : t->dir;
		if (has_change(pg))
			sub = g_strdup_printf("Picked, not applied yet. %s", what);
		else
			sub = g_strdup_printf("In use. %s", what);
	}
	gtk_label_set_text(GTK_LABEL(pg->preview_sub), sub);

	greeter = (*key && !t) ? NULL : find_greeter(t);
	gtk_widget_set_sensitive(pg->try_btn, greeter != NULL);
	gtk_widget_set_tooltip_text(pg->try_btn,
				    greeter ? "Open this theme in a window to see it and type in it"
					    : "sddm-greeter isn't installed");
}

/* --- try -------------------------------------------------------------------------- */

static void
try_done(GObject *source, GAsyncResult *res, gpointer data)
{
	GSubprocess *proc = G_SUBPROCESS(source);
	GWeakRef *weak = data;
	g_autoptr(GtkWidget) root = g_weak_ref_get(weak);
	g_autoptr(GError) err = NULL;

	/* the greeter runs until its window is closed; only one that stopped with an error
	 * is worth a word, and only while the settings window is still open */
	if (g_subprocess_wait_finish(proc, res, &err) && g_subprocess_get_if_exited(proc) &&
	    g_subprocess_get_exit_status(proc) != 0 && root)
		ps_toast(root, "The greeter stopped with an error; the theme may need a Qt "
			       "module that isn't installed");
	g_weak_ref_clear(weak);
	g_free(weak);
	g_object_unref(proc);
}

static void
on_try(GtkButton *btn, gpointer data)
{
	struct page *pg = data;
	const char *key = shown_key(pg);
	const struct sddm_theme *t = theme_by_id(pg, key);
	g_autofree char *greeter = find_greeter(t), *dir = NULL;
	g_autoptr(GPtrArray) argv = g_ptr_array_new();
	g_autoptr(GError) err = NULL;
	GSubprocess *proc;
	GWeakRef *weak;

	if (!greeter || (*key && !t))
		return;
	g_ptr_array_add(argv, greeter);
	g_ptr_array_add(argv, "--test-mode");
	if (t) {
		dir = g_build_filename(pg->themes_dir, t->id, NULL);
		g_ptr_array_add(argv, "--theme");
		g_ptr_array_add(argv, dir);
	}
	g_ptr_array_add(argv, NULL);
	proc = g_subprocess_newv((const char *const *)argv->pdata, G_SUBPROCESS_FLAGS_NONE, &err);
	if (!proc) {
		g_autofree char *msg = g_strdup_printf("Couldn't start %s: %s", greeter,
						       err->message);

		ps_toast(pg->root, msg);
		return;
	}
	/* the window may close before the greeter does */
	weak = g_new0(GWeakRef, 1);
	g_weak_ref_init(weak, pg->root);
	g_subprocess_wait_async(proc, NULL, try_done, weak);
	ps_toast(pg->root, "Opening the theme in a window; close it when you are done");
}

/* --- apply bar ---------------------------------------------------------------------- */

static void
update_bar(struct page *pg)
{
	g_autofree char *title = NULL, *label = NULL;

	if (pg->running) {
		gtk_label_set_text(GTK_LABEL(pg->bar_title), "Setting the login screen…");
		gtk_label_set_text(GTK_LABEL(pg->bar_sub), "Writing /etc/sddm.conf");
	} else {
		label = has_change(pg) ? key_label(pg, pg->chosen) : g_strdup("");
		title = g_strdup_printf("Login screen changes to %s", label);
		gtk_label_set_text(GTK_LABEL(pg->bar_title), title);
		gtk_label_set_text(GTK_LABEL(pg->bar_sub),
				   "Applying needs your password and changes /etc/sddm.conf");
	}
	gtk_widget_set_visible(pg->bar_spinner, pg->running);
	gtk_spinner_set_spinning(GTK_SPINNER(pg->bar_spinner), pg->running);
	gtk_widget_set_sensitive(pg->revert_btn, !pg->running);
	gtk_widget_set_sensitive(pg->apply_btn, !pg->running);
	gtk_widget_set_sensitive(pg->themes_group, !pg->running);
	gtk_revealer_set_reveal_child(GTK_REVEALER(pg->revealer), pg->running || has_change(pg));
}

/* --- root command -------------------------------------------------------------------- */

struct run {
	struct page *pg;
	char *key;
};

static void
show_output(struct page *pg, const char *heading, const char *body, const char *output)
{
	AdwDialog *d = adw_alert_dialog_new(heading, body);
	GtkWidget *scroll = gtk_scrolled_window_new(), *label;
	size_t len = output ? strlen(output) : 0;
	const char *tail = output ? output : "";

	if (len > OUTPUT_MAX) {
		tail = output + len - OUTPUT_MAX;
		while (*tail && *tail != '\n')
			tail++;
	}
	label = gtk_label_new(*tail ? tail : "(no output)");
	gtk_label_set_selectable(GTK_LABEL(label), TRUE);
	gtk_widget_set_focusable(label, FALSE);
	gtk_label_set_xalign(GTK_LABEL(label), 0);
	gtk_label_set_wrap(GTK_LABEL(label), TRUE);
	gtk_label_set_wrap_mode(GTK_LABEL(label), PANGO_WRAP_WORD_CHAR);
	gtk_widget_add_css_class(label, "monospace");
	gtk_widget_add_css_class(label, "build-output");
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER,
				       GTK_POLICY_AUTOMATIC);
	gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), label);
	gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(scroll), 240);
	gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(scroll), TRUE);
	adw_alert_dialog_set_extra_child(ADW_ALERT_DIALOG(d), scroll);
	adw_alert_dialog_add_response(ADW_ALERT_DIALOG(d), "close", "_Close");
	adw_dialog_present(d, pg->root);
}

static void
run_done(GObject *source, GAsyncResult *res, gpointer data)
{
	struct run *r = data;
	struct page *pg = r->pg;
	GSubprocess *proc = G_SUBPROCESS(source);
	g_autofree char *out = NULL;
	g_autoptr(GError) err = NULL;
	gboolean ok;

	if (!g_subprocess_communicate_utf8_finish(proc, res, &out, NULL, &err) &&
	    g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
		g_free(r->key);
		g_free(r);
		g_object_unref(proc);
		return;
	}
	ok = !err && g_subprocess_get_if_exited(proc) && g_subprocess_get_exit_status(proc) == 0;
	pg->running = FALSE;
	if (ok) {
		g_autofree char *label = key_label(pg, r->key);
		g_autofree char *msg = g_strdup_printf("Login screen set to %s. It shows the "
						       "next time SDDM asks who logs in.", label);

		g_clear_pointer(&pg->chosen, g_free);
		reload(pg);
		ps_toast(pg->root, msg);
	} else {
		reload(pg);
		show_output(pg, "The login screen wasn't changed",
			    "/etc/sddm.conf stays as it was. The command said:",
			    out ? out : (err ? err->message : NULL));
	}
	update_bar(pg);
	g_free(r->key);
	g_free(r);
	g_object_unref(proc);
}

static char *
find_askpass(void)
{
	const char *env = g_getenv("SUDO_ASKPASS");

	if (env && *env && g_file_test(env, G_FILE_TEST_IS_EXECUTABLE))
		return g_strdup(env);
	if (g_file_test(ASKPASS_PHYOS, G_FILE_TEST_IS_EXECUTABLE))
		return g_strdup(ASKPASS_PHYOS);
	return NULL;
}

/* runs the apply script as root with id as $1: sudo -A with the askpass helper, or pkexec */
static void
run_root(struct page *pg, const char *id)
{
	g_autofree char *askpass = find_askpass(), *sudo = g_find_program_in_path("sudo");
	g_autofree char *pkexec = g_find_program_in_path("pkexec");
	g_autoptr(GSubprocessLauncher) l = NULL;
	g_autoptr(GPtrArray) argv = g_ptr_array_new();
	g_autoptr(GError) err = NULL;
	GSubprocess *proc;
	struct run *r;

	if (askpass && sudo) {
		g_ptr_array_add(argv, sudo);
		g_ptr_array_add(argv, "-A");
		g_ptr_array_add(argv, "--");
	} else if (pkexec) {
		g_ptr_array_add(argv, pkexec);
	} else {
		ps_toast(pg->root, "No password prompt for sudo and no pkexec, so this needs a "
				   "terminal");
		return;
	}
	g_ptr_array_add(argv, "/bin/sh");
	g_ptr_array_add(argv, "-c");
	g_ptr_array_add(argv, (char *)sddm_apply_script());
	g_ptr_array_add(argv, "physettings-sddm");
	g_ptr_array_add(argv, (char *)id);
	g_ptr_array_add(argv, NULL);

	l = g_subprocess_launcher_new(G_SUBPROCESS_FLAGS_STDOUT_PIPE |
				      G_SUBPROCESS_FLAGS_STDERR_MERGE);
	if (askpass && sudo)
		g_subprocess_launcher_setenv(l, "SUDO_ASKPASS", askpass, TRUE);
	proc = g_subprocess_launcher_spawnv(l, (const char *const *)argv->pdata, &err);
	if (!proc) {
		g_autofree char *msg = g_strdup_printf("Couldn't start %s: %s",
						       (char *)argv->pdata[0], err->message);

		ps_toast(pg->root, msg);
		return;
	}
	r = g_new0(struct run, 1);
	r->pg = pg;
	r->key = g_strdup(id);
	pg->running = TRUE;
	update_bar(pg);
	g_subprocess_communicate_utf8_async(proc, NULL, pg->cancel, run_done, r);
}

static void
on_apply_response(AdwAlertDialog *d, const char *response, gpointer data)
{
	struct page *pg = data;

	if (g_strcmp0(response, "apply") || !has_change(pg) || pg->running)
		return;
	/* the id came from the theme folder; check it again before root sees it */
	if (!sddm_id_ok(pg->chosen) || (*pg->chosen && !theme_by_id(pg, pg->chosen))) {
		ps_toast(pg->root, "That theme is gone from the themes folder");
		return;
	}
	run_root(pg, pg->chosen);
}

static void
on_apply(GtkButton *btn, gpointer data)
{
	struct page *pg = data;
	g_autofree char *label = NULL, *heading = NULL;
	AdwDialog *d;

	if (!has_change(pg) || pg->running)
		return;
	label = key_label(pg, pg->chosen);
	heading = g_strdup_printf("Use %s for the login screen?", label);
	d = adw_alert_dialog_new(heading,
				 "This sets Current= in the [Theme] section of /etc/sddm.conf. "
				 "The rest of the file stays, and the old one is kept as "
				 "sddm.conf.bak. sudo asks for your password first.");
	adw_alert_dialog_add_responses(ADW_ALERT_DIALOG(d), "cancel", "_Cancel", "apply",
				       "_Apply", NULL);
	adw_alert_dialog_set_response_appearance(ADW_ALERT_DIALOG(d), "apply",
						 ADW_RESPONSE_SUGGESTED);
	adw_alert_dialog_set_default_response(ADW_ALERT_DIALOG(d), "cancel");
	adw_alert_dialog_set_close_response(ADW_ALERT_DIALOG(d), "cancel");
	g_signal_connect(d, "response", G_CALLBACK(on_apply_response), pg);
	adw_dialog_present(d, pg->root);
}

static void
on_revert(GtkButton *btn, gpointer data)
{
	struct page *pg = data;

	g_clear_pointer(&pg->chosen, g_free);
	reload(pg);
}

/* --- theme list ------------------------------------------------------------------------ */

static void
on_theme_toggled(GtkCheckButton *check, gpointer data)
{
	struct page *pg = data;
	const char *key = g_object_get_data(G_OBJECT(check), "ps-key");

	if (pg->syncing || !gtk_check_button_get_active(check))
		return;
	g_free(pg->chosen);
	pg->chosen = g_strcmp0(key, pg->current) ? g_strdup(key) : NULL;
	show_big_preview(pg);
	update_bar(pg);
}

static GtkWidget *
theme_row_new(struct page *pg, const char *key, const struct sddm_theme *t)
{
	GtkWidget *row = adw_action_row_new(), *check = gtk_check_button_new(), *thumb;
	g_autofree char *title = key_label(pg, key);

	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), title);
	adw_preferences_row_set_use_markup(ADW_PREFERENCES_ROW(row), FALSE);
	adw_action_row_set_subtitle(ADW_ACTION_ROW(row),
				    t ? (t->description ? t->description : t->dir)
				      : "SDDM's plain built-in theme");
	adw_action_row_set_subtitle_lines(ADW_ACTION_ROW(row), 2);

	gtk_widget_set_valign(check, GTK_ALIGN_CENTER);
	if (pg->radio_lead)
		gtk_check_button_set_group(GTK_CHECK_BUTTON(check),
					   GTK_CHECK_BUTTON(pg->radio_lead));
	else
		pg->radio_lead = check;
	g_object_set_data_full(G_OBJECT(check), "ps-key", g_strdup(key), g_free);
	g_signal_connect(check, "toggled", G_CALLBACK(on_theme_toggled), pg);
	adw_action_row_add_prefix(ADW_ACTION_ROW(row), check);
	adw_action_row_set_activatable_widget(ADW_ACTION_ROW(row), check);

	thumb = preview_new(THUMB_W, THUMB_H, FALSE);
	preview_show(thumb, key, t, FALSE);
	adw_action_row_add_suffix(ADW_ACTION_ROW(row), thumb);

	if (!g_strcmp0(key, pg->current)) {
		GtkWidget *badge = gtk_label_new("In use");

		gtk_widget_add_css_class(badge, "ply-badge");
		gtk_widget_set_valign(badge, GTK_ALIGN_CENTER);
		adw_action_row_add_suffix(ADW_ACTION_ROW(row), badge);
	}
	if (!g_strcmp0(key, shown_key(pg)))
		gtk_check_button_set_active(GTK_CHECK_BUTTON(check), TRUE);
	return row;
}

static void
add_row(struct page *pg, GtkWidget *row)
{
	adw_preferences_group_add(ADW_PREFERENCES_GROUP(pg->themes_group), row);
	g_ptr_array_add(pg->rows, row);
}

static void
fill_themes(struct page *pg)
{
	gboolean missing = *pg->current && !theme_by_id(pg, pg->current);
	size_t i;

	for (i = 0; i < pg->rows->len; i++)
		adw_preferences_group_remove(ADW_PREFERENCES_GROUP(pg->themes_group),
					     g_ptr_array_index(pg->rows, i));
	g_ptr_array_set_size(pg->rows, 0);
	pg->radio_lead = NULL;

	pg->syncing = TRUE;
	for (i = 0; i < pg->themes.n; i++)
		add_row(pg, theme_row_new(pg, pg->themes.v[i].id, &pg->themes.v[i]));
	add_row(pg, theme_row_new(pg, BUILTIN, NULL));
	pg->syncing = FALSE;
	gtk_widget_set_visible(pg->empty_row, pg->themes.n == 0);
	gtk_widget_set_visible(pg->missing_row, missing);
	if (missing) {
		g_autofree char *t = g_strdup_printf("%s is set but not installed", pg->current);

		adw_preferences_row_set_title(ADW_PREFERENCES_ROW(pg->missing_row), t);
	}
}

/* --- setup ------------------------------------------------------------------------------ */

static void
set_status(GtkWidget *row, gboolean good, const char *title, const char *sub)
{
	GtkWidget *icon = g_object_get_data(G_OBJECT(row), "ps-icon");

	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), title);
	adw_action_row_set_subtitle(ADW_ACTION_ROW(row), sub ? sub : "");
	gtk_image_set_from_icon_name(GTK_IMAGE(icon), good ? "emblem-ok-symbolic"
							   : "dialog-warning-symbolic");
	gtk_widget_remove_css_class(icon, good ? "ply-warn" : "ply-good");
	gtk_widget_add_css_class(icon, good ? "ply-good" : "ply-warn");
}

static void
fill_setup(struct page *pg)
{
	g_autofree char *other = NULL, *sub = NULL;
	int dm = sddm_is_display_manager(pg->dm_link, &other);

	if (dm == 1) {
		set_status(pg->dm_row, TRUE, "SDDM is the display manager",
			   "The theme shows when phyOS starts and after you log out");
	} else if (dm == 0) {
		sub = g_strdup_printf("%s is enabled, so this theme won't show until "
				      "sddm.service is enabled in its place", other);
		set_status(pg->dm_row, FALSE, "Another display manager is in use", sub);
	} else {
		set_status(pg->dm_row, FALSE, "No display manager is enabled",
			   "phyOS starts X without a login screen, so the theme only shows "
			   "once sddm.service is enabled");
	}
}

/* --- loading ------------------------------------------------------------------------------ */

static void
reload(struct page *pg)
{
	g_autofree char *tdir = NULL;

	sddm_themes_free(&pg->themes);
	g_free(pg->themes_dir);
	g_free(pg->themes_sys);
	tdir = sddm_config_get(pg->sys_conf_dir, pg->conf_dir, pg->conf, "Theme", "ThemeDir",
			       NULL);
	pg->themes_sys = g_strdup(tdir && *tdir == '/' ? tdir : SDDM_THEMES);
	pg->themes_dir = sys_path(pg->themes_sys);
	sddm_themes_add(&pg->themes, pg->themes_dir, pg->themes_sys);

	g_free(pg->current);
	pg->current = sddm_config_get(pg->sys_conf_dir, pg->conf_dir, pg->conf, "Theme",
				      "Current", NULL);
	if (!pg->current)
		pg->current = g_strdup(BUILTIN);
	if (pg->chosen && ((*pg->chosen && !theme_by_id(pg, pg->chosen)) ||
			   !g_strcmp0(pg->chosen, pg->current)))
		g_clear_pointer(&pg->chosen, g_free);
	fill_themes(pg);
	fill_setup(pg);
	show_big_preview(pg);
	update_bar(pg);
}

static gboolean
reload_cb(gpointer data)
{
	struct page *pg = data;

	pg->reload_id = 0;
	if (!pg->running)
		reload(pg);
	return G_SOURCE_REMOVE;
}

static void
on_monitor(GFileMonitor *m, GFile *file, GFile *other, GFileMonitorEvent ev, gpointer data)
{
	struct page *pg = data;

	/* the root script replaces the file through a temporary one; wait for the last step */
	g_clear_handle_id(&pg->reload_id, g_source_remove);
	pg->reload_id = g_timeout_add(400, reload_cb, pg);
}

/* --- building ---------------------------------------------------------------------------- */

static GtkWidget *
status_row_new(void)
{
	GtkWidget *row = adw_action_row_new(), *icon = gtk_image_new();

	adw_action_row_add_prefix(ADW_ACTION_ROW(row), icon);
	adw_action_row_set_subtitle_lines(ADW_ACTION_ROW(row), 3);
	g_object_set_data(G_OBJECT(row), "ps-icon", icon);
	return row;
}

static GtkWidget *
apply_bar_new(struct page *pg)
{
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12), *text;

	gtk_widget_add_css_class(box, "apply-bar");
	pg->bar_spinner = gtk_spinner_new();
	gtk_widget_set_valign(pg->bar_spinner, GTK_ALIGN_CENTER);
	text = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
	gtk_widget_set_hexpand(text, TRUE);
	gtk_widget_set_valign(text, GTK_ALIGN_CENTER);
	pg->bar_title = gtk_label_new(NULL);
	gtk_widget_add_css_class(pg->bar_title, "title");
	gtk_label_set_xalign(GTK_LABEL(pg->bar_title), 0);
	pg->bar_sub = gtk_label_new(NULL);
	gtk_widget_add_css_class(pg->bar_sub, "dim-label-small");
	gtk_label_set_xalign(GTK_LABEL(pg->bar_sub), 0);
	gtk_label_set_wrap(GTK_LABEL(pg->bar_sub), TRUE);
	gtk_box_append(GTK_BOX(text), pg->bar_title);
	gtk_box_append(GTK_BOX(text), pg->bar_sub);

	pg->revert_btn = gtk_button_new_with_mnemonic("_Revert");
	gtk_widget_set_valign(pg->revert_btn, GTK_ALIGN_CENTER);
	g_signal_connect(pg->revert_btn, "clicked", G_CALLBACK(on_revert), pg);
	pg->apply_btn = gtk_button_new_with_mnemonic("_Apply…");
	gtk_widget_add_css_class(pg->apply_btn, "suggested-action");
	gtk_widget_add_css_class(pg->apply_btn, "pill");
	gtk_widget_set_valign(pg->apply_btn, GTK_ALIGN_CENTER);
	g_signal_connect(pg->apply_btn, "clicked", G_CALLBACK(on_apply), pg);

	gtk_box_append(GTK_BOX(box), pg->bar_spinner);
	gtk_box_append(GTK_BOX(box), text);
	gtk_box_append(GTK_BOX(box), pg->revert_btn);
	gtk_box_append(GTK_BOX(box), pg->apply_btn);

	pg->revealer = gtk_revealer_new();
	gtk_revealer_set_transition_type(GTK_REVEALER(pg->revealer),
					 GTK_REVEALER_TRANSITION_TYPE_SLIDE_UP);
	gtk_revealer_set_transition_duration(GTK_REVEALER(pg->revealer), 240);
	gtk_revealer_set_child(GTK_REVEALER(pg->revealer), box);
	return pg->revealer;
}

static GtkWidget *
hero_new(struct page *pg)
{
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);

	pg->preview_stack = gtk_stack_new();
	gtk_stack_set_transition_type(GTK_STACK(pg->preview_stack),
				      GTK_STACK_TRANSITION_TYPE_CROSSFADE);
	gtk_stack_set_transition_duration(GTK_STACK(pg->preview_stack), 260);
	gtk_widget_set_halign(pg->preview_stack, GTK_ALIGN_CENTER);
	pg->preview[0] = preview_new(PREVIEW_W, PREVIEW_H, TRUE);
	pg->preview[1] = preview_new(PREVIEW_W, PREVIEW_H, TRUE);
	gtk_stack_add_child(GTK_STACK(pg->preview_stack), pg->preview[0]);
	gtk_stack_add_child(GTK_STACK(pg->preview_stack), pg->preview[1]);

	pg->preview_title = gtk_label_new(NULL);
	gtk_widget_add_css_class(pg->preview_title, "title-3");
	pg->preview_sub = gtk_label_new(NULL);
	gtk_widget_add_css_class(pg->preview_sub, "dim-label-small");
	gtk_label_set_wrap(GTK_LABEL(pg->preview_sub), TRUE);
	gtk_label_set_wrap_mode(GTK_LABEL(pg->preview_sub), PANGO_WRAP_WORD_CHAR);
	gtk_label_set_justify(GTK_LABEL(pg->preview_sub), GTK_JUSTIFY_CENTER);

	pg->try_btn = gtk_button_new_with_mnemonic("_Try it");
	gtk_widget_add_css_class(pg->try_btn, "pill");
	gtk_widget_set_halign(pg->try_btn, GTK_ALIGN_CENTER);
	g_signal_connect(pg->try_btn, "clicked", G_CALLBACK(on_try), pg);

	gtk_widget_add_css_class(box, "ply-hero");
	gtk_box_append(GTK_BOX(box), pg->preview_stack);
	gtk_box_append(GTK_BOX(box), pg->preview_title);
	gtk_box_append(GTK_BOX(box), pg->preview_sub);
	gtk_box_append(GTK_BOX(box), pg->try_btn);
	return box;
}

static void
page_free(gpointer data)
{
	struct page *pg = data;

	g_cancellable_cancel(pg->cancel);
	g_clear_object(&pg->cancel);
	g_clear_handle_id(&pg->reload_id, g_source_remove);
	if (pg->monitor)
		g_signal_handlers_disconnect_by_data(pg->monitor, pg);
	g_clear_object(&pg->monitor);
	sddm_themes_free(&pg->themes);
	g_ptr_array_unref(pg->rows);
	g_free(pg->conf);
	g_free(pg->conf_dir);
	g_free(pg->sys_conf_dir);
	g_free(pg->dm_link);
	g_free(pg->themes_dir);
	g_free(pg->themes_sys);
	g_free(pg->current);
	g_free(pg->chosen);
	g_free(pg);
}

GtkWidget *
page_sddm_new(void)
{
	struct page *pg = g_new0(struct page, 1);
	GtkWidget *prefs, *hero, *setup, *row;
	g_autoptr(GFile) conf_file = NULL;

	pg->cancel = g_cancellable_new();
	pg->rows = g_ptr_array_new();
	pg->conf = sys_path(SDDM_CONF);
	pg->conf_dir = sys_path(SDDM_CONF_DIR);
	pg->sys_conf_dir = sys_path(SDDM_SYS_CONF_DIR);
	pg->dm_link = sys_path(SDDM_DM_LINK);

	pg->root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	g_object_set_data_full(G_OBJECT(pg->root), "ps-page", pg, page_free);

	prefs = adw_preferences_page_new();
	gtk_widget_set_vexpand(prefs, TRUE);

	hero = adw_preferences_group_new();
	adw_preferences_group_add(ADW_PREFERENCES_GROUP(hero), hero_new(pg));

	pg->themes_group = adw_preferences_group_new();
	adw_preferences_group_set_title(ADW_PREFERENCES_GROUP(pg->themes_group), "Theme");
	adw_preferences_group_set_description(ADW_PREFERENCES_GROUP(pg->themes_group),
					      "The SDDM screen where you pick the user and type "
					      "the password, after the boot splash.");
	pg->empty_row = row = adw_action_row_new();
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), "No SDDM themes installed");
	adw_action_row_set_subtitle(ADW_ACTION_ROW(row),
				    "Install phyOS-sddm-simplicity-theme or phyOS-sddm-ittu-theme "
				    "to get one");
	adw_preferences_group_add(ADW_PREFERENCES_GROUP(pg->themes_group), row);
	pg->missing_row = row = adw_action_row_new();
	adw_action_row_set_subtitle(ADW_ACTION_ROW(row),
				    "SDDM's settings name a theme that isn't installed, so it "
				    "shows its own. Pick one below.");
	adw_action_row_add_prefix(ADW_ACTION_ROW(row),
				  gtk_image_new_from_icon_name("dialog-warning-symbolic"));
	adw_preferences_group_add(ADW_PREFERENCES_GROUP(pg->themes_group), row);

	setup = adw_preferences_group_new();
	adw_preferences_group_set_title(ADW_PREFERENCES_GROUP(setup), "Login screen setup");
	pg->dm_row = status_row_new();
	adw_preferences_group_add(ADW_PREFERENCES_GROUP(setup), pg->dm_row);

	adw_preferences_page_add(ADW_PREFERENCES_PAGE(prefs), ADW_PREFERENCES_GROUP(hero));
	adw_preferences_page_add(ADW_PREFERENCES_PAGE(prefs),
				 ADW_PREFERENCES_GROUP(pg->themes_group));
	adw_preferences_page_add(ADW_PREFERENCES_PAGE(prefs), ADW_PREFERENCES_GROUP(setup));

	gtk_box_append(GTK_BOX(pg->root), prefs);
	gtk_box_append(GTK_BOX(pg->root), apply_bar_new(pg));

	reload(pg);

	conf_file = g_file_new_for_path(pg->conf);
	pg->monitor = g_file_monitor_file(conf_file, G_FILE_MONITOR_WATCH_MOVES, NULL, NULL);
	if (pg->monitor)
		g_signal_connect(pg->monitor, "changed", G_CALLBACK(on_monitor), pg);
	return pg->root;
}
