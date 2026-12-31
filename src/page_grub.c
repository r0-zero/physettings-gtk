/*
 * page_grub — the Boot menu tab of the Boot page: pick the GRUB theme of the menu phyOS shows
 * before it boots.
 *
 * The tab lists the themes in /boot/grub/themes (where phyOS's theme packages put them) and
 * /usr/share/grub/themes, each with the preview.png the theme ships or else its background,
 * plus GRUB's plain text menu. Picking one only marks it; Apply asks once more, because the
 * change is system wide and needs root: it sets GRUB_THEME in /etc/default/grub (comments it
 * out for the plain menu) and runs grub-mkconfig, since GRUB reads the theme from grub.cfg.
 * Root comes from sudo -A with phyOS's password prompt (pOS-askpass), or pkexec when there is
 * no askpass helper, the same way the Splash tab does it. Nothing runs as root without that
 * dialog.
 *
 * The Boot menu setup group says whether a theme can show at all (a console only terminal, a
 * hidden menu or a zero timeout keep it away) and whether grub.cfg is older than
 * /etc/default/grub (then it offers to write it again).
 *
 * PHYSETTINGS_GRUB_ROOT, when set, is put in front of every system path the tab reads, so it
 * can be tried against a copy of /etc/default/grub and the theme folders.
 */
#include "page_grub.h"

#include <adwaita.h>
#include <string.h>

#include "grub.h"
#include "window.h"

#define PREVIEW_W 384
#define PREVIEW_H 216
#define THUMB_W 72
#define THUMB_H 40
#define OUTPUT_MAX 12000
#define ASKPASS_PHYOS "/usr/share/phyos/util-scripts/pOS-askpass"

/* the key of GRUB's own menu without a theme, in place of a theme.txt path */
#define PLAIN ""

struct page {
	GtkWidget *root;
	GCancellable *cancel;

	char *themes_boot;
	char *themes_share;
	char *defaults;
	char *cfg;

	struct grub_themes themes;
	char *current;          /* GRUB_THEME in effect, or NULL for the plain menu */
	char *chosen;           /* the path picked in the list, PLAIN, or NULL for no change */

	GtkWidget *preview_stack;
	GtkWidget *preview[2];
	int preview_front;
	GtkWidget *preview_title;
	GtkWidget *preview_sub;

	GtkWidget *themes_group;
	GPtrArray *rows;
	GtkWidget *radio_lead;
	GtkWidget *empty_row;
	GtkWidget *missing_row;

	GtkWidget *menu_row;
	GtkWidget *pending_row;
	GtkWidget *mkconfig_btn;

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

/* --- paths ------------------------------------------------------------------- */

static char *
sys_path(const char *path)
{
	const char *root = g_getenv("PHYSETTINGS_GRUB_ROOT");

	if (root && *root)
		return g_build_filename(root, path, NULL);
	return g_strdup(path);
}

static const struct grub_theme *
theme_by_path(struct page *pg, const char *path)
{
	int i = path && *path ? grub_themes_find(&pg->themes, path) : -1;

	return i < 0 ? NULL : &pg->themes.v[i];
}

/* the key of the theme in effect: its path, or PLAIN */
static const char *
current_key(struct page *pg)
{
	return pg->current ? pg->current : PLAIN;
}

/* the key shown as picked: the one chosen in the list, else the one in effect */
static const char *
shown_key(struct page *pg)
{
	return pg->chosen ? pg->chosen : current_key(pg);
}

static gboolean
same_key(struct page *pg, const char *a, const char *b)
{
	const struct grub_theme *ta = theme_by_path(pg, a), *tb = theme_by_path(pg, b);

	if (ta || tb)
		return ta == tb;
	return !g_strcmp0(a, b);
}

static char *
key_label(struct page *pg, const char *key)
{
	const struct grub_theme *t = theme_by_path(pg, key);
	g_autofree char *dir = NULL;

	if (!key || !*key)
		return g_strdup("Plain menu");
	if (t)
		return g_strdup(t->name);
	/* a theme that isn't installed goes by its folder name */
	dir = g_path_get_dirname(key);
	return g_path_get_basename(dir);
}

/* --- preview ------------------------------------------------------------------ */

/*
 * loads path into pic at exactly w x h, scaled to cover and cropped in the middle. GRUB
 * images are full screen, so they are decoded at about the size they are shown.
 */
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

/* a dark frame with the theme's picture, or a few lines like GRUB's plain menu */
static GtkWidget *
preview_new(int w, int h, gboolean big)
{
	GtkWidget *frame = gtk_overlay_new(), *pic = gtk_picture_new(), *text = gtk_label_new(NULL);
	GtkWidget *size = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);

	/* the overlay is measured by its main child only; an empty box of the exact size keeps
	 * the picture from asking for more room than w x h */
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
	gtk_widget_set_can_target(text, FALSE);
	gtk_widget_add_css_class(text, "monospace");
	gtk_widget_add_css_class(text, big ? "ply-text" : "ply-text-small");
	gtk_overlay_add_overlay(GTK_OVERLAY(frame), text);

	g_object_set_data(G_OBJECT(frame), "ps-pic", pic);
	g_object_set_data(G_OBJECT(frame), "ps-text", text);
	return frame;
}

static void
preview_show(GtkWidget *frame, const char *key, const struct grub_theme *t, gboolean big)
{
	GtkWidget *pic = g_object_get_data(G_OBJECT(frame), "ps-pic");
	GtkWidget *text = g_object_get_data(G_OBJECT(frame), "ps-text");
	const char *img = NULL, *lines = NULL;
	gboolean menu = FALSE;

	if (t) {
		img = t->preview ? t->preview : t->background;
		if (!img)
			lines = big ? "No preview in this theme" : "";
	} else if (!key || !*key) {
		menu = TRUE;
		lines = big ? "GNU GRUB\n\n"
			      "*phyOS\n"
			      " Advanced options for phyOS\n"
			      " UEFI Firmware Settings"
			    : "GRUB\n*phyOS\n UEFI";
	} else if (big) {
		lines = "Not installed";
	}
	gtk_label_set_xalign(GTK_LABEL(text), menu ? 0 : 0.5);
	gtk_label_set_yalign(GTK_LABEL(text), menu ? 0 : 0.5);
	gtk_label_set_justify(GTK_LABEL(text), menu ? GTK_JUSTIFY_LEFT : GTK_JUSTIFY_CENTER);
	set_image(pic, img, big ? PREVIEW_W : THUMB_W, big ? PREVIEW_H : THUMB_H);
	gtk_label_set_text(GTK_LABEL(text), lines ? lines : "");
	gtk_widget_set_visible(text, lines != NULL);
}

static void
show_big_preview(struct page *pg)
{
	const char *key = shown_key(pg);
	const struct grub_theme *t = theme_by_path(pg, key);
	GtkWidget *back = pg->preview[!pg->preview_front];
	g_autofree char *title = key_label(pg, key), *sub = NULL;
	const char *what;

	preview_show(back, key, t, TRUE);
	pg->preview_front = !pg->preview_front;
	gtk_stack_set_visible_child(GTK_STACK(pg->preview_stack), back);

	gtk_label_set_text(GTK_LABEL(pg->preview_title), title);
	if (*key && !t) {
		sub = g_strdup_printf("%s is set but not installed", key);
	} else {
		what = !t ? "GRUB's own text menu, no theme"
		      : t->preview ? t->path
		      : t->background ? "The theme's background; it ships no preview"
				      : t->path;
		if (pg->chosen && !same_key(pg, pg->chosen, current_key(pg)))
			sub = g_strdup_printf("Picked, not applied yet. %s", what);
		else
			sub = g_strdup_printf("In use. %s", what);
	}
	gtk_label_set_text(GTK_LABEL(pg->preview_sub), sub);
}

/* --- apply bar ------------------------------------------------------------- */

static gboolean
has_change(struct page *pg)
{
	return pg->chosen && !same_key(pg, pg->chosen, current_key(pg));
}

static void
update_bar(struct page *pg)
{
	g_autofree char *title = NULL, *label = NULL;

	if (pg->running) {
		gtk_label_set_text(GTK_LABEL(pg->bar_title), "Writing grub.cfg…");
		gtk_label_set_text(GTK_LABEL(pg->bar_sub), "grub-mkconfig is running");
	} else {
		label = has_change(pg) ? key_label(pg, pg->chosen) : g_strdup("");
		title = g_strdup_printf("Boot menu changes to %s", label);
		gtk_label_set_text(GTK_LABEL(pg->bar_title), title);
		gtk_label_set_text(GTK_LABEL(pg->bar_sub),
				   "Applying needs your password and writes grub.cfg again");
	}
	gtk_widget_set_visible(pg->bar_spinner, pg->running);
	gtk_spinner_set_spinning(GTK_SPINNER(pg->bar_spinner), pg->running);
	gtk_widget_set_sensitive(pg->revert_btn, !pg->running);
	gtk_widget_set_sensitive(pg->apply_btn, !pg->running);
	gtk_widget_set_sensitive(pg->themes_group, !pg->running);
	gtk_widget_set_sensitive(pg->mkconfig_btn, !pg->running);
	gtk_revealer_set_reveal_child(GTK_REVEALER(pg->revealer), pg->running || has_change(pg));
}

/* --- root commands ------------------------------------------------------------ */

struct run {
	struct page *pg;
	char *key;              /* the theme being applied, or NULL for grub-mkconfig only */
};

static void
run_free(struct run *r)
{
	g_free(r->key);
	g_free(r);
}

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
	gtk_label_set_yalign(GTK_LABEL(label), 0);
	gtk_label_set_wrap(GTK_LABEL(label), TRUE);
	gtk_label_set_wrap_mode(GTK_LABEL(label), PANGO_WRAP_WORD_CHAR);
	gtk_widget_add_css_class(label, "monospace");
	gtk_widget_add_css_class(label, "build-output");
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER,
				       GTK_POLICY_AUTOMATIC);
	gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), label);
	gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(scroll), 160);
	gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(scroll), 320);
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
		/* the window closed while grub-mkconfig ran; it goes on without us */
		run_free(r);
		g_object_unref(proc);
		return;
	}
	ok = !err && g_subprocess_get_if_exited(proc) && g_subprocess_get_exit_status(proc) == 0;
	pg->running = FALSE;
	reload(pg);

	if (ok && r->key) {
		g_autofree char *label = key_label(pg, r->key);
		g_autofree char *msg = g_strdup_printf("Boot menu set to %s. It shows from the "
						       "next boot.", label);

		g_clear_pointer(&pg->chosen, g_free);
		reload(pg);
		ps_toast(pg->root, msg);
	} else if (ok) {
		ps_toast(pg->root, "grub.cfg written again");
	} else if (r->key && same_key(pg, current_key(pg), r->key)) {
		show_output(pg, "The theme is set, but grub.cfg wasn't written",
			    "/etc/default/grub now names the new theme, but the next boot still "
			    "shows the old menu. grub-mkconfig said:",
			    out ? out : (err ? err->message : NULL));
	} else {
		show_output(pg, r->key ? "The boot menu wasn't changed" : "grub.cfg wasn't written",
			    "Nothing changed. The command said:",
			    out ? out : (err ? err->message : NULL));
	}
	update_bar(pg);
	run_free(r);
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

/*
 * runs script as root with arg as $1 (NULL for none): sudo -A with the askpass helper, or
 * pkexec. Returns FALSE with a toast when neither can be used.
 */
static gboolean
run_root(struct page *pg, const char *script, const char *arg, const char *key)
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
		return FALSE;
	}
	g_ptr_array_add(argv, "/bin/sh");
	g_ptr_array_add(argv, "-c");
	g_ptr_array_add(argv, (char *)script);
	g_ptr_array_add(argv, "physettings-grub");
	if (arg)
		g_ptr_array_add(argv, (char *)arg);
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
		return FALSE;
	}
	r = g_new0(struct run, 1);
	r->pg = pg;
	r->key = g_strdup(key);
	pg->running = TRUE;
	update_bar(pg);
	g_subprocess_communicate_utf8_async(proc, NULL, pg->cancel, run_done, r);
	return TRUE;
}

static void
on_apply_response(AdwAlertDialog *d, const char *response, gpointer data)
{
	struct page *pg = data;
	const struct grub_theme *t;

	if (g_strcmp0(response, "apply") || !has_change(pg) || pg->running)
		return;
	if (!*pg->chosen) {
		run_root(pg, grub_apply_script(), "", PLAIN);
		return;
	}
	/* the path came from the theme folders; check it again before root sees it */
	t = theme_by_path(pg, pg->chosen);
	if (!t || !grub_path_ok(t->path)) {
		ps_toast(pg->root, "That theme is gone from the themes folder");
		return;
	}
	run_root(pg, grub_apply_script(), t->path, t->path);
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
	heading = g_strdup_printf("Use %s for the boot menu?", label);
	d = adw_alert_dialog_new(heading,
				 *pg->chosen
				 ? "This sets GRUB_THEME in /etc/default/grub and runs "
				   "grub-mkconfig, which writes grub.cfg again. sudo asks for your "
				   "password first."
				 : "This comments out GRUB_THEME in /etc/default/grub, so GRUB "
				   "shows its plain text menu, and runs grub-mkconfig, which "
				   "writes grub.cfg again. sudo asks for your password first.");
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
on_mkconfig_response(AdwAlertDialog *d, const char *response, gpointer data)
{
	struct page *pg = data;

	if (!g_strcmp0(response, "write") && !pg->running)
		run_root(pg, grub_mkconfig_script(), NULL, NULL);
}

static void
on_mkconfig(GtkButton *btn, gpointer data)
{
	struct page *pg = data;
	AdwDialog *d;

	if (pg->running)
		return;
	d = adw_alert_dialog_new("Write grub.cfg again?",
				 "grub-mkconfig reads /etc/default/grub and writes grub.cfg, so "
				 "the next boot uses what the file says now. sudo asks for your "
				 "password first.");
	adw_alert_dialog_add_responses(ADW_ALERT_DIALOG(d), "cancel", "_Cancel", "write",
				       "_Write", NULL);
	adw_alert_dialog_set_response_appearance(ADW_ALERT_DIALOG(d), "write",
						 ADW_RESPONSE_SUGGESTED);
	adw_alert_dialog_set_default_response(ADW_ALERT_DIALOG(d), "cancel");
	adw_alert_dialog_set_close_response(ADW_ALERT_DIALOG(d), "cancel");
	g_signal_connect(d, "response", G_CALLBACK(on_mkconfig_response), pg);
	adw_dialog_present(d, pg->root);
}

static void
on_revert(GtkButton *btn, gpointer data)
{
	struct page *pg = data;

	g_clear_pointer(&pg->chosen, g_free);
	reload(pg);
}

/* --- theme list ---------------------------------------------------------------- */

static void
on_theme_toggled(GtkCheckButton *check, gpointer data)
{
	struct page *pg = data;
	const char *key = g_object_get_data(G_OBJECT(check), "ps-key");

	if (pg->syncing || !gtk_check_button_get_active(check))
		return;
	g_free(pg->chosen);
	pg->chosen = same_key(pg, key, current_key(pg)) ? NULL : g_strdup(key);
	show_big_preview(pg);
	update_bar(pg);
}

static GtkWidget *
theme_row_new(struct page *pg, const char *key, const struct grub_theme *t)
{
	GtkWidget *row = adw_action_row_new(), *check = gtk_check_button_new(), *thumb;
	g_autofree char *title = key_label(pg, key);

	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), title);
	adw_preferences_row_set_use_markup(ADW_PREFERENCES_ROW(row), FALSE);
	adw_action_row_set_subtitle(ADW_ACTION_ROW(row),
				    t ? t->path : "GRUB's own text menu, no theme");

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

	if (same_key(pg, key, current_key(pg))) {
		GtkWidget *badge = gtk_label_new("In use");

		gtk_widget_add_css_class(badge, "ply-badge");
		gtk_widget_set_valign(badge, GTK_ALIGN_CENTER);
		adw_action_row_add_suffix(ADW_ACTION_ROW(row), badge);
	}
	if (same_key(pg, key, shown_key(pg)))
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
	gboolean missing = pg->current && !theme_by_path(pg, pg->current);
	size_t i;

	for (i = 0; i < pg->rows->len; i++)
		adw_preferences_group_remove(ADW_PREFERENCES_GROUP(pg->themes_group),
					     g_ptr_array_index(pg->rows, i));
	g_ptr_array_set_size(pg->rows, 0);
	pg->radio_lead = NULL;

	pg->syncing = TRUE;
	for (i = 0; i < pg->themes.n; i++)
		add_row(pg, theme_row_new(pg, pg->themes.v[i].path, &pg->themes.v[i]));
	add_row(pg, theme_row_new(pg, PLAIN, NULL));
	pg->syncing = FALSE;
	gtk_widget_set_visible(pg->empty_row, pg->themes.n == 0);
	gtk_widget_set_visible(pg->missing_row, missing);
	if (missing) {
		g_autofree char *t = g_strdup_printf("%s is set but not installed", pg->current);

		adw_preferences_row_set_title(ADW_PREFERENCES_ROW(pg->missing_row), t);
	}
}

/* --- boot menu setup ----------------------------------------------------------- */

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
	g_autofree char *text = NULL;
	int pending = grub_mkconfig_pending(pg->defaults, pg->cfg);
	const char *why;

	if (!g_file_get_contents(pg->defaults, &text, NULL, NULL))
		set_status(pg->menu_row, FALSE, "Couldn't read /etc/default/grub",
			   "Without it grub-mkconfig has no settings to write grub.cfg from");
	else if ((why = grub_theme_blocker(text)))
		set_status(pg->menu_row, FALSE, "The theme won't show at boot", why);
	else
		set_status(pg->menu_row, TRUE, "The menu shows at boot",
			   "GRUB draws it in graphics mode, so the theme can show");

	gtk_widget_set_visible(pg->pending_row, pending == 1);
	if (pending == 1)
		set_status(pg->pending_row, FALSE, "grub.cfg is older than /etc/default/grub",
			   "The next boot uses the menu from before the last change");
}

/* --- loading --------------------------------------------------------------------- */

static void
reload(struct page *pg)
{
	grub_themes_free(&pg->themes);
	grub_themes_add(&pg->themes, pg->themes_boot, GRUB_THEMES_BOOT);
	grub_themes_add(&pg->themes, pg->themes_share, GRUB_THEMES_SHARE);
	g_free(pg->current);
	pg->current = grub_current_theme(pg->defaults);
	if (pg->chosen && ((*pg->chosen && !theme_by_path(pg, pg->chosen)) ||
			   same_key(pg, pg->chosen, current_key(pg))))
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

	/* sed -i replaces the file through a temporary one; wait for the last step */
	g_clear_handle_id(&pg->reload_id, g_source_remove);
	pg->reload_id = g_timeout_add(400, reload_cb, pg);
}

/* --- building --------------------------------------------------------------------- */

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

	gtk_widget_add_css_class(box, "ply-hero");
	gtk_box_append(GTK_BOX(box), pg->preview_stack);
	gtk_box_append(GTK_BOX(box), pg->preview_title);
	gtk_box_append(GTK_BOX(box), pg->preview_sub);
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
	grub_themes_free(&pg->themes);
	g_ptr_array_unref(pg->rows);
	g_free(pg->themes_boot);
	g_free(pg->themes_share);
	g_free(pg->defaults);
	g_free(pg->cfg);
	g_free(pg->current);
	g_free(pg->chosen);
	g_free(pg);
}

GtkWidget *
page_grub_new(void)
{
	struct page *pg = g_new0(struct page, 1);
	GtkWidget *prefs, *hero, *setup, *row;
	g_autoptr(GFile) defaults_file = NULL;

	pg->cancel = g_cancellable_new();
	pg->rows = g_ptr_array_new();
	pg->themes_boot = sys_path(GRUB_THEMES_BOOT);
	pg->themes_share = sys_path(GRUB_THEMES_SHARE);
	pg->defaults = sys_path(GRUB_DEFAULTS);
	pg->cfg = sys_path(GRUB_CFG);

	pg->root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	g_object_set_data_full(G_OBJECT(pg->root), "ps-page", pg, page_free);

	prefs = adw_preferences_page_new();
	gtk_widget_set_vexpand(prefs, TRUE);

	hero = adw_preferences_group_new();
	adw_preferences_group_add(ADW_PREFERENCES_GROUP(hero), hero_new(pg));

	pg->themes_group = adw_preferences_group_new();
	adw_preferences_group_set_title(ADW_PREFERENCES_GROUP(pg->themes_group), "Theme");
	adw_preferences_group_set_description(ADW_PREFERENCES_GROUP(pg->themes_group),
					      "The GRUB menu shown before phyOS boots, where you "
					      "pick phyOS, Windows or the firmware settings.");
	pg->empty_row = row = adw_action_row_new();
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), "No GRUB themes installed");
	adw_action_row_set_subtitle(ADW_ACTION_ROW(row),
				    "Install phyOS-grub-reactor-theme, -circuit-theme or "
				    "-horizon-theme to get one");
	adw_preferences_group_add(ADW_PREFERENCES_GROUP(pg->themes_group), row);
	pg->missing_row = row = adw_action_row_new();
	adw_action_row_set_subtitle(ADW_ACTION_ROW(row),
				    "/etc/default/grub names a theme that isn't installed. "
				    "Pick one below.");
	adw_action_row_add_prefix(ADW_ACTION_ROW(row),
				  gtk_image_new_from_icon_name("dialog-warning-symbolic"));
	adw_preferences_group_add(ADW_PREFERENCES_GROUP(pg->themes_group), row);

	setup = adw_preferences_group_new();
	adw_preferences_group_set_title(ADW_PREFERENCES_GROUP(setup), "Boot menu setup");
	pg->menu_row = status_row_new();
	pg->pending_row = status_row_new();
	pg->mkconfig_btn = gtk_button_new_with_mnemonic("_Write…");
	gtk_widget_set_valign(pg->mkconfig_btn, GTK_ALIGN_CENTER);
	g_signal_connect(pg->mkconfig_btn, "clicked", G_CALLBACK(on_mkconfig), pg);
	adw_action_row_add_suffix(ADW_ACTION_ROW(pg->pending_row), pg->mkconfig_btn);
	adw_preferences_group_add(ADW_PREFERENCES_GROUP(setup), pg->pending_row);
	adw_preferences_group_add(ADW_PREFERENCES_GROUP(setup), pg->menu_row);

	adw_preferences_page_add(ADW_PREFERENCES_PAGE(prefs), ADW_PREFERENCES_GROUP(hero));
	adw_preferences_page_add(ADW_PREFERENCES_PAGE(prefs),
				 ADW_PREFERENCES_GROUP(pg->themes_group));
	adw_preferences_page_add(ADW_PREFERENCES_PAGE(prefs), ADW_PREFERENCES_GROUP(setup));

	gtk_box_append(GTK_BOX(pg->root), prefs);
	gtk_box_append(GTK_BOX(pg->root), apply_bar_new(pg));

	reload(pg);

	defaults_file = g_file_new_for_path(pg->defaults);
	pg->monitor = g_file_monitor_file(defaults_file, G_FILE_MONITOR_WATCH_MOVES, NULL, NULL);
	if (pg->monitor)
		g_signal_connect(pg->monitor, "changed", G_CALLBACK(on_monitor), pg);
	return pg->root;
}
