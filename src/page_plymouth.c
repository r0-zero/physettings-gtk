/*
 * page_plymouth — the boot splash: pick the plymouth theme phyOS shows while it boots and
 * while the disk password is asked.
 *
 * The page lists the themes in /usr/share/plymouth/themes with a rough preview drawn from each
 * theme's own images. Picking one only marks it; Apply asks once more, because the change is
 * system wide and needs root: it runs plymouth-set-default-theme and then mkinitcpio -P, since
 * the splash lives in the initramfs and shows only after the images are rebuilt. Root comes
 * from sudo -A with phyOS's rofi password prompt (pOS-askpass), or pkexec when there is no
 * askpass helper. Nothing is run as root without that dialog.
 *
 * The Boot setup group says whether the splash can show at all: the plymouth hook in
 * mkinitcpio.conf, splash on the kernel command line, and whether the initramfs is older than
 * the theme setting (then it offers to rebuild).
 *
 * PHYSETTINGS_PLYMOUTH_ROOT, when set, is put in front of every system path the page reads,
 * so the page can be tried against a copy of /etc, /usr/share/plymouth and /boot.
 */
#include "page_plymouth.h"

#include <adwaita.h>
#include <string.h>

#include "plymouth.h"
#include "window.h"

#define PREVIEW_W 384
#define PREVIEW_H 216
#define THUMB_W 72
#define THUMB_H 40
#define OUTPUT_MAX 12000
#define ASKPASS_PHYOS "/usr/share/phyos/util-scripts/pOS-askpass"
#define CONFIG_PHYOS "/usr/share/phyos/config"

struct page {
	GtkWidget *root;
	GCancellable *cancel;

	char *themes_dir;
	char *conf;
	char *defaults;
	char *mk_conf;
	char *mk_conf_d;
	char *boot_dir;
	char *cmdline;

	struct ply_themes themes;
	char *current;          /* Theme= in effect, or NULL */
	char *chosen;           /* the theme picked in the list, or NULL for the current one */

	GtkWidget *preview_stack;
	GtkWidget *preview[2];
	int preview_front;
	GtkWidget *preview_title;
	GtkWidget *preview_sub;

	GtkWidget *themes_group;
	GPtrArray *rows;        /* the theme rows in themes_group, to remove them again */
	GtkWidget *radio_lead;
	GtkWidget *empty_row;
	GtkWidget *missing_row;

	GtkWidget *hook_row;
	GtkWidget *splash_row;
	GtkWidget *pending_row;
	GtkWidget *rebuild_btn;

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
	const char *root = g_getenv("PHYSETTINGS_PLYMOUTH_ROOT");

	if (root && *root)
		return g_build_filename(root, path, NULL);
	return g_strdup(path);
}

static const struct ply_theme *
theme_by_id(struct page *pg, const char *id)
{
	int i = ply_themes_find(&pg->themes, id);

	return i < 0 ? NULL : &pg->themes.v[i];
}

static const char *
theme_label(struct page *pg, const char *id)
{
	const struct ply_theme *t = theme_by_id(pg, id);

	return t ? t->name : id;
}

/* the theme shown as picked: the one chosen in the list, else the one in effect */
static const char *
shown_id(struct page *pg)
{
	return pg->chosen ? pg->chosen : pg->current;
}

/* --- preview ------------------------------------------------------------------ */

/*
 * loads path at exactly w x h, so the picture asks for no more room than that: scaled to
 * cover and cropped in the middle, or (contain) scaled to fit inside. Theme images are small,
 * so this runs on the spot.
 */
static void
set_image(GtkWidget *pic, const char *path, int w, int h, gboolean cover)
{
	g_autoptr(GdkPixbuf) full = NULL, scaled = NULL, out = NULL;
	g_autoptr(GdkTexture) tex = NULL;
	int fw, fh, sw, sh;
	double s;

	gtk_picture_set_paintable(GTK_PICTURE(pic), NULL);
	if (!path || !(full = gdk_pixbuf_new_from_file(path, NULL)))
		return;
	fw = gdk_pixbuf_get_width(full);
	fh = gdk_pixbuf_get_height(full);
	if (fw < 1 || fh < 1)
		return;
	s = cover ? MAX((double)w / fw, (double)h / fh) : MIN((double)w / fw, (double)h / fh);
	sw = MAX(1, (int)(fw * s + 0.5));
	sh = MAX(1, (int)(fh * s + 0.5));
	scaled = gdk_pixbuf_scale_simple(full, sw, sh, GDK_INTERP_BILINEAR);
	if (!scaled)
		return;
	if (cover && (sw > w || sh > h))
		out = gdk_pixbuf_new_subpixbuf(scaled, MAX(0, (sw - w) / 2), MAX(0, (sh - h) / 2),
					       MIN(w, sw), MIN(h, sh));
	else
		out = g_object_ref(scaled);
	G_GNUC_BEGIN_IGNORE_DEPRECATIONS
	tex = gdk_texture_new_for_pixbuf(out);
	G_GNUC_END_IGNORE_DEPRECATIONS
	gtk_picture_set_paintable(GTK_PICTURE(pic), GDK_PAINTABLE(tex));
}

/*
 * A preview is a dark frame with the theme's background, its logo in the middle, and for
 * the text themes a few lines that look like what they print. It is only a sketch: script
 * themes draw much more than their images.
 */
static GtkWidget *
preview_new(int w, int h, gboolean big)
{
	GtkWidget *frame = gtk_overlay_new(), *bg = gtk_picture_new(), *logo = gtk_picture_new();
	GtkWidget *text = gtk_label_new(NULL), *size = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);

	/* the overlay is measured by its main child only; an empty box of the exact size keeps
	 * the pictures from asking for more room than w x h in a row that is taller */
	gtk_widget_set_size_request(size, w, h);
	gtk_overlay_set_child(GTK_OVERLAY(frame), size);
	gtk_widget_set_overflow(frame, GTK_OVERFLOW_HIDDEN);
	gtk_widget_set_halign(frame, GTK_ALIGN_CENTER);
	gtk_widget_set_valign(frame, GTK_ALIGN_CENTER);
	gtk_widget_add_css_class(frame, big ? "ply-preview" : "ply-thumb");

	gtk_picture_set_content_fit(GTK_PICTURE(bg), GTK_CONTENT_FIT_COVER);
	gtk_picture_set_can_shrink(GTK_PICTURE(bg), TRUE);
	gtk_widget_set_can_target(bg, FALSE);
	gtk_overlay_add_overlay(GTK_OVERLAY(frame), bg);

	gtk_picture_set_content_fit(GTK_PICTURE(logo), GTK_CONTENT_FIT_CONTAIN);
	gtk_picture_set_can_shrink(GTK_PICTURE(logo), TRUE);
	gtk_widget_set_halign(logo, GTK_ALIGN_CENTER);
	gtk_widget_set_valign(logo, GTK_ALIGN_CENTER);
	gtk_widget_set_can_target(logo, FALSE);
	gtk_widget_add_css_class(logo, "ply-logo");
	gtk_overlay_add_overlay(GTK_OVERLAY(frame), logo);

	gtk_label_set_xalign(GTK_LABEL(text), 0);
	gtk_label_set_yalign(GTK_LABEL(text), 0);
	gtk_widget_set_halign(text, GTK_ALIGN_FILL);
	gtk_widget_set_valign(text, GTK_ALIGN_FILL);
	gtk_widget_set_can_target(text, FALSE);
	gtk_widget_add_css_class(text, "monospace");
	gtk_widget_add_css_class(text, big ? "ply-text" : "ply-text-small");
	gtk_overlay_add_overlay(GTK_OVERLAY(frame), text);

	g_object_set_data(G_OBJECT(frame), "ps-bg", bg);
	g_object_set_data(G_OBJECT(frame), "ps-logo", logo);
	g_object_set_data(G_OBJECT(frame), "ps-text", text);
	return frame;
}

static void
preview_show(GtkWidget *frame, const struct ply_theme *t, gboolean big)
{
	int w = big ? PREVIEW_W : THUMB_W, h = big ? PREVIEW_H : THUMB_H;
	GtkWidget *bg = g_object_get_data(G_OBJECT(frame), "ps-bg");
	GtkWidget *logo = g_object_get_data(G_OBJECT(frame), "ps-logo");
	GtkWidget *text = g_object_get_data(G_OBJECT(frame), "ps-text");
	const char *base = NULL, *top = NULL, *lines = NULL;
	gboolean console = FALSE;    /* lines are a console log, set from the top left */

	if (t) {
		base = t->preview ? t->preview : t->background;
		top = t->preview ? NULL : t->logo;
		if (!base && !top && !g_strcmp0(t->module, "details")) {
			console = TRUE;
			lines = big ? "[  OK  ] Reached target Local File Systems.\n"
				      "[  OK  ] Started Network Manager.\n"
				      "[  OK  ] Reached target Graphical Interface.\n"
				      "Starting phyOS…"
				    : "[ OK ]\n[ OK ]\n[ OK ]";
		} else if (!base && !top && !g_strcmp0(t->module, "text")) {
			lines = big ? "phyOS\n▰▰▰▰▰▱▱▱▱▱" : "▰▰▰▱▱";
		} else if (!base && !top) {
			lines = big ? "No images to preview" : "";
		}
	} else if (big) {
		lines = "Not installed";
	}
	gtk_label_set_xalign(GTK_LABEL(text), console ? 0 : 0.5);
	gtk_label_set_yalign(GTK_LABEL(text), console ? 0 : 0.5);
	gtk_label_set_justify(GTK_LABEL(text), console ? GTK_JUSTIFY_LEFT : GTK_JUSTIFY_CENTER);
	set_image(bg, base, w, h, TRUE);
	set_image(logo, top, h * 2 / 5, h * 2 / 5, FALSE);
	gtk_widget_set_visible(logo, top != NULL);
	gtk_label_set_text(GTK_LABEL(text), lines ? lines : "");
	gtk_widget_set_visible(text, lines != NULL);
}

static void
show_big_preview(struct page *pg)
{
	const char *id = shown_id(pg);
	const struct ply_theme *t = theme_by_id(pg, id);
	GtkWidget *back = pg->preview[!pg->preview_front];
	g_autofree char *sub = NULL;

	/* draw into the hidden frame and crossfade to it */
	preview_show(back, t, TRUE);
	pg->preview_front = !pg->preview_front;
	gtk_stack_set_visible_child(GTK_STACK(pg->preview_stack), back);

	if (!id) {
		gtk_label_set_text(GTK_LABEL(pg->preview_title), "No theme set");
		gtk_label_set_text(GTK_LABEL(pg->preview_sub),
				   "plymouthd.conf and plymouth's defaults name no theme");
		return;
	}
	gtk_label_set_text(GTK_LABEL(pg->preview_title), theme_label(pg, id));
	if (!t)
		sub = g_strdup_printf("%s is set but not installed", id);
	else if (pg->chosen && g_strcmp0(pg->chosen, pg->current))
		sub = g_strdup_printf("Picked, not applied yet. %s",
				      t->description ? t->description : "");
	else
		sub = g_strdup(t->description ? t->description : "In use");
	gtk_label_set_text(GTK_LABEL(pg->preview_sub), g_strstrip(sub));
}

/* --- apply bar ------------------------------------------------------------- */

static gboolean
has_change(struct page *pg)
{
	return pg->chosen && g_strcmp0(pg->chosen, pg->current);
}

static void
update_bar(struct page *pg)
{
	g_autofree char *title = NULL;

	if (pg->running) {
		gtk_label_set_text(GTK_LABEL(pg->bar_title), "Rebuilding the initramfs…");
		gtk_label_set_text(GTK_LABEL(pg->bar_sub),
				   "mkinitcpio is running. This takes about a minute.");
	} else {
		title = g_strdup_printf("Boot splash changes to %s",
					has_change(pg) ? theme_label(pg, pg->chosen) : "");
		gtk_label_set_text(GTK_LABEL(pg->bar_title), title);
		gtk_label_set_text(GTK_LABEL(pg->bar_sub),
				   "Applying needs your password and rebuilds the initramfs");
	}
	gtk_widget_set_visible(pg->bar_spinner, pg->running);
	gtk_spinner_set_spinning(GTK_SPINNER(pg->bar_spinner), pg->running);
	gtk_widget_set_sensitive(pg->revert_btn, !pg->running);
	gtk_widget_set_sensitive(pg->apply_btn, !pg->running);
	gtk_widget_set_sensitive(pg->themes_group, !pg->running);
	gtk_widget_set_sensitive(pg->rebuild_btn, !pg->running);
	gtk_revealer_set_reveal_child(GTK_REVEALER(pg->revealer), pg->running || has_change(pg));
}

/* --- root commands ------------------------------------------------------------ */

struct run {
	struct page *pg;
	char *theme;            /* the theme being applied, or NULL for a rebuild only */
};

static void
run_free(struct run *r)
{
	g_free(r->theme);
	g_free(r);
}

static void
show_output(struct page *pg, const char *heading, const char *body, const char *output)
{
	AdwDialog *d = adw_alert_dialog_new(heading, body);
	GtkWidget *scroll = gtk_scrolled_window_new(), *label;
	size_t len = output ? strlen(output) : 0;
	const char *tail = output ? output : "";

	/* mkinitcpio is chatty; the end is where it says what went wrong */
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
	/* no adw_dialog_set_content_width: on an alert dialog libadwaita 1.5 measures the extra
	 * child right then and crashes; long lines wrap instead */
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
		/* the window closed while mkinitcpio ran; it goes on without us */
		run_free(r);
		g_object_unref(proc);
		return;
	}
	ok = !err && g_subprocess_get_if_exited(proc) && g_subprocess_get_exit_status(proc) == 0;
	pg->running = FALSE;
	reload(pg);

	if (ok && r->theme) {
		g_autofree char *msg = g_strdup_printf("Boot splash set to %s. It shows from the "
						       "next boot.", theme_label(pg, r->theme));

		g_clear_pointer(&pg->chosen, g_free);
		reload(pg);
		ps_toast(pg->root, msg);
	} else if (ok) {
		ps_toast(pg->root, "Initramfs rebuilt");
	} else if (r->theme && !g_strcmp0(pg->current, r->theme)) {
		show_output(pg, "The theme is set, but the initramfs didn't rebuild",
			    "plymouthd.conf now names the new theme, but the next boot still shows "
			    "the old splash. mkinitcpio said:",
			    out ? out : (err ? err->message : NULL));
	} else {
		show_output(pg, r->theme ? "The boot splash wasn't changed"
					 : "The initramfs wasn't rebuilt",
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
run_root(struct page *pg, const char *script, const char *theme)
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
	g_ptr_array_add(argv, "physettings-plymouth");
	if (theme)
		g_ptr_array_add(argv, (char *)theme);
	g_ptr_array_add(argv, NULL);

	l = g_subprocess_launcher_new(G_SUBPROCESS_FLAGS_STDOUT_PIPE |
				      G_SUBPROCESS_FLAGS_STDERR_MERGE);
	if (askpass && sudo) {
		g_subprocess_launcher_setenv(l, "SUDO_ASKPASS", askpass, TRUE);
		/* pOS-askpass finds its rofi theme there */
		g_subprocess_launcher_setenv(l, "pOS_CONFIG_DIR", CONFIG_PHYOS, FALSE);
	}
	proc = g_subprocess_launcher_spawnv(l, (const char *const *)argv->pdata, &err);
	if (!proc) {
		g_autofree char *msg = g_strdup_printf("Couldn't start %s: %s",
						       (char *)argv->pdata[0], err->message);

		ps_toast(pg->root, msg);
		return FALSE;
	}
	r = g_new0(struct run, 1);
	r->pg = pg;
	r->theme = g_strdup(theme);
	pg->running = TRUE;
	update_bar(pg);
	g_subprocess_communicate_utf8_async(proc, NULL, pg->cancel, run_done, r);
	return TRUE;
}

static void
on_apply_response(AdwAlertDialog *d, const char *response, gpointer data)
{
	struct page *pg = data;

	if (g_strcmp0(response, "apply") || !has_change(pg) || pg->running)
		return;
	/* the id came from the theme folder list; check it again before root sees it */
	if (!ply_id_ok(pg->chosen) || !theme_by_id(pg, pg->chosen)) {
		ps_toast(pg->root, "That theme is gone from the themes folder");
		return;
	}
	run_root(pg, ply_apply_script(), pg->chosen);
}

static void
on_apply(GtkButton *btn, gpointer data)
{
	struct page *pg = data;
	g_autofree char *heading = NULL;
	AdwDialog *d;

	if (!has_change(pg) || pg->running)
		return;
	heading = g_strdup_printf("Use %s at boot?", theme_label(pg, pg->chosen));
	d = adw_alert_dialog_new(heading,
				 "This sets the plymouth theme for the whole system and rebuilds "
				 "every initramfs with mkinitcpio -P, which takes about a minute. "
				 "sudo asks for your password first.");
	adw_alert_dialog_add_responses(ADW_ALERT_DIALOG(d), "cancel", "_Cancel", "apply",
				       "_Apply and rebuild", NULL);
	adw_alert_dialog_set_response_appearance(ADW_ALERT_DIALOG(d), "apply",
						 ADW_RESPONSE_SUGGESTED);
	adw_alert_dialog_set_default_response(ADW_ALERT_DIALOG(d), "cancel");
	adw_alert_dialog_set_close_response(ADW_ALERT_DIALOG(d), "cancel");
	g_signal_connect(d, "response", G_CALLBACK(on_apply_response), pg);
	adw_dialog_present(d, pg->root);
}

static void
on_rebuild_response(AdwAlertDialog *d, const char *response, gpointer data)
{
	struct page *pg = data;

	if (!g_strcmp0(response, "rebuild") && !pg->running)
		run_root(pg, "mkinitcpio -P", NULL);
}

static void
on_rebuild(GtkButton *btn, gpointer data)
{
	struct page *pg = data;
	AdwDialog *d;

	if (pg->running)
		return;
	d = adw_alert_dialog_new("Rebuild the initramfs?",
				 "mkinitcpio -P rebuilds every preset, so the theme in "
				 "plymouthd.conf shows at the next boot. It takes about a minute "
				 "and sudo asks for your password first.");
	adw_alert_dialog_add_responses(ADW_ALERT_DIALOG(d), "cancel", "_Cancel", "rebuild",
				       "_Rebuild", NULL);
	adw_alert_dialog_set_response_appearance(ADW_ALERT_DIALOG(d), "rebuild",
						 ADW_RESPONSE_SUGGESTED);
	adw_alert_dialog_set_default_response(ADW_ALERT_DIALOG(d), "cancel");
	adw_alert_dialog_set_close_response(ADW_ALERT_DIALOG(d), "cancel");
	g_signal_connect(d, "response", G_CALLBACK(on_rebuild_response), pg);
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
	const char *id = g_object_get_data(G_OBJECT(check), "ps-id");

	if (pg->syncing || !gtk_check_button_get_active(check))
		return;
	g_free(pg->chosen);
	pg->chosen = g_strcmp0(id, pg->current) ? g_strdup(id) : NULL;
	show_big_preview(pg);
	update_bar(pg);
}

static GtkWidget *
theme_row_new(struct page *pg, const struct ply_theme *t)
{
	GtkWidget *row = adw_action_row_new(), *check = gtk_check_button_new(), *thumb;
	g_autofree char *sub = NULL;

	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), t->name);
	adw_preferences_row_set_use_markup(ADW_PREFERENCES_ROW(row), FALSE);
	if (t->description && g_strcmp0(t->name, t->id))
		sub = g_strdup_printf("%s · %s", t->id, t->description);
	else
		sub = g_strdup(t->description ? t->description : t->id);
	adw_action_row_set_subtitle(ADW_ACTION_ROW(row), sub);
	adw_action_row_set_subtitle_lines(ADW_ACTION_ROW(row), 2);

	gtk_widget_set_valign(check, GTK_ALIGN_CENTER);
	if (pg->radio_lead)
		gtk_check_button_set_group(GTK_CHECK_BUTTON(check),
					   GTK_CHECK_BUTTON(pg->radio_lead));
	else
		pg->radio_lead = check;
	g_object_set_data_full(G_OBJECT(check), "ps-id", g_strdup(t->id), g_free);
	g_signal_connect(check, "toggled", G_CALLBACK(on_theme_toggled), pg);
	adw_action_row_add_prefix(ADW_ACTION_ROW(row), check);
	adw_action_row_set_activatable_widget(ADW_ACTION_ROW(row), check);

	thumb = preview_new(THUMB_W, THUMB_H, FALSE);
	preview_show(thumb, t, FALSE);
	adw_action_row_add_suffix(ADW_ACTION_ROW(row), thumb);

	if (!g_strcmp0(t->id, pg->current)) {
		GtkWidget *badge = gtk_label_new("In use");

		gtk_widget_add_css_class(badge, "ply-badge");
		gtk_widget_set_valign(badge, GTK_ALIGN_CENTER);
		adw_action_row_add_suffix(ADW_ACTION_ROW(row), badge);
	}
	if (!g_strcmp0(t->id, shown_id(pg)))
		gtk_check_button_set_active(GTK_CHECK_BUTTON(check), TRUE);
	return row;
}

static void
fill_themes(struct page *pg)
{
	size_t i;

	for (i = 0; i < pg->rows->len; i++)
		adw_preferences_group_remove(ADW_PREFERENCES_GROUP(pg->themes_group),
					     g_ptr_array_index(pg->rows, i));
	g_ptr_array_set_size(pg->rows, 0);
	pg->radio_lead = NULL;

	pg->syncing = TRUE;
	for (i = 0; i < pg->themes.n; i++) {
		GtkWidget *row = theme_row_new(pg, &pg->themes.v[i]);

		adw_preferences_group_add(ADW_PREFERENCES_GROUP(pg->themes_group), row);
		g_ptr_array_add(pg->rows, row);
	}
	pg->syncing = FALSE;
	gtk_widget_set_visible(pg->empty_row, pg->themes.n == 0);
	gtk_widget_set_visible(pg->missing_row,
			       pg->current && pg->themes.n && !theme_by_id(pg, pg->current));
	if (pg->current) {
		g_autofree char *t = g_strdup_printf("%s is set but not installed", pg->current);

		adw_preferences_row_set_title(ADW_PREFERENCES_ROW(pg->missing_row), t);
	}
}

/* --- boot setup ------------------------------------------------------------------ */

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
	int hook = ply_hook_enabled(pg->mk_conf, pg->mk_conf_d);
	int pending = ply_rebuild_pending(pg->conf, pg->boot_dir);
	g_autofree char *cmdline = NULL;

	if (hook == 1)
		set_status(pg->hook_row, TRUE, "The plymouth hook is in the initramfs",
			   "HOOKS in mkinitcpio.conf has plymouth");
	else if (hook == 0)
		set_status(pg->hook_row, FALSE, "The plymouth hook is not in the initramfs",
			   "Add plymouth to HOOKS in /etc/mkinitcpio.conf, right after udev, or "
			   "no theme shows at boot");
	else
		set_status(pg->hook_row, FALSE, "Couldn't read HOOKS",
			   "/etc/mkinitcpio.conf is missing or sets no HOOKS");

	if (g_file_get_contents(pg->cmdline, &cmdline, NULL, NULL) &&
	    !ply_cmdline_has_splash(cmdline))
		set_status(pg->splash_row, FALSE, "No splash on the kernel command line",
			   "Without it plymouth shows the plain details screen instead of the "
			   "theme. Add splash to GRUB_CMDLINE_LINUX_DEFAULT in /etc/default/grub");
	else
		set_status(pg->splash_row, TRUE, "The kernel command line asks for the splash",
			   NULL);
	gtk_widget_set_visible(pg->splash_row, cmdline != NULL);

	gtk_widget_set_visible(pg->pending_row, pending == 1);
	if (pending == 1)
		set_status(pg->pending_row, FALSE, "The initramfs is older than the theme setting",
			   "The next boot shows the splash from before the last change");
}

/* --- loading --------------------------------------------------------------------- */

static void
reload(struct page *pg)
{
	ply_themes_free(&pg->themes);
	ply_themes_load(&pg->themes, pg->themes_dir);
	g_free(pg->current);
	pg->current = ply_current_theme(pg->conf, pg->defaults);
	if (pg->chosen && (!theme_by_id(pg, pg->chosen) || !g_strcmp0(pg->chosen, pg->current)))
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

	/* plymouth-set-default-theme rewrites the file in a few steps; wait for the last one */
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
	ply_themes_free(&pg->themes);
	g_ptr_array_unref(pg->rows);
	g_free(pg->themes_dir);
	g_free(pg->conf);
	g_free(pg->defaults);
	g_free(pg->mk_conf);
	g_free(pg->mk_conf_d);
	g_free(pg->boot_dir);
	g_free(pg->cmdline);
	g_free(pg->current);
	g_free(pg->chosen);
	g_free(pg);
}

GtkWidget *
page_plymouth_new(void)
{
	struct page *pg = g_new0(struct page, 1);
	GtkWidget *prefs, *hero, *setup, *row;
	g_autoptr(GFile) conf_file = NULL;

	pg->cancel = g_cancellable_new();
	pg->rows = g_ptr_array_new();
	pg->themes_dir = sys_path(PLY_THEMES_DIR);
	pg->conf = sys_path(PLY_CONF);
	pg->defaults = sys_path(PLY_DEFAULTS);
	pg->mk_conf = sys_path(PLY_MKINITCPIO_CONF);
	pg->mk_conf_d = sys_path(PLY_MKINITCPIO_CONF_D);
	pg->boot_dir = sys_path(PLY_BOOT_DIR);
	pg->cmdline = sys_path("/proc/cmdline");

	pg->root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	g_object_set_data_full(G_OBJECT(pg->root), "ps-page", pg, page_free);

	prefs = adw_preferences_page_new();
	gtk_widget_set_vexpand(prefs, TRUE);

	hero = adw_preferences_group_new();
	adw_preferences_group_add(ADW_PREFERENCES_GROUP(hero), hero_new(pg));

	pg->themes_group = adw_preferences_group_new();
	adw_preferences_group_set_title(ADW_PREFERENCES_GROUP(pg->themes_group), "Theme");
	adw_preferences_group_set_description(ADW_PREFERENCES_GROUP(pg->themes_group),
					      "Shown while phyOS boots and while it asks for the "
					      "disk password. The previews are a sketch made from "
					      "each theme's images.");
	pg->empty_row = row = adw_action_row_new();
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), "No plymouth themes installed");
	adw_action_row_set_subtitle(ADW_ACTION_ROW(row), PLY_THEMES_DIR " has no themes");
	adw_preferences_group_add(ADW_PREFERENCES_GROUP(pg->themes_group), row);
	pg->missing_row = row = adw_action_row_new();
	adw_action_row_set_subtitle(ADW_ACTION_ROW(row),
				    "plymouthd.conf names a theme that isn't in the themes folder. "
				    "Pick one below.");
	adw_action_row_add_prefix(ADW_ACTION_ROW(row),
				  gtk_image_new_from_icon_name("dialog-warning-symbolic"));
	adw_preferences_group_add(ADW_PREFERENCES_GROUP(pg->themes_group), row);

	setup = adw_preferences_group_new();
	adw_preferences_group_set_title(ADW_PREFERENCES_GROUP(setup), "Boot setup");
	pg->hook_row = status_row_new();
	pg->splash_row = status_row_new();
	pg->pending_row = status_row_new();
	pg->rebuild_btn = gtk_button_new_with_mnemonic("Re_build…");
	gtk_widget_set_valign(pg->rebuild_btn, GTK_ALIGN_CENTER);
	g_signal_connect(pg->rebuild_btn, "clicked", G_CALLBACK(on_rebuild), pg);
	adw_action_row_add_suffix(ADW_ACTION_ROW(pg->pending_row), pg->rebuild_btn);
	adw_preferences_group_add(ADW_PREFERENCES_GROUP(setup), pg->pending_row);
	adw_preferences_group_add(ADW_PREFERENCES_GROUP(setup), pg->hook_row);
	adw_preferences_group_add(ADW_PREFERENCES_GROUP(setup), pg->splash_row);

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
