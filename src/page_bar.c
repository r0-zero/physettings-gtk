/*
 * page_bar — edits the dwmblocks layout that pdwm's bar shows.
 *
 * The page keeps a struct bar (see bar.h) as the working copy. Every edit changes that copy
 * and shows the apply bar; Apply writes the files and restarts dwmblocks (pdwmbar reloads
 * them by itself), Revert reloads them.
 * Rows are rebuilt from the model after a reorder or an on/off switch, and the row that moved
 * plays a short slide-in so the eye can follow it.
 *
 * With pdwmbar installed the page also sets the bar's font, size and height (see barfont.h).
 * Those go through the same apply bar; Apply writes them first, then the blocks.
 */
#include "page_bar.h"

#include <adwaita.h>
#include <errno.h>
#include <string.h>

#include "bar.h"
#include "barfont.h"
#include "conffile.h"
#include "fontlist.h"
#include "fonts.h"
#include "window.h"

#define LIVE_TIMEOUT_S 3
#define CHIP_MAX_CHARS 40
#define TAGS 5
#define BAR_FONT_DEFAULT "Monospace"
#define BAR_FONT_SAMPLE "1 2 3 4 5    CPU 12%  RAM 3.1G  Wed 22:30"

struct page {
	GtkWidget *root;
	GtkWidget *stack;       /* "list" or "empty" */
	GtkWidget *empty;
	GtkWidget *chips;       /* right side of the preview */
	GtkWidget *live_row;
	GtkWidget *notice_group;
	GtkWidget *active_group;
	GtkWidget *avail_group;
	GtkWidget *revealer;
	GtkWidget *apply_btn;
	GtkWidget *apply_sub;
	GPtrArray *rows;        /* every block row, to remove on rebuild */
	GPtrArray *notices;
	GHashTable *outputs;    /* block name -> first line of its output */
	GHashTable *chip_labels; /* block name -> GtkLabel in the preview */
	GCancellable *cancel;
	GFileMonitor *monitor;
	struct bar bar;
	gboolean loaded;
	gboolean changed;
	gboolean live;
	char *enter_name;       /* row to animate after the next rebuild */
	guint rebuild_id;
	guint reload_id;
	gint64 saved_at;        /* our own save, so its file events are not taken as edits */

	/* pdwmbar's font (see barfont.h), apart from the blocks */
	GtkWidget *font_group;
	GtkWidget *font_row;
	GtkWidget *font_size_row;
	GtkWidget *height_row;
	GtkWidget *font_sample;
	GtkStringList *font_list;
	struct barfont font_saved;
	int height_saved;
	gboolean font_syncing;
};

/* --- small helpers ------------------------------------------------------- */

static const struct {
	const char *key, *title;
} known_names[] = {
	{ "battery", "Battery" },       { "clock", "Clock" },
	{ "cpu-load", "CPU load" },     { "cpu-temp", "CPU temperature" },
	{ "crypto", "Crypto prices" },  { "disk", "Disk" },
	{ "internet", "Internet" },     { "memory", "Memory" },
	{ "record", "Recording" },      { "recording", "Recording" },
	{ "volume", "Volume" },         { "weather", "Weather" },
	{ "ardai", "ardai" },
};

/* "pOS-cpu-temp" -> "CPU temperature", "my-block" -> "My block" */
static char *
pretty_name(const char *name)
{
	const char *key = g_str_has_prefix(name, "pOS-") ? name + 4 : name;
	char *out;
	size_t i;

	for (i = 0; i < G_N_ELEMENTS(known_names); i++)
		if (!strcmp(key, known_names[i].key))
			return g_strdup(known_names[i].title);
	out = g_strdup(*key ? key : name);
	g_strdelimit(out, "-_", ' ');
	out[0] = g_ascii_toupper(out[0]);
	return out;
}

static long
index_of(struct page *pg, const char *name)
{
	size_t i;

	for (i = 0; i < pg->bar.len; i++)
		if (!strcmp(pg->bar.blocks[i].name, name))
			return (long)i;
	return -1;
}

static const char *
row_name(GtkWidget *w)
{
	return g_object_get_data(G_OBJECT(w), "ps-block");
}

/* pdwmbar, when installed, is the bar pdwm starts (in place of dwmblocks) */
static gboolean
have_pdwmbar(void)
{
	static int known = -1;

	if (known < 0) {
		g_autofree char *bin = g_find_program_in_path("pdwmbar");

		known = bin != NULL;
	}
	return known;
}

/* dwmblocks cuts commands at BAR_CMD_MAX characters; pdwmbar has no such limit */
static size_t
cmd_limit(void)
{
	return have_pdwmbar() ? G_MAXSIZE : BAR_CMD_MAX;
}

/* TRUE when a process called name runs (as pgrep -x would say) */
static gboolean
process_running(const char *name)
{
	g_autoptr(GDir) d = g_dir_open("/proc", 0, NULL);
	const char *e;

	if (!d)
		return FALSE;
	while ((e = g_dir_read_name(d))) {
		g_autofree char *path = NULL, *comm = NULL;

		if (!g_ascii_isdigit(e[0]))
			continue;
		path = g_strdup_printf("/proc/%s/comm", e);
		if (g_file_get_contents(path, &comm, NULL, NULL) && !strcmp(g_strchomp(comm), name))
			return TRUE;
	}
	return FALSE;
}

static gboolean
bar_valid(struct page *pg)
{
	size_t i;

	for (i = 0; i < pg->bar.len; i++)
		if (pg->bar.blocks[i].active && strlen(pg->bar.blocks[i].cmd) > cmd_limit())
			return FALSE;
	return TRUE;
}

/* --- settings file -------------------------------------------------------- */

/* All phyOS tools keep their settings under ~/.config/phyos/<app>. */
static char *
settings_path(void)
{
	return g_build_filename(g_get_user_config_dir(), "phyos", "physettings", "settings.conf",
				NULL);
}

static gboolean
settings_get_live(void)
{
	g_autoptr(GKeyFile) kf = g_key_file_new();
	g_autofree char *path = settings_path();

	if (!g_key_file_load_from_file(kf, path, G_KEY_FILE_KEEP_COMMENTS, NULL))
		return FALSE;
	return g_key_file_get_boolean(kf, "bar", "live-preview", NULL);
}

static void
settings_set_live(gboolean live)
{
	g_autoptr(GKeyFile) kf = g_key_file_new();
	g_autofree char *path = settings_path();
	g_autofree char *dir = g_path_get_dirname(path);

	g_key_file_load_from_file(kf, path, G_KEY_FILE_KEEP_COMMENTS, NULL);
	g_key_file_set_boolean(kf, "bar", "live-preview", live);
	g_mkdir_with_parents(dir, 0700);
	g_key_file_save_to_file(kf, path, NULL);
}

/* --- apply bar ------------------------------------------------------------ */

static gboolean font_changed(struct page *pg);
static gboolean height_changed(struct page *pg);

static void
update_apply(struct page *pg)
{
	gboolean ok = bar_valid(pg);

	gtk_revealer_set_reveal_child(GTK_REVEALER(pg->revealer),
				      pg->changed || font_changed(pg) || height_changed(pg));
	gtk_widget_set_sensitive(pg->apply_btn, ok);
	gtk_label_set_text(GTK_LABEL(pg->apply_sub),
			   !ok ? "A command is too long for dwmblocks, shorten it to apply"
			   : height_changed(pg) ? "The new height shows once pdwm restarts"
			   : have_pdwmbar() ? "pdwmbar shows the change when you apply"
					    : "dwmblocks restarts when you apply");
}

static void
mark_changed(struct page *pg)
{
	pg->changed = TRUE;
	update_apply(pg);
}

/* --- pdwmbar's font ------------------------------------------------------------ */

static char *
bar_conf_path(void)
{
	g_autofree char *dir = barfont_config_dir();

	return dir ? g_build_filename(dir, "pdwmbar.conf", NULL) : NULL;
}

static char *
bar_style_path(void)
{
	g_autofree char *dir = barfont_config_dir();
	g_autofree char *conf = bar_conf_path();
	g_autofree char *text = conf ? conffile_read(conf) : NULL;

	return dir ? barfont_style_path(dir, text) : NULL;
}

/* the family picked in the font row, NULL for monospace */
static const char *
font_picked(struct page *pg)
{
	guint sel = adw_combo_row_get_selected(ADW_COMBO_ROW(pg->font_row));

	if (!pg->font_list || sel == 0 || sel == GTK_INVALID_LIST_POSITION)
		return NULL;
	return gtk_string_list_get_string(pg->font_list, sel);
}

static int
size_picked(struct page *pg)
{
	return (int)adw_spin_row_get_value(ADW_SPIN_ROW(pg->font_size_row));
}

static gboolean
font_changed(struct page *pg)
{
	if (!pg->font_row || !have_pdwmbar())
		return FALSE;
	return g_strcmp0(font_picked(pg), pg->font_saved.family) != 0 ||
	       size_picked(pg) != pg->font_saved.size;
}

static gboolean
height_changed(struct page *pg)
{
	if (!pg->height_row || !have_pdwmbar())
		return FALSE;
	return (int)adw_spin_row_get_value(ADW_SPIN_ROW(pg->height_row)) != pg->height_saved;
}

static void
update_font_view(struct page *pg)
{
	const char *fam = font_picked(pg);
	int size = size_picked(pg), need = barfont_min_height(size);
	int height = (int)adw_spin_row_get_value(ADW_SPIN_ROW(pg->height_row));
	PangoAttrList *attrs = pango_attr_list_new();
	g_autofree char *sub = NULL;

	pango_attr_list_insert(attrs, pango_attr_family_new(fam ? fam : "monospace"));
	pango_attr_list_insert(attrs, pango_attr_size_new_absolute(size * PANGO_SCALE));
	gtk_label_set_attributes(GTK_LABEL(pg->font_sample), attrs);
	pango_attr_list_unref(attrs);

	if (height < need)
		sub = g_strdup_printf("Text at %dpx fits best in a bar at least %dpx tall. pdwmbar "
				      "reads this when it starts.",
				      size, need);
	else
		sub = g_strdup("In pixels. pdwmbar reads this when it starts, so a new height "
			       "shows once pdwm restarts.");
	adw_action_row_set_subtitle(ADW_ACTION_ROW(pg->height_row), sub);
	adw_action_row_set_subtitle(ADW_ACTION_ROW(pg->font_row),
				    fam ? "" : "The monospace font set on the Fonts page");
	if (height < need)
		gtk_widget_add_css_class(pg->height_row, "bar-height-short");
	else
		gtk_widget_remove_css_class(pg->height_row, "bar-height-short");
	update_apply(pg);
}

static void
on_font_changed(GObject *obj, GParamSpec *pspec, gpointer data)
{
	struct page *pg = data;

	if (!pg->font_syncing)
		update_font_view(pg);
}

static void
font_load(struct page *pg)
{
	g_autofree char *style = bar_style_path(), *conf = bar_conf_path();
	g_autofree char *css = style ? conffile_read(style) : NULL;
	g_autofree char *conf_text = conf ? conffile_read(conf) : NULL;
	GPtrArray *fams[FONT_NROLES];
	GtkStringList *list;
	guint sel = 0, i;
	int r;

	gtk_widget_set_visible(pg->font_group, have_pdwmbar());
	barfont_free(&pg->font_saved);
	barfont_parse(&pg->font_saved, css);
	pg->height_saved = barfont_height(conf_text);

	fontlist_families(fams);
	list = gtk_string_list_new(NULL);
	gtk_string_list_append(list, BAR_FONT_DEFAULT);
	if (pg->font_saved.family) {
		for (i = 0; i < fams[FONT_SANS]->len && !sel; i++)
			if (!strcmp(fams[FONT_SANS]->pdata[i], pg->font_saved.family))
				sel = i + 1;
		if (!sel) {
			/* not installed (any more): keep it pickable */
			gtk_string_list_append(list, pg->font_saved.family);
			sel = 1;
		}
	}
	for (i = 0; i < fams[FONT_SANS]->len; i++)
		gtk_string_list_append(list, fams[FONT_SANS]->pdata[i]);
	for (r = 0; r < FONT_NROLES; r++)
		g_ptr_array_unref(fams[r]);

	pg->font_syncing = TRUE;
	g_set_object(&pg->font_list, list);
	adw_combo_row_set_model(ADW_COMBO_ROW(pg->font_row), G_LIST_MODEL(list));
	adw_combo_row_set_selected(ADW_COMBO_ROW(pg->font_row), sel);
	adw_spin_row_set_value(ADW_SPIN_ROW(pg->font_size_row), pg->font_saved.size);
	adw_spin_row_set_value(ADW_SPIN_ROW(pg->height_row), pg->height_saved);
	pg->font_syncing = FALSE;
	g_object_unref(list);
	update_font_view(pg);
}

/* writes the font block and the height; FALSE with a toast when a file can't be saved */
static gboolean
font_save(struct page *pg)
{
	if (font_changed(pg)) {
		g_autofree char *path = bar_style_path();
		g_autofree char *old = path ? conffile_read(path) : NULL;
		g_autofree char *text = NULL;
		struct barfont f = { (char *)font_picked(pg), size_picked(pg) };

		text = barfont_apply(old, &f);
		if (!path || conffile_save(path, text, old, 0644) != 0) {
			g_autofree char *msg = g_strdup_printf("Couldn't save pdwmbar's style: %s",
							       g_strerror(errno));

			ps_toast(pg->root, msg);
			return FALSE;
		}
	}
	if (height_changed(pg)) {
		g_autofree char *path = bar_conf_path();
		g_autofree char *old = path ? conffile_read(path) : NULL;
		g_autofree char *text = NULL;
		char num[16];

		snprintf(num, sizeof num, "%d",
			 (int)adw_spin_row_get_value(ADW_SPIN_ROW(pg->height_row)));
		text = ini_set(old, "bar", "height", num);
		if (!path || conffile_save(path, text, old, 0644) != 0) {
			g_autofree char *msg = g_strdup_printf("Couldn't save pdwmbar.conf: %s",
							       g_strerror(errno));

			ps_toast(pg->root, msg);
			return FALSE;
		}
	}
	return TRUE;
}

static GtkWidget *
font_group_new(struct page *pg)
{
	g_autoptr(GtkListItemFactory) f = fontlist_factory_new(FONT_MONO, BAR_FONT_DEFAULT);
	g_autoptr(GtkExpression) expr =
		gtk_property_expression_new(GTK_TYPE_STRING_OBJECT, NULL, "string");
	GtkWidget *sample_box;

	pg->font_group = adw_preferences_group_new();
	adw_preferences_group_set_title(ADW_PREFERENCES_GROUP(pg->font_group), "Font");
	adw_preferences_group_set_description(
		ADW_PREFERENCES_GROUP(pg->font_group),
		"pdwmbar's text. It changes as soon as you apply. Your own rules in pdwmbar's "
		"style.css stay as they are.");

	pg->font_row = adw_combo_row_new();
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(pg->font_row), "Font");
	adw_combo_row_set_list_factory(ADW_COMBO_ROW(pg->font_row), f);
	adw_combo_row_set_expression(ADW_COMBO_ROW(pg->font_row), expr);
	adw_combo_row_set_enable_search(ADW_COMBO_ROW(pg->font_row), TRUE);
	g_signal_connect(pg->font_row, "notify::selected", G_CALLBACK(on_font_changed), pg);

	pg->font_size_row = adw_spin_row_new_with_range(8, 40, 1);
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(pg->font_size_row), "Text size");
	adw_action_row_set_subtitle(ADW_ACTION_ROW(pg->font_size_row), "In pixels");
	g_signal_connect(pg->font_size_row, "notify::value", G_CALLBACK(on_font_changed), pg);

	pg->height_row = adw_spin_row_new_with_range(16, 200, 1);
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(pg->height_row), "Bar height");
	g_signal_connect(pg->height_row, "notify::value", G_CALLBACK(on_font_changed), pg);

	sample_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_widget_add_css_class(sample_box, "bar-font-sample");
	pg->font_sample = gtk_label_new(BAR_FONT_SAMPLE);
	gtk_label_set_xalign(GTK_LABEL(pg->font_sample), 0);
	gtk_label_set_ellipsize(GTK_LABEL(pg->font_sample), PANGO_ELLIPSIZE_END);
	gtk_widget_set_hexpand(pg->font_sample, TRUE);
	gtk_box_append(GTK_BOX(sample_box), pg->font_sample);

	adw_preferences_group_add(ADW_PREFERENCES_GROUP(pg->font_group), pg->font_row);
	adw_preferences_group_add(ADW_PREFERENCES_GROUP(pg->font_group), pg->font_size_row);
	adw_preferences_group_add(ADW_PREFERENCES_GROUP(pg->font_group), pg->height_row);
	/* a group lists its rows before other widgets, so the sample sits under the rows */
	adw_preferences_group_add(ADW_PREFERENCES_GROUP(pg->font_group), sample_box);
	return pg->font_group;
}

/* --- preview -------------------------------------------------------------- */

static void set_expanded_row(struct page *pg, const char *name);

/* first line of out, without control characters, cut to CHIP_MAX_CHARS characters */
static char *
clean_output(const char *out)
{
	GString *s = g_string_new(NULL);
	const char *p;
	glong n = 0;

	for (p = out; *p && *p != '\n' && n < CHIP_MAX_CHARS; p = g_utf8_next_char(p)) {
		gunichar c = g_utf8_get_char_validated(p, -1);

		if (c == (gunichar)-1 || c == (gunichar)-2)
			break;
		if (c == 0x1b) { /* skip an ANSI escape such as \e[31m */
			if (p[1] == '[') {
				p += 2;
				while (*p && !g_ascii_isalpha(*p))
					p++;
				if (!*p)
					break;
			}
			continue;
		}
		if (g_unichar_iscntrl(c))
			continue;
		g_string_append_unichar(s, c);
		n++;
	}
	g_strstrip(s->str);
	return g_string_free(s, FALSE);
}

struct live_run {
	struct page *pg;
	char *name;
	GCancellable *cancel;
	guint timeout;
};

static void
live_run_free(struct live_run *r)
{
	g_clear_handle_id(&r->timeout, g_source_remove);
	g_object_unref(r->cancel);
	g_free(r->name);
	g_free(r);
}

static gboolean
on_live_timeout(gpointer data)
{
	struct live_run *r = data;

	r->timeout = 0;
	g_cancellable_cancel(r->cancel);
	return G_SOURCE_REMOVE;
}

static void
set_chip_text(struct page *pg, const char *name)
{
	GtkWidget *label = g_hash_table_lookup(pg->chip_labels, name);
	const char *out = g_hash_table_lookup(pg->outputs, name);
	g_autofree char *pretty = NULL;

	if (!label)
		return;
	if (pg->live && out && *out) {
		gtk_label_set_text(GTK_LABEL(label), out);
		gtk_widget_remove_css_class(label, "placeholder");
	} else {
		pretty = pretty_name(name);
		gtk_label_set_text(GTK_LABEL(label), pretty);
		gtk_widget_add_css_class(label, "placeholder");
	}
}

static void
on_live_done(GObject *src, GAsyncResult *res, gpointer data)
{
	struct live_run *r = data;
	g_autoptr(GError) err = NULL;
	g_autofree char *out = NULL;

	/* a cancelled run may belong to a page that is already gone, so pg is only used
	 * when the run finished on its own */
	if (g_subprocess_communicate_utf8_finish(G_SUBPROCESS(src), res, &out, NULL, &err)) {
		if (!g_cancellable_is_cancelled(r->cancel)) {
			g_hash_table_replace(r->pg->outputs, g_strdup(r->name),
					     clean_output(out ? out : ""));
			set_chip_text(r->pg, r->name);
		}
	} else if (g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
		g_subprocess_force_exit(G_SUBPROCESS(src));
	}
	live_run_free(r);
}

/* runs one block's command like dwmblocks does, without a BLOCK_BUTTON, and shows its line */
static void
run_live(struct page *pg, const struct bar_block *b)
{
	g_autoptr(GSubprocessLauncher) l = NULL;
	g_autoptr(GSubprocess) p = NULL;
	struct live_run *r;

	l = g_subprocess_launcher_new(G_SUBPROCESS_FLAGS_STDOUT_PIPE |
				      G_SUBPROCESS_FLAGS_STDERR_SILENCE);
	g_subprocess_launcher_unsetenv(l, "BLOCK_BUTTON");
	p = g_subprocess_launcher_spawn(l, NULL, "/bin/sh", "-c", b->cmd, NULL);
	if (!p)
		return;
	r = g_new0(struct live_run, 1);
	r->pg = pg;
	r->name = g_strdup(b->name);
	r->cancel = g_cancellable_new();
	g_signal_connect_object(pg->cancel, "cancelled", G_CALLBACK(g_cancellable_cancel),
				r->cancel, G_CONNECT_SWAPPED);
	r->timeout = g_timeout_add_seconds(LIVE_TIMEOUT_S, on_live_timeout, r);
	g_subprocess_communicate_utf8_async(p, NULL, r->cancel, on_live_done, r);
}

static void
run_live_missing(struct page *pg)
{
	size_t i;

	if (!pg->live)
		return;
	for (i = 0; i < pg->bar.len && pg->bar.blocks[i].active; i++)
		if (!g_hash_table_contains(pg->outputs, pg->bar.blocks[i].name))
			run_live(pg, &pg->bar.blocks[i]);
}

static void
on_chip_pressed(GtkGestureClick *g, int n, double x, double y, gpointer data)
{
	struct page *pg = data;
	GtkWidget *chip = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(g));

	set_expanded_row(pg, row_name(chip));
}

static void
rebuild_preview(struct page *pg)
{
	GtkWidget *child;
	size_t i;

	while ((child = gtk_widget_get_first_child(pg->chips)))
		gtk_box_remove(GTK_BOX(pg->chips), child);
	g_hash_table_remove_all(pg->chip_labels);
	for (i = 0; i < pg->bar.len && pg->bar.blocks[i].active; i++) {
		const struct bar_block *b = &pg->bar.blocks[i];
		GtkWidget *chip = gtk_label_new(NULL);
		GtkGesture *click = gtk_gesture_click_new();

		if (i > 0) {
			GtkWidget *d = gtk_label_new("|");

			gtk_widget_add_css_class(d, "delim");
			gtk_box_append(GTK_BOX(pg->chips), d);
		}
		gtk_widget_add_css_class(chip, "chip");
		gtk_label_set_single_line_mode(GTK_LABEL(chip), TRUE);
		g_object_set_data_full(G_OBJECT(chip), "ps-block", g_strdup(b->name), g_free);
		g_signal_connect(click, "pressed", G_CALLBACK(on_chip_pressed), pg);
		gtk_widget_add_controller(chip, GTK_EVENT_CONTROLLER(click));
		gtk_widget_set_cursor_from_name(chip, "pointer");
		gtk_box_append(GTK_BOX(pg->chips), chip);
		g_hash_table_insert(pg->chip_labels, g_strdup(b->name), chip);
		set_chip_text(pg, b->name);
	}
	if (i == 0) {
		GtkWidget *e = gtk_label_new("No blocks in the bar");

		gtk_widget_add_css_class(e, "chip");
		gtk_widget_add_css_class(e, "placeholder");
		gtk_box_append(GTK_BOX(pg->chips), e);
	}
	run_live_missing(pg);
}

static void
on_live_toggled(GObject *row, GParamSpec *ps, gpointer data)
{
	struct page *pg = data;

	pg->live = adw_switch_row_get_active(ADW_SWITCH_ROW(row));
	settings_set_live(pg->live);
	if (pg->live)
		g_hash_table_remove_all(pg->outputs);
	rebuild_preview(pg);
}

static void
on_preview_refresh(GtkButton *btn, gpointer data)
{
	struct page *pg = data;

	g_hash_table_remove_all(pg->outputs);
	rebuild_preview(pg);
}

/* --- block rows ----------------------------------------------------------- */

static void schedule_rebuild(struct page *pg, const char *enter);

/* "every 60 s · signal 1", with any problem in red after it */
static char *
row_summary(struct page *pg, size_t i)
{
	const struct bar_block *b = &pg->bar.blocks[i];
	GString *s = g_string_new(NULL);
	long clash;

	if (b->interval > 0 && b->signal > 0)
		g_string_printf(s, "every %d s · signal %d", b->interval, b->signal);
	else if (b->interval > 0)
		g_string_printf(s, "every %d s", b->interval);
	else if (b->signal > 0)
		g_string_printf(s, "on signal %d", b->signal);
	else
		g_string_assign(s, "runs once when the bar starts");

	if (b->active && strlen(b->cmd) > cmd_limit())
		g_string_append_printf(s, "  <span foreground=\"#ff5a5a\">command is longer than "
				       "%d characters</span>", BAR_CMD_MAX);
	clash = b->active ? bar_signal_clash(&pg->bar, i, b->signal) : -1;
	if (clash >= 0) {
		g_autofree char *other = pretty_name(pg->bar.blocks[clash].name);
		g_autofree char *esc = g_markup_escape_text(other, -1);

		g_string_append_printf(s, "  <span foreground=\"#ff5a5a\">%s uses the same "
				       "signal</span>", esc);
	}
	return g_string_free(s, FALSE);
}

static void
refresh_summaries(struct page *pg)
{
	guint i;

	for (i = 0; i < pg->rows->len; i++) {
		GtkWidget *row = g_ptr_array_index(pg->rows, i);
		long idx = index_of(pg, row_name(row));
		g_autofree char *sum = NULL;

		if (idx < 0)
			continue;
		sum = row_summary(pg, (size_t)idx);
		adw_expander_row_set_subtitle(ADW_EXPANDER_ROW(row), sum);
	}
}

static void
on_switch(GObject *sw, GParamSpec *ps, gpointer data)
{
	struct page *pg = data;
	long i = index_of(pg, row_name(GTK_WIDGET(sw)));

	if (i < 0)
		return;
	bar_set_active(&pg->bar, (size_t)i, gtk_switch_get_active(GTK_SWITCH(sw)));
	mark_changed(pg);
	schedule_rebuild(pg, row_name(GTK_WIDGET(sw)));
}

static void
on_cmd_apply(AdwEntryRow *e, gpointer data)
{
	struct page *pg = data;
	long i = index_of(pg, row_name(GTK_WIDGET(e)));
	const char *text = gtk_editable_get_text(GTK_EDITABLE(e));
	struct bar_block *b;

	if (i < 0)
		return;
	b = &pg->bar.blocks[i];
	if (!strcmp(b->cmd, text))
		return;
	g_free(b->cmd);
	b->cmd = g_strdup(text);
	b->dirty = 1;
	g_hash_table_remove(pg->outputs, b->name);
	mark_changed(pg);
	refresh_summaries(pg);
	if (b->active) {
		set_chip_text(pg, b->name);
		run_live_missing(pg);
	}
}

static void
on_cmd_changed(GtkEditable *e, gpointer data)
{
	gboolean too_long = strlen(gtk_editable_get_text(e)) > cmd_limit();

	if (too_long)
		gtk_widget_add_css_class(GTK_WIDGET(e), "error");
	else
		gtk_widget_remove_css_class(GTK_WIDGET(e), "error");
}

static void
on_spin(GObject *spin, GParamSpec *ps, gpointer data)
{
	struct page *pg = data;
	long i = index_of(pg, row_name(GTK_WIDGET(spin)));
	int v = (int)adw_spin_row_get_value(ADW_SPIN_ROW(spin));
	struct bar_block *b;
	int *field;

	if (i < 0)
		return;
	b = &pg->bar.blocks[i];
	field = g_object_get_data(spin, "ps-field") == GINT_TO_POINTER(1) ? &b->signal
									    : &b->interval;
	if (*field == v)
		return;
	*field = v;
	b->dirty = 1;
	mark_changed(pg);
	refresh_summaries(pg);
}

static void
on_move(GtkButton *btn, gpointer data)
{
	struct page *pg = data;
	const char *name = row_name(GTK_WIDGET(btn));
	long i = index_of(pg, name);
	int dir = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(btn), "ps-dir"));
	long to = i + dir;

	if (i < 0 || to < 0 || (size_t)to >= bar_active_count(&pg->bar))
		return;
	bar_move(&pg->bar, (size_t)i, (size_t)to);
	mark_changed(pg);
	schedule_rebuild(pg, name);
}

/* every widget inside a row carries the block's name too */
static void
tag(GtkWidget *w, const char *name)
{
	g_object_set_data_full(G_OBJECT(w), "ps-block", g_strdup(name), g_free);
}

/* drag and drop: the handle is the drag source, every active row is a drop target */

static GdkContentProvider *
on_drag_prepare(GtkDragSource *src, double x, double y, gpointer data)
{
	GtkWidget *handle = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(src));

	return gdk_content_provider_new_typed(G_TYPE_STRING, row_name(handle));
}

static void
on_drag_begin(GtkDragSource *src, GdkDrag *drag, gpointer data)
{
	GtkWidget *row = data;
	g_autoptr(GdkPaintable) icon = gtk_widget_paintable_new(row);

	gtk_drag_source_set_icon(src, icon, 24, 20);
	gtk_widget_add_css_class(row, "dragging");
}

static void
on_drag_end(GtkDragSource *src, GdkDrag *drag, gboolean del, gpointer data)
{
	gtk_widget_remove_css_class(GTK_WIDGET(data), "dragging");
}

static gboolean
drop_below(GtkWidget *row, double y)
{
	/* compare against the header line only, not the expanded children */
	return y > MIN(gtk_widget_get_height(row), 56) / 2.0;
}

static void
clear_drop_classes(GtkWidget *row)
{
	gtk_widget_remove_css_class(row, "drop-above");
	gtk_widget_remove_css_class(row, "drop-below");
}

static GdkDragAction
on_drop_motion(GtkDropTarget *t, double x, double y, gpointer data)
{
	GtkWidget *row = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(t));
	gboolean below = drop_below(row, y);

	clear_drop_classes(row);
	gtk_widget_add_css_class(row, below ? "drop-below" : "drop-above");
	return GDK_ACTION_MOVE;
}

static void
on_drop_leave(GtkDropTarget *t, gpointer data)
{
	clear_drop_classes(gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(t)));
}

static gboolean
on_drop(GtkDropTarget *t, const GValue *value, double x, double y, gpointer data)
{
	struct page *pg = data;
	GtkWidget *row = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(t));
	const char *from_name = g_value_get_string(value);
	long from = from_name ? index_of(pg, from_name) : -1;
	long to = index_of(pg, row_name(row));

	clear_drop_classes(row);
	if (from < 0 || to < 0 || from == to)
		return FALSE;
	if (drop_below(row, y))
		to++;
	if (from < to)
		to--;
	if (from == to)
		return TRUE;
	bar_move(&pg->bar, (size_t)from, (size_t)to);
	mark_changed(pg);
	schedule_rebuild(pg, from_name);
	return TRUE;
}

static GtkWidget *
spin_row_new(struct page *pg, const char *name, const char *title, const char *sub,
	     int max, int value, int field)
{
	GtkWidget *r = adw_spin_row_new_with_range(0, max, 1);

	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(r), title);
	adw_action_row_set_subtitle(ADW_ACTION_ROW(r), sub);
	adw_spin_row_set_value(ADW_SPIN_ROW(r), value);
	tag(r, name);
	g_object_set_data(G_OBJECT(r), "ps-field", GINT_TO_POINTER(field));
	g_signal_connect(r, "notify::value", G_CALLBACK(on_spin), pg);
	return r;
}

static GtkWidget *
block_row_new(struct page *pg, size_t i, size_t nactive)
{
	const struct bar_block *b = &pg->bar.blocks[i];
	GtkWidget *row = adw_expander_row_new(), *sw, *cmd, *file, *pos, *up, *down;
	g_autofree char *pretty = pretty_name(b->name);
	g_autofree char *title = g_markup_escape_text(pretty, -1);
	g_autofree char *sum = row_summary(pg, i);
	/* a shipped block's file is copied to the user's folder when it is turned on */
	g_autofree char *path = b->system
		? g_strdup_printf("%s/statusbar/%s.cfg (copied to your statusbar folder when it is on)",
				  pg->bar.sysdir, b->name)
		: g_strdup_printf("statusbar/%s.cfg", b->name);

	tag(row, b->name);
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), title);
	adw_expander_row_set_subtitle(ADW_EXPANDER_ROW(row), sum);

	if (b->active) {
		GtkWidget *handle = gtk_image_new_from_icon_name("ps-drag-symbolic");
		GtkDragSource *src = gtk_drag_source_new();
		GtkDropTarget *dst = gtk_drop_target_new(G_TYPE_STRING, GDK_ACTION_MOVE);

		gtk_widget_add_css_class(handle, "drag-handle");
		gtk_widget_set_cursor_from_name(handle, "grab");
		gtk_widget_set_tooltip_text(handle, "Drag to reorder");
		tag(handle, b->name);
		gtk_drag_source_set_actions(src, GDK_ACTION_MOVE);
		g_signal_connect(src, "prepare", G_CALLBACK(on_drag_prepare), pg);
		g_signal_connect(src, "drag-begin", G_CALLBACK(on_drag_begin), row);
		g_signal_connect(src, "drag-end", G_CALLBACK(on_drag_end), row);
		gtk_widget_add_controller(handle, GTK_EVENT_CONTROLLER(src));
		adw_expander_row_add_prefix(ADW_EXPANDER_ROW(row), handle);

		g_signal_connect(dst, "motion", G_CALLBACK(on_drop_motion), pg);
		g_signal_connect(dst, "leave", G_CALLBACK(on_drop_leave), pg);
		g_signal_connect(dst, "drop", G_CALLBACK(on_drop), pg);
		gtk_widget_add_controller(row, GTK_EVENT_CONTROLLER(dst));
	}

	sw = gtk_switch_new();
	gtk_switch_set_active(GTK_SWITCH(sw), b->active);
	gtk_widget_set_valign(sw, GTK_ALIGN_CENTER);
	gtk_widget_set_tooltip_text(sw, b->active ? "Remove from the bar" : "Add to the bar");
	tag(sw, b->name);
	g_signal_connect(sw, "notify::active", G_CALLBACK(on_switch), pg);
	adw_expander_row_add_suffix(ADW_EXPANDER_ROW(row), sw);

	cmd = adw_entry_row_new();
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(cmd), "Command");
	gtk_editable_set_text(GTK_EDITABLE(cmd), b->cmd);
	adw_entry_row_set_show_apply_button(ADW_ENTRY_ROW(cmd), TRUE);
	gtk_widget_add_css_class(cmd, "monospace-entry");
	tag(cmd, b->name);
	on_cmd_changed(GTK_EDITABLE(cmd), NULL);
	g_signal_connect(cmd, "apply", G_CALLBACK(on_cmd_apply), pg);
	g_signal_connect(cmd, "changed", G_CALLBACK(on_cmd_changed), NULL);
	adw_expander_row_add_row(ADW_EXPANDER_ROW(row), cmd);

	adw_expander_row_add_row(ADW_EXPANDER_ROW(row),
				 spin_row_new(pg, b->name, "Update every",
					      "Seconds between runs, 0 for signal only",
					      BAR_INTERVAL_MAX, b->interval, 0));
	adw_expander_row_add_row(ADW_EXPANDER_ROW(row),
				 spin_row_new(pg, b->name, "Signal",
					      have_pdwmbar()
						      ? "pkill -RTMIN+N pdwmbar refreshes it, 0 for none"
						      : "pkill -RTMIN+N dwmblocks refreshes it, 0 for none",
					      BAR_SIGNAL_MAX, b->signal, 1));

	if (b->active && nactive > 1) {
		pos = adw_action_row_new();
		adw_preferences_row_set_title(ADW_PREFERENCES_ROW(pos), "Position");
		up = gtk_button_new_from_icon_name("go-up-symbolic");
		down = gtk_button_new_from_icon_name("go-down-symbolic");
		gtk_widget_set_tooltip_text(up, "Move left in the bar");
		gtk_widget_set_tooltip_text(down, "Move right in the bar");
		gtk_widget_set_sensitive(up, i > 0);
		gtk_widget_set_sensitive(down, i + 1 < nactive);
		tag(up, b->name);
		tag(down, b->name);
		g_object_set_data(G_OBJECT(up), "ps-dir", GINT_TO_POINTER(-1));
		g_object_set_data(G_OBJECT(down), "ps-dir", GINT_TO_POINTER(1));
		g_signal_connect(up, "clicked", G_CALLBACK(on_move), pg);
		g_signal_connect(down, "clicked", G_CALLBACK(on_move), pg);
		gtk_widget_set_valign(up, GTK_ALIGN_CENTER);
		gtk_widget_set_valign(down, GTK_ALIGN_CENTER);
		gtk_widget_add_css_class(up, "flat");
		gtk_widget_add_css_class(down, "flat");
		adw_action_row_add_suffix(ADW_ACTION_ROW(pos), up);
		adw_action_row_add_suffix(ADW_ACTION_ROW(pos), down);
		adw_expander_row_add_row(ADW_EXPANDER_ROW(row), pos);
	}

	file = adw_action_row_new();
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(file), "File");
	adw_action_row_set_subtitle(ADW_ACTION_ROW(file), path);
	gtk_widget_add_css_class(file, "property");
	adw_expander_row_add_row(ADW_EXPANDER_ROW(row), file);
	return row;
}

static void
set_expanded_row(struct page *pg, const char *name)
{
	guint i;

	if (!name)
		return;
	for (i = 0; i < pg->rows->len; i++) {
		GtkWidget *row = g_ptr_array_index(pg->rows, i);

		if (!strcmp(row_name(row), name)) {
			adw_expander_row_set_expanded(ADW_EXPANDER_ROW(row), TRUE);
			gtk_widget_grab_focus(row);
			return;
		}
	}
}

/* --- notices -------------------------------------------------------------- */

static void
add_notice(struct page *pg, const char *title, const char *sub)
{
	GtkWidget *r = adw_action_row_new();
	GtkWidget *icon = gtk_image_new_from_icon_name("dialog-warning-symbolic");

	gtk_widget_add_css_class(icon, "warning");
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(r), title);
	adw_action_row_set_subtitle(ADW_ACTION_ROW(r), sub);
	adw_action_row_add_prefix(ADW_ACTION_ROW(r), icon);
	adw_preferences_group_add(ADW_PREFERENCES_GROUP(pg->notice_group), r);
	g_ptr_array_add(pg->notices, r);
}

static void
rebuild_notices(struct page *pg)
{
	size_t i;

	while (pg->notices->len) {
		GtkWidget *r = g_ptr_array_index(pg->notices, pg->notices->len - 1);

		adw_preferences_group_remove(ADW_PREFERENCES_GROUP(pg->notice_group), r);
		g_ptr_array_remove_index(pg->notices, pg->notices->len - 1);
	}
	for (i = 0; i < pg->bar.nmissing; i++) {
		g_autofree char *esc = g_markup_escape_text(pg->bar.missing[i], -1);
		g_autofree char *t = g_strdup_printf("%s is missing", esc);

		add_notice(pg, t, "dwmblocks.cfg lists it, but the file isn't there. "
				  "It is left out when you apply.");
	}
	if (pg->bar.has_inline)
		add_notice(pg, "dwmblocks.cfg has blocks written inline",
			   "Only blocks in the statusbar folder are shown here. Inline ones are "
			   "dropped when you apply, and the old file stays as dwmblocks.cfg.bak.");
	gtk_widget_set_visible(pg->notice_group, pg->notices->len > 0);
}

/* --- rebuilding ----------------------------------------------------------- */

static void
rebuild_rows(struct page *pg)
{
	g_autoptr(GHashTable) expanded = g_hash_table_new_full(g_str_hash, g_str_equal, g_free,
								 NULL);
	size_t i, nactive = bar_active_count(&pg->bar);
	guint k;

	for (k = 0; k < pg->rows->len; k++) {
		GtkWidget *row = g_ptr_array_index(pg->rows, k);
		GtkWidget *group = gtk_widget_get_ancestor(row, ADW_TYPE_PREFERENCES_GROUP);

		if (adw_expander_row_get_expanded(ADW_EXPANDER_ROW(row)))
			g_hash_table_add(expanded, g_strdup(row_name(row)));
		if (group)
			adw_preferences_group_remove(ADW_PREFERENCES_GROUP(group), row);
	}
	g_ptr_array_set_size(pg->rows, 0);

	for (i = 0; i < pg->bar.len; i++) {
		GtkWidget *row = block_row_new(pg, i, nactive);
		const char *name = pg->bar.blocks[i].name;

		adw_preferences_group_add(ADW_PREFERENCES_GROUP(pg->bar.blocks[i].active
									 ? pg->active_group
									 : pg->avail_group),
					  row);
		if (g_hash_table_contains(expanded, name))
			adw_expander_row_set_expanded(ADW_EXPANDER_ROW(row), TRUE);
		if (pg->enter_name && !strcmp(pg->enter_name, name))
			gtk_widget_add_css_class(row, "row-enter");
		g_ptr_array_add(pg->rows, row);
	}
	g_clear_pointer(&pg->enter_name, g_free);
	gtk_widget_set_visible(pg->avail_group, nactive < pg->bar.len);
	adw_preferences_group_set_description(
		ADW_PREFERENCES_GROUP(pg->active_group),
		nactive ? "Left to right as pdwm shows them. Drag the handle to reorder."
			: "Nothing is in the bar. Turn on a block below to add it.");
}

static void
rebuild(struct page *pg)
{
	rebuild_rows(pg);
	rebuild_preview(pg);
	rebuild_notices(pg);
	update_apply(pg);
}

static gboolean
rebuild_idle(gpointer data)
{
	struct page *pg = data;

	pg->rebuild_id = 0;
	rebuild(pg);
	return G_SOURCE_REMOVE;
}

/* rebuilding from inside a row's own signal would destroy the row under it, so wait */
static void
schedule_rebuild(struct page *pg, const char *enter)
{
	g_free(pg->enter_name);
	pg->enter_name = g_strdup(enter);
	if (!pg->rebuild_id)
		pg->rebuild_id = g_idle_add(rebuild_idle, pg);
}

/* --- loading and saving ---------------------------------------------------- */

static void
load(struct page *pg)
{
	g_autofree char *dir = bar_default_dir();
	int ok;

	if (pg->loaded)
		bar_free(&pg->bar);
	ok = dir && bar_load(&pg->bar, dir) == 0;
	pg->loaded = ok;
	pg->changed = FALSE;
	if (!ok) {
		g_autofree char *desc = g_strdup_printf(
			"Block files are read from %s/statusbar, the folder pdwm's dwmblocks uses, "
			"and from /usr/share/phyos/dwmblocks/statusbar. "
			"Install phyOS-system-scripts or copy your blocks there.",
			dir ? dir : "~/.config/phyos/dwmblocks");

		adw_status_page_set_description(ADW_STATUS_PAGE(pg->empty), desc);
		gtk_stack_set_visible_child_name(GTK_STACK(pg->stack), "empty");
		gtk_revealer_set_reveal_child(GTK_REVEALER(pg->revealer), FALSE);
		return;
	}
	gtk_stack_set_visible_child_name(GTK_STACK(pg->stack), "list");
	rebuild(pg);
}

static gboolean
reload_timeout(gpointer data)
{
	struct page *pg = data;

	pg->reload_id = 0;
	if (!pg->changed)
		load(pg);
	return G_SOURCE_REMOVE;
}

static void
on_monitor(GFileMonitor *m, GFile *f, GFile *other, GFileMonitorEvent ev, gpointer data)
{
	struct page *pg = data;

	/* someone else (pOS-make-bar, an editor) changed the layout; follow it unless the
	 * user is in the middle of their own edits. One save makes several events (the
	 * .tmp file, the rename, the .bak), so they are folded into one reload. */
	if (g_get_monotonic_time() - pg->saved_at < 1500 * 1000)
		return;
	if (ev != G_FILE_MONITOR_EVENT_CHANGES_DONE_HINT && ev != G_FILE_MONITOR_EVENT_CREATED &&
	    ev != G_FILE_MONITOR_EVENT_RENAMED && ev != G_FILE_MONITOR_EVENT_MOVED_IN &&
	    ev != G_FILE_MONITOR_EVENT_DELETED)
		return;
	if (!pg->reload_id)
		pg->reload_id = g_timeout_add(300, reload_timeout, pg);
}

static void
watch(struct page *pg)
{
	g_autofree char *dir = bar_default_dir();
	g_autoptr(GFile) f = NULL;

	if (!dir)
		return;
	f = g_file_new_for_path(dir);
	pg->monitor = g_file_monitor_directory(f, G_FILE_MONITOR_WATCH_MOVES, NULL, NULL);
	if (pg->monitor) {
		g_file_monitor_set_rate_limit(pg->monitor, 500);
		g_signal_connect(pg->monitor, "changed", G_CALLBACK(on_monitor), pg);
	}
}

static void
restart_dwmblocks(struct page *pg)
{
	g_autofree char *bin = NULL;
	g_autoptr(GError) err = NULL;
	const char *argv[] = { "/bin/sh", "-c",
			       "pkill -x dwmblocks; setsid -f dwmblocks >/dev/null 2>&1", NULL };

	/* pdwmbar watches dwmblocks.cfg and the block files itself: starting
	 * dwmblocks next to it would only run every block twice */
	if (process_running("pdwmbar")) {
		ps_toast(pg->root, "Status bar updated");
		return;
	}
	if (have_pdwmbar()) {
		ps_toast(pg->root, "Saved. pdwmbar shows it when it starts");
		return;
	}
	bin = g_find_program_in_path("dwmblocks");
	if (!bin) {
		ps_toast(pg->root, "Saved. dwmblocks isn't installed, so nothing was restarted");
		return;
	}
	if (!g_spawn_async(NULL, (char **)argv, NULL, G_SPAWN_DEFAULT, NULL, NULL, NULL, &err)) {
		g_autofree char *msg = g_strdup_printf("Saved, but dwmblocks didn't restart: %s",
						       err->message);

		ps_toast(pg->root, msg);
		return;
	}
	ps_toast(pg->root, "Status bar updated");
}

static void
on_apply(GtkButton *btn, gpointer data)
{
	struct page *pg = data;

	gboolean font = font_changed(pg), height = height_changed(pg);

	if (!bar_valid(pg))
		return;
	pg->saved_at = g_get_monotonic_time();
	if ((font || height) && !font_save(pg))
		return;
	if (font || height)
		font_load(pg);
	if (!pg->changed) {
		ps_toast(pg->root, height ? "Saved. The new height shows once pdwm restarts"
					  : "Bar font updated");
		return;
	}
	if (bar_save(&pg->bar) != 0) {
		g_autofree char *msg = g_strdup_printf("Couldn't save the bar: %s",
						       g_strerror(errno));

		ps_toast(pg->root, msg);
		return;
	}
	pg->changed = FALSE;
	update_apply(pg);
	rebuild_notices(pg);
	restart_dwmblocks(pg);
}

static void
on_revert(GtkButton *btn, gpointer data)
{
	struct page *pg = data;

	load(pg);
	font_load(pg);
	ps_toast(pg->root, "Changes reverted");
}

/* --- building the page ------------------------------------------------------ */

/* like pdwm, the status sits on the right, so a preview too wide to fit shows its end */
static gboolean
scroll_right(gpointer data)
{
	GtkAdjustment *adj = data;

	gtk_adjustment_set_value(adj, gtk_adjustment_get_upper(adj) -
					      gtk_adjustment_get_page_size(adj));
	g_object_set_data(G_OBJECT(adj), "ps-pending", NULL);
	return G_SOURCE_REMOVE;
}

/* the scrolled window settles its size over several steps, so scroll once it is done */
static void
keep_right(GtkAdjustment *adj, gpointer data)
{
	if (g_object_get_data(G_OBJECT(adj), "ps-pending"))
		return;
	g_object_set_data(G_OBJECT(adj), "ps-pending", GINT_TO_POINTER(1));
	g_idle_add_full(G_PRIORITY_LOW, scroll_right, g_object_ref(adj), g_object_unref);
}

static GtkWidget *
preview_new(struct page *pg)
{
	GtkWidget *bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2), *tags, *spacer, *scroll;
	int i;

	gtk_widget_add_css_class(bar, "bar-preview");
	tags = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
	for (i = 1; i <= TAGS; i++) {
		char num[12];
		GtkWidget *t;

		snprintf(num, sizeof(num), "%d", i);
		t = gtk_label_new(num);
		gtk_widget_add_css_class(t, "tag");
		if (i == 1)
			gtk_widget_add_css_class(t, "active");
		gtk_box_append(GTK_BOX(tags), t);
	}
	spacer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_widget_set_hexpand(spacer, TRUE);
	pg->chips = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
	gtk_box_append(GTK_BOX(bar), tags);
	gtk_box_append(GTK_BOX(bar), spacer);
	gtk_box_append(GTK_BOX(bar), pg->chips);
	gtk_widget_set_overflow(bar, GTK_OVERFLOW_HIDDEN);

	/* the scrolled window keeps a long bar from widening the whole page; it scrolls
	 * sideways instead */
	scroll = gtk_scrolled_window_new();
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_AUTOMATIC,
				       GTK_POLICY_NEVER);
	gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(scroll), TRUE);
	gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), bar);
	g_signal_connect(gtk_scrolled_window_get_hadjustment(GTK_SCROLLED_WINDOW(scroll)),
			 "changed", G_CALLBACK(keep_right), NULL);
	return scroll;
}

static GtkWidget *
apply_bar_new(struct page *pg)
{
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12), *text, *title, *revert;

	gtk_widget_add_css_class(box, "apply-bar");
	text = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
	gtk_widget_set_hexpand(text, TRUE);
	gtk_widget_set_valign(text, GTK_ALIGN_CENTER);
	title = gtk_label_new("Unsaved changes");
	gtk_widget_add_css_class(title, "title");
	gtk_label_set_xalign(GTK_LABEL(title), 0);
	pg->apply_sub = gtk_label_new(NULL);
	gtk_widget_add_css_class(pg->apply_sub, "dim-label-small");
	gtk_label_set_xalign(GTK_LABEL(pg->apply_sub), 0);
	gtk_label_set_wrap(GTK_LABEL(pg->apply_sub), TRUE);
	gtk_box_append(GTK_BOX(text), title);
	gtk_box_append(GTK_BOX(text), pg->apply_sub);

	revert = gtk_button_new_with_mnemonic("_Revert");
	gtk_widget_set_valign(revert, GTK_ALIGN_CENTER);
	g_signal_connect(revert, "clicked", G_CALLBACK(on_revert), pg);
	pg->apply_btn = gtk_button_new_with_mnemonic("_Apply");
	gtk_widget_add_css_class(pg->apply_btn, "suggested-action");
	gtk_widget_add_css_class(pg->apply_btn, "pill");
	gtk_widget_set_valign(pg->apply_btn, GTK_ALIGN_CENTER);
	g_signal_connect(pg->apply_btn, "clicked", G_CALLBACK(on_apply), pg);

	gtk_box_append(GTK_BOX(box), text);
	gtk_box_append(GTK_BOX(box), revert);
	gtk_box_append(GTK_BOX(box), pg->apply_btn);

	pg->revealer = gtk_revealer_new();
	gtk_revealer_set_transition_type(GTK_REVEALER(pg->revealer),
					 GTK_REVEALER_TRANSITION_TYPE_SLIDE_UP);
	gtk_revealer_set_transition_duration(GTK_REVEALER(pg->revealer), 240);
	gtk_revealer_set_child(GTK_REVEALER(pg->revealer), box);
	return pg->revealer;
}

static void
page_free(gpointer data)
{
	struct page *pg = data;

	g_cancellable_cancel(pg->cancel);
	g_clear_handle_id(&pg->rebuild_id, g_source_remove);
	g_clear_handle_id(&pg->reload_id, g_source_remove);
	if (pg->monitor)
		g_signal_handlers_disconnect_by_data(pg->monitor, pg);
	g_clear_object(&pg->monitor);
	g_clear_object(&pg->cancel);
	g_ptr_array_unref(pg->rows);
	g_ptr_array_unref(pg->notices);
	g_hash_table_unref(pg->outputs);
	g_hash_table_unref(pg->chip_labels);
	if (pg->loaded)
		bar_free(&pg->bar);
	barfont_free(&pg->font_saved);
	g_clear_object(&pg->font_list);
	g_free(pg->enter_name);
	g_free(pg);
}

GtkWidget *
page_bar_new(void)
{
	struct page *pg = g_new0(struct page, 1);
	GtkWidget *prefs, *preview_group, *live_group, *refresh;

	pg->rows = g_ptr_array_new();
	pg->notices = g_ptr_array_new();
	pg->outputs = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
	pg->chip_labels = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	pg->cancel = g_cancellable_new();
	pg->live = settings_get_live();

	pg->root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	g_object_set_data_full(G_OBJECT(pg->root), "ps-page", pg, page_free);

	prefs = adw_preferences_page_new();
	gtk_widget_set_vexpand(prefs, TRUE);

	preview_group = adw_preferences_group_new();
	adw_preferences_group_set_title(ADW_PREFERENCES_GROUP(preview_group), "Preview");
	adw_preferences_group_set_description(
		ADW_PREFERENCES_GROUP(preview_group),
		"How the top bar will look. Click a block to edit it.");
	refresh = gtk_button_new_from_icon_name("view-refresh-symbolic");
	gtk_widget_add_css_class(refresh, "flat");
	gtk_widget_set_valign(refresh, GTK_ALIGN_CENTER);
	gtk_widget_set_tooltip_text(refresh, "Run the blocks again");
	g_signal_connect(refresh, "clicked", G_CALLBACK(on_preview_refresh), pg);
	adw_preferences_group_set_header_suffix(ADW_PREFERENCES_GROUP(preview_group), refresh);
	adw_preferences_group_add(ADW_PREFERENCES_GROUP(preview_group), preview_new(pg));
	/* a group lists its rows before other widgets, so the switch needs its own group to
	 * sit under the preview */
	live_group = adw_preferences_group_new();
	pg->live_row = adw_switch_row_new();
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(pg->live_row), "Show live output");
	adw_action_row_set_subtitle(ADW_ACTION_ROW(pg->live_row),
				    "Runs each block once to show what it prints. Some blocks, "
				    "like volume, also pop up a notification.");
	adw_switch_row_set_active(ADW_SWITCH_ROW(pg->live_row), pg->live);
	g_signal_connect(pg->live_row, "notify::active", G_CALLBACK(on_live_toggled), pg);
	adw_preferences_group_add(ADW_PREFERENCES_GROUP(live_group), pg->live_row);

	pg->notice_group = adw_preferences_group_new();
	pg->active_group = adw_preferences_group_new();
	adw_preferences_group_set_title(ADW_PREFERENCES_GROUP(pg->active_group), "In the bar");
	pg->avail_group = adw_preferences_group_new();
	adw_preferences_group_set_title(ADW_PREFERENCES_GROUP(pg->avail_group), "Available");
	adw_preferences_group_set_description(ADW_PREFERENCES_GROUP(pg->avail_group),
					      "Blocks in your statusbar folder and the ones phyOS "
					      "ships that are not in the bar");

	adw_preferences_page_add(ADW_PREFERENCES_PAGE(prefs),
				 ADW_PREFERENCES_GROUP(preview_group));
	adw_preferences_page_add(ADW_PREFERENCES_PAGE(prefs), ADW_PREFERENCES_GROUP(live_group));
	adw_preferences_page_add(ADW_PREFERENCES_PAGE(prefs),
				 ADW_PREFERENCES_GROUP(font_group_new(pg)));
	adw_preferences_page_add(ADW_PREFERENCES_PAGE(prefs),
				 ADW_PREFERENCES_GROUP(pg->notice_group));
	adw_preferences_page_add(ADW_PREFERENCES_PAGE(prefs),
				 ADW_PREFERENCES_GROUP(pg->active_group));
	adw_preferences_page_add(ADW_PREFERENCES_PAGE(prefs),
				 ADW_PREFERENCES_GROUP(pg->avail_group));

	pg->empty = adw_status_page_new();
	adw_status_page_set_icon_name(ADW_STATUS_PAGE(pg->empty), "ps-bar-symbolic");
	adw_status_page_set_title(ADW_STATUS_PAGE(pg->empty), "No status bar blocks found");

	pg->stack = gtk_stack_new();
	gtk_stack_set_transition_type(GTK_STACK(pg->stack), GTK_STACK_TRANSITION_TYPE_CROSSFADE);
	gtk_stack_add_named(GTK_STACK(pg->stack), prefs, "list");
	gtk_stack_add_named(GTK_STACK(pg->stack), pg->empty, "empty");
	gtk_widget_set_vexpand(pg->stack, TRUE);

	gtk_box_append(GTK_BOX(pg->root), pg->stack);
	gtk_box_append(GTK_BOX(pg->root), apply_bar_new(pg));

	/* the font first: the apply bar looks at both */
	font_load(pg);
	load(pg);
	watch(pg);
	return pg->root;
}
