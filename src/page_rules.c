/*
 * page_rules — edits pdwm's window rules (the rules file pdwmc builds libdwm-conf.so from).
 *
 * The page keeps a struct rules (see rules.h) as the working copy. Every edit changes that
 * copy and shows the apply bar. Apply builds libdwm-conf.so in a temporary folder first
 * (pdwm_build.c); only when that works does it write the rules file, put the new library in
 * place and restart pdwm. With no rules file of the user's yet, the page starts from the
 * rules phyOS ships in /etc/xdg/pdwm, and Apply writes the user's own file.
 *
 * "Pick a window" runs xprop, which waits for a click on a window and prints its class,
 * instance and title; the page adds a rule for that class.
 *
 * Rows are built lazily: an expander row gets its editor rows the first time it is opened.
 */
#include "page_rules.h"

#include <adwaita.h>
#include <errno.h>
#include <string.h>

#include "conffile.h"
#include "pdwm_build.h"
#include "rules.h"
#include "window.h"

#define TITLE_MAX_CHARS 56
#define NTAGS 9     /* the tags in pdwm's bar */
#define NMONITORS 4 /* monitors offered in the list; a higher one in the file stays */

struct page {
	GtkWidget *root;
	GtkWidget *stack; /* "list" or "empty" */
	GtkWidget *empty;
	GtkWidget *group;
	GtkWidget *pick_btn;
	GtkWidget *revealer;
	GtkWidget *apply_btn;
	GtkWidget *apply_sub;
	GPtrArray *rows;
	GFileMonitor *monitor;
	GCancellable *cancel;
	GSubprocess *xprop;
	struct rules rules;
	char *path;      /* the user's rules file, written on Apply */
	char *dir;
	gboolean from_system; /* the working copy came from /etc/xdg/pdwm */
	gboolean loaded;
	gboolean changed;
	gboolean busy;   /* building */
	gint64 saved_at;
	guint reload_id;
};

/* the rules pdwm has built in, in pdwm.c's defrules, applied before the file's */
static const struct {
	const char *match, *what;
} builtin_rules[] = {
	{ "The terminal ($TERMINAL's class)", "Can swallow the windows it starts" },
	{ "Title \u201cEvent Tester\u201d (xev)", "Never swallowed" },
	{ "The scratchpad terminal", "Floating, on the scratchpad, swallows" },
	{ "physettings", "Floating, centered, never swallowed" },
	{ "physet-run", "Floating, centered, swallows" },
	{ "Title \u201cPdwm Gui\u201d (pdwmc -q)", "Floating, centered, swallows" },
	{ "ardai-popup", "Floating, centered, never swallowed" },
};

static const struct {
	enum rule_flag flag;
	const char *title, *subtitle;
} flag_rows[] = {
	{ RULE_FLOATING, "Floating", "Not tiled, it keeps its own size and place" },
	{ RULE_CENTERED, "Centered", "Opens in the middle of the monitor" },
	{ RULE_MANAGEDSIZE, "Half the screen", "Opens at half the monitor's width and height" },
	{ RULE_TERMINAL, "Terminal",
	  "A program started from it takes its place until it closes (swallowing)" },
	{ RULE_NOSWALLOW, "Never swallowed", "Stays its own window when started from a terminal" },
};

static const char *const match_titles[RULE_NMATCH] = { "Class", "Instance", "Title contains" };

/* --- helpers ----------------------------------------------------------------- */

static long
row_index(GtkWidget *w)
{
	return GPOINTER_TO_INT(g_object_get_data(G_OBJECT(w), "ps-index")) - 1;
}

static void
set_index(GtkWidget *w, size_t i)
{
	g_object_set_data(G_OBJECT(w), "ps-index", GINT_TO_POINTER((int)i + 1));
}

static struct win_rule *
rule_of(struct page *pg, GtkWidget *w)
{
	long i = row_index(w);

	return i >= 0 && (size_t)i < pg->rules.len ? &pg->rules.rules[i] : NULL;
}

/* the expander row an editor widget belongs to */
static GtkWidget *
row_of(gpointer w)
{
	return g_object_get_data(G_OBJECT(w), "ps-row");
}

static gboolean
syncing(GtkWidget *row)
{
	return g_object_get_data(G_OBJECT(row), "ps-syncing") != NULL;
}

/* why the rules can't be applied yet, or NULL */
static const char *
not_ready(struct page *pg)
{
	size_t i;

	for (i = 0; i < pg->rules.len; i++)
		if (rules_matches_every_window(&pg->rules.rules[i]))
			return "A rule has no class, instance or title yet, so it would apply to "
			       "every window";
	return NULL;
}

static void
update_apply(struct page *pg)
{
	const char *why = not_ready(pg);

	gtk_revealer_set_reveal_child(GTK_REVEALER(pg->revealer), pg->changed || pg->busy);
	gtk_widget_set_sensitive(pg->apply_btn, !why && !pg->busy);
	if (pg->busy)
		gtk_label_set_text(GTK_LABEL(pg->apply_sub), "Building pdwm's settings…");
	else if (why)
		gtk_label_set_text(GTK_LABEL(pg->apply_sub), why);
	else
		gtk_label_set_text(GTK_LABEL(pg->apply_sub),
				   "pdwm rebuilds its settings and restarts when you apply. Open "
				   "windows stay; the rules apply to windows opened after that.");
}

static void refresh_rows(struct page *pg);

static void
mark_changed(struct page *pg)
{
	pg->changed = TRUE;
	update_apply(pg);
	refresh_rows(pg);
}

/* "Floating, centered · Tag 3 · Monitor 2"; warn is set when it is a problem instead */
static char *
row_subtitle(struct page *pg, size_t i, gboolean *warn)
{
	const struct win_rule *r = &pg->rules.rules[i];
	GPtrArray *parts = g_ptr_array_new_with_free_func(g_free);
	GString *flags = g_string_new(NULL);
	long other = rules_same_match(&pg->rules, i), mask = rules_tag_mask(r->tags);
	size_t f;
	char *s;

	*warn = TRUE;
	if (rules_matches_every_window(r)) {
		g_ptr_array_unref(parts);
		g_string_free(flags, TRUE);
		return g_strdup("Type a class, instance or title, or it applies to every window");
	}
	*warn = FALSE;
	for (f = 0; f < G_N_ELEMENTS(flag_rows); f++) {
		if (!r->flags[flag_rows[f].flag])
			continue;
		if (flags->len)
			g_string_append(flags, ", ");
		g_string_append(flags, flag_rows[f].title);
	}
	if (flags->len) {
		/* "Floating, centered": only the first word keeps its capital */
		char *low = g_utf8_strdown(flags->str + 1, -1);

		g_ptr_array_add(parts, g_strdup_printf("%c%s", flags->str[0], low));
		g_free(low);
	}
	g_string_free(flags, TRUE);
	if (mask > 0 && (mask & (mask - 1)) == 0) {
		int t = 0;

		while (!(mask & (1L << t)))
			t++;
		g_ptr_array_add(parts, t < NTAGS ? g_strdup_printf("Tag %d", t + 1)
						 : g_strdup_printf("Tags %s", r->tags));
	} else if (mask != 0) {
		g_ptr_array_add(parts, g_strdup_printf("Tags %s", r->tags));
	}
	if (r->monitor >= 0)
		g_ptr_array_add(parts, g_strdup_printf("Monitor %d", r->monitor + 1));
	if (other >= 0) {
		g_ptr_array_add(parts, g_strdup_printf("rule %ld for the same windows comes %s",
						       other + 1,
						       (size_t)other > i ? "later and wins"
									  : "earlier"));
	}
	if (!parts->len)
		g_ptr_array_add(parts, g_strdup("Changes nothing yet"));
	g_ptr_array_add(parts, NULL);
	s = g_strjoinv(" \u00b7 ", (char **)parts->pdata);
	g_ptr_array_unref(parts);
	return s;
}

static void
refresh_row(struct page *pg, GtkWidget *row)
{
	long i = row_index(row);
	g_autofree char *label = NULL, *title = NULL, *sub = NULL, *sub_markup = NULL;
	GtkWidget *up = g_object_get_data(G_OBJECT(row), "ps-up");
	GtkWidget *down = g_object_get_data(G_OBJECT(row), "ps-down");
	gboolean warn;

	if (i < 0 || (size_t)i >= pg->rules.len)
		return;
	/* cut here rather than with title-lines, which makes GTK warn about short titles */
	label = rules_match_label(&pg->rules.rules[i]);
	if (g_utf8_strlen(label, -1) > TITLE_MAX_CHARS) {
		char *cut = g_utf8_substring(label, 0, TITLE_MAX_CHARS - 1);

		g_free(label);
		label = g_strconcat(cut, "…", NULL);
		g_free(cut);
	}
	title = g_markup_escape_text(label, -1);
	sub = row_subtitle(pg, (size_t)i, &warn);
	sub_markup = warn ? g_markup_printf_escaped("<span foreground=\"#ff5a5a\">%s</span>", sub)
			  : g_markup_escape_text(sub, -1);
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), title);
	adw_expander_row_set_subtitle(ADW_EXPANDER_ROW(row), sub_markup);
	if (up)
		gtk_widget_set_sensitive(up, i > 0);
	if (down)
		gtk_widget_set_sensitive(down, (size_t)i + 1 < pg->rules.len);
}

static void
refresh_rows(struct page *pg)
{
	guint i;

	for (i = 0; i < pg->rows->len; i++)
		refresh_row(pg, g_ptr_array_index(pg->rows, i));
}

/* --- editing ------------------------------------------------------------------- */

static void
on_match_changed(GtkEditable *e, gpointer data)
{
	struct page *pg = data;
	GtkWidget *row = row_of(e);
	struct win_rule *r = rule_of(pg, row);
	enum rule_match m = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(e), "ps-match"));
	g_autofree char *v = NULL;

	if (!r || syncing(row))
		return;
	v = g_strdup(gtk_editable_get_text(e));
	rules_set_match(r, m, g_strstrip(v));
	mark_changed(pg);
}

static void
on_flag_changed(GObject *sw, GParamSpec *ps, gpointer data)
{
	struct page *pg = data;
	GtkWidget *row = row_of(sw);
	struct win_rule *r = rule_of(pg, row);
	enum rule_flag f = GPOINTER_TO_INT(g_object_get_data(sw, "ps-flag"));

	if (!r || syncing(row))
		return;
	r->flags[f] = adw_switch_row_get_active(ADW_SWITCH_ROW(sw)) ? 1 : 0;
	mark_changed(pg);
}

/* the tag list: "Current tag", "Tag 1".."Tag 9", then "As written: X" when the rule has
 * tags the list can't show */
static guint
tag_position(const struct win_rule *r)
{
	long mask = rules_tag_mask(r->tags);
	int t;

	if (mask == 0)
		return 0;
	for (t = 0; t < NTAGS; t++)
		if (mask == 1L << t)
			return (guint)t + 1;
	return NTAGS + 1;
}

static void
on_tag_changed(GObject *combo, GParamSpec *ps, gpointer data)
{
	struct page *pg = data;
	GtkWidget *row = row_of(combo);
	struct win_rule *r = rule_of(pg, row);
	guint pos = adw_combo_row_get_selected(ADW_COMBO_ROW(combo));

	if (!r || syncing(row) || pos > NTAGS)
		return; /* "As written" keeps the text */
	g_free(r->tags);
	r->tags = pos == 0 ? g_strdup("0") : rules_tags_string(1UL << (pos - 1));
	mark_changed(pg);
}

/* the monitor list: "Where it opens", "Monitor 1".."Monitor N", then the file's own */
static guint
monitor_position(const struct win_rule *r)
{
	if (r->monitor < 0)
		return 0;
	if (r->monitor < NMONITORS)
		return (guint)r->monitor + 1;
	return NMONITORS + 1;
}

static void
on_monitor_changed(GObject *combo, GParamSpec *ps, gpointer data)
{
	struct page *pg = data;
	GtkWidget *row = row_of(combo);
	struct win_rule *r = rule_of(pg, row);
	guint pos = adw_combo_row_get_selected(ADW_COMBO_ROW(combo));

	if (!r || syncing(row) || pos > NMONITORS)
		return;
	r->monitor = (int)pos - 1;
	mark_changed(pg);
}

static void rebuild(struct page *pg, long expand);

static void
on_remove(GtkButton *btn, gpointer data)
{
	struct page *pg = data;
	long i = row_index(row_of(btn));

	if (i < 0)
		return;
	rules_remove(&pg->rules, (size_t)i);
	pg->changed = TRUE;
	rebuild(pg, -1);
	update_apply(pg);
}

static void
on_move(GtkButton *btn, gpointer data)
{
	struct page *pg = data;
	long i = row_index(row_of(btn));
	int dir = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(btn), "ps-dir"));
	size_t j;

	if (i < 0)
		return;
	j = rules_move(&pg->rules, (size_t)i, dir);
	if (j == (size_t)i)
		return;
	pg->changed = TRUE;
	rebuild(pg, (long)j);
	update_apply(pg);
}

/* --- the editor ------------------------------------------------------------------ */

static GtkWidget *
string_combo_new(GtkWidget *row, const char *title, const char *key)
{
	GtkWidget *c = adw_combo_row_new();

	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(c), title);
	g_object_set_data(G_OBJECT(c), "ps-row", row);
	g_object_set_data(G_OBJECT(row), key, c);
	return c;
}

/* puts the rule's values into the editor rows, without taking that as an edit */
static void
sync_editor(struct page *pg, GtkWidget *row)
{
	struct win_rule *r = rule_of(pg, row);
	GtkWidget *tag = g_object_get_data(G_OBJECT(row), "ps-tag");
	GtkWidget *mon = g_object_get_data(G_OBJECT(row), "ps-monitor");
	GtkStringList *tl, *ml;
	int m, t;
	size_t f;

	if (!r || !tag)
		return;
	g_object_set_data(G_OBJECT(row), "ps-syncing", GINT_TO_POINTER(1));
	for (m = 0; m < RULE_NMATCH; m++) {
		char key[16];
		GtkWidget *e;

		snprintf(key, sizeof(key), "ps-match-%d", m);
		e = g_object_get_data(G_OBJECT(row), key);
		if (ADW_IS_ENTRY_ROW(e))
			gtk_editable_set_text(GTK_EDITABLE(e), r->match[m] ? r->match[m] : "");
	}
	for (f = 0; f < G_N_ELEMENTS(flag_rows); f++) {
		char key[16];

		snprintf(key, sizeof(key), "ps-flag-%zu", f);
		adw_switch_row_set_active(ADW_SWITCH_ROW(g_object_get_data(G_OBJECT(row), key)),
					  r->flags[flag_rows[f].flag] != 0);
	}

	tl = gtk_string_list_new(NULL);
	gtk_string_list_append(tl, "The tag it opens on");
	for (t = 1; t <= NTAGS; t++) {
		char item[16];

		snprintf(item, sizeof(item), "Tag %d", t);
		gtk_string_list_append(tl, item);
	}
	if (tag_position(r) > NTAGS) {
		g_autofree char *item = g_strdup_printf("As written: %s", r->tags);

		gtk_string_list_append(tl, item);
	}
	adw_combo_row_set_model(ADW_COMBO_ROW(tag), G_LIST_MODEL(tl));
	adw_combo_row_set_selected(ADW_COMBO_ROW(tag), tag_position(r));
	g_object_unref(tl);

	ml = gtk_string_list_new(NULL);
	gtk_string_list_append(ml, "The monitor it opens on");
	for (m = 1; m <= NMONITORS; m++) {
		char item[16];

		snprintf(item, sizeof(item), "Monitor %d", m);
		gtk_string_list_append(ml, item);
	}
	if (monitor_position(r) > NMONITORS) {
		g_autofree char *item = g_strdup_printf("Monitor %d", r->monitor + 1);

		gtk_string_list_append(ml, item);
	}
	adw_combo_row_set_model(ADW_COMBO_ROW(mon), G_LIST_MODEL(ml));
	adw_combo_row_set_selected(ADW_COMBO_ROW(mon), monitor_position(r));
	g_object_unref(ml);
	g_object_set_data(G_OBJECT(row), "ps-syncing", NULL);
}

static GtkWidget *
icon_button_new(GtkWidget *row, const char *icon, const char *tip)
{
	GtkWidget *b = gtk_button_new_from_icon_name(icon);

	gtk_widget_add_css_class(b, "flat");
	gtk_widget_set_valign(b, GTK_ALIGN_CENTER);
	gtk_widget_set_tooltip_text(b, tip);
	g_object_set_data(G_OBJECT(b), "ps-row", row);
	return b;
}

/* the editor rows, made the first time the row is opened */
static void
build_editor(struct page *pg, GtkWidget *row)
{
	struct win_rule *r = rule_of(pg, row);
	GtkWidget *tag, *mon, *tools, *up, *down, *rm;
	int m;
	size_t f;

	if (!r || g_object_get_data(G_OBJECT(row), "ps-tag"))
		return;

	for (m = 0; m < RULE_NMATCH; m++) {
		char key[16];
		GtkWidget *e;

		snprintf(key, sizeof(key), "ps-match-%d", m);
		if (r->match_raw[m]) {
			/* a macro like TERMCLASS: shown, kept, not edited here */
			e = adw_action_row_new();
			adw_preferences_row_set_title(ADW_PREFERENCES_ROW(e), match_titles[m]);
			adw_action_row_set_subtitle(ADW_ACTION_ROW(e), r->match_raw[m]);
			gtk_widget_set_tooltip_text(e, "Written as C in the rules file, kept as "
						       "it is");
		} else {
			e = adw_entry_row_new();
			adw_preferences_row_set_title(ADW_PREFERENCES_ROW(e), match_titles[m]);
			g_object_set_data(G_OBJECT(e), "ps-row", row);
			g_object_set_data(G_OBJECT(e), "ps-match", GINT_TO_POINTER(m));
		}
		g_object_set_data(G_OBJECT(row), key, e);
		adw_expander_row_add_row(ADW_EXPANDER_ROW(row), e);
	}

	tag = string_combo_new(row, "Open on", "ps-tag");
	adw_expander_row_add_row(ADW_EXPANDER_ROW(row), tag);
	mon = string_combo_new(row, "Monitor", "ps-monitor");
	adw_expander_row_add_row(ADW_EXPANDER_ROW(row), mon);

	for (f = 0; f < G_N_ELEMENTS(flag_rows); f++) {
		GtkWidget *sw = adw_switch_row_new();
		char key[16];

		snprintf(key, sizeof(key), "ps-flag-%zu", f);
		adw_preferences_row_set_title(ADW_PREFERENCES_ROW(sw), flag_rows[f].title);
		adw_action_row_set_subtitle(ADW_ACTION_ROW(sw), flag_rows[f].subtitle);
		g_object_set_data(G_OBJECT(sw), "ps-row", row);
		g_object_set_data(G_OBJECT(sw), "ps-flag", GINT_TO_POINTER(flag_rows[f].flag));
		g_object_set_data(G_OBJECT(row), key, sw);
		adw_expander_row_add_row(ADW_EXPANDER_ROW(row), sw);
	}

	tools = adw_action_row_new();
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(tools), "Order and removal");
	adw_action_row_set_subtitle(ADW_ACTION_ROW(tools),
				    "When two rules fit a window, the lower one wins");
	up = icon_button_new(row, "go-up-symbolic", "Move up");
	g_object_set_data(G_OBJECT(up), "ps-dir", GINT_TO_POINTER(-1));
	g_signal_connect(up, "clicked", G_CALLBACK(on_move), pg);
	down = icon_button_new(row, "go-down-symbolic", "Move down");
	g_object_set_data(G_OBJECT(down), "ps-dir", GINT_TO_POINTER(1));
	g_signal_connect(down, "clicked", G_CALLBACK(on_move), pg);
	rm = icon_button_new(row, "user-trash-symbolic", "Remove this rule");
	gtk_widget_add_css_class(rm, "destructive-action");
	g_signal_connect(rm, "clicked", G_CALLBACK(on_remove), pg);
	g_object_set_data(G_OBJECT(row), "ps-up", up);
	g_object_set_data(G_OBJECT(row), "ps-down", down);
	adw_action_row_add_suffix(ADW_ACTION_ROW(tools), up);
	adw_action_row_add_suffix(ADW_ACTION_ROW(tools), down);
	adw_action_row_add_suffix(ADW_ACTION_ROW(tools), rm);
	adw_expander_row_add_row(ADW_EXPANDER_ROW(row), tools);

	sync_editor(pg, row);
	/* connected after the first sync so filling the rows is not taken as an edit */
	for (m = 0; m < RULE_NMATCH; m++) {
		char key[16];
		GtkWidget *e;

		snprintf(key, sizeof(key), "ps-match-%d", m);
		e = g_object_get_data(G_OBJECT(row), key);
		if (ADW_IS_ENTRY_ROW(e))
			g_signal_connect(e, "changed", G_CALLBACK(on_match_changed), pg);
	}
	for (f = 0; f < G_N_ELEMENTS(flag_rows); f++) {
		char key[16];

		snprintf(key, sizeof(key), "ps-flag-%zu", f);
		g_signal_connect(g_object_get_data(G_OBJECT(row), key), "notify::active",
				 G_CALLBACK(on_flag_changed), pg);
	}
	g_signal_connect(tag, "notify::selected", G_CALLBACK(on_tag_changed), pg);
	g_signal_connect(mon, "notify::selected", G_CALLBACK(on_monitor_changed), pg);
	refresh_row(pg, row);
}

static void
on_expanded(GObject *row, GParamSpec *ps, gpointer data)
{
	if (adw_expander_row_get_expanded(ADW_EXPANDER_ROW(row)))
		build_editor(data, GTK_WIDGET(row));
}

static GtkWidget *
rule_row_new(struct page *pg, size_t i)
{
	GtkWidget *row = adw_expander_row_new();

	set_index(row, i);
	adw_expander_row_set_subtitle_lines(ADW_EXPANDER_ROW(row), 1);
	g_signal_connect(row, "notify::expanded", G_CALLBACK(on_expanded), pg);
	return row;
}

static void
rebuild(struct page *pg, long expand)
{
	guint i;

	for (i = 0; i < pg->rows->len; i++)
		adw_preferences_group_remove(ADW_PREFERENCES_GROUP(pg->group),
					     g_ptr_array_index(pg->rows, i));
	g_ptr_array_set_size(pg->rows, 0);
	for (i = 0; i < pg->rules.len; i++) {
		GtkWidget *row = rule_row_new(pg, i);

		adw_preferences_group_add(ADW_PREFERENCES_GROUP(pg->group), row);
		g_ptr_array_add(pg->rows, row);
		if ((long)i == expand) {
			gtk_widget_add_css_class(row, "row-enter");
			adw_expander_row_set_expanded(ADW_EXPANDER_ROW(row), TRUE);
		}
	}
	refresh_rows(pg);
	{
		g_autofree char *desc = NULL;

		if (pg->from_system)
			desc = g_strdup_printf("%zu rule%s phyOS ships in %s. Apply saves them, "
					       "with your changes, to %s",
					       pg->rules.len, pg->rules.len == 1 ? "" : "s",
					       RULES_SYSTEM_PATH, pg->path);
		else
			desc = g_strdup_printf("%zu rule%s in %s", pg->rules.len,
					       pg->rules.len == 1 ? "" : "s", pg->path);
		adw_preferences_group_set_description(ADW_PREFERENCES_GROUP(pg->group), desc);
	}
}

static void
add_rule(struct page *pg, const char *class, const char *instance)
{
	size_t i = rules_add(&pg->rules);

	if (class)
		rules_set_match(&pg->rules.rules[i], RULE_CLASS, class);
	else if (instance)
		rules_set_match(&pg->rules.rules[i], RULE_INSTANCE, instance);
	pg->changed = TRUE;
	rebuild(pg, (long)i);
	update_apply(pg);
}

static void
on_add(GtkButton *btn, gpointer data)
{
	add_rule(data, NULL, NULL);
}

/* --- picking a window with xprop ------------------------------------------------------ */

static void
on_xprop_done(GObject *src, GAsyncResult *res, gpointer data)
{
	struct page *pg = data;
	g_autofree char *out = NULL, *class = NULL, *instance = NULL, *title = NULL;
	g_autoptr(GError) err = NULL;
	gboolean ok;

	ok = g_subprocess_communicate_utf8_finish(G_SUBPROCESS(src), res, &out, NULL, &err);
	if (g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED))
		return; /* the page is gone */
	g_clear_object(&pg->xprop);
	gtk_widget_set_sensitive(pg->pick_btn, TRUE);
	if (!ok || !g_subprocess_get_successful(G_SUBPROCESS(src)) ||
	    rules_parse_xprop(out ? out : "", &class, &instance, &title) != 0) {
		ps_toast(pg->root, "That window has no class to make a rule for");
		return;
	}
	if (!pg->loaded)
		return;
	add_rule(pg, class, instance);
	{
		g_autofree char *msg = g_strdup_printf("Added a rule for %s",
						       class ? class : instance);

		ps_toast(pg->root, msg);
	}
}

static void
on_pick(GtkButton *btn, gpointer data)
{
	struct page *pg = data;
	g_autoptr(GError) err = NULL;

	if (pg->xprop || !pg->loaded)
		return;
	pg->xprop = g_subprocess_new(G_SUBPROCESS_FLAGS_STDOUT_PIPE |
					     G_SUBPROCESS_FLAGS_STDERR_SILENCE,
				     &err, "xprop", "WM_CLASS", "_NET_WM_NAME", "WM_NAME", NULL);
	if (!pg->xprop) {
		ps_toast(pg->root, "Picking a window needs xprop (the xorg-xprop package)");
		return;
	}
	gtk_widget_set_sensitive(pg->pick_btn, FALSE);
	ps_toast(pg->root, "Click the window to make a rule for");
	g_subprocess_communicate_utf8_async(pg->xprop, NULL, pg->cancel, on_xprop_done, pg);
}

/* --- loading ---------------------------------------------------------------------- */

static void
show_empty(struct page *pg, const char *title, const char *desc)
{
	adw_status_page_set_title(ADW_STATUS_PAGE(pg->empty), title);
	adw_status_page_set_description(ADW_STATUS_PAGE(pg->empty), desc);
	gtk_stack_set_visible_child_name(GTK_STACK(pg->stack), "empty");
	gtk_revealer_set_reveal_child(GTK_REVEALER(pg->revealer), FALSE);
}

static void
load(struct page *pg)
{
	g_autofree char *err = NULL;
	const char *from = pg->path;
	int ok;

	if (pg->loaded)
		rules_free(&pg->rules);
	pg->loaded = FALSE;
	pg->changed = FALSE;
	pg->from_system = FALSE;
	if (!pg->path) {
		show_empty(pg, "No pdwm rules file", "Neither XDG_CONFIG_HOME nor HOME is set.");
		return;
	}
	ok = rules_load(&pg->rules, pg->path, &err) == 0;
	if (!ok && errno == ENOENT) {
		/* pdwm builds from phyOS' own rules until the user has a file */
		g_clear_pointer(&err, g_free);
		from = RULES_SYSTEM_PATH;
		pg->from_system = TRUE;
		ok = rules_load(&pg->rules, from, &err) == 0;
		if (!ok && errno == ENOENT) {
			g_clear_pointer(&err, g_free);
			ok = rules_parse(&pg->rules, "static struct Rule rules[] = {\n};\n",
					 &err) == 0;
		}
	}
	if (!ok) {
		g_autofree char *desc = g_strdup_printf(
			"%s can't be read here: %s. Edit it by hand or with pdwmc.", from, err);

		show_empty(pg, "The rules file can't be edited here", desc);
		return;
	}
	pg->loaded = TRUE;
	gtk_stack_set_visible_child_name(GTK_STACK(pg->stack), "list");
	rebuild(pg, -1);
	update_apply(pg);
}

static gboolean
reload_timeout(gpointer data)
{
	struct page *pg = data;

	pg->reload_id = 0;
	if (!pg->changed && !pg->busy)
		load(pg);
	return G_SOURCE_REMOVE;
}

static void
on_monitor(GFileMonitor *m, GFile *f, GFile *other, GFileMonitorEvent ev, gpointer data)
{
	struct page *pg = data;
	g_autofree char *base = g_file_get_basename(f);
	g_autofree char *obase = other ? g_file_get_basename(other) : NULL;

	/* pdwmc -b or an editor changed the rules; follow it unless there are edits here */
	if (g_get_monotonic_time() - pg->saved_at < 1500 * 1000)
		return;
	if (strcmp(base, "rules") != 0 && !(obase && !strcmp(obase, "rules")))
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
	g_autoptr(GFile) f = NULL;

	if (!pg->dir)
		return;
	g_mkdir_with_parents(pg->dir, 0755);
	f = g_file_new_for_path(pg->dir);
	pg->monitor = g_file_monitor_directory(f, G_FILE_MONITOR_WATCH_MOVES, NULL, NULL);
	if (pg->monitor) {
		g_file_monitor_set_rate_limit(pg->monitor, 500);
		g_signal_connect(pg->monitor, "changed", G_CALLBACK(on_monitor), pg);
	}
}

/* --- applying ---------------------------------------------------------------------- */

static void
finish_apply(struct page *pg, struct pdwm_build *b)
{
	g_autoptr(GError) err = NULL;
	g_autofree char *text = rules_format(&pg->rules), *old = conffile_read(pg->path);

	pg->saved_at = g_get_monotonic_time();
	if (conffile_save(pg->path, text, old, 0644) != 0) {
		g_autofree char *msg = g_strdup_printf("Couldn't save the rules: %s",
						       g_strerror(errno));

		ps_toast(pg->root, msg);
		return;
	}
	if (!pdwm_build_install(b, pg->dir, &err)) {
		g_autofree char *msg = g_strdup_printf(
			"Rules saved, but the new library wasn't put in place: %s. "
			"pdwmc -b builds it",
			err->message);

		ps_toast(pg->root, msg);
		return;
	}
	pg->changed = FALSE;
	pg->from_system = FALSE;
	rebuild(pg, -1);
	pdwm_sync_pdwmc(pg->root, "window rules");
	pdwm_restart(pg->root, "Window rules saved");
}

static void
on_build_done(struct pdwm_build *b, gboolean ok, const char *output, gpointer data)
{
	struct page *pg = data;

	pg->busy = FALSE;
	if (!ok)
		pdwm_show_build_error(pg->root, "window rules", output);
	else
		finish_apply(pg, b);
	pdwm_build_free(b);
	update_apply(pg);
	refresh_rows(pg);
}

static void
on_apply(GtkButton *btn, gpointer data)
{
	struct page *pg = data;
	g_autoptr(GError) err = NULL;
	g_autofree char *text = NULL;

	if (pg->busy || not_ready(pg))
		return;
	text = rules_format(&pg->rules);
	if (!pdwm_build_start(pg->dir, "rules", text, pg->cancel, on_build_done, pg, &err)) {
		ps_toast(pg->root, err->message);
		return;
	}
	pg->busy = TRUE;
	update_apply(pg);
}

static void
on_revert(GtkButton *btn, gpointer data)
{
	struct page *pg = data;

	if (pg->busy)
		return;
	load(pg);
	ps_toast(pg->root, "Changes reverted");
}

/* --- building the page --------------------------------------------------------------- */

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

static GtkWidget *
builtin_group_new(void)
{
	GtkWidget *group = adw_preferences_group_new(), *exp = adw_expander_row_new();
	size_t i;

	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(exp), "Built into pdwm");
	adw_expander_row_set_subtitle(ADW_EXPANDER_ROW(exp),
				      "pdwm applies these before the rules above, so a rule above "
				      "for the same windows wins. They can't be changed here.");
	for (i = 0; i < G_N_ELEMENTS(builtin_rules); i++) {
		GtkWidget *r = adw_action_row_new();

		adw_preferences_row_set_title(ADW_PREFERENCES_ROW(r), builtin_rules[i].match);
		adw_action_row_set_subtitle(ADW_ACTION_ROW(r), builtin_rules[i].what);
		adw_expander_row_add_row(ADW_EXPANDER_ROW(exp), r);
	}
	adw_preferences_group_add(ADW_PREFERENCES_GROUP(group), exp);
	return group;
}

static void
page_free(gpointer data)
{
	struct page *pg = data;

	g_cancellable_cancel(pg->cancel);
	if (pg->xprop)
		g_subprocess_force_exit(pg->xprop);
	g_clear_object(&pg->xprop);
	g_clear_handle_id(&pg->reload_id, g_source_remove);
	if (pg->monitor)
		g_signal_handlers_disconnect_by_data(pg->monitor, pg);
	g_clear_object(&pg->monitor);
	g_clear_object(&pg->cancel);
	g_ptr_array_unref(pg->rows);
	if (pg->loaded)
		rules_free(&pg->rules);
	g_free(pg->path);
	g_free(pg->dir);
	g_free(pg);
}

GtkWidget *
page_rules_new(void)
{
	struct page *pg = g_new0(struct page, 1);
	GtkWidget *prefs, *add, *suffix;

	pg->rows = g_ptr_array_new();
	pg->cancel = g_cancellable_new();
	pg->path = rules_default_path();
	pg->dir = pg->path ? g_path_get_dirname(pg->path) : NULL;

	pg->root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	g_object_set_data_full(G_OBJECT(pg->root), "ps-page", pg, page_free);

	prefs = adw_preferences_page_new();
	gtk_widget_set_vexpand(prefs, TRUE);

	pg->group = adw_preferences_group_new();
	adw_preferences_group_set_title(ADW_PREFERENCES_GROUP(pg->group), "Window rules");
	suffix = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
	pg->pick_btn = gtk_button_new_with_mnemonic("_Pick a window");
	gtk_widget_add_css_class(pg->pick_btn, "flat");
	gtk_widget_set_valign(pg->pick_btn, GTK_ALIGN_CENTER);
	gtk_widget_set_tooltip_text(pg->pick_btn,
				    "Click a window to add a rule for its class");
	g_signal_connect(pg->pick_btn, "clicked", G_CALLBACK(on_pick), pg);
	add = gtk_button_new_from_icon_name("list-add-symbolic");
	gtk_widget_add_css_class(add, "flat");
	gtk_widget_set_valign(add, GTK_ALIGN_CENTER);
	gtk_widget_set_tooltip_text(add, "Add a rule");
	g_signal_connect(add, "clicked", G_CALLBACK(on_add), pg);
	gtk_box_append(GTK_BOX(suffix), pg->pick_btn);
	gtk_box_append(GTK_BOX(suffix), add);
	adw_preferences_group_set_header_suffix(ADW_PREFERENCES_GROUP(pg->group), suffix);

	adw_preferences_page_add(ADW_PREFERENCES_PAGE(prefs), ADW_PREFERENCES_GROUP(pg->group));
	adw_preferences_page_add(ADW_PREFERENCES_PAGE(prefs),
				 ADW_PREFERENCES_GROUP(builtin_group_new()));

	pg->empty = adw_status_page_new();
	adw_status_page_set_icon_name(ADW_STATUS_PAGE(pg->empty), "ps-rules-symbolic");

	pg->stack = gtk_stack_new();
	gtk_stack_set_transition_type(GTK_STACK(pg->stack), GTK_STACK_TRANSITION_TYPE_CROSSFADE);
	gtk_stack_add_named(GTK_STACK(pg->stack), prefs, "list");
	gtk_stack_add_named(GTK_STACK(pg->stack), pg->empty, "empty");
	gtk_widget_set_vexpand(pg->stack, TRUE);

	gtk_box_append(GTK_BOX(pg->root), pg->stack);
	gtk_box_append(GTK_BOX(pg->root), apply_bar_new(pg));

	load(pg);
	watch(pg);
	return pg->root;
}
