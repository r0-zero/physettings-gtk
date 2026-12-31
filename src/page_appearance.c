/*
 * page_appearance — wallpaper, rofi colors and the power menu. It replaces the old
 * physettings Options tab.
 *
 * Power menu: "Menu" picks what pOS-powermenu opens (POWERMENU_ENGINE in phyos.conf): the
 * GTK menu, phyos-powermenu, or rofi. The rofi rows (layout type, style) show for rofi; the
 * GTK rows (sleep tile, countdown) show for GTK and are keys in
 * ~/.config/phyos/powermenu/powermenu.conf, changed in place (powermenu_conf.h). Ask before
 * shutting down is POWERMENU_CONFIRM, which both menus read.
 *
 * Every choice here takes effect at once, like the old tab: the wallpaper goes through
 * pOS-setbg (which also updates the lock screen), the rofi color scheme is the
 * ~/.config/rofi/colors.rasi link, and the power menu settings are lines in phyos.conf that
 * pOS-powermenu reads each time it opens. Nothing needs restarting, so there is no apply bar.
 *
 * Wallpaper thumbnails are decoded in worker threads at thumbnail size, so a folder of large
 * images does not hold up the window.
 */
#include "page_appearance.h"

#include <adwaita.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "appearance.h"
#include "conffile.h"
#include "powermenu_conf.h"
#include "window.h"

#define SELF_WRITE_US (1500 * G_USEC_PER_SEC / 1000)
#define MAX_THUMBS 48
#define THUMB_W 160
#define THUMB_H 90
#define PREVIEW_W 384
#define PREVIEW_H 216
#define MAX_SWATCHES 6

struct page {
	GtkWidget *root;
	GCancellable *cancel;

	/* wallpaper */
	GtkWidget *preview;
	GtkWidget *wall_row;
	GtkWidget *flow;
	GtkWidget *flow_empty;
	char *wall_link;
	char *wall_cur;

	/* rofi */
	GtkWidget *rofi_row;
	GtkWidget *swatch;
	char **rofi_names;      /* names behind the combo items, after rofi_offset */
	guint rofi_offset;      /* 1 when the first item is "Custom" or "Not set" */
	char *rofi_link;
	struct rasi_color colors[MAX_SWATCHES];
	size_t ncolors;

	/* power menu */
	GtkWidget *engine_row;
	GtkWidget *type_row;
	GtkWidget *style_row;
	GtkWidget *sleep_row;
	GtkWidget *countdown_row;
	GtkWidget *confirm_row;
	char *pm_path;          /* powermenu.conf of the GTK menu */
	char **types;
	char **styles;
	struct phyconf conf;
	gboolean conf_ok;
	GFileMonitor *conf_monitor;
	gint64 saved_at;
	guint reload_id;
	guint sync_id;

	char *cfgdir;
	gboolean syncing;
};

/* "type-2" -> "Type 2", "onedark" -> "Onedark" */
static char *
pretty(const char *name)
{
	char *s = g_strdup(name), *p;

	for (p = s; *p; p++)
		if (*p == '-' || *p == '_')
			*p = ' ';
	if (*s)
		*s = g_ascii_toupper(*s);
	return s;
}

static GtkStringList *
pretty_list(char *const *names)
{
	GtkStringList *list = gtk_string_list_new(NULL);
	size_t i;

	for (i = 0; names && names[i]; i++) {
		g_autofree char *p = pretty(names[i]);

		gtk_string_list_append(list, p);
	}
	return list;
}

/* --- image loading ---------------------------------------------------------- */

struct load_job {
	char *path;
	int w, h;
};

static void
load_job_free(gpointer data)
{
	struct load_job *j = data;

	g_free(j->path);
	g_free(j);
}

static void
load_thread(GTask *task, gpointer source, gpointer data, GCancellable *cancel)
{
	struct load_job *j = data;
	GError *err = NULL;
	GdkPixbuf *pb;

	if (g_cancellable_is_cancelled(cancel)) {
		g_task_return_new_error(task, G_IO_ERROR, G_IO_ERROR_CANCELLED, "cancelled");
		return;
	}
	pb = gdk_pixbuf_new_from_file_at_scale(j->path, j->w, j->h, TRUE, &err);
	if (pb)
		g_task_return_pointer(task, pb, g_object_unref);
	else
		g_task_return_error(task, err);
}

static void
load_done(GObject *source, GAsyncResult *res, gpointer data)
{
	GtkPicture *pic = GTK_PICTURE(source);
	g_autoptr(GdkPixbuf) pb = g_task_propagate_pointer(G_TASK(res), NULL);
	g_autoptr(GdkTexture) tex = NULL;

	if (!pb)
		return;
	G_GNUC_BEGIN_IGNORE_DEPRECATIONS
	tex = gdk_texture_new_for_pixbuf(pb);
	G_GNUC_END_IGNORE_DEPRECATIONS
	gtk_picture_set_paintable(pic, GDK_PAINTABLE(tex));
}

/* loads path into pic, scaled to fit w x h, without blocking; the task keeps pic alive */
static void
load_picture(struct page *pg, GtkWidget *pic, const char *path, int w, int h)
{
	struct load_job *j = g_new0(struct load_job, 1);
	g_autoptr(GTask) task = g_task_new(pic, pg->cancel, load_done, NULL);

	j->path = g_strdup(path);
	j->w = w;
	j->h = h;
	g_task_set_task_data(task, j, load_job_free);
	g_task_run_in_thread(task, load_thread);
}

/* --- wallpaper --------------------------------------------------------------- */

static void
mark_current_thumb(struct page *pg)
{
	GtkWidget *child;

	for (child = gtk_widget_get_first_child(pg->flow); child;
	     child = gtk_widget_get_next_sibling(child)) {
		const char *p = g_object_get_data(G_OBJECT(child), "ps-path");

		if (g_strcmp0(p, pg->wall_cur) == 0)
			gtk_widget_add_css_class(child, "current");
		else
			gtk_widget_remove_css_class(child, "current");
	}
}

static void
show_wallpaper(struct page *pg)
{
	g_free(pg->wall_cur);
	pg->wall_cur = wallpaper_current(pg->wall_link);
	if (pg->wall_cur) {
		g_autofree char *base = g_path_get_basename(pg->wall_cur);

		adw_preferences_row_set_title(ADW_PREFERENCES_ROW(pg->wall_row), base);
		adw_action_row_set_subtitle(ADW_ACTION_ROW(pg->wall_row), pg->wall_cur);
		load_picture(pg, pg->preview, pg->wall_cur, PREVIEW_W * 2, PREVIEW_H * 2);
	} else {
		adw_preferences_row_set_title(ADW_PREFERENCES_ROW(pg->wall_row),
					      "No wallpaper set");
		adw_action_row_set_subtitle(ADW_ACTION_ROW(pg->wall_row),
					    "pOS-setbg falls back to the phyOS wallpaper");
		gtk_picture_set_paintable(GTK_PICTURE(pg->preview), NULL);
	}
	mark_current_thumb(pg);
}

static char *
find_setbg(void)
{
	char *p = g_find_program_in_path("pOS-setbg");

	if (!p && g_file_test("/usr/share/phyos/util-scripts/pOS-setbg", G_FILE_TEST_IS_EXECUTABLE))
		p = g_strdup("/usr/share/phyos/util-scripts/pOS-setbg");
	return p;
}

static void
setbg_done(GObject *source, GAsyncResult *res, gpointer data)
{
	struct page *pg = data;
	g_autoptr(GError) err = NULL;
	gboolean ok = g_subprocess_wait_check_finish(G_SUBPROCESS(source), res, &err);

	if (g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED))
		return;
	show_wallpaper(pg);
	ps_toast(pg->root, ok ? "Wallpaper changed" : "pOS-setbg couldn't set the wallpaper");
}

static void
set_wallpaper(struct page *pg, const char *path)
{
	g_autofree char *setbg = find_setbg();
	g_autoptr(GSubprocess) proc = NULL;
	g_autoptr(GError) err = NULL;

	if (!setbg) {
		ps_toast(pg->root, "pOS-setbg isn't installed, so the wallpaper can't be changed");
		return;
	}
	proc = g_subprocess_new(G_SUBPROCESS_FLAGS_STDOUT_SILENCE |
				G_SUBPROCESS_FLAGS_STDERR_SILENCE, &err, setbg, path, NULL);
	if (!proc) {
		ps_toast(pg->root, "Couldn't start pOS-setbg");
		return;
	}
	/* show the choice now; setbg_done reads the link again once pOS-setbg is done */
	load_picture(pg, pg->preview, path, PREVIEW_W * 2, PREVIEW_H * 2);
	g_subprocess_wait_check_async(proc, pg->cancel, setbg_done, pg);
}

static void
on_thumb_activated(GtkFlowBox *box, GtkFlowBoxChild *child, gpointer data)
{
	const char *path = g_object_get_data(G_OBJECT(child), "ps-path");

	if (path)
		set_wallpaper(data, path);
}

static GtkWidget *
thumb_new(struct page *pg, const char *path)
{
	GtkWidget *child = gtk_flow_box_child_new(), *pic = gtk_picture_new();
	g_autofree char *base = g_path_get_basename(path);

	gtk_picture_set_content_fit(GTK_PICTURE(pic), GTK_CONTENT_FIT_COVER);
	gtk_picture_set_can_shrink(GTK_PICTURE(pic), TRUE);
	gtk_widget_set_size_request(pic, THUMB_W, THUMB_H);
	gtk_widget_set_overflow(pic, GTK_OVERFLOW_HIDDEN);
	gtk_widget_add_css_class(pic, "wallpaper-thumb-picture");
	gtk_flow_box_child_set_child(GTK_FLOW_BOX_CHILD(child), pic);
	gtk_widget_add_css_class(child, "wallpaper-thumb");
	gtk_widget_set_tooltip_text(child, base);
	g_object_set_data_full(G_OBJECT(child), "ps-path", g_strdup(path), g_free);
	load_picture(pg, pic, path, THUMB_W, THUMB_H);
	return child;
}

/* the folders whose images are offered: phyOS's own, then the user's pictures */
static void
fill_thumbs(struct page *pg)
{
	const char *pics = g_get_user_special_dir(G_USER_DIRECTORY_PICTURES);
	g_autofree char *pics_walls = pics ? g_build_filename(pics, "wallpapers", NULL) : NULL;
	g_autofree char *data_walls = g_build_filename(g_get_user_data_dir(), "wallpapers", NULL);
	const char *dirs[] = { "/usr/share/wallpapers", "/usr/share/backgrounds", data_walls,
			       pics_walls, pics };
	g_autoptr(GHashTable) seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	size_t i, j, n = 0;

	for (i = 0; i < G_N_ELEMENTS(dirs) && n < MAX_THUMBS; i++) {
		char **list;

		if (!dirs[i])
			continue;
		list = wallpaper_list(dirs[i]);
		for (j = 0; list[j] && n < MAX_THUMBS; j++) {
			char *real = realpath(list[j], NULL);

			if (!real || g_hash_table_contains(seen, real)) {
				free(real);
				continue;
			}
			g_hash_table_add(seen, g_strdup(real));
			gtk_flow_box_append(GTK_FLOW_BOX(pg->flow), thumb_new(pg, real));
			free(real);
			n++;
		}
		strv_free(list);
	}
	gtk_widget_set_visible(pg->flow, n > 0);
	gtk_widget_set_visible(pg->flow_empty, n == 0);
}

static void
file_chosen(GObject *source, GAsyncResult *res, gpointer data)
{
	struct page *pg = data;
	g_autoptr(GFile) f = gtk_file_dialog_open_finish(GTK_FILE_DIALOG(source), res, NULL);
	g_autofree char *path = f ? g_file_get_path(f) : NULL;

	if (!path)
		return;
	if (!is_wallpaper_name(path)) {
		ps_toast(pg->root, "Pick a .jpg or .png image");
		return;
	}
	set_wallpaper(pg, path);
}

static void
on_choose(GtkWidget *w, gpointer data)
{
	struct page *pg = data;
	g_autoptr(GtkFileDialog) dlg = gtk_file_dialog_new();
	g_autoptr(GtkFileFilter) filter = gtk_file_filter_new();
	g_autoptr(GListStore) filters = g_list_store_new(GTK_TYPE_FILE_FILTER);
	const char *pics = g_get_user_special_dir(G_USER_DIRECTORY_PICTURES);
	GtkRoot *root = gtk_widget_get_root(pg->root);

	gtk_file_dialog_set_title(dlg, "Choose a wallpaper");
	gtk_file_filter_set_name(filter, "Images (jpg, png)");
	gtk_file_filter_add_suffix(filter, "jpg");
	gtk_file_filter_add_suffix(filter, "jpeg");
	gtk_file_filter_add_suffix(filter, "png");
	g_list_store_append(filters, filter);
	gtk_file_dialog_set_filters(dlg, G_LIST_MODEL(filters));
	gtk_file_dialog_set_default_filter(dlg, filter);
	if (pics) {
		g_autoptr(GFile) dir = g_file_new_for_path(pics);

		gtk_file_dialog_set_initial_folder(dlg, dir);
	}
	gtk_file_dialog_open(dlg, GTK_IS_WINDOW(root) ? GTK_WINDOW(root) : NULL, pg->cancel,
			     file_chosen, pg);
}

/* --- rofi colors --------------------------------------------------------------- */

static void
draw_swatch(GtkDrawingArea *area, cairo_t *cr, int w, int h, gpointer data)
{
	struct page *pg = data;
	double size = h, gap = 4, x;
	size_t i;

	if (pg->ncolors == 0)
		return;
	x = w - (size * (double)pg->ncolors + gap * (double)(pg->ncolors - 1));
	for (i = 0; i < pg->ncolors; i++, x += size + gap) {
		unsigned c = pg->colors[i].rgba;
		double r = 4;

		cairo_new_sub_path(cr);
		cairo_arc(cr, x + size - r, r, r, -G_PI / 2, 0);
		cairo_arc(cr, x + size - r, size - r, r, 0, G_PI / 2);
		cairo_arc(cr, x + r, size - r, r, G_PI / 2, G_PI);
		cairo_arc(cr, x + r, r, r, G_PI, 3 * G_PI / 2);
		cairo_close_path(cr);
		cairo_set_source_rgba(cr, (c >> 24 & 0xff) / 255.0, (c >> 16 & 0xff) / 255.0,
				      (c >> 8 & 0xff) / 255.0, 1.0);
		cairo_fill_preserve(cr);
		cairo_set_source_rgba(cr, 1, 1, 1, 0.18);
		cairo_set_line_width(cr, 1);
		cairo_stroke(cr);
	}
}

static void
update_swatch(struct page *pg, const char *name)
{
	pg->ncolors = 0;
	if (name) {
		g_autofree char *rel = g_strdup_printf("rofi/colors/%s.rasi", name);
		g_autofree char *file = g_build_filename(pg->cfgdir, rel, NULL);

		pg->ncolors = rasi_colors(file, pg->colors, MAX_SWATCHES);
	} else if (pg->rofi_link) {
		pg->ncolors = rasi_colors(pg->rofi_link, pg->colors, MAX_SWATCHES);
	}
	gtk_widget_set_size_request(pg->swatch, pg->ncolors ? (int)pg->ncolors * 22 : 0, 18);
	gtk_widget_queue_draw(pg->swatch);
}

static void
sync_rofi(struct page *pg)
{
	g_autofree char *cur = NULL;
	g_autoptr(GtkStringList) list = NULL;
	struct stat st;
	int idx;

	strv_free(pg->rofi_names);
	pg->rofi_names = rofi_colors(pg->cfgdir);
	cur = pg->rofi_link ? rofi_color_current(pg->rofi_link, pg->cfgdir) : NULL;
	list = pretty_list(pg->rofi_names);
	idx = strv_index(pg->rofi_names, cur);
	pg->rofi_offset = 0;
	if (idx < 0) {
		gboolean exists = pg->rofi_link && lstat(pg->rofi_link, &st) == 0;
		const char *first[] = { exists ? "Custom" : "Not set", NULL };

		gtk_string_list_splice(list, 0, 0, first);
		pg->rofi_offset = 1;
		idx = -1;
	}
	pg->syncing = TRUE;
	adw_combo_row_set_model(ADW_COMBO_ROW(pg->rofi_row), G_LIST_MODEL(list));
	adw_combo_row_set_selected(ADW_COMBO_ROW(pg->rofi_row),
				   (guint)(idx + (int)pg->rofi_offset));
	pg->syncing = FALSE;
	gtk_widget_set_sensitive(pg->rofi_row, strv_len(pg->rofi_names) > 0);
	if (strv_len(pg->rofi_names) == 0)
		adw_action_row_set_subtitle(ADW_ACTION_ROW(pg->rofi_row),
					    "No color schemes found in rofi/colors");
	update_swatch(pg, cur);
}

static void
on_rofi(GObject *row, GParamSpec *pspec, gpointer data)
{
	struct page *pg = data;
	guint sel = adw_combo_row_get_selected(ADW_COMBO_ROW(row));
	const char *name;

	if (pg->syncing || sel == GTK_INVALID_LIST_POSITION || sel < pg->rofi_offset)
		return;
	name = pg->rofi_names[sel - pg->rofi_offset];
	if (rofi_color_set(pg->rofi_link, pg->cfgdir, name) != 0) {
		g_autofree char *msg = g_strdup_printf("Couldn't change the rofi colors: %s",
						       g_strerror(errno));

		ps_toast(pg->root, msg);
		sync_rofi(pg);
		return;
	}
	if (pg->rofi_offset) {
		/* drop "Custom" / "Not set" now that a scheme is chosen */
		sync_rofi(pg);
	} else {
		update_swatch(pg, name);
	}
	ps_toast(pg->root, "Rofi colors changed");
}

/* --- power menu ----------------------------------------------------------------- */

static char *
conf_get(struct page *pg, const char *key, const char *fallback)
{
	char *v = pg->conf_ok ? phyconf_get(&pg->conf, key) : NULL;

	if (!v || !*v) {
		g_free(v);
		return g_strdup(fallback);
	}
	return v;
}

/* fills combo with names, putting cur first when it is not one of them, and selects cur */
static void
fill_combo(GtkWidget *row, char ***names, const char *cur)
{
	g_autoptr(GtkStringList) list = NULL;
	int idx = strv_index(*names, cur);

	if (idx < 0 && cur && *cur) {
		size_t n = strv_len(*names);
		char **v = malloc((n + 2) * sizeof(*v));

		if (!v)
			abort();
		v[0] = strdup(cur);
		memcpy(v + 1, *names, (n + 1) * sizeof(*v));
		free(*names);   /* the strings moved to v */
		*names = v;
		idx = 0;
	}
	list = pretty_list(*names);
	adw_combo_row_set_model(ADW_COMBO_ROW(row), G_LIST_MODEL(list));
	adw_combo_row_set_selected(ADW_COMBO_ROW(row), idx < 0 ? 0 : (guint)idx);
}

static void sync_gtk_menu(struct page *pg);

static void
sync_power(struct page *pg)
{
	g_autofree char *type = conf_get(pg, PHYCONF_POWERMENU_TYPE, "Default");
	g_autofree char *style = conf_get(pg, PHYCONF_POWERMENU_STYLE, NULL);
	g_autofree char *confirm = conf_get(pg, PHYCONF_POWERMENU_CONFIRM, "false");
	gboolean is_default = !strcmp(type, "Default");

	pg->syncing = TRUE;
	strv_free(pg->types);
	pg->types = powermenu_types(pg->cfgdir);
	fill_combo(pg->type_row, &pg->types, type);

	strv_free(pg->styles);
	pg->styles = powermenu_styles(pg->cfgdir, type);
	if (is_default) {
		g_autoptr(GtkStringList) none = gtk_string_list_new(
			(const char *const[]){ "Not used", NULL });

		adw_combo_row_set_model(ADW_COMBO_ROW(pg->style_row), G_LIST_MODEL(none));
	} else {
		fill_combo(pg->style_row, &pg->styles, style);
	}
	adw_switch_row_set_active(ADW_SWITCH_ROW(pg->confirm_row), !strcmp(confirm, "true"));
	pg->syncing = FALSE;

	gtk_widget_set_sensitive(pg->type_row, pg->conf_ok);
	gtk_widget_set_sensitive(pg->style_row, pg->conf_ok && !is_default &&
						strv_len(pg->styles) > 0);
	gtk_widget_set_sensitive(pg->confirm_row, pg->conf_ok);
	sync_gtk_menu(pg);
}

static gboolean
sync_idle(gpointer data)
{
	struct page *pg = data;

	pg->sync_id = 0;
	sync_power(pg);
	return G_SOURCE_REMOVE;
}

/*
 * sync_power gives the layout and style rows new models. A row's handler runs while that
 * row's dropdown is still emitting the selection change, and replacing its model there frees
 * the selection the dropdown is still using (the crash on picking a layout). So the handlers
 * only queue the sync, and it runs once the emission is over.
 */
static void
queue_sync(struct page *pg)
{
	if (!pg->sync_id)
		pg->sync_id = g_idle_add(sync_idle, pg);
}

/* reads phyos.conf again; the caller syncs the rows */
static void
read_conf(struct page *pg)
{
	g_autofree char *path = NULL;

	if (pg->conf_ok)
		phyconf_free(&pg->conf);
	pg->conf_ok = FALSE;
	path = phyconf_default_path();
	if (path && phyconf_load(&pg->conf, path) == 0) {
		pg->conf_ok = TRUE;
	} else if (path) {
		g_autofree char *msg = g_strdup_printf("Can't read phyos.conf: %s",
						       g_strerror(errno));

		ps_toast(pg->root, msg);
	}
}

static void
load_conf(struct page *pg)
{
	read_conf(pg);
	sync_power(pg);
}

/* sets key and saves phyos.conf at once; on failure the file is read again */
static gboolean
save_key(struct page *pg, const char *key, const char *value)
{
	if (!pg->conf_ok)
		return FALSE;
	pg->saved_at = g_get_monotonic_time();
	if (phyconf_set(&pg->conf, key, value) != 0 || phyconf_save(&pg->conf) != 0) {
		g_autofree char *msg = g_strdup_printf("Couldn't save phyos.conf: %s",
						       g_strerror(errno));

		ps_toast(pg->root, msg);
		read_conf(pg);
		queue_sync(pg);
		return FALSE;
	}
	return TRUE;
}

static void
on_type(GObject *row, GParamSpec *pspec, gpointer data)
{
	struct page *pg = data;
	guint sel = adw_combo_row_get_selected(ADW_COMBO_ROW(row));
	const char *type;
	g_autofree char *style = NULL;
	char **styles;

	/* while a sync is queued the rows still show the old lists: wait for it */
	if (pg->syncing || pg->sync_id || sel == GTK_INVALID_LIST_POSITION ||
	    sel >= strv_len(pg->types))
		return;
	type = pg->types[sel];
	/*
	 * a combo row can report its selection again after sync_power gave it a new model;
	 * saving and syncing on that report would start over, so only a real change is saved
	 */
	{
		g_autofree char *cur = conf_get(pg, PHYCONF_POWERMENU_TYPE, "Default");

		if (!strcmp(cur, type))
			return;
	}
	if (!save_key(pg, PHYCONF_POWERMENU_TYPE, type))
		return;
	/* each type has its own styles: keep the style if the new one has it, or take its first */
	styles = powermenu_styles(pg->cfgdir, type);
	style = conf_get(pg, PHYCONF_POWERMENU_STYLE, NULL);
	if (styles[0] && strv_index(styles, style) < 0)
		save_key(pg, PHYCONF_POWERMENU_STYLE, styles[0]);
	strv_free(styles);
	queue_sync(pg);
	ps_toast(pg->root, "Power menu changed");
}

static void
on_style(GObject *row, GParamSpec *pspec, gpointer data)
{
	struct page *pg = data;
	guint sel = adw_combo_row_get_selected(ADW_COMBO_ROW(row));

	if (pg->syncing || pg->sync_id || sel == GTK_INVALID_LIST_POSITION ||
	    sel >= strv_len(pg->styles))
		return;
	{
		/* only a real change, see on_type */
		g_autofree char *cur = conf_get(pg, PHYCONF_POWERMENU_STYLE, NULL);

		if (cur && !strcmp(cur, pg->styles[sel]))
			return;
	}
	if (save_key(pg, PHYCONF_POWERMENU_STYLE, pg->styles[sel]))
		ps_toast(pg->root, "Power menu changed");
}

static void
on_confirm(GObject *row, GParamSpec *pspec, gpointer data)
{
	struct page *pg = data;

	if (pg->syncing)
		return;
	save_key(pg, PHYCONF_POWERMENU_CONFIRM,
		 adw_switch_row_get_active(ADW_SWITCH_ROW(row)) ? "true" : "false");
	gtk_widget_set_sensitive(pg->countdown_row,
				 adw_switch_row_get_active(ADW_SWITCH_ROW(row)));
}

/* --- the GTK power menu (phyos-powermenu) ---------------------------------------- */

static gboolean
gtk_menu_installed(void)
{
	g_autofree char *prog = g_find_program_in_path("phyos-powermenu");

	return prog != NULL;
}

/* powermenu.conf as text, "" when there is none yet; the caller frees it */
static char *
pm_text(struct page *pg)
{
	char *t = pg->pm_path ? conffile_read(pg->pm_path) : NULL;

	return t ? t : conffile_xstrdup("");
}

/* sets key in powermenu.conf and saves it; FALSE (after a toast) when it can't be written */
static gboolean
pm_save(struct page *pg, const char *key, const char *value)
{
	g_autofree char *old = NULL, *text = NULL;

	if (!pg->pm_path)
		return FALSE;
	old = pm_text(pg);
	text = pmconf_set(old, key, value);
	if (conffile_save(pg->pm_path, text, NULL, 0644) != 0) {
		g_autofree char *msg = g_strdup_printf("Couldn't save powermenu.conf: %s",
						       g_strerror(errno));

		ps_toast(pg->root, msg);
		return FALSE;
	}
	return TRUE;
}

/* shows the rows of the menu pOS-powermenu opens, and the GTK menu's settings */
static void
sync_gtk_menu(struct page *pg)
{
	g_autofree char *engine = conf_get(pg, PHYCONF_POWERMENU_ENGINE, NULL);
	g_autofree char *text = pm_text(pg);
	g_autofree char *actions = pmconf_get(text, "actions");
	g_autofree char *count = pmconf_get(text, "countdown");
	gboolean installed = gtk_menu_installed();
	gboolean gtk = pmconf_engine_is_gtk(engine, installed);
	gboolean confirm = adw_switch_row_get_active(ADW_SWITCH_ROW(pg->confirm_row));

	pg->syncing = TRUE;
	adw_combo_row_set_selected(ADW_COMBO_ROW(pg->engine_row), gtk ? 0 : 1);
	adw_action_row_set_subtitle(ADW_ACTION_ROW(pg->engine_row),
				    gtk && !installed ? "phyos-powermenu isn't installed, so rofi opens"
						      : "");
	adw_switch_row_set_active(ADW_SWITCH_ROW(pg->sleep_row),
				  pmconf_has_action(actions ? actions : PMCONF_DEFAULT_ACTIONS,
						    "suspend"));
	adw_spin_row_set_value(ADW_SPIN_ROW(pg->countdown_row), count ? atoi(count) : 0);
	pg->syncing = FALSE;

	gtk_widget_set_visible(pg->type_row, !gtk);
	gtk_widget_set_visible(pg->style_row, !gtk);
	gtk_widget_set_visible(pg->sleep_row, gtk);
	gtk_widget_set_visible(pg->countdown_row, gtk);
	gtk_widget_set_sensitive(pg->engine_row, pg->conf_ok);
	gtk_widget_set_sensitive(pg->countdown_row, confirm);
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(pg->confirm_row),
				      gtk ? "Ask before shutting down, restarting or logging out"
					  : "Ask before shutting down or restarting");
}

static void
on_engine(GObject *row, GParamSpec *pspec, gpointer data)
{
	struct page *pg = data;
	guint sel = adw_combo_row_get_selected(ADW_COMBO_ROW(row));

	if (pg->syncing || pg->sync_id || sel == GTK_INVALID_LIST_POSITION)
		return;
	{
		/* only a real change, see on_type */
		g_autofree char *cur = conf_get(pg, PHYCONF_POWERMENU_ENGINE, NULL);

		if (cur && !strcmp(cur, sel == 0 ? "gtk" : "rofi"))
			return;
	}
	if (!save_key(pg, PHYCONF_POWERMENU_ENGINE, sel == 0 ? "gtk" : "rofi"))
		return;
	queue_sync(pg);
	ps_toast(pg->root, "Power menu changed");
}

static void
on_sleep(GObject *row, GParamSpec *pspec, gpointer data)
{
	struct page *pg = data;
	g_autofree char *text = NULL, *actions = NULL, *next = NULL;

	if (pg->syncing)
		return;
	text = pm_text(pg);
	actions = pmconf_get(text, "actions");
	next = pmconf_toggle_action(actions ? actions : PMCONF_DEFAULT_ACTIONS, "suspend",
				    adw_switch_row_get_active(ADW_SWITCH_ROW(row)));
	if (!pm_save(pg, "actions", next))
		sync_gtk_menu(pg);
}

static void
on_countdown(GObject *row, GParamSpec *pspec, gpointer data)
{
	struct page *pg = data;
	char v[16];

	if (pg->syncing)
		return;
	g_snprintf(v, sizeof v, "%d", (int)adw_spin_row_get_value(ADW_SPIN_ROW(row)));
	pm_save(pg, "countdown", v);
}

static void
on_try_menu(AdwActionRow *row, gpointer data)
{
	struct page *pg = data;
	g_autofree char *prog = g_find_program_in_path("pOS-powermenu");
	g_autoptr(GSubprocess) proc = NULL;

	if (!prog && g_file_test("/usr/share/phyos/util-scripts/pOS-powermenu",
				 G_FILE_TEST_IS_EXECUTABLE))
		prog = g_strdup("/usr/share/phyos/util-scripts/pOS-powermenu");
	if (prog)
		proc = g_subprocess_new(G_SUBPROCESS_FLAGS_STDOUT_SILENCE |
					G_SUBPROCESS_FLAGS_STDERR_SILENCE, NULL, prog, NULL);
	if (!proc)
		ps_toast(pg->root, "pOS-powermenu isn't installed");
}

static gboolean
reload_cb(gpointer data)
{
	struct page *pg = data;

	pg->reload_id = 0;
	load_conf(pg);
	return G_SOURCE_REMOVE;
}

static void
on_conf_changed(GFileMonitor *m, GFile *file, GFile *other, GFileMonitorEvent ev,
		gpointer data)
{
	struct page *pg = data;

	if (g_get_monotonic_time() - pg->saved_at < SELF_WRITE_US)
		return;
	if (ev != G_FILE_MONITOR_EVENT_CHANGES_DONE_HINT && ev != G_FILE_MONITOR_EVENT_CREATED &&
	    ev != G_FILE_MONITOR_EVENT_DELETED && ev != G_FILE_MONITOR_EVENT_RENAMED &&
	    ev != G_FILE_MONITOR_EVENT_MOVED_IN)
		return;
	if (!pg->reload_id)
		pg->reload_id = g_timeout_add(300, reload_cb, pg);
}

static void
watch_conf(struct page *pg)
{
	g_autofree char *path = phyconf_default_path();
	g_autoptr(GFile) f = NULL;

	if (!path)
		return;
	f = g_file_new_for_path(path);
	pg->conf_monitor = g_file_monitor_file(f, G_FILE_MONITOR_WATCH_MOVES, NULL, NULL);
	if (pg->conf_monitor)
		g_signal_connect(pg->conf_monitor, "changed", G_CALLBACK(on_conf_changed), pg);
}

/* the wallpaper and rofi links can change outside the app; read them when the page shows */
static void
on_map(GtkWidget *w, gpointer data)
{
	struct page *pg = data;
	g_autofree char *cur = wallpaper_current(pg->wall_link);

	if (g_strcmp0(cur, pg->wall_cur) != 0)
		show_wallpaper(pg);
	sync_rofi(pg);
}

/* --- building ------------------------------------------------------------------ */

static GtkWidget *
group_new(const char *title, const char *desc)
{
	GtkWidget *g = adw_preferences_group_new();

	if (title)
		adw_preferences_group_set_title(ADW_PREFERENCES_GROUP(g), title);
	if (desc)
		adw_preferences_group_set_description(ADW_PREFERENCES_GROUP(g), desc);
	return g;
}

#define ADD(group, row) adw_preferences_group_add(ADW_PREFERENCES_GROUP(group), (row))

static GtkWidget *
wallpaper_group(struct page *pg)
{
	GtkWidget *g = group_new("Wallpaper", "Set with pOS-setbg, which also updates the lock "
					      "screen"), *frame, *row, *btn;

	pg->preview = gtk_picture_new();
	gtk_picture_set_content_fit(GTK_PICTURE(pg->preview), GTK_CONTENT_FIT_COVER);
	gtk_picture_set_can_shrink(GTK_PICTURE(pg->preview), TRUE);
	gtk_widget_set_size_request(pg->preview, PREVIEW_W, PREVIEW_H);
	gtk_widget_set_overflow(pg->preview, GTK_OVERFLOW_HIDDEN);
	gtk_widget_add_css_class(pg->preview, "wallpaper-preview");
	frame = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_widget_set_halign(frame, GTK_ALIGN_CENTER);
	gtk_widget_set_margin_bottom(frame, 12);
	gtk_box_append(GTK_BOX(frame), pg->preview);

	pg->wall_row = row = adw_action_row_new();
	adw_action_row_add_prefix(ADW_ACTION_ROW(row),
				  gtk_image_new_from_icon_name("image-x-generic-symbolic"));
	btn = gtk_button_new_with_mnemonic("_Choose…");
	gtk_widget_set_valign(btn, GTK_ALIGN_CENTER);
	g_signal_connect(btn, "clicked", G_CALLBACK(on_choose), pg);
	adw_action_row_add_suffix(ADW_ACTION_ROW(row), btn);
	adw_action_row_set_subtitle_lines(ADW_ACTION_ROW(row), 1);

	pg->flow = gtk_flow_box_new();
	gtk_flow_box_set_selection_mode(GTK_FLOW_BOX(pg->flow), GTK_SELECTION_NONE);
	gtk_flow_box_set_homogeneous(GTK_FLOW_BOX(pg->flow), TRUE);
	gtk_flow_box_set_min_children_per_line(GTK_FLOW_BOX(pg->flow), 3);
	gtk_flow_box_set_max_children_per_line(GTK_FLOW_BOX(pg->flow), 6);
	gtk_flow_box_set_row_spacing(GTK_FLOW_BOX(pg->flow), 8);
	gtk_flow_box_set_column_spacing(GTK_FLOW_BOX(pg->flow), 8);
	gtk_flow_box_set_activate_on_single_click(GTK_FLOW_BOX(pg->flow), TRUE);
	gtk_widget_set_margin_top(pg->flow, 12);
	gtk_widget_add_css_class(pg->flow, "wallpaper-grid");
	g_signal_connect(pg->flow, "child-activated", G_CALLBACK(on_thumb_activated), pg);

	pg->flow_empty = gtk_label_new("No images in /usr/share/wallpapers or your Pictures "
				       "folder. Choose one from anywhere with Choose….");
	gtk_label_set_wrap(GTK_LABEL(pg->flow_empty), TRUE);
	gtk_label_set_xalign(GTK_LABEL(pg->flow_empty), 0);
	gtk_widget_set_margin_top(pg->flow_empty, 12);
	gtk_widget_add_css_class(pg->flow_empty, "dim-label-small");

	/* a group lists its rows first and other widgets after them */
	ADD(g, row);
	ADD(g, pg->flow);
	ADD(g, pg->flow_empty);
	g_object_set_data(G_OBJECT(g), "ps-preview", frame);
	return g;
}

static void
page_free(gpointer data)
{
	struct page *pg = data;

	g_cancellable_cancel(pg->cancel);
	g_clear_object(&pg->cancel);
	g_clear_handle_id(&pg->reload_id, g_source_remove);
	g_clear_handle_id(&pg->sync_id, g_source_remove);
	if (pg->conf_monitor)
		g_signal_handlers_disconnect_by_data(pg->conf_monitor, pg);
	g_clear_object(&pg->conf_monitor);
	if (pg->conf_ok)
		phyconf_free(&pg->conf);
	strv_free(pg->rofi_names);
	strv_free(pg->types);
	strv_free(pg->styles);
	free(pg->wall_link);
	free(pg->wall_cur);
	free(pg->rofi_link);
	free(pg->cfgdir);
	free(pg->pm_path);
	g_free(pg);
}

GtkWidget *
page_appearance_new(void)
{
	struct page *pg = g_new0(struct page, 1);
	GtkWidget *prefs, *wall, *preview_group, *rofi, *power, *row;

	pg->cancel = g_cancellable_new();
	pg->cfgdir = phyos_config_dir();
	pg->wall_link = wallpaper_link_path();
	pg->rofi_link = rofi_colors_link_path();
	pg->pm_path = pmconf_default_path();

	pg->root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	g_object_set_data_full(G_OBJECT(pg->root), "ps-page", pg, page_free);

	prefs = adw_preferences_page_new();
	gtk_widget_set_vexpand(prefs, TRUE);

	/* the preview gets a group of its own so it sits above the wallpaper rows */
	wall = wallpaper_group(pg);
	preview_group = group_new(NULL, NULL);
	ADD(preview_group, g_object_get_data(G_OBJECT(wall), "ps-preview"));

	rofi = group_new("Menus", "The colors of rofi: the app launcher, the power menu and the "
				  "other phyOS menus");
	pg->rofi_row = adw_combo_row_new();
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(pg->rofi_row), "Color scheme");
	pg->swatch = gtk_drawing_area_new();
	gtk_widget_set_valign(pg->swatch, GTK_ALIGN_CENTER);
	gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(pg->swatch), draw_swatch, pg, NULL);
	adw_action_row_add_suffix(ADW_ACTION_ROW(pg->rofi_row), pg->swatch);
	g_signal_connect(pg->rofi_row, "notify::selected", G_CALLBACK(on_rofi), pg);
	ADD(rofi, pg->rofi_row);

	power = group_new("Power menu", "Used the next time the menu opens");
	pg->engine_row = adw_combo_row_new();
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(pg->engine_row), "Menu");
	{
		g_autoptr(GtkStringList) engines = gtk_string_list_new(
			(const char *const[]){ "phyOS", "Rofi", NULL });

		adw_combo_row_set_model(ADW_COMBO_ROW(pg->engine_row), G_LIST_MODEL(engines));
	}
	g_signal_connect(pg->engine_row, "notify::selected", G_CALLBACK(on_engine), pg);

	pg->sleep_row = adw_switch_row_new();
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(pg->sleep_row), "Sleep tile");
	adw_action_row_set_subtitle(ADW_ACTION_ROW(pg->sleep_row), "Suspend to RAM");
	g_signal_connect(pg->sleep_row, "notify::active", G_CALLBACK(on_sleep), pg);
	pg->countdown_row = adw_spin_row_new_with_range(0, 60, 1);
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(pg->countdown_row), "Countdown");
	adw_action_row_set_subtitle(ADW_ACTION_ROW(pg->countdown_row),
				    "Seconds until the confirmation goes ahead by itself, 0 waits");
	g_signal_connect(pg->countdown_row, "notify::value", G_CALLBACK(on_countdown), pg);

	pg->type_row = adw_combo_row_new();
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(pg->type_row), "Layout");
	g_signal_connect(pg->type_row, "notify::selected", G_CALLBACK(on_type), pg);
	pg->style_row = adw_combo_row_new();
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(pg->style_row), "Style");
	g_signal_connect(pg->style_row, "notify::selected", G_CALLBACK(on_style), pg);
	pg->confirm_row = adw_switch_row_new();
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(pg->confirm_row),
				      "Ask before shutting down or restarting");
	g_signal_connect(pg->confirm_row, "notify::active", G_CALLBACK(on_confirm), pg);
	row = adw_action_row_new();
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), "Open the power menu");
	adw_action_row_set_subtitle(ADW_ACTION_ROW(row), "To see how it looks now");
	adw_action_row_add_suffix(ADW_ACTION_ROW(row),
				  gtk_image_new_from_icon_name("go-next-symbolic"));
	gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(row), TRUE);
	g_signal_connect(row, "activated", G_CALLBACK(on_try_menu), pg);
	ADD(power, pg->engine_row);
	ADD(power, pg->type_row);
	ADD(power, pg->style_row);
	ADD(power, pg->sleep_row);
	ADD(power, pg->confirm_row);
	ADD(power, pg->countdown_row);
	ADD(power, row);

	adw_preferences_page_add(ADW_PREFERENCES_PAGE(prefs), ADW_PREFERENCES_GROUP(preview_group));
	adw_preferences_page_add(ADW_PREFERENCES_PAGE(prefs), ADW_PREFERENCES_GROUP(wall));
	adw_preferences_page_add(ADW_PREFERENCES_PAGE(prefs), ADW_PREFERENCES_GROUP(rofi));
	adw_preferences_page_add(ADW_PREFERENCES_PAGE(prefs), ADW_PREFERENCES_GROUP(power));
	gtk_box_append(GTK_BOX(pg->root), prefs);

	fill_thumbs(pg);
	show_wallpaper(pg);
	sync_rofi(pg);
	load_conf(pg);
	watch_conf(pg);
	g_signal_connect(pg->root, "map", G_CALLBACK(on_map), pg);
	return pg->root;
}
