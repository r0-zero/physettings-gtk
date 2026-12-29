/*
 * page_picom — the compositor page: backend, vsync, animations, fading and shadows in
 * picom.conf. It replaces the old physettings Animations tab.
 *
 * The page keeps a struct picom (see picom.h) as the working copy. Every edit changes that
 * copy and shows the apply bar; Apply writes picom.conf in place and asks picom to reload it
 * (SIGUSR1), Revert reads the file again. The file is watched, so edits made by hand while
 * the page has no unsaved changes show up here.
 */
#include "page_picom.h"

#include <adwaita.h>
#include <errno.h>
#include <string.h>

#include "picom.h"
#include "window.h"

#define SELF_WRITE_US (1500 * G_USEC_PER_SEC / 1000)

/* what picom does when a setting is not in the file */
static const struct {
	enum picom_key key;
	const char *value;
} fallbacks[] = {
	{ PICOM_BACKEND, "xrender" },
	{ PICOM_VSYNC, "false" },
	{ PICOM_SHADOW, "false" },
	{ PICOM_SHADOW_RADIUS, "12" },
	{ PICOM_FADING, "false" },
	{ PICOM_ANIMATIONS, "false" },
	{ PICOM_STIFFNESS_IN_TAG, "200.0" },
	{ PICOM_STIFFNESS_TAG_CHANGE, "200.0" },
	{ PICOM_ANIM_OPEN, "none" },
	{ PICOM_ANIM_UNMAP, "none" },
	{ PICOM_ANIM_PREV_TAG, "none" },
	{ PICOM_ANIM_NEXT_TAG, "none" },
	{ PICOM_FADE_NEXT_TAG, "false" },
	{ PICOM_FADE_PREV_TAG, "false" },
};

static const struct {
	const char *name, *text;
} anim_info[] = {
	{ "none", "No animation" },
	{ "fly-in", "Flies in from a random side of the screen" },
	{ "maximize", "Grows from the screen centre to its place" },
	{ "minimize", "Shrinks from its place to the screen centre" },
	{ "slide-in-center", "Slides down from the top centre to its place" },
	{ "slide-out-center", "Slides to the top centre of the screen" },
	{ "slide-left", "Slides in leftwards from the rightmost window" },
	{ "slide-right", "Slides in rightwards from the leftmost window" },
	{ "slide-down", "Slides down from the top of the screen" },
	{ "slide-up", "Slides up to the top of the screen" },
	{ "squeeze", "Opens or closes from its middle, like a blink" },
	{ "squeeze-bottom", "Like squeeze, starting from the bottom edge" },
	{ "zoom", "Grows or shrinks from its own centre" },
	{ "glx", "OpenGL, needed for most effects" },
	{ "xrender", "X Render, slower but works everywhere" },
	{ "xr_glx_hybrid", "X Render with OpenGL presenting" },
	{ "egl", "OpenGL through EGL" },
};

struct page {
	GtkWidget *root;
	GtkWidget *stack;       /* "prefs" or "error" */
	GtkWidget *error;
	GtkWidget *notice_group;
	GtkWidget *file_row;
	GtkWidget *rows[PICOM_NKEYS];
	GtkWidget *anim_rows[6]; /* greyed out while animations are off */
	GtkWidget *fade_rows[2];
	GtkWidget *revealer;
	GtkWidget *apply_sub;
	GFileMonitor *monitor;
	struct picom picom;
	char *path;
	gboolean loaded;
	gboolean exists;        /* picom.conf is on disk; otherwise Apply creates it */
	gboolean syncing;       /* widgets are being set from the model */
	gint64 saved_at;
	guint reload_id;
};

static const char *
fallback(enum picom_key k)
{
	size_t i;

	for (i = 0; i < G_N_ELEMENTS(fallbacks); i++)
		if (fallbacks[i].key == k)
			return fallbacks[i].value;
	return "";
}

static const char *
value_of(struct page *pg, enum picom_key k)
{
	const char *v = picom_get(&pg->picom, k);

	return v ? v : fallback(k);
}

static const char *
info_of(const char *name)
{
	size_t i;

	for (i = 0; i < G_N_ELEMENTS(anim_info); i++)
		if (!strcmp(anim_info[i].name, name))
			return anim_info[i].text;
	return "Set by hand in picom.conf";
}

/* --- apply bar ------------------------------------------------------------ */

static gboolean
has_changes(struct page *pg)
{
	g_autofree char *out = NULL;

	if (!pg->loaded || picom_dirty_count(&pg->picom) == 0)
		return FALSE;
	out = picom_render(&pg->picom);
	return g_strcmp0(out, pg->picom.text) != 0;
}

static void
update_apply(struct page *pg)
{
	gtk_revealer_set_reveal_child(GTK_REVEALER(pg->revealer), has_changes(pg));
	gtk_label_set_text(GTK_LABEL(pg->apply_sub),
			   pg->exists ? "picom reloads its config when you apply"
				      : "picom.conf is created when you apply");
}

static void
update_sensitive(struct page *pg)
{
	gboolean anim = picom_get_bool(&pg->picom, PICOM_ANIMATIONS, 0);
	gboolean fade = picom_get_bool(&pg->picom, PICOM_FADING, 0);
	gboolean shadow = picom_get_bool(&pg->picom, PICOM_SHADOW, 0);
	size_t i;

	for (i = 0; i < G_N_ELEMENTS(pg->anim_rows); i++)
		gtk_widget_set_sensitive(pg->anim_rows[i], anim);
	for (i = 0; i < G_N_ELEMENTS(pg->fade_rows); i++)
		gtk_widget_set_sensitive(pg->fade_rows[i], fade);
	gtk_widget_set_sensitive(pg->rows[PICOM_SHADOW_RADIUS], shadow);
}

static void
changed(struct page *pg)
{
	update_sensitive(pg);
	update_apply(pg);
}

/* --- rows -------------------------------------------------------------------- */

static enum picom_key
row_key(gpointer obj)
{
	return (enum picom_key)GPOINTER_TO_INT(g_object_get_data(G_OBJECT(obj), "ps-key"));
}

static void
on_switch(GObject *row, GParamSpec *pspec, gpointer data)
{
	struct page *pg = data;

	if (pg->syncing)
		return;
	picom_set_bool(&pg->picom, row_key(row), adw_switch_row_get_active(ADW_SWITCH_ROW(row)));
	changed(pg);
}

static void
on_spin(GObject *row, GParamSpec *pspec, gpointer data)
{
	struct page *pg = data;

	if (pg->syncing)
		return;
	picom_set_number(&pg->picom, row_key(row), adw_spin_row_get_value(ADW_SPIN_ROW(row)));
	changed(pg);
}

static const char *
combo_selected(AdwComboRow *row)
{
	GtkStringObject *item = adw_combo_row_get_selected_item(row);

	return item ? gtk_string_object_get_string(item) : NULL;
}

static void
on_combo(GObject *row, GParamSpec *pspec, gpointer data)
{
	struct page *pg = data;
	const char *v = combo_selected(ADW_COMBO_ROW(row));

	if (!v)
		return;
	adw_action_row_set_subtitle(ADW_ACTION_ROW(row), info_of(v));
	if (pg->syncing)
		return;
	picom_set(&pg->picom, row_key(row), v);
	changed(pg);
}

static GtkWidget *
switch_row(struct page *pg, enum picom_key k, const char *title, const char *subtitle)
{
	GtkWidget *row = adw_switch_row_new();

	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), title);
	if (subtitle)
		adw_action_row_set_subtitle(ADW_ACTION_ROW(row), subtitle);
	g_object_set_data(G_OBJECT(row), "ps-key", GINT_TO_POINTER(k));
	g_signal_connect(row, "notify::active", G_CALLBACK(on_switch), pg);
	pg->rows[k] = row;
	return row;
}

static GtkWidget *
spin_row(struct page *pg, enum picom_key k, const char *title, const char *subtitle,
	 double min, double max, double step)
{
	GtkWidget *row = adw_spin_row_new_with_range(min, max, step);

	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), title);
	if (subtitle)
		adw_action_row_set_subtitle(ADW_ACTION_ROW(row), subtitle);
	g_object_set_data(G_OBJECT(row), "ps-key", GINT_TO_POINTER(k));
	g_signal_connect(row, "notify::value", G_CALLBACK(on_spin), pg);
	pg->rows[k] = row;
	return row;
}

static GtkWidget *
combo_row(struct page *pg, enum picom_key k, const char *title)
{
	GtkWidget *row = adw_combo_row_new();

	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), title);
	g_object_set_data(G_OBJECT(row), "ps-key", GINT_TO_POINTER(k));
	g_signal_connect(row, "notify::selected", G_CALLBACK(on_combo), pg);
	pg->rows[k] = row;
	return row;
}

/* fills a combo with picom's choices, plus the file's value first when it is not one of them */
static void
sync_combo(struct page *pg, enum picom_key k)
{
	AdwComboRow *row = ADW_COMBO_ROW(pg->rows[k]);
	const char *cur = value_of(pg, k);
	g_autoptr(GtkStringList) list = gtk_string_list_new(NULL);
	const char *const *choices;
	size_t n, i, sel = 0;
	gboolean known = FALSE;

	choices = picom_choices(k, &n);
	for (i = 0; i < n; i++)
		known |= !strcmp(choices[i], cur);
	if (!known)
		gtk_string_list_append(list, cur);
	for (i = 0; i < n; i++) {
		if (!strcmp(choices[i], cur))
			sel = known ? i : 0;
		gtk_string_list_append(list, choices[i]);
	}
	adw_combo_row_set_model(row, G_LIST_MODEL(list));
	adw_combo_row_set_selected(row, (guint)sel);
	adw_action_row_set_subtitle(ADW_ACTION_ROW(row), info_of(cur));
}

static void
sync_widgets(struct page *pg)
{
	size_t k;

	pg->syncing = TRUE;
	for (k = 0; k < PICOM_NKEYS; k++) {
		GtkWidget *row = pg->rows[k];

		if (ADW_IS_SWITCH_ROW(row))
			adw_switch_row_set_active(ADW_SWITCH_ROW(row),
						  !strcmp(value_of(pg, (enum picom_key)k), "true"));
		else if (ADW_IS_SPIN_ROW(row))
			adw_spin_row_set_value(ADW_SPIN_ROW(row),
					       g_ascii_strtod(value_of(pg, (enum picom_key)k),
							      NULL));
		else if (ADW_IS_COMBO_ROW(row))
			sync_combo(pg, (enum picom_key)k);
	}
	pg->syncing = FALSE;
}

/* --- loading and saving -------------------------------------------------------- */

static void
show_error(struct page *pg, const char *title, const char *desc)
{
	adw_status_page_set_title(ADW_STATUS_PAGE(pg->error), title);
	adw_status_page_set_description(ADW_STATUS_PAGE(pg->error), desc);
	gtk_stack_set_visible_child_name(GTK_STACK(pg->stack), "error");
	gtk_revealer_set_reveal_child(GTK_REVEALER(pg->revealer), FALSE);
}

static void
load(struct page *pg)
{
	if (pg->loaded)
		picom_free(&pg->picom);
	pg->loaded = FALSE;

	if (!pg->path) {
		show_error(pg, "Can't find picom.conf", "Neither XDG_CONFIG_HOME nor HOME is set.");
		return;
	}
	if (picom_load(&pg->picom, pg->path) == 0) {
		pg->exists = TRUE;
	} else if (errno == ENOENT) {
		/* start from picom's defaults; Apply writes the file */
		picom_parse(&pg->picom, "");
		pg->picom.path = strdup(pg->path);
		pg->exists = FALSE;
	} else {
		g_autofree char *desc = g_strdup_printf("%s: %s", pg->path, g_strerror(errno));

		show_error(pg, "Can't read picom.conf", desc);
		return;
	}
	pg->loaded = TRUE;
	gtk_widget_set_visible(pg->notice_group, !pg->exists);
	adw_action_row_set_subtitle(ADW_ACTION_ROW(pg->file_row), pg->path);
	sync_widgets(pg);
	gtk_stack_set_visible_child_name(GTK_STACK(pg->stack), "prefs");
	changed(pg);
}

static void
reload_picom(struct page *pg)
{
	g_autofree char *pkill = g_find_program_in_path("pkill");
	const char *argv[] = { "pkill", "-USR1", "-x", "picom", NULL };
	int status = 0;

	if (!pkill || !g_spawn_sync(NULL, (char **)argv, NULL, G_SPAWN_SEARCH_PATH |
				    G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL,
				    NULL, NULL, NULL, NULL, &status, NULL)) {
		ps_toast(pg->root, "Saved. Restart picom to use the new settings");
		return;
	}
	if (g_spawn_check_wait_status(status, NULL))
		ps_toast(pg->root, "Compositor updated");
	else
		ps_toast(pg->root, "Saved. picom isn't running, it uses these when it starts");
}

static void
on_apply(GtkButton *btn, gpointer data)
{
	struct page *pg = data;
	g_autofree char *dir = NULL;

	if (!pg->loaded)
		return;
	dir = g_path_get_dirname(pg->path);
	g_mkdir_with_parents(dir, 0755);
	pg->saved_at = g_get_monotonic_time();
	if (picom_save(&pg->picom) != 0) {
		g_autofree char *msg = g_strdup_printf("Couldn't save picom.conf: %s",
						       g_strerror(errno));

		ps_toast(pg->root, msg);
		return;
	}
	pg->exists = TRUE;
	gtk_widget_set_visible(pg->notice_group, FALSE);
	changed(pg);
	reload_picom(pg);
}

static void
on_revert(GtkButton *btn, gpointer data)
{
	load(data);
}

static gboolean
reload_cb(gpointer data)
{
	struct page *pg = data;

	pg->reload_id = 0;
	if (!has_changes(pg))
		load(pg);
	return G_SOURCE_REMOVE;
}

static void
on_monitor(GFileMonitor *m, GFile *file, GFile *other, GFileMonitorEvent ev, gpointer data)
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
watch(struct page *pg)
{
	g_autoptr(GFile) f = NULL;

	if (!pg->path)
		return;
	f = g_file_new_for_path(pg->path);
	pg->monitor = g_file_monitor_file(f, G_FILE_MONITOR_WATCH_MOVES, NULL, NULL);
	if (pg->monitor)
		g_signal_connect(pg->monitor, "changed", G_CALLBACK(on_monitor), pg);
}

static void
on_open_file(AdwActionRow *row, gpointer data)
{
	struct page *pg = data;
	g_autoptr(GFile) f = NULL;
	g_autoptr(GtkFileLauncher) l = NULL;
	GtkRoot *root = gtk_widget_get_root(GTK_WIDGET(row));

	if (!pg->exists) {
		ps_toast(pg->root, "picom.conf doesn't exist yet, apply once to create it");
		return;
	}
	f = g_file_new_for_path(pg->path);
	l = gtk_file_launcher_new(f);
	gtk_file_launcher_launch(l, GTK_IS_WINDOW(root) ? GTK_WINDOW(root) : NULL, NULL, NULL,
				 NULL);
}

/* --- building ------------------------------------------------------------------ */

static GtkWidget *
apply_bar_new(struct page *pg)
{
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12), *text, *title, *revert, *apply;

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
	apply = gtk_button_new_with_mnemonic("_Apply");
	gtk_widget_add_css_class(apply, "suggested-action");
	gtk_widget_add_css_class(apply, "pill");
	gtk_widget_set_valign(apply, GTK_ALIGN_CENTER);
	g_signal_connect(apply, "clicked", G_CALLBACK(on_apply), pg);

	gtk_box_append(GTK_BOX(box), text);
	gtk_box_append(GTK_BOX(box), revert);
	gtk_box_append(GTK_BOX(box), apply);

	pg->revealer = gtk_revealer_new();
	gtk_revealer_set_transition_type(GTK_REVEALER(pg->revealer),
					 GTK_REVEALER_TRANSITION_TYPE_SLIDE_UP);
	gtk_revealer_set_transition_duration(GTK_REVEALER(pg->revealer), 240);
	gtk_revealer_set_child(GTK_REVEALER(pg->revealer), box);
	return pg->revealer;
}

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

static void
page_free(gpointer data)
{
	struct page *pg = data;

	g_clear_handle_id(&pg->reload_id, g_source_remove);
	if (pg->monitor)
		g_signal_handlers_disconnect_by_data(pg->monitor, pg);
	g_clear_object(&pg->monitor);
	if (pg->loaded)
		picom_free(&pg->picom);
	g_free(pg->path);
	g_free(pg);
}

GtkWidget *
page_picom_new(void)
{
	struct page *pg = g_new0(struct page, 1);
	GtkWidget *prefs, *render, *anim, *fade, *shadow, *file, *notice, *row;

	pg->path = picom_default_path();
	pg->root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	g_object_set_data_full(G_OBJECT(pg->root), "ps-page", pg, page_free);

	prefs = adw_preferences_page_new();
	gtk_widget_set_vexpand(prefs, TRUE);

	pg->notice_group = group_new(NULL, NULL);
	notice = adw_action_row_new();
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(notice), "No picom.conf yet");
	adw_action_row_set_subtitle(ADW_ACTION_ROW(notice),
				    "These are picom's defaults. Apply writes them to a new file.");
	adw_action_row_add_prefix(ADW_ACTION_ROW(notice),
				  gtk_image_new_from_icon_name("dialog-information-symbolic"));
	ADD(pg->notice_group, notice);

	render = group_new("Rendering", NULL);
	ADD(render, combo_row(pg, PICOM_BACKEND, "Backend"));
	ADD(render, switch_row(pg, PICOM_VSYNC, "VSync", "Stops tearing, adds a frame of delay"));

	anim = group_new("Animations", "How windows move when they open, close and change tags");
	ADD(anim, switch_row(pg, PICOM_ANIMATIONS, "Animations", NULL));
	pg->anim_rows[0] = spin_row(pg, PICOM_STIFFNESS_IN_TAG, "Speed inside a tag",
				    "Higher is faster", 30, 250, 1);
	pg->anim_rows[1] = spin_row(pg, PICOM_STIFFNESS_TAG_CHANGE, "Speed on tag change",
				    "Higher is faster", 30, 250, 1);
	pg->anim_rows[2] = combo_row(pg, PICOM_ANIM_OPEN, "Opening a window");
	pg->anim_rows[3] = combo_row(pg, PICOM_ANIM_UNMAP, "Closing a window");
	pg->anim_rows[4] = combo_row(pg, PICOM_ANIM_NEXT_TAG, "Going to the next tag");
	pg->anim_rows[5] = combo_row(pg, PICOM_ANIM_PREV_TAG, "Leaving for the previous tag");
	for (size_t i = 0; i < G_N_ELEMENTS(pg->anim_rows); i++)
		ADD(anim, pg->anim_rows[i]);

	fade = group_new("Fading", NULL);
	ADD(fade, switch_row(pg, PICOM_FADING, "Fade windows in and out", NULL));
	pg->fade_rows[0] = switch_row(pg, PICOM_FADE_NEXT_TAG, "Fade on the next tag", NULL);
	pg->fade_rows[1] = switch_row(pg, PICOM_FADE_PREV_TAG, "Fade on the previous tag", NULL);
	ADD(fade, pg->fade_rows[0]);
	ADD(fade, pg->fade_rows[1]);

	shadow = group_new("Shadows", NULL);
	ADD(shadow, switch_row(pg, PICOM_SHADOW, "Window shadows", NULL));
	ADD(shadow, spin_row(pg, PICOM_SHADOW_RADIUS, "Shadow radius", "In pixels", 0, 100, 1));

	file = group_new(NULL, "Only these settings are changed. Comments, rules and everything "
			       "else in the file stay as they are, and the old file is kept as "
			       "picom.conf.bak.");
	pg->file_row = row = adw_action_row_new();
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), "Config file");
	adw_action_row_add_suffix(ADW_ACTION_ROW(row),
				  gtk_image_new_from_icon_name("document-edit-symbolic"));
	gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(row), TRUE);
	g_signal_connect(row, "activated", G_CALLBACK(on_open_file), pg);
	ADD(file, row);

	adw_preferences_page_add(ADW_PREFERENCES_PAGE(prefs),
				 ADW_PREFERENCES_GROUP(pg->notice_group));
	adw_preferences_page_add(ADW_PREFERENCES_PAGE(prefs), ADW_PREFERENCES_GROUP(render));
	adw_preferences_page_add(ADW_PREFERENCES_PAGE(prefs), ADW_PREFERENCES_GROUP(anim));
	adw_preferences_page_add(ADW_PREFERENCES_PAGE(prefs), ADW_PREFERENCES_GROUP(fade));
	adw_preferences_page_add(ADW_PREFERENCES_PAGE(prefs), ADW_PREFERENCES_GROUP(shadow));
	adw_preferences_page_add(ADW_PREFERENCES_PAGE(prefs), ADW_PREFERENCES_GROUP(file));

	pg->error = adw_status_page_new();
	adw_status_page_set_icon_name(ADW_STATUS_PAGE(pg->error), "ps-picom-symbolic");

	pg->stack = gtk_stack_new();
	gtk_stack_set_transition_type(GTK_STACK(pg->stack), GTK_STACK_TRANSITION_TYPE_CROSSFADE);
	gtk_stack_add_named(GTK_STACK(pg->stack), prefs, "prefs");
	gtk_stack_add_named(GTK_STACK(pg->stack), pg->error, "error");
	gtk_widget_set_vexpand(pg->stack, TRUE);

	gtk_box_append(GTK_BOX(pg->root), pg->stack);
	gtk_box_append(GTK_BOX(pg->root), apply_bar_new(pg));

	load(pg);
	watch(pg);
	return pg->root;
}
