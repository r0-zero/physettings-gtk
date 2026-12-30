/*
 * page_fonts — the default fonts: sans-serif, serif, monospace and emoji, and the font GTK
 * apps use for their interface.
 *
 * Each generic family has a row listing the installed fonts that fit it (fontconfig's list),
 * each shown in its own face, with search. A preview at the top shows sample text in the
 * fonts picked, before anything is saved. Apply writes physettings' own fontconfig file in
 * ~/.config/fontconfig/conf.d (see fonts.h) and, when "GTK apps follow sans-serif" is on,
 * gtk-font-name in gtk-3.0 and gtk-4.0 settings.ini. Revert reads both again.
 *
 * Fontconfig reads its configuration when an app starts, so no cache needs rebuilding:
 * apps opened after Apply use the new fonts, and this window reloads its own fonts at once.
 *
 * What a generic family resolves to is asked of fc-match, twice: as things are now, and with
 * an empty user config folder, which is what "System default" means (the system's rules
 * without physettings' file).
 */
#include "page_fonts.h"

#include <adwaita.h>
#include <errno.h>
#include <fontconfig/fontconfig.h>
#include <glib/gstdio.h>
#include <string.h>

#include "conffile.h"
#include "fonts.h"
#include "window.h"

#define SELF_WRITE_US (1500 * G_USEC_PER_SEC / 1000)
#define DEFAULT_SIZE 10.0
#define SYSTEM_DEFAULT "System default"

static const char *const titles[FONT_NROLES] = { "Sans-serif", "Serif", "Monospace", "Emoji" };

static const char *const samples[FONT_NROLES] = {
	"Pijamalı hasta yağız şoföre çabucak güvendi. The quick brown fox jumps.",
	"Sphinx of black quartz, judge my vow. Ağır ışık çömezi.",
	"int main(void) { return 0; }   0O 1lI |{}[]",
	"😀 🎉 🚀 ❤️ 👍 🔥 ✅ 🐧",
};

static const char *const gtkdirs[] = { "gtk-4.0", "gtk-3.0" };

struct page {
	GtkWidget *root;
	GtkWidget *rows[FONT_NROLES];
	GtkWidget *captions[FONT_NROLES];
	GtkWidget *previews[FONT_NROLES];
	GtkWidget *gtk_row;
	GtkWidget *size_row;
	GtkWidget *file_row;
	GtkWidget *revealer;
	GtkWidget *apply_sub;
	GtkStringList *lists[FONT_NROLES];
	char *path;
	struct fontconf saved;  /* as on disk */
	struct fontconf work;   /* as picked */
	char *gtk_desc;         /* gtk-font-name as GTK reads it now, or NULL */
	gboolean gtk_follow;    /* gtk-font-name is a generic sans name */
	double gtk_size;
	char *now[FONT_NROLES]; /* what each generic resolves to now */
	char *sys[FONT_NROLES]; /* what it resolves to without physettings' file */
	char *empty_cfg;        /* empty XDG_CONFIG_HOME for the system lookups */
	GCancellable *cancel;
	GFileMonitor *monitor;
	gint64 saved_at;
	guint reload_id;
	guint generation;
	gboolean syncing;
};

/* --- installed fonts ------------------------------------------------------- */

static gboolean
looks_monospace(const char *family)
{
	static const char *const words[] = { "mono", "code", "consol", "courier", "terminal",
					     "fixed", "nerd font", " nf " };
	g_autofree char *low = g_utf8_strdown(family, -1);
	size_t i;

	for (i = 0; i < G_N_ELEMENTS(words); i++)
		if (strstr(low, words[i]))
			return TRUE;
	return g_str_has_suffix(low, " nf");
}

static int
compare_names(gconstpointer a, gconstpointer b)
{
	return g_utf8_collate(*(char *const *)a, *(char *const *)b);
}

static gboolean
name_has(const char *family, const char *word)
{
	g_autofree char *low = g_utf8_strdown(family, -1);

	return strstr(low, word) != NULL;
}

/* icon fonts that put icons on letters; phyOS installs these as fallbacks for bar icons */
static gboolean
is_icon_font(const char *family)
{
	static const char *const words[] = { "icon", "icomoon", "symbols nerd", "feather" };
	g_autofree char *low = g_utf8_strdown(family, -1);
	size_t i;

	for (i = 0; i < G_N_ELEMENTS(words); i++)
		if (strstr(low, words[i]))
			return TRUE;
	return !strcmp(low, "material");
}

/* any of the font's family names (a font can have several, "Iosevka" and "Iosevka Nerd Font") */
static gboolean
any_name_looks_monospace(FcPattern *p)
{
	FcChar8 *fam;
	int i;

	for (i = 0; FcPatternGetString(p, FC_FAMILY, i, &fam) == FcResultMatch; i++)
		if (looks_monospace((const char *)fam))
			return TRUE;
	return FALSE;
}

/*
 * the families that fit each role, sorted. Text fonts have "a", "A" and "0", are not color
 * fonts and are not icon fonts. Fontconfig marks few Nerd Fonts as fixed-width, so a font
 * counts as monospace when it is marked or one of its names says so. Emoji fonts are color
 * fonts, or have U+1F600 and say emoji in their name (plain text fonts such as DejaVu Sans
 * also have a few emoji, but nobody wants them as the emoji font).
 */
static void
list_families(GPtrArray *out[FONT_NROLES])
{
	FcPattern *pat = FcPatternCreate();
	FcObjectSet *os = FcObjectSetBuild(FC_FAMILY, FC_SPACING, FC_COLOR, FC_CHARSET, NULL);
	FcFontSet *fs = FcFontList(NULL, pat, os);
	GHashTable *seen[FONT_NROLES];
	int i, r;

	for (r = 0; r < FONT_NROLES; r++) {
		out[r] = g_ptr_array_new_with_free_func(g_free);
		seen[r] = g_hash_table_new(g_str_hash, g_str_equal);
	}
	for (i = 0; fs && i < fs->nfont; i++) {
		FcPattern *p = fs->fonts[i];
		FcChar8 *fam = NULL;
		FcCharSet *cs = NULL;
		FcBool color = FcFalse;
		int spacing = FC_PROPORTIONAL;
		gboolean text, emoji, mono;

		if (FcPatternGetString(p, FC_FAMILY, 0, &fam) != FcResultMatch || !fam ||
		    fam[0] == '.' || !g_utf8_validate((const char *)fam, -1, NULL))
			continue;
		FcPatternGetCharSet(p, FC_CHARSET, 0, &cs);
		FcPatternGetBool(p, FC_COLOR, 0, &color);
		FcPatternGetInteger(p, FC_SPACING, 0, &spacing);
		text = cs && FcCharSetHasChar(cs, 'a') && FcCharSetHasChar(cs, 'A') &&
		       FcCharSetHasChar(cs, '0') && !color && !is_icon_font((const char *)fam);
		emoji = color || (cs && FcCharSetHasChar(cs, 0x1F600) && name_has((const char *)fam,
										   "emoji"));
		mono = text && (spacing >= FC_DUAL || any_name_looks_monospace(p));
		for (r = 0; r < FONT_NROLES; r++) {
			gboolean fits = r == FONT_EMOJI ? emoji : r == FONT_MONO ? mono : text;

			if (!fits || g_hash_table_contains(seen[r], fam))
				continue;
			g_ptr_array_add(out[r], g_strdup((const char *)fam));
			g_hash_table_add(seen[r], out[r]->pdata[out[r]->len - 1]);
		}
	}
	for (r = 0; r < FONT_NROLES; r++) {
		g_ptr_array_sort(out[r], compare_names);
		g_hash_table_unref(seen[r]);
	}
	if (fs)
		FcFontSetDestroy(fs);
	FcObjectSetDestroy(os);
	FcPatternDestroy(pat);
}

/* --- resolving the generic families ------------------------------------------- */

struct lookup {
	struct page *pg;
	guint generation;
	gboolean system;
};

static void update_view(struct page *pg);

static void
lookup_done(GObject *src, GAsyncResult *res, gpointer data)
{
	struct lookup *lk = data;
	g_autofree char *out = NULL;
	g_autoptr(GError) err = NULL;
	g_auto(GStrv) lines = NULL;
	struct page *pg = lk->pg;
	int r;

	if (!g_subprocess_communicate_utf8_finish(G_SUBPROCESS(src), res, &out, NULL, &err) ||
	    g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED) ||
	    lk->generation != pg->generation) {
		g_free(lk);
		return;
	}
	lines = g_strsplit(out ? out : "", "\n", -1);
	for (r = 0; r < FONT_NROLES && lines[r]; r++) {
		char **slot = lk->system ? &pg->sys[r] : &pg->now[r];

		g_free(*slot);
		*slot = *g_strstrip(lines[r]) ? g_strdup(lines[r]) : NULL;
	}
	g_free(lk);
	update_view(pg);
}

/* asks fc-match what each generic family resolves to, in the background */
static void
lookup(struct page *pg, gboolean system)
{
	static const char script[] =
		"for g in sans-serif serif monospace emoji; do "
		"fc-match -f '%{family[0]}\\n' \"$g\" 2>/dev/null || echo; done";
	g_autoptr(GSubprocessLauncher) l =
		g_subprocess_launcher_new(G_SUBPROCESS_FLAGS_STDOUT_PIPE |
					  G_SUBPROCESS_FLAGS_STDERR_SILENCE);
	g_autoptr(GSubprocess) p = NULL;
	struct lookup *lk;

	if (system) {
		if (!pg->empty_cfg)
			return;
		g_subprocess_launcher_setenv(l, "XDG_CONFIG_HOME", pg->empty_cfg, TRUE);
	}
	p = g_subprocess_launcher_spawn(l, NULL, "sh", "-c", script, NULL);
	if (!p)
		return;
	lk = g_new0(struct lookup, 1);
	lk->pg = pg;
	lk->generation = pg->generation;
	lk->system = system;
	g_subprocess_communicate_utf8_async(p, NULL, pg->cancel, lookup_done, lk);
}

/* --- view ------------------------------------------------------------------- */

/* the family the preview of a role uses: the pick, or what the system default resolves to */
static const char *
preview_family(struct page *pg, enum font_role r)
{
	if (pg->work.family[r])
		return pg->work.family[r];
	return pg->sys[r] ? pg->sys[r] : font_role_generic(r);
}

static gboolean
gtk_changed(struct page *pg)
{
	gboolean on = adw_switch_row_get_active(ADW_SWITCH_ROW(pg->gtk_row));
	double size = adw_spin_row_get_value(ADW_SPIN_ROW(pg->size_row));

	return on && !(pg->gtk_follow && G_APPROX_VALUE(size, pg->gtk_size, 0.01));
}

static gboolean
has_changes(struct page *pg)
{
	return !fontconf_equal(&pg->saved, &pg->work) || gtk_changed(pg);
}

static void
set_family_attr(GtkWidget *label, const char *family, double size)
{
	PangoAttrList *attrs = pango_attr_list_new();

	pango_attr_list_insert(attrs, pango_attr_family_new(family));
	if (size > 0)
		pango_attr_list_insert(attrs, pango_attr_size_new((int)(size * PANGO_SCALE)));
	gtk_label_set_attributes(GTK_LABEL(label), attrs);
	pango_attr_list_unref(attrs);
}

static void
update_view(struct page *pg)
{
	int r;

	for (r = 0; r < FONT_NROLES; r++) {
		const char *fam = preview_family(pg, (enum font_role)r);
		g_autofree char *cap = NULL, *sub = NULL;
		double size = r == FONT_EMOJI ? 20 : r == FONT_SANS ? 15 : 13;

		if (pg->work.family[r])
			cap = g_strdup_printf("%s · %s", titles[r], fam);
		else
			cap = g_strdup_printf("%s · system default (%s)", titles[r], fam);
		gtk_label_set_text(GTK_LABEL(pg->captions[r]), cap);
		set_family_attr(pg->previews[r], fam, size);

		if (pg->now[r])
			sub = g_strdup_printf("Apps use %s now", pg->now[r]);
		adw_action_row_set_subtitle(ADW_ACTION_ROW(pg->rows[r]), sub ? sub : "");
	}

	{
		g_autofree char *sub = NULL;

		if (!pg->gtk_desc)
			sub = g_strdup("gtk-font-name isn't set, GTK uses its own default");
		else if (pg->gtk_follow)
			sub = g_strdup_printf("On now: gtk-font-name is \"%s\"", pg->gtk_desc);
		else
			sub = g_strdup_printf("GTK apps use \"%s\" now. Turn on to follow "
					      "sans-serif instead",
					      pg->gtk_desc);
		adw_action_row_set_subtitle(ADW_ACTION_ROW(pg->gtk_row), sub);
	}
	gtk_widget_set_sensitive(pg->size_row,
				 adw_switch_row_get_active(ADW_SWITCH_ROW(pg->gtk_row)));
	gtk_revealer_set_reveal_child(GTK_REVEALER(pg->revealer), has_changes(pg));
}

/* --- rows ------------------------------------------------------------------------ */

static void
on_pick(GObject *row, GParamSpec *pspec, gpointer data)
{
	struct page *pg = data;
	enum font_role r = (enum font_role)GPOINTER_TO_INT(g_object_get_data(row, "ps-role"));
	guint sel = adw_combo_row_get_selected(ADW_COMBO_ROW(row));

	if (pg->syncing || sel == GTK_INVALID_LIST_POSITION)
		return;
	fontconf_set(&pg->work, r,
		     sel == 0 ? NULL : gtk_string_list_get_string(pg->lists[r], sel));
	update_view(pg);
}

static void
on_gtk_changed(GObject *obj, GParamSpec *pspec, gpointer data)
{
	struct page *pg = data;

	if (!pg->syncing)
		update_view(pg);
}

static void
item_setup(GtkSignalListItemFactory *f, GtkListItem *item, gpointer data)
{
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12), *name, *sample;

	name = gtk_label_new(NULL);
	gtk_label_set_xalign(GTK_LABEL(name), 0);
	gtk_label_set_ellipsize(GTK_LABEL(name), PANGO_ELLIPSIZE_END);
	gtk_widget_set_hexpand(name, TRUE);
	sample = gtk_label_new(NULL);
	gtk_widget_add_css_class(sample, "font-sample");
	gtk_box_append(GTK_BOX(box), name);
	gtk_box_append(GTK_BOX(box), sample);
	gtk_list_item_set_child(item, box);
}

static void
item_bind(GtkSignalListItemFactory *f, GtkListItem *item, gpointer data)
{
	enum font_role r = (enum font_role)GPOINTER_TO_INT(data);
	GtkWidget *box = gtk_list_item_get_child(item);
	GtkWidget *name = gtk_widget_get_first_child(box);
	GtkWidget *sample = gtk_widget_get_next_sibling(name);
	GtkStringObject *obj = gtk_list_item_get_item(item);
	const char *fam = gtk_string_object_get_string(obj);
	/* by name, not position: search filters the list, so position 0 can be any font */
	gboolean is_default = !strcmp(fam, SYSTEM_DEFAULT);

	gtk_label_set_text(GTK_LABEL(name), fam);
	gtk_label_set_attributes(GTK_LABEL(name), NULL);
	gtk_widget_set_visible(sample, !is_default);
	if (is_default)
		return;
	if (r == FONT_EMOJI) {
		gtk_label_set_text(GTK_LABEL(sample), "😀 🎉 🚀");
		set_family_attr(sample, fam, 0);
	} else {
		/* the name in its own face; the sample shows the letters a picker looks for */
		set_family_attr(name, fam, 0);
		gtk_label_set_text(GTK_LABEL(sample), r == FONT_MONO ? "0O 1lI {}" : "Ag Şğ");
		set_family_attr(sample, fam, 0);
	}
}

static GtkWidget *
font_row_new(struct page *pg, enum font_role r)
{
	GtkWidget *row = adw_combo_row_new();
	g_autoptr(GtkListItemFactory) f = gtk_signal_list_item_factory_new();
	g_autoptr(GtkExpression) expr =
		gtk_property_expression_new(GTK_TYPE_STRING_OBJECT, NULL, "string");

	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), titles[r]);
	g_signal_connect(f, "setup", G_CALLBACK(item_setup), NULL);
	g_signal_connect(f, "bind", G_CALLBACK(item_bind), GINT_TO_POINTER(r));
	adw_combo_row_set_list_factory(ADW_COMBO_ROW(row), f);
	adw_combo_row_set_expression(ADW_COMBO_ROW(row), expr);
	adw_combo_row_set_enable_search(ADW_COMBO_ROW(row), TRUE);
	adw_combo_row_set_use_subtitle(ADW_COMBO_ROW(row), FALSE);
	g_object_set_data(G_OBJECT(row), "ps-role", GINT_TO_POINTER(r));
	g_signal_connect(row, "notify::selected", G_CALLBACK(on_pick), pg);
	pg->rows[r] = row;
	return row;
}

/* fills a row's list: "System default", the pick when it isn't installed, then the fonts */
static void
sync_row(struct page *pg, enum font_role r, GPtrArray *fams)
{
	const char *pick = pg->work.family[r];
	GtkStringList *list = gtk_string_list_new(NULL);
	guint sel = 0, i;

	gtk_string_list_append(list, SYSTEM_DEFAULT);
	if (pick) {
		for (i = 0; i < fams->len && !sel; i++)
			if (!strcmp(fams->pdata[i], pick))
				sel = i + 1;
		if (!sel) {
			gtk_string_list_append(list, pick);
			sel = 1;
		}
	}
	for (i = 0; i < fams->len; i++)
		gtk_string_list_append(list, fams->pdata[i]);
	g_set_object(&pg->lists[r], list);
	adw_combo_row_set_model(ADW_COMBO_ROW(pg->rows[r]), G_LIST_MODEL(list));
	adw_combo_row_set_selected(ADW_COMBO_ROW(pg->rows[r]), sel);
	g_object_unref(list);
}

/* --- loading and saving --------------------------------------------------------- */

static char *
read_gtk_font(void)
{
	size_t i;

	/* gtk-4.0 first: this app and most new ones are GTK4 */
	for (i = 0; i < G_N_ELEMENTS(gtkdirs); i++) {
		g_autofree char *path = gtkini_path(gtkdirs[i]);
		g_autofree char *text = path ? conffile_read(path) : NULL;
		char *v = gtkini_get(text, "gtk-font-name");

		if (v)
			return v;
	}
	return NULL;
}

static void
load(struct page *pg)
{
	GPtrArray *fams[FONT_NROLES];
	g_autofree char *fam = NULL;
	int r;

	fontconf_free(&pg->saved);
	fontconf_free(&pg->work);
	if (pg->path && fontconf_load(&pg->saved, pg->path) != 0) {
		g_autofree char *msg = g_strdup_printf("Couldn't read %s: %s", pg->path,
						       g_strerror(errno));

		ps_toast(pg->root, msg);
	}
	fontconf_copy(&pg->work, &pg->saved);

	g_free(pg->gtk_desc);
	pg->gtk_desc = read_gtk_font();
	fontdesc_split(pg->gtk_desc, &fam, &pg->gtk_size);
	pg->gtk_follow = pg->gtk_desc && fontdesc_is_generic_sans(fam);
	if (pg->gtk_size <= 0)
		pg->gtk_size = DEFAULT_SIZE;

	pg->syncing = TRUE;
	list_families(fams);
	for (r = 0; r < FONT_NROLES; r++) {
		sync_row(pg, (enum font_role)r, fams[r]);
		g_ptr_array_unref(fams[r]);
	}
	adw_switch_row_set_active(ADW_SWITCH_ROW(pg->gtk_row), pg->gtk_follow);
	adw_spin_row_set_value(ADW_SPIN_ROW(pg->size_row), pg->gtk_size);
	adw_action_row_set_subtitle(ADW_ACTION_ROW(pg->file_row),
				    pg->path ? pg->path : "HOME isn't set");
	pg->syncing = FALSE;

	pg->generation++;
	lookup(pg, FALSE);
	lookup(pg, TRUE);
	update_view(pg);
}

/* this window picks up the new fonts at once; other apps when they start */
static void
refresh_own_fonts(const char *gtk_font)
{
	GtkSettings *s = gtk_settings_get_default();

	if (!s)
		return;
	/* a new timestamp makes GTK reload fontconfig, as when an XSETTINGS manager says so */
	g_object_set(s, "gtk-fontconfig-timestamp", (guint)(g_get_real_time() / G_USEC_PER_SEC),
		     NULL);
	if (gtk_font)
		g_object_set(s, "gtk-font-name", gtk_font, NULL);
}

static gboolean
save_gtk_font(struct page *pg, const char *desc, GError **err)
{
	size_t i;

	for (i = 0; i < G_N_ELEMENTS(gtkdirs); i++) {
		g_autofree char *path = gtkini_path(gtkdirs[i]);
		g_autofree char *old = NULL, *text = NULL;

		if (!path)
			continue;
		old = conffile_read(path);
		text = gtkini_set(old, "gtk-font-name", desc);
		if (conffile_save(path, text, old, 0644) != 0) {
			g_set_error(err, G_FILE_ERROR, g_file_error_from_errno(errno),
				    "Couldn't save %s: %s", path, g_strerror(errno));
			return FALSE;
		}
	}
	return TRUE;
}

static void
on_apply(GtkButton *btn, gpointer data)
{
	struct page *pg = data;
	g_autofree char *desc = NULL;
	g_autoptr(GError) err = NULL;

	if (!pg->path)
		return;
	pg->saved_at = g_get_monotonic_time();
	if (!fontconf_equal(&pg->saved, &pg->work) && fontconf_save(&pg->work, pg->path) != 0) {
		g_autofree char *msg = g_strdup_printf("Couldn't save the fonts: %s",
						       g_strerror(errno));

		ps_toast(pg->root, msg);
		return;
	}
	if (gtk_changed(pg)) {
		desc = fontdesc_format("Sans", adw_spin_row_get_value(ADW_SPIN_ROW(pg->size_row)));
		if (!save_gtk_font(pg, desc, &err)) {
			ps_toast(pg->root, err->message);
			load(pg);
			return;
		}
	}
	refresh_own_fonts(desc);
	ps_toast(pg->root, "Fonts applied. Apps you open from now on use them");
	load(pg);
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
on_open_file(AdwActionRow *row, gpointer data)
{
	struct page *pg = data;
	g_autoptr(GFile) f = NULL;
	g_autoptr(GtkFileLauncher) l = NULL;
	GtkRoot *root = gtk_widget_get_root(GTK_WIDGET(row));

	if (!pg->path || !g_file_test(pg->path, G_FILE_TEST_EXISTS)) {
		ps_toast(pg->root, "No file yet: every font is the system default");
		return;
	}
	f = g_file_new_for_path(pg->path);
	l = gtk_file_launcher_new(f);
	gtk_file_launcher_launch(l, GTK_IS_WINDOW(root) ? GTK_WINDOW(root) : NULL, NULL, NULL,
				 NULL);
}

/* --- building ---------------------------------------------------------------------- */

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
	pg->apply_sub = gtk_label_new("Apps you open after Apply use the new fonts; open ones "
				      "keep theirs until they restart");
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
preview_new(struct page *pg)
{
	GtkWidget *card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 14);
	int r;

	gtk_widget_add_css_class(card, "card");
	gtk_widget_add_css_class(card, "font-preview");
	for (r = 0; r < FONT_NROLES; r++) {
		GtkWidget *line = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);

		pg->captions[r] = gtk_label_new(NULL);
		gtk_widget_add_css_class(pg->captions[r], "dim-label-small");
		gtk_label_set_xalign(GTK_LABEL(pg->captions[r]), 0);
		gtk_label_set_ellipsize(GTK_LABEL(pg->captions[r]), PANGO_ELLIPSIZE_END);
		pg->previews[r] = gtk_label_new(samples[r]);
		gtk_widget_add_css_class(pg->previews[r], "font-preview-text");
		gtk_label_set_xalign(GTK_LABEL(pg->previews[r]), 0);
		gtk_label_set_wrap(GTK_LABEL(pg->previews[r]), TRUE);
		gtk_label_set_selectable(GTK_LABEL(pg->previews[r]), TRUE);
		gtk_box_append(GTK_BOX(line), pg->captions[r]);
		gtk_box_append(GTK_BOX(line), pg->previews[r]);
		gtk_box_append(GTK_BOX(card), line);
	}
	return card;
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
	int r;

	g_cancellable_cancel(pg->cancel);
	g_clear_object(&pg->cancel);
	g_clear_handle_id(&pg->reload_id, g_source_remove);
	if (pg->monitor)
		g_signal_handlers_disconnect_by_data(pg->monitor, pg);
	g_clear_object(&pg->monitor);
	fontconf_free(&pg->saved);
	fontconf_free(&pg->work);
	for (r = 0; r < FONT_NROLES; r++) {
		g_clear_object(&pg->lists[r]);
		g_free(pg->now[r]);
		g_free(pg->sys[r]);
	}
	if (pg->empty_cfg)
		g_rmdir(pg->empty_cfg);
	g_free(pg->empty_cfg);
	g_free(pg->gtk_desc);
	g_free(pg->path);
	g_free(pg);
}

GtkWidget *
page_fonts_new(void)
{
	struct page *pg = g_new0(struct page, 1);
	GtkWidget *prefs, *preview, *fonts, *apps, *file;
	int r;

	pg->path = fontconf_default_path();
	pg->cancel = g_cancellable_new();
	pg->empty_cfg = g_dir_make_tmp("physettings-fonts-XXXXXX", NULL);
	pg->root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	g_object_set_data_full(G_OBJECT(pg->root), "ps-page", pg, page_free);

	prefs = adw_preferences_page_new();
	gtk_widget_set_vexpand(prefs, TRUE);

	preview = group_new(NULL, NULL);
	ADD(preview, preview_new(pg));

	fonts = group_new("Default fonts",
			  "Apps that ask for a generic font, as most do, get the one picked here. "
			  "A font an app names itself stays as it is.");
	for (r = 0; r < FONT_NROLES; r++)
		ADD(fonts, font_row_new(pg, (enum font_role)r));

	apps = group_new("GTK apps", "The font GTK 3 and GTK 4 apps use for menus, buttons and "
				     "text: gtk-font-name in their settings.ini");
	pg->gtk_row = adw_switch_row_new();
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(pg->gtk_row),
				      "Follow the sans-serif font");
	g_signal_connect(pg->gtk_row, "notify::active", G_CALLBACK(on_gtk_changed), pg);
	pg->size_row = adw_spin_row_new_with_range(6, 24, 0.5);
	adw_spin_row_set_digits(ADW_SPIN_ROW(pg->size_row), 1);
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(pg->size_row), "Text size");
	adw_action_row_set_subtitle(ADW_ACTION_ROW(pg->size_row), "In points");
	g_signal_connect(pg->size_row, "notify::value", G_CALLBACK(on_gtk_changed), pg);
	ADD(apps, pg->gtk_row);
	ADD(apps, pg->size_row);

	file = group_new(NULL, "physettings keeps these in its own fontconfig file and rewrites it "
			       "on Apply. /etc/fonts stays as it is, and picking System default "
			       "everywhere removes the file.");
	pg->file_row = adw_action_row_new();
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(pg->file_row), "Fontconfig file");
	adw_action_row_add_suffix(ADW_ACTION_ROW(pg->file_row),
				  gtk_image_new_from_icon_name("document-edit-symbolic"));
	gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(pg->file_row), TRUE);
	g_signal_connect(pg->file_row, "activated", G_CALLBACK(on_open_file), pg);
	ADD(file, pg->file_row);

	adw_preferences_page_add(ADW_PREFERENCES_PAGE(prefs), ADW_PREFERENCES_GROUP(preview));
	adw_preferences_page_add(ADW_PREFERENCES_PAGE(prefs), ADW_PREFERENCES_GROUP(fonts));
	adw_preferences_page_add(ADW_PREFERENCES_PAGE(prefs), ADW_PREFERENCES_GROUP(apps));
	adw_preferences_page_add(ADW_PREFERENCES_PAGE(prefs), ADW_PREFERENCES_GROUP(file));

	gtk_box_append(GTK_BOX(pg->root), prefs);
	gtk_box_append(GTK_BOX(pg->root), apply_bar_new(pg));

	load(pg);
	if (pg->path) {
		g_autoptr(GFile) f = g_file_new_for_path(pg->path);

		pg->monitor = g_file_monitor_file(f, G_FILE_MONITOR_WATCH_MOVES, NULL, NULL);
		if (pg->monitor)
			g_signal_connect(pg->monitor, "changed", G_CALLBACK(on_monitor), pg);
	}
	return pg->root;
}
